// Stress the worker registry: spawn many short tasks from one thread while
// they finish concurrently. This used to deadlock when a worker published its
// `finished` flag before releasing the registry mutex, because spawn() joined
// it from inside that same mutex.

#include "frame_profile.h"
#include "tasks.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

// ThreadSanitizer makes creating tens of thousands of short-lived threads
// extremely slow. Keep the normal/ASan stress count, but shrink the TSan run
// so the watchdog measures a deadlock rather than sanitizer overhead.
#if defined(__SANITIZE_THREAD__)
#define CF_STRESS_TASKS 2000
#elif defined(__has_feature)
#if __has_feature(thread_sanitizer)
#define CF_STRESS_TASKS 2000
#else
#define CF_STRESS_TASKS 20000
#endif
#else
#define CF_STRESS_TASKS 20000
#endif

int main()
{
    auto check = [](bool ok, const char *what) {
        if (!ok)
        {
            std::fprintf(stderr, "test_tasks failed: %s\n", what);
            std::fflush(stderr);
            std::_Exit(3);
        }
    };

    // A real deadlock still fails the test, just after a generous window.
    constexpr int kWatchdogTicks = 1200; // 1200 * 25 ms = 30 s
    std::atomic<bool> done{false};
    std::thread watchdog([&done]() {
        for (int i = 0; i < kWatchdogTicks; ++i)
        {
            if (done.load(std::memory_order_acquire))
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        std::fputs("tasks stress test timed out (possible deadlock)\n", stderr);
        std::fflush(stderr);
        std::_Exit(2);
    });

    // The frame profiler is disabled until enabled and records bounded rings.
    {
        frame_profile::Profiler prof{
        };
        check(!prof.active(), "frame profiler starts disabled");
        frame_profile::Sample s{};
        s.total_ms = 100.0f;
        s.work_ms = 100.0f;
        check(!prof.record(s), "disabled profiler ignores samples");
        check(prof.iterations() == 0 && prof.spike_count() == 0,
              "disabled profiler stays empty");
        check(prof.report().find("disabled") != std::string::npos,
              "disabled profiler report explains how to enable");

        prof.enable(20.0);
        frame_profile::Sample normal{};
        normal.iteration = 1;
        normal.total_ms = 10.0f;
        normal.wait_ms = 5.0f;
        normal.work_ms = 5.0f;
        normal.rendered = 1;
        normal.interval_ms = 16.0f;
        normal.budget_ms = 16.0f;
        check(!prof.record(normal), "normal frame is not a spike");

        frame_profile::Sample slow_work{};
        slow_work.iteration = 2;
        slow_work.total_ms = 45.0f;
        slow_work.wait_ms = 5.0f;
        slow_work.work_ms = 40.0f;
        slow_work.rendered = 1;
        slow_work.interval_ms = 16.0f;
        slow_work.budget_ms = 16.0f;
        const std::string context =
            "tab: Studio\nworker #3 studio-analyze elapsed=3000ms\ncontext-tail";
        check(prof.record(slow_work, context.c_str()), "slow work records a spike");
        check(prof.slow_events() == 1, "slow event count increments");
        const frame_profile::Spike *newest = prof.recent_spike(0);
        check(newest && newest->reason == 1 &&
                  newest->sample.iteration == slow_work.iteration &&
                  std::string(newest->context).find("studio-analyze") != std::string::npos,
              "slow work spike stores context and reason");
        check(std::string(newest->context).size() < frame_profile::kContextBytes,
              "spike context is bounded");

        frame_profile::Sample idle_safety{};
        idle_safety.iteration = 3;
        idle_safety.total_ms = 4000.0f;
        idle_safety.wait_ms = 3998.0f;
        idle_safety.work_ms = 2.0f;
        idle_safety.rendered = 1;
        idle_safety.interval_ms = 4000.0f;
        idle_safety.budget_ms = 1000.0f;
        check(!prof.record(idle_safety), "idle safety interval is not a missed frame");

        frame_profile::Sample slow_gap{};
        slow_gap.iteration = 4;
        slow_gap.total_ms = 30.0f;
        slow_gap.wait_ms = 20.0f;
        slow_gap.work_ms = 10.0f;
        slow_gap.rendered = 1;
        slow_gap.interval_ms = 150.0f;
        slow_gap.budget_ms = 33.0f;
        check(prof.record(slow_gap), "missed render interval records a spike");
        newest = prof.recent_spike(0);
        check(newest && newest->reason == 2 && newest->sample.interval_ms > 100.0f,
              "interval spike has interval reason");

        // Both conditions at once.
        frame_profile::Sample both = slow_gap;
        both.iteration = 5;
        both.work_ms = 50.0f;
        check(prof.record(both), "work + interval records a spike");
        newest = prof.recent_spike(0);
        check(newest && newest->reason == 3, "combined spike has both reasons");

        // Ring stays bounded and newest-first ordering is preserved.
        for (int i = 0; i < 40; ++i)
        {
            frame_profile::Sample s2 = slow_work;
            s2.iteration = (uint64_t)(10 + i);
            prof.record(s2, context.c_str());
        }
        check(prof.spike_count() == frame_profile::kSpikeSamples,
              "spike ring is bounded");
        check(prof.iterations() == 45, "all iterations counted");
        newest = prof.recent_spike(0);
        check(newest && newest->sample.iteration == 49,
              "recent_spike(0) is newest");
        check(prof.recent_spike(frame_profile::kSpikeSamples) == nullptr,
              "spike ring rejects out-of-range index");
        const std::string rep = prof.report();
        check(rep.find("work_ms histogram") != std::string::npos &&
                  rep.find("slow events: showing") != std::string::npos &&
                  rep.find("studio-analyze") != std::string::npos,
              "report includes histogram, spikes and context");
    }

    // Active worker snapshot sees a running worker and drops it when done.
    {
        std::atomic<bool> started{false};
        std::atomic<bool> release{false};
        tasks::spawn("active-snapshot-test", [&]() {
            started.store(true, std::memory_order_release);
            while (!release.load(std::memory_order_acquire))
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
        });
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (!started.load(std::memory_order_acquire) &&
               std::chrono::steady_clock::now() < deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        bool found_active = false;
        for (const auto &w : tasks::active_snapshot())
            if (w.active && w.name == "active-snapshot-test")
                found_active = true;
        check(found_active, "active_snapshot lists running named worker");
        release.store(true, std::memory_order_release);
        const auto done_deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (tasks::active_count() > 0 &&
               std::chrono::steady_clock::now() < done_deadline)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        check(tasks::active_count() == 0, "test worker exits");
        bool still_active = false;
        for (const auto &w : tasks::active_snapshot())
            if (w.name == "active-snapshot-test")
                still_active = true;
        check(!still_active, "active_snapshot drops completed worker");
    }

    for (int i = 0; i < CF_STRESS_TASKS; ++i)
        tasks::spawn([]() {});

    tasks::shutdown();
    done.store(true, std::memory_order_release);
    watchdog.join();

    std::puts("tasks stress test: ok");
    return 0;
}
