#include "loudness.h"
#include "test_util.h"
using testutil::check;

#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace fs = std::filesystem;

static bool close_to(double a, double b, double eps = 1e-6)
{
    return std::fabs(a - b) <= eps;
}

static void write_test_wav(const fs::path &path)
{
    const int rate = 44100;
    const int seconds = 2;
    const int frames = rate * seconds;
    std::vector<signed char> raw;
    const unsigned data_size = (unsigned)(frames * 2);
    const unsigned riff_size = 36 + data_size;
    auto put32 = [&](unsigned v) {
        raw.push_back((signed char)(v & 0xFF));
        raw.push_back((signed char)((v >> 8) & 0xFF));
        raw.push_back((signed char)((v >> 16) & 0xFF));
        raw.push_back((signed char)((v >> 24) & 0xFF));
    };
    auto put16 = [&](unsigned v) {
        raw.push_back((signed char)(v & 0xFF));
        raw.push_back((signed char)((v >> 8) & 0xFF));
    };
    auto text = [&](const char *s) {
        while (*s)
            raw.push_back((signed char)*s++);
    };
    text("RIFF"); put32(riff_size); text("WAVE");
    text("fmt "); put32(16); put16(1); put16(1); put32((unsigned)rate);
    put32((unsigned)rate * 2); put16(2); put16(16);
    text("data"); put32(data_size);
    const double pi = 3.14159265358979323846;
    for (int i = 0; i < frames; ++i)
    {
        const double sample = std::sin(2.0 * pi * 1000.0 * i / rate) * 0.25;
        const int v = (int)std::lround(sample * 32767.0);
        put16((unsigned)(v & 0xFFFF));
    }
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write((const char *)raw.data(), (std::streamsize)raw.size());
}

