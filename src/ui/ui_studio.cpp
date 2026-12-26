#include "ui.h"
#include "ui_components.h"
#include "ui_icons.h"
#include "ui_theme.h"
#include "local_audio.h"
#include "library.h"
#include "jokes.h"
#include "studio_project.h"
#include "lyrics_clock.h"
#include "auto_sync.h"
#include "mpvplayer.h"
#include "paths.h"

#ifdef P100_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#endif

#include "misc/cpp/imgui_stdlib.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <cwchar>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <numeric>
#include <string>
#include <system_error>
#include <vector>

// ----------------------------------------------------------------------
// Studio: keyboard-first songwriting & lyric-timing workspace.
// ----------------------------------------------------------------------

namespace
{
constexpr int kSectionColorCount = 6;
const ImVec4 kSectionColors[kSectionColorCount] = {
    ImVec4(0.76f, 0.42f, 0.56f, 1.0f),
    ImVec4(0.45f, 0.58f, 0.86f, 1.0f),
    ImVec4(0.50f, 0.74f, 0.62f, 1.0f),
    ImVec4(0.88f, 0.68f, 0.42f, 1.0f),
    ImVec4(0.68f, 0.52f, 0.88f, 1.0f),
    ImVec4(0.82f, 0.50f, 0.44f, 1.0f),
};

const char *kSectionTypes[] = {"Intro", "Verse", "Pre", "Hook", "Bridge", "Outro", "Custom"};
constexpr int kSectionTypeCount = 7;
const char *kBeatTabs[] = {"None (Lyrics Only)", "Local Audio", "YouTube Music"};
const char *kTemplateLabels[] = {"Blank", "Standard Song", "16-Bar Freestyle"};
const char *kTemplateIds[] = {"blank", "standard", "freestyle"};
const char *kSortLabels[] = {"Recent", "Name", "Modified", "BPM"};
const char *kSortIds[] = {"recent", "name", "modified", "bpm"};
const char *kModeLabels[] = {"Write", "Time", "Preview"};
const char *kRailTabs[] = {"Sections", "Scratchpad", "Sync"};
const char *kTimeReactionLabels[] = {"0 ms", "-60 ms", "-80 ms", "-120 ms"};
const int kTimeReactionValues[] = {0, -60, -80, -120};

ImVec4 mixv(const ImVec4 &a, const ImVec4 &b, float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return ImVec4(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                  a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t);
}

ImU32 with_a(const ImVec4 &c, float a)
{
    return ImGui::ColorConvertFloat4ToU32(
        ImVec4(c.x, c.y, c.z, c.w * std::clamp(a, 0.0f, 1.0f)));
}

float ease_out_cubic(float t)
{
    t = std::clamp(t, 0.0f, 1.0f);
    return 1.0f - std::pow(1.0f - t, 3.0f);
}

std::string lower_copy(std::string s)
{
    for (char &c : s)
    {
        const unsigned char u = (unsigned char)c;
        if (u < 0x80)
            c = (char)std::tolower(u);
    }
    return s;
}

std::string trim_copy(const std::string &s)
{
    std::size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ')
        ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ')
        --b;
    return s.substr(a, b - a);
}

ImVec4 studio_panel_surface()
{
    const ImVec4 s = ui_c().surface;
    if (ui_theme_is_light())
        return ImVec4(s.x, s.y, s.z, 1.0f);
    ImVec4 out = mixv(s, ImVec4(0.09f, 0.065f, 0.11f, 1.0f), 0.22f);
    out = mixv(out, ui_c().accent, 0.035f);
    out.w = 1.0f;
    return out;
}

ImVec4 studio_recess_bg()
{
    const ImVec4 s = studio_panel_surface();
    return ui_theme_is_light()
               ? mixv(s, ImVec4(0, 0, 0, 1), 0.055f)
               : mixv(ui_c().bg, ImVec4(0.02f, 0.015f, 0.03f, 1), 0.35f);
}

ImVec4 studio_border()
{
    return ui_theme_is_light() ? ImVec4(0, 0, 0, 0.12f) : ImVec4(1, 1, 1, 0.10f);
}

// Write editor recessed surface: a soft plum-tinted dark, slightly darker
// than the surrounding panel card (never pure black).
ImVec4 studio_editor_surface()
{
    const ImVec4 panel = studio_panel_surface();
    if (ui_theme_is_light())
        return mixv(panel, ImVec4(0.06f, 0.03f, 0.08f, 1.0f), 0.055f);
    ImVec4 out = mixv(panel, ImVec4(0.085f, 0.052f, 0.105f, 1.0f), 0.58f);
    out = mixv(out, ImVec4(0.030f, 0.018f, 0.043f, 1.0f), 0.22f);
    out = mixv(out, ui_c().accent, 0.016f);
    out.w = 1.0f;
    return out;
}

float studio_button_width(const char *label, float min_width = 0.0f)
{
    const UiMetrics &m = ui_m();
    const float fs = 13.5f * m.text_scale;
    const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(
        fs, FLT_MAX, 0.0f, label ? label : "");
    return std::max(min_width, ts.x + 24.0f * m.layout_scale);
}

ImVec4 section_color(int index)
{
    return kSectionColors[((index % kSectionColorCount) + kSectionColorCount) %
                          kSectionColorCount];
}

int section_type_index(const std::string &type)
{
    const std::string low = lower_copy(trim_copy(type));
    for (int i = 0; i < kSectionTypeCount; ++i)
        if (low == lower_copy(kSectionTypes[i]))
            return i;
    return kSectionTypeCount - 1;
}

std::string time_ms_text(double seconds)
{
    if (!std::isfinite(seconds) || seconds < 0.0)
        seconds = 0.0;
    const int total_cs = (int)std::floor(seconds * 100.0 + 1e-6);
    const int m = total_cs / 6000;
    const int s = (total_cs / 100) % 60;
    const int cs = total_cs % 100;
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%d:%02d.%02d", m, s, cs);
    return buf;
}

std::string relative_text(std::int64_t when)
{
    return studio_relative_time(when, (std::int64_t)std::time(nullptr));
}

std::string clock_text(double seconds)
{
    return studio_format_clock(seconds);
}

void studio_field_label(const char *text)
{
    ui_push_regular(11.5f);
    ImGui::TextColored(ui_c().text_muted, "%s", text);
    ImGui::PopFont();
}

void studio_inline_label(const char *text)
{
    ImGui::AlignTextToFramePadding();
    ui_push_regular(11.5f);
    ImGui::TextColored(ui_c().text_muted, "%s", text);
    ImGui::PopFont();
}

ImVec4 region_color_for_track(const Track &t);

std::string join_strings(const std::vector<std::string> &v, const char *sep)
{
    std::string out;
    for (std::size_t i = 0; i < v.size(); ++i)
    {
        if (i)
            out += sep;
        out += v[i];
    }
    return out;
}

std::string file_read_all(const std::string &path)
{
    std::ifstream in(path, std::ios::binary);
    if (!in.good())
        return {};
    return std::string((std::istreambuf_iterator<char>(in)),
                       std::istreambuf_iterator<char>());
}

std::string preferred_path(const std::string &path)
{
    std::error_code ec;
    std::filesystem::path p(path);
    p.make_preferred();
    (void)ec;
    return p.string();
}

std::string studio_export_content(const SongProject &project, int format,
                                  bool include_headers)
{
    if (format == 0)
        return studio_export_lrc(project);
    if (format == 1)
        return studio_export_plain(project, include_headers);
    return studio_project_json(project);
}

std::string pick_export_save_path(const std::string &initial)
{
#ifdef P100_WINDOWS
    const std::wstring winit = [&]() {
        std::wstring out;
        if (initial.empty())
            return out;
        const int n = MultiByteToWideChar(CP_UTF8, 0, initial.c_str(), -1, nullptr, 0);
        if (n > 1)
        {
            out.resize((std::size_t)n);
            MultiByteToWideChar(CP_UTF8, 0, initial.c_str(), -1, &out[0], n);
            if (!out.empty() && out.back() == L'\0')
                out.pop_back();
        }
        return out;
    }();
    wchar_t file[1024] = {};
    if (!winit.empty())
        wcsncpy(file, winit.c_str(), 1023);
    static const wchar_t kFilter[] =
        L"Lyrics (*.lrc)\0*.lrc\0Plain text (*.txt)\0*.txt\0"
        L"Studio project (*.studio.json)\0*.studio.json\0All files (*.*)\0*.*\0";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.lpstrFilter = kFilter;
    ofn.lpstrFile = file;
    ofn.nMaxFile = 1024;
    ofn.lpstrDefExt = L"lrc";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    using Fn = BOOL(WINAPI *)(LPOPENFILENAMEW);
    HMODULE mod = GetModuleHandleW(L"comdlg32.dll");
    if (!mod)
        mod = LoadLibraryW(L"comdlg32.dll");
    Fn fn = nullptr;
    FARPROC proc = mod ? GetProcAddress(mod, "GetSaveFileNameW") : nullptr;
    if (proc)
        std::memcpy(&fn, &proc, sizeof(fn));
    if (!fn || !fn(&ofn))
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, file, -1, nullptr, 0, nullptr, nullptr);
    if (n <= 1)
        return {};
    std::string out((std::size_t)n, '\0');
    WideCharToMultiByte(CP_UTF8, 0, file, -1, &out[0], n, nullptr, nullptr);
    if (!out.empty() && out.back() == '\0')
        out.pop_back();
    return preferred_path(out);
#else
    (void)initial;
    return {};
#endif
}

bool atomic_write_file(const std::string &path, const std::string &text)
{
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
    if (!out.good())
        return false;
    out.write(text.data(), (std::streamsize)text.size());
    out.flush();
    if (!out.good())
    {
        out.close();
        std::remove(tmp.c_str());
        return false;
    }
    out.close();
    std::filesystem::remove(path, ec);
    std::filesystem::rename(tmp, path, ec);
    if (ec)
    {
        std::remove(tmp.c_str());
        return false;
    }
    return true;
}

struct StudioGutterLine
{
    bool header = false;
    bool timed = false;
    double time_sec = -1.0;
    int syllables = 0;
};

struct StudioWavePeak
{
    float lo = 0.0f;
    float hi = 0.0f;
};

struct StudioUi
{
    StudioModalState modal;
    int mode = 0;
    int sort_idx = 0;
    std::string home_search;
    std::string open_search;
    std::string beat_search;
    std::string beat_path;
    int open_selected = 0;
    int open_sort = 0;
    float write_rail_w = 310.0f; // logical px, resizable splitter

    std::string new_title;
    std::string new_artist;
    bool new_title_edited = false;
    int new_beat_tab = 0;
    bool new_has_beat = false;
    bool new_beat_yt = false;
    Track new_beat;
    int new_template = 0;

    std::string rename_id;
    std::string rename_text;
    std::string delete_id;
    std::string delete_title;
    std::string relink_id;
    int relink_tab = 1;
    Track relink_track;
    bool relink_has_pick = false;
    bool relink_pick_yt = false;
    std::string relink_path;

    bool show_import_field = false;
    std::string import_path;

    int export_format = 1;
    bool export_headers = true;
    std::string export_path;
    std::string export_status;
    double export_status_until = 0.0;

    std::string write_text;
    std::string write_project_id;
    bool sync_write_text = true;
    std::string write_missing_hint;
    int rail_tab = 0;
    float write_split = 0.68f;
    int selected_line = -1;
    bool tap_sync = false;
    bool stamp_end = false;
    int last_active_line = -2;

    float zoom = 90.0f;
    double view_time = 0.0;
    bool following = true;
    double playhead = 0.0;
    std::string playhead_beat;
    double pending_seek = -1.0;
    double speed = 1.0;
    std::string loop_sig;

    // Smooth playhead interpolation between libmpv polls.
    double playhead_anchor_sample = -1.0;
    double playhead_anchor_time = -1.0;
    double playhead_seek_hold_until = -1.0;
    double playhead_last_frame_time = -1.0;
    std::string playhead_track_id;

    // Write gutter metadata cache (rebuilt only on text/timing edits).
    bool gutter_dirty = true;
    std::string gutter_project_id;
    std::vector<StudioGutterLine> gutter_lines;
    int gutter_total_lines = 0;
    int gutter_total_syllables = 0;

    // Downsampled waveform peak cache keyed by audio + view window + width.
    std::string wave_cache_key;
    const StudioAnalysis *wave_cache_analysis = nullptr;
    double wave_cache_t0 = 0.0;
    double wave_cache_t1 = 0.0;
    float wave_cache_width = 0.0f;
    int wave_cache_duration = 0;
    std::vector<StudioWavePeak> wave_cache_peaks;

    // Waveform pan/zoom settling window (drives Studio frame pacing).
    double wave_settle_until = -1.0;

    // Preview centered renderer state.
    std::string preview_key;
    std::vector<lyrics_clock::LineTransition> preview_transitions;
    std::uint64_t preview_gen = 1;
    std::uint64_t preview_epoch = 1;
    double preview_scroll_frac = 0.0;
    bool preview_scroll_init = false;

    std::vector<SongProject> redo;
    double saved_until = -1.0;

    bool migrated = false;
    std::string new_beat_pick_id;
};

StudioUi g_ui;

// ---- State / project helpers ----
void mark_dirty(AppState &state)
{
    project_touch_updated(state.studio_project);
    state.studio_project_dirty = true;
    state.studio_project_edit_time = ImGui::GetTime();
    g_ui.saved_until = -1.0;
}

void push_undo(AppState &state)
{
    if (!state.studio_project_loaded)
        return;
    studio_history_push(state.studio_undo, g_ui.redo, state.studio_project);
}

void refresh_write_text(AppState &state)
{
    g_ui.write_text = studio_build_write_text(state.studio_project);
    g_ui.write_project_id = state.studio_project.id;
    g_ui.write_missing_hint.clear();
    g_ui.gutter_dirty = true;
}

void mark_wave_activity()
{
    g_ui.wave_settle_until = ImGui::GetTime() + 0.40;
}

void reset_playhead_interpolation()
{
    g_ui.playhead_anchor_sample = -1.0;
    g_ui.playhead_anchor_time = -1.0;
    g_ui.playhead_seek_hold_until = -1.0;
    g_ui.playhead_last_frame_time = -1.0;
    g_ui.playhead_track_id.clear();
}

void set_studio_mode(AppState &state, int new_mode)
{
    if (g_ui.mode == new_mode)
        return;
    // Reconciliation is an edit/mode-switch operation only, never per frame.
    if (g_ui.mode == 0 && state.studio_project_loaded &&
        g_ui.write_project_id == state.studio_project.id)
    {
        std::vector<std::string> missing;
        const bool changed = studio_reconcile_write_text(
            state.studio_project, g_ui.write_text, &missing);
        g_ui.write_missing_hint = join_strings(missing, ", ");
        if (changed)
            mark_dirty(state);
        g_ui.gutter_dirty = true;
    }
    g_ui.mode = new_mode;
    g_ui.preview_scroll_frac = 0.0;
}

void ensure_gutter_cache(AppState &state)
{
    if (!g_ui.gutter_dirty &&
        g_ui.gutter_project_id == state.studio_project.id)
        return;
    g_ui.gutter_dirty = false;
    g_ui.gutter_project_id = state.studio_project.id;
    g_ui.gutter_lines.clear();
    const StudioWriteStats stats = studio_write_stats(g_ui.write_text);
    g_ui.gutter_total_lines = stats.lines;
    g_ui.gutter_total_syllables = stats.syllables;
    const std::string &text = g_ui.write_text;
    const std::vector<LyricLine> &lyrics = state.studio_project.lyrics;
    std::size_t start = 0;
    int index = 0;
    while (start <= text.size())
    {
        const std::size_t nl = text.find('\n', start);
        const std::size_t end = nl == std::string::npos ? text.size() : nl;
        const std::string line = text.substr(start, end - start);
        StudioGutterLine meta;
        meta.header = studio_text_is_section_header(line);
        meta.syllables = meta.header ? 0 : studio_count_syllables_utf8(line);
        if (!meta.header && index < (int)lyrics.size() &&
            lyrics[(std::size_t)index].start_sec >= 0.0)
        {
            meta.timed = true;
            meta.time_sec = lyrics[(std::size_t)index].start_sec;
        }
        g_ui.gutter_lines.push_back(meta);
        if (nl == std::string::npos)
            break;
        start = nl + 1;
        ++index;
    }
}

void save_now(AppState &state)
{
    if (!state.studio_project_loaded)
        return;
    state.studio_project.zoom = g_ui.zoom;
    state.studio_project.following = g_ui.following;
    project_normalize(state.studio_project);
    if (save_song_project(state.studio_project))
    {
        state.studio_project_dirty = false;
        g_ui.saved_until = ImGui::GetTime() + 1.8;
    }
}

void save_if_due(AppState &state)
{
    if (!state.studio_project_loaded || !state.studio_project_dirty)
        return;
    if (ImGui::GetTime() - state.studio_project_edit_time < 0.5)
    {
        ui_anim_request();
        return;
    }
    save_now(state);
}

void undo_project(AppState &state)
{
    if (studio_history_undo(state.studio_undo, g_ui.redo, state.studio_project))
    {
        mark_dirty(state);
        refresh_write_text(state);
        g_ui.selected_line = -1;
    }
}

void redo_project(AppState &state)
{
    if (studio_history_redo(state.studio_undo, g_ui.redo, state.studio_project))
    {
        mark_dirty(state);
        refresh_write_text(state);
        g_ui.selected_line = -1;
    }
}

void request_analysis(AppState &state)
{
    if (state.studio_beat.id.empty() || project_beat_missing(state.studio_project))
    {
        std::atomic_store(&state.studio_analysis,
                          std::shared_ptr<const StudioAnalysis>{});
        state.studio_analyzing = false;
        return;
    }
    state.studio_analysis_seq.fetch_add(1);
    std::atomic_store(&state.studio_analysis,
                      std::shared_ptr<const StudioAnalysis>{});
    state.studio_analyzing = false;
    {
        std::lock_guard<std::mutex> lock(state.fetch_error_mutex);
        state.studio_analysis_error.clear();
    }
    state.studio_analysis_requested_id = state.studio_beat.id;
    state.studio_analysis_dirty = true;
    state.repaint_requested = true;
}

Track track_from_project(const SongProject &project)
{
    Track t;
    const std::string src = project_effective_beat_source(project);
    t.title = project.beat_title.empty() ? project.beat.title : project.beat_title;
    t.artist = project.beat_artist.empty() ? project.beat.artist : project.beat_artist;
    t.thumbnail_url = project.thumbnail.empty() ? project.beat.thumbnail_url : project.thumbnail;
    t.duration_sec = (int)std::lround(project.duration_sec > 0.0
                                          ? project.duration_sec
                                          : project.beat.duration_sec);
    t.album = project.beat.album;
    t.album_id = project.beat.album_id;
    t.artist_id = project.beat.artist_id;
    if (src == "local")
    {
        t.url = !project.audio_path.empty() ? project.audio_path : project.beat.url;
        if (project.beat.id.rfind("local:", 0) == 0)
            t.id = project.beat.id;
        else if (!t.url.empty())
            t.id = local_track_id(t.url);
    }
    else if (src == "ytmusic")
    {
        t.id = !project.yt_video_id.empty() ? project.yt_video_id : project.beat.id;
        t.url = "https://www.youtube.com/watch?v=" + t.id;
    }
    return t;
}

void apply_project_beat(AppState &state, SongProject &project, const Track &track,
                        bool ytmusic, const std::string &audio_path)
{
    project_apply_beat(project, track, ytmusic, audio_path);
    project.beat_title = track.title;
    project.beat_artist = track.artist;
    project.thumbnail = track.thumbnail_url;
    project.duration_sec = (double)track.duration_sec;
    project_normalize(project);
    state.studio_beat = track_from_project(project);
    state.studio_analysis_requested_id.clear();
    request_analysis(state);
    g_ui.zoom = project.zoom > 1.0f ? project.zoom : 90.0f;
    g_ui.view_time = 0.0;
    g_ui.playhead = 0.0;
    g_ui.playhead_beat = state.studio_beat.id;
    reset_playhead_interpolation();
    g_ui.preview_key.clear();
    g_ui.preview_transitions.clear();
    ++g_ui.preview_gen;
    ++g_ui.preview_epoch;
    g_ui.wave_cache_key.clear();
}

void open_project(AppState &state, MpvPlayer &player, const std::string &id)
{
    if (id.empty())
        return;
    if (state.studio_project_loaded && state.studio_project.id == id)
    {
        g_ui.modal.close_all();
        return;
    }
    if (state.studio_project_loaded && state.studio_project_dirty)
        save_now(state);
    SongProject p;
    if (!load_song_project(id, p))
        return;
    project_normalize(p);
    project_mark_opened(p);
    save_song_project(p);
    state.studio_project = p;
    state.studio_project_loaded = true;
    state.studio_project_dirty = false;
    state.studio_undo.clear();
    g_ui.redo.clear();
    g_ui.mode = 0;
    g_ui.rail_tab = 0;
    g_ui.selected_line = -1;
    g_ui.tap_sync = false;
    g_ui.stamp_end = false;
    g_ui.zoom = p.zoom > 1.0f ? p.zoom : 90.0f;
    // Follow is a user preference persisted with the project; opening a
    // project must not silently force it back on after the user turned it off.
    g_ui.following = p.following;
    g_ui.view_time = 0.0;
    g_ui.playhead = 0.0;
    g_ui.playhead_beat = state.studio_beat.id;
    reset_playhead_interpolation();
    g_ui.wave_cache_key.clear();
    g_ui.preview_key.clear();
    g_ui.preview_transitions.clear();
    ++g_ui.preview_gen;
    ++g_ui.preview_epoch;
    g_ui.gutter_dirty = true;
    g_ui.loop_sig.clear();
    g_ui.pending_seek = -1.0;
    g_ui.speed = 1.0;
    g_ui.sync_write_text = true;
    refresh_write_text(state);
    state.studio_beat = track_from_project(p);
    g_ui.playhead_beat = state.studio_beat.id;
    request_analysis(state);
    // Clear any stale loop from a previously playing project beat.
    player.set_property("ab-loop-a", "no");
    player.set_property("ab-loop-b", "no");
    g_ui.modal.close_all();
}

void close_project(AppState &state, MpvPlayer &player)
{
    if (state.studio_project_loaded && state.studio_project_dirty)
        save_now(state);
    if (!state.studio_beat.id.empty() && state.current_track_id == state.studio_beat.id)
    {
        player.set_property("ab-loop-a", "no");
        player.set_property("ab-loop-b", "no");
        if (g_ui.speed != 1.0)
            player.set_speed(1.0);
    }
    state.studio_project_loaded = false;
    state.studio_project = SongProject{};
    state.studio_beat = Track{};
    state.studio_undo.clear();
    g_ui.redo.clear();
    state.studio_analysis_requested_id.clear();
    std::atomic_store(&state.studio_analysis, std::shared_ptr<const StudioAnalysis>{});
    state.studio_analyzing = false;
    state.studio_analysis_seq.fetch_add(1);
    g_ui.mode = 0;
    g_ui.selected_line = -1;
    g_ui.write_text.clear();
    g_ui.write_project_id.clear();
    g_ui.zoom = 90.0f;
    g_ui.view_time = 0.0;
    g_ui.playhead = 0.0;
    g_ui.pending_seek = -1.0;
    reset_playhead_interpolation();
    g_ui.wave_cache_key.clear();
    g_ui.preview_key.clear();
    g_ui.preview_transitions.clear();
    ++g_ui.preview_gen;
    ++g_ui.preview_epoch;
    g_ui.gutter_dirty = true;
    g_ui.loop_sig.clear();
    g_ui.modal.close_all();
}

void update_playhead(AppState &state, MpvPlayer &player)
{
    if (!state.studio_project_loaded)
        return;
    const double dur = std::max(0.0, state.studio_project.duration_sec > 0.0
                                        ? state.studio_project.duration_sec
                                        : (double)state.studio_beat.duration_sec);
    const double now = ImGui::GetTime();
    double dt = g_ui.playhead_last_frame_time >= 0.0
                    ? now - g_ui.playhead_last_frame_time
                    : 0.0;
    dt = std::clamp(std::isfinite(dt) ? dt : 0.0, 0.0, 0.10);
    g_ui.playhead_last_frame_time = now;

    const bool current = !state.studio_beat.id.empty() &&
                         state.current_track_id == state.studio_beat.id;
    const bool playing = current && state.playing.load();
    double real = -1.0;
    if (current)
    {
        const double t = player.cached_time_pos();
        if (std::isfinite(t) && t >= 0.0)
            real = t;
    }
    if (g_ui.playhead_beat != state.studio_beat.id ||
        g_ui.playhead_track_id != state.current_track_id)
    {
        g_ui.playhead_beat = state.studio_beat.id;
        g_ui.playhead_track_id = state.current_track_id;
        g_ui.playhead_anchor_sample = -1.0;
        g_ui.playhead_anchor_time = -1.0;
        g_ui.playhead_seek_hold_until = -1.0;
        if (current && real >= 0.0)
            g_ui.playhead = real;
    }

    if (!playing)
    {
        if (current && real >= 0.0)
            g_ui.playhead = real;
        g_ui.playhead_anchor_sample = real;
        g_ui.playhead_anchor_time = now;
        g_ui.playhead_seek_hold_until = -1.0;
        if (dur > 0.0)
            g_ui.playhead = std::clamp(g_ui.playhead, 0.0, dur);
        return;
    }

    const double rate = std::max(0.25, g_ui.speed > 0.0 ? g_ui.speed : 1.0);

    // A just-issued seek may still return the old mpv time for a few frames.
    // Hold the visual playhead at the target until the sample catches up.
    if (g_ui.playhead_seek_hold_until > now)
    {
        if (real >= 0.0 && std::fabs(real - g_ui.playhead) < 0.65)
        {
            g_ui.playhead_seek_hold_until = -1.0;
            g_ui.playhead_anchor_sample = real;
            g_ui.playhead_anchor_time = now;
        }
        else
        {
            g_ui.playhead = dur > 0.0 ? std::clamp(g_ui.playhead, 0.0, dur)
                                      : std::max(0.0, g_ui.playhead);
            return;
        }
    }

    if (real >= 0.0)
    {
        const bool new_sample =
            g_ui.playhead_anchor_sample < 0.0 ||
            std::fabs(real - g_ui.playhead_anchor_sample) > 0.0005;
        if (new_sample || g_ui.playhead_anchor_time < 0.0)
        {
            // Large jump not accounted for by local playback = seek/loop jump.
            const double predicted_now =
                g_ui.playhead_anchor_time >= 0.0 && g_ui.playhead_anchor_sample >= 0.0
                    ? g_ui.playhead_anchor_sample +
                          (now - g_ui.playhead_anchor_time) * rate
                    : g_ui.playhead;
            if (std::fabs(real - predicted_now) > 0.35 ||
                g_ui.playhead_anchor_time < 0.0)
                g_ui.playhead = real;
            g_ui.playhead_anchor_sample = real;
            g_ui.playhead_anchor_time = now;
        }
        const double predicted =
            g_ui.playhead_anchor_sample +
            std::max(0.0, now - g_ui.playhead_anchor_time) * rate;
        // Smoothly chase the interpolated target rather than snapping every
        // mpv poll; the stored smooth-sweep kernel keeps this monotonic.
        const double alpha =
            dt > 0.0 ? 1.0 - std::exp(-dt / 0.060) : 0.35;
        g_ui.playhead += (predicted - g_ui.playhead) * alpha;
    }
    else
    {
        // No recent sample yet (e.g., right after starting playback).
        g_ui.playhead += dt * rate;
    }
    if (dur > 0.0)
        g_ui.playhead = std::clamp(g_ui.playhead, 0.0, dur);
    else
        g_ui.playhead = std::max(0.0, g_ui.playhead);
}

double current_playhead(AppState &state, MpvPlayer &player)
{
    (void)state;
    (void)player;
    return std::max(0.0, g_ui.playhead);
}

void studio_seek(AppState &state, MpvPlayer &player, double t)
{
    if (!state.studio_project_loaded)
        return;
    const double dur = std::max(0.0, state.studio_project.duration_sec > 0.0
                                        ? state.studio_project.duration_sec
                                        : (double)state.studio_beat.duration_sec);
    t = std::max(0.0, dur > 0.0 ? std::min(t, dur) : t);
    g_ui.playhead = t;
    g_ui.playhead_anchor_sample = -1.0;
    g_ui.playhead_anchor_time = -1.0;
    g_ui.playhead_seek_hold_until = ImGui::GetTime() + 0.25;
    ++g_ui.preview_epoch;
    if (state.studio_beat.id.empty() || project_beat_missing(state.studio_project) ||
        project_effective_beat_source(state.studio_project) == "none")
        return;
    if (state.current_track_id != state.studio_beat.id)
    {
        ui_play_track(state, state.studio_beat, -1);
        g_ui.pending_seek = t;
        g_ui.playhead_beat = state.studio_beat.id;
        return;
    }
    if (!state.loading.load() && !player.is_seeking())
        player.seek(t);
    else
        g_ui.pending_seek = t;
}

void transport_toggle_play(AppState &state, MpvPlayer &player)
{
    if (!state.studio_project_loaded || state.studio_beat.id.empty() ||
        project_beat_missing(state.studio_project) ||
        project_effective_beat_source(state.studio_project) == "none")
        return;
    // Follow is strictly user-controlled: transport never enables it.
    g_ui.following = studio_follow_after_transport(g_ui.following);
    if (state.current_track_id != state.studio_beat.id)
    {
        ui_play_track(state, state.studio_beat, -1);
        g_ui.pending_seek = g_ui.playhead;
        reset_playhead_interpolation();
        return;
    }
    if (state.playing.load())
        state.user_pause_requested = true;
    else
    {
        state.user_play_requested = true;
        g_ui.following = studio_follow_after_transport(g_ui.following);
        g_ui.playhead_anchor_time = -1.0;
    }
}

