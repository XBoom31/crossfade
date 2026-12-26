#include "loudness.h"

#include "atomic_file.h"
#include "json_util.h"
#include "json_value.h"
#include "paths.h"
#include "tunables.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#ifdef P100_WINDOWS
#include "win_process.h"
#else
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace loudness
{
namespace
{
std::mutex g_mu;
std::condition_variable g_cv;
std::unordered_map<std::string, Measurement> g_memory; // key: cache path
std::unordered_map<std::string, bool> g_inflight;      // key: cache path
std::unordered_set<std::string> g_missing;             // known unmeasured keys

std::string trim_copy(const std::string &s)
{
    size_t a = 0, b = s.size();
    while (a < b && std::isspace((unsigned char)s[a]))
        ++a;
    while (b > a && std::isspace((unsigned char)s[b - 1]))
        --b;
    return s.substr(a, b - a);
}

bool parse_number(const std::string &text, double &out)
{
    const char *begin = text.c_str();
    while (*begin && std::isspace((unsigned char)*begin))
        ++begin;
    char *end = nullptr;
    errno = 0;
    const double value = std::strtod(begin, &end);
    if (end == begin || errno == ERANGE || !std::isfinite(value))
        return false;
    out = value;
    return true;
}

std::string sanitize_id(const std::string &id)
{
    std::string out;
    out.reserve(id.size());
    for (unsigned char c : id)
        out.push_back((std::isalnum(c) || c == '-' || c == '_') ? (char)c : '_');
    if (out.empty())
        out = "track";
    if (out.size() > 120)
        out.resize(120);
    return out;
}

long long local_file_bytes(const std::string &path)
{
    if (path.empty())
        return -1;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec)
        return -1;
    const auto size = std::filesystem::file_size(path, ec);
    if (ec)
        return -1;
    return (long long)size;
}

#ifdef P100_WINDOWS
bool file_executable(const std::string &path)
{
    return !path.empty() && local_file_bytes(path) >= 0;
}
#else
bool file_executable(const std::string &path)
{
    return !path.empty() && access(path.c_str(), X_OK) == 0;
}
#endif

int run_capture_argv(const std::vector<std::string> &args, std::string &output)
{
    output.clear();
    if (args.empty())
        return -1;
#ifdef P100_WINDOWS
    std::string command = winproc::join_argv(args);
    return winproc::direct_capture(command, output);
#else
    int fds[2];
    if (pipe(fds) != 0)
        return -1;
    const pid_t pid = fork();
    if (pid < 0)
    {
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0)
    {
        close(fds[0]);
        dup2(fds[1], STDOUT_FILENO);
        dup2(fds[1], STDERR_FILENO);
        close(fds[1]);
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (const auto &arg : args)
            argv.push_back(const_cast<char *>(arg.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }
    close(fds[1]);
    char buf[4096];
    ssize_t n = 0;
    while ((n = read(fds[0], buf, sizeof(buf))) > 0)
    {
        output.append(buf, (size_t)n);
        // Keep the tail bounded; the ebur128 summary is at the end.
        if (output.size() > 262144)
            output.erase(0, output.size() - 262144);
    }
    close(fds[0]);
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
#endif
}

bool read_cache_locked(const std::string &track_id, const std::string &audio_path,
                       Measurement &out)
{
    out = Measurement{};
    if (track_id.empty())
        return false;
    const std::string path = cache_file_path(track_id);
    std::ifstream in(path, std::ios::binary);
    if (!in.good())
        return false;
    std::ostringstream ss;
    ss << in.rdbuf();
    const std::string json = ss.str();
    if (json.empty())
        return false;
    jsonv::Value root;
    std::string parse_error;
    if (!jsonv::Value::parse(json, root, parse_error) || !root.is_object())
        return false;
    const jsonv::Value &id_v = root.get("id");
    const jsonv::Value &lufs_v = root.get("lufs");
    const jsonv::Value &peak_v = root.get("true_peak");
    if (!id_v.is_string() || id_v.as_string() != track_id ||
        !lufs_v.is_number() || !peak_v.is_number())
        return false;
    const double lufs = lufs_v.as_double();
    const double peak = peak_v.as_double();
    if (!std::isfinite(lufs) || !std::isfinite(peak))
        return false;
    Measurement m;
    m.ok = true;
    m.integrated_lufs = lufs;
    m.true_peak_db = peak;
    m.lra_lu = root.num("lra", 0.0);
    m.audio_bytes = (long long)root.num("audio_bytes", 0.0);
    m.measured_at = (long long)root.num("measured_at", 0.0);
    if (!audio_path.empty())
    {
        const long long actual = local_file_bytes(audio_path);
        if (actual >= 0 && m.audio_bytes > 0 && m.audio_bytes != actual)
            return false;
    }
    out = m;
    return true;
}

bool write_cache_locked(const std::string &track_id, const Measurement &m)
{
    if (track_id.empty() || !m.ok)
        return false;
    const std::string dir = cache_dir();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    if (ec && !std::filesystem::is_directory(dir, ec))
        return false;
#ifndef P100_WINDOWS
    ::chmod(dir.c_str(), 0700);
#endif
    const std::string path = cache_file_path(track_id);
    std::ostringstream out;
    out.precision(6);
    out << std::fixed;
    out << "{\"version\":1,\"id\":\"" << jsonutil::escape(track_id)
        << "\",\"lufs\":" << m.integrated_lufs
        << ",\"true_peak\":" << m.true_peak_db
        << ",\"lra\":" << m.lra_lu
        << ",\"audio_bytes\":" << m.audio_bytes
        << ",\"measured_at\":" << m.measured_at << "}";
    return atomic_file::replace_text(path, out.str());
}
} // namespace

std::string cache_dir() { return p100_config_path("loudness"); }

std::string cache_file_path(const std::string &track_id)
{
    return cache_dir() + "/" + sanitize_id(track_id) + ".json";
}

std::string find_ffmpeg()
{
    if (const char *env = std::getenv("P100_FFMPEG"))
    {
        if (*env)
            return env;
    }
#ifdef P100_WINDOWS
    const char *exe = "ffmpeg.exe";
#else
    const char *exe = "ffmpeg";
#endif
    const std::vector<std::string> dirs = {
        p100_exe_dir(),
        p100_share_dir(),
        p100_share_dir() + "/runtime",
        p100_share_dir() + "/bin",
    };
    for (const auto &dir : dirs)
    {
        const std::string candidate = dir + "/" + exe;
        if (local_file_bytes(candidate) >= 0)
            return candidate;
    }
    return exe; // resolved through PATH at launch
}

bool ffmpeg_available()
{
    const std::string ffmpeg = find_ffmpeg();
    if (ffmpeg.find('/') != std::string::npos || ffmpeg.find('\\') != std::string::npos)
        return file_executable(ffmpeg);
    const char *path_env = std::getenv("PATH");
    if (!path_env || !*path_env)
        return false;
    const std::string path = path_env;
    size_t pos = 0;
    while (pos <= path.size())
    {
        const size_t end = path.find(
#ifdef P100_WINDOWS
            ';',
#else
            ':',
#endif
            pos);
        const std::string dir =
            path.substr(pos, end == std::string::npos ? std::string::npos : end - pos);
        if (!dir.empty())
        {
            const std::string candidate = dir + "/" + ffmpeg;
            if (file_executable(candidate))
                return true;
        }
        if (end == std::string::npos)
            break;
        pos = end + 1;
    }
    return false;
}

bool parse_ebur128_summary(const std::string &output, Measurement &out)
{
    out = Measurement{};
    const size_t start = output.rfind("Integrated loudness:");
    if (start == std::string::npos)
        return false;

    int section = 0;
    bool have_i = false, have_peak = false, have_lra = false;
    double integrated = 0.0, peak = 0.0, lra = 0.0;
    size_t pos = start;
    while (pos < output.size())
    {
        size_t eol = output.find('\n', pos);
        std::string line = output.substr(pos, eol == std::string::npos
                                                 ? std::string::npos
                                                 : eol - pos);
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        const std::string t = trim_copy(line);
        if (t.rfind("Integrated loudness:", 0) == 0)
            section = 1;
        else if (t.rfind("Loudness range:", 0) == 0)
            section = 2;
        else if (t.rfind("True peak:", 0) == 0)
            section = 3;
        else if (section == 1 && t.rfind("I:", 0) == 0)
            have_i = parse_number(t.substr(2), integrated);
        else if (section == 2 && t.rfind("LRA:", 0) == 0)
            have_lra = parse_number(t.substr(4), lra);
        else if (section == 3 && t.rfind("Peak:", 0) == 0)
            have_peak = parse_number(t.substr(5), peak);
        if (eol == std::string::npos)
            break;
        pos = eol + 1;
    }
    if (!have_i || !have_peak)
        return false;
    out.ok = true;
    out.integrated_lufs = integrated;
    out.true_peak_db = peak;
    out.lra_lu = have_lra ? lra : 0.0;
    return true;
}

Gain compute_gain(const Measurement &measurement, double target_lufs,
                  double true_peak_ceiling_db, double max_boost_db,
                  double max_cut_db)
{
    Gain g;
    if (!measurement.ok || !std::isfinite(measurement.integrated_lufs) ||
        !std::isfinite(measurement.true_peak_db) || !std::isfinite(target_lufs) ||
        !std::isfinite(true_peak_ceiling_db))
        return g;
    double gain = target_lufs - measurement.integrated_lufs;
    // Do not push the measured true peak above the ceiling.
    const double peak_room = true_peak_ceiling_db - measurement.true_peak_db;
    bool peak_limited = false;
    if (gain > peak_room)
    {
        gain = peak_room;
        peak_limited = true;
    }
    bool range_limited = false;
    const double boost = std::max(0.0, max_boost_db);
    const double cut = std::max(0.0, max_cut_db);
    if (gain > boost)
    {
        gain = boost;
        range_limited = true;
    }
    else if (gain < -cut)
    {
        gain = -cut;
        range_limited = true;
    }
    if (!std::isfinite(gain))
        return g;
    g.available = true;
    g.gain_db = gain;
    g.integrated_lufs = measurement.integrated_lufs;
    g.true_peak_db = measurement.true_peak_db;
    g.peak_limited = peak_limited;
    g.range_limited = range_limited;
    return g;
}

double smooth_gain_step(double current_db, double target_db, double dt_sec,
                        double time_constant_sec)
{
    if (!std::isfinite(current_db) || !std::isfinite(target_db))
        return target_db;
    if (!(dt_sec > 0.0))
        return current_db;
    dt_sec = std::clamp(dt_sec, 0.0, 0.1);
    const double tau = std::max(0.001, time_constant_sec);
    double next = current_db + (target_db - current_db) * (1.0 - std::exp(-dt_sec / tau));
    if (std::fabs(target_db - next) < 0.05)
        next = target_db;
    return next;
}

bool measure_file(const std::string &audio_path, Measurement &out, std::string *error)
{
    out = Measurement{};
    if (error)
        error->clear();
    if (audio_path.empty())
    {
        if (error)
            *error = "empty audio path";
        return false;
    }
    const std::string ffmpeg = find_ffmpeg();
    std::vector<std::string> args = {ffmpeg, "-hide_banner", "-nostats", "-nostdin"};
    if (audio_path.rfind("http://", 0) == 0 || audio_path.rfind("https://", 0) == 0)
    {
        args.push_back("-rw_timeout");
        args.push_back("15000000");
    }
    // Do not pass framelog=quiet: older ffmpeg (4.4, Ubuntu 22.04 CI) only
    // accepts info/verbose there and exits with an option error. The bounded
    // tail capture keeps the trailing summary regardless of frame logs.
    args.insert(args.end(), {"-i", audio_path, "-map", "0:a:0", "-vn", "-af",
                             "ebur128=peak=true", "-f", "null", "-"});
    std::string output;
    const int rc = run_capture_argv(args, output);
    if (rc != 0)
    {
        if (error)
            *error = "ffmpeg exited with " + std::to_string(rc);
        return false;
    }
    Measurement parsed;
    if (!parse_ebur128_summary(output, parsed))
    {
        if (error)
            *error = "could not parse ebur128 summary";
        return false;
    }
    parsed.audio_bytes = std::max(0LL, local_file_bytes(audio_path));
    parsed.measured_at = (long long)std::time(nullptr);
    out = parsed;
    return true;
}

bool write_cache_entry(const std::string &track_id, const Measurement &m)
{
    std::lock_guard<std::mutex> lock(g_mu);
    if (!write_cache_locked(track_id, m))
        return false;
    const std::string key = cache_file_path(track_id);
    g_memory[key] = m;
    g_missing.erase(key);
    return true;
}

bool read_cache_entry(const std::string &track_id, const std::string &audio_path,
                      Measurement &out)
{
    std::lock_guard<std::mutex> lock(g_mu);
    if (!read_cache_locked(track_id, audio_path, out))
        return false;
    const std::string key = cache_file_path(track_id);
    g_memory[key] = out;
    g_missing.erase(key);
    return true;
}

bool has_measurement(const std::string &track_id, const std::string &audio_path)
{
    if (track_id.empty())
        return false;
    std::lock_guard<std::mutex> lock(g_mu);
    const std::string key = cache_file_path(track_id);
    auto it = g_memory.find(key);
    if (it != g_memory.end())
    {
        if (audio_path.empty())
            return true;
        const long long actual = local_file_bytes(audio_path);
        if (actual < 0 || it->second.audio_bytes <= 0 || it->second.audio_bytes == actual)
            return true;
    }
    Measurement m;
    if (!read_cache_locked(track_id, audio_path, m))
        return false;
    g_memory[key] = m;
    return true;
}

bool measurement_in_flight(const std::string &track_id)
{
    if (track_id.empty())
        return false;
    std::lock_guard<std::mutex> lock(g_mu);
    return g_inflight.find(cache_file_path(track_id)) != g_inflight.end();
}

bool ensure_measured(const std::string &track_id, const std::string &audio_path)
{
    if (track_id.empty() || audio_path.empty())
        return false;
    const std::string key = cache_file_path(track_id);
    for (;;)
    {
        {
            std::unique_lock<std::mutex> lock(g_mu);
            auto it = g_memory.find(key);
            if (it != g_memory.end())
            {
                const long long actual = local_file_bytes(audio_path);
                if (actual < 0 || it->second.audio_bytes <= 0 ||
                    it->second.audio_bytes == actual)
                    return true;
                g_memory.erase(it); // local file changed: remeasure
            }
            if (g_inflight.find(key) != g_inflight.end())
            {
                g_cv.wait(lock, [&] { return g_inflight.find(key) == g_inflight.end(); });
                continue;
            }
            Measurement cached;
            if (read_cache_locked(track_id, audio_path, cached))
            {
                g_memory[key] = cached;
                g_missing.erase(key);
                return true;
            }
            g_inflight[key] = true;
        }
        Measurement m;
        std::string err;
        const bool ok = measure_file(audio_path, m, &err);
        {
            std::lock_guard<std::mutex> lock(g_mu);
            if (ok)
            {
                g_memory[key] = m;
                g_missing.erase(key);
                write_cache_locked(track_id, m);
            }
            g_inflight.erase(key);
        }
        g_cv.notify_all();
        if (!ok)
        {
            std::fprintf(stderr, "[loudness] %s: %s (%s)\n", track_id.c_str(),
                         err.empty() ? "measurement failed" : err.c_str(),
                         audio_path.c_str());
            return false;
        }
        return true;
    }
}

Gain gain_for_track(const std::string &track_id)
{
    if (track_id.empty())
        return Gain{};
    const std::string key = cache_file_path(track_id);
    Measurement m;
    {
        std::lock_guard<std::mutex> lock(g_mu);
        auto it = g_memory.find(key);
        if (it != g_memory.end())
            m = it->second;
        else
        {
            if (g_missing.find(key) != g_missing.end())
                return Gain{};
            if (!read_cache_locked(track_id, "", m))
            {
                g_missing.insert(key);
                return Gain{};
            }
            g_memory[key] = m;
        }
    }
    return compute_gain(m, (double)tunable("playback.normalize_i"),
                        (double)tunable("playback.normalize_tp"),
                        (double)tunable("playback.normalize_max_boost"),
                        (double)tunable("playback.normalize_max_cut"));
}

void clear_memory_cache()
{
    std::lock_guard<std::mutex> lock(g_mu);
    g_memory.clear();
    g_missing.clear();
}
} // namespace loudness