int main()
{
    // Parser: the full summary block from ffmpeg ebur128=peak=true.
    {
        const std::string sample =
            "[Parsed_ebur128_0 @ 000001] Summary:\n"
            "  Integrated loudness:\n"
            "    I:          -8.6 LUFS\n"
            "    Threshold: -18.8 LUFS\n"
            "  Loudness range:\n"
            "    LRA:         7.3 LU\n"
            "    Threshold: -28.7 LUFS\n"
            "    LRA low:   -14.3 LUFS\n"
            "    LRA high:   -7.0 LUFS\n"
            "  True peak:\n"
            "    Peak:        2.1 dBFS\n";
        loudness::Measurement m;
        check(loudness::parse_ebur128_summary(sample, m), "parse summary");
        check(m.ok && close_to(m.integrated_lufs, -8.6) &&
                  close_to(m.true_peak_db, 2.1) && close_to(m.lra_lu, 7.3),
              "summary values");
        check(!loudness::parse_ebur128_summary("no summary here", m),
              "missing summary rejected");
        const std::string bad =
            "Summary:\n"
            "  Integrated loudness:\n"
            "    I: -inf LUFS\n"
            "  True peak:\n"
            "    Peak: -inf dBFS\n";
        check(!loudness::parse_ebur128_summary(bad, m),
              "non-finite summary rejected");
    }

    // Gain: target minus integrated loudness, peak-limited and boost/cut-clamped.
    {
        loudness::Measurement m;
        m.ok = true;
        m.integrated_lufs = -8.6;
        m.true_peak_db = 2.1;
        loudness::Gain g = loudness::compute_gain(m, -16.0, -1.5, 12.0, 30.0);
        check(g.available && close_to(g.gain_db, -7.4) && !g.peak_limited &&
                  !g.range_limited,
              "normalization cut");

        loudness::Measurement quiet;
        quiet.ok = true;
        quiet.integrated_lufs = -33.1;
        quiet.true_peak_db = -30.1;
        g = loudness::compute_gain(quiet, -16.0, -1.5, 12.0, 30.0);
        check(g.available && close_to(g.gain_db, 12.0) && g.range_limited &&
                  !g.peak_limited,
              "normalization boost clamped");

        loudness::Measurement peaky;
        peaky.ok = true;
        peaky.integrated_lufs = -16.0;
        peaky.true_peak_db = -1.0;
        g = loudness::compute_gain(peaky, -14.0, -1.5, 12.0, 30.0);
        check(g.available && close_to(g.gain_db, -0.5) && g.peak_limited,
              "normalization peak-limited");

        loudness::Measurement dynamic;
        dynamic.ok = true;
        dynamic.integrated_lufs = -3.0;
        dynamic.true_peak_db = -3.0;
        g = loudness::compute_gain(dynamic, -16.0, 0.0, 12.0, 10.0);
        check(g.available && close_to(g.gain_db, -10.0) && g.range_limited,
              "normalization cut clamped");

        loudness::Measurement invalid;
        check(!loudness::compute_gain(invalid, -16.0, -1.5, 12.0, 30.0).available,
              "unmeasured track has no gain");
    }

    // Gain ramps move monotonically and settle without overshoot.
    {
        double g = 0.0;
        bool monotonic = true;
        for (int i = 0; i < 100; ++i)
        {
            const double prev = g;
            g = loudness::smooth_gain_step(g, -7.0, 0.02);
            if (g > prev + 1e-9 || g < -7.0 - 1e-9)
                monotonic = false;
        }
        check(monotonic, "gain ramp monotonic without overshoot");
        check(g < -6.0 && g > -7.0, "gain ramp settles towards target in 2 s");
        check(loudness::smooth_gain_step(3.0, 0.0, 0.0) == 3.0,
              "zero-dt gain step unchanged");
        double d = -4.0;
        for (int i = 0; i < 200; ++i)
            d = loudness::smooth_gain_step(d, 0.0, 0.02);
        check(std::fabs(d) < 0.05, "gain ramp-down reaches unity");
    }

    // Cache round-trip and stale local-file detection.
    fs::path root = testutil::make_config_dir("crossfade-loudness-test");
    loudness::clear_memory_cache();
    {
        loudness::Measurement m;
        m.ok = true;
        m.integrated_lufs = -12.25;
        m.true_peak_db = -1.75;
        m.lra_lu = 5.5;
        m.audio_bytes = 12345;
        m.measured_at = 1700000000;
        check(loudness::write_cache_entry("abcdefghijk", m), "write cache");
        check(fs::exists(loudness::cache_file_path("abcdefghijk")), "cache file exists");
        loudness::Measurement got;
        check(loudness::read_cache_entry("abcdefghijk", "", got) && got.ok &&
                  close_to(got.integrated_lufs, -12.25) &&
                  close_to(got.true_peak_db, -1.75) &&
                  got.audio_bytes == 12345,
              "cache round-trip");
        check(loudness::has_measurement("abcdefghijk"), "memory/disk cache hit");

        const fs::path wav = root / "tone.wav";
        write_test_wav(wav);
        check(!loudness::read_cache_entry("abcdefghijk", wav.string(), got),
              "stale cache rejected after file size change");
        m.audio_bytes = (long long)fs::file_size(wav);
        check(loudness::write_cache_entry("abcdefghijk", m), "rewrite cache bytes");
        check(loudness::read_cache_entry("abcdefghijk", wav.string(), got),
              "matching file bytes accepted");
    }

    // Real ffmpeg ebur128 measurement when available (Linux dev boxes and CI
    // runners that ship ffmpeg; skipped cleanly elsewhere).
    if (loudness::ffmpeg_available())
    {
        const fs::path wav = root / "measure.wav";
        write_test_wav(wav);
        loudness::Measurement m;
        std::string err;
        const bool measured = loudness::measure_file(wav.string(), m, &err);
        const std::string measured_msg = "ffmpeg ebur128 measurement: " + err;
        check(measured, measured_msg.c_str());
        check(m.ok && std::isfinite(m.integrated_lufs) && m.integrated_lufs < 0.0 &&
                  std::isfinite(m.true_peak_db) && m.true_peak_db < 0.0 &&
                  m.audio_bytes == (long long)fs::file_size(wav),
              "measured loudness values");
        check(loudness::ensure_measured("measure-tone-id", wav.string()),
              "ensure_measured caches a real measurement");
        check(fs::exists(loudness::cache_file_path("measure-tone-id")),
              "ensure_measured wrote cache");
        const loudness::Gain g = loudness::gain_for_track("measure-tone-id");
        check(g.available && std::isfinite(g.gain_db), "measured track gain available");
        check(loudness::has_measurement("measure-tone-id", wav.string()),
              "measurement cache hit");
    }

    std::error_code ec;
    fs::remove_all(root, ec);
    if (testutil::failures == 0)
        std::printf("loudness: all checks passed\n");
    return testutil::failures == 0 ? 0 : 1;
}