double snapped_time(const AppState &state, double t)
{
    double bpm = state.studio_project.bpm;
    if (bpm <= 0.0)
    {
        auto a = std::atomic_load(&state.studio_analysis);
        if (a && a->ok)
            bpm = a->bpm;
    }
    return studio_snap_time(t, bpm, state.studio_project.bpm_multiplier,
                            state.studio_project.snap_mode);
}

double pre_roll_for(const AppState &state, const SongProject &p)
{
    double bpm = p.bpm;
    if (bpm <= 0.0)
    {
        auto a = std::atomic_load(&state.studio_analysis);
        if (a && a->ok)
            bpm = a->bpm;
    }
    return studio_pre_roll_seconds(p.pre_roll_mode, bpm, p.bpm_multiplier);
}

double resolved_duration(const AppState &state, MpvPlayer &player,
                         const SongProject &p)
{
    double mpv_dur = 0.0;
    if (!state.studio_beat.id.empty() &&
        state.current_track_id == state.studio_beat.id)
    {
        const double d = player.cached_duration();
        if (std::isfinite(d) && d > 0.0)
            mpv_dur = d;
    }
    auto analysis = std::atomic_load(&state.studio_analysis);
    double analysis_dur = 0.0;
    if (analysis && analysis->ok && analysis->id == state.studio_beat.id)
        analysis_dur = analysis->duration;
    return studio_resolve_duration_sec(mpv_dur, analysis_dur, p.duration_sec,
                                       (double)state.studio_beat.duration_sec);
}

std::vector<int> sorted_section_indices(const SongProject &p)
{
    std::vector<int> order(p.cues.size());
    std::iota(order.begin(), order.end(), 0);
    std::sort(order.begin(), order.end(),
              [&](int a, int b) { return p.cues[(std::size_t)a].time <
                                         p.cues[(std::size_t)b].time; });
    return order;
}

int section_index_at_time(const SongProject &p, double t)
{
    int best = -1;
    double best_t = -1.0;
    for (int i = 0; i < (int)p.cues.size(); ++i)
        if (p.cues[(std::size_t)i].time <= t + 1e-6 &&
            p.cues[(std::size_t)i].time >= best_t)
        {
            best_t = p.cues[(std::size_t)i].time;
            best = i;
        }
    return best;
}

void seek_to_section(AppState &state, MpvPlayer &player, int cue_idx)
{
    if (cue_idx < 0 || cue_idx >= (int)state.studio_project.cues.size())
        return;
    const double pre = pre_roll_for(state, state.studio_project);
    studio_seek(state, player,
                std::max(0.0, state.studio_project.cues[(std::size_t)cue_idx].time - pre));
}

void transport_restart_section(AppState &state, MpvPlayer &player)
{
    const double pos = current_playhead(state, player);
    int idx = section_index_at_time(state.studio_project, pos);
    if (idx < 0 && !state.studio_project.cues.empty())
        idx = sorted_section_indices(state.studio_project).front();
    seek_to_section(state, player, idx);
}

void add_section_at(AppState &state, double t)
{
    if (!state.studio_project_loaded)
        return;
    push_undo(state);
    Cue c;
    c.id = new_studio_id("sec");
    const double dur = state.studio_project.duration_sec > 0.0
                           ? state.studio_project.duration_sec
                           : (double)state.studio_beat.duration_sec;
    c.time = std::max(0.0, snapped_time(state, t));
    if (dur > 0.0)
        c.time = std::clamp(c.time, 0.0, dur);
    c.type = 1;
    c.section_type = "Custom";
    c.label = "Section " + std::to_string(state.studio_project.cues.size() + 1);
    c.color = (int)state.studio_project.cues.size() % kSectionColorCount;
    state.studio_project.cues.push_back(std::move(c));
    const std::string new_id = state.studio_project.cues.back().id;
    studio_normalize_section_times(state.studio_project, dur, 0.25);
    state.selection_anchor = new_id;
    g_ui.rail_tab = 0;
    mark_dirty(state);
}

void toggle_loop_section(AppState &state, MpvPlayer &player)
{
    if (!state.studio_project_loaded)
        return;
    SongProject &p = state.studio_project;
    const std::vector<int> order = sorted_section_indices(p);
    int hit = -1;
    double start = 0.0, end = 0.0;
    for (int k = 0; k < (int)order.size(); ++k)
    {
        const int i = order[(std::size_t)k];
        const double a = p.cues[(std::size_t)i].time;
        const double b = k + 1 < (int)order.size()
                             ? p.cues[(std::size_t)order[(std::size_t)(k + 1)]].time
                             : p.duration_sec;
        if (a <= g_ui.playhead + 1e-6 &&
            (g_ui.playhead < b - 1e-6 || k + 1 == (int)order.size()))
        {
            hit = i;
            start = a;
            end = b;
            break;
        }
    }
    if (hit < 0)
        return;
    push_undo(state);
    const bool already = p.loop_enabled && p.loop_a >= 0.0 &&
                         std::fabs(p.loop_a - start) < 0.05 &&
                         std::fabs(p.loop_b - end) < 0.05;
    if (already)
        p.loop_enabled = false;
    else
    {
        p.loop_a = start;
        p.loop_b = std::max(end, start + 0.2);
        p.loop_enabled = true;
    }
    mark_dirty(state);
    (void)player;
}

int active_line_index(const SongProject &p, double pos)
{
    int best = -1;
    double best_t = -1.0;
    for (int i = 0; i < (int)p.lyrics.size(); ++i)
    {
        const LyricLine &l = p.lyrics[(std::size_t)i];
        if (studio_text_is_section_header(l.text) || l.start_sec < 0.0)
            continue;
        if (l.start_sec <= pos + 1e-6 && l.start_sec >= best_t)
        {
            best_t = l.start_sec;
            best = i;
        }
    }
    return best;
}

int target_line_index(const SongProject &p, double pos, bool tap_mode)
{
    if (g_ui.selected_line >= 0 &&
        g_ui.selected_line < (int)p.lyrics.size() &&
        !studio_text_is_section_header(p.lyrics[(std::size_t)g_ui.selected_line].text))
        return g_ui.selected_line;
    if (tap_mode)
    {
        const int act = active_line_index(p, pos);
        for (int i = std::max(0, act + 1); i < (int)p.lyrics.size(); ++i)
            if (!studio_text_is_section_header(p.lyrics[(std::size_t)i].text) &&
                p.lyrics[(std::size_t)i].start_sec < 0.0)
                return i;
        for (int i = 0; i < (int)p.lyrics.size(); ++i)
            if (!studio_text_is_section_header(p.lyrics[(std::size_t)i].text) &&
                p.lyrics[(std::size_t)i].start_sec < 0.0)
                return i;
    }
    int act = active_line_index(p, pos);
    if (act < 0)
        act = target_line_index(p, pos, true);
    return act;
}

void stamp_line(AppState &state, int index, bool end_stamp)
{
    SongProject &p = state.studio_project;
    if (index < 0 || index >= (int)p.lyrics.size())
        return;
    LyricLine &line = p.lyrics[(std::size_t)index];
    if (studio_text_is_section_header(line.text))
        return;
    push_undo(state);
    double t = studio_apply_reaction_offset(g_ui.playhead,
                                            p.reaction_offset_ms);
    t = snapped_time(state, t);
    if (end_stamp)
    {
        if (line.start_sec < 0.0)
            line.start_sec = t;
        line.end_sec = std::max(t, line.start_sec + 0.05);
    }
    else
    {
        line.start_sec = t;
        if (line.end_sec >= 0.0 && line.end_sec <= line.start_sec)
            line.end_sec = -1.0;
        g_ui.selected_line = index + 1;
        while (g_ui.selected_line < (int)p.lyrics.size() &&
               studio_text_is_section_header(
                   p.lyrics[(std::size_t)g_ui.selected_line].text))
            ++g_ui.selected_line;
    }
    g_ui.gutter_dirty = true;
    mark_dirty(state);
}

void ensure_write_sync(AppState &state)
{
    if (!state.studio_project_loaded)
        return;
    if (g_ui.write_project_id != state.studio_project.id ||
        g_ui.sync_write_text)
    {
        refresh_write_text(state);
        g_ui.sync_write_text = false;
    }
}

// Fill default values for modal fields.
void open_new_modal(AppState &state)
{
    (void)state;
    g_ui.new_title.clear();
    g_ui.new_artist.clear();
    g_ui.new_title_edited = false;
    g_ui.new_beat_tab = 0;
    g_ui.new_has_beat = false;
    g_ui.new_beat_yt = false;
    g_ui.new_beat = Track{};
    g_ui.new_template = 0;
    g_ui.beat_path.clear();
    g_ui.beat_search.clear();
    g_ui.modal.open(StudioModalKind::NewProject);
}

void open_open_modal(AppState &state, bool focus_import)
{
    (void)state;
    g_ui.open_search.clear();
    g_ui.open_selected = 0;
    g_ui.show_import_field = focus_import;
    g_ui.modal.open(StudioModalKind::OpenProject);
}

void open_relink_modal(AppState &state, const std::string &project_id)
{
    g_ui.relink_id = project_id;
    g_ui.relink_tab = 1; // Local Audio tab
    g_ui.relink_has_pick = false;
    g_ui.relink_pick_yt = false;
    g_ui.relink_track = Track{};
    g_ui.relink_path.clear();
    g_ui.beat_search.clear();
    (void)state;
    g_ui.modal.open(StudioModalKind::RelinkBeat);
}

void open_rename_modal(AppState &state, const std::string &project_id)
{
    SongProject p;
    if (!load_song_project(project_id, p))
        return;
    g_ui.rename_id = project_id;
    g_ui.rename_text = p.title;
    (void)state;
    g_ui.modal.open(StudioModalKind::RenameProject);
}

void open_delete_modal(AppState &state, const std::string &project_id)
{
    SongProject p;
    if (!load_song_project(project_id, p))
        return;
    g_ui.delete_id = project_id;
    g_ui.delete_title = p.title;
    (void)state;
    g_ui.modal.open(StudioModalKind::DeleteProject);
}

void open_export_modal(AppState &state)
{
    if (!state.studio_project_loaded)
        return;
    g_ui.export_format = 0;
    g_ui.export_headers = true;
    g_ui.export_status.clear();
    const std::string slug = sanitize_filename(
        state.studio_project.title.empty() ? "studio_project" : state.studio_project.title);
    g_ui.export_path = preferred_path(p100_config_path("studio/exports/" + slug + ".lrc"));
    g_ui.modal.open(StudioModalKind::Export);
}

void open_shortcuts_modal()
{
    if (g_ui.modal.top() == StudioModalKind::Shortcuts)
        g_ui.modal.close_top();
    else
        g_ui.modal.open(StudioModalKind::Shortcuts);
}

void shortcut_seek(AppState &state, MpvPlayer &player, double delta)
{
    const double dur = std::max(0.0, state.studio_project.duration_sec > 0.0
                                        ? state.studio_project.duration_sec
                                        : (double)state.studio_beat.duration_sec);
    double t = current_playhead(state, player) + delta;
    if (dur > 0.0)
        t = std::clamp(t, 0.0, dur);
    studio_seek(state, player, std::max(0.0, t));
}

void jump_section(AppState &state, MpvPlayer &player, int dir)
{
    const SongProject &p = state.studio_project;
    if (p.cues.empty())
        return;
    const std::vector<int> order = sorted_section_indices(p);
    const double pos = current_playhead(state, player);
    int cur = -1;
    for (int k = 0; k < (int)order.size(); ++k)
    {
        if (p.cues[(std::size_t)order[(std::size_t)k]].time <= pos + 1e-6)
            cur = k;
    }
    if (dir < 0)
        cur = cur <= 0 ? (int)order.size() - 1 : cur - 1;
    else
        cur = cur + 1 >= (int)order.size() ? 0 : cur + 1;
    seek_to_section(state, player, order[(std::size_t)cur]);
}

void nudge_line(AppState &state, int line_idx, int delta_ms)
{
    if (line_idx < 0 || line_idx >= (int)state.studio_project.lyrics.size())
        return;
    LyricLine &l = state.studio_project.lyrics[(std::size_t)line_idx];
    if (studio_text_is_section_header(l.text) || l.start_sec < 0.0)
        return;
    push_undo(state);
    const double d = delta_ms / 1000.0;
    l.start_sec = std::max(0.0, l.start_sec + d);
    if (l.end_sec >= 0.0)
        l.end_sec = std::max(l.start_sec, l.end_sec + d);
    g_ui.gutter_dirty = true;
    mark_dirty(state);
}

void set_loop_at_playhead(AppState &state, bool start)
{
    if (!state.studio_project_loaded)
        return;
    push_undo(state);
    const double t = std::max(0.0, snapped_time(state, g_ui.playhead));
    if (start)
        state.studio_project.loop_a = t;
    else
        state.studio_project.loop_b = t;
    if (state.studio_project.loop_a >= 0.0 &&
        state.studio_project.loop_b > state.studio_project.loop_a + 0.05)
        state.studio_project.loop_enabled = true;
    mark_dirty(state);
}

// ---- Custom controls & modal helpers ----
bool studio_text_button(const char *id, const char *label, float height,
                        bool primary, bool active, bool danger = false,
                        float min_width = 0.0f, bool enabled = true)
{
    const UiMetrics &m = ui_m();
    float fs = 13.5f * m.text_scale;
    ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
    float w = std::max(min_width, ts.x + 24.0f * m.layout_scale);
    ImGui::PushID(id);
    if (!enabled)
        ImGui::BeginDisabled();
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##stbtn", ImVec2(w, height));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    if (!enabled)
        ImGui::EndDisabled();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec4 accent = ui_c().accent;
    ImVec4 bg = ImVec4(0, 0, 0, 0);
    ImVec4 bc = ImVec4(0, 0, 0, 0);
    ImVec4 tc = ui_c().text_dim;
    if (primary)
    {
        bg = accent;
        if (hov)
            bg = ui_c().accent_hover;
        if (held)
            bg = ui_c().accent_active;
        tc = ui_c().on_accent;
    }
    else if (danger)
    {
        const ImVec4 red(0.82f, 0.28f, 0.30f, 1.0f);
        bg = ImVec4(red.x, red.y, red.z, hov ? 0.88f : 0.62f);
        if (held)
            bg = ImVec4(red.x, red.y, red.z, 0.72f);
        bc = ImVec4(red.x, red.y, red.z, 0.45f);
        tc = ImVec4(1, 1, 1, 0.96f);
    }
    else if (active)
    {
        bg = ImVec4(accent.x, accent.y, accent.z, 0.20f);
        bc = ImVec4(accent.x, accent.y, accent.z, 0.55f);
        tc = ui_c().accent_text;
    }
    else
    {
        bg = ui_overlay_vec4(hov ? 0.10f : (held ? 0.14f : 0.055f));
        bc = studio_border();
        tc = hov ? ui_c().text : ui_c().text_dim;
    }
    if (!enabled)
        tc.w *= 0.45f;
    const float r = 8.0f * m.layout_scale;
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + height), ImGui::ColorConvertFloat4ToU32(bg), r);
    if (bc.w > 0.001f)
        dl->AddRect(p, ImVec2(p.x + w, p.y + height), ImGui::ColorConvertFloat4ToU32(bc), r, 0, 1.0f);
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(p.x + (w - ts.x) * 0.5f, p.y + (height - ts.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(tc), label);
    if (hov && enabled)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return clicked && enabled;
}

bool studio_icon_btn(const char *id, UiIcon icon, float size, bool active = false,
                     const char *tip = nullptr)
{
    return ui_icon_button(id, icon, size, active, 0, tip);
}

bool studio_input(const char *id, const char *hint, std::string &value, float width,
                  ImGuiInputTextFlags flags = 0)
{
    const UiMetrics &m = ui_m();
    const ImVec4 recess = studio_recess_bg();
    const ImVec4 accent = ui_c().accent;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, recess);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                          mixv(recess, ImVec4(1, 1, 1, 1), 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, recess);
    ImGui::PushStyleColor(ImGuiCol_Border, studio_border());
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(11.0f * m.layout_scale, 7.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    if (width > 0.0f)
        ImGui::SetNextItemWidth(width);
    ui_push_regular(15.0f);
    const bool changed = ImGui::InputTextWithHint(id, hint ? hint : "", &value, flags);
    ImGui::PopFont();
    const bool focused = ImGui::IsItemActive() || ImGui::IsItemFocused();
    if (focused)
    {
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddRect(
            ImVec2(a.x - 1.0f, a.y - 1.0f), ImVec2(b.x + 1.0f, b.y + 1.0f),
            ImGui::ColorConvertFloat4ToU32(ImVec4(accent.x, accent.y, accent.z, 0.55f)),
            10.0f * m.layout_scale, 0, 1.5f);
    }
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(6);
    return changed;
}

bool studio_input_inline(const char *id, const char *hint, std::string &value,
                         float width)
{
    const UiMetrics &m = ui_m();
    const ImVec4 accent = ui_c().accent;
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ui_overlay_vec4(0.035f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ui_overlay_vec4(0.045f));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(6.0f * m.layout_scale, 5.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 6.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
    if (width > 0.0f)
        ImGui::SetNextItemWidth(width);
    ui_push_regular(15.0f);
    const bool changed = ImGui::InputTextWithHint(id, hint ? hint : "", &value);
    ImGui::PopFont();
    const bool focused = ImGui::IsItemActive() || ImGui::IsItemFocused();
    if (focused)
    {
        const ImVec2 a = ImGui::GetItemRectMin();
        const ImVec2 b = ImGui::GetItemRectMax();
        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(a.x + 4.0f * m.layout_scale, b.y - 1.0f),
            ImVec2(b.x - 4.0f * m.layout_scale, b.y - 1.0f),
            ImGui::ColorConvertFloat4ToU32(
                ImVec4(accent.x, accent.y, accent.z, 0.55f)),
            1.5f);
    }
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(6);
    return changed;
}

bool studio_segmented(const char *id, const char *const *labels, int count,
                      int &current, float width, float height, bool enabled = true)
{
    const UiMetrics &m = ui_m();
    const float w = width > 0.0f ? width : 240.0f * m.layout_scale;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + height), ui_overlay_u32(0.045f),
                      height * 0.5f);
    dl->AddRect(p, ImVec2(p.x + w, p.y + height), with_a(studio_border(), 1.0f),
                height * 0.5f, 0, 1.0f);
    bool changed = false;
    const float seg_w = w / (float)std::max(1, count);
    for (int i = 0; i < count; ++i)
    {
        if (i)
            ImGui::SameLine(0.0f, 0.0f);
        ImGui::PushID(i);
        const ImVec2 sp = ImGui::GetCursorScreenPos();
        const bool clicked = enabled && ImGui::InvisibleButton("##seg", ImVec2(seg_w, height));
        const bool hov = ImGui::IsItemHovered();
        if (!enabled)
            ImGui::BeginDisabled();
        if (!enabled)
            ImGui::EndDisabled();
        if (i == current)
        {
            dl->AddRectFilled(ImVec2(sp.x + 2, sp.y + 2),
                              ImVec2(sp.x + seg_w - 2, sp.y + height - 2),
                              with_a(ui_c().accent, 0.22f), height * 0.5f);
        }
        else if (hov && enabled)
        {
            dl->AddRectFilled(ImVec2(sp.x + 2, sp.y + 2),
                              ImVec2(sp.x + seg_w - 2, sp.y + height - 2),
                              ui_overlay_u32(0.05f), height * 0.5f);
        }
        const float fs = 13.0f * m.text_scale;
        const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, labels[i]);
        dl->AddText(g_ui_fonts.medium, fs,
                    ImVec2(sp.x + (seg_w - ts.x) * 0.5f,
                           sp.y + (height - ts.y) * 0.5f),
                    i == current ? ui_accent_text_u32() : ui_text_dim_u32(),
                    labels[i]);
        if (clicked && current != i)
        {
            current = i;
            changed = true;
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    return changed;
}

bool studio_toggle(const char *id, const char *label, bool value, float height = 26.0f)
{
    const UiMetrics &m = ui_m();
    const float fs = 13.5f * m.text_scale;
    const ImVec2 ts = label && *label
                          ? g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, label)
                          : ImVec2(0, 0);
    const float sw = 34.0f * m.layout_scale;
    const float w = (ts.x > 0 ? ts.x + 8.0f * m.layout_scale : 0.0f) + sw;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##toggle", ImVec2(w, height));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec4 acc = ui_c().accent;
    const float tr = (height - 6.0f * m.layout_scale);
    const ImVec2 tp(p.x + w - sw, p.y + (height - tr) * 0.5f);
    dl->AddRectFilled(tp, ImVec2(tp.x + sw, tp.y + tr),
                      value ? with_a(acc, 0.72f) : ui_overlay_u32(0.11f), tr * 0.5f);
    if (hov)
        dl->AddRect(tp, ImVec2(tp.x + sw, tp.y + tr),
                    with_a(acc, 0.45f), tr * 0.5f, 0, 1.0f);
    const float kr = tr * 0.5f - 2.0f * m.layout_scale;
    const float kx = value ? tp.x + sw - kr - 3.0f * m.layout_scale
                           : tp.x + kr + 3.0f * m.layout_scale;
    dl->AddCircleFilled(ImVec2(kx, tp.y + tr * 0.5f), kr,
                        value ? ui_col(ui_c().on_accent) : ui_text_dim_u32(), 16);
    if (ts.x > 0.0f)
        dl->AddText(g_ui_fonts.medium, fs,
                    ImVec2(p.x, p.y + (height - ts.y) * 0.5f),
                    value ? ui_text_u32() : ui_text_dim_u32(), label);
    if (hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return clicked;
}

bool studio_combo(const char *id, int &current, const char *const *items, int count,
                  float width, float height = 28.0f)
{
    const UiMetrics &m = ui_m();
    const float fs = 13.0f * m.text_scale;
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##combo", ImVec2(width, height));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float r = 7.0f * m.layout_scale;
    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height),
                      with_a(studio_recess_bg(), 1.0f), r);
    dl->AddRect(p, ImVec2(p.x + width, p.y + height),
                hov ? with_a(ui_c().accent, 0.45f) : with_a(studio_border(), 1.0f),
                r, 0, 1.0f);
    const char *text = current >= 0 && current < count ? items[current] : "";
    const float icon_w = 18.0f * m.layout_scale;
    const std::string shown = ui_ellipsize(g_ui_fonts.medium, 13.0f, text,
                                           width - icon_w - 16.0f * m.layout_scale);
    const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, shown.c_str());
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(p.x + 8.0f * m.layout_scale, p.y + (height - ts.y) * 0.5f),
                ui_text_u32(), shown.c_str());
    ui_draw_icon(dl, UiIcon::ChevronDown,
                 ImVec2(p.x + width - 12.0f * m.layout_scale,
                        p.y + height * 0.5f),
                 10.0f * m.layout_scale, ui_text_dim_u32(), 1.4f);
    if (clicked)
        ImGui::OpenPopup("##combo_menu");
    bool changed = false;
    if (ImGui::BeginPopup("##combo_menu"))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(4, 4));
        for (int i = 0; i < count; ++i)
        {
            ImGui::PushID(i);
            const ImVec2 rp = ImGui::GetCursorScreenPos();
            const float item_w = std::max(width, 84.0f * m.layout_scale);
            const bool pick = ImGui::InvisibleButton("##item", ImVec2(item_w, 26.0f * m.layout_scale));
            const bool ih = ImGui::IsItemHovered();
            ImDrawList *pdl = ImGui::GetWindowDrawList();
            if (ih || i == current)
                pdl->AddRectFilled(rp, ImVec2(rp.x + item_w, rp.y + 26.0f * m.layout_scale),
                                   i == current ? with_a(ui_c().accent, 0.20f)
                                                : ui_overlay_u32(0.07f),
                                   6.0f * m.layout_scale);
            const ImVec2 its = g_ui_fonts.medium->CalcTextSizeA(
                fs, FLT_MAX, 0.0f, items[i]);
            pdl->AddText(g_ui_fonts.medium, fs,
                         ImVec2(rp.x + 7.0f * m.layout_scale,
                                rp.y + (26.0f * m.layout_scale - its.y) * 0.5f),
                         i == current ? ui_accent_text_u32() : ui_text_u32(),
                         items[i]);
            if (pick)
            {
                current = i;
                changed = true;
                ImGui::CloseCurrentPopup();
            }
            ImGui::PopID();
            if (i + 1 < count)
                ImGui::Dummy(ImVec2(1.0f, 1.0f));
        }
        ImGui::PopStyleVar();
        ImGui::EndPopup();
    }
    if (hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return changed;
}

bool studio_modal_is_open_impl()
{
    return g_ui.modal.any();
}

// Modal frame state.
struct ModalStyleState
{
    bool active = false;
    bool appearing = false;
    float body_w = 0.0f;
    float body_h = 0.0f;
    float pad = 0.0f;
    float footer_h = 0.0f;
};
ModalStyleState g_modal_style;

bool studio_begin_modal(const char *id, const char *title, const char *subtitle,
                        UiIcon icon, float req_w, float req_h,
                        bool allow_outside_close, bool &close_requested)
{
    ImGuiIO &io = ImGui::GetIO();
    const UiMetrics &m = ui_m();
    const float vw = std::max(1.0f, io.DisplaySize.x);
    const float vh = std::max(1.0f, io.DisplaySize.y);
    const float w = std::min(req_w * m.layout_scale, vw * 0.88f);
    const float h = std::min(req_h * m.layout_scale, vh * 0.88f);
    const float pad = 22.0f * m.layout_scale;

    static std::string s_anim_id;
    static double s_anim_start = -1.0;
    const double now = ImGui::GetTime();
    if (s_anim_id != id)
    {
        s_anim_id = id;
        s_anim_start = now;
    }
    float alpha = ui_animations_enabled()
                      ? std::clamp((float)((now - s_anim_start) / 0.14), 0.0f, 1.0f)
                      : 1.0f;
    alpha = ease_out_cubic(alpha);
    if (alpha < 1.0f)
        ui_anim_request();

    const ImVec2 pos(std::floor((vw - w) * 0.5f),
                     std::floor((vh - h) * 0.5f + (1.0f - alpha) * 8.0f));

    // Full-viewport scrim + shadow + outside click.
    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(vw, vh), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::Begin("##studio_modal_scrim", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoNav |
                     ImGuiWindowFlags_NoBackground);
    ImDrawList *sdl = ImGui::GetWindowDrawList();
    const ImVec4 tint = mixv(ImVec4(0.02f, 0.015f, 0.03f, 1.0f), ui_c().bg, 0.35f);
    sdl->AddRectFilled(ImVec2(0, 0), ImVec2(vw, vh), with_a(tint, 0.58f * alpha));
    const float rounding = 14.0f * m.layout_scale;
    for (int k = 4; k >= 1; --k)
    {
        const float e = (float)k * 7.0f * m.layout_scale;
        const float a = (0.035f + 0.020f * (5 - k)) * alpha;
        sdl->AddRectFilled(ImVec2(pos.x - e, pos.y - e + 4.0f * m.layout_scale),
                           ImVec2(pos.x + w + e, pos.y + h + e + 4.0f * m.layout_scale),
                           IM_COL32(0, 0, 0, (int)(a * 255.0f)),
                           rounding + e);
    }
    ImGui::InvisibleButton("##scrim_hit", ImVec2(vw, vh));
    if (ImGui::IsItemClicked() && allow_outside_close)
        close_requested = true;
    ImGui::End();
    ImGui::PopStyleColor(2);
    ImGui::PopStyleVar(3);

    // Modal panel window.
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
        close_requested = true;
    ImGui::SetNextWindowPos(pos, ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(w, h), ImGuiCond_Always);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, rounding);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(10.0f * m.layout_scale, 6.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(8.0f * m.layout_scale, 7.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 6.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 3.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    const ImVec4 surface = studio_panel_surface();
    const ImVec4 recess = studio_recess_bg();
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_FrameBg, recess);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                          mixv(recess, ImVec4(1, 1, 1, 1), 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, recess);
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ui_overlay_vec4(0.22f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ui_overlay_vec4(0.34f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ui_overlay_vec4(0.44f));
    ImGui::PushStyleColor(ImGuiCol_PopupBg, surface);
    ImGui::PushStyleColor(ImGuiCol_BorderShadow, ImVec4(0, 0, 0, 0));
    ImGui::Begin(id, nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoSavedSettings |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
    g_modal_style.active = true;
    g_modal_style.appearing = ImGui::IsWindowAppearing();
    g_modal_style.pad = pad;
    g_modal_style.footer_h = 52.0f * m.layout_scale;
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(wp, ImVec2(wp.x + ws.x, wp.y + ws.y),
                      with_a(surface, alpha), rounding);
    dl->AddRect(wp, ImVec2(wp.x + ws.x, wp.y + ws.y),
                with_a(ImVec4(1, 1, 1, 0.11f), alpha), rounding, 0, 1.0f);

    // Header.
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float header_h = 56.0f * m.layout_scale;
    const float close_sz = 30.0f * m.layout_scale;
    const ImVec2 ic(start.x + 16.0f * m.layout_scale,
                    start.y + 22.0f * m.layout_scale);
    dl->AddCircleFilled(ic, 16.0f * m.layout_scale,
                        with_a(ui_c().accent, 0.16f * alpha), 28);
    ui_draw_icon(dl, icon, ic, 17.0f * m.layout_scale,
                 with_a(ui_c().accent_text, alpha), 1.6f);
    if (title && *title)
        dl->AddText(g_ui_fonts.semibold, 19.0f * m.text_scale,
                    ImVec2(start.x + 42.0f * m.layout_scale,
                           start.y + 8.0f * m.layout_scale),
                    with_a(ui_c().text, alpha), title);
    if (subtitle && *subtitle)
        dl->AddText(g_ui_fonts.body, 13.0f * m.text_scale,
                    ImVec2(start.x + 42.0f * m.layout_scale,
                           start.y + 32.0f * m.layout_scale),
                    with_a(ui_c().text_muted, alpha), subtitle);
    const float close_x = ws.x - pad - close_sz;
    ImGui::SetCursorPos(ImVec2(pad + ws.x - pad * 2.0f - close_sz,
                               pad + 10.0f * m.layout_scale));
    if (ui_icon_button("##modal_close", UiIcon::Close, close_sz, false, 0,
                       "Close (Esc)"))
        close_requested = true;
    ImGui::SetCursorPos(ImVec2(pad, pad + header_h));
    dl->AddLine(ImVec2(wp.x + pad, wp.y + pad + header_h - 8.0f * m.layout_scale),
                ImVec2(wp.x + ws.x - pad, wp.y + pad + header_h - 8.0f * m.layout_scale),
                with_a(ImVec4(1, 1, 1, 0.08f), alpha), 1.0f);
    ImGui::Dummy(ImVec2(ws.x - pad * 2.0f, 4.0f * m.layout_scale));
    const float body_top = ImGui::GetCursorPosY();
    g_modal_style.body_w = ws.x - pad * 2.0f;
    g_modal_style.body_h =
        std::max(40.0f, ws.y - body_top - g_modal_style.footer_h - pad);
    (void)close_x;
    return true;
}

void studio_end_modal()
{
    ImGui::End();
    ImGui::PopStyleColor(14);
    ImGui::PopStyleVar(10);
    g_modal_style.active = false;
}

bool studio_modal_footer(const char *hint, const char *cancel_label,
                         const char *primary_label, bool destructive,
                         bool primary_enabled, bool allow_enter,
                         bool cancel_default, bool &cancel_clicked,
                         bool &primary_clicked)
{
    const UiMetrics &m = ui_m();
    const float footer_h = g_modal_style.footer_h;
    const float avail_w = g_modal_style.body_w;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##modal_footer", ImVec2(avail_w, footer_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    const ImVec2 origin = ImGui::GetWindowPos();
    if (hint && *hint)
        ImGui::GetWindowDrawList()->AddText(
            g_ui_fonts.body, 12.5f * m.text_scale,
            ImVec2(origin.x + 2.0f * m.layout_scale,
                   origin.y + (footer_h - 12.5f * m.text_scale * 1.2f) * 0.5f),
            ui_text_muted_u32(), hint);
    const float btn_h = 32.0f * m.layout_scale;
    const float cancel_w = std::max(78.0f * m.layout_scale,
                                    g_ui_fonts.medium->CalcTextSizeA(
                                        13.5f * m.text_scale, FLT_MAX, 0.0f,
                                        cancel_label).x + 30.0f * m.layout_scale);
    const float primary_w = std::max(102.0f * m.layout_scale,
                                     g_ui_fonts.medium->CalcTextSizeA(
                                         13.5f * m.text_scale, FLT_MAX, 0.0f,
                                         primary_label).x + 30.0f * m.layout_scale);
    const float gap = 8.0f * m.layout_scale;
    const float total = cancel_w + gap + primary_w;
    const float top_pad = (footer_h - btn_h) * 0.5f;
    ImGui::Dummy(ImVec2(1.0f, top_pad));
    ImGui::SameLine(avail_w - total);
    if (cancel_default && ImGui::IsKeyPressed(ImGuiKey_Enter, false))
        cancel_clicked = true;
    if (studio_text_button("modal_cancel", cancel_label, btn_h, false, false, false,
                           cancel_w))
        cancel_clicked = true;
    if (g_modal_style.appearing && cancel_default)
        ImGui::SetItemDefaultFocus();
    ImGui::SameLine(0.0f, gap);
    if (studio_text_button("modal_primary", primary_label, btn_h, !destructive,
                           false, destructive, primary_w, primary_enabled))
        primary_clicked = true;
    if (!cancel_default && ImGui::IsKeyPressed(ImGuiKey_Enter, false) &&
        allow_enter && primary_enabled)
        primary_clicked = true;
    ImGui::EndChild();
    ImGui::PopStyleVar();
    return cancel_clicked || primary_clicked;
}

// Custom popup row.
bool studio_popup_row(const char *label, UiIcon icon, bool danger = false,
                      bool active = false, float width = 200.0f)
{
    const UiMetrics &m = ui_m();
    const float h = 29.0f * m.layout_scale;
    ImGui::PushID(label);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const float w = width * m.layout_scale;
    const bool clicked = ImGui::InvisibleButton("##prow", ImVec2(w, h));
    const bool hov = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (hov || active)
        dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h),
                          hov ? ui_overlay_u32(0.08f) : with_a(ui_c().accent, 0.16f),
                          6.0f * m.layout_scale);
    const ImU32 col = danger ? ui_col(ImVec4(0.92f, 0.42f, 0.42f, 1.0f))
                             : (hov ? ui_text_u32() : ui_text_dim_u32());
    ui_draw_icon(dl, icon,
                 ImVec2(p.x + 14.0f * m.layout_scale, p.y + h * 0.5f),
                 14.0f * m.layout_scale, col, 1.4f);
    const float fs = 13.5f * m.text_scale;
    const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(p.x + 30.0f * m.layout_scale, p.y + (h - ts.y) * 0.5f),
                col, label);
    if (hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return clicked;
}

