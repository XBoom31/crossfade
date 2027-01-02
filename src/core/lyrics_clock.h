#pragma once

// Monotonic visual-time clock and one-way highlight latches for the lyrics UI.
//
// mpv's reported `time-pos` can wobble backward around audio-buffer refills,
// frame hitches or stale property polls. Feeding that raw value to the lyric
// highlight / karaoke fill makes syllables jump back and forth. This module
// keeps the visual clock strictly non-decreasing during playback, resets it
// only on explicit epoch changes (seek / track / deck swap / dataset change),
// and provides a one-way ratchet for line/word/syllable/fill progress.

#include <cstdint>
#include <string>
#include <vector>

struct Lyrics;
struct LyricWord;

namespace lyrics_clock
{

struct State
{
    std::string track_id;
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    double visual_time = 0.0;
    double last_raw = 0.0;
    double last_update_time = 0.0;
    bool initialized = false;
    bool playing = false;
    bool last_reset = true;
    int highest_active_line = -1;
    // Optional safety net for external seeks (MPRIS/SMTC) that bypass the app's
    // explicit epoch counter: track how long raw mpv time has stayed >1.5 s
    // behind the visual clock.
    bool behind_active = false;
    double behind_since = 0.0;
    double behind_raw = 0.0;
};

struct UpdateResult
{
    double visual_time = 0.0;
    bool reset = false;
    bool snapped_backward = false;
    bool safety_reset = false;
};

// Frame gate: repeated reads during the same rendered frame must return the
// same result and must never double-advance or revert the clock.
struct FrameGate
{
    bool valid = false;
    std::uint64_t frame_id = 0;
    UpdateResult last;
};

// Safety net: external seek detection threshold / consecutive duration.
constexpr double kSafetyBehindSec = 1.5;
constexpr double kSafetyConsecutiveSec = 0.300;

// Safe fill fraction for a timed span. Zero-duration or reversed spans never
// divide by zero / produce NaN: they are complete as soon as `t >= start`.
float span_fill(double start_sec, double end_sec, double t_sec);

// Clamp helper used by the clock and tests. Never resets backward on raw
// jitter or a single bogus poll: `hard_reset` is the only explicit jump.
double clamp_visual_time(double previous, double raw_time, bool playing,
                         double dt, bool hard_reset, bool &did_reset,
                         bool &snapped_backward);

// Advance the clock with explicit session keys. A changed track_gen or
// seek_epoch is an explicit reset. Safe to call on old call sites without
// keys through the compatibility wrapper below.
UpdateResult advance_epoch(State &state, const std::string &track_id,
                           std::uint64_t track_gen, std::uint64_t seek_epoch,
                           double raw_time, bool playing, double dt,
                           bool hard_reset, double now_time);

// Compatibility wrapper for older callers/tests: track_id changes bump an
// internal generation automatically.
UpdateResult advance(State &state, const std::string &track_id, double raw_time,
                     bool playing, double dt, bool hard_reset, double now_time);

// Once-per-frame guarded update.
UpdateResult advance_frame(State &state, FrameGate &gate, std::uint64_t frame_id,
                           const std::string &track_id,
                           std::uint64_t track_gen, std::uint64_t seek_epoch,
                           double raw_time, bool playing, double dt,
                           bool hard_reset, double now_time);

// Largest index with start_ms <= t_ms on a monotonic non-decreasing array.
// Returns -1 when no item has started yet.
int active_line_binary_search(const std::vector<int> &line_start_ms, int t_ms);

// ---- Shared line timing / simultaneous-verse grouping ----
// Both lyric renderers resolve their line timing through these helpers so the
// docked panel and the immersive stage can never disagree about which rows
// belong to one moment.
// Start time of line `i` in seconds (`rich.start_ms` wins once populated, the
// legacy whole-second `times` array is the fallback). -1 when out of range.
double line_start_sec(const Lyrics &lx, int i);
// Real end timestamp of line `i` in seconds, or -1 when the line carries none.
double line_end_sec(const Lyrics &lx, int i);
// Small hold-back for line-only lines so their sweep does not start before the
// vocal (0 when real word timings exist).
double line_vocal_guard_sec(const Lyrics &lx, int i);
double effective_line_start_sec(const Lyrics &lx, int i);
// End of the sung span for line `i`: its own end, else the next line start,
// else a short fallback so the value is always > the start.
double inferred_line_end_sec(const Lyrics &lx, int i);
// End used for the line's karaoke sweep / handoff, extending to the next
// distinct line after the line's simultaneous group.
double effective_line_end_sec(const Lyrics &lx, int i);

// A contiguous run of line indices staged together.
struct LineGroupRange
{
    int first = 0;
    int last = 0;
};

// Contiguous groups of lines sung at the same moment: rows whose time
// intervals overlap (duet / backing-vocal echoes) or that share a start
// timestamp (providers routinely repeat a chorus row at one cue). Ranges are
// sorted and cover every line index exactly once, so a repeated verse is
// highlighted as a block instead of the highlight skipping over the earlier
// rows. Deterministic and pure.
std::vector<LineGroupRange> line_groups(const Lyrics &lx);
// Group containing `line`. Fills [first, last] with a single-line range when
// the index is out of range and returns false.
bool line_group_for_index(const Lyrics &lx, int line, int &first, int &last);
// Expanded index list for the group containing `line` (empty if out of range).
std::vector<int> line_group_indices(const Lyrics &lx, int line);

// One-way progress ratchet at every level (line, word, syllable, fill).
struct LyricProgress
{
    int line = -1;
    int word = -1;
    int syllable = -1;
    float fill = 0.0f;
};

struct SpanLatch
{
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    bool initialized = false;
    int max_word = -1;
    int max_syllable = -1;
    float max_fill = 0.0f;

