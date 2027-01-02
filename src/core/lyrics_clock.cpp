#include "lyrics_clock.h"
#include "ytdlp.h"

#include <algorithm>
#include <cmath>
#include <cctype>
#include <cstdio>

namespace lyrics_clock
{
namespace
{
float clamp_fill(float v)
{
    if (!std::isfinite(v))
        return 0.0f;
    return std::max(0.0f, std::min(1.0f, v));
}
} // namespace

float span_fill(double start_sec, double end_sec, double t_sec)
{
    if (!std::isfinite(start_sec) || !std::isfinite(end_sec) ||
        !std::isfinite(t_sec))
        return 0.0f;
    if (end_sec - start_sec <= 1e-4)
        return t_sec >= start_sec ? 1.0f : 0.0f;
    if (t_sec <= start_sec)
        return 0.0f;
    if (t_sec >= end_sec)
        return 1.0f;
    return (float)std::clamp((t_sec - start_sec) / (end_sec - start_sec), 0.0,
                             1.0);
}

double clamp_visual_time(double previous, double raw_time, bool playing,
                         double dt, bool hard_reset, bool &did_reset,
                         bool &snapped_backward)
{
    did_reset = false;
    snapped_backward = false;
    if (!std::isfinite(previous) || previous < 0.0)
        previous = 0.0;
    if (!std::isfinite(raw_time))
        raw_time = previous;
    raw_time = std::max(0.0, raw_time);
    if (!(dt > 0.0) || dt > 0.25)
        dt = 1.0 / 60.0;

    if (hard_reset)
    {
        did_reset = true;
        return raw_time;
    }

    if (!playing)
        return previous; // freeze cleanly while paused

    // Advance with the frame clock. mpv can be slightly ahead; catch up toward
    // it with a small bounded step instead of jumping, and never step
    // backward on a noisy / stale behind sample.
    const double step = std::min(dt, 0.10);
    double visual = previous + step;
    if (raw_time > visual)
    {
        const double gap = raw_time - visual;
        const double catchup =
            std::min(gap, std::min(0.05, gap * std::min(1.0, 8.0 * dt)));
        visual += catchup;
        if (visual > raw_time)
            visual = raw_time;
    }
    else if (visual - raw_time > 0.15)
    {
        // mpv is stalled behind the prediction; slow gently rather than
        // running away and later snapping back.
        visual = previous + step * 0.55;
    }
    return std::max(previous, visual);
}

int active_line_binary_search(const std::vector<int> &line_start_ms, int t_ms)
{
    if (line_start_ms.empty())
        return -1;
    // Largest index with start <= t_ms. Duplicate starts select the last
    // duplicate, matching monotonic timestamp sanitization. Renderers expand
    // that index back to its whole simultaneous group via line_group_for_index
    // so repeated rows sharing a start are never skipped.
    auto it = std::upper_bound(line_start_ms.begin(), line_start_ms.end(), t_ms);
    if (it == line_start_ms.begin())
        return -1;
    return (int)(it - line_start_ms.begin()) - 1;
}

namespace
{
bool group_has_word_timings(const Lyrics &lx, int i)
{
    return i >= 0 && i < (int)lx.rich.size() &&
           !lx.rich[(std::size_t)i].words.empty();
}

constexpr double kGroupOverlapMinSec = 0.18;
constexpr double kGroupOverlapMinRatio = 0.12;
constexpr double kGroupStartEpsilonSec = 0.05;
} // namespace

double line_start_sec(const Lyrics &lx, int i)
{
    if (i < 0 || i >= (int)lx.lines.size())
        return -1.0;
    if (i < (int)lx.rich.size() && lx.rich[(std::size_t)i].start_ms > 0)
        return lx.rich[(std::size_t)i].start_ms / 1000.0;
    if (i < (int)lx.times.size() && lx.times[(std::size_t)i] >= 0)
        return (double)lx.times[(std::size_t)i];
    return -1.0;
}

double line_end_sec(const Lyrics &lx, int i)
{
    if (i < 0 || i >= (int)lx.lines.size())
        return -1.0;
    if (i < (int)lx.rich.size() &&
        lx.rich[(std::size_t)i].end_ms > lx.rich[(std::size_t)i].start_ms)
        return lx.rich[(std::size_t)i].end_ms / 1000.0;
    return -1.0;
}

double line_vocal_guard_sec(const Lyrics &lx, int i)
{
    if (group_has_word_timings(lx, i))
        return 0.0;
    const double start = line_start_sec(lx, i);
    if (start < 0.0)
        return 0.0;
    double end = line_end_sec(lx, i);
    if (end <= start && i + 1 < (int)lx.lines.size())
        end = line_start_sec(lx, i + 1);
    if (end <= start)
        end = start + 2.5;
    return std::clamp((end - start) * 0.12, 0.10, 0.40);
}

double effective_line_start_sec(const Lyrics &lx, int i)
{
    const double start = line_start_sec(lx, i);
    return start < 0.0 ? start : start + line_vocal_guard_sec(lx, i);
}

double inferred_line_end_sec(const Lyrics &lx, int i)
{
    const double start = line_start_sec(lx, i);
    if (start < 0.0)
        return -1.0;

    double end = line_end_sec(lx, i);
    if (end <= start && i < (int)lx.rich.size() &&
        !lx.rich[(std::size_t)i].words.empty())
    {
        const auto &words = lx.rich[(std::size_t)i].words;
        end = words.back().end_ms / 1000.0;
    }
    if (end <= start)
    {
        // Duplicate rows share a start; skip them and use the next genuinely
        // new line as this row's end.
        for (int j = i + 1; j < (int)lx.lines.size(); ++j)
        {
            const double sj = line_start_sec(lx, j);
            if (sj > start + kGroupStartEpsilonSec)
            {
                end = sj;
                break;
            }
        }
    }
    if (end <= start)
        end = start + 2.5;
    return end;
}

std::vector<LineGroupRange> line_groups(const Lyrics &lx)
{
    std::vector<LineGroupRange> groups;
    const int n = (int)lx.lines.size();
    if (n <= 0)
        return groups;
    if (!lx.synced)
    {
        // Untimed lyrics have no shared moment: every row stays its own group.
        for (int i = 0; i < n; ++i)
            groups.push_back({i, i});
        return groups;
    }

    bool have = false;
    int first = 0;
    int last = 0;
    double component_start = 0.0;
    double component_end = 0.0;
    auto flush = [&]() {
        if (!have)
            return;
        groups.push_back({first, last});
        have = false;
    };
    for (int i = 0; i < n; ++i)
    {
        const double start = line_start_sec(lx, i);
        const double end = inferred_line_end_sec(lx, i);
        if (!std::isfinite(start) || !std::isfinite(end) ||
            start < 0.0 || end <= start)
        {
            flush();
            groups.push_back({i, i});
            continue;
        }
        if (!have)
        {
            have = true;
            first = last = i;
            component_start = start;
            component_end = end;
            continue;
        }
        const double overlap = std::min(component_end, end) - start;
        const double shorter =
            std::min(component_end - component_start, end - start);
        const bool same_voice =
            overlap >= kGroupOverlapMinSec &&
            overlap >= kGroupOverlapMinRatio * shorter;
        // Repeated rows at one cue are one visual moment even when their
        // intervals merely touch (word-timed rows ending exactly at the next
        // row's start).
        const bool same_start =
            start - component_start <= kGroupStartEpsilonSec;
        if (same_voice || same_start)
        {
            last = i;
            component_end = std::max(component_end, end);
        }
        else
        {
            flush();
            have = true;
            first = last = i;
            component_start = start;
            component_end = end;
        }
    }
    flush();
    return groups;
}

bool line_group_for_index(const Lyrics &lx, int line, int &first, int &last)
{
    first = line;
    last = line;
    if (line < 0 || line >= (int)lx.lines.size())
        return false;
    for (const LineGroupRange &g : line_groups(lx))
    {
        if (line >= g.first && line <= g.last)
        {
            first = g.first;
            last = g.last;
            return true;
        }
    }
    return true;
}

std::vector<int> line_group_indices(const Lyrics &lx, int line)
{
    std::vector<int> out;
    int first = line;
    int last = line;
    if (!line_group_for_index(lx, line, first, last))
        return out;
    out.reserve((std::size_t)std::max(0, last - first + 1));
    for (int i = first; i <= last; ++i)
        out.push_back(i);
    return out;
}

double effective_line_end_sec(const Lyrics &lx, int i)
{
    const double start = line_start_sec(lx, i);
    if (start < 0.0)
        return -1.0;

    // Keep the sweep alive through every row in the same singer group. The
    // next distinct group, not the next timestamp, ends this line.
    int group_first = i;
    int group_last = i;
    line_group_for_index(lx, i, group_first, group_last);
    double next = -1.0;
    for (int j = i + 1; j < (int)lx.lines.size(); ++j)
    {
        if (j >= group_first && j <= group_last)
            continue;
        const double sj = line_start_sec(lx, j);
        if (sj > start)
        {
            next = sj;
            break;
        }
    }

    double end = inferred_line_end_sec(lx, i);
    if (next > 0.0 && (end <= start || next > end))
        end = next;
    return end + line_vocal_guard_sec(lx, i);
}

UpdateResult advance_epoch(State &state, const std::string &track_id,
                           std::uint64_t track_gen, std::uint64_t seek_epoch,
                           double raw_time, bool playing, double dt,
                           bool hard_reset, double now_time)
{
    UpdateResult out;
    const bool key_changed =
        !state.initialized || state.track_id != track_id ||
        state.track_gen != track_gen || state.seek_epoch != seek_epoch;
    if (key_changed)
    {
        state = State{};
        state.track_id = track_id;
        state.track_gen = track_gen;
        state.seek_epoch = seek_epoch;
        state.initialized = true;
        hard_reset = true;
    }
    if (!std::isfinite(now_time))
        now_time = state.last_update_time;
    if (!std::isfinite(raw_time))
        raw_time = state.visual_time;
    raw_time = std::max(0.0, raw_time);
    if (state.last_update_time > 0.0 && now_time >= state.last_update_time)
    {
        const double elapsed = now_time - state.last_update_time;
        if (!(dt > 0.0) || dt > 0.25)
            dt = std::clamp(elapsed, 0.0, 0.1);
    }
    state.last_update_time = now_time;

    // Optional safety net for external seeks (MPRIS / SMTC) that bypass the
    // explicit epoch: only snap backward if raw stays strictly >1.5 s behind
    // the visual clock for at least 300 ms of consecutive samples.
    bool safety = false;
    if (!hard_reset)
    {
        if (raw_time < state.visual_time - kSafetyBehindSec)
        {
            if (!state.behind_active)
            {
                state.behind_active = true;
                state.behind_since = now_time;
                state.behind_raw = raw_time;
            }
            else if (now_time - state.behind_since >= kSafetyConsecutiveSec)
            {
                safety = true;
            }
        }
        else
        {
            state.behind_active = false;
        }
    }
    else
    {
        state.behind_active = false;
    }
    if (safety)
        hard_reset = true;

    bool did_reset = false;
    bool snapped_backward = false;
    const double next = clamp_visual_time(state.visual_time, raw_time, playing,
                                          dt, hard_reset, did_reset,
                                          snapped_backward);
    if (safety)
    {
        did_reset = true;
        snapped_backward = true;
    }
    out.visual_time = next;
    out.reset = did_reset;
    out.snapped_backward = snapped_backward;
    out.safety_reset = safety;
    state.visual_time = next;
    state.last_raw = raw_time;
    state.playing = playing;
    state.last_reset = did_reset;
    if (did_reset)
        state.highest_active_line = -1;
    return out;
}

UpdateResult advance(State &state, const std::string &track_id, double raw_time,
                     bool playing, double dt, bool hard_reset, double now_time)
{
    std::uint64_t gen = state.track_gen;
    if (!state.initialized || state.track_id != track_id)
        ++gen;
    return advance_epoch(state, track_id, gen, state.seek_epoch, raw_time,
                         playing, dt, hard_reset, now_time);
}

UpdateResult advance_frame(State &state, FrameGate &gate, std::uint64_t frame_id,
                           const std::string &track_id,
                           std::uint64_t track_gen, std::uint64_t seek_epoch,
                           double raw_time, bool playing, double dt,
                           bool hard_reset, double now_time)
{
    if (gate.valid && gate.frame_id == frame_id)
        return gate.last;
    gate.valid = true;
    gate.frame_id = frame_id;
    gate.last = advance_epoch(state, track_id, track_gen, seek_epoch, raw_time,
                              playing, dt, hard_reset, now_time);
    return gate.last;
}

void SpanLatch::reset()
{
    initialized = false;
    track_gen = 0;
    seek_epoch = 0;
    max_word = -1;
    max_syllable = -1;
    max_fill = 0.0f;
}

void SpanLatch::reset(std::uint64_t gen, std::uint64_t epoch)
{
    reset();
    track_gen = gen;
    seek_epoch = epoch;
    initialized = true;
}

LyricProgress SpanLatch::update(std::uint64_t gen, std::uint64_t epoch,
                                const LyricProgress &raw)
{
    if (!initialized || track_gen != gen || seek_epoch != epoch)
        reset(gen, epoch);
    const float fill = clamp_fill(raw.fill);
    if (raw.word < max_word)
        return {0, max_word, max_syllable, max_fill};
    if (raw.word > max_word)
    {
        max_word = raw.word;
        max_syllable = raw.syllable;
        max_fill = fill;
        return {0, max_word, max_syllable, max_fill};
    }
    // Same word: syllables ratchet forward, resetting fill on a new syllable.
    if (raw.syllable < max_syllable)
        return {0, max_word, max_syllable, max_fill};
    if (raw.syllable > max_syllable)
    {
        max_syllable = raw.syllable;
        max_fill = fill;
        return {0, max_word, max_syllable, max_fill};
    }
    max_fill = std::max(max_fill, fill);
    return {0, max_word, max_syllable, max_fill};
}

void ProgressLatch::reset()
{
    initialized = false;
    track_gen = 0;
    seek_epoch = 0;
    max_line = -1;
    max_word = -1;
    max_syllable = -1;
    max_fill = 0.0f;
}

void ProgressLatch::reset(std::uint64_t gen, std::uint64_t epoch)
{
    reset();
    track_gen = gen;
    seek_epoch = epoch;
    initialized = true;
}

LyricProgress ProgressLatch::update(std::uint64_t gen, std::uint64_t epoch,
                                    const LyricProgress &raw)
{
    if (!initialized || track_gen != gen || seek_epoch != epoch)
        reset(gen, epoch);
    const float fill = clamp_fill(raw.fill);
    if (raw.line < 0)
    {
        // Before the first line: remain at the pre-roll latch.
        if (max_line < 0)
            max_fill = std::max(max_fill, fill);
        return {max_line, max_word, max_syllable, max_fill};
    }
    if (raw.line < max_line)
        return {max_line, max_word, max_syllable, max_fill};
    if (raw.line > max_line)
    {
        max_line = raw.line;
        max_word = raw.word;
        max_syllable = raw.syllable;
        max_fill = fill;
        return {max_line, max_word, max_syllable, max_fill};
    }
    // Same line. Clamp word/syllable progress backward and reset fill when a
    // later segment starts, keeping earlier segments permanently complete.
    if (raw.word < max_word)
        return {max_line, max_word, max_syllable, max_fill};
    if (raw.word > max_word)
    {
        max_word = raw.word;
        max_syllable = raw.syllable;
        max_fill = fill;
        return {max_line, max_word, max_syllable, max_fill};
    }
    if (raw.syllable < max_syllable)
        return {max_line, max_word, max_syllable, max_fill};
    if (raw.syllable > max_syllable)
    {
        max_syllable = raw.syllable;
        max_fill = fill;
        return {max_line, max_word, max_syllable, max_fill};
    }
    max_fill = std::max(max_fill, fill);
    return {max_line, max_word, max_syllable, max_fill};
}

void sanitize_line_starts(std::vector<int> &starts_ms)
{
    int prev = 0;
    for (int &v : starts_ms)
    {
        if (v < 0)
            v = 0;
        if (v < prev)
            v = prev;
        prev = v;
    }
}

namespace
{
// Mirrors the UI's instrumental-placeholder list ("♪", "[Music]", ...):
// placeholder rows are never treated as real sung lines when measuring an
// intro or the gap between two real lines.
bool interlude_is_blank_line(const std::string &s)
{
    std::string trimmed;
    for (unsigned char c : s)
        if (c > ' ')
            trimmed += (char)std::tolower(c);
    if (trimmed == "[music]" || trimmed == "[muzica]" ||
        trimmed == "[muzic\xc4\x83]" || trimmed == "[instrumental]" ||
        trimmed == "(instrumental)" || trimmed == "(music)" ||
        trimmed == "[interlude]" || trimmed == "[solo]")
        return true;
    const std::string marks[] = {
        "\xe2\x99\xaa", "\xe2\x99\xab", "\xe2\x99\xac", "\xe2\x99\xad",
        "\xf0\x9f\x8e\xb5", "\xf0\x9f\x8e\xb6", "\xf0\x9f\x8e\xb7",
        "\xe2\x80\xa6", "..."};
    size_t i = 0;
    while (i < s.size())
    {
        const unsigned char c = (unsigned char)s[i];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
        {
            ++i;
            continue;
        }
        bool matched = false;
        for (const std::string &mark : marks)
        {
            if (!mark.empty() && s.compare(i, mark.size(), mark) == 0)
            {
                i += mark.size();
                matched = true;
                break;
            }
        }
        if (!matched)
            return false;
    }
    return true;
}

double interlude_line_start(const Lyrics &lx, int i)
{
    if (i < 0 || i >= (int)lx.lines.size())
        return -1.0;
    if (i < (int)lx.rich.size() && lx.rich[(std::size_t)i].start_ms > 0)
        return lx.rich[(std::size_t)i].start_ms / 1000.0;
    if (i < (int)lx.times.size() && lx.times[(std::size_t)i] >= 0)
        return (double)lx.times[(std::size_t)i];
    if (i < (int)lx.rich.size())
        return std::max(0.0, lx.rich[(std::size_t)i].start_ms / 1000.0);
    return -1.0;
}

// Character-count estimate of how long a line takes to sing. Only used for
// line-synced-only providers (LRCLIB/YouTube timed) that carry no end
// timestamp and no word spans, so a long raw gap cannot be mistaken for an
// interlude while a long verse is still being sung.
double interlude_estimate_sung_sec(const std::string &text)
{
    size_t chars = 0;
    for (size_t i = 0; i < text.size();)
    {
        const unsigned char c = (unsigned char)text[i];
        if (c < 0x80)
        {
            if (c != ' ' && c != '\t' && c != '\r' && c != '\n' &&
                c != '-' && c != '\'' && c != '"' && c != ',' && c != '.')
                ++chars;
            ++i;
            continue;
        }
        // Count one code point (lead byte plus its continuation bytes).
        size_t n = (c >= 0xF0) ? 4 : (c >= 0xE0) ? 3 : (c >= 0xC0) ? 2 : 1;
        if (i + n > text.size())
            n = 1;
        ++chars;
        i += n;
    }
    return std::clamp(0.35 + 0.155 * (double)chars, 1.00, 9.0);
}

float interlude_dot_alpha(double t, double start, double end)
{
    if (end < start)
        return 0.0f;
    const double fade_in =
        std::clamp((t - start) / std::max(0.01, (double)kDotsFadeInSec), 0.0, 1.0);
    const double fade_out =
        std::clamp((end - t) / std::max(0.01, (double)kDotsFadeOutLeadSec), 0.0, 1.0);
    return (float)std::clamp(std::min(fade_in, fade_out), 0.0, 1.0);
}
} // namespace

InterludeDotsState should_show_interlude_dots(
    const Lyrics &lx, double t, const std::vector<float> *vocal_density)
{
    InterludeDotsState out;
    out.reason = "off";
    if (!lx.synced || lx.lines.empty() || !std::isfinite(t) || t < 0.0)
        return out;

    const int n = (int)lx.lines.size();
    int first_real = -1;
    for (int i = 0; i < n; ++i)
    {
        if (!interlude_is_blank_line(lx.lines[(std::size_t)i]))
        {
            first_real = i;
            break;
        }
    }
    if (first_real < 0)
        return out;
    const double first_start = interlude_line_start(lx, first_real);
    if (!(first_start >= 0.0) || !std::isfinite(first_start))
        return out;

    // ---- Intro: only a genuinely delayed first lyric gets dots ----
    if (t < first_start)
    {
        out.intro = true;
        out.key = 0;
        out.gap_after = -1;
        out.next_line = first_real;
        out.prev_start = 0.0;
        out.prev_end = 0.0;
        out.next_start = first_start;
        out.raw_span = first_start;
        out.eff_gap = first_start;
        out.min_sec = kIntroDotsMinSec;
        out.real_end = false;
        if (first_start >= kIntroDotsMinSec)
        {
            const double vis_start = kIntroDotsStartSec;
            const double vis_end = first_start - kIntroDotsEndLeadSec;
            if (vis_end >= vis_start)
            {
                out.visible_start = vis_start;
                out.visible_end = vis_end;
                out.progress_start = vis_start;
                out.progress_end = first_start;
                out.gap_qualifies = true;
                out.progress = (float)std::clamp(
                    (t - out.progress_start) /
                        std::max(1.0e-3, out.progress_end - out.progress_start),
                    0.0, 1.0);
                if (t >= vis_start && t <= vis_end)
                {
                    out.show = true;
                    out.reason = "intro";
                    out.alpha = interlude_dot_alpha(t, vis_start, vis_end);
                }
                else
                {
                    out.reason = (t > vis_end) ? "active_line" : "off";
                }
            }
            else
            {
                out.reason = "below_min";
            }
        }
        else
        {
            out.reason = "below_min";
        }
        return out;
    }

    // ---- Locate the real line before the current time and the next real one ----
    int prev = -1;
    for (int i = 0; i < n; ++i)
    {
        if (interlude_is_blank_line(lx.lines[(std::size_t)i]))
            continue;
        const double st = interlude_line_start(lx, i);
        if (st >= 0.0 && st <= t + 1.0e-6)
            prev = i;
    }
    if (prev < 0)
        return out;
    const double prev_start = interlude_line_start(lx, prev);
    if (!(prev_start >= 0.0) || !std::isfinite(prev_start))
        return out;

    int next = -1;
    for (int i = prev + 1; i < n; ++i)
    {
        if (interlude_is_blank_line(lx.lines[(std::size_t)i]))
            continue;
        const double st = interlude_line_start(lx, i);
        if (st > prev_start + 1.0e-6)
        {
            next = i;
            break;
        }
    }
    out.prev_start = prev_start;
    out.prev_end = prev_start;
    out.next_start = -1.0;
    out.raw_span = 0.0;
    out.eff_gap = 0.0;
    // After the final line / in the outro there is no interlude to wait for.
    if (next < 0)
        return out;
    const double next_start = interlude_line_start(lx, next);
    if (!(next_start > prev_start) || !std::isfinite(next_start))
        return out;

    out.gap_after = prev;
    out.next_line = next;
    out.key = prev + 1;
    out.next_start = next_start;
    out.raw_span = next_start - prev_start;

    // Real vocal end: only real word/syllable/background span timings count.
    // Line-synced providers (LRCLIB etc.) have no such timings, so any cached
    // synthetic `end` (== start, == next.start, start+1, next-gap...) is
    // ignored and the line goes through the strict line-only estimate below.
    bool has_real_word_end = false;
    double word_end = prev_start;
    double base_end = prev_start;
    double bg_end = prev_start;
    bool has_bg_span = false;
    if (prev < (int)lx.rich.size())
    {
        const RichLyricLine &rl = lx.rich[(std::size_t)prev];
        auto scan_span = [&](const LyricWord &w, bool is_bg) {
            const double we = w.end_ms / 1000.0;
            if (w.end_ms > w.start_ms && we > prev_start)
            {
                has_real_word_end = true;
                word_end = std::max(word_end, we);
                if (is_bg)
                {
                    has_bg_span = true;
                    bg_end = std::max(bg_end, we);
                }
                else
                {
                    base_end = std::max(base_end, we);
                }
            }
            for (const LyricSyllable &s : w.syllables)
            {
                const double se = s.end_ms / 1000.0;
                if (s.end_ms > s.start_ms && se > prev_start)
                {
                    has_real_word_end = true;
                    word_end = std::max(word_end, se);
                    if (is_bg)
                    {
                        has_bg_span = true;
                        bg_end = std::max(bg_end, se);
                    }
                    else
                    {
                        base_end = std::max(base_end, se);
                    }
                }
            }
        };
        for (const LyricWord &w : rl.words)
            scan_span(w, false);
        for (const LyricWord &w : rl.bg_words)
            scan_span(w, true);
        // A provider line end only rounds out a line that already has real
        // word/syllable timings. It is never allowed to promote a line-only
        // cache entry to "real end".
        if (has_real_word_end && rl.end_ms > rl.start_ms)
        {
            const double line_end = rl.end_ms / 1000.0;
            if (line_end > prev_start)
                base_end = std::max(base_end, line_end);
        }
    }
    const bool line_only = !has_real_word_end;
    out.real_end = !line_only;

    double effective_end = line_only ? prev_start : std::max(base_end, bg_end);
    if (line_only)
    {
        const std::string &text =
            (prev < (int)lx.lines.size()) ? lx.lines[(std::size_t)prev]
                                          : lx.rich[(std::size_t)prev].text;
        const double sung = interlude_estimate_sung_sec(text);
        effective_end =
            prev_start + std::min(std::max(0.0, out.raw_span), sung);
        out.min_sec = kLineOnlyMinGapAfterEstSec;
    }
    else
    {
        out.min_sec = kInterludeGapMinSec;
    }

    // Optional cached vocal-density guard: if cached analysis says vocals are
    // still active after the line end, keep waiting until that tail finishes.
    if (vocal_density && !vocal_density->empty())
    {
        const int s0 = std::max(0, (int)std::floor(prev_start));
        const int s1 = std::min(
            (int)vocal_density->size() - 1,
            (int)std::floor(next_start - 1.0e-6));
        double density_end = -1.0;
        for (int s = s0; s <= s1; ++s)
        {
            const float v = (*vocal_density)[(std::size_t)s];
            if (!std::isfinite(v) || v < kVocalDensityThreshold)
                continue;
            const double sample_end = std::min(next_start, (double)s + 1.0);
            if (sample_end > effective_end)
                density_end = std::max(density_end, sample_end);
        }
        if (density_end > effective_end)
            effective_end = density_end;
    }

    out.prev_end = effective_end;
    out.eff_gap = next_start - effective_end;
    const double gap = out.eff_gap;

    // Report why dots are suppressed while a line is still sounding.
    if (t < effective_end)
    {
        const bool bg_still_ringing =
            has_bg_span && bg_end > std::max(base_end, prev_start) &&
            t < bg_end && t >= base_end - 1.0e-6;
        out.reason = bg_still_ringing ? "bg_active" : "active_line";
    }

    bool qualifies = false;
    if (line_only)
    {
        qualifies = out.raw_span >= kLineOnlyMinRawSpanSec &&
                    gap >= kLineOnlyMinGapAfterEstSec;
    }
    else
    {
        qualifies = gap >= kInterludeGapMinSec;
    }
    out.gap_qualifies = qualifies;
    if (!qualifies)
    {
        if (t >= effective_end)
            out.reason = line_only ? "line_only_guard" : "below_min";
        return out;
    }

    out.visible_start = effective_end + kDotsFadeInDelaySec;
    out.visible_end = next_start - kInterludeHideLeadSec;
    if (out.visible_end < out.visible_start)
        out.visible_end = out.visible_start;
    out.progress_start = out.visible_start;
    out.progress_end = next_start;
    out.prev_finished = t >= effective_end && t < next_start;
    out.progress = (float)std::clamp(
        (t - out.progress_start) /
            std::max(1.0e-3, out.progress_end - out.progress_start),
        0.0, 1.0);
    if (t >= out.visible_start && t <= out.visible_end)
    {
        out.show = true;
        out.reason = "gap";
        out.alpha = interlude_dot_alpha(t, out.visible_start, out.visible_end);
    }
    else if (t >= effective_end)
    {
        out.reason = "off";
    }
    return out;
}

std::string format_interlude_dots_telemetry(const InterludeDotsState &st)
{
    char buf[320];
    const double ps = st.prev_start >= 0.0 ? st.prev_start : 0.0;
    const double pe = st.prev_end >= 0.0 ? st.prev_end : 0.0;
    const double ns = st.next_start >= 0.0 ? st.next_start : 0.0;
    std::snprintf(buf, sizeof(buf),
                  "Dots: %s | reason=%s | real_end=%d | prev=[%.2f..%.2f] | "
                  "next=%.2f | raw_span=%.2f | eff_gap=%.2f | min=%.2f",
                  st.show ? "ON" : "OFF", st.reason ? st.reason : "off",
                  st.real_end ? 1 : 0, ps, pe, ns, st.raw_span, st.eff_gap,
                  st.min_sec);
    return std::string(buf);
}

double clamp_vocal_end(double start, double end, double next_start)
{
    if (!std::isfinite(start))
        start = 0.0;
    if (!std::isfinite(end))
        end = start;
    double out = std::max(start, end);
    if (std::isfinite(next_start) && next_start > start && out > next_start)
        out = next_start;
    return out;
}

float handoff_span_fill(double start, double end, double next_start, double t)
{
    return span_fill(start, clamp_vocal_end(start, end, next_start), t);
}

double adaptive_sweep_tau(double remaining_to_end_sec)
{
    if (!std::isfinite(remaining_to_end_sec) ||
        remaining_to_end_sec >= kSweepCatchupWindowSec)
        return kSweepBaseTauSec;
    if (remaining_to_end_sec <= 0.0)
        return kSweepMinTauSec;
    const double k = remaining_to_end_sec / kSweepCatchupWindowSec;
    return kSweepMinTauSec +
           (kSweepBaseTauSec - kSweepMinTauSec) * k * k;
}

std::vector<WordSweepSpans> build_word_sweep_spans(
    const std::vector<LyricWord> &words, double line_end_bound_sec,
    double next_line_start_sec)
{
    std::vector<WordSweepSpans> out(words.size());
    const size_t n = words.size();
    if (n == 0)
        return out;
    double cap = std::numeric_limits<double>::infinity();
    if (std::isfinite(next_line_start_sec) && next_line_start_sec > 0.0)
        cap = next_line_start_sec;
    else if (std::isfinite(line_end_bound_sec) && line_end_bound_sec > 0.0)
        cap = line_end_bound_sec;
    auto raw_start = [&](size_t i) {
        const double s = (double)words[i].start_ms / 1000.0;
        return std::isfinite(s) ? std::max(0.0, s) : 0.0;
    };
    auto raw_end = [&](size_t i) {
        const double e = (double)words[i].end_ms / 1000.0;
        return std::isfinite(e) ? std::max(0.0, e) : 0.0;
    };
    std::vector<double> starts(n, 0.0), ends(n, 0.0);
    bool any_word_time = false;
    for (const LyricWord &w : words)
        if (w.start_ms > 0)
        {
            any_word_time = true;
            break;
        }
    const bool distribute = n > 1 && !any_word_time;
    if (distribute)
    {
        double end_bound = std::isfinite(line_end_bound_sec) &&
                                   line_end_bound_sec > 0.0
                               ? line_end_bound_sec
                               : cap;
        if (!std::isfinite(end_bound))
        {
            end_bound = raw_end(n - 1);
            if (!(end_bound > 0.0))
                end_bound = 4.0;
        }
        double total_chars = 0.0;
        for (const LyricWord &w : words)
            total_chars += (double)std::max<size_t>(1, w.text.size());
        double at = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            const double share =
                (end_bound > 0.0 ? end_bound : 4.0) *
                (double)std::max<size_t>(1, words[i].text.size()) /
                std::max(1.0, total_chars);
            starts[i] = at;
            ends[i] = at + share;
            at += share;
        }
    }
    else
    {
        double prev = 0.0;
        for (size_t i = 0; i < n; ++i)
        {
            double s = raw_start(i);
            if (s < prev)
                s = prev;
            if (std::isfinite(cap) && s > cap)
                s = std::max(prev, cap);
            starts[i] = s;
            prev = s;
        }
        constexpr double kWordGapBridgeSec = 0.20;
        for (size_t i = 0; i < n; ++i)
        {
            const double s = starts[i];
            const bool last = i + 1 >= n;
            const double next_s =
                last ? (std::isfinite(cap) ? cap : s + 4.0) : starts[i + 1];
            double e = raw_end(i);
            if (!(e > s + 0.001))
                e = next_s > s + 0.005 ? next_s : s + 0.35;
            if (!last)
            {
                if (e > next_s)
                    e = next_s;
                else if (next_s - e <= kWordGapBridgeSec)
                    e = next_s;
                if (e <= s && next_s > s)
                    e = next_s;
            }
            else
            {
                if (std::isfinite(cap) && cap > s && e > cap)
                    e = cap;
                if (!(e > s + 0.001))
                    e = s + (std::isfinite(cap) && cap > s
                                 ? std::min(0.35, cap - s)
                                 : 0.35);
            }
            ends[i] = std::max(s, e);
        }
    }
    for (size_t i = 0; i < n; ++i)
    {
        out[i].start_sec = starts[i];
        out[i].end_sec = std::max(starts[i], ends[i]);
        const size_t m = words[i].syllables.size();
        if (m == 0)
            continue;
        out[i].syllables.resize(m);
        const double w0 = out[i].start_sec;
        double w1 = out[i].end_sec;
        if (!(w1 > w0 + 0.001))
            w1 = w0 + 0.001;
        std::vector<double> ss(m, w0);
        double prev = w0;
        for (size_t j = 0; j < m; ++j)
        {
            double s = (double)words[i].syllables[j].start_ms / 1000.0;
            if (!std::isfinite(s))
                s = prev;
            if (j == 0)
                s = w0;
            else
            {
                if (s < prev)
                    s = prev;
                if (s > w1)
                    s = w1;
            }
            ss[j] = s;
            prev = s;
        }
        for (size_t j = 0; j < m; ++j)
        {
            const double s = ss[j];
            double e = (double)words[i].syllables[j].end_ms / 1000.0;
            if (j + 1 < m)
            {
                // Close every internal gap: the wipe keeps moving through the
                // rest of the word instead of stalling at a syllable edge.
                e = ss[j + 1];
            }
            else
            {
                e = w1;
            }
            if (!std::isfinite(e))
                e = s;
            if (e < s)
                e = s;
            out[i].syllables[j].start_sec = s;
            out[i].syllables[j].end_sec = e;
        }
    }
    return out;
}

