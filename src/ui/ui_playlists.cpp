#include "ui.h"
#include "ui_backdrop.h"
#include "ui_components.h"
#include "ui_hero.h"
#include "ui_icons.h"
#include "ui_kbd.h"
#include "ui_theme.h"
#include "ui_notify.h"
#include "ytdlp.h"
#include "writeback.h"
#include "paths.h"
#include "persist_util.h"
#include "jokes.h"
#include "tasks.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <memory>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#ifdef P100_WINDOWS
#include "win_process.h"
#else
#include <cerrno>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

// ---- Playlist export (M3U / XSPF) ----
struct ExportPopupState
{
    int index = -1;
    bool xspf = false;
    char path[512] = "";
};
static ExportPopupState s_export;

// Deferred playlist-context actions. The same menu is opened from the
// Playlists tab and from the sidebar, and some actions must not run inside
// the list loop that opened the menu (deleting would invalidate the vector
// being iterated) or need the Playlists tab to be active (rename/export
// dialogs live there). Actions are recorded here and applied by
// ui_playlist_context_tick() and draw_playlists_panel().
static std::string g_pending_rename_name;
static std::string g_pending_export_name;
static bool g_pending_export_xspf = false;
static int g_pending_delete = -1;

static std::string expand_tilde(const std::string &p)
{
    if (p.rfind("~/", 0) == 0)
    {
#ifdef P100_WINDOWS
        const char *home = getenv("USERPROFILE");
#else
        const char *home = getenv("HOME");
#endif
        if (home && *home)
            return std::string(home) + p.substr(1);
    }
    return p;
}

static void export_playlist_file(const Playlist &pl, const std::string &path_raw, bool xspf)
{
    const std::string path = expand_tilde(path_raw);
    if (path.empty())
        return;
    std::ofstream out(path);
    if (!out.good())
    {
        ui_notify(UiNotifyType::Error, "Export failed",
                  "Could not write " + path);
        return;
    }
    out << (xspf ? playlist_xspf(pl) : playlist_m3u(pl));
    out.close();
    ui_notify(UiNotifyType::Success,
              xspf ? "Exported as XSPF" : "Exported as M3U",
              std::to_string(pl.tracks.size()) + " tracks → " + path);
}

static char s_spotify_url[512] = "";
static bool s_spotify_import_complete = false;
static std::vector<std::string> s_spotify_unmatched;

static void begin_spotify_import(AppState &state)
{
    if (state.spotify_import_running.load())
        return;
    const std::string link = s_spotify_url;
    if (link.empty())
        return;
    s_spotify_unmatched.clear();
    state.spotify_import_running = true;
    std::atomic_store(&state.spotify_import_result,
                      std::shared_ptr<const SpotifyImportResult>());
    AppState *sp = &state;
    tasks::spawn("spotify-import", [sp, link]() {
        auto result = fetch_spotify_import(link);
        std::atomic_store(&sp->spotify_import_result,
                          std::make_shared<const SpotifyImportResult>(std::move(result)));
        sp->spotify_import_running = false;
        sp->repaint_requested = true;
    });
}

static void finish_spotify_import(AppState &state)
{
    auto result = std::atomic_load(&state.spotify_import_result);
    if (!result)
        return;
    if (!result->error.empty())
        return;
    if (result->tracks.empty())
        return;
    std::string name = result->name.empty() ? "Spotify import" : result->name;
    auto names = get_playlist_names();
    std::string unique = name;
    int suffix = 2;
    while (std::find(names.begin(), names.end(), unique) != names.end())
        unique = name + " (" + std::to_string(suffix++) + ")";
    state.playlists.push_back(Playlist{unique, result->tracks});
    save_playlist(unique, result->tracks);
    wb_sync_playlist(unique, result->tracks);
    state.selected_playlist_index = (int)state.playlists.size() - 1;
    state.playlists_youtube_id.clear();
    state.current_playlist_source = PlaylistSource::PLAYLIST;
    ui_history_navigate_current(state);
    s_spotify_unmatched = result->unmatched;
    std::string detail =
        std::to_string(result->tracks.size()) + " of " +
        std::to_string(result->total > 0 ? result->total : (int)result->tracks.size()) +
        " tracks added as \"" + unique + "\".";
    if (!result->unmatched.empty())
        detail += "\n" + std::to_string(result->unmatched.size()) +
                  " track(s) had no confident match and were left out.";
    ui_notify(UiNotifyType::Success, "Spotify playlist imported", detail, 7.0f);
    std::atomic_store(&state.spotify_import_result,
                      std::shared_ptr<const SpotifyImportResult>());
}

static void finish_spotify_login(AppState &state, int rc)
{
    state.spotify_login_running = false;
    if (rc == 0)
    {
        state.spotify_library_loaded = false;
        state.spotify_open_import_requested = true;
        ui_notify(UiNotifyType::Success, "Spotify connected",
                  "Your playlists are ready to import.", 5.0f);
    }
    else
    {
        const std::string detail =
            rc == 3 ? "No sign-in window could open (pywebview is "
                      "not installed). Paste a playlist link instead."
                    : "The Spotify window was closed before sign-in finished.";
        ui_notify(UiNotifyType::Error, "Spotify sign-in failed", detail, 7.0f);
    }
    state.repaint_requested = true;
}

static void start_spotify_login(AppState &state)
{
    if (state.spotify_login_running.exchange(true))
        return;
    const std::string script = p100_share_dir() + "/scripts/crossfade-login-helper.py";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(script, ec))
    {
        state.spotify_login_running = false;
        ui_notify(UiNotifyType::Error, "Sign-in helper missing",
                  "The Spotify sign-in helper was not found next to the app "
                  "files.", 8.0f);
        return;
    }
    AppState *sp = &state;
    const std::string result = p100_config_path("spotify-login-result.txt");
    std::filesystem::remove(result, ec);

#ifdef P100_WINDOWS
    // Same detached spawn as the YouTube browser sign-in, but with the child's
    // first window allowed to show: STARTF_USESHOWWINDOW/SW_HIDE made
    // pywebview open the Spotify window invisible. The old `cmd /c "<python>"
    // "<script>" --spotify` line also lost its quoting around paths with
    // spaces, so the helper never started at all.
    if (!winproc::spawn_argv_hidden({backend_python_path(), script, "--spotify",
                                     "--result-file", result}, false))
    {
        state.spotify_login_running = false;
        ui_notify(UiNotifyType::Error, "Could not start Spotify sign-in",
                  "The sign-in helper could not be launched.", 7.0f);
        return;
    }
    tasks::spawn("spotify-login", [sp, result]() {
        int rc = -1;
        const auto deadline = std::chrono::steady_clock::now() +
                              std::chrono::minutes(15);
        while (std::chrono::steady_clock::now() < deadline)
        {
            std::ifstream in(result);
            if (in)
            {
                std::string text;
                std::getline(in, text);
                try
                {
                    rc = std::stoi(text);
                }
                catch (...)
                {
                    rc = -1;
                }
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(300));
        }
        std::error_code rm_ec;
        std::filesystem::remove(result, rm_ec);
        finish_spotify_login(*sp, rc);
    });
#else
    tasks::spawn([sp, script]() {
        int rc = -1;
        const pid_t pid = fork();
        if (pid == 0)
        {
            const char *argv[] = {"python3", script.c_str(), "--spotify", nullptr};
            execvp("python3", const_cast<char *const *>(argv));
            _exit(127);
        }
        else if (pid > 0)
        {
            int status = 0;
            while (waitpid(pid, &status, 0) < 0 && errno == EINTR)
            {
            }
            rc = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
        }
        finish_spotify_login(*sp, rc);
    });
#endif
}

struct SpotifyProgress
{
    int done = 0;
    int total = 0;
    std::string phase;
    std::string name;
};