// Beat picker widget shared by New Project and Relink dialogs. Returns true
// when a beat is chosen/activated.
bool draw_beat_picker(AppState &state, int &tab, Track &picked, bool &has_pick,
                      bool &picked_yt, std::string &path_input,
                      std::string &search_query, float height, bool close_on_pick,
                      bool allow_none, bool &close_requested)
{
    const UiMetrics &m = ui_m();
    int seg_tab = allow_none ? tab : (tab == 2 ? 1 : 0);
    const char *labels3[3] = {kBeatTabs[0], kBeatTabs[1], kBeatTabs[2]};
    // When allow_none is false the first two tabs are Local / YouTube.
    const char *labels2[2] = {kBeatTabs[1], kBeatTabs[2]};
    if (allow_none)
    {
        if (studio_segmented("beat_tabs", labels3, 3, seg_tab,
                             g_modal_style.body_w, 30.0f * m.layout_scale))
            tab = seg_tab;
    }
    else
    {
        if (studio_segmented("beat_tabs", labels2, 2, seg_tab,
                             g_modal_style.body_w, 30.0f * m.layout_scale))
            tab = seg_tab == 0 ? 1 : 2;
    }
    ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));

    if (allow_none && tab == 0)
    {
        ImGui::TextColored(ui_c().text_dim,
                           "Lyrics only: write freely, attach a beat whenever you want.");
        return false;
    }

    const bool local_tab = (allow_none ? tab == 1 : tab == 1);
    bool chosen = false;
    if (local_tab)
    {
        const float btn_w = 66.0f * m.layout_scale;
        const float input_w = std::max(80.0f, g_modal_style.body_w - btn_w - 8.0f * m.layout_scale);
        studio_input("##beat_path", "Paste an audio file path...", path_input, input_w);
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        bool add_clicked = studio_text_button("beat_add_path", "Add", 30.0f * m.layout_scale,
                                              false, false, false, btn_w);
        if (add_clicked && !trim_copy(path_input).empty())
        {
            Track t;
            if (build_local_track(trim_copy(path_input), t))
            {
                const bool exists = std::any_of(
                    state.local_tracks.begin(), state.local_tracks.end(),
                    [&](const Track &x) { return x.id == t.id; });
                if (!exists)
                {
                    state.local_tracks.push_back(t);
                    library::save_local_tracks(state.local_tracks);
                }
                picked = t;
                has_pick = true;
                picked_yt = false;
                path_input.clear();
                chosen = true;
            }
        }
        if (studio_text_button("beat_choose", "Choose file...", 30.0f * m.layout_scale,
                               false, false, false, 112.0f * m.layout_scale))
        {
            const std::vector<std::string> files = pick_audio_files();
            if (!files.empty())
            {
                Track t;
                if (build_local_track(files.front(), t))
                {
                    const bool exists = std::any_of(
                        state.local_tracks.begin(), state.local_tracks.end(),
                        [&](const Track &x) { return x.id == t.id; });
                    if (!exists)
                    {
                        state.local_tracks.push_back(t);
                        library::save_local_tracks(state.local_tracks);
                    }
                    picked = t;
                    has_pick = true;
                    picked_yt = false;
                    path_input.clear();
                    chosen = true;
                }
            }
        }
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        ImGui::TextColored(ui_c().text_muted, "double-click to select");
        const float list_h = std::max(80.0f, height - 70.0f * m.layout_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##local_picker", ImVec2(g_modal_style.body_w, list_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        if (state.local_tracks.empty())
        {
            ImGui::TextColored(ui_c().text_muted,
                               "No local audio files yet. Add a path above.");
        }
        for (int i = 0; i < (int)state.local_tracks.size(); ++i)
        {
            const Track &t = state.local_tracks[(std::size_t)i];
            const bool missing = !std::filesystem::exists(t.url);
            ImGui::PushID(i);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float w = ImGui::GetContentRegionAvail().x;
            const float rh = 44.0f * m.layout_scale;
            const bool clicked = ImGui::InvisibleButton("##local_row", ImVec2(w, rh));
            const bool dbl = ImGui::IsItemHovered() &&
                             ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            const bool hov = ImGui::IsItemHovered();
            const bool selected = has_pick && !picked_yt && picked.id == t.id;
            ImDrawList *dl = ImGui::GetWindowDrawList();
            if (selected || hov)
                dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh),
                                  selected ? with_a(ui_c().accent, 0.16f)
                                           : ui_overlay_u32(0.045f),
                                  8.0f * m.layout_scale);
            if (selected)
                dl->AddRect(p, ImVec2(p.x + w, p.y + rh),
                            with_a(ui_c().accent, 0.45f), 8.0f * m.layout_scale, 0, 1.0f);
            dl->AddRectFilled(ImVec2(p.x + 8.0f * m.layout_scale, p.y + 8.0f * m.layout_scale),
                              ImVec2(p.x + 40.0f * m.layout_scale, p.y + 36.0f * m.layout_scale),
                              with_a(region_color_for_track(t), 0.55f),
                              6.0f * m.layout_scale);
            const std::string title = ui_ellipsize(
                g_ui_fonts.medium, 15.0f, t.title.empty() ? "Untitled" : t.title,
                std::max(40.0f, w - 200.0f * m.layout_scale));
            dl->AddText(g_ui_fonts.medium, 15.0f * m.text_scale,
                        ImVec2(p.x + 48.0f * m.layout_scale, p.y + 6.0f * m.layout_scale),
                        ui_text_u32(), title.c_str());
            const std::string sub = (missing ? "Missing file" : t.artist) +
                                    "  \xC2\xB7  " +
                                    (missing ? "" : clock_text((double)t.duration_sec));
            dl->AddText(g_ui_fonts.body, 12.5f * m.text_scale,
                        ImVec2(p.x + 48.0f * m.layout_scale, p.y + 24.0f * m.layout_scale),
                        missing ? ui_col(ImVec4(0.92f, 0.48f, 0.45f, 1)) : ui_text_dim_u32(),
                        sub.c_str());
            if (clicked && !missing)
            {
                picked = t;
                has_pick = true;
                picked_yt = false;
                chosen = true;
            }
            if (dbl && !missing)
            {
                picked = t;
                has_pick = true;
                picked_yt = false;
                chosen = true;
                close_requested = true;
            }
            ImGui::PopID();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    else
    {
        const float btn_w = 66.0f * m.layout_scale;
        const float input_w = std::max(80.0f, g_modal_style.body_w - btn_w - 8.0f * m.layout_scale);
        studio_input("##beat_search", "Search beats, songs or YouTube videos...", search_query, input_w);
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        const bool do_search = studio_text_button("beat_search_btn", "Search",
                                                  30.0f * m.layout_scale, false, false,
                                                  false, btn_w);
        if (do_search && !trim_copy(search_query).empty())
        {
            state.studio_search_seq.fetch_add(1);
            state.studio_queued_search = trim_copy(search_query);
            state.studio_search_loading = true;
            {
                std::lock_guard<std::mutex> lock(state.fetch_error_mutex);
                state.studio_search_error.clear();
            }
            state.studio_search_dirty = true;
            state.repaint_requested = true;
        }
        std::string err;
        {
            std::lock_guard<std::mutex> lock(state.fetch_error_mutex);
            err = state.studio_search_error;
        }
        if (state.studio_search_loading.load())
            ImGui::TextColored(ui_c().text_muted, "Searching...");
        else if (!err.empty())
            ImGui::TextColored(ImVec4(0.92f, 0.48f, 0.45f, 1), "%s", err.c_str());
        auto results = std::atomic_load(&state.studio_search_results);
        const float list_h = std::max(80.0f, height - 70.0f * m.layout_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
        ImGui::BeginChild("##yt_picker", ImVec2(g_modal_style.body_w, list_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        if (!results || results->empty())
        {
            ImGui::TextColored(ui_c().text_muted,
                               "Search YouTube Music songs and YouTube videos (type beats, instrumentals); double-click a result to select.");
        }
        else
        {
            for (int i = 0; i < (int)results->size(); ++i)
            {
                const Track &t = (*results)[(std::size_t)i];
                ImGui::PushID(i);
                const ImVec2 p = ImGui::GetCursorScreenPos();
                const float w = ImGui::GetContentRegionAvail().x;
                const float rh = 44.0f * m.layout_scale;
                const bool clicked = ImGui::InvisibleButton("##yt_row", ImVec2(w, rh));
                const bool hov = ImGui::IsItemHovered();
                const bool dbl = hov && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
                const bool selected = has_pick && picked_yt && picked.id == t.id;
                ImDrawList *dl = ImGui::GetWindowDrawList();
                if (selected || hov)
                    dl->AddRectFilled(p, ImVec2(p.x + w, p.y + rh),
                                      selected ? with_a(ui_c().accent, 0.16f)
                                               : ui_overlay_u32(0.045f),
                                      8.0f * m.layout_scale);
                if (selected)
                    dl->AddRect(p, ImVec2(p.x + w, p.y + rh),
                                with_a(ui_c().accent, 0.45f), 8.0f * m.layout_scale,
                                0, 1.0f);
                ui_draw_cover(dl, t.thumbnail_url,
                              ImVec2(p.x + 8.0f * m.layout_scale, p.y + 6.0f * m.layout_scale),
                              ImVec2(p.x + 52.0f * m.layout_scale, p.y + 38.0f * m.layout_scale),
                              6.0f * m.layout_scale, 1.0f, UiIcon::Studio, "studio");
                const std::string title = ui_ellipsize(
                    g_ui_fonts.medium, 15.0f, t.title.empty() ? "Untitled" : t.title,
                    std::max(40.0f, w - 210.0f * m.layout_scale));
                dl->AddText(g_ui_fonts.medium, 15.0f * m.text_scale,
                            ImVec2(p.x + 60.0f * m.layout_scale, p.y + 6.0f * m.layout_scale),
                            ui_text_u32(), title.c_str());
                const std::string sub = t.artist + "  \xC2\xB7  " +
                                        clock_text((double)t.duration_sec);
                dl->AddText(g_ui_fonts.body, 12.5f * m.text_scale,
                            ImVec2(p.x + 60.0f * m.layout_scale, p.y + 24.0f * m.layout_scale),
                            ui_text_dim_u32(), sub.c_str());
                if (clicked)
                {
                    picked = t;
                    has_pick = true;
                    picked_yt = true;
                    chosen = true;
                }
                if (dbl)
                {
                    picked = t;
                    has_pick = true;
                    picked_yt = true;
                    chosen = true;
                    close_requested = true;
                }
                ImGui::PopID();
            }
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
    return chosen;
}

// Palette helper for local rows (deterministic tint from id).
ImVec4 region_color_for_track(const Track &t)
{
    unsigned h = 2166136261u;
    for (unsigned char c : t.id)
    {
        h ^= c;
        h *= 16777619u;
    }
    return section_color((int)(h % kSectionColorCount));
}

// ---- Timeline / transport dock ----
struct TimelineDrag
{
    enum Kind
    {
        None,
        Scrub,
        Pan,
        SectionBoundary,
        LoopA,
        LoopB,
        LyricPin
    } kind = None;
    int index = -1;
    std::string section_id; // stable id for section boundary drags
    double last_seek = -1.0;
};
TimelineDrag g_drag;
float g_wave_pixel_width = 600.0f;

void apply_loop_if_needed(AppState &state, MpvPlayer &player)
{
    if (!state.studio_project_loaded)
        return;
    const SongProject &p = state.studio_project;
    char sig[160];
    std::snprintf(sig, sizeof(sig), "%s|%.3f|%.3f|%d|%s", p.id.c_str(),
                  p.loop_a, p.loop_b, p.loop_enabled ? 1 : 0,
                  state.current_track_id.c_str());
    if (g_ui.loop_sig == sig)
        return;
    g_ui.loop_sig = sig;
    if (state.current_track_id != state.studio_beat.id || state.studio_beat.id.empty())
        return;
    if (p.loop_enabled && p.loop_a >= 0.0 && p.loop_b > p.loop_a + 0.05)
    {
        char a[32], b[32];
        std::snprintf(a, sizeof(a), "%.3f", p.loop_a);
        std::snprintf(b, sizeof(b), "%.3f", p.loop_b);
        player.set_property("ab-loop-a", a);
        player.set_property("ab-loop-b", b);
    }
    else
    {
        player.set_property("ab-loop-a", "no");
        player.set_property("ab-loop-b", "no");
    }
}

void draw_transport_strip(AppState &state, MpvPlayer &player)
{
    const UiMetrics &m = ui_m();
    SongProject &p = state.studio_project;
    const float h = 30.0f * m.layout_scale;
    const bool has_beat = project_has_beat(p) && !project_beat_missing(p);
    const bool current = has_beat && state.current_track_id == state.studio_beat.id;
    const bool playing = current && state.playing.load();
    const double pos = current_playhead(state, player);
    const double dur = resolved_duration(state, player, p);

    auto next_gap = [&](float gap = 6.0f) {
        ImGui::SameLine(0.0f, gap * m.layout_scale);
    };
    if (studio_icon_btn("##st_play", playing ? UiIcon::Pause : UiIcon::Play,
                        h, false, playing ? "Pause" : "Play"))
        transport_toggle_play(state, player);
    next_gap(3.0f);
    if (studio_icon_btn("##st_restart", UiIcon::MoveTop, h, false,
                        "Restart section (Ctrl+R)"))
        transport_restart_section(state, player);
    next_gap(3.0f);
    if (studio_text_button("st_back2", "-2s", h, false, false, false,
                           40.0f * m.layout_scale, has_beat))
        shortcut_seek(state, player, -2.0);
    next_gap(3.0f);
    if (studio_text_button("st_fwd2", "+2s", h, false, false, false,
                           40.0f * m.layout_scale, has_beat))
        shortcut_seek(state, player, 2.0);
    next_gap(10.0f);
    ImGui::TextColored(ui_c().text, "%s / %s", clock_text(pos).c_str(),
                       clock_text(dur).c_str());

    next_gap(10.0f);
    static const double speeds[] = {0.75, 0.85, 1.0};
    char spd_lbl[16];
    std::snprintf(spd_lbl, sizeof(spd_lbl), "%.2gx", g_ui.speed);
    if (studio_text_button("st_speed", spd_lbl, h, false, false, false,
                           52.0f * m.layout_scale, has_beat))
    {
        int idx = 0;
        for (int i = 0; i < 3; ++i)
            if (std::fabs(speeds[i] - g_ui.speed) < 0.01)
                idx = i;
        g_ui.speed = speeds[(idx + 1) % 3];
        if (current)
            player.set_speed(g_ui.speed);
        state.repaint_requested = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Playback speed: 0.75x / 0.85x / 1.0x");
    next_gap(6.0f);
    const char *pre_lbl = p.pre_roll_mode == 1 ? "Pre 1 bar"
                          : (p.pre_roll_mode == 2 ? "Pre 2s" : "Pre off");
    if (studio_text_button("st_pre", pre_lbl, h, false, false, false,
                           66.0f * m.layout_scale))
    {
        p.pre_roll_mode = (p.pre_roll_mode + 1) % 3;
        mark_dirty(state);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Pre-roll before seeking into a section");
    next_gap(8.0f);
    if (studio_text_button("st_loop", "Loop", h, false, p.loop_enabled, false,
                           56.0f * m.layout_scale))
    {
        push_undo(state);
        if (!p.loop_enabled && (p.loop_a < 0.0 || p.loop_b <= p.loop_a + 0.05))
        {
            int idx = section_index_at_time(p, g_ui.playhead);
            if (idx < 0 && !p.cues.empty())
                idx = sorted_section_indices(p).front();
            if (idx >= 0)
            {
                const std::vector<int> order = sorted_section_indices(p);
                int pos_k = 0;
                for (int k = 0; k < (int)order.size(); ++k)
                    if (order[(std::size_t)k] == idx)
                        pos_k = k;
                p.loop_a = p.cues[(std::size_t)idx].time;
                p.loop_b = pos_k + 1 < (int)order.size()
                               ? p.cues[(std::size_t)order[(std::size_t)(pos_k + 1)]].time
                               : (dur > p.loop_a + 0.2 ? dur : p.loop_a + 2.0);
            }
        }
        p.loop_enabled = !p.loop_enabled;
        mark_dirty(state);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Toggle loop (Ctrl+L toggles section under playhead)");
    next_gap(3.0f);
    if (studio_text_button("st_loop_a", "A", h, false, false, false,
                           28.0f * m.layout_scale))
        set_loop_at_playhead(state, true);
    next_gap(2.0f);
    if (studio_text_button("st_loop_b", "B", h, false, false, false,
                           28.0f * m.layout_scale))
        set_loop_at_playhead(state, false);
    if (p.loop_a >= 0.0 || p.loop_b >= 0.0)
    {
        next_gap(2.0f);
        if (studio_text_button("st_loop_clear", "Clear", h, false, false, false,
                               50.0f * m.layout_scale))
        {
            push_undo(state);
            p.loop_a = -1.0;
            p.loop_b = -1.0;
            p.loop_enabled = false;
            mark_dirty(state);
        }
    }
    next_gap(8.0f);
    const char *snap_lbl = p.snap_mode == "beat" ? "Snap Beat"
                           : (p.snap_mode == "off" ? "Snap Off" : "Snap Bar");
    if (studio_text_button("st_snap", snap_lbl, h, false, false, false,
                           76.0f * m.layout_scale))
    {
        p.snap_mode = p.snap_mode == "bar" ? "beat"
                      : (p.snap_mode == "beat" ? "off" : "bar");
        p.snap = p.snap_mode != "off";
        mark_dirty(state);
    }
    next_gap(8.0f);
    if (studio_text_button("st_fit", "Fit", h, false, false, false,
                           38.0f * m.layout_scale, has_beat && dur > 0.0))
    {
        g_ui.zoom = dur > 0.0
                        ? std::clamp(g_wave_pixel_width / (float)dur, 6.0f, 4000.0f)
                        : 90.0f;
        // Fit only changes zoom; Follow stays strictly user-controlled.
        if (g_ui.following)
            g_ui.view_time = pos;
        mark_wave_activity();
        g_ui.wave_cache_key.clear();
    }
    next_gap(2.0f);
    if (studio_icon_btn("st_zoom_out", UiIcon::ChevronLeft, h, false, "Zoom out"))
    {
        g_ui.zoom = std::clamp(g_ui.zoom * 0.8f, 6.0f, 4000.0f);
        mark_wave_activity();
    }
    next_gap(2.0f);
    if (studio_icon_btn("st_zoom_in", UiIcon::ChevronRight, h, false, "Zoom in"))
    {
        g_ui.zoom = std::clamp(g_ui.zoom * 1.25f, 6.0f, 4000.0f);
        mark_wave_activity();
    }
    next_gap(2.0f);
    if (studio_text_button("st_follow", "Follow", h, false, g_ui.following, false,
                           62.0f * m.layout_scale))
    {
        g_ui.following = !g_ui.following;
        if (g_ui.following)
            g_ui.view_time = pos;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Waveform follows playhead (F)");
}

void draw_dock_waveform(AppState &state, MpvPlayer &player, float height,
                        float full_width)
{
    const UiMetrics &m = ui_m();
    SongProject &p = state.studio_project;
    g_wave_pixel_width = std::max(100.0f, full_width);
    const bool has_beat = project_has_beat(p) && !project_beat_missing(p);
    if (!has_beat)
    {
        const std::string msg = p.beat_source == "local"
                                    ? "Audio file missing \xE2\x80\x94 Relink"
                                    : "No beat attached \xE2\x80\x94 write freely or click Attach Beat";
        const ImVec2 pos = ImGui::GetCursorScreenPos();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(pos, ImVec2(pos.x + full_width, pos.y + height),
                          with_a(studio_panel_surface(), 0.75f), 10.0f * m.layout_scale);
        dl->AddRect(pos, ImVec2(pos.x + full_width, pos.y + height),
                    with_a(studio_border(), 1.0f), 10.0f * m.layout_scale, 0, 1.0f);
        const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(
            14.0f * m.text_scale, FLT_MAX, 0.0f, msg.c_str());
        dl->AddText(g_ui_fonts.medium, 14.0f * m.text_scale,
                    ImVec2(pos.x + 16.0f * m.layout_scale,
                           pos.y + (height - ts.y) * 0.5f),
                    ui_text_dim_u32(), msg.c_str());
        const float bw = 108.0f * m.layout_scale;
        ImGui::Dummy(ImVec2(1.0f, (height - 28.0f * m.layout_scale) * 0.5f));
        ImGui::SameLine(full_width - bw - 12.0f * m.layout_scale);
        const char *lbl = p.beat_source == "local" ? "Relink..." : "Attach Beat";
        if (studio_text_button("dock_attach", lbl, 28.0f * m.layout_scale,
                               true, false, false, bw))
            open_relink_modal(state, p.id);
        ImGui::Dummy(ImVec2(full_width, 1.0f));
        return;
    }

    auto analysis = std::atomic_load(&state.studio_analysis);
    const bool ready = analysis && analysis->ok &&
                       analysis->id == state.studio_beat.id;
    const double dur = resolved_duration(state, player, p);
    const double pos = current_playhead(state, player);
    const bool playing_here = state.playing.load() &&
                              state.current_track_id == state.studio_beat.id;
    if (playing_here && g_ui.following)
        g_ui.view_time = pos;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0, 0));
    ImGui::BeginChild("##studio_wave_child", ImVec2(full_width, height),
                      ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                          ImGuiWindowFlags_NoBackground);
    const ImVec2 p0 = ImGui::GetCursorScreenPos();
    const float w = std::max(1.0f, full_width);
    const float h = std::max(1.0f, height);
    ImGui::InvisibleButton("##studio_wave_hit", ImVec2(w, h),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight |
                               ImGuiButtonFlags_MouseButtonMiddle);
    const bool hovered = ImGui::IsItemHovered();
    const bool active = ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 p1(p0.x + w, p0.y + h);
    dl->AddRectFilled(p0, p1, with_a(studio_panel_surface(), 0.42f), 10.0f * m.layout_scale);
    dl->AddRect(p0, p1, with_a(studio_border(), 0.75f), 10.0f * m.layout_scale, 0, 1.0f);
    dl->PushClipRect(p0, p1, true);

    if (dur <= 0.0)
    {
        dl->AddText(ImVec2(p0.x + 14.0f, p0.y + h * 0.5f - 8.0f),
                    ui_text_muted_u32(), "Beat attached; waiting for duration...");
        dl->PopClipRect();
        ImGui::EndChild();
        ImGui::PopStyleVar();
        return;
    }

    const float playhead_off = w * 0.31f;
    const float playhead_x = p0.x + playhead_off;
    const float sec_h = 22.0f * m.layout_scale;
    const float ruler_h = 18.0f * m.layout_scale;
    const float pin_h = 18.0f * m.layout_scale;
    const float sec_top = p0.y;
    const float ruler_top = sec_top + sec_h;
    const float wave_top = ruler_top + ruler_h;
    const float wave_bot = p1.y - pin_h;
    const float pin_top = wave_bot;
    const float body_h = std::max(8.0f, wave_bot - wave_top);
    const float wave_mid = wave_top + body_h * 0.5f;
    const float wave_half = std::max(8.0f, body_h * 0.46f);

    auto x_at = [&](double t) {
        return (float)studio_wave_time_to_x(t, g_ui.view_time, (double)g_ui.zoom,
                                            playhead_x);
    };
    auto time_at_x = [&](float x) {
        return std::clamp(g_ui.view_time + (double)(x - playhead_x) / g_ui.zoom,
                          0.0, dur);
    };
    const double t_left = time_at_x(p0.x);
    const double t_right = time_at_x(p1.x);

    ImGuiIO &io = ImGui::GetIO();

    // Wheel zoom (keeps time under cursor anchored).
    if (hovered && io.MouseWheel != 0.0f)
    {
        const double anchor = time_at_x(io.MousePos.x);
        g_ui.zoom = std::clamp(g_ui.zoom * std::exp(io.MouseWheel * 0.22f),
                               6.0f, 4000.0f);
        g_ui.view_time = anchor - (double)(io.MousePos.x - playhead_x) / g_ui.zoom;
        g_ui.view_time = std::clamp(g_ui.view_time, 0.0, dur);
        g_ui.following = studio_follow_after_manual_waveform(g_ui.following);
        mark_wave_activity();
        mark_dirty(state);
    }

    // Section order/spans.
    const std::vector<int> order = sorted_section_indices(p);
    auto span_for = [&](int k, double &a, double &b, int &cue_idx) {
        cue_idx = order[(std::size_t)k];
        a = p.cues[(std::size_t)cue_idx].time;
        b = k + 1 < (int)order.size()
                ? p.cues[(std::size_t)order[(std::size_t)(k + 1)]].time
                : dur;
        if (b < a)
            b = a;
        if (b <= a + 1.0e-6)
            b = std::min(dur, a + 0.25);
    };

    // Section band rendering. One clean lane above the ruler, separated by a
    // crisp divider, with labels strictly clipped inside the span.
    dl->AddRectFilled(ImVec2(p0.x, sec_top), ImVec2(p1.x, sec_top + sec_h),
                      ui_overlay_u32(0.026f));
    for (int k = 0; k < (int)order.size(); ++k)
    {
        double a = 0.0, b = 0.0;
        int cue_idx = -1;
        span_for(k, a, b, cue_idx);
        const float xa = x_at(a);
        const float xb = x_at(b);
        if (xb < p0.x || xa > p1.x)
            continue;
        const Cue &c = p.cues[(std::size_t)cue_idx];
        const ImVec4 col = section_color(c.color);
        const bool selected = c.id == state.selection_anchor;
        const ImVec2 r0(std::max(p0.x, xa), sec_top + 2.0f * m.layout_scale);
        const ImVec2 r1(std::min(p1.x, xb), sec_top + sec_h - 2.0f * m.layout_scale);
        if (r1.x > r0.x)
        {
            dl->AddRectFilled(r0, r1,
                              with_a(col, selected ? 0.28f : 0.20f),
                              5.0f * m.layout_scale);
            dl->AddRect(r0, r1, with_a(col, selected ? 0.72f : 0.38f),
                        5.0f * m.layout_scale, 0, 1.0f);
            const float label_x0 = r0.x + 4.0f;
            const float label_x1 = r1.x - 4.0f;
            if (label_x1 - label_x0 >= 24.0f)
            {
                const ImVec2 clip0(label_x0, r0.y);
                const ImVec2 clip1(label_x1, r1.y);
                dl->PushClipRect(clip0, clip1, true);
                const std::string lbl = c.label.empty() ? c.section_type : c.label;
                const std::string shown = ui_ellipsize(
                    g_ui_fonts.medium, 11.0f, lbl,
                    std::max(1.0f, (label_x1 - label_x0) - 2.0f));
                if (!shown.empty())
                    dl->AddText(g_ui_fonts.medium, 11.0f * m.text_scale,
                                ImVec2(label_x0 + 2.0f * m.layout_scale,
                                       r0.y + (r1.y - r0.y -
                                               11.0f * m.text_scale * 1.2f) * 0.5f),
                                with_a(col, 0.95f), shown.c_str());
                dl->PopClipRect();
            }
        }
        const float bx = x_at(a);
        if (bx >= p0.x && bx <= p1.x)
            dl->AddLine(ImVec2(bx, sec_top + 1.0f), ImVec2(bx, sec_top + sec_h - 1.0f),
                        with_a(col, 0.85f), 1.6f);
    }
    dl->AddRectFilled(ImVec2(p0.x, ruler_top), ImVec2(p1.x, wave_top),
                      ui_overlay_u32(0.014f));
    dl->AddLine(ImVec2(p0.x, ruler_top), ImVec2(p1.x, ruler_top),
                with_a(ui_c().text_dim, 0.10f), 1.0f);
    dl->AddLine(ImVec2(p0.x, wave_top), ImVec2(p1.x, wave_top),
                with_a(ui_c().text_dim, 0.10f), 1.0f);

    // Waveform + ruler. Downsample once per (audio, view window, canvas width)
    // and cache the per-pixel peak column; rendering only replays the cache.
    const double base_bpm = p.bpm > 0.0 ? p.bpm : (ready ? analysis->bpm : 0.0);
    const double effective_bpm = studio_effective_bpm(base_bpm, p.bpm_multiplier);
    const double beat_period =
        effective_bpm > 0.0 ? 60.0 / effective_bpm : 0.0;
    const double bar_period = beat_period * 4.0;
    const int pixel_w = std::max(1, (int)std::ceil(w));
    const std::string wave_key =
        p.id + "|" + p.audio_path + "|" + state.studio_beat.id + "|" +
        std::to_string(std::lround(dur * 1000.0));
    const StudioAnalysis *analysis_ptr = analysis.get();
    const bool wave_dirty =
        !ready || g_ui.wave_cache_analysis != analysis_ptr ||
        g_ui.wave_cache_key != wave_key ||
        std::fabs(g_ui.wave_cache_t0 - t_left) > 1.0e-5 ||
        std::fabs(g_ui.wave_cache_t1 - t_right) > 1.0e-5 ||
        std::fabs(g_ui.wave_cache_width - w) > 0.25f ||
        g_ui.wave_cache_duration != pixel_w;
    if (wave_dirty)
    {
        g_ui.wave_cache_key = wave_key;
        g_ui.wave_cache_analysis = analysis_ptr;
        g_ui.wave_cache_t0 = t_left;
        g_ui.wave_cache_t1 = t_right;
        g_ui.wave_cache_width = w;
        g_ui.wave_cache_duration = pixel_w;
        g_ui.wave_cache_peaks.assign((std::size_t)pixel_w, StudioWavePeak{});
        if (ready)
        {
            const StudioWaveLevel *level = nullptr;
            for (const StudioWaveLevel &lv : analysis->waves)
            {
                level = &lv;
                if ((float)lv.buckets >= w)
                    break;
            }
            if (level && level->buckets > 0 && dur > 0.0)
            {
                const int buckets = level->buckets;
                const double span_t = std::max(1.0e-6, t_right - t_left);
                for (int px = 0; px < pixel_w; ++px)
                {
                    const double ta = t_left + span_t * (double)px / (double)pixel_w;
                    const double tb = t_left + span_t * (double)(px + 1) / (double)pixel_w;
                    int b0 = (int)std::floor(std::clamp(ta / dur, 0.0, 1.0) * buckets);
                    int b1 = (int)std::ceil(std::clamp(tb / dur, 0.0, 1.0) * buckets) - 1;
                    b0 = std::clamp(b0, 0, buckets - 1);
                    b1 = std::clamp(std::max(b0, b1), 0, buckets - 1);
                    float lo = 0.0f, hi = 0.0f;
                    bool any = false;
                    for (int bi = b0; bi <= b1; ++bi)
                    {
                        const float l = level->mins[(std::size_t)bi];
                        const float h = level->maxs[(std::size_t)bi];
                        if (!any)
                        {
                            lo = l;
                            hi = h;
                            any = true;
                        }
                        else
                        {
                            lo = std::min(lo, l);
                            hi = std::max(hi, h);
                        }
                    }
                    g_ui.wave_cache_peaks[(std::size_t)px] = {any ? lo : 0.0f,
                                                               any ? hi : 0.0f};
                }
            }
        }
    }
    const float wave_playhead_x = x_at(pos);
    if (ready)
    {
        const int count = std::min((int)g_ui.wave_cache_peaks.size(), pixel_w);
        auto draw_peaks = [&](ImU32 col) {
            for (int px = 0; px < count; ++px)
            {
                const StudioWavePeak &peak = g_ui.wave_cache_peaks[(std::size_t)px];
                float y0 = wave_mid - peak.hi * wave_half;
                float y1 = wave_mid - peak.lo * wave_half;
                if (y0 > y1)
                    std::swap(y0, y1);
                if (y1 - y0 < 1.0f)
                    y1 = y0 + 1.0f;
                dl->AddLine(ImVec2(p0.x + (float)px, y0),
                            ImVec2(p0.x + (float)px, y1), col, 1.0f);
            }
        };
        draw_peaks(with_a(ui_c().text_dim, 0.46f));
        const float clip_x = std::clamp(wave_playhead_x, p0.x, p1.x);
        if (clip_x > p0.x + 0.01f)
        {
            dl->PushClipRect(ImVec2(p0.x, wave_top),
                             ImVec2(clip_x, wave_bot), true);
            draw_peaks(ui_accent_u32(0.84f));
            dl->PopClipRect();
        }
    }
    else
    {
        const char *msg = state.studio_analyzing.load()
                              ? "Analysing waveform and beats..."
                              : "No waveform yet";
        const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(
            14.0f * m.text_scale, FLT_MAX, 0.0f, msg);
        dl->AddText(g_ui_fonts.medium, 14.0f * m.text_scale,
                    ImVec2(p0.x + (w - ts.x) * 0.5f,
                           wave_top + (wave_bot - wave_top - ts.y) * 0.5f),
                    ui_text_muted_u32(), msg);
    }

    // Beat/bar grid drawn IN FRONT of the waveform peaks so loud passages can
    // never swallow the groove markers. Downbeats get strong lines + top ticks;
    // sub-beats fade out when zoomed below ~12 px per beat.
    const double first_beat =
        ready && analysis && !analysis->beats.empty()
            ? analysis->beats.front()
            : 0.0;
    const std::vector<StudioGridLine> grid = studio_build_beat_grid(
        base_bpm, p.bpm_multiplier, first_beat, dur, t_left, t_right,
        (double)g_ui.zoom, 4,
        ready && analysis && !analysis->beats.empty() ? &analysis->beats : nullptr,
        ready && analysis && !analysis->downbeats.empty() ? &analysis->downbeats
                                                          : nullptr);
    const bool thin_bars =
        bar_period > 0.0 && bar_period * (double)g_ui.zoom < 24.0;
    if (bar_period > 0.0)
    {
        const ImVec4 bar_col = mixv(ui_c().text, ui_c().accent, 0.30f);
        for (const StudioGridLine &g : grid)
        {
            const float gx = x_at(g.time);
            if (gx < p0.x - 1.0f || gx > p1.x + 1.0f)
                continue;
            if (g.downbeat)
            {
                dl->AddLine(ImVec2(gx, wave_top), ImVec2(gx, wave_bot),
                            with_a(bar_col, thin_bars ? 0.18f : 0.32f),
                            thin_bars ? 1.0f : 1.5f);
                dl->AddLine(ImVec2(gx, ruler_top),
                            ImVec2(gx, ruler_top + 5.0f * m.layout_scale),
                            with_a(bar_col, thin_bars ? 0.28f : 0.55f),
                            thin_bars ? 1.0f : 1.5f);
                if (g.show_bar_label)
                {
                    char bar_buf[16];
                    std::snprintf(bar_buf, sizeof(bar_buf), "%d", g.bar_number);
                    dl->AddText(g_ui_fonts.medium, 8.5f * m.text_scale,
                                ImVec2(gx + 2.5f * m.layout_scale,
                                       wave_top + 1.0f * m.layout_scale),
                                with_a(ui_c().text_dim, 0.72f), bar_buf);
                }
            }
            else if (g.sub_beat)
            {
                dl->AddLine(ImVec2(gx, wave_top), ImVec2(gx, wave_bot),
                            with_a(ui_c().text, 0.13f), 1.0f);
            }
        }
    }

    // Live snap target highlight while hover/drag snaps to bar or beat.
    const bool snap_engaged =
        p.snap_mode != "off" && effective_bpm > 0.0 &&
        (hovered || active || g_drag.kind == TimelineDrag::Scrub ||
         g_drag.kind == TimelineDrag::SectionBoundary ||
         g_drag.kind == TimelineDrag::LyricPin);
    if (snap_engaged && beat_period > 0.0)
    {
        const double snap_step = p.snap_mode == "bar" ? bar_period : beat_period;
        if (snap_step > 0.0)
        {
            const double target = snapped_time(state, time_at_x(io.MousePos.x));
            const double nearest = std::round(target / snap_step) * snap_step;
            const float hx = x_at(nearest);
            if (hx >= p0.x && hx <= p1.x)
            {
                dl->AddLine(ImVec2(hx, wave_top), ImVec2(hx, wave_bot),
                            ui_accent_u32(0.82f), 2.0f);
                dl->AddLine(ImVec2(hx, ruler_top),
                            ImVec2(hx, ruler_top + 6.0f * m.layout_scale),
                            ui_accent_text_u32(), 2.0f);
            }
        }
    }

    // Time ruler labels live in their own strip above the waveform body so
    // peaks never bury or collide with timestamps.
    static const double kSteps[] = {0.5, 1, 2, 5, 10, 15, 30, 60, 120, 300};
    double step = kSteps[sizeof(kSteps) / sizeof(kSteps[0]) - 1];
    for (double c : kSteps)
        if (c * g_ui.zoom >= 58.0)
        {
            step = c;
            break;
        }
    const double first_tick = std::floor(std::max(0.0, t_left) / step) * step;
    const float time_fs = 9.5f * m.text_scale;
    for (double t = first_tick; t <= t_right; t += step)
    {
        const float tx = x_at(t);
        dl->AddLine(ImVec2(tx, wave_top - 4.0f * m.layout_scale),
                    ImVec2(tx, wave_top), with_a(ui_c().text_dim, 0.55f), 1.0f);
        char buf[16];
        const int sec = (int)t;
        std::snprintf(buf, sizeof(buf), "%d:%02d", sec / 60, sec % 60);
        const ImVec2 tts = g_ui_fonts.body->CalcTextSizeA(
            time_fs, FLT_MAX, 0.0f, buf);
        dl->AddText(g_ui_fonts.body, time_fs,
                    ImVec2(tx + 3.0f * m.layout_scale,
                           ruler_top + (ruler_h - tts.y) * 0.5f),
                    with_a(ui_c().text_dim, 0.78f), buf);
    }

    // Loop window.
    if (p.loop_a >= 0.0 && p.loop_b > p.loop_a)
    {
        const float lx = std::max(p0.x, x_at(p.loop_a));
        const float rx = std::min(p1.x, x_at(p.loop_b));
        if (rx > lx)
            dl->AddRectFilled(ImVec2(lx, wave_top),
                              ImVec2(rx, wave_bot),
                              with_a(ui_c().accent, p.loop_enabled ? 0.10f : 0.045f));
        const float xa = x_at(p.loop_a), xb = x_at(p.loop_b);
        if (xa >= p0.x && xa <= p1.x)
        {
            dl->AddLine(ImVec2(xa, wave_top), ImVec2(xa, wave_bot),
                        with_a(ui_c().accent, 0.72f), 1.5f);
            dl->AddRectFilled(ImVec2(xa - 3.0f, wave_top),
                              ImVec2(xa + 3.0f, wave_top + 15.0f * m.layout_scale),
                              with_a(ui_c().accent, 0.85f), 2.0f);
        }
        if (xb >= p0.x && xb <= p1.x)
        {
            dl->AddLine(ImVec2(xb, wave_top), ImVec2(xb, wave_bot),
                        with_a(ui_c().accent, 0.72f), 1.5f);
            dl->AddRectFilled(ImVec2(xb - 3.0f, wave_top),
                              ImVec2(xb + 3.0f, wave_top + 15.0f * m.layout_scale),
                              with_a(ui_c().accent, 0.85f), 2.0f);
        }
    }

    // Playhead. Uses the same wave_playhead_x that clips the played waveform
    // fill so line, pill, clip edge and transport clock stay pixel-locked.
    const float px = wave_playhead_x;
    if (px >= p0.x - 2.0f && px <= p1.x + 2.0f)
    {
        dl->AddLine(ImVec2(px, sec_top), ImVec2(px, p1.y),
                    with_a(ui_c().accent_text, 0.95f), 1.8f);
        const std::string time_lbl = clock_text(pos);
        const float fs = 11.0f * m.text_scale;
        const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f,
                                                           time_lbl.c_str());
        const float pill_w = ts.x + 12.0f * m.layout_scale;
        const float pill_x = std::clamp(px - pill_w * 0.5f, p0.x + 2.0f,
                                        p1.x - pill_w - 2.0f);
        dl->AddRectFilled(ImVec2(pill_x, wave_bot - 20.0f * m.layout_scale),
                          ImVec2(pill_x + pill_w, wave_bot - 2.0f * m.layout_scale),
                          with_a(ui_c().accent, 0.92f), 6.0f * m.layout_scale);
        dl->AddText(g_ui_fonts.medium, fs,
                    ImVec2(pill_x + 6.0f * m.layout_scale,
                           wave_bot - 19.0f * m.layout_scale),
                    ui_col(ui_c().on_accent), time_lbl.c_str());
    }

    // Lyric pin strip.
    dl->AddLine(ImVec2(p0.x, pin_top), ImVec2(p1.x, pin_top), ui_hairline_u32(), 1.0f);
    dl->AddRectFilled(ImVec2(p0.x, pin_top), ImVec2(p1.x, p1.y), ui_overlay_u32(0.018f));
    int hovered_lyric = -1;
    for (int i = 0; i < (int)p.lyrics.size(); ++i)
    {
        const LyricLine &l = p.lyrics[(std::size_t)i];
        if (studio_text_is_section_header(l.text) || l.start_sec < 0.0)
            continue;
        const float lx = x_at(l.start_sec);
        if (lx < p0.x - 6.0f || lx > p1.x + 6.0f)
            continue;
        const bool sel = g_ui.selected_line == i;
        dl->AddRectFilled(ImVec2(lx - 2.0f, pin_top + 3.0f),
                          ImVec2(lx + 2.0f, p1.y - 3.0f),
                          sel ? ui_accent_text_u32() : ui_text_dim_u32(), 1.5f);
        char num[12];
        std::snprintf(num, sizeof(num), "%d", i + 1);
        dl->AddText(g_ui_fonts.medium, 9.5f * m.text_scale,
                    ImVec2(lx + 4.0f, pin_top + 4.0f * m.layout_scale),
                    sel ? ui_accent_text_u32() : ui_text_dim_u32(), num);
        if (hovered && io.MousePos.y >= pin_top &&
            std::fabs(io.MousePos.x - lx) <= 8.0f * m.layout_scale)
            hovered_lyric = i;
    }
    if (hovered_lyric >= 0)
        ImGui::SetTooltip("%s  \xC2\xB7  %s",
                          time_ms_text(p.lyrics[(std::size_t)hovered_lyric].start_sec).c_str(),
                          p.lyrics[(std::size_t)hovered_lyric].text.c_str());
    else if (hovered && io.MousePos.y >= ruler_top &&
             io.MousePos.y <= wave_top)
    {
        const bool used_real =
            ready && analysis && !analysis->beats.empty() &&
            std::fabs(p.bpm_multiplier - 1.0) < 0.01;
        ImGui::SetTooltip("%s", used_real
                                   ? "Beat grid from detected analysis"
                                   : "Synthetic beat grid from BPM (analysis pending)");
    }

    // ---- Input handling ----
    auto near_x = [&](float x, float tol) { return std::fabs(io.MousePos.x - x) <= tol; };
    const float mx = io.MousePos.x;
    const float my = io.MousePos.y;
    if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && my <= sec_top + sec_h)
    {
        for (int k = 0; k < (int)order.size(); ++k)
        {
            double a = 0.0, b = 0.0;
            int cue_idx = -1;
            span_for(k, a, b, cue_idx);
            if (time_at_x(mx) >= a && time_at_x(mx) < b)
            {
                g_ui.selected_line = -1;
                state.selection_anchor = p.cues[(std::size_t)cue_idx].id;
                ImGui::OpenPopup("##studio_section_ctx");
                break;
            }
        }
    }
    if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) &&
        my <= sec_top + sec_h)
    {
        for (int k = 0; k < (int)order.size(); ++k)
        {
            double a = 0.0, b = 0.0;
            int cue_idx = -1;
            span_for(k, a, b, cue_idx);
            if (time_at_x(mx) >= a && time_at_x(mx) < b)
            {
                push_undo(state);
                p.loop_a = std::clamp(a, 0.0, dur);
                p.loop_b = std::clamp(std::max(b, std::min(dur, a + 0.25)), 0.0, dur);
                p.loop_enabled = true;
                mark_dirty(state);
                break;
            }
        }
    }
    else if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left))
    {
        g_drag.kind = TimelineDrag::None;
        g_drag.index = -1;
        g_drag.section_id.clear();
        if (my <= sec_top + sec_h)
        {
            // Divider / section start drag. Track the stable section id so
            // dragging stays attached even if the list re-sorts mid-drag.
            std::string hit_boundary;
            for (int k = 0; k < (int)order.size(); ++k)
            {
                const int ci = order[(std::size_t)k];
                if (near_x(x_at(p.cues[(std::size_t)ci].time), 7.0f * m.layout_scale))
                {
                    hit_boundary = p.cues[(std::size_t)ci].id;
                    break;
                }
            }
            if (!hit_boundary.empty())
            {
                g_drag.kind = TimelineDrag::SectionBoundary;
                g_drag.section_id = hit_boundary;
                state.selection_anchor = hit_boundary;
                push_undo(state);
                mark_wave_activity();
            }
            else
            {
                for (int k = 0; k < (int)order.size(); ++k)
                {
                    double a = 0.0, b = 0.0;
                    int cue_idx = -1;
                    span_for(k, a, b, cue_idx);
                    if (time_at_x(mx) >= a && time_at_x(mx) < b)
                    {
                        g_ui.selected_line = -1;
                        state.selection_anchor = p.cues[(std::size_t)cue_idx].id;
                        g_ui.playhead = a;
                        const double pre = pre_roll_for(state, p);
                        studio_seek(state, player, std::max(0.0, a - pre));
                        break;
                    }
                }
            }
        }
        else if (my <= wave_bot)
        {
            const bool near_a = p.loop_a >= 0.0 &&
                                near_x(x_at(p.loop_a), 6.0f * m.layout_scale);
            const bool near_b = p.loop_b >= 0.0 &&
                                near_x(x_at(p.loop_b), 6.0f * m.layout_scale);
            if (near_a)
            {
                g_drag.kind = TimelineDrag::LoopA;
                push_undo(state);
                mark_wave_activity();
            }
            else if (near_b)
            {
                g_drag.kind = TimelineDrag::LoopB;
                push_undo(state);
                mark_wave_activity();
            }
            else if (io.KeyShift || ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
            {
                g_drag.kind = TimelineDrag::Pan;
                g_ui.following = studio_follow_after_manual_waveform(g_ui.following);
                mark_wave_activity();
            }
            else
            {
                g_drag.kind = TimelineDrag::Scrub;
                g_ui.following = studio_follow_after_manual_waveform(g_ui.following);
                studio_seek(state, player, time_at_x(mx));
                g_drag.last_seek = ImGui::GetTime();
                mark_wave_activity();
            }
        }
        else
        {
            // Lyric pin strip.
            int hit = -1;
            float best = 9.0f * m.layout_scale;
            for (int i = 0; i < (int)p.lyrics.size(); ++i)
            {
                const LyricLine &l = p.lyrics[(std::size_t)i];
                if (studio_text_is_section_header(l.text) || l.start_sec < 0.0)
                    continue;
                const float d = std::fabs(mx - x_at(l.start_sec));
                if (d < best)
                {
                    best = d;
                    hit = i;
                }
            }
            if (hit >= 0)
            {
                g_ui.selected_line = hit;
                g_drag.kind = TimelineDrag::LyricPin;
                g_drag.index = hit;
                push_undo(state);
                mark_wave_activity();
            }
        }
    }

    if (g_drag.kind != TimelineDrag::None && active)
    {
        switch (g_drag.kind)
        {
        case TimelineDrag::Pan:
            if (io.MouseDelta.x != 0.0f)
            {
                g_ui.view_time -= (double)io.MouseDelta.x / g_ui.zoom;
                g_ui.following = studio_follow_after_manual_waveform(g_ui.following);
                mark_wave_activity();
            }
            break;
        case TimelineDrag::Scrub:
        {
            const double now = ImGui::GetTime();
            if (g_drag.last_seek < 0.0 || now - g_drag.last_seek >= 0.03)
            {
                g_drag.last_seek = now;
                studio_seek(state, player, time_at_x(mx));
                mark_wave_activity();
            }
            break;
        }
        case TimelineDrag::SectionBoundary:
            if (!g_drag.section_id.empty())
            {
                int di = -1;
                for (int i = 0; i < (int)p.cues.size(); ++i)
                    if (p.cues[(std::size_t)i].id == g_drag.section_id)
                    {
                        di = i;
                        break;
                    }
                if (di >= 0)
                {
                    const double proposed = snapped_time(state, time_at_x(mx));
                    p.cues[(std::size_t)di].time = studio_clamp_section_time(
                        p, g_drag.section_id, proposed, dur, 0.25);
                    studio_normalize_section_times(p, dur, 0.25);
                    mark_dirty(state);
                    mark_wave_activity();
                }
            }
            break;
        case TimelineDrag::LoopA:
            p.loop_a = std::clamp(snapped_time(state, time_at_x(mx)), 0.0, dur);
            if (p.loop_b > p.loop_a + 0.05)
                p.loop_enabled = true;
            mark_dirty(state);
            mark_wave_activity();
            break;
        case TimelineDrag::LoopB:
            p.loop_b = std::clamp(snapped_time(state, time_at_x(mx)),
                                  p.loop_a >= 0.0 ? p.loop_a + 0.05 : 0.0, dur);
            if (p.loop_a >= 0.0 && p.loop_b > p.loop_a + 0.05)
                p.loop_enabled = true;
            mark_dirty(state);
            mark_wave_activity();
            break;
        case TimelineDrag::LyricPin:
            if (g_drag.index >= 0 && g_drag.index < (int)p.lyrics.size())
            {
                LyricLine &l = p.lyrics[(std::size_t)g_drag.index];
                l.start_sec = std::clamp(snapped_time(state, time_at_x(mx)), 0.0, dur);
                if (l.end_sec >= 0.0 && l.end_sec <= l.start_sec)
                    l.end_sec = -1.0;
                mark_dirty(state);
                mark_wave_activity();
            }
            break;
        default:
            break;
        }
    }
    if (g_drag.kind != TimelineDrag::None && ImGui::IsItemDeactivated())
    {
        // Manual scrubbing never re-enables Follow after release.
        if (g_drag.kind == TimelineDrag::Pan)
            mark_dirty(state);
        g_drag.kind = TimelineDrag::None;
        g_drag.index = -1;
        g_drag.section_id.clear();
    }

    // Section context menu.
    if (ImGui::BeginPopup("##studio_section_ctx"))
    {
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(5, 5));
        const int cue_idx = [&]() {
            for (int i = 0; i < (int)p.cues.size(); ++i)
                if (!state.selection_anchor.empty() &&
                    p.cues[(std::size_t)i].id == state.selection_anchor)
                    return i;
            return -1;
        }();
        Cue *cue = cue_idx >= 0 ? &p.cues[(std::size_t)cue_idx] : nullptr;
        if (cue)
        {
            if (studio_popup_row("Rename in Sections rail", UiIcon::Pencil))
            {
                g_ui.rail_tab = 0;
                state.selection_anchor = cue->id;
                ImGui::CloseCurrentPopup();
            }
            if (studio_popup_row("Loop this section", UiIcon::Repeat))
            {
                const std::vector<int> ord = sorted_section_indices(p);
                int pos_k = 0;
                for (int k = 0; k < (int)ord.size(); ++k)
                    if (ord[(std::size_t)k] == cue_idx)
                        pos_k = k;
                push_undo(state);
                p.loop_a = cue->time;
                p.loop_b = pos_k + 1 < (int)ord.size()
                               ? p.cues[(std::size_t)ord[(std::size_t)(pos_k + 1)]].time
                               : dur;
                p.loop_enabled = true;
                mark_dirty(state);
                ImGui::CloseCurrentPopup();
            }
            if (studio_popup_row("Split at playhead", UiIcon::Plus))
            {
                push_undo(state);
                Cue c = *cue;
                c.id = new_studio_id("sec");
                c.time = std::clamp(snapped_time(state, g_ui.playhead), 0.0, dur);
                c.label = cue->label + " B";
                c.color = (cue->color + 1) % kSectionColorCount;
                const std::string new_id = c.id;
                p.cues.push_back(c);
                studio_normalize_section_times(p, dur, 0.25);
                state.selection_anchor = new_id;
                mark_dirty(state);
                ImGui::CloseCurrentPopup();
            }
            for (int ti = 0; ti < kSectionTypeCount; ++ti)
            {
                const std::string lbl = std::string("Type: ") + kSectionTypes[ti];
                if (studio_popup_row(lbl.c_str(), UiIcon::Info,
                                     false,
                                     lower_copy(cue->section_type) ==
                                         lower_copy(kSectionTypes[ti])))
                {
                    push_undo(state);
                    cue->section_type = kSectionTypes[ti];
                    if (cue->label.empty())
                        cue->label = kSectionTypes[ti];
                    mark_dirty(state);
                    ImGui::CloseCurrentPopup();
                }
            }
            if (studio_popup_row("Recolor", UiIcon::Sun))
            {
                push_undo(state);
                cue->color = (cue->color + 1) % kSectionColorCount;
                mark_dirty(state);
                ImGui::CloseCurrentPopup();
            }
            if (studio_popup_row("Delete section", UiIcon::Trash, true))
            {
                push_undo(state);
                const std::string id = cue->id;
                for (LyricLine &l : p.lyrics)
                    if (l.section_id == id)
                    {
                        l.section_id.clear();
                        l.cue_id.clear();
                    }
                p.cues.erase(p.cues.begin() + cue_idx);
                mark_dirty(state);
                ImGui::CloseCurrentPopup();
            }
        }
        ImGui::PopStyleVar();
        ImGui::EndPopup();
    }

    dl->PopClipRect();
    if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// ----------------------------------------------------------------------
// Remaining Studio workspace, project home and custom modal dialogs.
// ----------------------------------------------------------------------

void center_line_at_playhead(AppState &state, int idx)
{
    if (idx < 0 || idx >= (int)state.studio_project.lyrics.size())
        return;
    LyricLine &l = state.studio_project.lyrics[(std::size_t)idx];
    if (studio_text_is_section_header(l.text))
        return;
    push_undo(state);
    const double t = studio_apply_reaction_offset(g_ui.playhead,
                                                  state.studio_project.reaction_offset_ms);
    if (l.start_sec >= 0.0 && l.end_sec > l.start_sec + 0.02)
    {
        const double half = (l.end_sec - l.start_sec) * 0.5;
        l.start_sec = std::max(0.0, t - half);
        l.end_sec = std::max(l.start_sec + 0.05, t + half);
    }
    else
    {
        l.start_sec = std::max(0.0, snapped_time(state, t));
        if (l.end_sec >= 0.0 && l.end_sec <= l.start_sec)
            l.end_sec = -1.0;
    }
    g_ui.gutter_dirty = true;
    mark_dirty(state);
}

void delete_lyric_line(AppState &state, int idx)
{
    if (idx < 0 || idx >= (int)state.studio_project.lyrics.size())
        return;
    push_undo(state);
    state.studio_project.lyrics.erase(state.studio_project.lyrics.begin() + idx);
    if (g_ui.selected_line == idx)
        g_ui.selected_line = -1;
    else if (g_ui.selected_line > idx)
        --g_ui.selected_line;
    refresh_write_text(state);
    g_ui.sync_write_text = false;
    mark_dirty(state);
}

void studio_child_panel_bg(float rounding = 10.0f)
{
    const UiMetrics &m = ui_m();
    ImVec2 p = ImGui::GetWindowPos();
    ImVec2 s = ImGui::GetWindowSize();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + s.x, p.y + s.y),
                      with_a(studio_panel_surface(), 0.62f),
                      rounding * m.layout_scale);
    dl->AddRect(p, ImVec2(p.x + s.x, p.y + s.y),
                with_a(studio_border(), 1.0f), rounding * m.layout_scale, 0, 1.0f);
}