SweepSpring sweep_spring_step(const SweepSpring &state, float target,
                              float min_x, float max_x, float dt,
                              double tau_sec)
{
    SweepSpring out = state;
    if (max_x < min_x)
        max_x = min_x;
    const float aim = std::clamp(target, min_x, max_x);
    if (!std::isfinite(out.x) || !std::isfinite(out.v))
    {
        out.x = aim;
        out.v = 0.0f;
        return out;
    }
    if (!(dt > 0.0f) || !std::isfinite(dt))
    {
        out.x = std::clamp(out.x, min_x, max_x);
        out.v = 0.0f;
        return out;
    }
    const double step = std::clamp((double)dt, 0.0, 0.10);
    const double tau = std::isfinite(tau_sec)
                           ? std::max(0.001, tau_sec)
                           : kSweepBaseTauSec;
    const double omega = 1.0 / tau;
    const double c = (double)out.x - (double)aim;
    const double d = (double)out.v + omega * c;
    const double decay = std::exp(-omega * step);
    const double nx = (double)aim + (c + d * step) * decay;
    const double nv = ((double)out.v - omega * d * step) * decay;
    out.x = (float)std::clamp(nx, (double)min_x, (double)max_x);
    out.v = std::isfinite(nv) ? (float)nv : 0.0f;
    return out;
}

