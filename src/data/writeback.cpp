#include "writeback.h"

#include "json_util.h"

#include "ui.h"
#include "ui_notify.h"
#include "ytdlp.h"

#include <algorithm>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <set>
#include <atomic>
#include <thread>

namespace
{
std::mutex wb_mutex;
std::condition_variable wb_cv;
std::deque<std::function<void()>> wb_queue;
bool wb_started = false;
std::atomic<bool> wb_quit{false};
std::thread wb_thread;
// Master switch: account mutations stay local unless the user opts in.
std::atomic<bool> g_wb_enabled{false};

// Playlist names with queued/running mirror jobs. Refcounted so rapid edits
// coalesce into one visible "Syncing…" state until the last job finishes.
std::mutex g_playlist_sync_status_mutex;
std::map<std::string, int> g_playlist_sync_pending;

// In-memory cache of the per-playlist "sync" flag from the meta files. The
// sidebar reads it for every row each frame, so avoid a file read per playlist.
std::mutex g_sync_flag_mutex;
std::map<std::string, bool> g_sync_flag_cache;

void sync_flag_invalidate(const std::string &name)
{
    if (name.empty())
        return;
    std::lock_guard<std::mutex> lock(g_sync_flag_mutex);
    g_sync_flag_cache.erase(name);
}

void sync_flag_clear()
{
    std::lock_guard<std::mutex> lock(g_sync_flag_mutex);
    g_sync_flag_cache.clear();
}

void playlist_sync_begin(const std::string &name)
{
    if (name.empty())
        return;
    std::lock_guard<std::mutex> lock(g_playlist_sync_status_mutex);
    ++g_playlist_sync_pending[name];
}

void playlist_sync_end(const std::string &name)
{
    if (name.empty())
        return;
    std::lock_guard<std::mutex> lock(g_playlist_sync_status_mutex);
    auto it = g_playlist_sync_pending.find(name);
    if (it == g_playlist_sync_pending.end())
        return;
    if (--it->second <= 0)
        g_playlist_sync_pending.erase(it);
}

void writeback_worker()
{
    for (;;)
    {
        std::function<void()> job;
        {
            std::unique_lock<std::mutex> lock(wb_mutex);
            wb_cv.wait(lock, [] { return wb_quit.load() || !wb_queue.empty(); });
            if (wb_quit.load() && wb_queue.empty())
                return;
            job = std::move(wb_queue.front());
            wb_queue.pop_front();
        }
        job(); // failures surface via take_backend_error() inside each job
    }
}

// <playlists>/<sanitized-name>.meta.json holds {"server_id": "..."} for the
// local→server playlist link. Kept out of the bare-array playlist JSON so
// load_playlist_tracks() is untouched.
std::string playlist_meta_path(const std::string &name)
{
    return playlists_dir() + "/" + sanitize_filename(name) + ".meta.json";
}

std::string extract_json_string(const std::string &data, const char *key)
{
    return jsonutil::get_string(data, key);
}

std::string read_server_id(const std::string &meta_path)
{
    std::string data;
    if (!read_text_file(meta_path, data))
        return "";
    return extract_json_string(data, "server_id");
}

void write_server_id(const std::string &meta_path, const std::string &id)
{
    // Preserve an explicit "sync" choice across create/rename.
    std::string old;
    bool has_sync = false;
    bool sync = true;
    if (read_text_file(meta_path, old))
    {
        if (old.find("\"sync\"") != std::string::npos)
        {
            has_sync = true;
            sync = jsonutil::get_bool(old, "sync", true);
        }
    }
    std::string out = "{\"server_id\":\"" + id + "\"";
    if (has_sync)
        out += std::string(",\"sync\":") + (sync ? "true" : "false");
    out += "}\n";
    write_text_file(meta_path, out);
    sync_flag_clear();
}

bool meta_sync_enabled(const std::string &name)
{
    if (name.empty())
        return false;
    {
        std::lock_guard<std::mutex> lock(g_sync_flag_mutex);
        auto it = g_sync_flag_cache.find(name);
        if (it != g_sync_flag_cache.end())
            return it->second;
    }
    const std::string meta = playlist_meta_path(name);
    std::string data;
    bool result = false;
    if (read_text_file(meta, data))
    {
        if (data.find("\"sync\"") != std::string::npos)
            result = jsonutil::get_bool(data, "sync", false);
        else
            // Legacy meta files only carry server_id: those playlists were
            // already mirrored by the old writeback switch, so keep them
            // syncing.
            result = data.find("\"server_id\"") != std::string::npos &&
                     !jsonutil::get_string(data, "server_id").empty();
    }
    {
        std::lock_guard<std::mutex> lock(g_sync_flag_mutex);
        g_sync_flag_cache[name] = result;
    }
    return result;
}

void meta_set_sync(const std::string &name, bool enabled)
{
    if (name.empty())
        return;
    const std::string meta = playlist_meta_path(name);
    const std::string server_id = read_server_id(meta);
    std::string out = "{";
    if (!server_id.empty())
        out += "\"server_id\":\"" + server_id + "\",";
    out += std::string("\"sync\":") + (enabled ? "true" : "false") + "}\n";
    write_text_file(meta, out);
    std::lock_guard<std::mutex> lock(g_sync_flag_mutex);
    g_sync_flag_cache[name] = enabled;
}

bool notify_backend_failure()
{
    BackendError err = take_backend_error();
    if (!err)
        return false;
    ui_notify_backend_error(err);
    return true;
}

enum class SyncResult
{
    Ok,
    Reported,   // failure surfaced as a classified backend toast
    Unreported, // failure with no backend error recorded
};

// Reconcile the local playlist with its server counterpart. Returns a
// SyncResult; Reported/Unreported failures have already been handled as far
// as the backend error allows (the manual path adds a generic toast for
// Unreported).
SyncResult sync_playlist(const std::string &name, const std::vector<Track> &tracks)
{
    auto failed = []() {
        return notify_backend_failure() ? SyncResult::Reported : SyncResult::Unreported;
    };

    // Unique local ids, in playlist order. Only real YouTube video ids can be
    // written back: local library tracks ("local:...") exist only on this
    // machine and the server rejects the whole request if they are included.
    std::vector<std::string> ids;
    std::set<std::string> idset;
    int skipped = 0;
    for (const Track &t : tracks)
    {
        if (t.id.size() != 11)
        {
            if (!t.id.empty())
                ++skipped;
            continue;
        }
        if (idset.insert(t.id).second)
            ids.push_back(t.id);
    }
    (void)skipped;

    // 1. Ensure the server counterpart exists.
    std::string meta = playlist_meta_path(name);
    std::string server_id = read_server_id(meta);
    if (server_id.empty())
    {
        server_id = backend_create_playlist(name, ids);
        if (server_id.empty())
            return failed();
        write_server_id(meta, server_id);
        return SyncResult::Ok; // created seeded with `ids`; server order already matches
    }

    // 2. Fetch current server contents (videoId, setVideoId) in order.
    auto items = backend_playlist_items(server_id);
    if (items.empty() && !ids.empty())
    {
        BackendError err = take_backend_error();
        if (err)
        {
            ui_notify_backend_error(err);
            return SyncResult::Reported;
        }
    }
    else
    {
        take_backend_error();
    }

    // 3. Remove server items that no longer exist locally.
    std::vector<std::pair<std::string, std::string>> removals;
    for (const auto &item : items)
    {
        if (!idset.count(item.first))
            removals.push_back(item);
    }
    if (!removals.empty())
    {
        if (!backend_remove_playlist_items(server_id, removals))
            return failed();
        items = backend_playlist_items(server_id);
        take_backend_error();
    }

    // 4. Append local tracks missing server-side.
    std::set<std::string> server_ids;
    for (const auto &item : items)
        server_ids.insert(item.first);
    std::vector<std::string> additions;
    for (const std::string &id : ids)
    {
        if (!server_ids.count(id))
            additions.push_back(id);
    }
    if (!additions.empty())
    {
        if (!backend_add_playlist_items(server_id, additions))
            return failed();
        // Refetch so new items carry their setVideoId for the reorder.
        items = backend_playlist_items(server_id);
        take_backend_error();
    }

    // 5. Reorder: move every out-of-place item after its desired
    // predecessor (desired[i-1] is already in place from prior moves).
    std::map<std::string, std::string> setvideo_of;
    std::vector<std::string> server_order;
    for (const auto &item : items)
    {
        setvideo_of[item.first] = item.second;
        server_order.push_back(item.first);
    }
    std::vector<std::string> desired;
    for (const std::string &id : ids)
    {
        if (setvideo_of.count(id))
            desired.push_back(id);
    }
    int moves = 0;
    for (size_t i = 0; i < desired.size() && i < server_order.size(); ++i)
    {
        if (server_order[i] == desired[i])
            continue;
        size_t j = i;
        while (j < server_order.size() && server_order[j] != desired[i])
            ++j;
        if (j >= server_order.size())
            break;
        std::string after =
            (i == 0) ? std::string() : setvideo_of[desired[i - 1]];
        if (i != 0 && after.empty())
            break; // setVideoId unknown; retry on the next sync
        if (!backend_move_playlist_item(server_id, setvideo_of[desired[i]], after))
            return failed();
        server_order.erase(server_order.begin() + j);
        server_order.insert(server_order.begin() + i, desired[i]);
        if (++moves > 200)
            break;
    }
    return SyncResult::Ok;
}

} // namespace