bool studio_input_double(const char *id, double &value, float width,
                         const char *fmt = "%.1f",
                         const char *placeholder = nullptr)
{
    const UiMetrics &m = ui_m();
    const ImVec4 recess = studio_recess_bg();
    ImGui::PushStyleColor(ImGuiCol_FrameBg, recess);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered,
                          mixv(recess, ImVec4(1, 1, 1, 1), 0.04f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, recess);
    ImGui::PushStyleColor(ImGuiCol_Border, studio_border());
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(10.0f * m.layout_scale, 6.0f * m.layout_scale));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 8.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
    if (width > 0.0f)
        ImGui::SetNextItemWidth(width);
    ui_push_regular(15.0f);
    const bool changed = ImGui::InputDouble(id, &value, 0.5, 4.0, fmt);
    const bool active = ImGui::IsItemActive() || ImGui::IsItemFocused();
    const ImVec2 rmin = ImGui::GetItemRectMin();
    const ImVec2 rmax = ImGui::GetItemRectMax();
    ImGui::PopFont();
    ImGui::PopStyleVar(3);
    ImGui::PopStyleColor(6);
    if (placeholder && *placeholder && value == 0.0 && !active)
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float r = 7.0f * m.layout_scale;
        dl->AddRectFilled(ImVec2(rmin.x + 1.0f, rmin.y + 1.0f),
                          ImVec2(rmax.x - 1.0f, rmax.y - 1.0f),
                          ImGui::ColorConvertFloat4ToU32(recess), r);
        const float fs = 15.0f * m.text_scale;
        const ImVec2 ts = g_ui_fonts.body->CalcTextSizeA(
            fs, FLT_MAX, 0.0f, placeholder);
        dl->AddText(g_ui_fonts.body, fs,
                    ImVec2(rmin.x + 10.0f * m.layout_scale,
                           rmin.y + (rmax.y - rmin.y - ts.y) * 0.5f),
                    ui_text_muted_u32(), placeholder);
    }
    return changed;
}