static SpotifyProgress read_spotify_progress()
{
    SpotifyProgress out;
    std::ifstream in(p100_config_path("spotify_import_progress.json"));
    if (!in)
        return out;
    std::string json((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    out.done = persist::extract_int_field(json, "done");
    out.total = persist::extract_int_field(json, "total");
    out.phase = persist::extract_str_field(json, "phase");
    out.name = persist::extract_str_field(json, "name");
    return out;
}

static void refresh_spotify_library(AppState &state)
{
    if (state.spotify_library_running.exchange(true))
        return;
    state.spotify_library_loaded = false;
    AppState *sp = &state;
    tasks::spawn("spotify", [sp]() {
        std::string error;
        auto list = fetch_spotify_library(error);
        std::atomic_store(&sp->spotify_playlists,
                          std::make_shared<const std::vector<SpotifyPlaylistSummary>>(
                              std::move(list)));
        std::atomic_store(&sp->spotify_library_error,
                          std::make_shared<const std::string>(std::move(error)));
        sp->spotify_library_loaded = true;
        sp->spotify_library_running = false;
        sp->repaint_requested = true;
    });
}

static void import_spotify_source(AppState &state, const std::string &source)
{
    if (state.spotify_import_running.load() || source.empty())
        return;
    std::snprintf(s_spotify_url, sizeof(s_spotify_url), "%s", source.c_str());
    begin_spotify_import(state);
}

static void spotify_library_row(AppState &state, const SpotifyPlaylistSummary &entry,
                                float width)
{
    const UiMetrics &m = ui_m();
    ImGui::PushID(entry.id.c_str());
    const float row_h = 54.0f * m.layout_scale;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##spotify_row", ImVec2(width, row_h));
    const bool hovered = ImGui::IsItemHovered();
    if (ImGui::IsItemClicked())
    {
        const std::string source =
            entry.kind == "liked" ? std::string("liked")
                                  : "https://open.spotify.com/playlist/" + entry.id;
        import_spotify_source(state, source);
    }
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (hovered)
        dl->AddRectFilled(pos, ImVec2(pos.x + width, pos.y + row_h),
                          ui_overlay_u32(0.055f), m.radius_md);
    const float art = 38.0f * m.layout_scale;
    const ImVec2 a0(pos.x + m.space_1, pos.y + (row_h - art) * 0.5f);
    ui_draw_cover(dl, entry.art, a0, ImVec2(a0.x + art, a0.y + art), m.radius_sm,
                  1.0f, entry.kind == "liked" ? UiIcon::Heart : UiIcon::Playlist,
                  "spotify_library", false, true);
    const float tx = a0.x + art + m.space_3;
    dl->AddText(g_ui_fonts.medium, 17.0f * m.text_scale,
                ImVec2(tx, pos.y + 8.0f * m.layout_scale), ui_text_u32(),
                ui_ellipsize(g_ui_fonts.medium, 17.0f, entry.name,
                             std::max(80.0f, width - art - 110.0f * m.layout_scale))
                    .c_str());
    std::string meta = entry.kind == "liked"
                           ? std::to_string(entry.count) + " liked songs"
                           : (entry.owner.empty() ? "Spotify playlist" : entry.owner);
    dl->AddText(g_ui_fonts.body, 14.0f * m.text_scale,
                ImVec2(tx, pos.y + 30.0f * m.layout_scale), ui_text_muted_u32(),
                ui_ellipsize(g_ui_fonts.body, 14.0f, meta,
                             std::max(80.0f, width - art - 110.0f * m.layout_scale))
                    .c_str());
    dl->AddText(g_ui_fonts.medium, 14.0f * m.text_scale,
                ImVec2(pos.x + width - 52.0f * m.layout_scale,
                       pos.y + (row_h - 14.0f * m.text_scale) * 0.5f),
                ui_accent_text_u32(), "Import");
    ImGui::PopID();
}

static void begin_export_popup(AppState &state, int index, bool xspf)
{
    if (index < 0 || index >= (int)state.playlists.size())
        return;
    s_export.index = index;
    s_export.xspf = xspf;
#ifdef P100_WINDOWS
    const char *home = getenv("USERPROFILE");
#else
    const char *home = getenv("HOME");
#endif
    const std::string def = std::string(home ? home : ".") + "/Downloads/" +
                            sanitize_filename(state.playlists[index].name) +
                            (xspf ? ".xspf" : ".m3u");
    std::snprintf(s_export.path, sizeof(s_export.path), "%s", def.c_str());
    ImGui::OpenPopup("Export playlist###ExportPlaylistPopup");
}

// Record an export request. The popup itself is opened later in the frame,
// at the same window/ID scope as its BeginPopupModal, so it also works when
// the menu was opened from the sidebar or from inside a child window.
static void open_export(AppState &state, int index, bool xspf)
{
    if (index < 0 || index >= (int)state.playlists.size())
        return;
    g_pending_export_name = state.playlists[index].name;
    g_pending_export_xspf = xspf;
}

static Playlist g_deleted_playlist;
static int g_deleted_playlist_index = -1;
static AppState *g_deleted_playlist_state = nullptr;

static void undo_delete_playlist()
{
    if (!g_deleted_playlist_state || g_deleted_playlist.name.empty())
        return;
    AppState &s = *g_deleted_playlist_state;
    const int at = std::max(0, std::min((int)s.playlists.size(), g_deleted_playlist_index));
    s.playlists.insert(s.playlists.begin() + at, g_deleted_playlist);
    save_playlist(g_deleted_playlist.name, g_deleted_playlist.tracks);
    s.selected_playlist_index = at;
    s.repaint_requested = true;
    g_deleted_playlist = Playlist{};
    g_deleted_playlist_index = -1;
    ui_notify(UiNotifyType::Info, "Playlist restored", "The playlist is back.", 4.0f);
}

static void delete_playlist_at(AppState &state, int index)
{
    if (index < 0 || index >= (int)state.playlists.size())
        return;
    g_deleted_playlist = state.playlists[index];
    g_deleted_playlist_index = index;
    g_deleted_playlist_state = &state;
    if (state.playing_playlist_name == state.playlists[index].name)
        state.playing_playlist_name.clear();
    delete_playlist(state.playlists[index].name);
    wb_delete_playlist(state.playlists[index].name);
    state.playlists.erase(state.playlists.begin() + index);
    if (state.selected_playlist_index >= index)
    {
        if (state.selected_playlist_index == index)
            state.selected_playlist_index = -1;
        else
            state.selected_playlist_index--;
    }
    if (state.selected_playlist_index < 0)
        state.current_playlist_source = PlaylistSource::HOME;
    ui_notify(UiNotifyType::Info, "Playlist deleted",
              g_deleted_playlist.name + " was removed.", 6.0f, "Undo",
              &undo_delete_playlist);
}

static int find_playlist_by_name(const AppState &state, const std::string &name)
{
    for (int i = 0; i < (int)state.playlists.size(); ++i)
        if (state.playlists[i].name == name)
            return i;
    return -1;
}

// Shared playlist right-click menu (Playlists tab rows and sidebar rows).
// The caller opens `popup_id` inside the row's PushID scope, then calls this
// to render the menu. Destructive or tab-switching actions are only recorded
// here; ui_playlist_context_tick() and draw_playlists_panel() apply them once
// the list iteration is over.
void ui_playlist_context_menu(AppState &state, int index, const char *popup_id)
{
    if (index < 0 || index >= (int)state.playlists.size())
        return;
    const Playlist &pl = state.playlists[index];
    const UiMetrics &m = ui_m();
    static double s_ctx_start = -1.0;
    static uint64_t s_ctx_frame = 0;
    const uint64_t ctx_frame = ImGui::GetFrameCount();
    if (ctx_frame > s_ctx_frame + 1)
        s_ctx_start = -1.0;
    const bool pl_glass = ui_popup_glass_supported();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(m.space_4, m.space_3 + 2.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, m.radius_md);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
                          pl_glass ? ImVec4(0, 0, 0, 0) : ui_popup_bg());
    ImGui::PushStyleColor(ImGuiCol_Border,
                          pl_glass ? ImVec4(0, 0, 0, 0) : ui_c().border_soft);
    ImGui::SetNextWindowSizeConstraints(ImVec2(230.0f * m.layout_scale, 0.0f),
                                        ImVec2(380.0f * m.layout_scale, FLT_MAX));
    if (ImGui::BeginPopup(popup_id))
    {
        s_ctx_frame = ctx_frame;
        if (ImGui::IsWindowAppearing())
        {
            s_ctx_start = ImGui::GetTime();
            if (ui_animations_enabled())
                ui_anim_request();
        }
        float ctx_a = 1.0f;
        float ctx_scale = 1.0f;
        if (ui_animations_enabled() && s_ctx_start >= 0.0)
        {
            const float t = (float)std::min(
                1.0, (ImGui::GetTime() - s_ctx_start) / ui_anim_duration(0.16));
            const float t2 = 1.0f - std::exp2(-10.0f * t); // expo-out
            ctx_a = t2;
            ctx_scale = 0.86f + 0.14f * t2;
            if (t < 1.0f)
                ui_anim_request();
        }
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, ctx_a);
        ImDrawList *pdl = ImGui::GetWindowDrawList();
        if (pl_glass)
        {
            pdl->ChannelsSplit(2);
            pdl->ChannelsSetCurrent(1);
        }
        if (ui_menu_row("Rename", UiIcon::Pencil))
            g_pending_rename_name = pl.name;
        if (ui_menu_row("Duplicate playlist", UiIcon::Copy))
        {
            // Local-only copy: it gets its own name and is not linked to the
            // server counterpart until the user explicitly sends it.
            std::string name = pl.name + " copy";
            int n = 2;
            while (find_playlist_by_name(state, name) >= 0)
                name = pl.name + " copy " + std::to_string(n++);
            Playlist copy = pl;
            copy.name = name;
            state.playlists.push_back(copy);
            save_playlist(name, copy.tracks);
            ui_notify(UiNotifyType::Success, "Playlist duplicated", name, 4.0f);
            state.repaint_requested = true;
        }
        if (ui_menu_row("Send to YouTube Music", UiIcon::CloudUp))
            wb_push_playlist(pl.name, pl.tracks);
        if (playlist_sync_enabled(pl.name))
        {
            if (ui_menu_row("Stop syncing to YouTube", UiIcon::CloudOff, false, false,
                            false))
            {
                set_playlist_sync(pl.name, false);
                ui_notify(UiNotifyType::Info, "Stopped syncing",
                          pl.name + " stays local from now on.", 4.5f);
                state.repaint_requested = true;
            }
        }
        if (ui_menu_row("Export as MP3", UiIcon::Download))
            open_playlist_mp3_export(state, pl.name, pl.tracks);
        if (ui_menu_row("Export as M3U", UiIcon::Download))
            open_export(state, index, false);
        if (ui_menu_row("Export as XSPF", UiIcon::Download))
            open_export(state, index, true);
        if (ui_menu_row("Delete playlist", UiIcon::Close, true))
            g_pending_delete = index;
        if (pl_glass)
        {
            pdl->ChannelsSetCurrent(0);
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            const ImVec2 wmax(wp.x + ws.x, wp.y + ws.y);
            const ImTextureID tex = ui_popup_blur_attach(pdl, wp, wmax);
            if (tex)
                ui_popup_glass_paint(pdl, tex, wp, wmax, m.radius_md, ctx_a);
            pdl->ChannelsMerge();
        }
        if (ctx_scale < 0.999f && pdl->VtxBuffer.Size > 0)
        {
            const ImVec2 anchor = ImGui::GetWindowPos();
            ImDrawVert *verts = pdl->VtxBuffer.Data;
            for (int v = 0; v < pdl->VtxBuffer.Size; ++v)
            {
                verts[v].pos.x = anchor.x + (verts[v].pos.x - anchor.x) * ctx_scale;
                verts[v].pos.y = anchor.y + (verts[v].pos.y - anchor.y) * ctx_scale;
            }
        }
        ImGui::PopStyleVar(); // ImGuiStyleVar_Alpha
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

// Apply context-menu actions that must run outside the list loop. Called once
// per frame from the main content window (see draw_main_ui).
void ui_playlist_context_tick(AppState &state)
{
    if (g_pending_delete >= 0)
    {
        const int index = g_pending_delete;
        g_pending_delete = -1;
        delete_playlist_at(state, index);
    }
    // Rename/export dialogs live in the Playlists panel; bring it up so the
    // pending request can be consumed there.
    if ((!g_pending_rename_name.empty() || !g_pending_export_name.empty()) &&
        state.current_tab != Tab::Playlists)
        ui_activate_tab(state, Tab::Playlists);
}

// ---------------------------------------------------------------------------
// Unified Playlists: YouTube playlists are pulled read-only into the same
// panel by default (settings.playlist_pull). Pushing stays opt-in per local
// playlist.
// ---------------------------------------------------------------------------

void ensure_youtube_playlists(AppState &state)
{
    if (backend_is_guest())
        return;
    std::lock_guard<std::recursive_mutex> lock(state.youtube_mutex);
    const bool pull = state.settings.playlist_pull;
    if (!state.youtube_playlists_loaded && !state.youtube_playlists_loading.load())
    {
        std::string raw;
        if (!cache_older_than_auth(youtube_playlists_cache_path()) &&
            read_text_file(youtube_playlists_cache_path(), raw) && !raw.empty())
        {
            auto cached = parse_youtube_playlists_response(raw);
            if (!cached.empty())
            {
                state.youtube_playlists = std::move(cached);
                state.youtube_playlists_loaded = true;
                state.youtube_playlists_refreshed = false;
            }
        }
        if (!state.youtube_playlists_loaded && pull)
        {
            state.youtube_playlists_loading = true;
            const uint64_t token =
                state.youtube_playlists_request.fetch_add(1, std::memory_order_relaxed) + 1;
            tasks::spawn("youtube", [&state, token]() {
                auto pls = fetch_youtube_playlists();
                BackendError err = take_backend_error();
                const bool got = !pls.empty();
                if (!got && err)
                    ui_notify_backend_error(err);
                std::lock_guard<std::recursive_mutex> lock(state.youtube_mutex);
                if (token != state.youtube_playlists_request.load(std::memory_order_relaxed))
                    return;
                if (got)
                    state.youtube_playlists = std::move(pls);
                state.youtube_playlists_loaded = true;
                state.youtube_playlists_loading = false;
                state.youtube_playlists_refreshed = got || !err;
                state.repaint_requested = true;
            });
        }
        return;
    }
    if (!pull)
        return;
    // A cached list is stale by definition: one silent refresh per session.
    if (state.youtube_playlists_loaded && !state.youtube_playlists_loading.load() &&
        !state.youtube_playlists_refreshed && state.youtube_playlists_retry_at == 0.0)
    {
        state.youtube_playlists_loading = true;
        const uint64_t token =
            state.youtube_playlists_request.fetch_add(1, std::memory_order_relaxed) + 1;
        tasks::spawn("youtube", [&state, token]() {
            auto pls = fetch_youtube_playlists();
            BackendError err = take_backend_error();
            const bool got = !pls.empty();
            std::lock_guard<std::recursive_mutex> lock(state.youtube_mutex);
            if (token != state.youtube_playlists_request.load(std::memory_order_relaxed))
                return;
            if (got)
            {
                state.youtube_playlists = std::move(pls);
                state.youtube_playlists_refreshed = true;
            }
            else
            {
                // Leave the cached rows alone and don't retry every frame.
                state.youtube_playlists_refreshed = true;
                state.youtube_playlists_retry_at = 0.0;
            }
            state.youtube_playlists_loading = false;
            state.repaint_requested = true;
        });
    }
}

static void ensure_youtube_playlist_tracks(AppState &state, const std::string &id)
{
    if (id.empty() || backend_is_guest())
        return;
    std::lock_guard<std::recursive_mutex> lock(state.youtube_mutex);
    if (state.youtube_playlist_loading_id == id)
        return;
    if (state.youtube_playlist_loaded_id != id)
    {
        std::string raw;
        const std::string cache_path = youtube_playlist_cache_path(id);
        if (!cache_older_than_auth(cache_path) &&
            read_text_file(cache_path, raw) && !raw.empty())
        {
            auto cached = parse_youtube_playlist_tracks_response(raw);
            if (!cached.empty())
            {
                std::atomic_store(&state.youtube_playlist_tracks,
                                  std::make_shared<const std::vector<Track>>(std::move(cached)));
                state.youtube_playlist_loaded_id = id;
                state.youtube_playlist_loaded_from_cache = true;
            }
        }
    }
    if (state.youtube_playlist_loaded_id != id &&
        state.youtube_playlist_failed_id != id)
    {
        state.youtube_playlist_loading_id = id;
        state.youtube_playlist_loading = true;
        const uint64_t token =
            state.youtube_playlist_request.fetch_add(1, std::memory_order_relaxed) + 1;
        tasks::spawn("youtube-playlist", [&state, id, token]() {
            auto tracks = fetch_youtube_playlist(id);
            BackendError err = take_backend_error();
            const bool got = !tracks.empty() || !err;
            {
                std::lock_guard<std::recursive_mutex> lock(state.youtube_mutex);
                if (token != state.youtube_playlist_request.load(std::memory_order_relaxed))
                    return;
                state.youtube_playlist_loading_id.clear();
                state.youtube_playlist_loading = false;
                if (got)
                {
                    std::atomic_store(
                        &state.youtube_playlist_tracks,
                        std::make_shared<const std::vector<Track>>(std::move(tracks)));
                    state.youtube_playlist_loaded_id = id;
                    state.youtube_playlist_failed_id.clear();
                    state.youtube_playlist_error_msg.clear();
                }
                else
                {
                    state.youtube_playlist_failed_id = id;
                    state.youtube_playlist_error_msg = backend_error_user_message(err);
                }
                state.repaint_requested = true;
            }
            if (!got)
                ui_notify_backend_error(err);
        });
    }
}

static const char *const kPlaylistSortLabels[4] = {"Custom", "Title", "Artist",
                                                   "Duration"};
static const UiIcon kPlaylistSortIcons[4] = {UiIcon::Playlist, UiIcon::Lyrics,
                                             UiIcon::Artist, UiIcon::Equalizer};

static char g_playlist_filter[128] = "";
static std::string g_playlist_filter_owner;
static std::unordered_map<std::string, int> g_playlist_sort_modes;

struct PlaylistDisplayEntry
{
    const Track *track = nullptr;
    int source_index = -1;
};

struct PlaylistBarAction
{
    const char *id = "";
    const char *label = "";
    UiIcon icon = UiIcon::Play;
    bool primary = false;
    bool enabled = true;
    const char *tooltip = nullptr;
    float icon_rotation = 0.0f;
    bool active = false;
};

struct PlaylistBarResult
{
    int clicked = -1;
    ImVec2 clicked_min{};
    ImVec2 clicked_max{};
    bool filter_changed = false;
    bool sort_changed = false;
};

static void playlist_view_owner(const std::string &key)
{
    if (g_playlist_filter_owner != key)
    {
        g_playlist_filter_owner = key;
        g_playlist_filter[0] = '\0';
    }
}

static int &playlist_sort_mode(const std::string &key)
{
    int &mode = g_playlist_sort_modes[key];
    mode = std::max(0, std::min(3, mode));
    return mode;
}

static std::string playlist_lower(std::string s)
{
    for (char &c : s)
        c = (char)std::tolower((unsigned char)c);
    return s;
}

static bool backfill_playlist_durations(std::vector<Track> &tracks)
{
    bool changed = false;
    for (Track &t : tracks)
    {
        if (t.duration_sec > 0)
            continue;
        const std::string path = find_cached_audio_path(t.id);
        if (path.empty())
            continue;
        std::ifstream in(path + ".meta.json");
        if (!in.good())
            continue;
        const std::string text((std::istreambuf_iterator<char>(in)),
                               std::istreambuf_iterator<char>());
        const int duration = persist::extract_int_field(text, "duration_sec");
        if (duration > 0)
        {
            t.duration_sec = duration;
            changed = true;
        }
    }
    return changed;
}

static float playlist_button_width(const char *label, float h)
{
    const UiMetrics &m = ui_m();
    if (!label || !*label)
        return h;
    const float text_w =
        g_ui_fonts.medium->CalcTextSizeA(16.0f * m.text_scale, FLT_MAX, 0.0f, label).x;
    return 15.0f * m.layout_scale + 8.0f * m.layout_scale + text_w + h * 0.9f;
}

static std::string playlist_track_thumb(const Track &t)
{
    if (!t.thumbnail_url.empty())
        return t.thumbnail_url;
    if (t.id.size() == 11 && t.id.rfind("local:", 0) != 0)
        return "https://img.youtube.com/vi/" + t.id + "/hqdefault.jpg";
    return {};
}

static void draw_playlist_mosaic(ImDrawList *dl, const std::vector<Track> &tracks,
                                 ImVec2 pmin, ImVec2 pmax, float rounding,
                                 const std::string &scope)
{
    const UiMetrics &m = ui_m();
    std::vector<std::string> urls;
    for (const Track &t : tracks)
    {
        const std::string u = playlist_track_thumb(t);
        if (u.empty())
            continue;
        if (std::find(urls.begin(), urls.end(), u) == urls.end())
            urls.push_back(u);
        if (urls.size() >= 4)
            break;
    }
    dl->AddRectFilled(pmin, pmax, ui_overlay_u32(0.055f), rounding);
    if (urls.empty())
    {
        const float side = std::min(pmax.x - pmin.x, pmax.y - pmin.y);
        ui_draw_icon(dl, UiIcon::Playlist,
                     ImVec2((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f),
                     side * 0.34f, ui_text_muted_u32(), 1.5f);
        dl->AddRect(pmin, pmax, ui_border_u32(), rounding, 0, 1.0f);
        return;
    }
    if (urls.size() == 1)
    {
        ui_draw_cover(dl, urls[0], pmin, pmax, rounding, 1.0f, UiIcon::Album,
                      (scope + ":0").c_str(), false, false);
        dl->AddRect(pmin, pmax, ui_with_alpha(ui_border_u32(), 0.9f), rounding, 0,
                    1.0f);
        return;
    }
    const float gap = 2.0f * m.layout_scale;
    const float cell = std::max(1.0f, ((pmax.x - pmin.x) - gap) * 0.5f);
    const float cell_r = std::max(2.0f, rounding * 0.34f);
    for (int i = 0; i < 4; ++i)
    {
        const int col = i % 2;
        const int row = i / 2;
        const ImVec2 c0(pmin.x + (float)col * (cell + gap),
                        pmin.y + (float)row * (cell + gap));
        const ImVec2 c1(c0.x + cell, c0.y + cell);
        if ((size_t)i < urls.size())
        {
            const std::string cell_scope = scope + ":" + std::to_string(i);
            ui_draw_cover(dl, urls[(size_t)i], c0, c1, cell_r, 1.0f, UiIcon::Album,
                          cell_scope.c_str(), false, false);
        }
        else
        {
            dl->AddRectFilled(c0, c1, ui_overlay_u32(0.045f), cell_r);
            ui_draw_icon(dl, UiIcon::Album,
                         ImVec2((c0.x + c1.x) * 0.5f, (c0.y + c1.y) * 0.5f),
                         cell * 0.32f, ui_text_muted_u32(), 1.4f);
        }
    }
    dl->AddRect(pmin, pmax, ui_with_alpha(ui_border_u32(), 0.9f), rounding, 0, 1.0f);
}

struct PlaylistMosaicCtx
{
    const std::vector<Track> *tracks = nullptr;
    const std::string *scope = nullptr;
};

static void draw_playlist_hero_art(ImDrawList *dl, ImVec2 pmin, ImVec2 pmax,
                                   float rounding, const void *ctx)
{
    const PlaylistMosaicCtx *mosaic = static_cast<const PlaylistMosaicCtx *>(ctx);
    if (!mosaic || !mosaic->tracks || !mosaic->scope)
        return;
    draw_playlist_mosaic(dl, *mosaic->tracks, pmin, pmax, rounding, *mosaic->scope);
}

// One random fallback subtitle per active playlist id, locked across redraws
// (playback ticks, filtering, hover) and re-rolled only when the playlist
// changes, while avoiding an immediate repeat of the previous line.
static const std::string &playlist_fallback_subtitle(const std::string &playlist_id)
{
    const std::string visit_key =
        playlist_id + "|" + std::to_string(ui_page_epoch());
    static std::string s_active_id;
    static std::string s_active_subtitle;
    static int s_last_index = -1;
    if (s_active_id == visit_key && !s_active_subtitle.empty())
        return s_active_subtitle;
    static std::mt19937 rng(
        (unsigned)std::chrono::steady_clock::now().time_since_epoch().count());
    const int count = (int)jokes::kPlaylistSubtitleCount;
    if (count <= 0)
    {
        s_active_subtitle.clear();
        return s_active_subtitle;
    }
    int idx = (int)(rng() % (unsigned)count);
    if (count > 1 && idx == s_last_index)
        idx = (idx + 1 + (int)(rng() % (unsigned)(count - 1))) % count;
    s_last_index = idx;
    s_active_id = visit_key;
    s_active_subtitle = jokes::kPlaylistSubtitles[idx];
    return s_active_subtitle;
}

static void draw_playlist_hero(AppState &state, const std::vector<Track> &tracks,
                               const std::string &title, const std::string &eyebrow,
                               const std::string &subtitle,
                               const std::string &accent_chip, size_t count,
                               int total_seconds, const std::string &scope)
{
    static uint64_t s_last_epoch = (uint64_t)-1;
    static std::string s_last_scope;
    static double s_start = 0.0;
    const double now = ImGui::GetTime();
    const uint64_t epoch = ui_page_epoch();
    if (s_last_epoch != epoch || s_last_scope != scope || s_start <= 0.0)
    {
        s_last_epoch = epoch;
        s_last_scope = scope;
        s_start = now;
    }
    UiPageAnim anim{now, s_start};
    if (ui_animations_enabled() &&
        (float)(anim.now - anim.start) < ui_anim_delay(0.0f) + ui_anim_duration(0.62f))
        ui_anim_request();

    std::vector<UiHeroChip> chips;
    chips.push_back({accent_chip, true});
    chips.push_back({std::to_string(count) + (count == 1 ? " TRACK" : " TRACKS"), false});
    const std::string dur = ui_format_duration(total_seconds);
    if (!dur.empty())
        chips.push_back({dur, false});

    PlaylistMosaicCtx mosaic{&tracks, &scope};
    std::vector<UiHeroAction> no_actions;
    ui_hero(eyebrow, title.empty() ? std::string("Untitled") : title, subtitle,
            std::string(), UiIcon::Playlist, scope.c_str(), chips, no_actions, anim,
            true, state.settings.hero_backdrop, state.settings.hero_backdrop_strength,
            draw_playlist_hero_art, &mosaic);
}

static bool draw_playlist_filter_field(const char *id, char *buf, size_t buf_size,
                                       ImVec2 pos, float width, float height)
{
    const UiMetrics &m = ui_m();
    if (width < 40.0f)
        return false;
    ImGui::SetCursorScreenPos(pos);
    ui_push_regular(16.5f);
    const float pad_x = 32.0f * m.layout_scale;
    const float pad_y = std::max(1.0f, (height - ImGui::GetFontSize()) * 0.5f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad_x, pad_y));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, height * 0.5f);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ui_c().frame_bg);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ui_c().frame_bg_hovered);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ui_c().frame_bg_active);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::SetNextItemWidth(width);
    ImGui::SetNextItemAllowOverlap();
    const bool edited =
        ImGui::InputTextWithHint(id, "Filter playlist\xE2\x80\xA6", buf, buf_size);
    const bool active = ImGui::IsItemActive();
    const bool hovered = ImGui::IsItemHovered();
    const ImVec2 fpos = ImGui::GetItemRectMin();
    const ImVec2 fmax = ImGui::GetItemRectMax();
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(2);
    ImGui::PopFont();

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float r = height * 0.5f;
    dl->AddRect(fpos, fmax,
                (active || hovered) ? ui_accent_u32(0.55f) : ui_border_u32(), r, 0,
                1.0f);
    ui_draw_icon(dl, UiIcon::Search,
                 ImVec2(fpos.x + 17.0f * m.layout_scale, (fpos.y + fmax.y) * 0.5f),
                 14.5f * m.layout_scale,
                 (active || hovered) ? ui_accent_text_u32() : ui_text_muted_u32(),
                 1.5f);
    bool changed = edited;
    if (buf[0] != '\0')
    {
        const float cb = height * 0.78f;
        ImGui::SetCursorScreenPos(
            ImVec2(fmax.x - cb - 4.0f * m.layout_scale,
                   fpos.y + (height - cb) * 0.5f));
        const std::string clear_id = std::string(id) + "_clear";
        if (ui_icon_button(clear_id.c_str(), UiIcon::Close, cb, false, 0,
                           "Clear filter"))
        {
            buf[0] = '\0';
            changed = true;
        }
    }
    return changed;
}