bool playlist_sync_enabled(const std::string &name)
{
    return meta_sync_enabled(name);
}

void set_playlist_sync(const std::string &name, bool enabled)
{
    meta_set_sync(name, enabled);
}

bool playlist_sync_in_progress(const std::string &name)
{
    if (name.empty())
        return false;
    std::lock_guard<std::mutex> lock(g_playlist_sync_status_mutex);
    auto it = g_playlist_sync_pending.find(name);
    return it != g_playlist_sync_pending.end() && it->second > 0;
}

void start_writeback_worker()
{
    std::lock_guard<std::mutex> lock(wb_mutex);
    if (!wb_started)
    {
        wb_started = true;
        wb_quit.store(false);
        wb_thread = std::thread(writeback_worker);
    }
}

void stop_writeback_worker()
{
    {
        std::lock_guard<std::mutex> lock(wb_mutex);
        if (!wb_started)
            return;
        wb_quit.store(true);
    }
    wb_cv.notify_all();
    if (wb_thread.joinable())
        wb_thread.join();
    wb_started = false;
}

void writeback_set_enabled(bool enabled)
{
    g_wb_enabled.store(enabled);
}

bool writeback_enabled()
{
    return g_wb_enabled.load();
}

void writeback_enqueue(std::function<void()> job)
{
    if (!job)
        return;
    {
        std::lock_guard<std::mutex> lock(wb_mutex);
        wb_queue.push_back(std::move(job));
    }
    wb_cv.notify_one();
}