std::string project_label_from_summary(const StudioProjectSummary &s);

// Section palette used in the Sections rail and timeline.
void draw_color_dot(ImDrawList *dl, ImVec2 center, float radius, const ImVec4 &col,
                    bool selected = false)
{
    dl->AddCircleFilled(center, radius, with_a(col, selected ? 1.0f : 0.78f), 20);
    if (selected)
        dl->AddCircle(center, radius + 2.0f, with_a(col, 0.62f), 20, 1.4f);
}

bool studio_row_button(const char *id, const char *label, float row_h,
                       float btn_h, float min_w, bool danger = false)
{
    const UiMetrics &m = ui_m();
    const float fs = 13.5f * m.text_scale;
    const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(
        fs, FLT_MAX, 0.0f, label ? label : "");
    const float w = std::max(min_w * m.layout_scale, ts.x + 24.0f * m.layout_scale);
    ImGui::PushID(id);
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton("##rowbtn", ImVec2(w, row_h));
    const bool hov = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 bp(p.x, p.y + (row_h - btn_h) * 0.5f);
    const ImVec2 b1(p.x + w, bp.y + btn_h);
    const float radius = 8.0f * m.layout_scale;
    ImVec4 bg, bc, tc;
    if (danger)
    {
        const ImVec4 red(0.82f, 0.28f, 0.30f, 1.0f);
        bg = ImVec4(red.x, red.y, red.z, hov ? 0.86f : (held ? 0.95f : 0.58f));
        bc = ImVec4(red.x, red.y, red.z, 0.48f);
        tc = ImVec4(1, 1, 1, 0.96f);
    }
    else
    {
        bg = ui_overlay_vec4(hov ? 0.11f : (held ? 0.15f : 0.055f));
        bc = studio_border();
        tc = hov ? ui_c().text : ui_c().text_dim;
    }
    dl->AddRectFilled(bp, b1, ImGui::ColorConvertFloat4ToU32(bg), radius);
    dl->AddRect(bp, b1, ImGui::ColorConvertFloat4ToU32(bc), radius, 0, 1.0f);
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(bp.x + (w - ts.x) * 0.5f,
                       bp.y + (btn_h - ts.y) * 0.5f),
                ImGui::ColorConvertFloat4ToU32(tc), label);
    if (hov)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    ImGui::PopID();
    return clicked;
}

char project_monogram_ascii(const std::string &title)
{
    for (unsigned char c : title)
    {
        if (c <= ' ')
            continue;
        if (c >= 0x80)
            return 0;
        if (c >= 'a' && c <= 'z')
            c = (unsigned char)(c - 'a' + 'A');
        return c >= 'A' && c <= 'Z' ? (char)c : '#';
    }
    return '?';
}

// ----------------------------------------------------------------------
// Project Home
// ----------------------------------------------------------------------
void draw_project_home(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    ensure_local_tracks_loaded(state);
    const float top_h = 46.0f * m.layout_scale;

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 7.0f * m.layout_scale));
    ImGui::BeginChild("##studio_home_top", ImVec2(width, top_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        dl->AddCircleFilled(ImVec2(wp.x + 17.0f * m.layout_scale, wp.y + top_h * 0.5f),
                            14.0f * m.layout_scale, with_a(ui_c().accent, 0.18f), 24);
        ui_draw_icon(dl, UiIcon::Studio,
                     ImVec2(wp.x + 17.0f * m.layout_scale, wp.y + top_h * 0.5f),
                     15.0f * m.layout_scale, ui_accent_text_u32(), 1.6f);
        dl->AddText(g_ui_fonts.semibold, 18.0f * m.text_scale,
                    ImVec2(wp.x + 40.0f * m.layout_scale, wp.y + 9.0f * m.layout_scale),
                    ui_text_u32(), "Studio");
        dl->AddText(g_ui_fonts.body, 12.5f * m.text_scale,
                    ImVec2(wp.x + 112.0f * m.layout_scale, wp.y + 15.0f * m.layout_scale),
                    ui_text_muted_u32(), "Songs, timing and export");

        const float right_w = 80.0f + 8.0f + 76.0f + 8.0f + 100.0f;
        ImGui::SameLine();
        ImGui::SetCursorPosX(std::max(250.0f * m.layout_scale,
                                      width - right_w * m.layout_scale));
        if (studio_text_button("home_shortcuts", "Shortcuts", 30.0f * m.layout_scale,
                               false, false, false, 80.0f * m.layout_scale))
            open_shortcuts_modal();
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        if (studio_text_button("home_open", "Open", 30.0f * m.layout_scale,
                               false, false, false, 76.0f * m.layout_scale))
            open_open_modal(state, false);
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        if (studio_text_button("home_new", "New Project", 30.0f * m.layout_scale,
                               true, false, false, 100.0f * m.layout_scale))
            open_new_modal(state);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Dummy(ImVec2(1.0f, 9.0f * m.layout_scale));

    // Search + sort.
    const float search_w = std::clamp(width * 0.38f, 200.0f * m.layout_scale,
                                      360.0f * m.layout_scale);
    studio_input("##home_search", "Search projects, lyrics, beats...", g_ui.home_search,
                 search_w);
    ImGui::SameLine(0.0f, 10.0f * m.layout_scale);
    studio_combo("##home_sort", g_ui.sort_idx, kSortLabels, 4,
                 104.0f * m.layout_scale, 32.0f * m.layout_scale);

    const std::vector<StudioProjectSummary> projects =
        search_projects(g_ui.home_search, kSortIds[std::clamp(g_ui.sort_idx, 0, 3)]);
    ImGui::SameLine(0.0f, 12.0f * m.layout_scale);
    ImGui::AlignTextToFramePadding();
    ImGui::TextColored(ui_c().text_muted, "%d project%s", (int)projects.size(),
                       projects.size() == 1 ? "" : "s");

    ImGui::Dummy(ImVec2(1.0f, 8.0f * m.layout_scale));

    const float list_h = std::max(80.0f * m.layout_scale,
                                  height - top_h - 58.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(12.0f * m.layout_scale, 10.0f * m.layout_scale));
    ImGui::BeginChild("##studio_home_list", ImVec2(width, list_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);
    studio_child_panel_bg(12.0f);

    if (projects.empty())
    {
        ImGui::Dummy(ImVec2(1.0f, 42.0f * m.layout_scale));
        const char *etitle = g_ui.home_search.empty() ? "No projects yet"
                                                      : "No matching projects";
        const std::string esub =
            g_ui.home_search.empty()
                ? std::string("Create a new project with a beat, or start lyrics-only. ") +
                      jokes::pick("studio|empty_projects|" +
                                  g_ui.home_search + "|" +
                                  std::to_string(ui_page_epoch()),
                                  "studio", jokes::kStudioLines)
                : std::string("Try a different title, beat or lyric fragment. ") +
                      jokes::pick("studio|no_match|" + g_ui.home_search + "|" +
                                  std::to_string(ui_page_epoch()),
                              "studio", jokes::kStudioLines);
        const float tw = g_ui_fonts.semibold->CalcTextSizeA(
            19.0f * m.text_scale, FLT_MAX, 0.0f, etitle).x;
        const float sw = g_ui_fonts.body->CalcTextSizeA(
            15.0f * m.text_scale, FLT_MAX, 0.0f, esub.c_str()).x;
        ImGui::SetCursorPosX(std::max(0.0f, (width - tw) * 0.5f - 24.0f * m.layout_scale));
        ImGui::PushFont(g_ui_fonts.semibold, 19.0f);
        ImGui::TextUnformatted(etitle);
        ImGui::PopFont();
        ImGui::SetCursorPosX(std::max(0.0f, (width - sw) * 0.5f - 24.0f * m.layout_scale));
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_muted);
        ImGui::TextUnformatted(esub.c_str());
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(1.0f, 12.0f * m.layout_scale));
        ImGui::SetCursorPosX(std::max(0.0f, width * 0.5f - 65.0f * m.layout_scale));
        if (studio_text_button("empty_new", "New Project", 34.0f * m.layout_scale,
                               true, false, false, 130.0f * m.layout_scale))
            open_new_modal(state);
        ImGui::EndChild();
        ImGui::PopStyleVar();
        return;
    }

    for (int i = 0; i < (int)projects.size(); ++i)
    {
        const StudioProjectSummary &s = projects[(std::size_t)i];
        ImGui::PushID(s.id.c_str());
        const float row_h = 62.0f * m.layout_scale;
        const float btn_h = 28.0f * m.layout_scale;
        const float gap = 6.0f * m.layout_scale;
        const float row_w = std::max(180.0f, ImGui::GetContentRegionAvail().x);
        const bool missing = s.missing_beat;
        const float edit_fs = 13.5f * m.text_scale;
        auto btn_w = [&](const char *label, float min_w) {
            const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(
                edit_fs, FLT_MAX, 0.0f, label);
            return std::max(min_w * m.layout_scale,
                            ts.x + 24.0f * m.layout_scale);
        };
        const float w_rename = btn_w("Rename", 58.0f);
        const float w_dup = btn_w("Duplicate", 72.0f);
        const float w_del = btn_w("Delete", 58.0f);
        const float w_relink = missing ? btn_w("Relink", 58.0f) : 0.0f;
        const int action_count = missing ? 4 : 3;
        const float action_w = w_rename + w_dup + w_del + w_relink +
                               gap * (float)(action_count - 1);
        const float left_w = std::max(120.0f * m.layout_scale, row_w - action_w);
        const ImVec2 rs = ImGui::GetCursorScreenPos();
        const bool opened = ImGui::InvisibleButton("##row_open", ImVec2(left_w, row_h));
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float radius = 11.0f * m.layout_scale;
        const ImVec2 r0(rs.x, rs.y);
        const ImVec2 r1(rs.x + row_w, rs.y + row_h);
        const bool row_hovered = ImGui::IsMouseHoveringRect(r0, r1, true);
        dl->AddRectFilled(r0, r1,
                          row_hovered ? with_a(ui_c().accent, 0.095f)
                                      : ui_overlay_u32(0.034f),
                          radius);
        dl->AddRect(r0, r1,
                    row_hovered ? with_a(ui_c().accent, 0.28f)
                                : with_a(studio_border(), 0.85f),
                    radius, 0, 1.0f);

        // Monogram tile.
        const float tile = 38.0f * m.layout_scale;
        const ImVec2 tile_min(rs.x + 12.0f * m.layout_scale,
                              rs.y + (row_h - tile) * 0.5f);
        const ImVec2 tile_max(tile_min.x + tile, tile_min.y + tile);
        unsigned hash = 2166136261u;
        for (unsigned char ch : s.id)
        {
            hash ^= ch;
            hash *= 16777619u;
        }
        const ImVec4 tile_col = section_color((int)(hash % kSectionColorCount));
        dl->AddRectFilled(tile_min, tile_max, with_a(tile_col, 0.28f),
                          9.0f * m.layout_scale);
        dl->AddRect(tile_min, tile_max, with_a(tile_col, 0.52f),
                    9.0f * m.layout_scale, 0, 1.0f);
        const char glyph = project_monogram_ascii(s.title.empty() ? "Untitled" : s.title);
        if (glyph != 0)
        {
            char gbuf[2] = {glyph, '\0'};
            const float gfs = 16.0f * m.text_scale;
            const ImVec2 gts = g_ui_fonts.semibold->CalcTextSizeA(
                gfs, FLT_MAX, 0.0f, gbuf);
            dl->AddText(g_ui_fonts.semibold, gfs,
                        ImVec2(tile_min.x + (tile - gts.x) * 0.5f,
                               tile_min.y + (tile - gts.y) * 0.5f),
                        ui_text_u32(), gbuf);
        }
        else
        {
            ui_draw_icon(dl, UiIcon::Studio,
                         ImVec2(tile_min.x + tile * 0.5f,
                                tile_min.y + tile * 0.5f),
                         tile * 0.46f, ui_text_u32(), 1.6f);
        }

        // Timed/total pill on the right edge of the clickable text area.
        char badge[48];
        std::snprintf(badge, sizeof(badge), "%d/%d timed", s.timed_lines,
                      s.total_lines);
        const float b_fs = 11.0f * m.text_scale;
        const ImVec2 b_ts = g_ui_fonts.medium->CalcTextSizeA(
            b_fs, FLT_MAX, 0.0f, badge);
        const float badge_w = b_ts.x + 14.0f * m.layout_scale;
        const float badge_h = 22.0f * m.layout_scale;
        const ImVec2 badge_min(rs.x + left_w - badge_w - 10.0f * m.layout_scale,
                               rs.y + (row_h - badge_h) * 0.5f);
        dl->AddRectFilled(badge_min,
                          ImVec2(badge_min.x + badge_w, badge_min.y + badge_h),
                          with_a(ui_c().accent, 0.14f), badge_h * 0.5f);
        dl->AddRect(badge_min,
                    ImVec2(badge_min.x + badge_w, badge_min.y + badge_h),
                    with_a(ui_c().accent, 0.30f), badge_h * 0.5f, 0, 1.0f);
        dl->AddText(g_ui_fonts.medium, b_fs,
                    ImVec2(badge_min.x + 7.0f * m.layout_scale,
                           badge_min.y + (badge_h - b_ts.y) * 0.5f),
                    ui_accent_text_u32(), badge);

        const float tx = tile_max.x + 12.0f * m.layout_scale;
        const float text_w = std::max(
            60.0f * m.layout_scale,
            (rs.x + left_w - badge_w - 16.0f * m.layout_scale) - tx);
        const std::string title = ui_ellipsize(
            g_ui_fonts.medium, 15.5f,
            s.title.empty() ? "Untitled project" : s.title, text_w);
        dl->AddText(g_ui_fonts.medium, 15.5f * m.text_scale,
                    ImVec2(tx, rs.y + 11.0f * m.layout_scale),
                    ui_text_u32(), title.c_str());
        std::string meta = project_label_from_summary(s);
        if (s.updated_at > 0)
            meta += "  \xC2\xB7  " + relative_text(s.updated_at);
        if (missing)
            meta += "  \xC2\xB7  missing audio";
        const std::string meta_shown = ui_ellipsize(
            g_ui_fonts.body, 11.5f, meta, text_w);
        dl->AddText(g_ui_fonts.body, 11.5f * m.text_scale,
                    ImVec2(tx, rs.y + 33.0f * m.layout_scale),
                    missing ? ui_col(ImVec4(0.95f, 0.55f, 0.50f, 1.0f))
                            : ui_text_dim_u32(),
                    meta_shown.c_str());

        if (opened)
            open_project(state, player, s.id);

        ImGui::SameLine(0.0f, gap);
        if (studio_row_button("row_rename", "Rename", row_h, btn_h,
                              w_rename / m.layout_scale))
            open_rename_modal(state, s.id);
        ImGui::SameLine(0.0f, gap);
        if (studio_row_button("row_dup", "Duplicate", row_h, btn_h,
                              w_dup / m.layout_scale))
        {
            std::string out_id;
            duplicate_song_project(s.id, s.title + " Copy", out_id);
            g_ui.open_selected = 0;
        }
        if (missing)
        {
            ImGui::SameLine(0.0f, gap);
            if (studio_row_button("row_relink", "Relink", row_h, btn_h,
                                  w_relink / m.layout_scale))
                open_relink_modal(state, s.id);
        }
        ImGui::SameLine(0.0f, gap);
        if (studio_row_button("row_delete", "Delete", row_h, btn_h,
                              w_del / m.layout_scale, true))
            open_delete_modal(state, s.id);
        ImGui::PopID();
        ImGui::Dummy(ImVec2(1.0f, 6.0f * m.layout_scale));
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}

std::string project_label_from_summary(const StudioProjectSummary &s)
{
    if (s.beatless)
        return "Lyrics only";
    std::string label = s.beat_title.empty()
                            ? (s.beat_source == "local" ? "Local beat"
                                                         : "YouTube Music beat")
                            : s.beat_title;
    if (!s.beat_artist.empty())
        label += " \xC2\xB7 " + s.beat_artist;
    if (s.bpm > 0.0)
    {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "  \xC2\xB7  %.0f BPM", s.bpm);
        label += buf;
    }
    return label;
}

// ----------------------------------------------------------------------
// Editor top bar
// ----------------------------------------------------------------------
void draw_studio_topbar(AppState &state, MpvPlayer &player, float width)
{
    const UiMetrics &m = ui_m();
    const float top_h = 46.0f * m.layout_scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(0.0f, 8.0f * m.layout_scale));
    ImGui::BeginChild("##studio_topbar", ImVec2(width, top_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    const float btn_h = 30.0f * m.layout_scale;
    const float icon_sz = 28.0f * m.layout_scale;
    if (studio_icon_btn("top_home", UiIcon::Folder, icon_sz, false, "Projects home"))
        close_project(state, player);
    ImGui::SameLine(0.0f, 8.0f * m.layout_scale);

    auto analysis = std::atomic_load(&state.studio_analysis);
    const double base_bpm = state.studio_project.bpm > 0.0
                                ? state.studio_project.bpm
                                : (analysis && analysis->ok ? analysis->bpm : 0.0);
    const double eff_bpm =
        studio_effective_bpm(base_bpm, state.studio_project.bpm_multiplier);
    char bpm_buf[64];
    if (eff_bpm > 0.0)
    {
        if (std::fabs(state.studio_project.bpm_multiplier - 0.5) < 0.01)
            std::snprintf(bpm_buf, sizeof(bpm_buf), "%.0f BPM \xC2\xBDx", eff_bpm);
        else if (std::fabs(state.studio_project.bpm_multiplier - 2.0) < 0.01)
            std::snprintf(bpm_buf, sizeof(bpm_buf), "%.0f BPM 2x", eff_bpm);
        else
            std::snprintf(bpm_buf, sizeof(bpm_buf), "%.0f BPM", eff_bpm);
    }
    else
        std::snprintf(bpm_buf, sizeof(bpm_buf), "BPM --");
    const float bpm_w = std::max(96.0f * m.layout_scale,
                                 studio_button_width(bpm_buf, 96.0f * m.layout_scale));
    const float undo_w = 58.0f * m.layout_scale;
    const float redo_w = 58.0f * m.layout_scale;
    const float beat_dot_w = 14.0f * m.layout_scale;
    // Right cluster: modes + Export + three 28px icon buttons + right padding.
    const float right_w =
        (208.0f + 8.0f + 72.0f + 4.0f + 28.0f + 4.0f + 28.0f + 4.0f + 28.0f +
         8.0f) * m.layout_scale;
    const float saved_w = 58.0f * m.layout_scale;
    const float gap_before_saved = 6.0f * m.layout_scale;
    const float fixed_before_title = icon_sz + 8.0f * m.layout_scale;
    const float controls_after_saved =
        6.0f * m.layout_scale + bpm_w + 8.0f * m.layout_scale + beat_dot_w +
        8.0f * m.layout_scale + undo_w + 4.0f * m.layout_scale + redo_w +
        8.0f * m.layout_scale + right_w;
    const float title_budget = studio_topbar_title_budget(
        width, fixed_before_title, saved_w, gap_before_saved,
        controls_after_saved);
    const float title_w =
        std::max(0.0f, std::min(title_budget, 230.0f * m.layout_scale));
    const std::string shown_title = ui_ellipsize(
        g_ui_fonts.semibold, 17.0f,
        state.studio_project.title.empty() ? "Untitled project" : state.studio_project.title,
        title_w);
    if (title_w > 4.0f)
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(shown_title.c_str());
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%s", state.studio_project.title.c_str());
    }
    ImGui::SameLine(0.0f, 6.0f * m.layout_scale);
    ImGui::AlignTextToFramePadding();
    if (state.studio_project_dirty)
        ImGui::TextColored(ui_c().text_muted, "Saving...");
    else if (ImGui::GetTime() < g_ui.saved_until)
        ImGui::TextColored(ui_c().accent_text, "Saved");
    else
        ImGui::TextColored(ui_c().text_muted, "Saved");

    ImGui::SameLine(0.0f, 6.0f * m.layout_scale);
    if (studio_text_button("top_bpm_toggle", bpm_buf, btn_h, false,
                           state.studio_project.bpm_multiplier != 1.0, false, bpm_w))
    {
        const SongProject before = state.studio_project;
        studio_history_push(state.studio_undo, g_ui.redo, before);
        double &mult = state.studio_project.bpm_multiplier;
        mult = std::fabs(mult - 1.0) < 0.01 ? 0.5
               : (std::fabs(mult - 0.5) < 0.01 ? 2.0 : 1.0);
        mark_dirty(state);
        state.repaint_requested = true;
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Click to toggle half/double-time bar grid");

    // Subtle live beat indicator dot (strictly while Studio beat is playing).
    ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
    const ImVec2 dot_origin = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(beat_dot_w, btn_h));
    {
        const bool playing_here =
            state.playing.load() && !state.studio_beat.id.empty() &&
            state.current_track_id == state.studio_beat.id;
        if (playing_here && eff_bpm > 0.0)
        {
            const double period = 60.0 / eff_bpm;
            const double pos = current_playhead(state, player);
            const double phase =
                period > 0.0 ? std::fmod(std::max(0.0, pos), period) / period : 0.0;
            const float pulse =
                0.5f + 0.5f * std::cos((float)(phase * 6.283185307179586));
            const float r = (2.3f + 1.2f * pulse) * m.layout_scale;
            const ImVec2 dc(dot_origin.x + beat_dot_w * 0.5f,
                            dot_origin.y + btn_h * 0.5f);
            ImGui::GetWindowDrawList()->AddCircleFilled(
                dc, r, with_a(ui_c().accent, 0.45f + 0.50f * pulse), 18);
        }
    }

    ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
    if (studio_text_button("top_undo", "Undo", btn_h, false, false, false,
                           58.0f * m.layout_scale, !state.studio_undo.empty()))
        undo_project(state);
    ImGui::SameLine(0.0f, 4.0f * m.layout_scale);
    if (studio_text_button("top_redo", "Redo", btn_h, false, false, false,
                           58.0f * m.layout_scale, !g_ui.redo.empty()))
        redo_project(state);

    ImGui::SameLine();
    ImGui::SetCursorPosX(std::max(0.0f, width - right_w));
    if (studio_segmented("top_modes", kModeLabels, 3, g_ui.mode,
                         208.0f * m.layout_scale, btn_h))
    {
        // top_modes writes g_ui.mode directly; reconcile leaving Write.
        if (g_ui.mode != 0 && state.studio_project_loaded &&
            g_ui.write_project_id == state.studio_project.id)
        {
            std::vector<std::string> missing;
            const bool changed = studio_reconcile_write_text(
                state.studio_project, g_ui.write_text, &missing);
            g_ui.write_missing_hint = join_strings(missing, ", ");
            if (changed)
                mark_dirty(state);
            g_ui.gutter_dirty = true;
        }
        g_ui.preview_scroll_frac = 0.0;
        state.repaint_requested = true;
    }
    ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
    if (studio_text_button("top_export", "Export", btn_h, false, false, false,
                           72.0f * m.layout_scale))
        open_export_modal(state);
    ImGui::SameLine(0.0f, 4.0f * m.layout_scale);
    if (studio_icon_btn("top_rename", UiIcon::Pencil, icon_sz, false, "Rename project"))
        open_rename_modal(state, state.studio_project.id);
    ImGui::SameLine(0.0f, 4.0f * m.layout_scale);
    if (studio_icon_btn("top_delete", UiIcon::Trash, icon_sz, false, "Delete project"))
        open_delete_modal(state, state.studio_project.id);
    ImGui::SameLine(0.0f, 4.0f * m.layout_scale);
    if (studio_icon_btn("top_help", UiIcon::Info, icon_sz, false, "Shortcuts (?)"))
        open_shortcuts_modal();

    ImGui::EndChild();
    ImGui::PopStyleVar();
}