static bool draw_playlist_sort_control(ImVec2 pos, float width, float height,
                                       int &sort_mode, const char *id)
{
    const UiMetrics &m = ui_m();
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID(id);
    ImGui::InvisibleButton("##sort_button", ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();
    const bool clicked = ImGui::IsItemClicked();
    const ui_kbd::ItemResult kb = ui_kbd::item(height * 0.5f);
    const bool lit = hovered || kb.focused;
    if (lit)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (lit)
        ImGui::SetTooltip("Sort playlist");
    const ImVec2 p1(pos.x + width, pos.y + height);
    const float r = height * 0.5f;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, p1,
                      ImGui::GetColorU32(ImVec4(1, 1, 1, 0.035f + (lit ? 0.045f : 0.0f))),
                      r);
    dl->AddRect(pos, p1, ui_with_alpha(ui_border_u32(), lit ? 1.0f : 0.7f), r, 0, 1.0f);
    const float sort_fs = 16.0f * m.text_scale;
    const char *sort_label = kPlaylistSortLabels[std::clamp(sort_mode, 0, 3)];
    const std::string full_label = std::string("Sort: ") + sort_label;
    const ImVec2 ts =
        g_ui_fonts.medium->CalcTextSizeA(sort_fs, FLT_MAX, 0.0f, full_label.c_str());
    dl->AddText(g_ui_fonts.medium, sort_fs,
                ImVec2(pos.x + 15.0f * m.layout_scale,
                       pos.y + (height - ts.y) * 0.5f),
                lit ? ui_text_u32() : ui_text_dim_u32(), full_label.c_str());
    const float ch = 13.0f * m.layout_scale;
    ui_draw_icon(dl, UiIcon::ChevronDown,
                 ImVec2(p1.x - 15.0f * m.layout_scale, pos.y + height * 0.5f), ch,
                 lit ? ui_accent_text_u32() : ui_text_muted_u32(), 1.7f);
    bool changed = false;
    if (clicked || kb.activated)
        ImGui::OpenPopup("##sort_menu");
    ImGui::SetNextWindowPos(
        ImVec2(pos.x, pos.y + height + m.space_1), ImGuiCond_Always);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(std::max(160.0f * m.layout_scale, width), 0.0f),
        ImVec2(std::max(220.0f * m.layout_scale, width + 50.0f), FLT_MAX));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(m.space_2, m.space_2));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, m.radius_md);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ui_popup_bg());
    ImGui::PushStyleColor(ImGuiCol_Border, ui_c().border_soft);
    if (ImGui::BeginPopup("##sort_menu"))
    {
        for (int i = 0; i < 4; ++i)
        {
            if (ui_menu_row(kPlaylistSortLabels[i], kPlaylistSortIcons[i], false,
                            false, i == sort_mode))
            {
                if (sort_mode != i)
                {
                    sort_mode = i;
                    changed = true;
                }
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    ImGui::PopID();
    return changed;
}

static void sort_playlist_entries(std::vector<PlaylistDisplayEntry> &entries,
                                  int sort_mode)
{
    if (sort_mode <= 0)
        return;
    auto key_title = [](const Track *t) {
        return playlist_lower(t->title.empty() ? "Unknown Title" : t->title);
    };
    auto key_artist = [](const Track *t) {
        return playlist_lower(t->artist.empty() ? "Unknown Artist"
                                                : ui_format_artists(t->artist));
    };
    std::stable_sort(entries.begin(), entries.end(),
                     [&](const PlaylistDisplayEntry &a, const PlaylistDisplayEntry &b) {
                         if (!a.track || !b.track)
                             return a.track != nullptr;
                         if (sort_mode == 1)
                         {
                             const std::string ta = key_title(a.track);
                             const std::string tb = key_title(b.track);
                             if (ta != tb)
                                 return ta < tb;
                         }
                         else if (sort_mode == 2)
                         {
                             const std::string aa = key_artist(a.track);
                             const std::string ab = key_artist(b.track);
                             if (aa != ab)
                                 return aa < ab;
                         }
                         else if (sort_mode == 3)
                         {
                             if (a.track->duration_sec != b.track->duration_sec)
                                 return a.track->duration_sec < b.track->duration_sec;
                         }
                         return a.source_index < b.source_index;
                     });
}

static std::vector<PlaylistDisplayEntry>
build_playlist_entries(const std::vector<Track> &base, int sort_mode,
                       const std::vector<int> *source_indices = nullptr)
{
    std::vector<PlaylistDisplayEntry> entries;
    const std::string filter = playlist_lower(g_playlist_filter);
    entries.reserve(base.size());
    for (size_t i = 0; i < base.size(); ++i)
    {
        const Track &t = base[i];
        if (!filter.empty())
        {
            const std::string hay =
                playlist_lower((t.title.empty() ? "Unknown Title" : t.title) + " " +
                               (t.artist.empty() ? "Unknown Artist" : t.artist) + " " +
                               t.album);
            if (hay.find(filter) == std::string::npos)
                continue;
        }
        int src = (int)i;
        if (source_indices && i < source_indices->size())
            src = (*source_indices)[i];
        entries.push_back({&t, src});
    }
    sort_playlist_entries(entries, sort_mode);
    return entries;
}

static bool draw_playlist_filter_empty_state(const char *query, bool &cleared)
{
    const UiMetrics &m = ui_m();
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const std::string raw =
        query && *query ? std::string("No tracks match \"") + query + "\""
                        : std::string("No tracks match");
    const std::string title = ui_ellipsize(
        g_ui_fonts.medium, 22.0f, raw, std::max(80.0f, avail_w - m.space_6 * 2.0f));
    const std::string subtitle = jokes::pick(
        std::string("filter_no_match|") + raw + "|" +
            std::to_string(ui_page_epoch()),
        "filter_no_match", jokes::kFilterNoMatchLines);
    ui_empty_state(UiIcon::Search, title.c_str(), subtitle.c_str());
    const char *label = "Clear filter";
    const float btn_w =
        std::max(ImGui::CalcTextSize(label).x + m.space_6, m.control_h * 2.0f);
    const ImVec2 btn(btn_w, m.control_h);
    ImGui::SetCursorScreenPos(
        ImVec2(start.x + (avail_w - btn.x) * 0.5f,
               ImGui::GetCursorScreenPos().y + m.space_4));
    cleared = ui_ghost_button(label, btn);
    return cleared;
}

static PlaylistBarResult draw_playlist_bar(
    const std::vector<PlaylistBarAction> &actions, const char *id_prefix, int &sort_mode)
{
    const UiMetrics &m = ui_m();
    PlaylistBarResult result;
    const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float h = 32.0f * m.layout_scale;
    const float gap = m.space_2;
    const ImVec2 origin = ImGui::GetCursorScreenPos();

    float x = origin.x;
    float y = origin.y;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    for (size_t i = 0; i < actions.size(); ++i)
    {
        const PlaylistBarAction &action = actions[i];
        const float w = playlist_button_width(action.label, h);
        if (x > origin.x && x + w > origin.x + avail)
        {
            x = origin.x;
            y += h + gap;
        }
        const bool clicked =
            ui_pill_button(action.id, action.label, action.icon, ImVec2(x, y),
                           ImVec2(w, h), action.primary, 1.0f, action.enabled,
                           action.icon_rotation, action.active);
        const ImVec2 b0(x, y), b1(x + w, y + h);
        if (ImGui::IsWindowHovered() && ImGui::IsMouseHoveringRect(b0, b1))
        {
            const char *tip = action.tooltip
                                  ? action.tooltip
                                  : ((action.label && action.label[0]) ? action.label
                                                                       : nullptr);
            if (tip)
                ImGui::SetTooltip("%s", tip);
        }
        if (clicked && result.clicked < 0)
        {
            result.clicked = (int)i;
            result.clicked_min = b0;
            result.clicked_max = b1;
        }
        x += w + gap;
    }

    // Responsive filter/sort toolbar matching the Downloads rhythm: the
    // filter pill keeps the same fixed-height control size and caps around
    // 300px, while the sort pill hugs the right edge. Both sit directly above
    // the table header.
    const float toolbar_y = y + h + m.space_2;
    float sort_w = 0.0f;
    for (int i = 0; i < 4; ++i)
    {
        const std::string candidate =
            std::string("Sort: ") + kPlaylistSortLabels[i];
        sort_w = std::max(sort_w, playlist_button_width(candidate.c_str(), h));
    }
    sort_w = std::min(sort_w, avail);
    const float desired_filter =
        std::clamp(avail * 0.38f, 240.0f * m.layout_scale, 300.0f * m.layout_scale);
    const float max_filter =
        std::max(120.0f * m.layout_scale, avail - sort_w - m.space_3);
    const float filter_w = std::min(desired_filter, max_filter);
    const bool stack_toolbar = avail < std::max(120.0f * m.layout_scale,
                                                filter_w + gap + sort_w);
    const std::string filter_id = std::string("##") + id_prefix + "_filter";
    const std::string sort_id = std::string("##") + id_prefix + "_sort";
    float toolbar_bottom = toolbar_y + h;
    if (stack_toolbar)
    {
        result.filter_changed = draw_playlist_filter_field(
            filter_id.c_str(), g_playlist_filter, sizeof(g_playlist_filter),
            ImVec2(origin.x, toolbar_y), avail, h);
        const float sort_y = toolbar_y + h + gap;
        result.sort_changed = draw_playlist_sort_control(
            ImVec2(origin.x + avail - sort_w, sort_y), sort_w, h, sort_mode,
            sort_id.c_str());
        toolbar_bottom = sort_y + h;
    }
    else
    {
        result.filter_changed = draw_playlist_filter_field(
            filter_id.c_str(), g_playlist_filter, sizeof(g_playlist_filter),
            ImVec2(origin.x, toolbar_y), filter_w, h);
        result.sort_changed = draw_playlist_sort_control(
            ImVec2(origin.x + avail - sort_w, toolbar_y), sort_w, h, sort_mode,
            sort_id.c_str());
    }
    (void)dl;
    ImGui::SetCursorScreenPos(ImVec2(origin.x, toolbar_bottom));
    ImGui::Dummy(ImVec2(avail, m.space_3));
    return result;
}

static void draw_spotify_import_popup(AppState &state)
{
    if (state.spotify_open_import_requested.exchange(false))
        ImGui::OpenPopup("##spotify_import");
    const UiMetrics &m = ui_m();
    const bool spotify_connected =
        std::filesystem::exists(p100_config_path("spotify.json"));
    const bool sp_glass = ui_popup_glass_supported();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(m.space_4, m.space_3 + 2.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, m.radius_md);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, sp_glass ? ImVec4(0, 0, 0, 0) : ui_popup_bg());
    ImGui::PushStyleColor(ImGuiCol_Border, sp_glass ? ImVec4(0, 0, 0, 0) : ui_c().border_soft);
    ImGui::SetNextWindowSizeConstraints(ImVec2(380.0f * m.layout_scale, 0.0f),
                                        ImVec2(540.0f * m.layout_scale, FLT_MAX));
    if (ImGui::BeginPopup("##spotify_import"))
    {
        ImDrawList *sdl = ImGui::GetWindowDrawList();
        if (sp_glass)
        {
            sdl->ChannelsSplit(2);
            sdl->ChannelsSetCurrent(1);
        }
        if (s_spotify_import_complete)
        {
            s_spotify_import_complete = false;
            ImGui::CloseCurrentPopup();
        }
        ui_push_medium(22.0f);
        ImGui::TextUnformatted("Import from Spotify");
        ImGui::PopFont();
        ui_push_small();
        ImGui::PushTextWrapPos(ImGui::GetCursorPosX() + 430.0f * m.layout_scale);
        ImGui::TextColored(ui_c().text_muted,
                           "Pick a playlist from your Spotify library, or paste a share link. Liked Songs is included once Spotify is connected.");
        ImGui::PopTextWrapPos();
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, m.space_2));

        if (spotify_connected)
            ImGui::TextColored(ui_c().accent_text, "Spotify connected");
        else
            ImGui::TextColored(ui_c().text_muted, "Spotify not connected");
        if (spotify_connected)
        {
            ImGui::SameLine();
            if (ui_pill_button("spotify_refresh", "Refresh library", UiIcon::Refresh,
                               ImGui::GetCursorScreenPos(),
                               ImVec2(176.0f * m.layout_scale, m.control_h), false,
                               1.0f, !state.spotify_library_running.load()))
            {
                state.spotify_library_loaded = false;
                refresh_spotify_library(state);
            }
        }

        if (spotify_connected)
        {
            if (!state.spotify_library_loaded.load() && !state.spotify_library_running.load())
                refresh_spotify_library(state);
            if (state.spotify_library_running.load())
            {
                ImGui::TextColored(ui_c().text_muted, "Loading your Spotify playlists...");
                ui_anim_request();
            }
            else
            {
                auto error = std::atomic_load(&state.spotify_library_error);
                auto library = std::atomic_load(&state.spotify_playlists);
                if (error && !error->empty())
                {
                    ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.42f, 1.0f), "%s",
                                       error->c_str());
                    if (ui_pill_button("spotify_retry", "Retry", UiIcon::Refresh,
                                       ImGui::GetCursorScreenPos(),
                                       ImVec2(112.0f * m.layout_scale, m.control_h),
                                       false, 1.0f, true))
                        refresh_spotify_library(state);
                }
                else if (library && !library->empty())
                {
                    const float list_w = 430.0f * m.layout_scale;
                    const float list_h = std::min(240.0f * m.layout_scale,
                                                  ImGui::GetIO().DisplaySize.y * 0.36f);
                    ImGui::BeginChild("##spotify_library", ImVec2(list_w, list_h),
                                      ImGuiChildFlags_None,
                                      ImGuiWindowFlags_NoBackground |
                                          ImGuiWindowFlags_NoScrollWithMouse);
                    smooth_scroll_child();
                    ui_scroll_top_begin();
                    for (const auto &entry : *library)
                        spotify_library_row(state, entry, list_w - m.space_2);
                    ui_draw_scroll_edge_fades(state.settings.edge_fade_height);
                    ImGui::EndChild();
                }
                else
                {
                    ImGui::TextColored(ui_c().text_muted,
                                       "No Spotify playlists were found on this account.");
                }
            }
        }

        ImGui::Dummy(ImVec2(0.0f, m.space_2));
        {
            const float field_pad_y =
                std::max(4.0f, (m.control_h - ImGui::GetTextLineHeight()) * 0.5f);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                                ImVec2(m.space_3, field_pad_y));
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, m.radius_sm);
            ImGui::PushStyleColor(ImGuiCol_FrameBg, ui_overlay_vec4(0.06f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ui_overlay_vec4(0.09f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ui_overlay_vec4(0.12f));
            ImGui::PushStyleColor(ImGuiCol_Border, ui_c().border_soft);
            ImGui::SetNextItemWidth(430.0f * m.layout_scale);
            ImGui::InputTextWithHint("##spotify_url", "Paste a playlist link or ID",
                                     s_spotify_url, sizeof(s_spotify_url));
            ImGui::PopStyleColor(4);
            ImGui::PopStyleVar(2);
        }
        if (state.spotify_import_running.load())
        {
            const SpotifyProgress progress = read_spotify_progress();
            if (progress.total > 0)
            {
                const float frac = std::min(1.0f, (float)progress.done /
                                                     (float)progress.total);
                ui_push_small();
                ImGui::TextColored(ui_c().text_muted,
                                   progress.phase == "done" ? "Matched %d / %d"
                                                            : "Matching %d / %d",
                                   progress.done, progress.total);
                ImGui::PopFont();
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ui_c().accent);
                ImGui::ProgressBar(frac, ImVec2(-1.0f, 6.0f * m.layout_scale), "");
                ImGui::PopStyleColor();
            }
            else
            {
                ImGui::TextColored(ui_c().text_muted, "Reading the Spotify playlist...");
            }
            ui_anim_request();
        }
        auto result = std::atomic_load(&state.spotify_import_result);
        if (result && !result->error.empty())
            ImGui::TextColored(ImVec4(0.95f, 0.42f, 0.42f, 1.0f), "%s", result->error.c_str());
        if (!state.spotify_import_running.load() && !s_spotify_unmatched.empty())
        {
            ImGui::Dummy(ImVec2(0.0f, m.space_2));
            ImGui::TextColored(ui_c().text_muted,
                               "%d track(s) could not be matched confidently:",
                               (int)s_spotify_unmatched.size());
            const size_t shown = std::min<size_t>(s_spotify_unmatched.size(), 6);
            for (size_t i = 0; i < shown; ++i)
                ImGui::TextColored(ui_c().text_muted, "- %s",
                                   s_spotify_unmatched[i].c_str());
            if (s_spotify_unmatched.size() > shown)
                ImGui::TextColored(ui_c().text_muted, "...and %d more",
                                   (int)(s_spotify_unmatched.size() - shown));
        }
        {
            const float bh = m.control_h;
            const float import_w = 158.0f * m.layout_scale;
            const float login_w = 200.0f * m.layout_scale;
            const ImVec2 row = ImGui::GetCursorScreenPos();
            if (ui_pill_button("spotify_import_link", "Import link", UiIcon::Download,
                               row, ImVec2(import_w, bh), true, 1.0f,
                               !state.spotify_import_running.load()))
                begin_spotify_import(state);
            if (ui_pill_button("spotify_login",
                               spotify_connected ? "Reconnect Spotify" : "Sign in to Spotify",
                               UiIcon::Check,
                               ImVec2(row.x + import_w + m.space_2, row.y),
                               ImVec2(login_w, bh), false, 1.0f,
                               !state.spotify_login_running.load()))
                start_spotify_login(state);
        }
        if (state.spotify_login_running.load())
            ImGui::TextColored(ui_c().text_muted, "Waiting for Spotify sign-in...");

        if (sp_glass)
        {
            sdl->ChannelsSetCurrent(0);
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            const ImVec2 wmax(wp.x + ws.x, wp.y + ws.y);
            const ImTextureID tex = ui_popup_blur_attach(sdl, wp, wmax);
            if (tex)
                ui_popup_glass_paint(sdl, tex, wp, wmax, m.radius_md, 1.0f);
            sdl->ChannelsMerge();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
    finish_spotify_import(state);
}