    void reset();
    void reset(std::uint64_t track_gen, std::uint64_t seek_epoch);
    LyricProgress update(std::uint64_t track_gen, std::uint64_t seek_epoch,
                         const LyricProgress &raw);
};

struct ProgressLatch
{
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    bool initialized = false;
    int max_line = -1;
    int max_word = -1;
    int max_syllable = -1;
    float max_fill = 0.0f;

    void reset();
    void reset(std::uint64_t track_gen, std::uint64_t seek_epoch);
    LyricProgress update(std::uint64_t track_gen, std::uint64_t seek_epoch,
                         const LyricProgress &raw);
};

// Provider label resolution: active auto-synced lyrics always display
// "crossfade"; reverting restores the preserved original provider. Header
// inline so lightweight parser-only targets do not need lyrics_clock.cpp.
inline std::string resolve_provider_label(bool auto_synced, bool reverted,
                                          const std::string &source,
                                          const std::string &source_provider)
{
    if (auto_synced && !reverted)
        return "crossfade";
    if (reverted && !source_provider.empty())
        return source_provider;
    if (!source_provider.empty() && source == "crossfade")
        return source_provider;
    if (!source.empty())
        return source;
    return source_provider;
}

// Strict monotonic sanitization for an already-populated line start list
// (used on cache load/parse).
void sanitize_line_starts(std::vector<int> &starts_ms);

// ---- Intro / interlude dots ----
// Shared, pure decision logic for the docked Sidebar three-dot wait indicator
// and the full-screen intro/gap loader. Both renderers call this with the
// unified visual clock (`lyrics_visual_time`, minus the user's lyrics offset)
// so they can never disagree about whether a pause is real.
constexpr float kIntroDotsMinSec = 5.0f;
constexpr float kInterludeGapMinSec = 7.0f;
constexpr float kLineOnlyMinRawSpanSec = 11.0f;
constexpr float kLineOnlyMinGapAfterEstSec = 6.5f;
constexpr float kDotsFadeInDelaySec = 0.5f;
constexpr float kDotsFadeOutLeadSec = 0.5f;
// Intro visibility window and the cushion before the next line takes over.
constexpr float kIntroDotsStartSec = 0.25f;
constexpr float kIntroDotsEndLeadSec = 0.10f;
// Fade-out lead ends this far before the next line's timestamp so the dots
// never touch the incoming highlighted lyric.
constexpr float kInterludeHideLeadSec = 0.05f;
constexpr float kDotsFadeInSec = 0.16f;
constexpr float kVocalDensityThreshold = 0.12f;

struct InterludeDotsState
{
    bool show = false;         // visible inside the timing window right now
    bool intro = false;        // pre-first-line intro (vs an interlude gap)
    bool gap_qualifies = false; // a genuine long instrumental gap exists
    bool prev_finished = false; // the gap's previous line has finished
    int key = -1;              // 0 = intro, gap_after + 1 = gap
    int gap_after = -1;        // line index before the gap
    int next_line = -1;        // next real line (or first line for intro)
    double visible_start = -1.0;
    double visible_end = -1.0;
    double progress_start = -1.0;
    double progress_end = -1.0;
    double prev_start = -1.0;
    double prev_end = -1.0;
    double next_start = -1.0;
    double raw_span = 0.0;
    double eff_gap = 0.0;
    double min_sec = 0.0;
    bool real_end = false;
    const char *reason = "off"; // intro|gap|below_min|line_only_guard|bg_active|active_line|off
    float progress = 0.0f;     // 0..1 through the real intro/gap
    float alpha = 0.0f;        // fade envelope, 1 at the middle of the wait
};

// Decide whether intro/interlude wait dots should be shown at visual time `t`
// (seconds, already adjusted by settings.lyrics_offset). `vocal_density`, when
// non-null, is the cached per-second vocal-stem RMS array from AutoMix's cache
// (read-only): active vocal buckets extend the previous line so dots stay
// suppressed while a held vocal/echo is still audible across the gap.
InterludeDotsState should_show_interlude_dots(
    const Lyrics &lx, double t,
    const std::vector<float> *vocal_density = nullptr);

// One compact telemetry line for the shared dots decision. Pure so the exact
// reported values are unit-testable and identical to the UI debug log.
std::string format_interlude_dots_telemetry(const InterludeDotsState &st);

// ---- Verse finish / past-line settle ----
// Handoff/transition tuning shared by both lyric renderers.
// The outgoing verse keeps its accent colour and finishes its wipe while it
// glides up: hold the bright colour briefly, then fade to the past-line tone.
constexpr double kLineFinishSec = 1.60;
constexpr double kLineColorHoldSec = 0.90;
constexpr double kLineSettleSec = 0.65;
constexpr double kSweepCatchupWindowSec = 0.24;
constexpr double kSweepBaseTauSec = 0.045;
constexpr double kSweepMinTauSec = 0.008;

// Clamp a word/syllable/line end so a fast line whose audio timestamp
// overshoots the next line's start reaches 100% by that handoff timestamp.
double clamp_vocal_end(double start, double end, double next_start);
float handoff_span_fill(double start, double end, double next_start, double t);
// Dynamic sweep smoothing: fixed base tau normally, tightening toward
// kSweepMinTauSec as the remaining time to the segment end drops.
double adaptive_sweep_tau(double remaining_to_end_sec);

// Normalized timing spans for one line's words/syllables. Missing or reversed
// starts/ends get sane monotonic bounds; syllable gaps inside a word are
// closed so the wipe never freezes mid-word; short inter-word gaps glide
// instead of stopping.
struct SweepSpan
{
    double start_sec = 0.0;
    double end_sec = 0.0;
};
struct WordSweepSpans
{
    double start_sec = 0.0;
    double end_sec = 0.0;
    std::vector<SweepSpan> syllables;
};
std::vector<WordSweepSpans> build_word_sweep_spans(
    const std::vector<LyricWord> &words, double line_end_bound_sec = -1.0,
    double next_line_start_sec = -1.0);

// Critically damped sweep spring (position + velocity), used by both lyric
// renderers so the wipe carries inertia through boundaries and short gaps.
struct SweepSpring
{
    float x = 0.0f;
    float v = 0.0f;
};
SweepSpring sweep_spring_step(const SweepSpring &state, float target,
                              float min_x, float max_x, float dt,
                              double tau_sec);

struct LineTransition
{
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    bool initialized = false;
    bool was_active = false;
    bool transitioning = false;
    double elapsed = 0.0;
    float finish_t = 1.0f; // 0 -> 1 over kLineFinishSec
    float settle_t = 1.0f; // 0 -> 1 over kLineSettleSec

    bool animating() const
    {
        return finish_t < 1.0f || settle_t < 1.0f;
    }
    void reset(std::uint64_t gen, std::uint64_t epoch);
    // `is_active` = current active line; `is_past` = line belongs to past.
    // Active->past starts the finish/settle curves; epoch/gen changes reset
    // cleanly without carrying animation across a seek or track change.
    void update(std::uint64_t gen, std::uint64_t epoch, bool is_active,
                bool is_past, double dt);
};

} // namespace lyrics_clock
