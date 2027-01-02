#include "align/align_cache.h"
#include "align/align_ctc.h"
#include "align/align_text.h"
#include "lyrics_clock.h"
#include "test_util.h"
#include "ytdlp.h"

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <string>
#include <vector>

using namespace align;
using testutil::check;

static Vocab ascii_vocab()
{
    std::string json = "{\"<pad>\":0,\"<star>\":1,\"|\":2,";
    for (char c = 'a'; c <= 'z'; ++c)
    {
        if (c != 'a')
            json += ",";
        json += "\"";
        json += c;
        json += "\":" + std::to_string(3 + (c - 'a'));
    }
    json += "}";
    Vocab v;
    std::string err;
    check(parse_vocab_json(json, v, err), "parse ascii vocab");
    return v;
}

static std::vector<float> one_hot_row(int vocab, int hot)
{
    std::vector<float> row((size_t)vocab, -12.0f);
    if (hot >= 0 && hot < vocab)
        row[(size_t)hot] = 0.0f;
    return row;
}

static bool near(double a, double b, double eps = 0.03)
{
    return std::fabs(a - b) <= eps;
}

int main()
{
    // ---- UTF-8 normalization + source byte mapping ----
    {
        Vocab v = ascii_vocab();
        std::vector<RawLyricLine> lines = {
            {"It's șarpe țară", -1, -1},
            {"не виновен", -1, -1},
            {"čćđšž", -1, -1},
            {"[Chorus] (x2) ♪ 🎵", -1, -1},
        };
        PreparedLyrics p = prepare_lyrics(lines, v);
        check(p.lines.size() == 4, "prepared line count");
        check(p.lines[0].words.size() == 3, "english/romanian word count");
        check(p.lines[0].words[0].text == "It's", "raw display preserved");
        check(p.lines[0].words[1].text == "\xC8\x99" "arpe", "romanian raw preserved");
        check(p.lines[0].words[2].text == "\xC8\x9B" "ar" "\xC4\x83", "romanian raw word preserved");
        check(normalize_word_for_test(p.lines[0].words[0].text, v) == "its",
              "english apostrophe folded");
        check(normalize_word_for_test(p.lines[0].words[1].text, v) == "sarpe",
              "romanian s-comma lower");
        check(normalize_word_for_test(p.lines[0].words[2].text, v) == "tara",
              "romanian t-comma + a-breve");
        check(p.lines[1].words.size() == 2, "cyrillic word count");
        check(p.lines[1].words[0].text == "\xD0\xBD\xD0\xB5", "cyrillic raw preserved");
        check(normalize_word_for_test(p.lines[1].words[0].text, v) == "ne",
              "cyrillic ne");
        check(normalize_word_for_test(p.lines[1].words[1].text, v) == "vinoven",
              "cyrillic vinoven");
        check(normalize_word_for_test(p.lines[2].words[0].text, v) == "ccdjsz",
              "serbian diacritics");
        check(p.lines[3].filtered, "annotation line filtered");
        check(p.lines[3].tokens.empty(), "annotation line has no tokens");
        // Byte mapping stays attached to the original word bytes.
        const auto &tokens = p.lines[0].words[1].tokens; // șarpe, ș = 2 bytes
        check(!tokens.empty(), "romanian tokens exist");
        if (!tokens.empty())
        {
            check(tokens[0].char_start_byte == 0 && tokens[0].char_end_byte == 2,
                  "romanian first token byte span");
            check(tokens[0].source == "\xC8\x99", "romanian source char");
            check(tokens.back().char_end_byte == p.lines[0].words[1].text.size(),
                  "romanian last token byte span");
        }
        // Word delimiter tokens exist between words.
        bool has_delim = false;
        for (const PreparedToken &t : p.lines[0].tokens)
            if (t.id == v.delimiter_id)
                has_delim = true;
        check(has_delim, "word delimiter token inserted");
    }

    // Direct vocab characters win over transliteration.
    {
        Vocab v;
        std::string err;
        check(parse_vocab_json("{\"<pad>\":0,\"\\u043d\":1,\"\\u0219\":2,\"a\":3,\"|\":4}", v, err),
              "parse native vocab");
        std::vector<int> ids;
        std::vector<std::string> mapped;
        check(map_codepoint_to_ids(0x043D, v, ids, mapped) && ids.size() == 1 && ids[0] == 1,
              "direct cyrillic vocab char used");
        check(map_codepoint_to_ids(0x0219, v, ids, mapped) && ids.size() == 1 && ids[0] == 2,
              "direct romanian vocab char used");
    }

    // ---- Syllable splitting ----
    {
        auto texts = [](const std::string &w) {
            std::vector<std::string> out;
            for (const auto &s : split_word_syllables(w))
                out.push_back(s.text);
            return out;
        };
        auto eq = [](const std::vector<std::string> &a, const std::vector<std::string> &b) {
            return a == b;
        };
        check(eq(texts("water"), {"wa", "ter"}), "syllables water");
        check(eq(texts("hello"), {"hel", "lo"}), "syllables hello");
        check(eq(texts("c\xC3\xA2ntec"), {"c\xC3\xA2n", "tec"}), "syllables romanian cantec");
        check(eq(texts("\xD0\xB2\xD0\xB8\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB5\xD0\xBD"),
                 {"\xD0\xB2\xD0\xB8", "\xD0\xBD\xD0\xBE", "\xD0\xB2\xD0\xB5\xD0\xBD"}),
              "syllables cyrillic vinoven");
        check(eq(texts("\xD0\xBF\xD0\xB5\xD1\x81\xD0\xBC\xD0\xB0"),
                 {"\xD0\xBF\xD0\xB5\xD1\x81", "\xD0\xBC\xD0\xB0"}),
              "syllables serbian pesma");
    }

    // ---- CTC Viterbi ----
    {
        // Vocab: 0 blank, 1 A, 2 B, 3 star
        const int V = 4;
        const int blank = 0, star = 3;
        const double dur = 0.02;
        std::vector<std::vector<float>> lp;
        std::vector<double> centers;
        auto add = [&](int hot, double t) {
            auto row = one_hot_row(V, hot);
            log_softmax_inplace(row);
            lp.push_back(std::move(row));
            centers.push_back(t);
        };
        // A blank A B -> target [A, A, B]
        for (int i = 0; i < 4; ++i)
            add(i == 0 ? 1 : i == 1 ? 0 : i == 2 ? 1 : 2, i * dur + dur * 0.5);
        std::vector<double> starts, ends;
        std::string err;
        check(ctc_forced_align(lp, centers, dur, {1, 1, 2}, blank, star, starts, ends, err),
              "ctc repeated A with blank");
        check(starts.size() == 3 && ends.size() == 3, "ctc output count");
        check(near(starts[0], 0.0) && near(starts[1], 0.04) && near(starts[2], 0.06),
              "ctc repeated token positions");

        // Degenerate: too few frames for repeated target.
        std::vector<std::vector<float>> tiny = {one_hot_row(V, 1), one_hot_row(V, 2)};
        std::vector<double> tcent = {0.01, 0.03};
        check(!ctc_forced_align(tiny, tcent, dur, {1, 1, 2}, blank, star, starts, ends, err),
              "ctc rejects too-short target");

        // Star wildcard gap: A star star star B
        lp.clear();
        centers.clear();
        for (int i = 0; i < 5; ++i)
            add(i == 0 ? 1 : i == 4 ? 2 : star, i * dur + dur * 0.5);
        check(ctc_forced_align(lp, centers, dur, {1, 2}, blank, star, starts, ends, err),
              "ctc star gap");
        check(starts.size() == 2 && near(starts[0], 0.0) && near(starts[1], 0.08),
              "ctc star silence gap positions");

        // Anchor bounds: frame centers start at 10 s.
        lp.clear();
        centers.clear();
        for (int i = 0; i < 2; ++i)
            add(i == 0 ? 1 : 2, 10.0 + i * dur + dur * 0.5);
        check(ctc_forced_align(lp, centers, dur, {1, 2}, blank, star, starts, ends, err),
              "ctc anchored window");
        check(starts.size() == 2 && starts[0] >= 9.98 && starts[1] >= 10.0,
              "ctc anchor bounds");

        // NaN emissions must fail cleanly.
        lp[0][0] = std::nanf("");
        check(!ctc_forced_align(lp, centers, dur, {1, 2}, blank, star, starts, ends, err),
              "ctc rejects NaN emissions");
    }

    // ---- Enhanced LRC parse/serialize round-trip ----
    {
        std::vector<LineTiming> lines;
        LineTiming l;
        l.text = "It's not so bad";
        l.start_ms = 42100;
        l.end_ms = 44000;
        const char *words[] = {"It's", "not", "so", "bad"};
        const double ws[] = {42.10, 42.38, 42.65, 42.92};
        const double we[] = {42.36, 42.62, 42.90, 43.40};
        for (int i = 0; i < 4; ++i)
        {
            WordTiming w;
            w.text = words[i];
            w.start_sec = ws[i];
            w.end_sec = we[i];
            l.words.push_back(std::move(w));
        }
        lines.push_back(std::move(l));
        const std::string lrc = serialize_enhanced_lrc(lines);
        check(lrc.find("[00:42.10]<00:42.10>It's <00:42.38>not <00:42.65>so <00:42.92>bad") == 0,
              "enhanced lrc exact format");
        auto parsed = parse_enhanced_lrc(lrc);
        check(parsed.size() == 1, "enhanced lrc parse count");
        if (!parsed.empty())
        {
            check(parsed[0].start_ms == 42100, "enhanced lrc line start");
            check(parsed[0].words.size() == 4, "enhanced lrc word count");
            if (parsed[0].words.size() == 4)
            {
                check(parsed[0].words[0].start_ms == 42100, "enhanced lrc word 0");
                check(parsed[0].words[1].start_ms == 42380, "enhanced lrc word 1");
                check(parsed[0].words[2].start_ms == 42650, "enhanced lrc word 2");
                check(parsed[0].words[3].start_ms == 42920, "enhanced lrc word 3");
            }
            const std::string round = serialize_enhanced_lrc(parsed);
            check(round == lrc, "enhanced lrc round-trip");
        }
        // Plain LRC still parses.
        auto plain = parse_enhanced_lrc("[00:01.00]Hello world\n[00:03.50]Second line");
        check(plain.size() == 2 && plain[0].words.empty() && plain[0].text == "Hello world",
              "plain lrc compatibility");
    }

    // ---- Monotonic syllable clamping ----
    {
        std::vector<SyllableTiming> syl;
        syl.push_back({"a", 1.5, 1.5});
        syl.push_back({"b", 1.0, 1.2});
        syl.push_back({"c", 2.5, 3.0});
        normalize_syllable_spans(syl, 1.0, 2.0);
        check(syl.size() == 3, "syllable clamp count");
        for (size_t i = 0; i < syl.size(); ++i)
        {
            check(syl[i].end_sec > syl[i].start_sec, "syllable positive span");
            if (i > 0)
                check(syl[i].start_sec >= syl[i - 1].end_sec - 1e-6,
                      "syllable monotonic");
        }
        std::vector<SyllableTiming> same = {{"x", 0.5, 0.5}, {"y", 0.5, 0.5}};
        normalize_syllable_spans(same, 0.5, 0.5);
        check(same[0].end_sec > same[0].start_sec &&
                  same[1].start_sec >= same[0].end_sec - 1e-6 &&
                  same[1].end_sec > same[1].start_sec,
              "syllable equal timestamp clamp");
    }

    // ---- Anchored line bounds ----
    {
        const std::string lrc = "[00:10.00]one two\n[00:12.00]three four\n";
        bool had_anchors = false;
        std::vector<RawLyricLine> raw = parse_lyrics_text(lrc, had_anchors);
        check(had_anchors && raw.size() == 2, "anchored lrc parses two lines");
        if (raw.size() == 2)
        {
            check(raw[0].start_ms == 10000 && raw[0].end_ms == 12000 &&
                      raw[1].start_ms == 12000 && raw[1].end_ms == 16000,
                  "provider line timestamps parsed");
            std::vector<LineTiming> lines(2);
            lines[0].text = "one two";
            lines[0].start_ms = 9700;
            lines[0].end_ms = 12600;
            WordTiming w1;
            w1.text = "one";
            w1.start_sec = 9.7;
            w1.end_sec = 10.3;
            w1.syllables = {{"o", 9.7, 10.0}, {"ne", 10.2, 10.8}};
            WordTiming w2;
            w2.text = "two";
            w2.start_sec = 11.8;
            w2.end_sec = 12.6;
            w2.syllables = {{"t", 11.8, 12.1}, {"wo", 12.3, 12.6}};
            lines[0].words = {w1, w2};
            lines[1].text = "three four";
            lines[1].start_ms = 11900;
            lines[1].end_ms = 16300;
            WordTiming w3;
            w3.text = "three";
            w3.start_sec = 11.9;
            w3.end_sec = 12.4;
            WordTiming w4;
            w4.text = "four";
            w4.start_sec = 15.8;
            w4.end_sec = 16.4;
            lines[1].words = {w3, w4};

            sanitize_and_round_timings(lines);
            clamp_timings_to_anchors(lines, raw);

            check(lines[0].start_ms == 10000 && lines[0].end_ms == 12000 &&
                      lines[1].start_ms == 12000 && lines[1].end_ms == 16000,
                  "provider line bounds preserved after clamp");
            for (size_t li = 0; li < lines.size(); ++li)
            {
                const LineTiming &line = lines[li];
                int prev_end = line.start_ms;
                for (size_t wi = 0; wi < line.words.size(); ++wi)
                {
                    const WordTiming &w = line.words[wi];
                    const int ws = (int)std::lround(w.start_sec * 1000.0);
                    const int we = (int)std::lround(w.end_sec * 1000.0);
                    check(ws >= line.start_ms && we <= line.end_ms && we > ws &&
                              ws >= prev_end && ws % 10 == 0 && we % 10 == 0,
                          "word clamped to provider line bounds on cs grid");
                    prev_end = we;
                    int syl_prev = ws;
                    for (const SyllableTiming &s : w.syllables)
                    {
                        const int ss = (int)std::lround(s.start_sec * 1000.0);
                        const int se = (int)std::lround(s.end_sec * 1000.0);
                        check(ss >= ws && se <= we && se > ss &&
                                  ss >= syl_prev - 1,
                              "syllable clamped inside word and line");
                        syl_prev = se;
                    }
                }
            }
            check(lines[0].words.back().end_sec <= 12.0 &&
                      lines[1].words.front().start_sec >= 12.0,
                  "no word bleeds into neighbouring line");

            // Untimed lines keep their own timings untouched.
            RawLyricLine untimed;
            untimed.start_ms = -1;
            untimed.end_ms = -1;
            LineTiming plain;
            plain.start_ms = 5000;
            plain.end_ms = 6000;
            WordTiming pw;
            pw.text = "keep";
            pw.start_sec = 5.1;
            pw.end_sec = 5.9;
            plain.words = {pw};
            std::vector<LineTiming> plain_lines = {plain};
            clamp_timings_to_anchors(plain_lines, {untimed});
            check(plain_lines[0].start_ms == 5000 &&
                      plain_lines[0].end_ms == 6000 &&
                      std::fabs(plain_lines[0].words[0].start_sec - 5.1) < 1e-6,
                  "unanchored line untouched by anchor clamp");
        }
    }

    // ---- Extended Enhanced LRC: voices + [bg:...] round-trip ----
    {
        const std::string lrc =
            "[00:12.00]v1:<00:12.00>First <00:12.35>singer <00:12.70>line\n"
            "[00:14.20]v2:<00:14.20>Second <00:14.55>singer <00:14.90>line "
            "[bg:<00:15.10>backing <00:15.45>vocal]\n";
        auto parsed = parse_enhanced_lrc(lrc);
        check(parsed.size() == 2, "extended lrc parses two lines");
        if (parsed.size() == 2)
        {
            check(parsed[0].voice_id == "v1", "v1 voice prefix parsed");
            check(parsed[0].words.size() == 3, "lead words parsed with v1 prefix");
            check(parsed[1].voice_id == "v2", "v2 voice prefix parsed");
            check(parsed[1].words.size() == 3, "lead words parsed for v2 line");
            check(parsed[1].bg_words.size() == 2, "bg span words parsed");
            check(parsed[1].bg_text == "backing vocal", "bg text aggregated");
            check(!parsed[1].is_bg, "inline bg span does not hide lead line");
            const std::string round = serialize_enhanced_lrc(parsed);
            check(round.find("v1:") != std::string::npos &&
                      round.find("v2:") != std::string::npos &&
                      round.find("[bg:") != std::string::npos,
                  "extended lrc serializes voice and bg tags");
            auto reparsed = parse_enhanced_lrc(round);
            check(reparsed.size() == 2 && reparsed[1].bg_words.size() == 2,
                  "extended lrc round-trips");
        }
        const std::string utf8_lrc =
            "[00:01.00]v1:<00:01.00>\xC8\x99" "arpe <00:01.30>\xC8\x9B" "ar\xC4\x83\n"
            "[00:03.00]v2:<00:03.00>\xD0\xBD\xD0\xB5 <00:03.40>\xD0\xB2\xD0\xB8\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB5\xD0\xBD\n"
            "[00:05.00]v1:<00:05.00>\xC4\x8D\xC4\x87\xC4\x91\xC5\xA1\xC5\xBE\n";
        auto u = parse_enhanced_lrc(utf8_lrc);
        check(u.size() == 3 && u[0].text == "\xC8\x99" "arpe \xC8\x9B" "ar\xC4\x83" &&
                  u[1].text == "\xD0\xBD\xD0\xB5 \xD0\xB2\xD0\xB8\xD0\xBD\xD0\xBE\xD0\xB2\xD0\xB5\xD0\xBD" &&
                  u[2].text == "\xC4\x8D\xC4\x87\xC4\x91\xC5\xA1\xC5\xBE",
              "extended lrc preserves Romanian/Cyrillic/Serbian UTF-8");
    }

    // ---- Strict monotonic timestamp sanitization ----
    {
        std::vector<LineTiming> lines;
        LineTiming a;
        a.text = "first";
        a.start_ms = 2000;
        a.end_ms = 2500;
        WordTiming w1;
        w1.text = "one";
        w1.start_sec = 2.10;
        w1.end_sec = 2.00; // reversed
        w1.syllables = {{"o", 2.30, 2.20}, {"ne", 2.10, 2.05}};
        WordTiming w2;
        w2.text = "two";
        w2.start_sec = 1.80; // before previous word and line
        w2.end_sec = 2.60;
        a.words = {w1, w2};
        LineTiming b;
        b.text = "second";
        b.start_ms = 1500; // before previous line start
        b.end_ms = 2200;
        WordTiming bw;
        bw.text = "word";
        bw.start_sec = 1.50;
        bw.end_sec = 2.40;
        b.words = {bw};
        lines = {a, b};
        sanitize_and_round_timings(lines);
        check(lines[1].start_ms >= lines[0].start_ms,
              "line start timestamps are non-decreasing");
        for (const LineTiming &l : lines)
        {
            for (size_t i = 0; i < l.words.size(); ++i)
            {
                check(l.words[i].end_sec > l.words[i].start_sec,
                      "word has a positive span after sanitize");
                if (i > 0)
                    check(l.words[i].start_sec >= l.words[i - 1].start_sec - 1e-6,
                          "word starts are monotonic");
                for (size_t s = 0; s < l.words[i].syllables.size(); ++s)
                {
                    const SyllableTiming &syl = l.words[i].syllables[s];
                    check(syl.end_sec > syl.start_sec, "syllable span positive");
                    if (s > 0)
                        check(syl.start_sec >= l.words[i].syllables[s - 1].end_sec - 1e-6,
                              "syllables non-overlapping monotonic");
                }
            }
        }
    }

    // ---- Monotonic lyric visual clock + progress ratchet ----
    {
        check(near(lyrics_clock::span_fill(1.0, 2.0, 1.5), 0.5, 1e-5),
              "span_fill midpoint");
        check(near(lyrics_clock::span_fill(1.0, 1.0, 0.99), 0.0, 1e-6) &&
                  near(lyrics_clock::span_fill(1.0, 1.0, 1.0), 1.0, 1e-6) &&
                  near(lyrics_clock::span_fill(2.0, 1.0, 2.0), 1.0, 1e-6) &&
                  std::isfinite(lyrics_clock::span_fill(
                      std::numeric_limits<double>::quiet_NaN(), 2.0, 1.0)),
              "span_fill zero/reversed/NaN safe");

        bool did_reset = false;
        bool snapped_back = false;
        double v = lyrics_clock::clamp_visual_time(10.0, 9.8, true, 1.0 / 60.0,
                                                   false, did_reset, snapped_back);
        check(v >= 10.0 && !did_reset && !snapped_back,
              "small backward mpv jitter never steps visual clock backward");
        v = lyrics_clock::clamp_visual_time(10.0, 8.8, true, 1.0 / 60.0,
                                            false, did_reset, snapped_back);
        check(v >= 10.0 && !did_reset && !snapped_back,
              "single 1.2 s bogus backward sample never resets");
        v = lyrics_clock::clamp_visual_time(10.0, 2.0, true, 1.0 / 60.0,
                                            false, did_reset, snapped_back);
        check(v >= 10.0 && !did_reset && !snapped_back,
              "loose threshold backward jump is ignored");
        v = lyrics_clock::clamp_visual_time(10.0, 10.0, false, 0.5, false,
                                            did_reset, snapped_back);
        check(near(v, 10.0, 1e-6), "paused clock freezes");
        v = lyrics_clock::clamp_visual_time(10.0, 12.5, true, 1.0 / 60.0, true,
                                            did_reset, snapped_back);
        check(did_reset && near(v, 12.5, 1e-6), "explicit epoch reset snaps to target");
        v = lyrics_clock::clamp_visual_time(10.0, 20.0, true, 1.0 / 60.0,
                                            false, did_reset, snapped_back);
        check(v > 10.0 && v <= 10.0 + (1.0 / 60.0) + 0.05 + 1e-6 &&
                  !did_reset && !snapped_back,
              "forward mpv jump catches up with a bounded tiny step");

        // Once-per-frame guard: same frame id cannot double-advance/revert.
        lyrics_clock::State st;
        lyrics_clock::FrameGate gate;
        const auto r1 = lyrics_clock::advance_frame(
            st, gate, 7, "track", 1, 1, 10.0, true, 1.0 / 60.0, false, 1.0);
        const auto r2 = lyrics_clock::advance_frame(
            st, gate, 7, "track", 1, 1, 30.0, true, 1.0 / 60.0, true, 2.0);
        check(r1.reset && near(r1.visual_time, 10.0, 1e-6) &&
                  near(r2.visual_time, r1.visual_time, 1e-9) &&
                  r2.reset == r1.reset && near(r2.visual_time, 10.0, 1e-6),
              "same frame id returns cached result without double advance");
        const double before_jitter = r1.visual_time;
        const auto r3 = lyrics_clock::advance_frame(
            st, gate, 8, "track", 1, 1, before_jitter - 1.2, true,
            1.0 / 60.0, false, 1.02);
        check(r3.visual_time >= before_jitter && !r3.reset && !r3.snapped_backward,
              "clock ignores a single bogus 1.2 s backward poll");

        // Optional external-seek safety net: >1.5 s behind for >=300 ms.
        lyrics_clock::State safety;
        lyrics_clock::FrameGate sgate;
        const auto s0 = lyrics_clock::advance_frame(
            safety, sgate, 1, "track", 1, 1, 20.0, true, 1.0 / 60.0, false, 10.0);
        check(near(s0.visual_time, 20.0, 1e-6), "safety setup reset");
        const auto s1 = lyrics_clock::advance_frame(
            safety, sgate, 2, "track", 1, 1, 5.0, true, 1.0 / 60.0, false, 11.0);
        check(!s1.reset && s1.visual_time >= 20.0, "safety first behind sample ignored");
        const auto s2 = lyrics_clock::advance_frame(
            safety, sgate, 3, "track", 1, 1, 5.0, true, 1.0 / 60.0, false, 11.2);
        check(!s2.reset && s2.visual_time >= 20.0, "safety 200 ms still ignored");
        const auto s3 = lyrics_clock::advance_frame(
            safety, sgate, 4, "track", 1, 1, 5.0, true, 1.0 / 60.0, false, 11.31);
        check(s3.reset && s3.safety_reset && s3.snapped_backward &&
                  near(s3.visual_time, 5.0, 1e-6),
              "safety net resets after >1.5 s behind for >=300 ms");
        const auto s4 = lyrics_clock::advance_frame(
            safety, sgate, 5, "track", 1, 2, 3.0, true, 1.0 / 60.0, false, 11.4);
        check(s4.reset && near(s4.visual_time, 3.0, 1e-6),
              "explicit seek_epoch reset snaps to new position");

        std::vector<int> starts = {1000, 900, 1200};
        lyrics_clock::sanitize_line_starts(starts);
        check(starts[0] == 1000 && starts[1] == 1000 && starts[2] == 1200,
              "line start monotonization");
        check(lyrics_clock::active_line_binary_search(starts, 950) == -1 &&
                  lyrics_clock::active_line_binary_search(starts, 1000) == 1 &&
                  lyrics_clock::active_line_binary_search(starts, 1250) == 2,
              "binary search active line on monotonic/duplicate starts");
        check(lyrics_clock::resolve_provider_label(true, false, "crossfade",
                                                   "LRCLIB") == "crossfade",
              "provider label is crossfade when auto-synced");
        check(lyrics_clock::resolve_provider_label(false, true, "crossfade",
                                                   "LRCLIB") == "LRCLIB",
              "provider label restores source_provider on Revert");

        // ProgressLatch: one-way ratchet at line/word/syllable/fill levels.
        lyrics_clock::ProgressLatch lead;
        lyrics_clock::LyricProgress p = lead.update(1, 1, {0, 0, 0, 0.0f});
        check(p.line == 0 && p.word == 0 && p.syllable == 0 && near(p.fill, 0.0f),
              "latch initial segment");
        p = lead.update(1, 1, {0, 0, 0, 0.45f});
        check(near(p.fill, 0.45f), "latch advances fill");
        p = lead.update(1, 1, {0, 0, 0, 0.20f});
        check(near(p.fill, 0.45f), "latch ignores backward fill jitter");
        p = lead.update(1, 1, {0, 0, 0, std::numeric_limits<float>::quiet_NaN()});
        check(near(p.fill, 0.45f) && std::isfinite(p.fill),
              "latch rejects NaN fill");
        p = lead.update(1, 1, {-1, -1, -1, 0.0f});
        check(p.line == 0 && p.word == 0 && near(p.fill, 0.45f),
              "latch holds line/word/fill on regression");
        p = lead.update(1, 1, {0, 1, 0, 0.0f});
        check(p.word == 1 && p.syllable == 0 && near(p.fill, 0.0f),
              "latch resets fill when word advances");
        p = lead.update(1, 1, {0, 1, 0, 0.5f});
        check(near(p.fill, 0.5f), "latch advances new word fill");
        p = lead.update(1, 1, {0, 0, 0, 1.0f});
        check(p.word == 1 && near(p.fill, 0.5f),
              "earlier word cannot pull latch back");
        p = lead.update(1, 1, {0, 1, 1, 0.1f});
        check(p.syllable == 1 && near(p.fill, 0.1f),
              "latch resets fill when syllable advances");
        p = lead.update(1, 1, {0, 1, 0, 1.0f});
        check(p.syllable == 1 && near(p.fill, 0.1f),
              "earlier syllable cannot pull latch back");
        p = lead.update(1, 1, {1, 0, 0, 0.0f});
        check(p.line == 1 && p.word == 0 && near(p.fill, 0.0f),
              "latch advances to later line");
        p = lead.update(1, 1, {0, 2, 2, 1.0f});
        check(p.line == 1 && p.word == 0 && near(p.fill, 0.0f),
              "earlier line cannot pull latch back");
        p = lead.update(1, 2, {2, 1, 2, 0.25f});
        check(p.line == 2 && p.word == 1 && p.syllable == 2 &&
                  near(p.fill, 0.25f),
              "seek_epoch bump resets latch cleanly then ratchets");
        p = lead.update(2, 1, {1, 0, 0, 0.0f});
        check(p.line == 1 && p.word == 0, "track_gen bump resets latch");

        // Independent per-[bg:...] span latch never pulls the lead latch.
        lyrics_clock::ProgressLatch lead2;
        lyrics_clock::SpanLatch bg1, bg2;
        lyrics_clock::LyricProgress bp =
            bg1.update(5, 9, {0, 0, 0, 0.0f});
        check(bp.word == 0, "bg span latch initial word");
        bp = bg1.update(5, 9, {0, 0, 0, 0.4f});
        check(near(bp.fill, 0.4f), "bg span advances fill");
        bp = bg1.update(5, 9, {0, 0, 0, 0.15f});
        check(near(bp.fill, 0.4f), "bg span ignores backward fill");
        bp = bg1.update(5, 9, {0, 1, 0, 0.05f});
        check(bp.word == 1 && near(bp.fill, 0.05f),
              "bg span word advance resets fill");
        bp = bg2.update(5, 9, {0, 0, 1, 0.9f});
        check(bp.word == 0 && bp.syllable == 1 && near(bp.fill, 0.9f),
              "second bg span has its own independent latch");
        lyrics_clock::LyricProgress lp =
            lead2.update(5, 9, {0, 2, 0, 0.7f});
        check(lp.line == 0 && lp.word == 2 && near(lp.fill, 0.7f) &&
                  near(bg2.update(5, 9, {0, 0, 1, 0.2f}).fill, 0.9f) &&
                  near(bg1.update(5, 9, {0, 1, 0, 0.01f}).fill, 0.05f),
              "lead and backing spans ratchet independently");

        // Inter-syllable / inter-word gap progression with duplicate starts
        // and zero-duration spans stays finite and monotonic.
        {
            lyrics_clock::ProgressLatch seq;
            const double times[] = {0.0, 0.1, 0.15, 0.2, 0.3, 0.5, 0.8, 1.0};
            const lyrics_clock::LyricProgress raw[] = {
                {0, 0, 0, lyrics_clock::span_fill(0.1, 0.15, times[0])},
                {0, 0, 0, lyrics_clock::span_fill(0.1, 0.15, times[1])},
                {0, 0, 0, lyrics_clock::span_fill(0.1, 0.15, times[2])},
                {0, 0, 0, lyrics_clock::span_fill(0.1, 0.15, times[3])}, // gap
                {0, 1, 0, lyrics_clock::span_fill(0.3, 0.3, times[4])},  // zero span
                {0, 1, 0, lyrics_clock::span_fill(0.3, 0.3, times[5])},
                {0, 1, 0, lyrics_clock::span_fill(0.3, 0.3, times[6])},
                {0, 2, 0, lyrics_clock::span_fill(0.9, 1.0, times[7])},
            };
            int prev_line = -1, prev_word = -1, prev_syll = -1;
            float prev_fill = 0.0f;
            bool monotonic = true;
            for (const auto &r : raw)
            {
                const auto o = seq.update(1, 1, r);
                if (o.line < prev_line ||
                    (o.line == prev_line && o.word < prev_word) ||
                    (o.line == prev_line && o.word == prev_word &&
                     o.syllable < prev_syll) ||
                    (o.line == prev_line && o.word == prev_word &&
                     o.syllable == prev_syll && o.fill < prev_fill - 1e-6f) ||
                    !std::isfinite(o.fill))
                    monotonic = false;
                prev_line = o.line;
                prev_word = o.word;
                prev_syll = o.syllable;
                prev_fill = o.fill;
            }
            check(monotonic, "gap/duplicate/zero-span sequence is monotonic and finite");
        }
    }

    // ---- Enhanced LRC timestamp sanitizer ----
    {
        const std::string lrc =
            "[00:05.00]v1:<00:05.00>B <00:04.00>A "
            "[bg:<00:03.00>back <00:04.50>vocal]\n"
            "[00:02.00]v2:<00:02.00>early <00:04.00>line\n";
        const auto parsed = parse_enhanced_lrc(lrc);
        check(parsed.size() == 2, "unsorted LRC still parses two lines");
        int prev_line_start = 0;
        for (const auto &l : parsed)
        {
            check(l.start_ms >= prev_line_start && l.end_ms >= l.start_ms,
                  "parsed LRC line starts monotonic and end >= start");
            prev_line_start = l.start_ms;
            int prev_w = l.start_ms;
            for (const auto &w : l.words)
            {
                check(w.start_ms >= l.start_ms && w.start_ms >= prev_w &&
                          w.end_ms >= w.start_ms && w.end_ms <= l.end_ms,
                      "parsed LRC word clamped/monotonic inside line");
                prev_w = w.start_ms;
            }
            int prev_b = l.start_ms;
            for (const auto &w : l.bg_words)
            {
                check(w.start_ms >= l.start_ms && w.start_ms >= prev_b &&
                          w.end_ms >= w.start_ms && w.end_ms <= l.end_ms,
                      "parsed LRC bg word clamped/monotonic inside line");
                prev_b = w.start_ms;
            }
        }
    }

    // ---- Cache key: EP-independent, model/schema-sensitive ----
    {
        CacheKeyInput a;
        a.track_id = "track1";
        a.audio_fingerprint = "123:456";
        a.lyrics_text = "hello world";
        a.anchor_aware = false;
        a.no_vocal_sep = false;
        a.vocal_model_id = "vocal:1";
        a.karaoke_model_id = "none";
        a.align_model_id = "mms:1";
        a.vocab_hash = "vh";
        a.schema_version = kCacheSchemaVersion;
        const std::string k1 = make_cache_key(a);
        const std::string k2 = make_cache_key(a); // EP/device are not inputs
        check(k1 == k2, "cache key is invariant across provider/device switch");
        CacheKeyInput b = a;
        b.karaoke_model_id = "karaoke:1";
        check(make_cache_key(b) != k1, "cache key invalidates on karaoke toggle");
        CacheKeyInput c = a;
        c.diarization_enabled = true;
        c.seg_model_id = "seg:1";
        c.embed_model_id = "embed:1";
        c.num_speakers = 2;
        check(make_cache_key(c) != k1, "cache key invalidates on diarization toggle");
        CacheKeyInput d = a;
        d.schema_version = kCacheSchemaVersion + 1;
        check(make_cache_key(d) != k1, "cache key invalidates on schema bump");
    }

    // ---- Negative cache + sticky prefer_original ----
    {
        const std::filesystem::path dir =
            std::filesystem::temp_directory_path() / "crossfade_test_align_cache";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        const std::string d = dir.string();
        check(!negative_cache_contains(d, "fpa", "keyA"),
              "negative cache starts empty");
        check(negative_cache_set(d, "fpa", "keyA", "broken file"),
              "negative cache records failure");
        check(negative_cache_contains(d, "fpa", "keyA"),
              "negative cache skips recorded failure");
        check(!negative_cache_contains(d, "fpb", "keyA"),
              "negative cache matches audio fingerprint too");
        negative_cache_set(d, "fpa", "keyB", "lyrics issue");
        negative_cache_clear(d, "fpa", "keyA");
        check(!negative_cache_contains(d, "fpa", "keyA") &&
                  negative_cache_contains(d, "fpa", "keyB"),
              "manual Re-sync clears only matching negative entry");
        negative_cache_clear_all(d);
        check(!negative_cache_contains(d, "fpa", "keyB"),
              "clear-all clears negative cache");
        check(!is_prefer_original(d, "t1"), "prefer_original defaults false");
        check(set_prefer_original(d, "t1", true) && is_prefer_original(d, "t1"),
              "Revert sets sticky prefer_original");
        check(set_prefer_original(d, "t1", false) && !is_prefer_original(d, "t1"),
              "Re-sync clears prefer_original");
        std::filesystem::remove_all(dir, ec);
    }

    // ---- Intro / interlude dots decision helper ----
    {
        auto make_line = [](Lyrics &lx, double start_sec, const std::string &text,
                            double end_sec = -1.0, bool words = false) {
            RichLyricLine rl;
            rl.start_ms = (int)std::lround(start_sec * 1000.0);
            rl.end_ms = end_sec >= 0.0 ? (int)std::lround(end_sec * 1000.0)
                                       : rl.start_ms;
            rl.text = text;
            if (words)
            {
                LyricWord w;
                w.start_ms = rl.start_ms;
                w.end_ms = rl.end_ms;
                w.text = text;
                rl.words.push_back(w);
                rl.has_real_end_times = true;
                rl.is_line_only = false;
            }
            else
            {
                rl.has_real_end_times = false;
                rl.is_line_only = true;
            }
            lx.has_real_end_times = lx.has_real_end_times || words;
            lx.is_line_only = lx.synced && !lx.has_real_end_times;
            lx.rich.push_back(std::move(rl));
            lx.times.push_back((int)std::lround(start_sec));
            lx.lines.push_back(text);
        };
        auto make_lyrics = [](bool synced = true) {
            Lyrics lx;
            lx.ok = true;
            lx.synced = synced;
            return lx;
        };

        // Long intro (>=5 s) shows between 0.25 s and start - 0.1 s.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 10.0, "First line");
            const auto a = lyrics_clock::should_show_interlude_dots(lx, 5.0);
            check(a.show && a.intro && a.key == 0 && a.progress > 0.0f &&
                      a.progress < 1.0f && a.alpha > 0.5f,
                  "long intro shows dots with progress and alpha");
            check(!lyrics_clock::should_show_interlude_dots(lx, 0.1).show,
                  "intro dots hidden before 0.25 s");
            check(!lyrics_clock::should_show_interlude_dots(lx, 9.95).show,
                  "intro dots hidden before the first line starts");
            const auto edge = lyrics_clock::should_show_interlude_dots(lx, 9.8);
            check(edge.show && edge.alpha < 0.5f,
                  "intro dots fade out with the 0.5 s lead");
            Lyrics five = make_lyrics();
            make_line(five, 5.0, "At five");
            check(lyrics_clock::should_show_interlude_dots(five, 2.0).show,
                  "intro dots show at exactly the 5 s threshold");
            Lyrics shy = make_lyrics();
            make_line(shy, 4.99, "Almost five");
            check(!lyrics_clock::should_show_interlude_dots(shy, 2.0).show &&
                      std::string(lyrics_clock::should_show_interlude_dots(
                                      shy, 2.0)
                                      .reason) == "below_min",
                  "intro under 5 s never shows dots");
        }

        // Short intro / immediate first line never show dots.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 2.0, "Short intro");
            check(!lyrics_clock::should_show_interlude_dots(lx, 1.0).show,
                  "short intro hides dots");
            Lyrics immediate = make_lyrics();
            make_line(immediate, 0.0, "Immediate");
            check(!lyrics_clock::should_show_interlude_dots(immediate, 0.0).show &&
                      !lyrics_clock::should_show_interlude_dots(immediate, 0.3).show,
                  "immediate first line never shows intro dots");
        }

        // Normal 2.0 s / 3.5 s verse gaps never show dots with real ends.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 0.0, "First", 9.0, true);
            make_line(lx, 11.0, "Second", 20.0, true);
            make_line(lx, 23.5, "Third", 30.0, true);
            check(!lyrics_clock::should_show_interlude_dots(lx, 10.0).show,
                  "2.0 s verse gap hides dots");
            check(!lyrics_clock::should_show_interlude_dots(lx, 21.5).show,
                  "3.5 s verse gap hides dots");
            check(!lyrics_clock::should_show_interlude_dots(lx, 22.0).gap_qualifies,
                  "short gaps do not qualify");
        }

        // Root cause regression: LRCLIB line-synced cache has end_ms == start_ms
        // (synthetic) and no word timings. Normal verse gaps must stay quiet.
        {
            Lyrics lx2 = make_lyrics();
            make_line(lx2, 22.0, "And why do we like to hurt so much?", 22.0);
            make_line(lx2, 27.0, "I can't decide", 27.0);
            check(!lyrics_clock::should_show_interlude_dots(lx2, 23.0).show &&
                      !lyrics_clock::should_show_interlude_dots(lx2, 23.0).gap_qualifies,
                  "line-synced synthetic end at 22->27 hides dots");
            Lyrics lx3 = make_lyrics();
            make_line(lx3, 42.0, "That's what you get when you let your heart win, whoa", 42.0);
            make_line(lx3, 50.0, "That's what you get when you let your heart win, whoa", 50.0);
            check(!lyrics_clock::should_show_interlude_dots(lx3, 46.0).show,
                  "line-synced long held verse line hides dots");
        }

        // Held line-synced line (no real end): prev.start=40, next.start=46.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 40.0, "Held line with no real end", 40.0);
            make_line(lx, 46.0, "Next verse", 46.0);
            check(!lyrics_clock::should_show_interlude_dots(lx, 43.0).show &&
                      !lyrics_clock::should_show_interlude_dots(lx, 43.0).gap_qualifies,
                  "held line-synced 40->46 hides dots");
        }

        // LRCLIB line-only spans: 5/7/9 s all HIDDEN; 12 s with enough
        // post-estimate gap SHOW. Covers end==start, end==start+1, and
        // end==next.start synthetic placeholders.
        {
            for (double span : {5.0, 7.0, 9.0})
            {
                Lyrics lx = make_lyrics();
                make_line(lx, 10.0, "Hello world", 10.0);
                make_line(lx, 10.0 + span, "Next", 10.0 + span, true);
                const auto st =
                    lyrics_clock::should_show_interlude_dots(lx, 12.0);
                check(!st.show && std::string(st.reason) == "line_only_guard",
                      "line-only short span hides dots");
            }
            Lyrics lx = make_lyrics();
            make_line(lx, 10.0, "Hello world", 10.0);
            make_line(lx, 22.0, "Next", 22.0, true);
            const auto shown =
                lyrics_clock::should_show_interlude_dots(lx, 15.0);
            check(shown.show && shown.gap_qualifies && !shown.real_end &&
                      shown.key == 1 && std::string(shown.reason) == "gap",
                  "line-only 12 s span with enough estimated gap shows dots");
            for (double synthetic_end : {10.0, 11.0, 22.0})
            {
                Lyrics p = make_lyrics();
                make_line(p, 10.0, "Hello world", synthetic_end);
                make_line(p, 17.0, "Next", 17.0, true);
                const auto st =
                    lyrics_clock::should_show_interlude_dots(p, 13.0);
                check(!st.show && !st.real_end &&
                          std::string(st.reason) == "line_only_guard",
                      "synthetic end placeholder stays line-only guarded");
            }
        }

        // True 8 s+ instrumental gap with real line/word timings shows dots.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 10.0, "Sung line", 12.0, true);
            make_line(lx, 20.0, "After solo", 25.0, true);
            const auto a = lyrics_clock::should_show_interlude_dots(lx, 15.0);
            check(a.show && a.gap_qualifies && !a.intro && a.key == 1 &&
                      a.gap_after == 0 && a.next_line == 1 && a.prev_finished &&
                      a.real_end,
                  "true 8 s word/line gap shows dots and finished line state");
            check(!lyrics_clock::should_show_interlude_dots(lx, 12.1).show,
                  "gap dots wait for the 0.5 s fade-in delay");
            check(!lyrics_clock::should_show_interlude_dots(lx, 19.98).show,
                  "gap dots hide before next line's 0.05 s cushion");
            const auto late = lyrics_clock::should_show_interlude_dots(lx, 19.8);
            check(late.show && late.alpha < 0.5f,
                  "gap dots fade out with the 0.5 s lead");
        }

        // Line-synced-only true instrumental gap: needs raw span >=11 s AND
        // estimated gap >=6.5 s, even if a cache clamped the line end to the
        // next line's start.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 20.0, "Hello", 20.0);
            make_line(lx, 34.0, "World", 34.0, true);
            check(lyrics_clock::should_show_interlude_dots(lx, 25.0).show,
                  "line-synced 14 s span with short held line shows dots");
            Lyrics clamped = make_lyrics();
            make_line(clamped, 20.0, "Hello", 34.0);
            make_line(clamped, 34.0, "World", 34.0, true);
            check(lyrics_clock::should_show_interlude_dots(clamped, 25.0).show,
                  "line-only cached end clamped to next start still shows a real gap");
            Lyrics long_line = make_lyrics();
            make_line(long_line, 10.0,
                      "This is a deliberately very long line of lyrics that keeps being sung",
                      10.0);
            make_line(long_line, 22.0, "Next", 22.0, true);
            check(!lyrics_clock::should_show_interlude_dots(long_line, 16.0).show,
                  "line-synced 12 s span with long text does not qualify");
            // A 12 s span with a short line does qualify.
            Lyrics short_line = make_lyrics();
            make_line(short_line, 10.0, "Hello", 10.0);
            make_line(short_line, 22.0, "Next", 22.0, true);
            check(lyrics_clock::should_show_interlude_dots(short_line, 15.0).show,
                  "line-synced 12 s span with short held line shows dots");
        }

        // Active [bg:...] span extends prev_end and suppresses dots until it ends.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 42.0, "Main line", 44.0, true);
            LyricWord bg;
            bg.start_ms = 43000;
            bg.end_ms = 46000;
            bg.text = "backing";
            lx.rich[0].bg_text = "backing";
            lx.rich[0].bg_words.push_back(bg);
            make_line(lx, 54.0, "Next line", 58.0, true);
            const auto during_bg =
                lyrics_clock::should_show_interlude_dots(lx, 45.0);
            check(!during_bg.show && !during_bg.prev_finished &&
                      std::string(during_bg.reason) == "bg_active",
                  "active bg span suppresses dots and keeps previous line present");
            const auto after_bg =
                lyrics_clock::should_show_interlude_dots(lx, 47.0);
            check(after_bg.show && after_bg.gap_qualifies && after_bg.prev_finished,
                  "dots appear only after the bg span ends and fades in");
            Lyrics short_gap = make_lyrics();
            make_line(short_gap, 42.0, "Main line", 44.0, true);
            short_gap.rich[0].bg_words.push_back(bg);
            make_line(short_gap, 52.0, "Next line", 55.0, true);
            check(!lyrics_clock::should_show_interlude_dots(short_gap, 47.0).show,
                  "gap after bg span under 7 s is hidden");
        }

        // Mid-line / active sweep never shows dots; outro and unsynced never do.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 10.0, "Long active line", 20.0, true);
            make_line(lx, 28.0, "Next line", 32.0, true);
            check(!lyrics_clock::should_show_interlude_dots(lx, 15.0).show &&
                      !lyrics_clock::should_show_interlude_dots(lx, 19.9).show &&
                      !lyrics_clock::should_show_interlude_dots(lx, 20.2).show,
                  "mid-line and active sweep never show dots");
            Lyrics outro = make_lyrics();
            make_line(outro, 10.0, "Final line", 15.0, true);
            check(!lyrics_clock::should_show_interlude_dots(outro, 16.0).show &&
                      !lyrics_clock::should_show_interlude_dots(outro, 25.0).show,
                  "outro after final line hides dots");
            Lyrics plain = make_lyrics(false);
            make_line(plain, 10.0, "Plain line", 12.0, true);
            make_line(plain, 20.0, "Plain next", 22.0, true);
            check(!lyrics_clock::should_show_interlude_dots(plain, 5.0).show &&
                      !lyrics_clock::should_show_interlude_dots(plain, 15.0).show,
                  "unsynced plain lyrics never show dots");
        }

        // Optional cached vocal_density suppresses dots while vocals remain
        // active across a timed gap, then allows them once the tail ends.
        {
            Lyrics lx = make_lyrics();
            make_line(lx, 10.0, "Sung line", 12.0, true);
            make_line(lx, 24.0, "After solo", 28.0, true);
            check(lyrics_clock::should_show_interlude_dots(lx, 14.5).show,
                  "gap shows without vocal density cache");
            std::vector<float> density(30, 0.0f);
            density[14] = 0.60f;
            const auto suppressed = lyrics_clock::should_show_interlude_dots(
                lx, 14.5, &density);
            check(!suppressed.show,
                  "active vocal density suppresses dots across the gap");
            const auto resumed = lyrics_clock::should_show_interlude_dots(
                lx, 16.0, &density);
            check(resumed.show,
                  "dots resume after the vocal tail while gap remains long");
            std::vector<float> continuous(30, 0.5f);
            check(!lyrics_clock::should_show_interlude_dots(
                       lx, 15.0, &continuous)
                       .show,
                  "continuous vocal density keeps dots suppressed");
        }

        // Exact compact telemetry for a 7 s line-only pause vs a 12 s
        // instrumental break (same formatter as CROSSFADE_LYRICS_DEBUG).
        {
            Lyrics pause = make_lyrics();
            make_line(pause, 10.0, "Hello world", 10.0);
            make_line(pause, 17.0, "Next", 17.0, true);
            const auto ps = lyrics_clock::should_show_interlude_dots(pause, 13.0);
            check(lyrics_clock::format_interlude_dots_telemetry(ps) ==
                      "Dots: OFF | reason=line_only_guard | real_end=0 | "
                      "prev=[10.00..11.90] | next=17.00 | raw_span=7.00 | "
                      "eff_gap=5.10 | min=6.50",
                  "7 s line-only telemetry exact");
            Lyrics break_gap = make_lyrics();
            make_line(break_gap, 10.0, "Sung line", 12.0, true);
            make_line(break_gap, 22.0, "After solo", 25.0, true);
            const auto bs = lyrics_clock::should_show_interlude_dots(
                break_gap, 15.0);
            check(lyrics_clock::format_interlude_dots_telemetry(bs) ==
                      "Dots: ON | reason=gap | real_end=1 | "
                      "prev=[10.00..12.00] | next=22.00 | raw_span=12.00 | "
                      "eff_gap=10.00 | min=7.00",
                  "12 s instrumental break telemetry exact");
        }

        // Studio Preview line-only start-to-start gap (6.97 s) must stay hidden,
        // including right at the start of the first line; a real >=12 s gap shows.
        {
            Lyrics preview_pause = make_lyrics();
            make_line(preview_pause, 33.56, "helo"); // no end_sec, no word spans
            make_line(preview_pause, 40.53, "next line");
            const auto at_start =
                lyrics_clock::should_show_interlude_dots(preview_pause, 33.56);
            const auto during =
                lyrics_clock::should_show_interlude_dots(preview_pause, 35.0);
            check(!at_start.show && !during.show,
                  "Preview hides dots for 6.97 s line-only start-to-start span");

            Lyrics preview_break = make_lyrics();
            make_line(preview_break, 10.0, "solo");
            make_line(preview_break, 22.0, "after break");
            const auto long_gap =
                lyrics_clock::should_show_interlude_dots(preview_break, 15.0);
            check(long_gap.show && long_gap.gap_qualifies,
                  "Preview shows dots for genuine >=12 s line-only instrumental break");
        }
    }

    // ---- Verse finish / past-line settle helpers ----
    {
        check(near(lyrics_clock::clamp_vocal_end(10.0, 12.10, 12.0), 12.0,
                   1e-6) &&
                  near(lyrics_clock::handoff_span_fill(10.0, 12.10, 12.0, 12.0),
                       1.0, 1e-6) &&
                  near(lyrics_clock::handoff_span_fill(10.0, 12.10, 12.0, 11.5),
                       0.75, 1e-6),
              "fast line last_word overshoot clamps to next.start and reaches 1.0");
        check(lyrics_clock::adaptive_sweep_tau(1.0) ==
                      lyrics_clock::kSweepBaseTauSec &&
                  lyrics_clock::adaptive_sweep_tau(0.20) <
                      lyrics_clock::kSweepBaseTauSec &&
                  lyrics_clock::adaptive_sweep_tau(0.05) <
                      lyrics_clock::adaptive_sweep_tau(0.20) &&
                  lyrics_clock::adaptive_sweep_tau(0.0) <=
                      lyrics_clock::kSweepMinTauSec + 1e-9,
              "adaptive sweep tau tightens under 220 ms remaining");

        // Normalized word/syllable spans: internal syllable gaps are closed
        // so the wipe never freezes mid-word; short inter-word gaps glide.
        {
            std::vector<LyricWord> ws(2);
            ws[0].text = "hel";
            ws[0].start_ms = 1000;
            ws[0].end_ms = 1400;
            LyricSyllable sa;
            sa.text = "hel";
            sa.start_ms = 1000;
            sa.end_ms = 1050;
            LyricSyllable sb;
            sb.text = "lo";
            sb.start_ms = 1300;
            sb.end_ms = 1400;
            ws[0].syllables = {sa, sb};
            ws[1].text = "world";
            ws[1].start_ms = 1700;
            ws[1].end_ms = 1900;
            const auto sp = lyrics_clock::build_word_sweep_spans(ws, 2.5, 2.5);
            check(sp.size() == 2 &&
                      near(sp[0].syllables[0].start_sec, 1.0, 1e-6) &&
                      near(sp[0].syllables[0].end_sec, 1.3, 1e-6) &&
                      near(sp[0].syllables[1].end_sec, 1.4, 1e-6),
                  "syllable gap inside a word is closed");
            check(near(sp[0].end_sec, 1.4, 1e-6) &&
                      near(sp[1].start_sec, 1.7, 1e-6),
                  "long inter-word gap is preserved (word completes)");

            std::vector<LyricWord> short_gap(2);
            short_gap[0].text = "one";
            short_gap[0].start_ms = 1000;
            short_gap[0].end_ms = 1200;
            short_gap[1].text = "two";
            short_gap[1].start_ms = 1300;
            short_gap[1].end_ms = 1500;
            const auto sg =
                lyrics_clock::build_word_sweep_spans(short_gap, 2.0, 2.0);
            check(near(sg[0].end_sec, 1.3, 1e-6),
                  "short inter-word gap bridges for smooth sweep");

            std::vector<LyricWord> broken(2);
            broken[0].text = "bad";
            broken[0].start_ms = 500;
            broken[0].end_ms = 400; // reversed
            broken[1].text = "end";
            broken[1].start_ms = 800;
            broken[1].end_ms = 3000; // overshoots the next line
            const auto br =
                lyrics_clock::build_word_sweep_spans(broken, 2.0, 2.0);
            check(br[0].end_sec > br[0].start_sec &&
                      near(br[1].end_sec, 2.0, 1e-6) &&
                      br[1].syllables.empty(),
                  "bad spans repaired and capped to next line");

            // Spring: monotonic, no overshoot, settles smoothly.
            lyrics_clock::SweepSpring spring{0.0f, 0.0f};
            float prev_x = 0.0f;
            bool monotonic = true, no_overshoot = true;
            for (int k = 0; k < 90; ++k)
            {
                spring = lyrics_clock::sweep_spring_step(
                    spring, 100.0f, 0.0f, 100.0f, 1.0f / 60.0f,
                    lyrics_clock::kSweepBaseTauSec);
                if (spring.x < prev_x - 1e-4f)
                    monotonic = false;
                if (spring.x > 100.001f)
                    no_overshoot = false;
                prev_x = spring.x;
            }
            check(monotonic && no_overshoot && spring.x > 99.5f &&
                      std::isfinite(spring.v),
                  "sweep spring is monotonic, overshoot-free and settles");
        }

        lyrics_clock::LineTransition tr;
        tr.update(7, 3, true, false, 1.0 / 60.0);
        check(tr.finish_t == 1.0f && tr.settle_t == 1.0f && !tr.animating(),
              "active line handoff idle");
        tr.update(7, 3, false, true, 0.0);
        check(tr.animating() && near(tr.finish_t, 0.0, 1e-6) &&
                  near(tr.settle_t, 0.0, 1e-6),
              "active -> past starts finish/settle at zero");
        for (int k = 0; k < 8; ++k)
            tr.update(7, 3, false, true, 0.1);
        check(tr.finish_t > 0.0f && tr.finish_t < 1.0f &&
                  tr.settle_t == 0.0f && tr.animating(),
              "outgoing verse lingers: hold colour/sweep window active");
        tr.update(7, 3, false, true, 0.1); // elapsed 0.9
        check(tr.settle_t == 0.0f, "accent holds before color fade starts");
        tr.update(7, 3, false, true, 0.1); // elapsed 1.0
        const float f_mid = tr.finish_t, s_mid = tr.settle_t;
        check(f_mid > 0.5f && f_mid < 1.0f && s_mid > 0.0f && s_mid < 1.0f,
              "color starts settling after the hold");
        for (int k = 0; k < 6; ++k)
            tr.update(7, 3, false, true, 0.1);
        check(near(tr.finish_t, 1.0, 1e-5) && near(tr.settle_t, 1.0, 1e-5) &&
                  !tr.animating(),
              "finish/settle complete over the linger window");
        // Backward seek / line click bumps epoch: settle resets cleanly.
        tr.update(7, 4, false, true, 0.016);
        check(tr.finish_t == 1.0f && tr.settle_t == 1.0f && !tr.animating(),
              "seek_epoch reset clears finish/settle state cleanly");
        lyrics_clock::LineTransition tr2;
        tr2.update(8, 1, true, false, 0.016);
        tr2.update(8, 1, false, true, 0.016);
        tr2.update(8, 1, true, false, 0.016);
        check(tr2.finish_t == 1.0f && tr2.settle_t == 1.0f && !tr2.animating(),
              "line becoming active again clears handoff animation");
    }

    // ---- Simultaneous verse groups (repeated / identical-start rows) ----
    {
        auto make_lyrics = []() {
            Lyrics lx;
            lx.ok = true;
            lx.synced = true;
            return lx;
        };
        auto add_line = [](Lyrics &lx, int start_ms, const std::string &text,
                           int end_ms = 0, bool words = false) {
            RichLyricLine rl;
            rl.start_ms = start_ms;
            rl.end_ms = end_ms;
            rl.text = text;
            if (words)
            {
                LyricWord w;
                w.start_ms = start_ms;
                w.end_ms = end_ms > start_ms ? end_ms : start_ms + 250;
                w.text = text;
                rl.words.push_back(w);
                rl.has_real_end_times = true;
                rl.is_line_only = false;
            }
            else
            {
                rl.is_line_only = true;
            }
            lx.rich.push_back(std::move(rl));
            lx.times.push_back(start_ms / 1000);
            lx.lines.push_back(text);
        };

        // Sequential distinct starts stay separate groups.
        {
            Lyrics lx = make_lyrics();
            add_line(lx, 1000, "one");
            add_line(lx, 2000, "two");
            add_line(lx, 3000, "three");
            const auto groups = lyrics_clock::line_groups(lx);
            check(groups.size() == 3 && groups[0].first == 0 &&
                      groups[0].last == 0 && groups[1].first == 1 &&
                      groups[1].last == 1 && groups[2].first == 2 &&
                      groups[2].last == 2,
                  "distinct starts form singleton groups");
        }

        // Repeated identical rows sharing a start timestamp are one block.
        {
            Lyrics lx = make_lyrics();
            add_line(lx, 2000, "intro");
            add_line(lx, 114000, "(Addicted to love)");
            add_line(lx, 114000, "(Addicted to love)");
            add_line(lx, 114000, "(Addicted to love)");
            add_line(lx, 114000, "(Addicted to love)");
            add_line(lx, 118000, "And I wonder why");
            const auto groups = lyrics_clock::line_groups(lx);
            check(groups.size() == 3 && groups[0].first == 0 && groups[0].last == 0 &&
                      groups[1].first == 1 && groups[1].last == 4 &&
                      groups[2].first == 5 && groups[2].last == 5,
                  "repeated rows at one start form one group");

            int first = -1, last = -1;
            check(lyrics_clock::line_group_for_index(lx, 4, first, last) &&
                      first == 1 && last == 4,
                  "last duplicate maps back to the whole repeated block");
            check(lyrics_clock::line_group_for_index(lx, 1, first, last) &&
                      first == 1 && last == 4,
                  "first duplicate maps to the same repeated block");
            const auto indices = lyrics_clock::line_group_indices(lx, 3);
            check(indices == std::vector<int>({1, 2, 3, 4}),
                  "group indices expand the repeated block");
            check(!lyrics_clock::line_group_for_index(lx, -1, first, last) &&
                      !lyrics_clock::line_group_for_index(lx, 6, first, last),
                  "out-of-range group lookup fails cleanly");
            check(lyrics_clock::line_group_indices(lx, 99).empty(),
                  "out-of-range group indices are empty");

            // The binary search still selects the last duplicate, and the
            // group lookup recovers every earlier row instead of skipping it.
            std::vector<int> starts;
            for (int i = 0; i < (int)lx.lines.size(); ++i)
                starts.push_back((int)std::lround(
                    lyrics_clock::line_start_sec(lx, i) * 1000.0));
            const int active = lyrics_clock::active_line_binary_search(starts, 114000);
            check(active == 4, "duplicate start resolves to the last duplicate");
            int gf = active, gl = active;
            check(lyrics_clock::line_group_for_index(lx, active, gf, gl) &&
                      gf == 1 && gl == 4,
                  "resolved duplicate expands to the full repeated block");

            // The sweep for the block stays alive until the next distinct line.
            check(near(lyrics_clock::effective_line_end_sec(lx, 1), 118.3, 1e-6),
                  "repeated block sweeps until the next distinct line");
            check(lyrics_clock::inferred_line_end_sec(lx, 2) > 114.0 &&
                      lyrics_clock::inferred_line_end_sec(lx, 2) <= 118.0,
                  "row end inference skips duplicate starts");
        }

        // Millisecond line starts stay distinct (no whole-second collapse).
        {
            Lyrics lx = make_lyrics();
            add_line(lx, 59310, "first");
            add_line(lx, 59738, "second");
            add_line(lx, 60010, "third");
            const auto groups = lyrics_clock::line_groups(lx);
            check(groups.size() == 3,
                  "sub-second distinct starts are not collapsed into one group");
            check(near(lyrics_clock::line_start_sec(lx, 0), 59.31, 1e-9) &&
                      near(lyrics_clock::line_start_sec(lx, 1), 59.738, 1e-9) &&
                      near(lyrics_clock::line_start_sec(lx, 2), 60.01, 1e-9),
                  "millisecond line starts survive line_start_sec");
        }

        // Word-timed simultaneous rows: overlapping intervals group, touching
        // intervals with a shared start still group.
        {
            Lyrics lx = make_lyrics();
            add_line(lx, 10000, "duet one", 14000, true);
            add_line(lx, 12000, "duet two", 16000, true);
            add_line(lx, 20000, "after duet", 22000, true);
            const auto dg = lyrics_clock::line_groups(lx);
            check(dg.size() == 2 && dg[0].first == 0 && dg[0].last == 1 &&
                      dg[1].first == 2 && dg[1].last == 2,
                  "overlapping duet intervals form one group");
            check(near(lyrics_clock::effective_line_end_sec(lx, 0), 20.0, 1e-6),
                  "duet group sweep extends to the next distinct group");

            Lyrics tiny = make_lyrics();
            add_line(tiny, 5000, "tiny one", 5010, true);
            add_line(tiny, 5040, "tiny two", 5600, true);
            check(lyrics_clock::line_groups(tiny).size() == 1,
                  "touching intervals within the shared-start epsilon group");

            Lyrics split = make_lyrics();
            add_line(split, 10000, "break one", 12000, true);
            add_line(split, 12000, "break two", 14000, true);
            check(lyrics_clock::line_groups(split).size() == 2,
                  "back-to-back distinct starts stay separate");
        }

        // End-to-end: duplicate start rows at whole seconds are grouped, and
        // every row becomes reachable within one seek epoch.
        {
            Lyrics lx = make_lyrics();
            add_line(lx, 16000, "I only call when I'm alone");
            add_line(lx, 17000, "I only call when I'm alone");
            add_line(lx, 17000, "I only call when I'm alone");
            add_line(lx, 23000, "I only call when I'm alone");
            lyrics_clock::ProgressLatch latch;
            const lyrics_clock::LyricProgress at17 =
                latch.update(3, 1, {2, -1, -1, 0.0f});
            check(at17.line == 2, "latch advances to the duplicate row");
            int gf = at17.line, gl = at17.line;
            check(lyrics_clock::line_group_for_index(lx, at17.line, gf, gl) &&
                      gf == 1 && gl == 2,
                  "the earlier repeated row is lit with the latched one");
            const auto at23 = latch.update(3, 1, {3, -1, -1, 0.0f});
            check(at23.line == 3 &&
                      lyrics_clock::line_group_for_index(lx, at23.line, gf, gl) &&
                      gf == 3 && gl == 3,
                  "the next distinct verse is its own group");
        }
    }

    if (testutil::failures == 0)
        std::printf("align: all checks passed\n");
    return testutil::failures == 0 ? 0 : 1;
}