void LineTransition::reset(std::uint64_t gen, std::uint64_t epoch)
{
    track_gen = gen;
    seek_epoch = epoch;
    initialized = true;
    was_active = false;
    transitioning = false;
    elapsed = 0.0;
    finish_t = 1.0f;
    settle_t = 1.0f;
}

void LineTransition::update(std::uint64_t gen, std::uint64_t epoch,
                            bool is_active, bool is_past, double dt)
{
    if (!initialized || gen != track_gen || epoch != seek_epoch)
    {
        reset(gen, epoch);
        // Lines that are already active or already past at load/seek start
        // cleanly with no leftover settle animation.
        was_active = is_active;
        return;
    }
    if (is_active)
    {
        was_active = true;
        transitioning = false;
        elapsed = 0.0;
        finish_t = 1.0f;
        settle_t = 1.0f;
        return;
    }
    if (is_past)
    {
        if (was_active)
        {
            was_active = false;
            transitioning = true;
            elapsed = 0.0;
            finish_t = 0.0f;
            settle_t = 0.0f;
        }
        else if (!transitioning)
        {
            finish_t = 1.0f;
            settle_t = 1.0f;
            return;
        }
        if (transitioning)
        {
            const double step =
                std::clamp(std::isfinite(dt) ? dt : 0.0, 0.0, 0.10);
            elapsed += step;
            finish_t = (float)std::clamp(elapsed / kLineFinishSec, 0.0, 1.0);
            settle_t = (float)std::clamp(
                (elapsed - kLineColorHoldSec) / kLineSettleSec, 0.0, 1.0);
            if (finish_t >= 1.0f && settle_t >= 1.0f)
                transitioning = false;
        }
        return;
    }
    // Future line: clean state.
    was_active = false;
    transitioning = false;
    elapsed = 0.0;
    finish_t = 1.0f;
    settle_t = 1.0f;
}

} // namespace lyrics_clock