// ----------------------------------------------------------------------
// Write mode
// ----------------------------------------------------------------------
void draw_sections_rail(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    if (studio_text_button("sec_add", "+ Section at playhead", 30.0f * m.layout_scale,
                           false, false, false, std::min(width, 190.0f * m.layout_scale)))
        add_section_at(state, g_ui.playhead);
    ImGui::Dummy(ImVec2(1.0f, 5.0f * m.layout_scale));

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##sections_scroll",
                      ImVec2(width, std::max(40.0f, height - 40.0f * m.layout_scale)),
                      ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
    std::string delete_id;
    const double dur = state.studio_project.duration_sec > 0.0
                           ? state.studio_project.duration_sec
                           : (double)state.studio_beat.duration_sec;
    for (int i = 0; i < (int)state.studio_project.cues.size(); ++i)
    {
        Cue &c = state.studio_project.cues[(std::size_t)i];
        const std::string sec_id = c.id;
        ImGui::PushID(sec_id.c_str());
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float card_w = std::max(140.0f * m.layout_scale,
                                      ImGui::GetContentRegionAvail().x);
        const float pad_x = 10.0f * m.layout_scale;
        const float pad_y = 8.0f * m.layout_scale;
        const float inner_w = std::max(80.0f, card_w - pad_x * 2.0f);
        const float gap = 5.0f * m.layout_scale;
        const float row1_h = 29.0f * m.layout_scale;
        const float row2_h = 26.0f * m.layout_scale;
        const float swatch_w = 20.0f * m.layout_scale;
        const float icon_sz = 24.0f * m.layout_scale;
        const float label_w =
            std::max(64.0f * m.layout_scale,
                     inner_w - swatch_w - gap -
                         (icon_sz * 3.0f + gap * 2.0f));
        bool selected = state.selection_anchor == sec_id;
        bool swatch_clicked = false;
        bool looped = studio_section_is_active_loop(state.studio_project, sec_id);
        const int current_color = c.color;

        dl->ChannelsSplit(2);
        dl->ChannelsSetCurrent(1);
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(gap, 5.0f * m.layout_scale));
        ImGui::BeginGroup();

        // Row 1: clickable color swatch + editable name + loop/jump/delete.
        const ImVec2 sw_pos = ImGui::GetCursorScreenPos();
        swatch_clicked = ImGui::InvisibleButton("##sec_swatch",
                                                ImVec2(swatch_w, row1_h));
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Section color");
        if (swatch_clicked)
            state.selection_anchor = sec_id;
        const ImVec2 sw_c(sw_pos.x + swatch_w * 0.5f,
                          sw_pos.y + row1_h * 0.5f);
        const float sw_r = 6.0f * m.layout_scale;
        draw_color_dot(dl, sw_c, sw_r, section_color(c.color), selected);
        ImGui::SameLine(0.0f, gap);
        const bool label_changed =
            studio_input_inline("##sec_label", "Section name", c.label, label_w);
        if (ImGui::IsItemActivated())
        {
            state.selection_anchor = sec_id;
            push_undo(state);
        }
        if (label_changed)
        {
            g_ui.sync_write_text = false;
            mark_dirty(state);
        }
        ImGui::SameLine(0.0f, gap);
        // Loop this section (accent when active).
        if (ui_icon_button("##sec_loop", UiIcon::Repeat, icon_sz, looped, 0,
                           "Loop this section"))
        {
            push_undo(state);
            const std::string loop_id = sec_id;
            if (looped)
                state.studio_project.loop_enabled = false;
            else
            {
                const std::vector<int> ord = sorted_section_indices(state.studio_project);
                double end_t = dur > 0.0 ? dur : c.time + 2.0;
                for (int k = 0; k < (int)ord.size(); ++k)
                    if (state.studio_project.cues[(std::size_t)ord[(std::size_t)k]].id == loop_id &&
                        k + 1 < (int)ord.size())
                    {
                        end_t = state.studio_project.cues[(std::size_t)ord[(std::size_t)(k + 1)]].time;
                        break;
                    }
                state.studio_project.loop_a = c.time;
                state.studio_project.loop_b =
                    std::max(c.time + 0.25, end_t);
                state.studio_project.loop_enabled = true;
            }
            state.selection_anchor = sec_id;
            mark_dirty(state);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##sec_jump", UiIcon::MoveTop, icon_sz, false, 0,
                           "Jump to section (respects pre-roll)"))
        {
            state.selection_anchor = sec_id;
            seek_to_section(state, player, i);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("##sec_del", UiIcon::Trash, icon_sz, false, 0,
                           "Delete section"))
            delete_id = sec_id;

        // Row 2: type combo + clickable timestamp + subtle Stamp pill.
        int type_idx = section_type_index(c.section_type);
        const std::string time_lbl = clock_text(c.time);
        const float time_w = std::max(54.0f * m.layout_scale,
                                      studio_button_width(time_lbl.c_str(), 54.0f * m.layout_scale));
        const float stamp_w = std::max(52.0f * m.layout_scale,
                                       studio_button_width("Stamp", 52.0f * m.layout_scale));
        const float type_w = std::max(72.0f * m.layout_scale,
                                      inner_w - time_w - stamp_w - gap * 2.0f);
        const SongProject before_type = state.studio_project;
        if (studio_combo("##sec_type", type_idx, kSectionTypes, kSectionTypeCount,
                         type_w, row2_h))
        {
            studio_history_push(state.studio_undo, g_ui.redo, before_type);
            Cue &edited = state.studio_project.cues[(std::size_t)i];
            edited.section_type = kSectionTypes[type_idx];
            if (edited.label.empty() || edited.label == "Section" ||
                edited.label == "Custom")
                edited.label = edited.section_type;
            state.selection_anchor = sec_id;
            mark_dirty(state);
        }
        ImGui::SameLine(0.0f, gap);
        if (studio_text_button("##sec_go", time_lbl.c_str(), row2_h,
                               false, false, false, time_w))
        {
            state.selection_anchor = sec_id;
            seek_to_section(state, player, i);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Jump to section (respects pre-roll)");
        ImGui::SameLine(0.0f, gap);
        if (studio_text_button("##sec_stamp", "Stamp", row2_h,
                               false, false, false, stamp_w))
        {
            push_undo(state);
            const std::string stamp_id = sec_id;
            double t_new = snapped_time(state, g_ui.playhead);
            if (dur > 0.0)
                t_new = std::clamp(t_new, 0.0, dur);
            Cue &edited = state.studio_project.cues[(std::size_t)i];
            edited.time = t_new;
            studio_normalize_section_times(state.studio_project, dur, 0.25);
            state.selection_anchor = stamp_id;
            mark_dirty(state);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Set section start to the current playhead");
        ImGui::EndGroup();
        ImGui::PopStyleVar();

        const ImVec2 imin = ImGui::GetItemRectMin();
        const ImVec2 imax = ImGui::GetItemRectMax();
        const ImVec2 card_min(imin.x - pad_x, imin.y - pad_y);
        const ImVec2 card_max(imax.x + pad_x, imax.y + pad_y);
        selected = state.selection_anchor == sec_id;
        const float radius = 9.0f * m.layout_scale;
        dl->ChannelsSetCurrent(0);
        dl->AddRectFilled(card_min, card_max,
                          selected ? with_a(ui_c().accent, 0.115f)
                                   : ui_overlay_u32(0.038f),
                          radius);
        dl->AddRect(card_min, card_max,
                    selected ? with_a(ui_c().accent, 0.78f)
                             : with_a(studio_border(), 1.0f),
                    radius, 0, 1.0f);
        dl->ChannelsMerge();

        if (swatch_clicked)
            ImGui::OpenPopup("##sec_color_pop");
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(8.0f * m.layout_scale, 8.0f * m.layout_scale));
        ImGui::PushStyleVar(ImGuiStyleVar_PopupRounding, 9.0f * m.layout_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_PopupBorderSize, 1.0f);
        ImGui::PushStyleColor(ImGuiCol_PopupBg, studio_panel_surface());
        ImGui::PushStyleColor(ImGuiCol_Border, studio_border());
        if (ImGui::BeginPopup("##sec_color_pop"))
        {
            const float cell = 24.0f * m.layout_scale;
            for (int ci = 0; ci < kSectionColorCount; ++ci)
            {
                if (ci)
                    ImGui::SameLine(0.0f, 4.0f * m.layout_scale);
                ImGui::PushID(ci);
                const ImVec2 cp = ImGui::GetCursorScreenPos();
                const bool pick = ImGui::InvisibleButton("##col", ImVec2(cell, cell));
                const bool chov = ImGui::IsItemHovered();
                ImDrawList *pdl = ImGui::GetWindowDrawList();
                const ImVec2 cc(cp.x + cell * 0.5f, cp.y + cell * 0.5f);
                if (chov)
                    pdl->AddCircleFilled(cc, cell * 0.48f, ui_overlay_u32(0.10f), 22);
                pdl->AddCircleFilled(cc, cell * 0.34f, with_a(section_color(ci), 1.0f), 20);
                if (current_color == ci)
                    pdl->AddCircle(cc, cell * 0.42f, with_a(ui_c().accent, 0.85f), 20, 1.4f);
                if (pick)
                {
                    push_undo(state);
                    for (Cue &cue : state.studio_project.cues)
                        if (cue.id == sec_id)
                        {
                            cue.color = ci;
                            break;
                        }
                    state.selection_anchor = sec_id;
                    mark_dirty(state);
                    ImGui::CloseCurrentPopup();
                }
                ImGui::PopID();
            }
            ImGui::EndPopup();
        }
        ImGui::PopStyleColor(2);
        ImGui::PopStyleVar(3);
        ImGui::PopID();
        ImGui::Dummy(ImVec2(1.0f, 8.0f * m.layout_scale));
    }
    if (!delete_id.empty())
    {
        push_undo(state);
        for (LyricLine &l : state.studio_project.lyrics)
            if (l.section_id == delete_id || l.cue_id == delete_id)
            {
                l.section_id.clear();
                l.cue_id.clear();
            }
        auto &cues = state.studio_project.cues;
        cues.erase(std::remove_if(cues.begin(), cues.end(),
                                  [&](const Cue &c) { return c.id == delete_id; }),
                   cues.end());
        if (state.selection_anchor == delete_id)
            state.selection_anchor.clear();
        mark_dirty(state);
    }
    if (state.studio_project.cues.empty())
    {
        ImGui::Dummy(ImVec2(1.0f, 8.0f * m.layout_scale));
        ImGui::TextColored(ui_c().text_muted,
                           "No sections yet. Stamp one at the playhead.");
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}
void draw_write_rail(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    if (studio_segmented("rail_tabs", kRailTabs, 3, g_ui.rail_tab,
                         width, 30.0f * m.layout_scale))
        state.repaint_requested = true;
    ImGui::Dummy(ImVec2(1.0f, 8.0f * m.layout_scale));
    const float body_h = std::max(40.0f, height - 40.0f * m.layout_scale);
    if (g_ui.rail_tab == 0)
    {
        draw_sections_rail(state, player, width, body_h);
    }
    else if (g_ui.rail_tab == 1)
    {
        const ImVec4 recess = studio_editor_surface();
        ImGui::PushStyleColor(ImGuiCol_FrameBg, recess);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, mixv(recess, ImVec4(1, 1, 1, 1), 0.04f));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, recess);
        ImGui::PushStyleColor(ImGuiCol_Border, studio_border());
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(10.0f * m.layout_scale, 8.0f * m.layout_scale));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 9.0f * m.layout_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 1.0f);
        ui_push_regular(15.0f);
        const bool changed = ImGui::InputTextMultiline(
            "##scratchpad", &state.studio_project.scratchpad,
            ImVec2(width, std::max(80.0f, body_h - 34.0f * m.layout_scale)),
            ImGuiInputTextFlags_AllowTabInput);
        if (ImGui::IsItemActivated())
            push_undo(state);
        if (changed)
            mark_dirty(state);
        ImGui::PopFont();
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(6);
        const int syl = studio_count_syllables_utf8(state.studio_project.scratchpad);
        ImGui::TextColored(ui_c().text_muted, "%d syllables in scratchpad", syl);
    }
    else
    {
        SongProject &p = state.studio_project;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##sync_rail_scroll", ImVec2(width, body_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        auto label = [&](const char *text) {
            ImGui::Dummy(ImVec2(1.0f, 2.0f * m.layout_scale));
            studio_field_label(text);
        };
        auto analysis = std::atomic_load(&state.studio_analysis);
        std::string bpm_hint = "Auto";
        if (analysis && analysis->ok && analysis->bpm > 0.0 &&
            (state.studio_beat.id.empty() || analysis->id == state.studio_beat.id))
        {
            char hb[48];
            std::snprintf(hb, sizeof(hb), "Auto (%.1f)", analysis->bpm);
            bpm_hint = hb;
        }
        label("BPM (0 = auto-detected)");
        const bool bpm_changed = studio_input_double(
            "##bpm_input", p.bpm, width, "%.1f",
            p.bpm <= 0.0 ? bpm_hint.c_str() : nullptr);
        if (bpm_changed)
        {
            p.bpm = std::max(0.0, p.bpm);
            mark_dirty(state);
        }
        label("BPM MULTIPLIER");
        const char *mult_labels[3] = {"0.5x", "1x", "2x"};
        int mult_idx = std::fabs(p.bpm_multiplier - 0.5) < 0.01 ? 0
                       : (std::fabs(p.bpm_multiplier - 2.0) < 0.01 ? 2 : 1);
        if (studio_segmented("##bpm_mult", mult_labels, 3, mult_idx, width, 28.0f * m.layout_scale))
        {
            const SongProject before = p;
            studio_history_push(state.studio_undo, g_ui.redo, before);
            p.bpm_multiplier = mult_idx == 0 ? 0.5 : (mult_idx == 2 ? 2.0 : 1.0);
            mark_dirty(state);
        }
        label("SNAP GRID");
        const char *snap_labels[3] = {"Bar", "Beat", "Off"};
        int snap_idx = p.snap_mode == "beat" ? 1 : (p.snap_mode == "off" ? 2 : 0);
        if (studio_segmented("##snap_grid", snap_labels, 3, snap_idx, width, 28.0f * m.layout_scale))
        {
            const SongProject before = p;
            studio_history_push(state.studio_undo, g_ui.redo, before);
            p.snap_mode = snap_idx == 1 ? "beat" : (snap_idx == 2 ? "off" : "bar");
            p.snap = p.snap_mode != "off";
            mark_dirty(state);
        }
        label("REACTION OFFSET (STAMP/SEEK)");
        int reaction_idx = 0;
        for (int i = 0; i < 4; ++i)
            if (kTimeReactionValues[i] == p.reaction_offset_ms)
                reaction_idx = i;
        if (studio_combo("##reaction_combo", reaction_idx, kTimeReactionLabels, 4,
                         width, 28.0f * m.layout_scale))
        {
            const SongProject before = p;
            studio_history_push(state.studio_undo, g_ui.redo, before);
            p.reaction_offset_ms = kTimeReactionValues[reaction_idx];
            mark_dirty(state);
        }
        label("PRE-ROLL BEFORE SECTION SEEK");
        const char *pre_labels[3] = {"Off", "1 Bar", "2 s"};
        int pre_idx = std::clamp(p.pre_roll_mode, 0, 2);
        if (studio_segmented("##pre_roll", pre_labels, 3, pre_idx, width, 28.0f * m.layout_scale))
        {
            const SongProject before = p;
            studio_history_push(state.studio_undo, g_ui.redo, before);
            p.pre_roll_mode = pre_idx;
            mark_dirty(state);
        }

        label("AUTO-SYNC");
        const bool has_beat = project_has_beat(p) && !project_beat_missing(p);
        if (!has_beat)
            ImGui::TextColored(ui_c().text_muted, "Attach a beat to auto-sync timing.");
        else
        {
            const bool busy = autosync::is_busy();
            ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_dim);
            const std::string stage = autosync::progress_stage(state.studio_beat.id);
            const int pct = autosync::progress_percent(state.studio_beat.id);
            if (busy)
                ImGui::TextWrapped("%s (%d%%)", stage.empty() ? "Working..." : stage.c_str(), pct);
            else
                ImGui::TextWrapped("Align the current lyrics to the beat using the local alignment model.");
            ImGui::PopStyleColor();
            if (studio_text_button("auto_sync_go", busy ? "Cancel" : "Auto-sync timing",
                                   30.0f * m.layout_scale, !busy, false, false, width,
                                   !busy))
            {
                if (busy)
                    autosync::cancel();
                else
                    autosync::start_for_studio(state, false);
            }
            const std::string err = autosync::error_for(state.studio_beat.id);
            if (!err.empty())
                ImGui::TextColored(ImVec4(0.95f, 0.48f, 0.44f, 1.0f), "%s", err.c_str());
            const std::string disabled = autosync::disabled_reason();
            if (!disabled.empty())
                ImGui::TextColored(ui_c().text_muted, "%s", disabled.c_str());
        }
        if (analysis && analysis->ok)
        {
            char buf[64];
            std::snprintf(buf, sizeof(buf), "Detected: %.1f BPM  \xC2\xB7  %.1f s",
                          analysis->bpm, analysis->duration);
            ImGui::TextColored(ui_c().text_muted, "%s", buf);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }
}

void draw_write_mode(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    ensure_gutter_cache(state);
    const float split_w = 8.0f * m.layout_scale;
    const float min_rail = 280.0f * m.layout_scale;
    const float max_rail = std::max(
        min_rail, std::min(380.0f * m.layout_scale,
                           width - split_w - 260.0f * m.layout_scale));
    const float rail_w =
        std::clamp(g_ui.write_rail_w * m.layout_scale, min_rail, max_rail);
    const float left_w =
        std::max(200.0f * m.layout_scale, width - rail_w - split_w);

    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(16.0f * m.layout_scale, 10.0f * m.layout_scale));
    ImGui::BeginChild("##write_left", ImVec2(left_w, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::TextColored(ui_c().text_muted, "LYRICS");
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        ImGui::TextColored(ui_c().text_dim, "%d lines  \xC2\xB7  %d syllables",
                           g_ui.gutter_total_lines, g_ui.gutter_total_syllables);
        if (!g_ui.write_missing_hint.empty())
        {
            ImGui::SameLine(0.0f, 12.0f * m.layout_scale);
            const std::string hint = "New section: " + g_ui.write_missing_hint;
            ImGui::TextColored(ui_c().accent_text, "%s", hint.c_str());
        }
        ImGui::Dummy(ImVec2(1.0f, 2.0f * m.layout_scale));

        const float remaining_h = std::max(80.0f, ImGui::GetContentRegionAvail().y);
        const float editor_w = std::max(160.0f, ImGui::GetContentRegionAvail().x);

        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 5.0f * m.layout_scale);
        ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 3.0f * m.layout_scale);
        ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ui_overlay_vec4(0.22f));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ui_overlay_vec4(0.34f));
        ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ui_overlay_vec4(0.44f));
        ImGui::BeginChild("##write_scroll", ImVec2(editor_w, remaining_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);

        const float inner_w = std::max(120.0f, ImGui::GetContentRegionAvail().x);
        const float gutter_w = std::min(96.0f * m.layout_scale, inner_w * 0.24f);
        const float field_w = std::max(80.0f, inner_w - gutter_w);
        const float pad_x = 14.0f * m.layout_scale;
        const float pad_y = 12.0f * m.layout_scale;
        ui_push_regular(16.0f);
        const float line_h = ImGui::GetFontSize();
        const int physical_lines =
            std::max(1, (int)g_ui.gutter_lines.size());
        const float view_h = std::max(80.0f, remaining_h);
        const float content_h =
            std::max(view_h, (float)physical_lines * line_h + pad_y * 2.0f + 4.0f * m.layout_scale);
        const ImVec2 editor_origin = ImGui::GetCursorScreenPos();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float radius = 8.0f * m.layout_scale;
        // Whisper-subtle canvas fill, zero box border.
        dl->AddRectFilled(editor_origin,
                          ImVec2(editor_origin.x + inner_w,
                                 editor_origin.y + content_h),
                          ui_overlay_u32(0.02f), radius);
        // Single ultra-faint hairline separating gutter from editor text.
        dl->AddLine(ImVec2(editor_origin.x + gutter_w, editor_origin.y + 8.0f * m.layout_scale),
                    ImVec2(editor_origin.x + gutter_w,
                           editor_origin.y + content_h - 8.0f * m.layout_scale),
                    ui_overlay_u32(0.05f), 1.0f);

        ImGui::Dummy(ImVec2(gutter_w, 0.0f));
        ImGui::SameLine(0.0f, 0.0f);

        ImGui::PushStyleColor(ImGuiCol_FrameBg, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(pad_x, pad_y));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameBorderSize, 0.0f);
        const bool changed = ImGui::InputTextMultiline(
            "##write_text", &g_ui.write_text, ImVec2(field_w, content_h),
            ImGuiInputTextFlags_NoHorizontalScroll);
        if (ImGui::IsItemActivated())
            push_undo(state);
        const ImVec2 fmin = ImGui::GetItemRectMin();
        const ImVec2 fmax = ImGui::GetItemRectMax();
        if (changed)
        {
            std::vector<std::string> missing;
            studio_reconcile_write_text(state.studio_project, g_ui.write_text, &missing);
            g_ui.write_missing_hint = join_strings(missing, ", ");
            mark_dirty(state);
            g_ui.gutter_dirty = true;
            ensure_gutter_cache(state);
            g_ui.selected_line = -1;
        }

        // Aligned gutter: same line height and vertical offset as the
        // multiline field; the outer scroll moves both together so numbers
        // never drift off their rows.
        const float start_y = fmin.y + pad_y;
        const size_t gutter_count = g_ui.gutter_lines.size();
        for (size_t li = 0; li < gutter_count; ++li)
        {
            const StudioGutterLine &meta = g_ui.gutter_lines[li];
            const float y = start_y + (float)li * line_h;
            if (y > fmax.y - line_h * 0.2f)
                break;
            char num[16];
            std::snprintf(num, sizeof(num), "%d", (int)li + 1);
            const float nfs = 11.0f * m.text_scale;
            const ImVec2 nts = g_ui_fonts.medium->CalcTextSizeA(
                nfs, FLT_MAX, 0.0f, num);
            const float num_right = editor_origin.x + 23.0f * m.layout_scale;
            dl->AddText(g_ui_fonts.medium, nfs,
                        ImVec2(num_right - nts.x,
                               y + (line_h - nts.y) * 0.5f),
                        meta.header ? ui_accent_text_u32() : ui_text_muted_u32(),
                        num);
            const float dot_x = editor_origin.x + 31.0f * m.layout_scale;
            const float cy = y + line_h * 0.5f;
            if (meta.header)
                draw_color_dot(dl, ImVec2(dot_x, cy), 3.4f * m.layout_scale,
                               ui_c().accent, false);
            else if (meta.timed)
                dl->AddCircleFilled(ImVec2(dot_x, cy), 2.6f * m.layout_scale,
                                    ui_accent_u32(0.88f), 14);
            else
                dl->AddCircleFilled(ImVec2(dot_x, cy), 1.5f * m.layout_scale,
                                    with_a(ui_c().text_muted, 0.55f), 12);
            if (meta.timed && meta.time_sec >= 0.0)
            {
                const std::string tm = clock_text(meta.time_sec);
                dl->AddText(g_ui_fonts.medium, 9.5f * m.text_scale,
                            ImVec2(editor_origin.x + 38.0f * m.layout_scale,
                                   y + (line_h - 9.5f * m.text_scale * 1.2f) * 0.5f),
                            with_a(ui_c().text_dim, 0.88f), tm.c_str());
            }
            if (!meta.header && meta.syllables > 0)
            {
                char sl[16];
                std::snprintf(sl, sizeof(sl), "%d", meta.syllables);
                const float sfs = 9.5f * m.text_scale;
                const ImVec2 sts = g_ui_fonts.body->CalcTextSizeA(
                    sfs, FLT_MAX, 0.0f, sl);
                dl->AddText(g_ui_fonts.body, sfs,
                            ImVec2(fmin.x - 8.0f * m.layout_scale - sts.x,
                                   y + (line_h - sts.y) * 0.5f),
                            with_a(ui_c().text_muted, 0.80f), sl);
            }
        }
        ImGui::PopStyleVar(3);
        ImGui::PopStyleColor(6);
        ImGui::PopFont();
        ImGui::EndChild();
        ImGui::PopStyleColor(4);
        ImGui::PopStyleVar(3);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    // Resizable splitter between editor and helper rail.
    ImGui::SameLine(0.0f, 0.0f);
    const ImVec2 split_pos = ImGui::GetCursorScreenPos();
    const bool split_active =
        ImGui::InvisibleButton("##write_rail_split", ImVec2(split_w, height));
    const bool split_hover = ImGui::IsItemHovered() || split_active;
    if (split_hover)
        ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeEW);
    if (split_active)
    {
        const float right_edge = ImGui::GetWindowPos().x + width;
        const float new_rail = right_edge - ImGui::GetIO().MousePos.x;
        g_ui.write_rail_w = std::clamp(new_rail / m.layout_scale,
                                       min_rail / m.layout_scale,
                                       max_rail / m.layout_scale);
    }
    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const float cx = split_pos.x + split_w * 0.5f;
        if (split_hover)
            dl->AddRectFilled(ImVec2(cx - 1.2f, split_pos.y + 14.0f),
                              ImVec2(cx + 1.2f, split_pos.y + height - 14.0f),
                              with_a(ui_c().accent, 0.42f), 1.2f);
        else
            dl->AddLine(ImVec2(cx, split_pos.y + 8.0f),
                        ImVec2(cx, split_pos.y + height - 8.0f),
                        ui_overlay_u32(0.06f), 1.0f);
    }

    ImGui::SameLine(0.0f, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(16.0f * m.layout_scale, 12.0f * m.layout_scale));
    ImGui::BeginChild("##write_rail", ImVec2(rail_w, height), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    draw_write_rail(state, player,
                    std::max(120.0f, rail_w - 32.0f * m.layout_scale),
                    height - 24.0f * m.layout_scale);
    ImGui::EndChild();
    ImGui::PopStyleVar();
}
// ----------------------------------------------------------------------
// Time mode
// ----------------------------------------------------------------------
void draw_time_mode(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    const float inner_w = std::min(width, 1060.0f * m.layout_scale);
    const float strip_indent = std::max(0.0f, (width - inner_w) * 0.5f);
    const float strip_h = 36.0f * m.layout_scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(0.0f, 4.0f * m.layout_scale));
    ImGui::BeginChild("##time_strip", ImVec2(width, strip_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    {
        ImGui::Indent(strip_indent);
        const float btn_h = 28.0f * m.layout_scale;
        studio_toggle("tap_sync", "Tap Sync", g_ui.tap_sync, btn_h);
        ImGui::SameLine(0.0f, 10.0f * m.layout_scale);
        if (studio_text_button("tap_stamp", "Stamp Start (T)", btn_h, true, false,
                               false, 116.0f * m.layout_scale))
        {
            int idx = target_line_index(state.studio_project, g_ui.playhead, g_ui.tap_sync);
            if (idx >= 0)
                stamp_line(state, idx, false);
        }
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        if (studio_text_button("tap_end", "Stamp End (Shift+T)", btn_h, false,
                               false, false, 128.0f * m.layout_scale))
        {
            int idx = g_ui.selected_line >= 0
                          ? g_ui.selected_line
                          : active_line_index(state.studio_project, g_ui.playhead);
            if (idx >= 0)
                stamp_line(state, idx, true);
        }
        ImGui::SameLine(0.0f, 12.0f * m.layout_scale);
        studio_inline_label("OFFSET");
        ImGui::SameLine(0.0f, 5.0f * m.layout_scale);
        int reaction_idx = 0;
        for (int i = 0; i < 4; ++i)
            if (kTimeReactionValues[i] == state.studio_project.reaction_offset_ms)
                reaction_idx = i;
        if (studio_combo("##time_reaction", reaction_idx, kTimeReactionLabels, 4,
                         86.0f * m.layout_scale, btn_h))
        {
            const SongProject before = state.studio_project;
            studio_history_push(state.studio_undo, g_ui.redo, before);
            state.studio_project.reaction_offset_ms = kTimeReactionValues[reaction_idx];
            mark_dirty(state);
        }
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Reaction offset applied when stamping/seeking");
        ImGui::SameLine(0.0f, 12.0f * m.layout_scale);
        int timed = 0, total = 0;
        for (const LyricLine &l : state.studio_project.lyrics)
        {
            if (studio_text_is_section_header(l.text))
                continue;
            ++total;
            if (l.start_sec >= 0.0)
                ++timed;
        }
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ui_c().text_muted, "%d / %d timed", timed, total);
        ImGui::SameLine(0.0f, 12.0f * m.layout_scale);
        const bool has_beat = project_has_beat(state.studio_project) &&
                              !project_beat_missing(state.studio_project);
        const bool busy = autosync::is_busy();
        if (studio_text_button("time_autosync", busy ? "Cancel" : "Auto-sync",
                               btn_h, false, false, false, 88.0f * m.layout_scale,
                               has_beat))
        {
            if (busy)
                autosync::cancel();
            else
                autosync::start_for_studio(state, false);
        }
        if (!has_beat)
        {
            ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
            studio_inline_label("Attach a beat to use Auto-sync");
        }
        ImGui::Unindent(strip_indent);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
    const float rows_h = std::max(60.0f, height - strip_h - 6.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarSize, 5.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ScrollbarRounding, 3.0f * m.layout_scale);
    ImGui::PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrab, ui_overlay_vec4(0.22f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ui_overlay_vec4(0.34f));
    ImGui::PushStyleColor(ImGuiCol_ScrollbarGrabActive, ui_overlay_vec4(0.44f));
    ImGui::BeginChild("##time_rows", ImVec2(width, rows_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground);
    const SongProject &p = state.studio_project;
    const int active = active_line_index(p, g_ui.playhead);
    const float row_h = 50.0f * m.layout_scale;
    const float bh = 28.0f * m.layout_scale;
    const float gap = 4.0f * m.layout_scale;
    const float icon_w = bh;
    const float w_start = std::max(52.0f * m.layout_scale,
                                   studio_button_width("Start", 52.0f * m.layout_scale));
    const float w_end = std::max(44.0f * m.layout_scale,
                                 studio_button_width("End", 44.0f * m.layout_scale));
    const float controls_w =
        icon_w * 6.0f + w_start + w_end + gap * 7.0f;
    const float pre = pre_roll_for(state, p);
    ImGui::Indent(strip_indent);
    ImGui::Dummy(ImVec2(1.0f, 5.0f * m.layout_scale));
    int delete_line = -1;
    for (int i = 0; i < (int)p.lyrics.size(); ++i)
    {
        const LyricLine &line = p.lyrics[(std::size_t)i];
        if (studio_text_is_section_header(line.text))
        {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
            std::string section_name;
            studio_text_is_section_header(line.text, &section_name);
            ui_push_semibold(12.5f);
            ImGui::TextColored(ui_c().accent_text, "%s",
                               section_name.empty() ? line.text.c_str()
                                                    : section_name.c_str());
            ImGui::PopFont();
            ImGui::Dummy(ImVec2(1.0f, 2.0f * m.layout_scale));
            continue;
        }
        ImGui::PushID(i);
        const float row_w = inner_w;
        const bool selected = g_ui.selected_line == i;
        const bool is_active = i == active;
        const float left_w = std::max(160.0f * m.layout_scale,
                                      row_w - controls_w - gap);
        const ImVec2 rs = ImGui::GetCursorScreenPos();
        const bool clicked = ImGui::InvisibleButton("##time_row", ImVec2(left_w, row_h));
        const bool dbl = clicked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
        const bool hov = ImGui::IsItemHovered();
        if (clicked)
        {
            g_ui.selected_line = i;
            if (dbl && line.start_sec >= 0.0)
                studio_seek(state, player, std::max(0.0, line.start_sec - pre));
        }
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImU32 bg = is_active ? with_a(ui_c().accent, 0.10f)
                                  : (selected ? with_a(ui_c().accent, 0.055f)
                                              : (hov ? ui_overlay_u32(0.04f) : 0u));
        if (bg)
            dl->AddRectFilled(rs, ImVec2(rs.x + row_w, rs.y + row_h), bg,
                              8.0f * m.layout_scale);
        if (is_active)
        {
            dl->AddRectFilled(
                ImVec2(rs.x + 2.0f * m.layout_scale, rs.y + 9.0f * m.layout_scale),
                ImVec2(rs.x + 4.0f * m.layout_scale,
                       rs.y + row_h - 9.0f * m.layout_scale),
                ui_accent_text_u32(), 1.0f);
            dl->AddRect(rs, ImVec2(rs.x + row_w, rs.y + row_h),
                        with_a(ui_c().accent, 0.24f), 8.0f * m.layout_scale,
                        0, 1.0f);
        }
        else if (selected)
        {
            dl->AddRect(rs, ImVec2(rs.x + row_w, rs.y + row_h),
                        with_a(ui_c().accent, 0.32f), 8.0f * m.layout_scale,
                        0, 1.0f);
        }

        // Inner padding: 16 px left/right, 10 px top/bottom.
        char num[12];
        std::snprintf(num, sizeof(num), "%d", i + 1);
        const float nfs = 12.5f * m.text_scale;
        const ImVec2 nts = g_ui_fonts.medium->CalcTextSizeA(
            nfs, FLT_MAX, 0.0f, num);
        dl->AddText(g_ui_fonts.medium, nfs,
                    ImVec2(rs.x + 37.0f * m.layout_scale - nts.x,
                           rs.y + 17.0f * m.layout_scale),
                    is_active ? ui_accent_text_u32() : ui_text_muted_u32(), num);

        const Cue *section = nullptr;
        for (const Cue &cue : p.cues)
            if ((!line.section_id.empty() && cue.id == line.section_id) ||
                (!line.cue_id.empty() && cue.id == line.cue_id))
            {
                section = &cue;
                break;
            }
        const float text_x = rs.x + 48.0f * m.layout_scale;
        if (section)
            draw_color_dot(dl, ImVec2(rs.x + 39.0f * m.layout_scale,
                                      rs.y + 16.5f * m.layout_scale),
                           3.0f * m.layout_scale, section_color(section->color),
                           false);
        const float text_max = std::max(
            40.0f, (rs.x + left_w - 14.0f * m.layout_scale) - text_x);
        const std::string shown = ui_ellipsize(
            g_ui_fonts.semibold, 16.0f, line.text, text_max);
        dl->AddText(g_ui_fonts.semibold, 16.0f * m.text_scale,
                    ImVec2(text_x, rs.y + 7.0f * m.layout_scale),
                    ui_text_u32(), shown.c_str());
        std::string sub;
        if (line.start_sec >= 0.0)
            sub = time_ms_text(line.start_sec);
        else
            sub = "Untimed";
        sub += "  \xC2\xB7  " +
               std::to_string(studio_count_syllables_utf8(line.text)) +
               " syllables";
        const float sfs = 11.0f * m.text_scale;
        dl->AddText(g_ui_fonts.body, sfs,
                    ImVec2(text_x, rs.y + 29.0f * m.layout_scale),
                    ui_text_dim_u32(), sub.c_str());
        if (section)
        {
            std::string label = section->label.empty() ? section->section_type
                                                       : section->label;
            if (label.empty())
                label = "Section";
            const float pfs = 10.0f * m.text_scale;
            const ImVec2 pts = g_ui_fonts.medium->CalcTextSizeA(
                pfs, FLT_MAX, 0.0f, label.c_str());
            const float sub_w = g_ui_fonts.body->CalcTextSizeA(
                sfs, FLT_MAX, 0.0f, sub.c_str()).x;
            const float pill_w = pts.x + 14.0f * m.layout_scale;
            const float pill_x = text_x + sub_w + 10.0f * m.layout_scale;
            if (pill_x + pill_w <= rs.x + left_w - 10.0f * m.layout_scale)
            {
                const ImVec2 pmn(pill_x, rs.y + 27.0f * m.layout_scale);
                const ImVec2 pmx(pill_x + pill_w,
                                 pmn.y + 16.0f * m.layout_scale);
                const ImVec4 sc = section_color(section->color);
                dl->AddRectFilled(pmn, pmx, with_a(sc, 0.16f),
                                  8.0f * m.layout_scale);
                dl->AddRect(pmn, pmx, with_a(sc, 0.36f),
                            8.0f * m.layout_scale, 0, 1.0f);
                dl->AddText(g_ui_fonts.medium, pfs,
                            ImVec2(pmn.x + 7.0f * m.layout_scale,
                                   pmn.y + (pmx.y - pmn.y - pts.y) * 0.5f),
                            with_a(sc, 0.95f), label.c_str());
            }
        }
        if (hov && !shown.empty())
            ImGui::SetTooltip("%s", line.text.c_str());

        ImGui::SameLine(0.0f, gap);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(0.0f, (row_h - bh) * 0.5f));
        ImGui::BeginChild("##time_row_actions", ImVec2(controls_w, row_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse);
        if (ui_icon_button("tm_play", UiIcon::Play, bh, false, 0,
                           "Play from line start (with pre-roll)"))
        {
            g_ui.selected_line = i;
            const double start_t = line.start_sec >= 0.0 ? line.start_sec : g_ui.playhead;
            studio_seek(state, player, std::max(0.0, start_t - pre));
        }
        ImGui::SameLine(0.0f, gap);
        if (studio_text_button("tm_start", "Start", bh, false, false, false, w_start))
            stamp_line(state, i, false);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Stamp line start at playhead");
        ImGui::SameLine(0.0f, gap);
        if (studio_text_button("tm_end", "End", bh, false, false, false, w_end))
            stamp_line(state, i, true);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Stamp line end at playhead");
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("tm_nudge_l", UiIcon::ChevronLeft, bh, false, 0,
                           "Nudge line -50 ms"))
            nudge_line(state, i, -50);
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("tm_nudge_r", UiIcon::ChevronRight, bh, false, 0,
                           "Nudge line +50 ms"))
            nudge_line(state, i, 50);
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("tm_center", UiIcon::Expand, bh, false, 0,
                           "Center waveform on this line (midpoint at playhead)"))
            center_line_at_playhead(state, i);
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("tm_clear", UiIcon::Ban, bh, false, 0,
                           "Clear this line's timing"))
        {
            push_undo(state);
            LyricLine &edited = state.studio_project.lyrics[(std::size_t)i];
            edited.start_sec = -1.0;
            edited.end_sec = -1.0;
            g_ui.gutter_dirty = true;
            mark_dirty(state);
        }
        ImGui::SameLine(0.0f, gap);
        if (ui_icon_button("tm_del", UiIcon::Trash, bh, false, 0,
                           "Delete line"))
            delete_line = i;
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::PopID();
        ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
    }
    if (delete_line >= 0)
        delete_lyric_line(state, delete_line);
    if (p.lyrics.empty())
    {
        ImGui::Dummy(ImVec2(1.0f, 30.0f * m.layout_scale));
        ImGui::TextColored(ui_c().text_muted,
                           "Write lyrics first, then come back to Time mode to stamp sync.");
    }
    ImGui::Unindent(strip_indent);
    ImGui::EndChild();
    ImGui::PopStyleColor(4);
    ImGui::PopStyleVar(3);
}
// ----------------------------------------------------------------------
// Preview mode
// ----------------------------------------------------------------------
std::vector<std::string> preview_wrap_rows(ImFont *font, float size,
                                            const std::string &text, float max_w)
{
    std::vector<std::string> rows;
    if (text.empty())
    {
        rows.push_back("");
        return rows;
    }
    auto width = [&](const std::string &s) {
        return font->CalcTextSizeA(size, FLT_MAX, 0.0f, s.c_str(),
                                   s.c_str() + s.size()).x;
    };
    std::string cur;
    std::size_t i = 0;
    while (i < text.size())
    {
        while (i < text.size() && text[i] == ' ')
            ++i;
        if (i >= text.size())
            break;
        std::size_t j = i;
        while (j < text.size() && text[j] != ' ')
            ++j;
        const std::string word = text.substr(i, j - i);
        const std::string cand = cur.empty() ? word : cur + " " + word;
        if (!cur.empty() && width(cand) > max_w)
        {
            rows.push_back(cur);
            cur = word;
        }
        else
            cur = cand;
        i = j;
    }
    if (!cur.empty())
        rows.push_back(cur);
    if (rows.empty())
        rows.push_back("");
    return rows;
}