static void draw_playlists_youtube_contents(AppState &state)
{
    if (backend_is_guest())
    {
        if (ui_sign_in_state("Sign in to YouTube Music",
                             "Your YouTube Music playlists need an active session. "
                             "Sign in again from Settings to reload them.") == 1)
        {
            state.settings_focus_auth = true;
            ui_activate_tab(state, Tab::Settings);
            state.repaint_requested = true;
        }
        return;
    }
    const UiMetrics &m = ui_m();
    const YouTubePlaylist *pl = nullptr;
    for (const auto &entry : state.youtube_playlists)
        if (entry.id == state.playlists_youtube_id)
        {
            pl = &entry;
            break;
        }
    if (!pl)
    {
        ui_empty_state(UiIcon::Playlist, "Playlist unavailable",
                       "Refresh the YouTube Music playlists from the sidebar");
        return;
    }

    ensure_youtube_playlist_tracks(state, pl->id);
    auto tracks = std::atomic_load(&state.youtube_playlist_tracks);
    const bool current = state.youtube_playlist_loaded_id == pl->id;
    const bool loading = state.youtube_playlist_loading.load() &&
                         state.youtube_playlist_loading_id == pl->id;

    auto download_all = [&]() {
        std::vector<Track> batch;
        if (tracks)
            for (const Track &t : *tracks)
                if (t.id.size() == 11 && find_cached_audio_path(t.id).empty())
                    batch.push_back(t);
        state.download_batch = std::move(batch);
        state.download_batch_name = pl->title;
        ui_notify(UiNotifyType::Info, "Downloading playlist",
                  std::to_string(state.download_batch.size()) +
                      " tracks queued with lyrics and artwork.",
                  5.0f);
        state.repaint_requested = true;
    };
    auto export_mp3 = [&]() {
        if (tracks)
            open_playlist_mp3_export(state,
                                     pl->title.empty() ? "YouTube playlist" : pl->title,
                                     *tracks);
    };
    auto refresh_tracks = [&]() {
        state.youtube_playlist_loaded_id.clear();
        state.youtube_playlist_failed_id.clear();
        state.repaint_requested = true;
    };

    if (state.yt_action_id == pl->id)
    {
        if (current && tracks && !tracks->empty())
        {
            const int kind = state.yt_action_kind;
            state.yt_action_id.clear();
            state.yt_action_kind = 0;
            if (kind == 1)
                ui_play_track(state, tracks->front(), 0);
            else if (kind == 2)
                download_all();
            else if (kind == 3)
                export_mp3();
        }
        else if (!loading && state.youtube_playlist_failed_id == pl->id)
        {
            state.yt_action_id.clear();
            state.yt_action_kind = 0;
        }
    }

    const std::string owner_key = "yt:" + pl->id;
    playlist_view_owner(owner_key);
    int &sort_mode = playlist_sort_mode(owner_key);
    const bool have_tracks = current && tracks && !tracks->empty();
    const int count = have_tracks ? (int)tracks->size()
                                  : (pl->count > 0 ? pl->count : 0);
    const int total_seconds = have_tracks ? ui_tracks_duration(*tracks) : 0;
    static const std::vector<Track> kEmptyTracks;
    const std::string yt_subtitle =
        playlist_fallback_subtitle("yt:" + pl->id);
    draw_playlist_hero(state, have_tracks ? *tracks : kEmptyTracks,
                       pl->title.empty() ? "Untitled" : pl->title, "YOUTUBE PLAYLIST",
                       yt_subtitle, "YOUTUBE",
                       (size_t)std::max(0, count), total_seconds, owner_key);

    std::vector<PlaylistBarAction> actions = {
        {"yt_play_all", "Play all", UiIcon::Play, true, have_tracks, nullptr},
        {"yt_shuffle", "Shuffle", UiIcon::Shuffle, false, tracks && tracks->size() > 1,
         "Shuffle playlist"},
        {"yt_download_all", "Download all", UiIcon::Download, false, have_tracks,
         "Download audio, lyrics and artwork"},
        {"yt_export_mp3", "Export MP3", UiIcon::Download, false, have_tracks, nullptr},
        {"yt_refresh", "Refresh", UiIcon::Refresh, false, !loading,
         "Refresh tracks from YouTube Music"},
    };
    PlaylistBarResult bar =
        draw_playlist_bar(actions, "yt", sort_mode);
    if (bar.filter_changed || bar.sort_changed)
        ui_scroll_to_top();

    const bool has_album = tracks && ui_tracks_have_album(*tracks);
    std::vector<PlaylistDisplayEntry> entries;
    if (have_tracks)
        entries = build_playlist_entries(*tracks, sort_mode);

    if (bar.clicked == 0)
    {
        if (!entries.empty())
            ui_play_track(state, *entries.front().track, entries.front().source_index);
        else if (have_tracks)
            ui_play_track(state, tracks->front(), 0);
    }
    else if (bar.clicked == 1 && entries.size() > 1)
    {
        set_shuffle_enabled(state, true);
        const std::size_t pick = random_track_index(entries.size());
        ui_play_track(state, *entries[pick].track, entries[pick].source_index);
    }
    else if (bar.clicked == 2)
        download_all();
    else if (bar.clicked == 3)
        export_mp3();
    else if (bar.clicked == 4)
        refresh_tracks();

    if (!have_tracks)
    {
        if (loading)
        {
            ui_empty_state(
                UiIcon::Equalizer, "Loading playlist",
                jokes::pick("loading|yt_playlist|" + pl->id + "|" +
                                std::to_string(ui_page_epoch()) + "|" +
                                std::to_string(state.youtube_playlist_request.load()),
                            "loading", jokes::kLoadingLines)
                    .c_str());
            ui_anim_request();
        }
        else if (!state.youtube_playlist_failed_id.empty() &&
                 state.youtube_playlist_failed_id == pl->id)
        {
            if (ui_error_state(state.youtube_playlist_error_msg.empty()
                                   ? "Couldn't load this playlist"
                                   : state.youtube_playlist_error_msg.c_str()))
            {
                state.youtube_playlist_failed_id.clear();
                state.youtube_playlist_error_msg.clear();
                state.repaint_requested = true;
            }
        }
        else
        {
            ui_empty_state(
                UiIcon::Playlist, "Playlist is empty",
                jokes::pick("empty|yt_playlist|" + pl->id + "|" +
                                std::to_string(ui_page_epoch()),
                            "empty_playlists", jokes::kEmptyYouTube)
                    .c_str());
        }
        return;
    }

    if (entries.empty())
    {
        if (g_playlist_filter[0] != '\0')
        {
            bool clear_filter = false;
            draw_playlist_filter_empty_state(g_playlist_filter, clear_filter);
            if (clear_filter)
            {
                g_playlist_filter[0] = '\0';
                ui_scroll_to_top();
                state.repaint_requested = true;
            }
        }
        else
        {
            ui_empty_state(
                UiIcon::Search, "No tracks match",
                jokes::pick("no_match|yt_playlist|" + pl->id + "|" +
                                std::to_string(ui_page_epoch()),
                            "filter_no_match", jokes::kFilterNoMatchLines)
                    .c_str());
        }
        return;
    }

    TrackRowOptions header_opt;
    header_opt.show_rank = true;
    header_opt.show_duration = true;
    header_opt.show_album = has_album;
    ui_track_row_header(header_opt, ui_elem("list_thumb", 44.0f), false);

    const double reveal_start =
        ui_anim_track_list_reveal(("playlist:yt:" + pl->id).c_str(), *tracks);
    const int row_count = (int)entries.size();
    const float row_pitch = ui_track_row_pitch(ui_elem("list_thumb", 44.0f));
    const int active_entry =
        (state.current_playlist_source == PlaylistSource::YOUTUBE_PLAYLIST &&
         state.playing_youtube_playlist_id == pl->id)
            ? state.current_track_index
            : -1;
    ImGuiListClipper clipper;
    clipper.Begin(row_count, row_pitch);
    while (clipper.Step())
        for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
        {
            const PlaylistDisplayEntry &entry = entries[(size_t)i];
            const Track &track = *entry.track;
            TrackRowOptions opt;
            opt.show_rank = true;
            opt.rank = i + 1;
            opt.show_duration = true;
            opt.show_album = has_album;
            opt.art_size = ui_elem("list_thumb", 44.0f);
            opt.reveal_start = reveal_start;
            opt.reveal_index = std::max(0, i - clipper.DisplayStart);
            opt.selected = state.selected_track_ids.count(track.id) > 0;
            opt.use_entry_active = true;
            opt.entry_index = entry.source_index;
            opt.active_entry_index = active_entry;
            opt.play_index = entry.source_index >= 0 ? entry.source_index : i;
            ui_track_row(state, track, i, opt);
        }
    ImGui::Dummy(ImVec2(0.0f, m.bottom_h + 20.0f * m.layout_scale));
}

