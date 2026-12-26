#pragma once

// Lightweight main-loop frame telemetry. The profiler is intentionally
// header-only and disabled until enable() is called: when disabled every hook
// in the app is a single predictable branch around a timestamp call.
//
// record() is single-threaded (main loop only). Diagnostics reads the report
// on the main thread, so the hot path takes no locks and performs no
// allocations or file I/O.

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace frame_profile
{

static constexpr int kRecentSamples = 512;
static constexpr int kSpikeSamples = 24;
static constexpr size_t kContextBytes = 1024;

enum Flag : uint8_t
{
    FlagRendered = 1u << 0,
    FlagHidden = 1u << 1,
    FlagPlaying = 1u << 2,
    FlagLowPower = 1u << 3,
    FlagAutosync = 1u << 4,
    FlagVideo = 1u << 5,
};

struct Sample
{
    uint64_t iteration = 0;
    uint64_t time_ms = 0; // steady-clock epoch milliseconds at loop start

    // Top-level loop partitions. `total_ms` includes intentional event wait;
    // `work_ms` excludes `wait_ms` and is what the profiler thresholds.
    float total_ms = 0.0f;
    float wait_ms = 0.0f;
    float wait_requested_ms = 0.0f;
    float pre_ms = 0.0f;
    float event_ms = 0.0f;
    float housekeeping_ms = 0.0f;
    float render_ms = 0.0f;
    float work_ms = 0.0f;

    // Render details. texture/video are nested inside ui/render and are
    // reported separately so slow uploads are not confused with widget build.
    float ui_ms = 0.0f;
    float texture_ms = 0.0f;
    float video_ms = 0.0f;
    float gl_draw_ms = 0.0f;
    float swap_ms = 0.0f;
    float pre_poll_ms = 0.0f;
    float newframe_ms = 0.0f;
    float backdrop_ms = 0.0f;
    float widgets_ms = 0.0f;
    float poll_ms = 0.0f;

    // Pacing. interval_ms is the distance from the previous rendered frame.
    float interval_ms = 0.0f;
    float budget_ms = 0.0f;
    float loop_gap_ms = 0.0f; // previous finish -> this loop start (trace overhead)

    uint8_t rendered = 0;
    uint8_t flags = 0;
    uint32_t event_type = 0; // SDL event type returned by WaitEventTimeout (0 = timeout)
};

struct Spike
{
    Sample sample;
    uint8_t reason = 0; // 1 = slow work, 2 = slow render interval, 3 = both
    char context[kContextBytes] = {0};
};

class Profiler
{
public:
    Profiler() = default;

    void enable(double spike_threshold_ms = 34.0)
    {
        active_ = true;
        spike_threshold_ms_ = std::max(1.0, spike_threshold_ms);
        reset();
    }

    bool active() const { return active_; }
    double spike_threshold_ms() const { return spike_threshold_ms_; }

    bool record(const Sample &sample, const char *spike_context = nullptr)
    {
        if (!active_)
            return false;

        ++iterations_;
        last_sample_ = sample;
        last_sample_valid_ = true;
        if (sample.rendered)
            ++rendered_frames_;

        recent_[recent_head_] = sample;
        recent_head_ = (recent_head_ + 1) % kRecentSamples;
        if (recent_count_ < kRecentSamples)
            ++recent_count_;
        if (sample.rendered)
        {
            recent_rendered_[rendered_head_] = sample;
            rendered_head_ = (rendered_head_ + 1) % kRecentSamples;
            if (rendered_count_ < kRecentSamples)
                ++rendered_count_;
        }

        max_work_ms_ = std::max(max_work_ms_, sample.work_ms);
        max_render_ms_ = std::max(max_render_ms_, sample.render_ms);
        if (sample.rendered)
            max_interval_ms_ = std::max(max_interval_ms_, sample.interval_ms);
        max_wait_ms_ = std::max(max_wait_ms_, sample.wait_ms);
        max_phase_ms_[0] = std::max(max_phase_ms_[0], sample.pre_ms);
        max_phase_ms_[1] = std::max(max_phase_ms_[1], sample.event_ms);
        max_phase_ms_[2] = std::max(max_phase_ms_[2], sample.housekeeping_ms);
        max_phase_ms_[3] = std::max(max_phase_ms_[3], sample.ui_ms);
        max_phase_ms_[4] = std::max(max_phase_ms_[4], sample.texture_ms);
        max_phase_ms_[5] = std::max(max_phase_ms_[5], sample.video_ms);
        max_phase_ms_[6] = std::max(max_phase_ms_[6], sample.gl_draw_ms);
        max_phase_ms_[7] = std::max(max_phase_ms_[7], sample.swap_ms);

        work_bucket_[work_bucket(sample.work_ms)]++;
        if (sample.total_ms > max_total_ms_)
            max_total_ms_ = sample.total_ms;

        const bool slow_work = sample.work_ms >= (float)spike_threshold_ms_;
        // Idle/safety frames intentionally have 1-5 s budgets; missed-frame
        // checks only make sense on an active render cadence.
        const bool active_cadence =
            sample.budget_ms > 0.0f && sample.budget_ms <= 250.0f;
        const bool slow_interval =
            sample.rendered && active_cadence &&
            sample.interval_ms >=
                std::max((float)spike_threshold_ms_, sample.budget_ms * 1.5f);
        if (!slow_work && !slow_interval)
            return false;

        ++slow_events_;
        if (slow_work && sample.work_ms > max_slow_work_ms_)
            max_slow_work_ms_ = sample.work_ms;
        if (slow_interval && sample.interval_ms > max_slow_interval_ms_)
            max_slow_interval_ms_ = sample.interval_ms;

        Spike &spike = spikes_[spike_head_];
        spike.sample = sample;
        spike.reason = (uint8_t)((slow_work ? 1 : 0) | (slow_interval ? 2 : 0));
        if (spike_context && *spike_context)
        {
            std::strncpy(spike.context, spike_context, kContextBytes - 1);
            spike.context[kContextBytes - 1] = '\0';
        }
        else
        {
            spike.context[0] = '\0';
        }
        spike_head_ = (spike_head_ + 1) % kSpikeSamples;
        if (spike_count_ < kSpikeSamples)
            ++spike_count_;
        return true;
    }

    uint64_t iterations() const { return iterations_; }
    uint64_t rendered_frames() const { return rendered_frames_; }
    uint64_t slow_events() const { return slow_events_; }

    const std::array<Spike, kSpikeSamples> &spikes() const { return spikes_; }
    int spike_count() const { return spike_count_; }
    int spike_head() const { return spike_head_; }

    // Newest spike first; index 0 is the most recent.
    const Spike *recent_spike(int index) const
    {
        if (index < 0 || index >= spike_count_)
            return nullptr;
        const int pos = (spike_head_ - 1 - index + kSpikeSamples * 2) % kSpikeSamples;
        return &spikes_[(size_t)pos];
    }

    std::string report() const
    {
        if (!active_)
            return "disabled (set P100_FRAME_TRACE=1 to enable)\n";

        auto recent_values = [&](int mode, bool rendered_ring) {
            std::vector<double> values;
            const int count = rendered_ring ? rendered_count_ : recent_count_;
            values.reserve((size_t)count);
            for (int i = 0; i < count; ++i)
            {
                const Sample &s = rendered_ring ? recent_rendered_[i] : recent_[i];
                switch (mode)
                {
                case 0: values.push_back(s.work_ms); break;
                case 1: values.push_back(s.render_ms); break;
                case 2:
                    if (s.budget_ms > 0.0f && s.budget_ms <= 250.0f)
                        values.push_back(s.interval_ms);
                    break;
                case 3:
                    if (s.budget_ms > 0.0f && s.budget_ms <= 250.0f)
                        values.push_back(s.wait_ms);
                    break;
                case 4: values.push_back(s.ui_ms); break;
                case 5: values.push_back(s.texture_ms); break;
                case 6: values.push_back(s.video_ms); break;
                case 7: values.push_back(s.gl_draw_ms); break;
                case 8: values.push_back(s.swap_ms); break;
                case 9: values.push_back(s.pre_poll_ms); break;
                case 10: values.push_back(s.newframe_ms); break;
                case 11: values.push_back(s.backdrop_ms); break;
                case 12: values.push_back(s.widgets_ms); break;
                case 13: values.push_back(s.poll_ms); break;
                default: break;
                }
            }
            std::sort(values.begin(), values.end());
            return values;
        };
        auto pct = [](const std::vector<double> &v, double p) -> double {
            if (v.empty())
                return 0.0;
            const double idx = p * (double)(v.size() - 1);
            const size_t lo = (size_t)std::floor(idx);
            const size_t hi = std::min(v.size() - 1, lo + 1);
            const double frac = idx - (double)lo;
            return v[lo] * (1.0 - frac) + v[hi] * frac;
        };
        auto row = [&](const char *name, const std::vector<double> &v) {
            char buf[192];
            std::snprintf(buf, sizeof(buf),
                          "  %-16s p50=%6.2f p95=%6.2f p99=%6.2f max=%7.2f ms  n=%zu\n",
                          name, pct(v, 0.50), pct(v, 0.95), pct(v, 0.99),
                          v.empty() ? 0.0 : v.back(), v.size());
            return std::string(buf);
        };

        const auto work = recent_values(0, true);
        const auto render = recent_values(1, true);
        const auto interval = recent_values(2, true);
        const auto wait = recent_values(3, true);
        const auto ui = recent_values(4, true);
        const auto texture = recent_values(5, true);
        const auto video = recent_values(6, true);
        const auto gl_draw = recent_values(7, true);
        const auto swap = recent_values(8, true);
        const auto pre_poll = recent_values(9, true);
        const auto newframe = recent_values(10, true);
        const auto backdrop = recent_values(11, true);
        const auto widgets = recent_values(12, true);
        const auto poll = recent_values(13, true);

        std::string out;
        char line[256];
        std::snprintf(line, sizeof(line),
                      "enabled threshold=%.1f ms | iterations=%llu rendered=%llu slow=%llu\n",
                      spike_threshold_ms_, (unsigned long long)iterations_,
                      (unsigned long long)rendered_frames_,
                      (unsigned long long)slow_events_);
        out += line;
        std::snprintf(line, sizeof(line),
                      "recent window: %d iterations, %d rendered frames | last=%s\n",
                      recent_count_, rendered_count_,
                      last_sample_valid_ ? "recorded" : "none");
        out += line;
        out += row("work", work);
        out += row("render", render);
        out += row("frame_interval", interval);
        out += row("wait", wait);
        out += row("ui_build", ui);
        out += row("texture", texture);
        out += row("video", video);
        out += row("newframe", newframe);
        out += row("backdrop", backdrop);
        out += row("widgets", widgets);
        out += row("polls", poll);
        out += row("pre_poll", pre_poll);
        out += row("gl_draw", gl_draw);
        out += row("swap", swap);
        std::snprintf(line, sizeof(line),
                      "recent phase max: pre=%.2f event=%.2f house=%.2f ui=%.2f "
                      "texture=%.2f video=%.2f gl_draw=%.2f swap=%.2f ms\n",
                      max_phase_ms_[0], max_phase_ms_[1], max_phase_ms_[2],
                      max_phase_ms_[3], max_phase_ms_[4], max_phase_ms_[5],
                      max_phase_ms_[6], max_phase_ms_[7]);
        out += line;
        std::snprintf(line, sizeof(line),
                      "all-time max: work=%.2f render=%.2f interval=%.2f wait=%.2f "
                      "total=%.2f | slow max work=%.2f interval=%.2f ms\n",
                      max_work_ms_, max_render_ms_, max_interval_ms_, max_wait_ms_,
                      max_total_ms_, max_slow_work_ms_, max_slow_interval_ms_);
        out += line;

        static const float kEdges[] = {1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 33.0f,
                                       50.0f, 100.0f, 250.0f, 500.0f, 1000.0f};
        char hist[512];
        int pos = std::snprintf(hist, sizeof(hist), "work_ms histogram:");
        for (size_t i = 0; i < sizeof(kEdges) / sizeof(kEdges[0]); ++i)
        {
            const int n = pos < (int)sizeof(hist) - 24
                              ? std::snprintf(hist + pos, sizeof(hist) - (size_t)pos,
                                              " <=%.0f:%llu", (double)kEdges[i],
                                              (unsigned long long)work_bucket_[i])
                              : 0;
            if (n > 0)
                pos += n;
        }
        if (pos < (int)sizeof(hist) - 24)
            std::snprintf(hist + pos, sizeof(hist) - (size_t)pos, " >1000:%llu",
                          (unsigned long long)work_bucket_[11]);
        out += hist;
        out += "\n";

        const int tail = std::min(recent_count_, 40);
        if (tail > 0)
        {
            out += "recent iterations (newest first):\n";
            for (int i = 0; i < tail; ++i)
            {
                const int pos = (recent_head_ - 1 - i + kRecentSamples * 2) % kRecentSamples;
                const Sample &s = recent_[(size_t)pos];
                std::snprintf(line, sizeof(line),
                              "  iter=%llu t=%llu rendered=%u flags=0x%02x event=0x%x "
                              "budget=%.0f total=%.2f loop_gap=%.2f work=%.2f wait=%.2f "
                              "req=%.0f pre=%.2f event_ms=%.2f house=%.2f render=%.2f "
                              "interval=%.2f ui=%.2f swap=%.2f ms\n",
                              (unsigned long long)s.iteration,
                              (unsigned long long)s.time_ms, (unsigned)s.rendered,
                              (unsigned)s.flags, (unsigned)s.event_type,
                              (double)s.budget_ms, s.total_ms,
                              s.loop_gap_ms, s.work_ms, s.wait_ms,
                              (double)s.wait_requested_ms, s.pre_ms,
                              s.event_ms, s.housekeeping_ms, s.render_ms,
                              s.interval_ms, s.ui_ms, s.swap_ms);
                out += line;
            }
        }

        if (spike_count_ == 0)
        {
            out += "slow events: (none)\n";
            return out;
        }
        std::snprintf(line, sizeof(line), "slow events: showing newest %d\n", spike_count_);
        out += line;
        for (int i = 0; i < spike_count_; ++i)
        {
            const Spike *sp = recent_spike(i);
            if (!sp)
                continue;
            const Sample &s = sp->sample;
            std::snprintf(line, sizeof(line),
                          "--- slow #%d reason=%u iter=%llu steady_ms=%llu event=0x%x "
                          "flags=0x%02x rendered=%u\n",
                          i + 1, (unsigned)sp->reason,
                          (unsigned long long)s.iteration,
                          (unsigned long long)s.time_ms, (unsigned)s.event_type,
                          (unsigned)s.flags, (unsigned)s.rendered);
            out += line;
            std::snprintf(line, sizeof(line),
                          "    total=%.2f work=%.2f wait=%.2f pre=%.2f event=%.2f "
                          "house=%.2f render=%.2f budget=%.2f interval=%.2f ms\n",
                          s.total_ms, s.work_ms, s.wait_ms, s.pre_ms, s.event_ms,
                          s.housekeeping_ms, s.render_ms, s.budget_ms, s.interval_ms);
            out += line;
            std::snprintf(line, sizeof(line),
                          "    render: ui=%.2f texture=%.2f video=%.2f gl_draw=%.2f "
                          "swap=%.2f ms\n",
                          s.ui_ms, s.texture_ms, s.video_ms, s.gl_draw_ms, s.swap_ms);
            out += line;
            if (sp->context[0])
                out += sp->context;
            out += "\n";
        }
        return out;
    }

private:
    static int work_bucket(float ms)
    {
        static const float kEdges[] = {1.0f, 2.0f, 4.0f, 8.0f, 16.0f, 33.0f,
                                       50.0f, 100.0f, 250.0f, 500.0f, 1000.0f};
        for (int i = 0; i < 11; ++i)
            if (ms <= kEdges[i])
                return i;
        return 11;
    }

    void reset()
    {
        iterations_ = 0;
        rendered_frames_ = 0;
        slow_events_ = 0;
        recent_head_ = 0;
        recent_count_ = 0;
        rendered_head_ = 0;
        rendered_count_ = 0;
        spike_head_ = 0;
        spike_count_ = 0;
        max_total_ms_ = 0.0f;
        max_work_ms_ = 0.0f;
        max_render_ms_ = 0.0f;
        max_interval_ms_ = 0.0f;
        max_wait_ms_ = 0.0f;
        max_slow_work_ms_ = 0.0f;
        max_slow_interval_ms_ = 0.0f;
        max_phase_ms_ = {};
        work_bucket_ = {};
        last_sample_valid_ = false;
        for (Spike &spike : spikes_)
            spike = Spike{};
    }

    bool active_ = false;
    double spike_threshold_ms_ = 34.0;

    uint64_t iterations_ = 0;
    uint64_t rendered_frames_ = 0;
    uint64_t slow_events_ = 0;
    float max_total_ms_ = 0.0f;
    float max_work_ms_ = 0.0f;
    float max_render_ms_ = 0.0f;
    float max_interval_ms_ = 0.0f;
    float max_wait_ms_ = 0.0f;
    float max_slow_work_ms_ = 0.0f;
    float max_slow_interval_ms_ = 0.0f;
    std::array<float, 8> max_phase_ms_{};
    std::array<uint64_t, 12> work_bucket_{};

    std::array<Sample, kRecentSamples> recent_{};
    int recent_head_ = 0;
    int recent_count_ = 0;
    std::array<Sample, kRecentSamples> recent_rendered_{};
    int rendered_head_ = 0;
    int rendered_count_ = 0;
    Sample last_sample_{};
    bool last_sample_valid_ = false;

    std::array<Spike, kSpikeSamples> spikes_{};
    int spike_head_ = 0;
    int spike_count_ = 0;
};

} // namespace frame_profile