void draw_preview_mode(AppState &state, MpvPlayer &player, float width, float height)
{
    const UiMetrics &m = ui_m();
    const SongProject &p = state.studio_project;
    int total = 0, timed = 0, syl = 0;
    for (const LyricLine &l : p.lyrics)
    {
        if (studio_text_is_section_header(l.text))
            continue;
        ++total;
        if (l.start_sec >= 0.0)
            ++timed;
        syl += studio_count_syllables_utf8(l.text);
    }
    auto analysis = std::atomic_load(&state.studio_analysis);
    double base_bpm = p.bpm > 0.0 ? p.bpm
                                  : (analysis && analysis->ok ? analysis->bpm : 0.0);
    const double eff_bpm = studio_effective_bpm(base_bpm, p.bpm_multiplier);
    const double dur = resolved_duration(state, player, p);

    // Compact borderless floating summary strip (~36 px tall).
    const float stats_h = 36.0f * m.layout_scale;
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(0.0f, 4.0f * m.layout_scale));
    ImGui::BeginChild("##preview_stats", ImVec2(width, stats_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
    {
        const float btn_h = 28.0f * m.layout_scale;
        const float copy_w = std::max(82.0f * m.layout_scale,
                                      studio_button_width("Copy LRC", 82.0f * m.layout_scale));
        const float export_w = std::max(82.0f * m.layout_scale,
                                        studio_button_width("Export...", 82.0f * m.layout_scale));
        const float btn_gap = 6.0f * m.layout_scale;
        const float right_w = copy_w + btn_gap + export_w;
        ImGui::Dummy(ImVec2(std::max(1.0f, width - right_w - btn_gap), btn_h));
        ImGui::SameLine(0.0f, btn_gap);
        if (studio_text_button("preview_copy_lrc", "Copy LRC", btn_h, false, false,
                               false, copy_w))
        {
            ImGui::SetClipboardText(studio_export_lrc(p).c_str());
            g_ui.saved_until = ImGui::GetTime() + 1.5;
        }
        ImGui::SameLine(0.0f, btn_gap);
        if (studio_text_button("preview_export", "Export...", btn_h, false, false,
                               false, export_w))
            open_export_modal(state);

        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 wp = ImGui::GetWindowPos();
        const ImVec2 ws = ImGui::GetWindowSize();
        const float mid_y = wp.y + stats_h * 0.5f;
        const float pfs = 11.5f * m.text_scale;
        const float preview_w =
            g_ui_fonts.medium->CalcTextSizeA(pfs, FLT_MAX, 0.0f, "PREVIEW").x;
        dl->AddText(g_ui_fonts.medium, pfs,
                    ImVec2(wp.x, mid_y - pfs * 0.72f),
                    with_a(ui_c().text, 0.86f), "PREVIEW");
        char bpm_lbl[32];
        if (eff_bpm > 0.0)
            std::snprintf(bpm_lbl, sizeof(bpm_lbl), "%.0f BPM", eff_bpm);
        else
            std::snprintf(bpm_lbl, sizeof(bpm_lbl), "-- BPM");
        const std::string dur_text = clock_text(dur);
        char summary[256];
        std::snprintf(summary, sizeof(summary),
                      "%d/%d timed  \xC2\xB7  %d syllables  \xC2\xB7  %d sections  "
                      "\xC2\xB7  %s  \xC2\xB7  %s",
                      timed, total, syl, (int)p.cues.size(), bpm_lbl,
                      dur_text.c_str());
        const float metrics_x = wp.x + preview_w + 10.0f * m.layout_scale;
        const float left_limit = wp.x + ws.x - right_w - 10.0f * m.layout_scale;
        const float max_metrics_w = std::max(0.0f, left_limit - metrics_x);
        if (max_metrics_w > 8.0f)
        {
            const float mfs = 12.5f * m.text_scale;
            const std::string shown = ui_ellipsize(
                g_ui_fonts.body, 12.5f, summary, max_metrics_w);
            const ImVec2 mts = g_ui_fonts.body->CalcTextSizeA(
                mfs, FLT_MAX, 0.0f, shown.c_str(), shown.c_str() + shown.size());
            dl->AddText(g_ui_fonts.body, mfs,
                        ImVec2(metrics_x, mid_y - mts.y * 0.5f),
                        ui_text_dim_u32(), shown.c_str());
        }
        dl->AddLine(ImVec2(wp.x, wp.y + stats_h - 0.5f),
                    ImVec2(wp.x + ws.x, wp.y + stats_h - 0.5f),
                    ui_overlay_u32(0.06f), 1.0f);
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();

    ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
    const float body_h = std::max(140.0f * m.layout_scale,
                                  height - stats_h - 8.0f * m.layout_scale);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::BeginChild("##preview_canvas", ImVec2(width, body_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    {
        const ImVec2 wpos = ImGui::GetWindowPos();
        const ImVec2 wsize = ImGui::GetWindowSize();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y),
                          with_a(studio_panel_surface(), 0.32f),
                          10.0f * m.layout_scale);
        dl->AddRect(wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y),
                    with_a(studio_border(), 0.55f), 10.0f * m.layout_scale, 0, 1.0f);
        dl->PushClipRect(wpos, ImVec2(wpos.x + wsize.x, wpos.y + wsize.y), true);

        const float center_x = wpos.x + wsize.x * 0.5f;
        const float center_y = wpos.y + wsize.y * 0.49f;
        const float view_scale =
            std::clamp(std::min(wsize.y / 330.0f, wsize.x / 920.0f), 0.75f, 1.45f);
        const float active_fs =
            std::clamp(31.0f * m.text_scale * view_scale, 26.0f, 34.0f);
        const float inactive_fs =
            std::clamp(21.5f * m.text_scale * view_scale, 19.0f, 24.0f);
        const float untimed_fs =
            std::clamp(23.0f * m.text_scale * view_scale, 20.0f, 26.0f);
        const float header_fs =
            std::clamp(13.0f * m.text_scale * view_scale, 12.0f, 16.0f);
        const float active_row_h = active_fs * 1.42f;
        const float inactive_row_h = inactive_fs * 1.50f;
        const float untimed_row_h = untimed_fs * 1.48f;
        const float header_row_h = header_fs * 1.60f;
        const float max_text_w = std::max(
            180.0f * m.layout_scale,
            std::min(wsize.x - 120.0f * m.layout_scale,
                     780.0f * m.layout_scale));
        const bool has_timed = timed > 0;
        const int active_idx = has_timed ? active_line_index(p, g_ui.playhead) : -1;

        struct PLine
        {
            int src_index = -1;
            bool header = false;
            bool timed = false;
            bool active = false;
            double start = -1.0;
            double end = -1.0;
            std::vector<std::string> rows;
            float content_y = 0.0f;
            float block_h = 0.0f;
        };
        std::vector<PLine> pl;
        pl.reserve(p.lyrics.size());
        const float wrap_size = has_timed ? active_fs : untimed_fs;
        ImFont *wrap_font = has_timed ? g_ui_fonts.semibold : g_ui_fonts.medium;
        for (int i = 0; i < (int)p.lyrics.size(); ++i)
        {
            const LyricLine &l = p.lyrics[(std::size_t)i];
            PLine item;
            item.src_index = i;
            item.header = studio_text_is_section_header(l.text);
            item.timed = !item.header && l.start_sec >= 0.0;
            item.active = has_timed && item.timed && i == active_idx;
            item.start = l.start_sec;
            item.end = l.end_sec;
            if (item.header)
            {
                item.rows = preview_wrap_rows(g_ui_fonts.semibold, header_fs,
                                               l.text, max_text_w);
                item.block_h = (float)item.rows.size() * header_row_h +
                               6.0f * m.layout_scale;
            }
            else
            {
                item.rows = preview_wrap_rows(wrap_font, wrap_size, l.text,
                                               max_text_w);
                const float rh = !has_timed
                                     ? untimed_row_h
                                     : (item.active ? active_row_h : inactive_row_h);
                item.block_h = (float)item.rows.size() * rh +
                               12.0f * m.layout_scale;
            }
            pl.push_back(std::move(item));
        }
        float total_h = 0.0f;
        for (PLine &item : pl)
        {
            item.content_y = total_h;
            total_h += item.block_h;
        }

        const std::string key = p.id + "|" + p.title + "|" +
                                std::to_string((long long)p.updated_at) + "|" +
                                std::to_string((int)p.lyrics.size());
        if (g_ui.preview_key != key)
        {
            g_ui.preview_key = key;
            g_ui.preview_transitions.assign(p.lyrics.size(),
                                            lyrics_clock::LineTransition{});
            ++g_ui.preview_gen;
            ++g_ui.preview_epoch;
            g_ui.preview_scroll_init = false;
        }
        const double dt = std::clamp((double)ImGui::GetIO().DeltaTime, 0.0, 0.10);
        for (int i = 0; i < (int)p.lyrics.size(); ++i)
        {
            const bool is_active = has_timed && i == active_idx;
            const bool is_past = has_timed && active_idx >= 0 && i < active_idx;
            if (i < (int)g_ui.preview_transitions.size())
                g_ui.preview_transitions[(std::size_t)i].update(
                    g_ui.preview_gen, g_ui.preview_epoch, is_active, is_past, dt);
        }

        float offset_target = center_y - total_h * 0.5f;
        if (active_idx >= 0)
        {
            for (const PLine &item : pl)
                if (item.src_index == active_idx)
                {
                    offset_target = center_y - (item.content_y + item.block_h * 0.5f);
                    break;
                }
        }
        if (!g_ui.preview_scroll_init)
        {
            g_ui.preview_scroll_frac = offset_target;
            g_ui.preview_scroll_init = true;
        }
        else
        {
            const double a = 1.0 - std::exp(-dt / 0.11);
            g_ui.preview_scroll_frac += (offset_target - g_ui.preview_scroll_frac) * a;
        }
        const float base_y = (float)g_ui.preview_scroll_frac;

        // Preview uses the exact shared interlude-dots helper, fed by the
        // lightweight Lyrics view whose line-only flags are set in data layer.
        const Lyrics dots_lyrics = studio_preview_lyrics(p);
        const auto dots = has_timed
                              ? lyrics_clock::should_show_interlude_dots(
                                    dots_lyrics, g_ui.playhead, nullptr)
                              : lyrics_clock::InterludeDotsState{};

        auto next_timed_start = [&](int src_index) -> double {
            for (int j = src_index + 1; j < (int)p.lyrics.size(); ++j)
            {
                const LyricLine &l = p.lyrics[(std::size_t)j];
                if (studio_text_is_section_header(l.text))
                    continue;
                if (l.start_sec >= 0.0)
                    return l.start_sec;
            }
            return -1.0;
        };

        if (!has_timed)
        {
            for (const PLine &item : pl)
            {
                float y = base_y + item.content_y;
                for (const std::string &row : item.rows)
                {
                    const float fs = item.header ? header_fs : untimed_fs;
                    ImFont *font = item.header ? g_ui_fonts.semibold
                                               : g_ui_fonts.medium;
                    const ImVec2 ts = font->CalcTextSizeA(
                        fs, FLT_MAX, 0.0f, row.c_str(), row.c_str() + row.size());
                    dl->AddText(font, fs,
                                ImVec2(center_x - ts.x * 0.5f,
                                       y + (untimed_row_h - ts.y) * 0.5f),
                                item.header ? with_a(ui_c().accent_text, 0.92f)
                                            : with_a(ui_c().text, 0.90f),
                                row.c_str());
                    y += item.header ? header_row_h : untimed_row_h;
                }
            }
        }
        else
        {
            for (const PLine &item : pl)
            {
                const int idx = item.src_index;
                const LyricLine &line = p.lyrics[(std::size_t)idx];
                const bool is_active = item.active;
                const bool is_past = item.timed && active_idx >= 0 && idx < active_idx;
                const bool is_future = item.timed && !is_active && !is_past;
                const auto &tr = idx < (int)g_ui.preview_transitions.size()
                                     ? g_ui.preview_transitions[(std::size_t)idx]
                                     : g_ui.preview_transitions[0];
                double start = item.start;
                double end = item.end > start + 0.05 ? item.end : -1.0;
                if (item.timed && end < 0.0)
                {
                    const double ns = next_timed_start(idx);
                    const int line_syl = studio_count_syllables_utf8(line.text);
                    const double est =
                        std::max(1.2, std::min(6.0, (double)line_syl * 0.34));
                    end = ns > start + 0.05 ? std::min(ns, start + est)
                                            : start + est;
                }
                const double fill = item.timed && end > start
                                        ? std::clamp((g_ui.playhead - start) /
                                                         (end - start),
                                                     0.0, 1.0)
                                        : 0.0;
                const float line_fs = is_active ? active_fs : inactive_fs;
                ImFont *line_font = is_active ? g_ui_fonts.semibold
                                              : g_ui_fonts.medium;
                const float line_row_h =
                    is_active ? active_row_h : inactive_row_h;
                const float feather_px =
                    std::clamp(line_fs * 1.4f, 26.0f, 44.0f);
                const float feather_half = feather_px * 0.5f;
                std::vector<float> row_w;
                float total_w = 0.0f;
                for (const std::string &row : item.rows)
                {
                    const float w = line_font->CalcTextSizeA(
                        line_fs, FLT_MAX, 0.0f, row.c_str(),
                        row.c_str() + row.size()).x;
                    row_w.push_back(w);
                    total_w += w;
                }
                float seen_w = 0.0f;
                float y = base_y + item.content_y;
                for (std::size_t ri = 0; ri < item.rows.size(); ++ri)
                {
                    const std::string &row = item.rows[ri];
                    const float rw = row_w[ri];
                    const float row_x0 = center_x - rw * 0.5f;
                    const float row_x1 = row_x0 + rw;
                    const ImVec2 text_pos(
                        row_x0, y + (line_row_h - line_fs * 1.18f) * 0.5f);
                    if (item.header)
                    {
                        dl->AddText(g_ui_fonts.semibold, header_fs,
                                    ImVec2(row_x0,
                                           y + (header_row_h - header_fs * 1.2f) * 0.5f),
                                    with_a(ui_c().accent_text, 0.90f), row.c_str());
                    }
                    else if (!item.timed)
                    {
                        dl->AddText(g_ui_fonts.medium, inactive_fs, text_pos,
                                    with_a(ui_c().text_dim, 0.86f), row.c_str());
                    }
                    else if (is_active)
                    {
                        const ImU32 unsung = with_a(ui_c().text, 0.78f);
                        const ImU32 accent = ui_accent_text_u32();
                        const float reveal_px = (float)fill * total_w;
                        const float rem = reveal_px - seen_w;
                        const float row_frac =
                            rw > 0.5f ? std::clamp(rem / rw, 0.0f, 1.0f)
                                      : (rem >= 0.0f ? 1.0f : 0.0f);
                        if (row_frac <= 0.001f)
                            dl->AddText(line_font, line_fs, text_pos, unsung,
                                        row.c_str());
                        else if (row_frac >= 0.999f)
                        {
                            dl->AddText(line_font, line_fs, text_pos, accent,
                                        row.c_str());
                        }
                        else
                        {
                            const float target_x = row_x0 + row_frac * rw;
                            const float remaining =
                                (float)((1.0 - fill) * (end - start));
                            const float sweep_x = ui_lyrics_smooth_sweep(
                                g_ui.preview_gen, g_ui.preview_epoch, idx, (int)ri,
                                7100, target_x, row_x0, row_x1 + feather_half,
                                -1.0e9f, (float)dt, remaining);
                            dl->AddText(line_font, line_fs, text_pos, unsung,
                                        row.c_str());
                            const int v0 = dl->VtxBuffer.Size;
                            dl->AddText(line_font, line_fs, text_pos, accent,
                                        row.c_str());
                            const int v1 = dl->VtxBuffer.Size;
                            apply_horizontal_alpha_sweep(
                                dl, v0, v1, sweep_x, feather_px, 1.0f);
                        }
                    }
                    else if (is_past)
                    {
                        const float finish = std::clamp(tr.finish_t, 0.0f, 1.0f);
                        const float settle = std::clamp(tr.settle_t, 0.0f, 1.0f);
                        const float se = settle * settle * (3.0f - 2.0f * settle);
                        ImVec4 past_v = ui_c().text_dim;
                        past_v.w = 0.78f;
                        const ImVec4 acc_v = ui_c().accent_text;
                        const ImVec4 blended = mixv(acc_v, past_v, se);
                        const ImU32 lit = ImGui::ColorConvertFloat4ToU32(blended);
                        const ImU32 past_u32 = with_a(ui_c().text_dim, 0.78f);
                        const float target_x = row_x1 + feather_half;
                        const float remaining =
                            (1.0f - finish) * (float)lyrics_clock::kLineFinishSec;
                        const float sweep_x = ui_lyrics_smooth_sweep(
                            g_ui.preview_gen, g_ui.preview_epoch, idx, (int)ri,
                            7100, target_x, row_x0, target_x, -1.0e9f, (float)dt,
                            remaining);
                        const bool full =
                            finish >= 1.0f || sweep_x >= target_x - 0.5f;
                        if (full)
                            dl->AddText(line_font, line_fs, text_pos, lit,
                                        row.c_str());
                        else
                        {
                            dl->AddText(line_font, line_fs, text_pos, past_u32,
                                        row.c_str());
                            const int v0 = dl->VtxBuffer.Size;
                            dl->AddText(line_font, line_fs, text_pos, lit,
                                        row.c_str());
                            const int v1 = dl->VtxBuffer.Size;
                            apply_horizontal_alpha_sweep(
                                dl, v0, v1, sweep_x, feather_px, 1.0f);
                        }
                    }
                    else if (is_future)
                    {
                        dl->AddText(line_font, line_fs, text_pos,
                                    with_a(ui_c().text_dim, 0.72f), row.c_str());
                    }
                    y += line_row_h;
                    seen_w += rw;
                }
            }
        }

        if (dots.show && dots.alpha > 0.01f)
        {
            const float p_dot = std::clamp(dots.progress, 0.0f, 1.0f);
            const float a_dot = std::clamp(dots.alpha, 0.0f, 1.0f);
            const float dot_r = std::max(3.2f * m.layout_scale, active_fs * 0.13f);
            const float spacing = dot_r * 4.2f;
            const float dot_y =
                center_y + (dots.intro ? 0.0f : active_fs * 1.35f);
            const float wave_gate = ui_animations_enabled() ? 1.0f : 0.0f;
            const float now = (float)ImGui::GetTime();
            for (int i = 0; i < 3; ++i)
            {
                const float seg_fill =
                    std::clamp((p_dot - (float)i / 3.0f) * 3.0f, 0.0f, 1.0f);
                const float phase = now * 7.2f - (float)i * 0.85f;
                const float bob =
                    std::sin(phase) * 2.4f * m.layout_scale * wave_gate * a_dot;
                const ImVec4 col = mixv(ui_c().text_muted, ui_c().accent_text,
                                        seg_fill);
                dl->AddCircleFilled(
                    ImVec2(center_x + ((float)i - 1.0f) * spacing, dot_y + bob),
                    dot_r * (0.85f + 0.30f * seg_fill),
                    ImGui::ColorConvertFloat4ToU32(
                        ImVec4(col.x, col.y, col.z,
                               (0.28f + 0.67f * seg_fill) * a_dot)),
                    20);
            }
        }
        dl->PopClipRect();
    }
    ImGui::EndChild();
    ImGui::PopStyleVar();
}
// ----------------------------------------------------------------------
// Custom Studio modals
// ----------------------------------------------------------------------
void modal_new_project(AppState &state, MpvPlayer &player)
{
    const UiMetrics &m = ui_m();
    bool close = false;
    studio_begin_modal("##studio_modal_new", "New project",
                       "Start from a beat or write lyrics-only",
                       UiIcon::Plus, 680.0f, 640.0f, false, close);
    bool create = false;
    {
        ImGui::BeginChild("##new_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const float field_w = std::min(420.0f * m.layout_scale, g_modal_style.body_w);
        studio_field_label("TITLE");
        if (g_modal_style.appearing)
            ImGui::SetKeyboardFocusHere();
        if (studio_input("##new_title", "Project title (auto from beat if blank)",
                         g_ui.new_title, field_w))
            g_ui.new_title_edited = true;
        ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
        studio_field_label("ARTIST / PRODUCER");
        studio_input("##new_artist", "Optional", g_ui.new_artist, field_w);

        ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
        studio_field_label("TEMPLATE");
        studio_segmented("##new_template", kTemplateLabels, 3, g_ui.new_template,
                         field_w, 30.0f * m.layout_scale);

        ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
        studio_field_label("BEAT SOURCE");
        const float picker_h = std::max(150.0f,
                                        ImGui::GetContentRegionAvail().y - 8.0f * m.layout_scale);
        draw_beat_picker(state, g_ui.new_beat_tab, g_ui.new_beat, g_ui.new_has_beat,
                         g_ui.new_beat_yt, g_ui.beat_path, g_ui.beat_search,
                         picker_h, false, true, close);
        ImGui::EndChild();
    }
    bool cancel = false;
    const bool can_create = g_ui.new_beat_tab == 0 || g_ui.new_has_beat;
    studio_modal_footer("Esc cancels  \xC2\xB7  Enter creates", "Cancel", "Create",
                        false, can_create, true, false, cancel, create);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (create)
    {
        SongProject p;
        const std::string beat_key =
            g_ui.new_has_beat ? g_ui.new_beat.id : std::string("lyrics");
        p.id = new_project_id(beat_key);
        p.title = studio_new_project_title(g_ui.new_title, g_ui.new_title_edited,
                                           g_ui.new_beat.title);
        p.artist = trim_copy(g_ui.new_artist);
        const auto now = (std::int64_t)std::time(nullptr);
        p.created_at = p.updated_at = p.last_opened_at = now;
        if (g_ui.new_has_beat && g_ui.new_beat_tab != 0)
        {
            project_apply_beat(p, g_ui.new_beat, g_ui.new_beat_yt,
                               g_ui.new_beat_yt ? std::string() : g_ui.new_beat.url);
            p.beat_title = g_ui.new_beat.title;
            p.beat_artist = g_ui.new_beat.artist;
            p.thumbnail = g_ui.new_beat.thumbnail_url;
            p.duration_sec = (double)g_ui.new_beat.duration_sec;
        }
        else
        {
            p.beat_source = "none";
        }
        studio_apply_template(p, kTemplateIds[std::clamp(g_ui.new_template, 0, 2)]);
        project_normalize(p);
        if (save_song_project(p))
            open_project(state, player, p.id);
        g_ui.modal.close_all();
    }
}

void modal_open_project(AppState &state, MpvPlayer &player)
{
    const UiMetrics &m = ui_m();
    bool close = false;
    studio_begin_modal("##studio_modal_open", "Open project",
                       "Open a saved Studio project",
                       UiIcon::Folder, 700.0f, 620.0f, true, close);
    bool open_clicked = false;
    bool cancel = false;
    std::vector<StudioProjectSummary> results;
    int selected = 0;
    {
        ImGui::BeginChild("##open_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        const float row_w = g_modal_style.body_w;
        const bool import_toggled = studio_text_button(
            "open_import_toggle", g_ui.show_import_field ? "Hide import" : "Import .studio.json...",
            30.0f * m.layout_scale, false, false, false, 156.0f * m.layout_scale);
        if (import_toggled)
            g_ui.show_import_field = !g_ui.show_import_field;
        const float sort_w = 104.0f * m.layout_scale;
        const float search_w = std::max(140.0f, row_w - sort_w - 8.0f * m.layout_scale);
        if (studio_input("##open_search", "Search projects...", g_ui.open_search, search_w))
            g_ui.open_selected = 0;
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        studio_combo("##open_sort", g_ui.open_sort, kSortLabels, 4, sort_w,
                     32.0f * m.layout_scale);
        if (g_ui.show_import_field)
        {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
            const float imp_w = std::max(120.0f,
                                         row_w - 76.0f * m.layout_scale - 8.0f * m.layout_scale);
            studio_input("##import_path", "Path to a .studio.json or legacy .cfproj file",
                         g_ui.import_path, imp_w);
            ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
            if (studio_text_button("open_import_go", "Import", 30.0f * m.layout_scale,
                                   false, false, false, 72.0f * m.layout_scale))
            {
                const std::string json = file_read_all(trim_copy(g_ui.import_path));
                SongProject p;
                if (!json.empty() && studio_load_project_json(json, p))
                {
                    if (std::filesystem::exists(studio_project_path(p.id)))
                        p.id = new_project_id("import");
                    p.title = studio_new_project_title(p.title, true, "Imported");
                    p.created_at = (std::int64_t)std::time(nullptr);
                    project_normalize(p);
                    if (save_song_project(p))
                    {
                        g_ui.import_path.clear();
                        g_ui.show_import_field = false;
                        open_project(state, player, p.id);
                        close = true;
                    }
                }
            }
        }
        ImGui::Dummy(ImVec2(1.0f, 6.0f * m.layout_scale));
        results = search_projects(g_ui.open_search,
                                  kSortIds[std::clamp(g_ui.open_sort, 0, 3)]);
        if (!results.empty())
            selected = std::clamp(g_ui.open_selected, 0, (int)results.size() - 1);
        const float list_h = std::max(80.0f, ImGui::GetContentRegionAvail().y);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                            ImVec2(6.0f * m.layout_scale, 4.0f * m.layout_scale));
        ImGui::BeginChild("##open_list", ImVec2(row_w, list_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground);
        for (int i = 0; i < (int)results.size(); ++i)
        {
            const StudioProjectSummary &s = results[(std::size_t)i];
            ImGui::PushID(s.id.c_str());
            const float rh = 46.0f * m.layout_scale;
            const float rw = std::max(80.0f, ImGui::GetContentRegionAvail().x);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const bool clicked = ImGui::InvisibleButton("##pick", ImVec2(rw, rh));
            const bool hov = ImGui::IsItemHovered();
            const bool dbl = clicked && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
            if (clicked)
            {
                g_ui.open_selected = i;
                selected = i;
            }
            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + rw, p.y + rh),
                              i == selected ? with_a(ui_c().accent, 0.16f)
                                            : (hov ? ui_overlay_u32(0.06f)
                                                   : ui_overlay_u32(0.03f)),
                              8.0f * m.layout_scale);
            if (i == selected)
                dl->AddRect(p, ImVec2(p.x + rw, p.y + rh),
                            with_a(ui_c().accent, 0.42f), 8.0f * m.layout_scale, 0, 1.0f);
            const std::string title = ui_ellipsize(
                g_ui_fonts.medium, 15.0f,
                s.title.empty() ? "Untitled project" : s.title,
                rw - 24.0f * m.layout_scale);
            dl->AddText(g_ui_fonts.medium, 15.0f * m.text_scale,
                        ImVec2(p.x + 12.0f * m.layout_scale, p.y + 6.0f * m.layout_scale),
                        ui_text_u32(), title.c_str());
            std::string meta = project_label_from_summary(s);
            meta += "  \xC2\xB7  " + std::to_string(s.timed_lines) + "/" +
                    std::to_string(s.total_lines) + " timed";
            if (s.updated_at > 0)
                meta += "  \xC2\xB7  " + relative_text(s.updated_at);
            const std::string shown_meta = ui_ellipsize(
                g_ui_fonts.body, 12.0f, meta, rw - 24.0f * m.layout_scale);
            dl->AddText(g_ui_fonts.body, 12.0f * m.text_scale,
                        ImVec2(p.x + 12.0f * m.layout_scale, p.y + 26.0f * m.layout_scale),
                        ui_text_dim_u32(), shown_meta.c_str());
            if (dbl)
            {
                open_project(state, player, s.id);
                g_ui.open_selected = i;
                close = true;
                ImGui::PopID();
                break;
            }
            ImGui::PopID();
            ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
        }
        if (results.empty())
        {
            ImGui::Dummy(ImVec2(1.0f, 20.0f * m.layout_scale));
            ImGui::TextColored(
                ui_c().text_muted, "%s",
                jokes::pick("studio|open_no_match|" + g_ui.open_search + "|" +
                                std::to_string(ui_page_epoch()),
                            "studio", jokes::kStudioLines)
                    .c_str());
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
    studio_modal_footer("Enter opens the selected project", "Cancel", "Open",
                        false, !results.empty(), true, false, cancel, open_clicked);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (open_clicked && !results.empty())
    {
        selected = std::clamp(g_ui.open_selected, 0, (int)results.size() - 1);
        open_project(state, player, results[(std::size_t)selected].id);
    }
}

void modal_relink(AppState &state, MpvPlayer &player)
{
    const UiMetrics &m = ui_m();
    bool close = false;
    SongProject p;
    const bool loaded = load_song_project(g_ui.relink_id, p);
    studio_begin_modal("##studio_modal_relink", "Relink beat",
                       loaded ? p.title.c_str() : "Choose a replacement beat",
                       UiIcon::CloudUp, 660.0f, 620.0f, false, close);
    bool confirm = false;
    bool cancel = false;
    {
        ImGui::BeginChild("##relink_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        ImGui::TextColored(ui_c().text_muted,
                           "Pick a local audio file or YouTube Music track to replace the missing beat. "
                           "Your lyrics, sections and timing are kept.");
        ImGui::Dummy(ImVec2(1.0f, 6.0f * m.layout_scale));
        const float picker_h = std::max(140.0f, ImGui::GetContentRegionAvail().y);
        draw_beat_picker(state, g_ui.relink_tab, g_ui.relink_track, g_ui.relink_has_pick,
                         g_ui.relink_pick_yt, g_ui.relink_path, g_ui.beat_search,
                         picker_h, false, false, close);
        ImGui::EndChild();
    }
    studio_modal_footer("The original source audio is never deleted", "Cancel", "Relink",
                        false, g_ui.relink_has_pick, true, false, cancel, confirm);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (confirm && g_ui.relink_has_pick)
    {
        if (state.studio_project_loaded && state.studio_project.id == g_ui.relink_id)
        {
            push_undo(state);
            apply_project_beat(state, state.studio_project, g_ui.relink_track,
                               g_ui.relink_pick_yt,
                               g_ui.relink_pick_yt ? std::string() : g_ui.relink_track.url);
            save_now(state);
        }
        else if (load_song_project(g_ui.relink_id, p))
        {
            project_apply_beat(p, g_ui.relink_track, g_ui.relink_pick_yt,
                               g_ui.relink_pick_yt ? std::string() : g_ui.relink_track.url);
            p.beat_title = g_ui.relink_track.title;
            p.beat_artist = g_ui.relink_track.artist;
            p.thumbnail = g_ui.relink_track.thumbnail_url;
            p.duration_sec = (double)g_ui.relink_track.duration_sec;
            project_touch_updated(p);
            project_normalize(p);
            save_song_project(p);
        }
        g_ui.modal.close_top();
    }
}

void modal_rename(AppState &state)
{
    bool close = false;
    studio_begin_modal("##studio_modal_rename", "Rename project", nullptr,
                       UiIcon::Pencil, 480.0f, 300.0f, false, close);
    bool confirm = false;
    bool cancel = false;
    {
        ImGui::BeginChild("##rename_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        studio_field_label("PROJECT TITLE");
        if (g_modal_style.appearing)
            ImGui::SetKeyboardFocusHere();
        bool enter = false;
        if (studio_input("##rename_input", "Project title", g_ui.rename_text,
                         g_modal_style.body_w, ImGuiInputTextFlags_EnterReturnsTrue))
            enter = true;
        // Note: EnterReturnsTrue returns true on Enter; handle below.
        if (enter)
            confirm = true;
        ImGui::EndChild();
    }
    studio_modal_footer("Enter confirms", "Cancel", "Rename", false,
                        !trim_copy(g_ui.rename_text).empty(), true, false, cancel, confirm);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (confirm && !trim_copy(g_ui.rename_text).empty())
    {
        const std::string title = trim_copy(g_ui.rename_text);
        rename_song_project(g_ui.rename_id, title);
        if (state.studio_project_loaded && state.studio_project.id == g_ui.rename_id)
        {
            state.studio_project.title = title;
            mark_dirty(state);
        }
        g_ui.modal.close_top();
    }
}

void modal_delete(AppState &state, MpvPlayer &player)
{
    const UiMetrics &m = ui_m();
    bool close = false;
    studio_begin_modal("##studio_modal_delete", "Delete project",
                       "This removes the Studio project record",
                       UiIcon::Trash, 520.0f, 320.0f, false, close);
    bool confirm = false;
    bool cancel = false;
    {
        ImGui::BeginChild("##delete_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
        ImGui::PushTextWrapPos(g_modal_style.body_w - 4.0f * m.layout_scale);
        ImGui::TextWrapped("Delete \"%s\"?",
                           g_ui.delete_title.empty() ? "Untitled project" : g_ui.delete_title.c_str());
        ImGui::Dummy(ImVec2(1.0f, 8.0f * m.layout_scale));
        ImGui::TextColored(ui_c().text_dim,
                           "Lyrics, sections, timing and project settings will be removed. "
                           "The original source audio and cached beat files are kept on disk.");
        ImGui::PopTextWrapPos();
        ImGui::PopStyleColor();
        ImGui::Dummy(ImVec2(1.0f, 10.0f * m.layout_scale));
        ImGui::TextColored(ui_c().text_muted,
                           "Cancel has focus by default; Esc also cancels.");
        ImGui::EndChild();
    }
    studio_modal_footer("Source audio is never deleted", "Cancel", "Delete",
                        true, true, false, true, cancel, confirm);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (confirm)
    {
        const std::string id = g_ui.delete_id;
        if (state.studio_project_loaded && state.studio_project.id == id)
            close_project(state, player);
        delete_song_project(id);
        g_ui.modal.close_all();
    }
}

void modal_export(AppState &state)
{
    const UiMetrics &m = ui_m();
    bool close = false;
    studio_begin_modal("##studio_modal_export", "Export / Save As",
                       "LRC, plain text or a portable Studio project",
                       UiIcon::CloudUp, 620.0f, 650.0f, true, close);
    bool save_clicked = false;
    bool cancel = false;
    static const char *formats[3] = {"LRC (.lrc)", "TXT (.txt)", "Project (.studio.json)"};
    std::string preview_content;
    {
        ImGui::BeginChild("##export_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        studio_field_label("FORMAT");
        const int prev_fmt = g_ui.export_format;
        studio_segmented("##export_fmt", formats, 3, g_ui.export_format,
                         g_modal_style.body_w, 30.0f * m.layout_scale);
        if (prev_fmt != g_ui.export_format)
        {
            const char *ext = g_ui.export_format == 0 ? ".lrc"
                              : (g_ui.export_format == 1 ? ".txt" : ".studio.json");
            std::filesystem::path pp(g_ui.export_path);
            pp.replace_extension(ext);
            g_ui.export_path = preferred_path(pp.string());
            g_ui.export_status.clear();
        }
        ImGui::Dummy(ImVec2(1.0f, 5.0f * m.layout_scale));
        studio_field_label("SAVE TO");
        const float browse_w = 30.0f * m.layout_scale;
        const float path_w = std::max(120.0f,
                                      g_modal_style.body_w - browse_w - 8.0f * m.layout_scale);
        studio_input("##export_path", "Output file path", g_ui.export_path, path_w);
        ImGui::SameLine(0.0f, 8.0f * m.layout_scale);
        if (studio_icon_btn("export_browse", UiIcon::Folder, browse_w, false,
                            "Browse for save location..."))
        {
            const std::string picked =
                pick_export_save_path(preferred_path(g_ui.export_path));
            if (!picked.empty())
                g_ui.export_path = preferred_path(picked);
        }
        if (g_ui.export_format == 1)
        {
            ImGui::Dummy(ImVec2(1.0f, 4.0f * m.layout_scale));
            studio_toggle("export_headers", "Include section headers in TXT", g_ui.export_headers);
        }
        ImGui::Dummy(ImVec2(1.0f, 6.0f * m.layout_scale));
        const SongProject &p = state.studio_project;
        int timed = 0, total = 0;
        for (const LyricLine &l : p.lyrics)
        {
            if (studio_text_is_section_header(l.text))
                continue;
            ++total;
            if (l.start_sec >= 0.0)
                ++timed;
        }
        ImGui::TextColored(ui_c().text_dim,
                           "%d lines (%d timed)  \xC2\xB7  %d sections",
                           total, timed, (int)p.cues.size());
        ImGui::Dummy(ImVec2(1.0f, 3.0f * m.layout_scale));
        ImGui::PushTextWrapPos(g_modal_style.body_w);
        if (g_ui.export_format == 0)
            ImGui::TextColored(ui_c().text_muted,
                               "LRC keeps each line's start time with centisecond resolution. "
                               "Untimed lines and section headers are omitted.");
        else if (g_ui.export_format == 1)
            ImGui::TextColored(ui_c().text_muted,
                               "Plain text keeps line order; optionally include section headers.");
        else
            ImGui::TextColored(ui_c().text_muted,
                               "Portable schema v2 project JSON including beat provenance, lyrics, "
                               "sections, scratchpad and timing settings.");
        ImGui::PopTextWrapPos();
        if (!g_ui.export_status.empty())
        {
            ImGui::Dummy(ImVec2(1.0f, 6.0f * m.layout_scale));
            const bool ok = g_ui.export_status.rfind("Saved", 0) == 0 ||
                            g_ui.export_status.rfind("Copied", 0) == 0;
            ImGui::TextColored(ok ? ui_c().accent_text
                                  : ImVec4(0.95f, 0.48f, 0.44f, 1.0f),
                               "%s", g_ui.export_status.c_str());
        }

        preview_content = studio_export_content(
            p, g_ui.export_format, g_ui.export_headers);
        ImGui::Dummy(ImVec2(1.0f, 7.0f * m.layout_scale));
        const float copy_w = 58.0f * m.layout_scale;
        const ImVec2 prow = ImGui::GetCursorScreenPos();
        ImGui::GetWindowDrawList()->AddText(
            g_ui_fonts.medium, 11.0f * m.text_scale,
            ImVec2(prow.x, prow.y + 5.0f * m.layout_scale),
            ui_text_muted_u32(), "PREVIEW");
        ImGui::Dummy(ImVec2(std::max(1.0f, g_modal_style.body_w - copy_w -
                                               6.0f * m.layout_scale),
                            24.0f * m.layout_scale));
        ImGui::SameLine(0.0f, 6.0f * m.layout_scale);
        if (studio_text_button("export_copy_preview", "Copy", 24.0f * m.layout_scale,
                               false, false, false, copy_w))
        {
            ImGui::SetClipboardText(preview_content.c_str());
            g_ui.export_status = "Copied preview to clipboard";
        }
        const float prev_h = 132.0f * m.layout_scale;
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##export_preview_box", ImVec2(g_modal_style.body_w, prev_h),
                          ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse);
        {
            ImDrawList *pdl = ImGui::GetWindowDrawList();
            const ImVec2 pp0 = ImGui::GetWindowPos();
            const ImVec2 pp1(pp0.x + g_modal_style.body_w, pp0.y + prev_h);
            pdl->AddRectFilled(pp0, pp1, with_a(studio_editor_surface(), 1.0f),
                               8.0f * m.layout_scale);
            pdl->AddRect(pp0, pp1, with_a(studio_border(), 1.0f),
                         8.0f * m.layout_scale, 0, 1.0f);
            pdl->PushClipRect(pp0, pp1, true);
            float py = pp0.y + 8.0f * m.layout_scale;
            const float fs = 11.0f * m.text_scale;
            const float line_h = 15.0f * m.layout_scale;
            std::size_t start = 0;
            int shown = 0;
            while (start <= preview_content.size() && shown < 8)
            {
                const std::size_t nl = preview_content.find('\n', start);
                const std::size_t end = nl == std::string::npos
                                            ? preview_content.size()
                                            : nl;
                std::string ln = preview_content.substr(start, end - start);
                // Strip trailing CR for Windows-style text.
                if (!ln.empty() && ln.back() == '\r')
                    ln.pop_back();
                if (ln.empty() && nl == std::string::npos && start == preview_content.size())
                    break;
                const std::string shown_ln = ui_ellipsize(
                    g_ui_fonts.body, 11.0f, ln,
                    std::max(20.0f, g_modal_style.body_w - 20.0f * m.layout_scale));
                pdl->AddText(g_ui_fonts.body, fs,
                             ImVec2(pp0.x + 10.0f * m.layout_scale, py),
                             ui_text_dim_u32(), shown_ln.c_str());
                py += line_h;
                ++shown;
                if (nl == std::string::npos)
                    break;
                start = nl + 1;
            }
            pdl->PopClipRect();
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();
        ImGui::EndChild();
    }
    studio_modal_footer("Atomic save via .tmp", "Close", "Save",
                        false, !trim_copy(g_ui.export_path).empty(), true, false, cancel,
                        save_clicked);
    studio_end_modal();
    if (cancel || close)
        g_ui.modal.close_top();
    if (save_clicked)
    {
        const SongProject &p = state.studio_project;
        const std::string content = studio_export_content(
            p, g_ui.export_format, g_ui.export_headers);
        const std::string path = preferred_path(trim_copy(g_ui.export_path));
        g_ui.export_path = path;
        if (path.empty())
            g_ui.export_status = "Enter a file path first.";
        else if (atomic_write_file(path, content))
            g_ui.export_status = "Saved to " + path;
        else
            g_ui.export_status = "Could not save to " + path;
    }
}

void modal_shortcuts()
{
    const UiMetrics &m = ui_m();
    bool close = false;
    studio_begin_modal("##studio_modal_shortcuts", "Studio shortcuts",
                       "Keyboard-first songwriting and timing",
                       UiIcon::Info, 680.0f, 650.0f, true, close);
    bool done = false;
    bool cancel = false;
    {
        ImGui::BeginChild("##shortcuts_body", ImVec2(g_modal_style.body_w, g_modal_style.body_h),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoBackground);
        static const char *rows[][2] = {
            {"Space", "Play / pause"},
            {"Left / Right", "Seek -2 s / +2 s"},
            {"Shift+Left / Shift+Right", "Seek -5 s / +5 s"},
            {"Up / Down", "Previous / next section"},
            {"Home", "Seek to start"},
            {"Enter", "Restart current section (with pre-roll)"},
            {"T", "Tap-stamp selected/next line start"},
            {"Shift+T", "Stamp selected line end"},
            {"1 / 2 / 3", "Write / Time / Preview mode"},
            {"Ctrl+Z", "Undo"},
            {"Ctrl+Shift+Z / Ctrl+Y", "Redo"},
            {"Ctrl+S", "Save now"},
            {"Ctrl+N", "New project"},
            {"Ctrl+O", "Open project"},
            {"Ctrl+E", "Export / Save As"},
            {"L", "Loop current section"},
            {"F", "Toggle waveform follow"},
            {"+ / -", "Zoom waveform in / out"},
            {"0", "Reset zoom"},
            {"Esc", "Close modal / cancel current dialog"},
            {"? or F1", "Show this shortcut sheet"},
        };
        const float col_key = 190.0f * m.layout_scale;
        for (const auto &row : rows)
        {
            const float y = ImGui::GetCursorScreenPos().y;
            const float rh = 26.0f * m.layout_scale;
            const ImVec2 p = ImGui::GetCursorScreenPos();
            const float rw = std::max(60.0f, ImGui::GetContentRegionAvail().x);
            ImDrawList *dl = ImGui::GetWindowDrawList();
            dl->AddRectFilled(p, ImVec2(p.x + rw, p.y + rh), ui_overlay_u32(0.025f),
                              6.0f * m.layout_scale);
            const ImVec2 kts = g_ui_fonts.medium->CalcTextSizeA(
                13.0f * m.text_scale, FLT_MAX, 0.0f, row[0]);
            dl->AddRectFilled(ImVec2(p.x + 6.0f * m.layout_scale,
                                     p.y + (rh - kts.y - 6.0f * m.layout_scale) * 0.5f),
                              ImVec2(p.x + 6.0f * m.layout_scale + kts.x + 14.0f * m.layout_scale,
                                     p.y + (rh + kts.y + 6.0f * m.layout_scale) * 0.5f),
                              ui_overlay_u32(0.08f), 5.0f * m.layout_scale);
            dl->AddText(g_ui_fonts.medium, 13.0f * m.text_scale,
                        ImVec2(p.x + 13.0f * m.layout_scale,
                               p.y + (rh - kts.y) * 0.5f),
                        ui_text_u32(), row[0]);
            dl->AddText(g_ui_fonts.body, 13.0f * m.text_scale,
                        ImVec2(p.x + col_key, p.y + (rh - 13.0f * m.text_scale * 1.2f) * 0.5f),
                        ui_text_dim_u32(), row[1]);
            ImGui::Dummy(ImVec2(rw, rh));
            ImGui::Dummy(ImVec2(1.0f, 3.0f * m.layout_scale));
            (void)y;
        }
        ImGui::EndChild();
    }
    studio_modal_footer("Studio modal owns the keyboard while open", "Close", "Done",
                        false, true, true, false, cancel, done);
    studio_end_modal();
    if (cancel || done || close)
        g_ui.modal.close_top();
}

void draw_studio_modals(AppState &state, MpvPlayer &player)
{
    if (!g_ui.modal.any())
        return;
    switch (g_ui.modal.top())
    {
    case StudioModalKind::NewProject: modal_new_project(state, player); break;
    case StudioModalKind::OpenProject: modal_open_project(state, player); break;
    case StudioModalKind::RelinkBeat: modal_relink(state, player); break;
    case StudioModalKind::RenameProject: modal_rename(state); break;
    case StudioModalKind::DeleteProject: modal_delete(state, player); break;
    case StudioModalKind::Export: modal_export(state); break;
    case StudioModalKind::Shortcuts: modal_shortcuts(); break;
    default: g_ui.modal.close_top(); break;
    }
}

// ----------------------------------------------------------------------
// Studio keyboard shortcuts (active only when no modal or text field owns
// the keyboard).
// ----------------------------------------------------------------------
void handle_studio_hotkeys(AppState &state, MpvPlayer &player)
{
    if (g_ui.modal.any())
        return;
    ImGuiIO &io = ImGui::GetIO();
    if (io.WantTextInput)
        return;
    if (ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        return;

    auto ctrl = [&]() { return io.KeyCtrl; };
    auto shift = [&]() { return io.KeyShift; };
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_S, false))
    {
        save_now(state);
        return;
    }
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_Z, false))
    {
        if (shift())
            redo_project(state);
        else
            undo_project(state);
        return;
    }
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_Y, false))
    {
        redo_project(state);
        return;
    }
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_N, false))
    {
        open_new_modal(state);
        return;
    }
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_O, false))
    {
        open_open_modal(state, false);
        return;
    }
    if (ctrl() && ImGui::IsKeyPressed(ImGuiKey_E, false))
    {
        open_export_modal(state);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F1, false) ||
        (ImGui::IsKeyPressed(ImGuiKey_Slash, false) && shift()))
    {
        open_shortcuts_modal();
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_1, false))
        set_studio_mode(state, 0);
    else if (ImGui::IsKeyPressed(ImGuiKey_2, false))
        set_studio_mode(state, 1);
    else if (ImGui::IsKeyPressed(ImGuiKey_3, false))
        set_studio_mode(state, 2);

    if (ImGui::IsKeyPressed(ImGuiKey_Space, false))
    {
        transport_toggle_play(state, player);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow, false))
    {
        shortcut_seek(state, player, shift() ? -5.0 : -2.0);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow, false))
    {
        shortcut_seek(state, player, shift() ? 5.0 : 2.0);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_UpArrow, false))
    {
        jump_section(state, player, -1);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_DownArrow, false))
    {
        jump_section(state, player, 1);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Home, false))
    {
        studio_seek(state, player, 0.0);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false))
    {
        transport_restart_section(state, player);
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_T, false))
    {
        if (shift())
        {
            int idx = g_ui.selected_line >= 0
                          ? g_ui.selected_line
                          : active_line_index(state.studio_project, g_ui.playhead);
            if (idx >= 0)
                stamp_line(state, idx, true);
        }
        else
        {
            int idx = target_line_index(state.studio_project, g_ui.playhead,
                                        g_ui.tap_sync || g_ui.mode == 1);
            if (idx >= 0)
                stamp_line(state, idx, false);
        }
        return;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_L, false))
        toggle_loop_section(state, player);
    if (ImGui::IsKeyPressed(ImGuiKey_F, false))
    {
        g_ui.following = !g_ui.following;
        if (g_ui.following)
            g_ui.view_time = g_ui.playhead;
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Equal, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadAdd, false))
    {
        g_ui.zoom = std::clamp(g_ui.zoom * 1.25f, 6.0f, 4000.0f);
        mark_wave_activity();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Minus, false) ||
        ImGui::IsKeyPressed(ImGuiKey_KeypadSubtract, false))
    {
        g_ui.zoom = std::clamp(g_ui.zoom * 0.8f, 6.0f, 4000.0f);
        mark_wave_activity();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_0, false) ||
        ImGui::IsKeyPressed(ImGuiKey_Keypad0, false))
    {
        g_ui.zoom = 90.0f;
        mark_wave_activity();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        // Esc with no open dialog returns to the Projects home.
        close_project(state, player);
    }
}

} // namespace