void ui_youtube_playlist_context_menu(AppState &state, const std::string &id,
                                      const char *popup_id)
{
    if (id.empty() || !popup_id)
        return;
    const UiMetrics &m = ui_m();
    const bool glass = ui_popup_glass_supported();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(m.space_4, m.space_3 + 2.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, m.radius_md);
    ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_PopupBg,
                          glass ? ImVec4(0, 0, 0, 0) : ui_popup_bg());
    ImGui::PushStyleColor(ImGuiCol_Border,
                          glass ? ImVec4(0, 0, 0, 0) : ui_c().border_soft);
    ImGui::SetNextWindowSizeConstraints(ImVec2(240.0f * m.layout_scale, 0.0f),
                                        ImVec2(380.0f * m.layout_scale, FLT_MAX));
    if (ImGui::BeginPopup(popup_id))
    {
        ImDrawList *pdl = ImGui::GetWindowDrawList();
        if (glass)
        {
            pdl->ChannelsSplit(2);
            pdl->ChannelsSetCurrent(1);
        }
        const YouTubePlaylist *pl = nullptr;
        for (const auto &entry : state.youtube_playlists)
            if (entry.id == id)
            {
                pl = &entry;
                break;
            }
        const std::string title = pl ? pl->title : std::string();
        (void)title;
        auto select_it = [&]() {
            state.current_tab = Tab::Playlists;
            state.playlists_youtube_id = id;
            state.selected_playlist_index = -1;
            state.current_playlist_source = PlaylistSource::YOUTUBE_PLAYLIST;
            ensure_youtube_playlist_tracks(state, id);
            ui_history_navigate_current(state);
            state.repaint_requested = true;
        };
        auto request = [&](int kind) {
            select_it();
            state.yt_action_id = id;
            state.yt_action_kind = kind;
            ImGui::CloseCurrentPopup();
        };
        if (ui_menu_row("Play all", UiIcon::Play))
            request(1);
        if (ui_menu_row("Download all (audio + lyrics)", UiIcon::Download))
            request(2);
        if (ui_menu_row("Export as MP3", UiIcon::Download))
            request(3);
        if (ui_menu_row("Refresh from YouTube", UiIcon::Refresh))
        {
            state.youtube_playlist_loaded_id.clear();
            state.youtube_playlist_failed_id.clear();
            state.youtube_playlist_loading_id.clear();
            state.youtube_playlist_refreshed_id.clear();
            select_it();
            ImGui::CloseCurrentPopup();
        }
        (void)title;
        if (glass)
        {
            pdl->ChannelsSetCurrent(0);
            const ImVec2 wp = ImGui::GetWindowPos();
            const ImVec2 ws = ImGui::GetWindowSize();
            const ImVec2 wmax(wp.x + ws.x, wp.y + ws.y);
            const ImTextureID tex = ui_popup_blur_attach(pdl, wp, wmax);
            if (tex)
                ui_popup_glass_paint(pdl, tex, wp, wmax, m.radius_md);
            pdl->ChannelsMerge();
        }
        ImGui::EndPopup();
    }
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);
}