void wb_like(const std::string &video_id, bool liked)
{
    if (video_id.empty() || !g_wb_enabled.load())
        return;
    writeback_enqueue([video_id, liked] {
        if (!backend_rate_song(video_id, liked ? "LIKE" : "INDIFFERENT"))
            notify_backend_failure();
    });
}

void wb_sync_playlist(const std::string &name, const std::vector<Track> &tracks)
{
    if (name.empty() || !g_wb_enabled.load() || !playlist_sync_enabled(name))
        return;
    playlist_sync_begin(name);
    writeback_enqueue([name, tracks] {
        struct SyncDone
        {
            std::string name;
            ~SyncDone() { playlist_sync_end(name); }
        } done{name};
        (void)sync_playlist(name, tracks);
    });
}

void wb_push_playlist(const std::string &name, const std::vector<Track> &tracks)
{
    if (name.empty())
        return;
    playlist_sync_begin(name);
    writeback_enqueue([name, tracks] {
        struct SyncDone
        {
            std::string name;
            ~SyncDone() { playlist_sync_end(name); }
        } done{name};
        if (backend_is_guest())
        {
            ui_notify(UiNotifyType::Error, "Not signed in",
                      "Sign in to YouTube Music to send playlists.", 0.0f);
            return;
        }
        const bool linked = !read_server_id(playlist_meta_path(name)).empty();
        const size_t count = tracks.size();
        const SyncResult result = sync_playlist(name, tracks);
        if (result == SyncResult::Ok)
        {
            // Publishing manually is the opt-in: keep this playlist in sync
            // from now on until the user turns it off in the header.
            set_playlist_sync(name, true);
            ui_notify(UiNotifyType::Success,
                      linked ? "Playlist synced to YouTube Music"
                             : "Playlist sent to YouTube Music",
                      name + " \xC2\xB7 " + std::to_string(count) +
                          (count == 1 ? " track" : " tracks"),
                      6.0f);
        }
        else if (result == SyncResult::Unreported)
        {
            ui_notify(UiNotifyType::Error, "Couldn't send playlist",
                      "YouTube Music did not accept the request.", 0.0f);
        }
    });
}

void wb_rename_playlist(const std::string &old_name, const std::string &new_name)
{
    if (old_name.empty() || new_name.empty() || old_name == new_name ||
        !g_wb_enabled.load())
        return;
    writeback_enqueue([old_name, new_name] {
        std::string old_meta = playlist_meta_path(old_name);
        std::string server_id = read_server_id(old_meta);
        if (server_id.empty())
            return; // playlist was never mirrored
        if (!backend_rename_playlist(server_id, new_name))
        {
            notify_backend_failure();
            return;
        }
        write_server_id(playlist_meta_path(new_name), server_id);
        std::filesystem::remove(old_meta);
        sync_flag_invalidate(old_name);
        sync_flag_invalidate(new_name);
    });
}

void wb_delete_playlist(const std::string &name)
{
    if (name.empty() || !g_wb_enabled.load())
        return;
    writeback_enqueue([name] {
        std::string meta = playlist_meta_path(name);
        std::string server_id = read_server_id(meta);
        if (!server_id.empty() && !backend_delete_playlist(server_id))
            notify_backend_failure();
        std::error_code ec;
        std::filesystem::remove(meta, ec);
        sync_flag_invalidate(name);
    });
}