bool studio_modal_is_open()
{
    return studio_modal_is_open_impl();
}

bool studio_ui_waveform_settling()
{
    return g_ui.wave_settle_until > ImGui::GetTime();
}

void draw_studio_panel(AppState &state, MpvPlayer &player)
{
    ui_push_regular(16.0f);
    if (!g_ui.migrated)
    {
        g_ui.migrated = true;
        migrate_legacy_projects();
        load_project_index(false);
    }
    ensure_local_tracks_loaded(state);

    // Restore the most recently opened project once per session only when
    // there is no explicit Home state request. The Projects home stays the
    // landing surface so project management is always one click away.
    static bool s_restore_done = false;
    if (!s_restore_done)
    {
        s_restore_done = true;
        if (!state.studio_project_loaded)
        {
            SongProject p;
            if (load_latest_song_project(p))
            {
                state.studio_project = std::move(p);
                state.studio_project_loaded = true;
                state.studio_project_dirty = false;
                state.studio_undo.clear();
                g_ui.redo.clear();
                g_ui.zoom = state.studio_project.zoom > 1.0f ? state.studio_project.zoom : 90.0f;
                g_ui.following = state.studio_project.following;
                g_ui.write_project_id = state.studio_project.id;
                refresh_write_text(state);
                g_ui.sync_write_text = false;
                state.studio_beat = track_from_project(state.studio_project);
                g_ui.playhead_beat = state.studio_beat.id;
                reset_playhead_interpolation();
                g_ui.wave_cache_key.clear();
                g_ui.preview_key.clear();
                g_ui.preview_transitions.clear();
                ++g_ui.preview_gen;
                ++g_ui.preview_epoch;
                request_analysis(state);
            }
        }
    }

    if (state.studio_project_loaded)
    {
        update_playhead(state, player);
        state.studio_project.zoom = g_ui.zoom;
        state.studio_project.following = g_ui.following;
        ensure_write_sync(state);
        save_if_due(state);
        handle_studio_hotkeys(state, player);
        apply_loop_if_needed(state, player);
        if (state.studio_project_dirty)
            ui_anim_request();
    }

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float width = std::max(320.0f * ui_m().layout_scale, avail.x);
    const float height = std::max(240.0f, avail.y);

    if (!state.studio_project_loaded)
    {
        draw_project_home(state, player, width, height);
    }
    else
    {
        const UiMetrics &m = ui_m();
        const float top_h = 46.0f * m.layout_scale;
        const float dock_h = 186.0f * m.layout_scale;
        const float gap = 8.0f * m.layout_scale;
        draw_studio_topbar(state, player, width);
        ImGui::Dummy(ImVec2(1.0f, gap));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##studio_dock", ImVec2(width, dock_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse);
        {
            draw_transport_strip(state, player);
            const float wave_h = std::max(90.0f * m.layout_scale,
                                          dock_h - 30.0f * m.layout_scale -
                                              6.0f * m.layout_scale);
            ImGui::Dummy(ImVec2(1.0f, 5.0f * m.layout_scale));
            draw_dock_waveform(state, player, wave_h, width);
        }
        ImGui::EndChild();
        ImGui::PopStyleVar();

        ImGui::Dummy(ImVec2(1.0f, gap));
        const float mode_h = std::max(160.0f * m.layout_scale,
                                      height - top_h - dock_h - gap * 3.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##studio_mode", ImVec2(width, mode_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                              ImGuiWindowFlags_NoScrollWithMouse);
        if (g_ui.mode == 0)
            draw_write_mode(state, player, width, mode_h);
        else if (g_ui.mode == 1)
            draw_time_mode(state, player, width, mode_h);
        else
            draw_preview_mode(state, player, width, mode_h);
        ImGui::EndChild();
        ImGui::PopStyleVar();
    }

    draw_studio_modals(state, player);
    ImGui::PopFont();
}