void draw_playlists_panel(AppState &state)
{
    const UiMetrics &m = ui_m();
    ensure_youtube_playlists(state);
    static int rename_index = -1;
    static char rename_buf[128] = "";
    bool open_rename = false;

    ImGui::BeginChild("PlaylistTracks", ImVec2(0, 0), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse);
    smooth_scroll_child();
    ui_scroll_top_begin();

    if (!state.playlists_youtube_id.empty())
    {
        draw_playlists_youtube_contents(state);
    }
    else if (state.selected_playlist_index < 0 ||
             state.selected_playlist_index >= (int)state.playlists.size())
    {
        ui_empty_state(
            UiIcon::Playlist, "Select a playlist",
            jokes::pick("empty|select_playlist|" + std::to_string(ui_page_epoch()),
                        "empty_playlists", jokes::kEmptyPlaylists)
                .c_str());
    }
    else
    {
        Playlist &pl = state.playlists[state.selected_playlist_index];
        if (backfill_playlist_durations(pl.tracks))
            save_playlist(pl.name, pl.tracks);
        const int full_seconds = ui_tracks_duration(pl.tracks);
        const std::string owner_key = "local:" + pl.name;
        playlist_view_owner(owner_key);
        int &sort_mode = playlist_sort_mode(owner_key);

        const std::string playlist_id = "local:" + pl.name;
        const std::string subtitle =
            !pl.description.empty() ? pl.description
                                    : playlist_fallback_subtitle(playlist_id);
        draw_playlist_hero(state, pl.tracks, pl.name, "LOCAL PLAYLIST", subtitle,
                           "LOCAL", pl.tracks.size(), full_seconds, owner_key);

        const bool guest = backend_is_guest();
        const bool sync_setting = state.settings.server_sync;
        const bool sync_on = playlist_sync_enabled(pl.name);
        const bool sync_busy = playlist_sync_in_progress(pl.name);
        const char *sync_label = "Sync to YouTube";
        UiIcon sync_icon = UiIcon::CloudUp;
        const char *sync_tip = "Sync playlist to YouTube Music";
        bool sync_enabled = sync_setting && !guest;
        bool sync_active = false;
        float sync_rotation = 0.0f;
        if (guest)
        {
            sync_tip = "Sign in to sync with YouTube Music";
        }
        else if (!sync_setting)
        {
            sync_tip = "Turn on Settings \xE2\x86\x92 YouTube Music "
                       "\xE2\x86\x92 Sync to YouTube Music";
        }
        else if (sync_busy)
        {
            sync_label = "Syncing\xE2\x80\xA6";
            sync_icon = UiIcon::Refresh;
            sync_tip = "Syncing with YouTube Music\xE2\x80\xA6";
            sync_active = true;
            sync_rotation = std::fmod((float)ImGui::GetTime() * 6.0f, 6.2831853f);
            ui_anim_request();
        }
        else if (sync_on)
        {
            sync_label = "Synced";
            sync_icon = UiIcon::Check;
            sync_tip = "Synced with YouTube Music \xE2\x80\x94 click to re-sync";
            sync_active = true;
        }
        std::vector<PlaylistBarAction> actions = {
            {"pl_play_all", "Play all", UiIcon::Play, true, !pl.tracks.empty(), nullptr},
            {"pl_shuffle", "Shuffle", UiIcon::Shuffle, false, pl.tracks.size() > 1,
             "Shuffle playlist"},
            {"pl_export_mp3", "Export MP3", UiIcon::Download, false, !pl.tracks.empty(),
             "Export playlist as MP3"},
            {"pl_sync", sync_label, sync_icon, false, sync_enabled, sync_tip,
             sync_rotation, sync_active},
        };
        if (sync_on)
            actions.push_back({"pl_unsync", "Unsync", UiIcon::CloudOff, false, true,
                               "Stop syncing this playlist to YouTube Music"});
        PlaylistBarResult bar = draw_playlist_bar(actions, "local", sort_mode);
        if (bar.filter_changed || bar.sort_changed)
            ui_scroll_to_top();

        const bool has_album = ui_tracks_have_album(pl.tracks);
        const int count = (int)pl.tracks.size();
        const std::string selection_context = "playlist:" + pl.name;
        if (state.selection_context != selection_context)
        {
            state.selected_track_ids.clear();
            state.selection_anchor.clear();
            state.selection_context = selection_context;
        }
        const std::vector<Track> *base = &pl.tracks;
        const bool global_search = state.local_search_active;
        if (global_search)
            base = &state.local_search_results;

        if (!state.selected_track_ids.empty())
        {
            std::vector<Track> visible;
            for (const Track &t : *base)
                if (state.selected_track_ids.count(t.id) > 0)
                    visible.push_back(t);
            if (!visible.empty())
                ui_selection_bar(state, visible, selection_context.c_str(), true,
                                 false, state.selected_playlist_index);
        }

        std::vector<int> source_map;
        if (global_search)
        {
            source_map.reserve(base->size());
            for (const Track &t : *base)
            {
                int src = 0;
                for (int j = 0; j < (int)pl.tracks.size(); ++j)
                    if (pl.tracks[(size_t)j].id == t.id)
                    {
                        src = j;
                        break;
                    }
                source_map.push_back(src);
            }
        }
        const std::vector<int> *src_ptr = global_search ? &source_map : nullptr;
        std::vector<PlaylistDisplayEntry> entries =
            !base->empty() ? build_playlist_entries(*base, sort_mode, src_ptr)
                           : std::vector<PlaylistDisplayEntry>{};
        const bool reorderable = !global_search && g_playlist_filter[0] == '\0' &&
                                 sort_mode == 0;

        auto sync_now = [&]() {
            if (!state.settings.server_sync)
            {
                ui_notify(UiNotifyType::Info, "Sync is off",
                          "Turn on Settings \xE2\x86\x92 YouTube Music "
                          "\xE2\x86\x92 Sync to YouTube Music first.",
                          6.0f);
                return;
            }
            if (!sync_on)
                set_playlist_sync(pl.name, true);
            wb_sync_playlist(pl.name, pl.tracks);
            ui_notify(UiNotifyType::Success, "Syncing playlist",
                      pl.name + " will appear in YouTube Music.", 5.0f);
            state.repaint_requested = true;
        };

        if (bar.clicked == 0 && !entries.empty())
            ui_play_track(state, *entries.front().track, entries.front().source_index);
        else if (bar.clicked == 0 && !pl.tracks.empty())
            ui_play_track(state, pl.tracks.front(), 0);
        else if (bar.clicked == 1 && entries.size() > 1)
        {
            set_shuffle_enabled(state, true);
            const std::size_t pick = random_track_index(entries.size());
            ui_play_track(state, *entries[pick].track, entries[pick].source_index);
        }
        else if (bar.clicked == 2)
            open_playlist_mp3_export(state, pl.name, pl.tracks);
        else if (bar.clicked == 3 && !sync_busy)
            sync_now();
        else if (bar.clicked == 4 && sync_on)
        {
            set_playlist_sync(pl.name, false);
            ui_notify(UiNotifyType::Info, "Stopped syncing",
                      pl.name + " stays local from now on.", 4.5f);
            state.repaint_requested = true;
        }

        // Empty state still needs a way to play once actions re-enable.
        if (entries.empty())
        {
            if (!pl.tracks.empty())
            {
                if (g_playlist_filter[0] != '\0')
                {
                    bool clear_filter = false;
                    draw_playlist_filter_empty_state(g_playlist_filter, clear_filter);
                    if (clear_filter)
                    {
                        g_playlist_filter[0] = '\0';
                        ui_scroll_to_top();
                        state.repaint_requested = true;
                    }
                }
                else
                {
                    ui_empty_state(
                        UiIcon::Search, "No tracks match",
                        jokes::pick("no_match|local|" + pl.name + "|" +
                                        std::to_string(ui_page_epoch()),
                                    "filter_no_match", jokes::kFilterNoMatchLines)
                            .c_str());
                }
            }
            else
            {
                ui_empty_state(
                    UiIcon::Playlist, "Playlist is empty",
                    jokes::pick("empty|local|" + pl.name + "|" +
                                    std::to_string(ui_page_epoch()),
                                "empty_playlists", jokes::kEmptyPlaylists)
                        .c_str());
            }
        }
        else
        {
            TrackRowOptions header_opt;
            header_opt.show_rank = true;
            header_opt.show_duration = true;
            header_opt.show_album = has_album;
            ui_track_row_header(header_opt, ui_elem("list_thumb", 44.0f), false);

            const std::string reveal_key =
                std::string("playlist:") + pl.name +
                (state.local_search_active ? ":search" : "") +
                (g_playlist_filter[0] ? ":filter" : "");
            const double reveal_start =
                ui_anim_track_list_reveal(reveal_key.c_str(), *base,
                                          (uint64_t)(uintptr_t)base);
            const float row_pitch =
                ui_track_row_pitch(ui_elem("list_thumb", 44.0f));
            auto kbd_list = ui_kbd::list_begin("playlist_tracks", (int)entries.size(),
                                               row_pitch, 1);
            ImGuiListClipper clipper;
            clipper.Begin((int)entries.size(), row_pitch);
            ui_kbd::list_include(clipper);
            int pending_move_from = -1;
            int pending_move_to = -1;
            int pending_drop_from = -1;
            int pending_drop_to = -1;
            const int active_entry =
                (state.current_playlist_source == PlaylistSource::PLAYLIST &&
                 state.playing_playlist_name == pl.name)
                    ? state.current_track_index
                    : -1;
            while (clipper.Step())
                for (int i = clipper.DisplayStart; i < clipper.DisplayEnd; ++i)
                {
                    const PlaylistDisplayEntry &entry = entries[(size_t)i];
                    const Track &track = *entry.track;
                    TrackRowOptions opt;
                    opt.show_rank = true;
                    opt.rank = i + 1;
                    opt.show_duration = true;
                    opt.show_album = has_album;
                    opt.art_size = ui_elem("list_thumb", 44.0f);
                    opt.reveal_start = reveal_start;
                    opt.reveal_index = std::max(0, i - clipper.DisplayStart);
                    opt.selected = state.selected_track_ids.count(track.id) > 0;
                    opt.draggable = reorderable;
                    opt.drag_type = "P100_PLAYLIST";
                    opt.use_entry_active = true;
                    opt.entry_index = entry.source_index;
                    opt.active_entry_index = active_entry;
                    opt.play_index = entry.source_index >= 0 ? entry.source_index : i;
                    TrackRowResult row = ui_track_row(state, track, i, opt);
                    if (!reorderable)
                        continue;
                    if (row.move_by != 0)
                    {
                        const int to = entry.source_index + row.move_by;
                        if (to >= 0 && to < count)
                        {
                            pending_move_from = entry.source_index;
                            pending_move_to = to;
                        }
                    }
                    if (row.drop_received && row.drag_from >= 0 &&
                        row.drag_from < count && row.drop_to >= 0 &&
                        row.drop_to < count)
                    {
                        pending_drop_from = row.drag_from;
                        pending_drop_to = row.drop_to;
                    }
                    if (row.clicked)
                    {
                        if (row.shift_clicked && !state.selection_anchor.empty())
                        {
                            int anchor_idx = -1;
                            for (int j = 0; j < (int)pl.tracks.size(); ++j)
                                if (pl.tracks[(size_t)j].id == state.selection_anchor)
                                {
                                    anchor_idx = j;
                                    break;
                                }
                            if (anchor_idx >= 0)
                            {
                                const int lo = std::min(anchor_idx, entry.source_index);
                                const int hi = std::max(anchor_idx, entry.source_index);
                                for (int j = lo; j <= hi; ++j)
                                    state.selected_track_ids.insert(pl.tracks[(size_t)j].id);
                            }
                            else
                            {
                                state.selected_track_ids.insert(track.id);
                                state.selection_anchor = track.id;
                            }
                        }
                        else if (row.ctrl_clicked)
                        {
                            if (state.selected_track_ids.count(track.id))
                                state.selected_track_ids.erase(track.id);
                            else
                                state.selected_track_ids.insert(track.id);
                            state.selection_anchor = track.id;
                        }
                        else
                        {
                            state.selected_track_ids.clear();
                            state.selection_anchor.clear();
                        }
                    }
                }
            if (pending_drop_from >= 0 && pending_drop_to >= 0)
            {
                pending_move_from = pending_drop_from;
                pending_move_to = pending_drop_to;
            }
            if (pending_move_from >= 0 && pending_move_from < (int)pl.tracks.size())
            {
                Track moved = pl.tracks[(size_t)pending_move_from];
                pl.tracks.erase(pl.tracks.begin() + pending_move_from);
                const int to =
                    std::max(0, std::min((int)pl.tracks.size(), pending_move_to));
                pl.tracks.insert(pl.tracks.begin() + to, std::move(moved));
                save_playlist(pl.name, pl.tracks);
                wb_sync_playlist(pl.name, pl.tracks);
                ui_kbd::row_clicked(to);
            }
            ImGui::Dummy(ImVec2(0.0f, m.bottom_h + 20.0f * m.layout_scale));
        }
    }

    ui_draw_scroll_edge_fades(state.settings.edge_fade_height);
    ImGui::EndChild();

    draw_spotify_import_popup(state);

    if (!g_pending_rename_name.empty())
    {
        const int idx = find_playlist_by_name(state, g_pending_rename_name);
        g_pending_rename_name.clear();
        if (idx >= 0)
        {
            rename_index = idx;
            std::snprintf(rename_buf, sizeof(rename_buf), "%s",
                          state.playlists[idx].name.c_str());
            open_rename = true;
            state.selected_playlist_index = idx;
        }
    }
    if (!g_pending_export_name.empty())
    {
        const int idx = find_playlist_by_name(state, g_pending_export_name);
        const bool xspf = g_pending_export_xspf;
        g_pending_export_name.clear();
        if (idx >= 0)
        {
            state.selected_playlist_index = idx;
            begin_export_popup(state, idx, xspf);
        }
    }

    if (open_rename)
        ImGui::OpenPopup("Rename playlist###RenamePlaylistPopup");

    if (ImGui::BeginPopupModal("Rename playlist###RenamePlaylistPopup", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize))
    {
        ImGui::PushItemWidth(260.0f * m.layout_scale);
        const bool submitted = ImGui::InputText("##renameinput", rename_buf,
                                                sizeof(rename_buf),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopItemWidth();
        bool close = submitted;
        if (!submitted)
        {
            if (ui_primary_button("Rename", ImVec2(100.0f * m.layout_scale, m.button_h)))
                close = true;
            ImGui::SameLine();
            if (ui_ghost_button("Cancel", ImVec2(90.0f * m.layout_scale, m.button_h)))
            {
                rename_index = -1;
                close = true;
            }
        }
        if (close && rename_index >= 0 && rename_index < (int)state.playlists.size())
        {
            std::string name(rename_buf);
            const std::string old = state.playlists[rename_index].name;
            auto names = get_playlist_names();
            if (!name.empty() && name != old &&
                std::find(names.begin(), names.end(), name) == names.end())
            {
                rename_playlist(old, name);
                wb_rename_playlist(old, name);
                state.playlists[rename_index].name = name;
                if (state.playing_playlist_name == old)
                    state.playing_playlist_name = name;
            }
            rename_index = -1;
            ImGui::CloseCurrentPopup();
        }
        else if (close)
        {
            rename_index = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }

    if (ImGui::BeginPopupModal("Export playlist###ExportPlaylistPopup", nullptr,
                               ImGuiWindowFlags_AlwaysAutoResize))
    {
        ui_push_small();
        ImGui::TextColored(ui_c().text_muted, "%s",
                           (s_export.xspf ? "XSPF playlist file" : "M3U playlist file"));
        ImGui::PopFont();
        ImGui::PushItemWidth(360.0f * m.layout_scale);
        const bool submitted = ImGui::InputText("##exportpath", s_export.path,
                                                sizeof(s_export.path),
                                                ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopItemWidth();
        bool do_export = submitted;
        bool close = submitted;
        if (!submitted)
        {
            if (ui_primary_button("Export", ImVec2(100.0f * m.layout_scale, m.button_h)))
            {
                do_export = true;
                close = true;
            }
            ImGui::SameLine();
            if (ui_ghost_button("Cancel", ImVec2(90.0f * m.layout_scale, m.button_h)))
                close = true;
        }
        if (close)
        {
            if (do_export && s_export.index >= 0 &&
                s_export.index < (int)state.playlists.size())
                export_playlist_file(state.playlists[s_export.index], s_export.path,
                                     s_export.xspf);
            s_export.index = -1;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    }
}
