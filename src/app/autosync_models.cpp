#include "autosync_models.h"

#include "align/align_cache.h"
#include "align/align_onnx.h"
#include "diagnostics.h"
#include "paths.h"
#include "tasks.h"
#include "ui_notify.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

#ifndef P100_WINDOWS
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace autosync_models
{
namespace
{

std::mutex g_mu;
bool g_running = false;
std::string g_error;
std::string g_status;

bool is_file(const std::string &path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec);
}

bool is_executable(const std::string &path)
{
#ifndef P100_WINDOWS
    return access(path.c_str(), X_OK) == 0;
#else
    return is_file(path);
#endif
}

std::string find_python()
{
    if (const char *env = std::getenv("P100_PYTHON"))
        if (*env && is_executable(env))
            return env;
    const std::vector<std::string> candidates = {
        p100_share_dir() + "/venv/bin/python",
        p100_exe_dir() + "/../share/crossfade/venv/bin/python",
    };
    for (const std::string &c : candidates)
    {
        std::error_code ec;
        const std::string normalized = std::filesystem::path(c).lexically_normal().string();
        if (is_executable(normalized))
            return normalized;
    }
    return "python3";
}

void set_failure(const std::string &message)
{
    std::lock_guard<std::mutex> lock(g_mu);
    g_running = false;
    g_error = message;
    g_status.clear();
}

void run_provisioning(const std::string &models_dir, const std::string &script,
                      const std::string &python)
{
#ifndef P100_WINDOWS
    std::error_code ec;
    std::filesystem::create_directories(models_dir, ec);
    const std::string lock_path =
        (std::filesystem::path(models_dir) / ".provision.lock").string();
    const int lock_fd = open(lock_path.c_str(), O_CREAT | O_RDWR, 0600);
    if (lock_fd >= 0 && flock(lock_fd, LOCK_EX | LOCK_NB) != 0)
    {
        if (lock_fd >= 0)
            close(lock_fd);
        std::lock_guard<std::mutex> lock(g_mu);
        g_running = false;
        g_status = "Auto-Sync models are already downloading";
        return;
    }

    const std::string log_path = p100_config_path("models-provision.log");
    const pid_t pid = fork();
    if (pid == 0)
    {
        const int lfd = open(log_path.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0600);
        if (lfd >= 0)
        {
            dup2(lfd, STDOUT_FILENO);
            dup2(lfd, STDERR_FILENO);
            close(lfd);
        }
        setenv("PYTHONUNBUFFERED", "1", 1);
        std::vector<std::string> args = {python, script, "--models-dir", models_dir};
        std::vector<char *> argv;
        argv.reserve(args.size() + 1);
        for (std::string &a : args)
            argv.push_back(const_cast<char *>(a.c_str()));
        argv.push_back(nullptr);
        execvp(argv[0], argv.data());
        _exit(127);
    }

    if (pid < 0)
    {
        if (lock_fd >= 0)
            close(lock_fd);
        set_failure("Could not start the Auto-Sync model downloader");
        return;
    }

    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
    {
    }
    if (lock_fd >= 0)
        close(lock_fd);

    const bool ok = WIFEXITED(status) && WEXITSTATUS(status) == 0;
    if (ok)
    {
        {
            std::lock_guard<std::mutex> lock(g_mu);
            g_running = false;
            g_error.clear();
            g_status.clear();
        }
        diagnostics::log("autosync", "model provisioning finished in " + models_dir);
        ui_notify(UiNotifyType::Success, "Auto-Sync models ready",
                  "Lyrics Auto-Sync and beat analysis can now run locally.", 8.0f);
        return;
    }

    const int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    const std::string message = code == 127
                                    ? "Python could not run the Auto-Sync model downloader"
                                    : "Auto-Sync model download failed (see models-provision.log)";
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_running = false;
        g_error = message;
        g_status.clear();
    }
    diagnostics::log("autosync", message + ": " + log_path);
    ui_notify(UiNotifyType::Error, "Auto-Sync model download failed",
              "Could not fetch the required models. Check your connection or "
              "models-provision.log, then try again in Settings.",
              10.0f);
#else
    (void)models_dir;
    (void)script;
    (void)python;
    set_failure("Automatic model provisioning is not supported on this platform");
#endif
}

} // namespace

bool required_models_present(const std::string &models_dir)
{
    const align::ModelFilesStatus st = align::detect_model_files(models_dir);
    if (!st.align_ok || !st.vocab_ok)
        return false;
    std::error_code ec;
    const std::filesystem::path beat =
        std::filesystem::path(models_dir) / "beat_this.onnx";
    return std::filesystem::is_regular_file(beat, ec) &&
           std::filesystem::file_size(beat, ec) > 0;
}

std::string script_path()
{
    const std::vector<std::string> candidates = {
        p100_share_dir() + "/scripts/fetch-autosync-models.py",
        // Older in-app updaters only copied py/cf_backend into the prefix.
        p100_share_dir() + "/py/cf_backend/runtime/fetch-autosync-models.py",
        p100_exe_dir() + "/py/cf_backend/runtime/fetch-autosync-models.py",
    };
    for (const std::string &c : candidates)
    {
        const std::string normalized = std::filesystem::path(c).lexically_normal().string();
        if (is_file(normalized))
            return normalized;
    }
    return {};
}

bool script_available() { return !script_path().empty(); }

bool is_provisioning()
{
    std::lock_guard<std::mutex> lock(g_mu);
    return g_running;
}

std::string status_text()
{
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_running)
        return "Downloading Auto-Sync models (~400 MB, verified)...";
    if (!g_error.empty())
        return g_error;
    return g_status;
}

void provision_if_needed(bool force)
{
    if (const char *skip = std::getenv("P100_SKIP_AUTOSYNC_MODELS"))
        if (std::string(skip) == "1")
            return;
    if (!align::onnx_sync_compiled())
        return;

    const std::string models_dir = align::default_models_dir();
    if (!force && required_models_present(models_dir))
        return;

    const std::string script = script_path();
    if (script.empty())
    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (!g_running)
            g_error = "Auto-Sync model downloader script is missing (run install.sh or update)";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(g_mu);
        if (g_running)
            return;
        g_running = true;
        g_error.clear();
        g_status.clear();
    }

    const std::string python = find_python();
    tasks::spawn("autosync-models", [models_dir, script, python]() {
        run_provisioning(models_dir, script, python);
    });
}

} // namespace autosync_models
