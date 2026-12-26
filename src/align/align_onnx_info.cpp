#include "align_onnx.h"
#include "align_onnx_internal.h"
#include "align_pipeline.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <mutex>
#include <thread>

namespace align
{
std::mutex g_provider_mutex;
std::string g_last_provider = "CPU";
std::atomic<bool> g_require_gpu{false};

void set_last_provider(const std::string &p)
{
    std::lock_guard<std::mutex> lock(g_provider_mutex);
    g_last_provider = p;
}

void set_require_gpu(bool strict)
{
    g_require_gpu.store(strict, std::memory_order_release);
}

bool require_gpu()
{
    return g_require_gpu.load(std::memory_order_acquire);
}

std::string get_last_provider()
{
    std::lock_guard<std::mutex> lock(g_provider_mutex);
    return g_last_provider;
}

void log_line(const std::string &msg)
{
    std::fprintf(stderr, "[crossfade-align] %s\n", msg.c_str());
    std::fflush(stderr);
}

bool onnx_sync_compiled()
{
#ifdef CROSSFADE_ENABLE_ONNX_SYNC
    return true;
#else
    return false;
#endif
}

bool dml_compiled()
{
#if defined(CROSSFADE_USE_DML) && defined(_WIN32)
    return true;
#else
    return false;
#endif
}

std::string onnx_last_provider()
{
    return get_last_provider();
}

std::string onnx_runtime_status()
{
#ifdef CROSSFADE_ENABLE_ONNX_SYNC
    return std::string("ONNX Runtime enabled") +
           (dml_compiled() ? " (DirectML support compiled; CPU/XNNPACK fallback)"
                           : " (CPU/XNNPACK)");
#else
    return "ONNX Runtime support is not enabled in this build";
#endif
}

int default_align_threads()
{
    const unsigned hw = std::thread::hardware_concurrency();
    if (hw <= 1)
        return 1;
    return std::max(1, (int)(hw / 2));
}

bool diarization_supported()
{
#ifdef CROSSFADE_ENABLE_VOICE_DIARIZATION
    return true;
#else
    return false;
#endif
}
} // namespace align
