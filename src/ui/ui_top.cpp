#include "ui.h"
#include "tunables.h"
#include "imgui_internal.h"
#include "ui_backdrop.h"
#include "ui_components.h"
#include "ui_icons.h"
#include "ui_kbd.h"
#include "ui_layout.h"
#include "ui_notify.h"
#include "ui_region_cache.h"
#include "ui_shell_cache.h"
#include "ui_theme.h"
#include "ytdlp.h"
#include "library.h"
#include "tasks.h"
#include "texture.h"
#include "paths.h"
#include "writeback.h"

#include <GL/gl.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <thread>

static void on_search_edit(AppState &s, bool commit = false);
static void enter_home_for_global_search(AppState &s);

// Which buffer the search fields edit. With "Search only on Enter" this is a
// draft that is copied into search_buffer (the displayed query) on commit.
static char *search_edit_buffer(AppState &s)
{
    return s.settings.search_on_enter ? s.search_draft : s.search_buffer;
}

static double s_last_edit_time = 0.0;
static bool s_pending_search = false;
static bool s_pending_commit = false;

static void reset_search_context(AppState &s)
{
    s.search_buffer[0] = '\0';
    s.search_draft[0] = '\0';
    s.local_search_active = false;
    s.local_search_results.clear();
    s.search_dirty = false;
    s.queued_search.clear();
    s.artist_search_active = false;
    s.artist_search_dirty = false;
    s.artist_search_loading = false;
    s.queued_artist_search.clear();
    s.artist_search_buffer[0] = '\0';
    std::atomic_store(&s.artist_search_results,
                      std::make_shared<const std::vector<ArtistSummary>>());
    s.podcast_search_buffer[0] = '\0';
    s.focus_podcast_search_requested = false;
    {
        std::lock_guard<std::recursive_mutex> lock(s.podcast_mutex);
        s.podcast_search_loading = false;
        s.podcast_search_dirty = false;
        ++s.podcast_search_id;
        std::atomic_store(&s.podcast_search_results,
                          std::make_shared<const std::vector<PodcastShow>>());
    }
    s.search_promote_id.store(-1);
    s.search_prefetch_id.store(-1);
    s.queued_search_prefetch = false;
    std::atomic_store(&s.search_prefetch_results,
                      std::make_shared<const std::vector<Track>>());
    std::atomic_store(&s.search_prefetch_album_results,
                      std::make_shared<const std::vector<AlbumSummary>>());
    std::atomic_store(&s.search_prefetch_artist_results,
                      std::make_shared<const std::vector<ArtistSummary>>());
    std::atomic_store(&s.search_prefetch_top, std::make_shared<const TopResult>());
    ++s.search_id;
}

void ui_reset_search(AppState &s)
{
    reset_search_context(s);
    ui_bump_page_epoch();
    s.search_loading = false;
    std::atomic_store(&s.search_album_results,
                      std::make_shared<const std::vector<AlbumSummary>>());
    std::atomic_store(&s.search_artist_results,
                      std::make_shared<const std::vector<ArtistSummary>>());
}

void ui_set_search(AppState &s, const std::string &query)
{
    std::snprintf(s.search_buffer, sizeof(s.search_buffer), "%s", query.c_str());
    std::snprintf(s.search_draft, sizeof(s.search_draft), "%s", query.c_str());
    on_search_edit(s, true);
    if (!query.empty() && s.current_tab != Tab::Home)
        enter_home_for_global_search(s);
    // Recent searches and suggestion picks are explicit commits: run now.
    s_last_edit_time = 0.0;
    s_pending_search = true;
}

static void activate_tab(AppState &s, Tab tab, bool keep_search = false)
{
    if (tab == Tab::Queue && s.current_tab != Tab::Queue)
        s.pre_queue_tab = s.current_tab;
    if (!keep_search)
        reset_search_context(s);
    s.selected_track_ids.clear();
    s.selection_context.clear();
    s.selection_anchor.clear();
    s.current_tab = tab;

    switch (tab)
    {
    case Tab::Home:
        s.current_playlist_source = PlaylistSource::HOME;
        break;
    case Tab::Downloads:
        s.current_playlist_source = PlaylistSource::DOWNLOADS;
        if (!s.downloaded_loaded)
            load_downloaded_tracks(s);
        break;
    case Tab::Radio:
        s.current_playlist_source = PlaylistSource::RADIO;
        break;
    case Tab::Podcasts:
        s.current_playlist_source = PlaylistSource::PODCAST;
        load_podcast_library(s);
        break;
    case Tab::Liked:
        s.current_playlist_source = PlaylistSource::LIKED;
        break;
    case Tab::Playlists:
        s.playlists.clear();
        for (const auto &name : get_playlist_names())
        {
            Playlist pl;
            pl.name = name;
            pl.tracks = load_playlist_tracks(name);
            s.playlists.push_back(pl);
        }
        if (s.selected_playlist_index >= (int)s.playlists.size())
            s.selected_playlist_index = -1;
        if (s.selected_playlist_index >= 0)
            s.current_playlist_source = PlaylistSource::PLAYLIST;
        break;
    case Tab::History:
        s.current_playlist_source = PlaylistSource::HISTORY;
        // Freeze what the tab shows for this visit: playing a row moves it
        // to the front of the live history, which would otherwise reshuffle
        // the list under the user's cursor.
        s.history_view = std::make_shared<const std::vector<Track>>(s.playback_history);
        break;
    case Tab::Stats:
        s.current_playlist_source = PlaylistSource::STATS;
        s.stats_dirty = true;
        s.stats_refresh_requested = true;
        break;
    case Tab::Studio:
        s.current_playlist_source = PlaylistSource::STUDIO;
        break;
    case Tab::Queue:
        break;
    default:
        break;
    }
    ui_history_navigate_current(s);
}

// The top-bar search is global. Switching away from another tab preserves the
// query/draft/prefetch state; per-page local searches are separate fields.
static void enter_home_for_global_search(AppState &s)
{
    if (s.current_tab == Tab::Home)
        return;
    // Keep the global query/draft/prefetch generation, but drop page-local
    // search state from the tab we are leaving.
    s.local_search_active = false;
    s.local_search_results.clear();
    s.artist_search_active = false;
    s.artist_search_loading = false;
    s.artist_search_dirty = false;
    s.artist_search_buffer[0] = '\0';
    std::atomic_store(&s.artist_search_results,
                      std::make_shared<const std::vector<ArtistSummary>>());
    s.podcast_search_buffer[0] = '\0';
    s.focus_podcast_search_requested = false;
    {
        std::lock_guard<std::recursive_mutex> lock(s.podcast_mutex);
        s.podcast_search_loading = false;
        s.podcast_search_dirty = false;
        ++s.podcast_search_id;
        std::atomic_store(&s.podcast_search_results,
                          std::make_shared<const std::vector<PodcastShow>>());
    }
    activate_tab(s, Tab::Home, true);
}

// Public entry point for keyboard navigation (Ctrl+1..9 and similar).
void ui_activate_tab(AppState &state, Tab tab)
{
    activate_tab(state, tab);
    ui_kbd::request_default_focus();
}

static float mixf(float a, float b, float t)
{
    return a + (b - a) * t;
}

static float sidebar_text_alpha(float sidebar_t)
{
    return std::clamp((sidebar_t - 0.35f) / 0.45f, 0.0f, 1.0f);
}

static float sidebar_divider_alpha(float sidebar_t)
{
    return std::clamp((0.35f - sidebar_t) / 0.35f, 0.0f, 1.0f);
}

static float sidebar_playlist_factor(float sidebar_t)
{
    return std::clamp((sidebar_t - 0.15f) / 0.70f, 0.0f, 1.0f);
}

static float sidebar_nav_h(const UiMetrics &m, float sidebar_t)
{
    const float label_h = g_ui_fonts.medium
                              ? g_ui_fonts.medium->CalcTextSizeA(20.0f * m.text_scale,
                                                                 FLT_MAX, 0.0f, "Ag")
                                    .y
                              : 0.0f;
    const float expanded = std::max({m.control_h, m.row_art * 0.82f,
                                     label_h + m.space_2 * 1.5f});
    const float rail = std::max(36.0f * m.layout_scale,
                                24.0f * m.layout_scale + m.space_2 * 1.5f);
    return mixf(rail, expanded, sidebar_t);
}

static void nav_item(AppState &state, Tab tab, UiIcon icon, const char *label,
                     float sidebar_t, float sidebar_x, bool active_override = false,
                     bool active_value = false)
{
    const UiMetrics &m = ui_m();
    const AppLayout l = ui_compute_layout(state, ImGui::GetIO());
    const bool active = active_override ? active_value : state.current_tab == tab;
    const float h = sidebar_nav_h(m, sidebar_t);
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float text_alpha = sidebar_text_alpha(sidebar_t);
    ImGui::InvisibleButton(label, ImVec2(w, h));
    const ui_kbd::ItemResult kb = ui_kbd::item(m.radius_sm);
    const bool hovered = ImGui::IsItemHovered() || kb.focused;
    if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (ImGui::IsItemClicked() || kb.activated)
    {
        activate_tab(state, tab);
        // Keyboard users expect to land in the page they just opened.
        ui_kbd::request_default_focus();
    }

    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (active)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h), ui_accent_u32(0.13f),
                          m.radius_sm);
    else if (hovered)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h),
                          ui_overlay_u32(kb.focused ? 0.09f : 0.055f), m.radius_sm);

    const float icon_size = std::min(22.0f * m.layout_scale,
                                     std::max(20.0f * m.layout_scale, h * 0.56f));
    const float collapsed_cx = sidebar_x + l.sidebar_rail_w * 0.5f;
    const float expanded_cx = pos.x + m.space_3 + icon_size * 0.5f;
    const float icon_x = mixf(collapsed_cx, expanded_cx, sidebar_t);
    const ImU32 col = active ? ui_accent_text_u32()
                             : (hovered ? ui_text_u32() : ui_text_dim_u32());
    const ImU32 icon_col =
        active ? ui_accent_text_u32()
               : ui_with_alpha(ui_text_u32(), hovered ? 0.92f : 0.75f);
    ui_draw_icon(dl, icon, ImVec2(icon_x, pos.y + h * 0.5f), icon_size, icon_col, 1.65f);

    if (text_alpha > 0.01f)
    {
        const float slide = -6.0f * m.layout_scale * (1.0f - text_alpha);
        const float tx = pos.x + m.space_3 + icon_size + m.space_3 + slide;
        const float tw = std::max(0.0f, pos.x + w - tx - m.space_2);
        if (tw > 8.0f)
        {
            const float fs = 20.0f * m.text_scale;
            std::string txt = ui_ellipsize(g_ui_fonts.medium, 20.0f, label, tw);
            ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt.c_str());
            dl->AddText(g_ui_fonts.medium, fs, ImVec2(tx, pos.y + (h - ts.y) * 0.5f),
                        ui_with_alpha(col, text_alpha), txt.c_str());
        }
    }
    if (hovered && sidebar_t < 0.25f)
        ImGui::SetTooltip("%s", label);
}

static std::string trim_local(std::string s)
{
    size_t a = 0, b = s.size();
    while (a < b && (unsigned char)s[a] <= ' ')
        ++a;
    while (b > a && (unsigned char)s[b - 1] <= ' ')
        --b;
    return s.substr(a, b - a);
}

static void create_local_playlist_from_sidebar(AppState &state, const std::string &raw)
{
    const std::string name = trim_local(raw);
    if (name.empty())
        return;
    const auto names = get_playlist_names();
    if (std::find(names.begin(), names.end(), name) != names.end())
        return;
    Playlist pl;
    pl.name = name;
    state.playlists.push_back(pl);
    save_playlist(name, {});
    wb_sync_playlist(name, {});
    state.selected_playlist_index = (int)state.playlists.size() - 1;
    state.playlists_youtube_id.clear();
    state.current_playlist_source = PlaylistSource::PLAYLIST;
    state.selected_track_ids.clear();
    state.selection_context.clear();
    state.selection_anchor.clear();
    reset_search_context(state);
    if (state.current_tab != Tab::Playlists)
        ui_activate_tab(state, Tab::Playlists);
    else
    {
        ui_history_navigate_current(state);
        state.repaint_requested = true;
    }
}

static bool sidebar_playlist_header_action(const char *id, UiIcon icon, ImVec2 pos,
                                           float size, float alpha, const char *tooltip)
{
    if (alpha <= 0.01f)
        return false;
    ImGui::SetCursorScreenPos(pos);
    ImGui::PushID(id);
    ImGui::InvisibleButton("##header_btn", ImVec2(size, size));
    const ui_kbd::ItemResult kb = ui_kbd::item(size * 0.36f);
    const bool hovered = ImGui::IsItemHovered() || kb.focused;
    const bool clicked = ImGui::IsItemClicked() || kb.activated;
    ImGui::PopID();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 center(pos.x + size * 0.5f, pos.y + size * 0.5f);
    const float radius = size * 0.5f;
    if (hovered)
        dl->AddCircleFilled(center, radius, ui_accent_u32(0.14f * alpha), 20);
    else
        dl->AddCircleFilled(center, radius, ui_overlay_u32(0.045f * alpha), 20);
    ui_draw_icon(dl, icon, center, size * 0.56f,
                 ui_with_alpha(hovered ? ui_accent_text_u32() : ui_text_dim_u32(), alpha),
                 1.7f);
    if (hovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (tooltip && *tooltip)
            ImGui::SetTooltip("%s", tooltip);
    }
    return clicked;
}

static float section_label(const char *label, bool fold_away, float sidebar_t,
                           bool show_separator, float reserve_right = 0.0f,
                           bool collapsible = false, bool collapsed = false,
                           bool *toggle_clicked = nullptr)
{
    const UiMetrics &m = ui_m();
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const float avail_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float text_w = std::max(1.0f, avail_w - std::max(0.0f, reserve_right));
    const float fs = 18.0f * m.text_scale;
    const ImVec2 ts = g_ui_fonts.body->CalcTextSizeA(fs, FLT_MAX, 0.0f, label);
    // Measure a stable line box rather than the label's own glyph extents so
    // "BROWSE" and "LIBRARY" share the same animated slot height.
    const float line_h = g_ui_fonts.body
                             ? g_ui_fonts.body->CalcTextSizeA(fs, FLT_MAX, 0.0f, "Ag").y
                             : ts.y;
    const float expanded_h =
        std::max({18.0f * m.layout_scale, ts.y, line_h});
    const float alpha = fold_away ? sidebar_playlist_factor(sidebar_t)
                                  : sidebar_text_alpha(sidebar_t);
    const float chev_w = collapsible ? 15.0f * m.layout_scale : 0.0f;
    const float label_w = std::max(1.0f, text_w - chev_w);

    bool toggle_hovered = false;
    bool toggle_clicked_now = false;
    auto register_toggle = [&](float slot_h) {
        if (!collapsible || slot_h < 1.0f)
            return;
        ImGui::SetCursorScreenPos(origin);
        ImGui::PushID(label);
        ImGui::InvisibleButton("##section_toggle",
                               ImVec2(std::max(1.0f, text_w), std::max(1.0f, slot_h)));
        toggle_hovered = ImGui::IsItemHovered();
        toggle_clicked_now = ImGui::IsItemClicked();
        ImGui::PopID();
        if (toggle_hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("%s %s", collapsed ? "Expand" : "Collapse", label);
        }
    };
    auto draw_chevron = [&](float slot_h) {
        if (!collapsible || alpha <= 0.01f || slot_h <= 0.5f)
            return;
        ImDrawList *ldl = ImGui::GetWindowDrawList();
        ui_draw_icon(ldl, collapsed ? UiIcon::ChevronRight : UiIcon::ChevronDown,
                     ImVec2(origin.x + chev_w * 0.5f, origin.y + slot_h * 0.5f),
                     12.0f * m.layout_scale,
                     ui_with_alpha(toggle_hovered ? ui_accent_text_u32()
                                                  : ui_text_muted_u32(),
                                   alpha),
                     1.6f);
    };
    const float slot_h = fold_away ? expanded_h * sidebar_playlist_factor(sidebar_t)
                                   : expanded_h;
    register_toggle(slot_h);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float div_alpha = sidebar_divider_alpha(sidebar_t);
    if (!fold_away && show_separator && div_alpha > 0.01f)
    {
        const float cx = origin.x + avail_w * 0.5f;
        const float half = 10.0f * m.layout_scale;
        const float cy = origin.y + slot_h * 0.5f;
        dl->AddLine(ImVec2(cx - half, cy), ImVec2(cx + half, cy),
                    ui_overlay_u32(0.14f * div_alpha), 1.0f);
    }
    if (alpha > 0.01f && slot_h > 0.5f)
    {
        std::string txt = ui_ellipsize(g_ui_fonts.body, 18.0f, label, label_w);
        dl->PushClipRect(origin, ImVec2(origin.x + text_w, origin.y + slot_h), true);
        draw_chevron(slot_h);
        dl->AddText(g_ui_fonts.body, fs,
                    ImVec2(origin.x + chev_w, origin.y + (slot_h - ts.y) * 0.5f),
                    ui_with_alpha(toggle_hovered && collapsible ? ui_text_u32()
                                                               : ui_text_muted_u32(),
                                  alpha),
                    txt.c_str());
        dl->PopClipRect();
    }
    ImGui::SetCursorScreenPos(origin);
    ImGui::Dummy(ImVec2(avail_w, slot_h));
    if (toggle_clicked_now && toggle_clicked)
        *toggle_clicked = true;
    return slot_h;
}

static float sidebar_playlist(AppState &state, Playlist &pl, int index, float sidebar_t)
{
    const UiMetrics &m = ui_m();
    const float factor = sidebar_playlist_factor(sidebar_t);
    if (factor <= 0.01f)
        return 0.0f;
    const float base_h = std::max(m.control_h * 0.88f, 31.0f * m.layout_scale);
    const float h = base_h * factor;
    if (h < 1.0f)
        return 0.0f;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    std::string id = "##pl_" + std::to_string(index);
    ImGui::PushID(index);
    ImGui::InvisibleButton(id.c_str(), ImVec2(w, h),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight);
    const ui_kbd::ItemResult kb = ui_kbd::item(m.radius_sm);
    const bool hovered = ImGui::IsItemHovered() || kb.focused;
    const bool raw_clicked = ImGui::IsItemClicked() || kb.activated;
    const bool synced = playlist_sync_enabled(pl.name);
    const bool show_unsync = synced && factor > 0.5f;
    const float unsync_size = std::max(18.0f * m.layout_scale, h * 0.66f);
    const float unsync_gap = 4.0f * m.layout_scale;
    const ImVec2 unsync_pos(pos.x + w - unsync_size - unsync_gap,
                            pos.y + (h - unsync_size) * 0.5f);
    bool unsync_hovered = false;
    bool unsync_clicked = false;
    if (show_unsync)
    {
        ImGui::SetCursorScreenPos(unsync_pos);
        ImGui::PushID("unsync");
        ImGui::InvisibleButton("##unsync_btn", ImVec2(unsync_size, unsync_size));
        const ui_kbd::ItemResult ub = ui_kbd::item(unsync_size * 0.5f);
        unsync_hovered = ImGui::IsItemHovered() || ub.focused;
        unsync_clicked = ImGui::IsItemClicked() || ub.activated;
        ImGui::PopID();
        if (unsync_hovered)
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            ImGui::SetTooltip("Stop syncing to YouTube");
        }
    }
    const bool clicked = raw_clicked && !unsync_hovered && !unsync_clicked;
    const bool row_hovered = hovered && !unsync_hovered;
    const bool active = state.current_tab == Tab::Playlists &&
                        state.selected_playlist_index == index;
    if (unsync_clicked)
    {
        set_playlist_sync(pl.name, false);
        ui_notify(UiNotifyType::Info, "Stopped syncing",
                  pl.name + " stays local from now on.", 4.5f);
        state.repaint_requested = true;
    }
    else if (clicked)
    {
        ui_invalidate_forward(state);
        state.current_tab = Tab::Playlists;
        state.selected_playlist_index = index;
        state.playlists_youtube_id.clear();
        state.current_playlist_source = PlaylistSource::PLAYLIST;
        state.selected_track_ids.clear();
        state.selection_context.clear();
        state.selection_anchor.clear();
        reset_search_context(state);
        ui_history_navigate_current(state);
        ui_kbd::request_default_focus();
    }
    if (row_hovered && factor > 0.5f && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup("##sidebar_playlist_ctx");
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float rounding = std::min(m.radius_sm, h * 0.5f);
    if (active)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h),
                          ui_with_alpha(ui_accent_u32(0.13f), factor), rounding);
    else if (row_hovered)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h),
                          ui_with_alpha(ui_overlay_u32(kb.focused ? 0.09f : 0.055f),
                                        factor), rounding);
    dl->PushClipRect(pos, ImVec2(pos.x + w, pos.y + h), true);
    const float fs = 18.0f * m.text_scale;
    const float text_pad_l = m.space_3;
    const float text_pad_r =
        show_unsync ? (m.space_2 + unsync_size + unsync_gap) : m.space_2;
    std::string txt =
        ui_ellipsize(g_ui_fonts.medium, 18.0f, pl.name,
                     std::max(1.0f, w - text_pad_l - text_pad_r));
    ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt.c_str());
    const ImU32 col = active ? ui_accent_text_u32()
                             : (row_hovered ? ui_text_u32() : ui_text_dim_u32());
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(pos.x + text_pad_l, pos.y + (h - ts.y) * 0.5f),
                ui_with_alpha(col, factor), txt.c_str());
    if (show_unsync)
    {
        const ImVec2 uc(unsync_pos.x + unsync_size * 0.5f,
                        unsync_pos.y + unsync_size * 0.5f);
        if (unsync_hovered)
            dl->AddCircleFilled(uc, unsync_size * 0.5f,
                                ui_accent_u32(0.16f * factor), 18);
        ui_draw_icon(dl, UiIcon::CloudOff, uc, unsync_size * 0.58f,
                     ui_with_alpha(unsync_hovered ? ui_accent_text_u32()
                                                  : ui_text_muted_u32(),
                                   factor),
                     1.55f);
    }
    dl->PopClipRect();
    if (row_hovered)
        ImGui::SetTooltip("%s", pl.name.c_str());
    ui_playlist_context_menu(state, index, "##sidebar_playlist_ctx");
    ImGui::PopID();
    return h;
}

// YouTube playlists in the sidebar. Selecting one opens the unified Playlists
// tab with that row active in the right pane.
static float sidebar_youtube_playlist(AppState &state, const YouTubePlaylist &pl,
                                      int index, float sidebar_t)
{
    const UiMetrics &m = ui_m();
    const float factor = sidebar_playlist_factor(sidebar_t);
    if (factor <= 0.01f)
        return 0.0f;
    const float base_h = std::max(m.control_h * 0.88f, 31.0f * m.layout_scale);
    const float h = base_h * factor;
    if (h < 1.0f)
        return 0.0f;
    const float w = ImGui::GetContentRegionAvail().x;
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::PushID(600000 + index);
    ImGui::InvisibleButton("##sidebar_yt_playlist", ImVec2(w, h),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight);
    const ui_kbd::ItemResult kb = ui_kbd::item(m.radius_sm);
    const bool hovered = ImGui::IsItemHovered() || kb.focused;
    const bool clicked = ImGui::IsItemClicked() || kb.activated;
    const bool active = state.current_tab == Tab::Playlists &&
                        state.playlists_youtube_id == pl.id;
    if (hovered && factor > 0.5f && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
    {
        state.playlists_youtube_id = pl.id;
        state.selected_playlist_index = -1;
        state.current_playlist_source = PlaylistSource::YOUTUBE_PLAYLIST;
        ImGui::OpenPopup("##sidebar_yt_ctx");
    }
    if (clicked)
    {
        ui_invalidate_forward(state);
        state.current_tab = Tab::Playlists;
        state.playlists_youtube_id = pl.id;
        state.selected_playlist_index = -1;
        state.current_playlist_source = PlaylistSource::YOUTUBE_PLAYLIST;
        state.selected_track_ids.clear();
        state.selection_context.clear();
        state.selection_anchor.clear();
        reset_search_context(state);
        ui_history_navigate_current(state);
        ui_kbd::request_default_focus();
        state.repaint_requested = true;
    }
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float rounding = std::min(m.radius_sm, h * 0.5f);
    if (active)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h),
                          ui_with_alpha(ui_accent_u32(0.13f), factor), rounding);
    else if (hovered)
        dl->AddRectFilled(pos, ImVec2(pos.x + w, pos.y + h),
                          ui_with_alpha(ui_overlay_u32(kb.focused ? 0.09f : 0.055f),
                                        factor), rounding);
    dl->PushClipRect(pos, ImVec2(pos.x + w, pos.y + h), true);
    const float icon_s = std::min(18.0f * m.layout_scale, h * 0.54f);
    const ImU32 video_icon_col =
        active ? ui_accent_text_u32()
               : ui_with_alpha(ui_text_u32(), hovered ? 0.92f : 0.75f);
    const float icon_left = pos.x + m.space_2;
    ui_draw_icon(dl, UiIcon::Video,
                 ImVec2(icon_left + icon_s * 0.5f, pos.y + h * 0.5f),
                 icon_s, ui_with_alpha(video_icon_col, factor), 1.65f);
    // Tighter icon-to-label gap so long YouTube titles truncate as cleanly as
    // the local MY PLAYLISTS rows; reserve only the count width actually used.
    const float tx = icon_left + icon_s + 2.0f * m.layout_scale;
    std::string count_txt;
    float count_w = 0.0f;
    if (pl.count > 0)
    {
        count_txt = std::to_string(pl.count);
        count_w = g_ui_fonts.medium
                      ->CalcTextSizeA(14.0f * m.text_scale, FLT_MAX, 0.0f,
                                      count_txt.c_str())
                      .x +
                  m.space_2;
    }
    std::string txt = ui_ellipsize(g_ui_fonts.medium, 18.0f,
                                   pl.title.empty() ? "Untitled" : pl.title,
                                   std::max(1.0f, w - (tx - pos.x) - count_w - m.space_2));
    const float fs = 18.0f * m.text_scale;
    ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, txt.c_str());
    const ImU32 col = active ? ui_accent_text_u32()
                             : (hovered ? ui_text_u32() : ui_text_dim_u32());
    dl->AddText(g_ui_fonts.medium, fs,
                ImVec2(tx, pos.y + (h - ts.y) * 0.5f),
                ui_with_alpha(col, factor), txt.c_str());
    if (!count_txt.empty())
    {
        ImVec2 cs = g_ui_fonts.medium->CalcTextSizeA(14.0f * m.text_scale, FLT_MAX,
                                                     0.0f, count_txt.c_str());
        dl->AddText(g_ui_fonts.medium, 14.0f * m.text_scale,
                    ImVec2(pos.x + w - cs.x - m.space_2,
                           pos.y + (h - cs.y) * 0.5f),
                    ui_with_alpha(active ? ui_with_alpha(ui_accent_text_u32(), 0.90f)
                                         : ui_with_alpha(ui_text_muted_u32(), 0.95f),
                                  factor),
                    count_txt.c_str());
    }
    dl->PopClipRect();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("%s", pl.title.empty() ? "Untitled" : pl.title.c_str());
    ui_youtube_playlist_context_menu(state, pl.id, "##sidebar_yt_ctx");
    ImGui::PopID();
    return h;
}

static void sidebar_theme_toggle(AppState &state, ImVec2 center, float sidebar_t)
{
    const UiMetrics &m = ui_m();
    const double now = ImGui::GetTime();
    static double s_click_time = -10.0;
    static UiIcon s_old_icon = UiIcon::Sun;

    const bool target_light = state.settings.day_mode;
    const UiIcon target_icon = target_light ? UiIcon::Moon : UiIcon::Sun;

    const float spin_t = (float)(now - s_click_time);
    const bool animating = (spin_t >= 0.0f && spin_t < 0.5f);
    const float progress = animating ? (spin_t / 0.5f) : 1.0f;

    const float size = m.control_h;
    const ImVec2 pos(center.x - size * 0.5f, center.y - size * 0.5f);
    ImGui::SetCursorScreenPos(pos);
    ImGui::InvisibleButton("##sidebar_theme_btn", ImVec2(size, size));
    const ui_kbd::ItemResult kb = ui_kbd::item(m.control_h * 0.5f);
    const bool hovered = ImGui::IsItemHovered() || kb.focused;
    const bool clicked = ImGui::IsItemClicked() || kb.activated;
    if (hovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        if (sidebar_t < 0.25f)
            ImGui::SetTooltip("Toggle theme");
    }

    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(ImVec2(center.x - size, center.y - size),
                     ImVec2(center.x + size, center.y + size), true);
    const float radius = size * 0.48f;
    dl->AddCircleFilled(center, radius,
                        hovered ? ui_accent_u32(0.14f) : ui_overlay_u32(0.045f), 28);
    if (hovered)
        dl->AddCircle(center, radius, ui_accent_u32(0.40f), 28, 1.0f);
    const float icon_sz = 18.0f * m.layout_scale;
    const ImU32 icol = hovered ? ui_accent_text_u32()
                               : ui_with_alpha(ui_text_u32(), 0.75f);
    if (animating)
    {
        const float old_alpha = 1.0f - progress;
        const float old_rot = progress * 3.14159265f;
        ui_draw_icon(dl, s_old_icon, center, icon_sz,
                     ui_with_alpha(icol, old_alpha), 1.6f, old_rot);
        ui_draw_icon(dl, target_icon, center, icon_sz,
                     ui_with_alpha(icol, progress), 1.6f, 0.0f);
    }
    else
    {
        ui_draw_icon(dl, target_icon, center, icon_sz, icol, 1.6f, 0.0f);
    }
    dl->PopClipRect();

    if (clicked)
    {
        s_old_icon = target_icon;
        state.settings.day_mode = !state.settings.day_mode;
        save_settings(state.settings);
        s_click_time = now;
        ui_anim_request();
    }
    if (animating)
        ui_anim_request();
}

// ---------------------------------------------------------------------------
// Idle sidebar frame cache.
//
// Sidebar widgets/icons are re-submitted on every karaoke frame, even while
// the pointer is outside the sidebar and nothing it displays changed. Capture
// the sidebar's composited region once (copy from the frame in a foreground
// callback, after all windows are drawn) and, while the inputs are unchanged
// and the pointer is away, draw that texture into the background draw list
// instead of rebuilding the window. Interaction, popups, keyboard navigation
// and every visible state change bypass the cache and rebuild live.
// ---------------------------------------------------------------------------
#ifndef GL_TEXTURE_BINDING_2D
#define GL_TEXTURE_BINDING_2D 0x8069
#endif
#ifndef GL_SCISSOR_BOX
#define GL_SCISSOR_BOX 0x0C10
#endif
#ifndef GL_SCISSOR_TEST
#define GL_SCISSOR_TEST 0x0C11
#endif

struct SidebarCacheSnapshot
{
    bool valid = false;
    GLuint tex = 0;
    int tex_w = 0, tex_h = 0;
    int fb_w = 0, fb_h = 0;
    float scale_x = 1.0f, scale_y = 1.0f;
    ImVec2 draw_min, draw_max;
    ImVec2 pos, size;
    float sidebar_t = 0.0f;
    float sidebar_w = 0.0f;
    float rail = 0.0f;
    UiColors colors;
    UiMetrics metrics;
    BackdropSampleInputs backdrop;
    uint64_t data_sig = 0;
    uint64_t version = 0;
};

SidebarCacheSnapshot g_side_cache;
bool g_side_capture_pending = false;
int g_side_cap_x = 0, g_side_cap_y = 0, g_side_cap_w = 0, g_side_cap_h = 0;

void sidebar_cache_capture_cb(const ImDrawList *, const ImDrawCmd *)
{
    if (!g_side_capture_pending || !g_side_cache.tex)
        return;
    GLint prev_tex = 0, prev_box[4] = {0, 0, 0, 0};
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGetIntegerv(GL_SCISSOR_BOX, prev_box);
    if (scissor)
        glDisable(GL_SCISSOR_TEST);
    glBindTexture(GL_TEXTURE_2D, g_side_cache.tex);
    glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, g_side_cap_x, g_side_cap_y,
                        g_side_cap_w, g_side_cap_h);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (scissor)
    {
        glEnable(GL_SCISSOR_TEST);
        glScissor(prev_box[0], prev_box[1], prev_box[2], prev_box[3]);
    }
    g_side_capture_pending = false;
    g_side_cache.valid = true;
    ++g_side_cache.version;
}

bool sidebar_cache_ensure_texture(int w, int h)
{
    if (w <= 0 || h <= 0)
        return false;
    if (g_side_cache.tex && g_side_cache.tex_w == w && g_side_cache.tex_h == h)
        return true;
    if (g_side_cache.tex)
    {
        glDeleteTextures(1, &g_side_cache.tex);
        g_side_cache.tex = 0;
    }
    g_side_cache.tex_w = 0;
    g_side_cache.tex_h = 0;
    GLint prev_tex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prev_tex);
    glGenTextures(1, &g_side_cache.tex);
    glBindTexture(GL_TEXTURE_2D, g_side_cache.tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glBindTexture(GL_TEXTURE_2D, (GLuint)prev_tex);
    if (g_side_cache.tex)
    {
        g_side_cache.tex_w = w;
        g_side_cache.tex_h = h;
        g_side_cache.valid = false;
        return true;
    }
    return false;
}

inline uint64_t side_sig_mix(uint64_t h, uint64_t v)
{
    v *= 0x9e3779b97f4a7c15ULL;
    v ^= v >> 29;
    v *= 0xbf58476d1ce4e5b9ULL;
    v ^= v >> 32;
    h ^= v;
    h *= 0x94d049bb133111ebULL;
    return h ^ (h >> 31);
}

uint64_t side_sig_bytes(uint64_t h, const void *data, size_t bytes)
{
    const unsigned int char_bits = 8;
    (void)char_bits;
    const unsigned char *p = (const unsigned char *)data;
    for (size_t i = 0; i < bytes; ++i)
        h = (h ^ (uint64_t)p[i]) * 1099511628211ULL;
    return h;
}

uint64_t side_sig_float(uint64_t h, float f)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &f, sizeof(bits));
    return side_sig_mix(h, (uint64_t)bits);
}

uint64_t side_sig_string(uint64_t h, const std::string &s)
{
    h = side_sig_mix(h, (uint64_t)s.size());
    return side_sig_bytes(h, s.data(), s.size());
}

bool sidebar_backdrop_same(const BackdropSampleInputs &a, const BackdropSampleInputs &b)
{
    return a.tint.x == b.tint.x && a.tint.y == b.tint.y && a.tint.z == b.tint.z &&
           a.tint.w == b.tint.w && a.visibility == b.visibility &&
           a.strength == b.strength && a.pulse == b.pulse && a.spin == b.spin &&
           a.theme == b.theme && a.display_w == b.display_w &&
           a.display_h == b.display_h && a.accent_fallback == b.accent_fallback &&
           a.shader == b.shader;
}

void draw_sidebar(AppState &state)
{
    const AppLayout l = ui_compute_layout(state, ImGui::GetIO());
    const UiMetrics &m = ui_m();
    const float t = l.sidebar_t;
    const float text_alpha = sidebar_text_alpha(t);
    ensure_youtube_playlists(state);
    static bool sidebar_yt_collapsed = false;
    static bool sidebar_my_collapsed = false;

    ImGuiIO &side_io = ImGui::GetIO();
    const ImVec2 side_mouse = side_io.MousePos;
    const bool side_mouse_in =
        side_mouse.x >= l.sidebar_pos.x &&
        side_mouse.x <= l.sidebar_pos.x + l.sidebar_size.x &&
        side_mouse.y >= l.sidebar_pos.y &&
        side_mouse.y <= l.sidebar_pos.y + l.sidebar_size.y;
    static double s_side_last_mouse_inside = -100.0;
    const double side_now = ImGui::GetTime();
    if (side_mouse_in)
        s_side_last_mouse_inside = side_now;
    const bool side_pointer_away = !side_mouse_in && side_now - s_side_last_mouse_inside > 0.6;
    const bool side_popup_open =
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel);
    bool side_key_down = false;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
    {
        if (ImGui::IsKeyDown((ImGuiKey)k))
        {
            side_key_down = true;
            break;
        }
    }
    static double s_side_last_key = -100.0;
    if (side_key_down)
        s_side_last_key = side_now;
    const bool side_io_busy =
        side_key_down || (side_now - s_side_last_key) < 0.35 ||
        ImGui::IsAnyItemActive() || ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
        ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
        ImGui::IsMouseDown(ImGuiMouseButton_Middle);
    const bool side_kbd_busy =
        ui_kbd::enabled() || ui_kbd::hint_mode() || ui_kbd::popup_open();
    static const bool side_cache_enabled = []() {
        const char *v = std::getenv("P100_SIDEBAR_CACHE");
        return !(v && v[0] == '0' && v[1] == '\0');
    }();
    const bool side_cache_allowed =
        side_cache_enabled && side_pointer_away && !side_popup_open && !side_io_busy &&
        !side_kbd_busy && !ui_anim_active();

    // Compact signature of everything the sidebar's pixels depend on.
    uint64_t side_data_sig = 0x243f6a8885a308d3ULL;
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)state.current_tab);
    side_data_sig = side_sig_mix(side_data_sig, backend_is_guest() ? 1 : 0);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)state.liked_tracks.size());
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)state.playlists.size());
    for (const Playlist &pl : state.playlists)
    {
        side_data_sig = side_sig_string(side_data_sig, pl.name);
        side_data_sig = side_sig_mix(side_data_sig, (uint64_t)pl.tracks.size());
        side_data_sig =
            side_sig_mix(side_data_sig, playlist_sync_enabled(pl.name) ? 1u : 0u);
    }
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)state.youtube_playlists.size());
    for (const YouTubePlaylist &yp : state.youtube_playlists)
    {
        side_data_sig = side_sig_string(side_data_sig, yp.id);
        side_data_sig = side_sig_string(side_data_sig, yp.title);
        side_data_sig = side_sig_mix(side_data_sig, (uint64_t)yp.count);
    }
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)state.selected_playlist_index);
    side_data_sig = side_sig_string(side_data_sig, state.playlists_youtube_id);
    side_data_sig = side_sig_mix(side_data_sig,
                                 (uint64_t)(int)state.current_playlist_source.load());
    side_data_sig = side_sig_mix(side_data_sig, state.youtube_playlists_loading.load() ? 1 : 0);
    side_data_sig = side_sig_mix(side_data_sig, state.youtube_playlists_loaded ? 1 : 0);
    side_data_sig = side_sig_mix(side_data_sig, state.playing.load() ? 1 : 0);
    side_data_sig = side_sig_string(side_data_sig, state.current_track_id);
    side_data_sig = side_sig_mix(side_data_sig,
                                 (sidebar_yt_collapsed ? 1u : 0u) |
                                     (sidebar_my_collapsed ? 2u : 0u));
    {
        ImGuiWindow *sw = ImGui::FindWindowByName("##sidebar_scroll");
        side_data_sig = side_sig_float(side_data_sig, sw ? sw->Scroll.y : 0.0f);
    }
    const Settings &ss = state.settings;
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.day_mode);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.classic_separators);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.animations);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.glow_separators);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.accent_from_cover);
    side_data_sig = side_sig_mix(side_data_sig, (uint64_t)(int)ss.playlist_pull);
    side_data_sig = side_sig_float(side_data_sig, ss.ui_scale);
    side_data_sig = side_sig_float(side_data_sig, ss.ui_text_scale);
    side_data_sig = side_sig_float(side_data_sig, ss.ui_widget_scale);
    side_data_sig = side_sig_float(side_data_sig, ss.ui_layout_scale);
    side_data_sig = side_sig_float(side_data_sig, ss.glow_separator_strength);
    side_data_sig = side_sig_string(side_data_sig, ss.accent_color);

    const BackdropSampleInputs side_backdrop = ui_backdrop_sample_inputs();
    const float side_fb_scale_x = side_io.DisplayFramebufferScale.x > 0.0f
                                      ? side_io.DisplayFramebufferScale.x
                                      : 1.0f;
    const float side_fb_scale_y = side_io.DisplayFramebufferScale.y > 0.0f
                                      ? side_io.DisplayFramebufferScale.y
                                      : 1.0f;
    const int side_fb_w = (int)(side_io.DisplaySize.x * side_fb_scale_x);
    const int side_fb_h = (int)(side_io.DisplaySize.y * side_fb_scale_y);
    bool side_cache_matches = false;
    if (g_side_cache.valid && g_side_cache.tex && g_side_cache.fb_w == side_fb_w &&
        g_side_cache.fb_h == side_fb_h && g_side_cache.scale_x == side_fb_scale_x &&
        g_side_cache.scale_y == side_fb_scale_y &&
        g_side_cache.data_sig == side_data_sig &&
        g_side_cache.pos.x == l.sidebar_pos.x && g_side_cache.pos.y == l.sidebar_pos.y &&
        g_side_cache.size.x == l.sidebar_size.x && g_side_cache.size.y == l.sidebar_size.y &&
        g_side_cache.sidebar_t == t && g_side_cache.sidebar_w == l.sidebar_w &&
        std::memcmp(&g_side_cache.colors, &ui_c(), sizeof(UiColors)) == 0 &&
        std::memcmp(&g_side_cache.metrics, &m, sizeof(UiMetrics)) == 0 &&
        sidebar_backdrop_same(g_side_cache.backdrop, side_backdrop))
        side_cache_matches = true;

    if (side_cache_allowed && side_cache_matches)
    {
        // Same pixels as a live redraw: the sidebar is static (pointer away,
        // no popups/focus, no state change), so present the captured region.
        ui_shell_add_or_draw(ImGui::GetBackgroundDrawList(), g_side_cache.tex,
                             g_side_cache.draw_min, g_side_cache.draw_max,
                             g_side_cache.version);
        return;
    }

    ScopedNoMinSize no_min_size;
    ImGui::SetNextWindowPos(l.sidebar_pos);
    ImGui::SetNextWindowSize(l.sidebar_size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(m.space_3, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, m.space_1 * 0.55f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui_backdrop_window_bg());
    ImGui::Begin("Sidebar", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    const float pad = m.space_3;
    const ImDrawListFlags win_saved_flags = dl->Flags;
    if (t < 0.999f)
        dl->Flags |= ImDrawListFlags_TextNoPixelSnap;

    // Keep the sidebar on the same continuous backdrop surface as the rest
    // of the app: no opaque panel fill or darker scrim, just an optional
    // classic hairline when the user enables hard separators.
    const bool light = ui_theme_is_light();
    if (state.settings.classic_separators)
        dl->AddLine(ImVec2(wp.x + ws.x - 1.0f, wp.y),
                    ImVec2(wp.x + ws.x - 1.0f, wp.y + ws.y),
                    ui_overlay_u32(0.05f), 1.0f);

    // ---- Brand header: logo glides from left-aligned to rail-centred ----
    const float logo_h = std::min(l.header_h, std::max(m.control_h, 34.0f * m.layout_scale));
    const ImVec2 logo_pos(wp.x + pad, wp.y + (l.header_h - logo_h) * 0.5f);
    const float avail_w = std::max(1.0f, ws.x - pad * 2.0f);
    ImGui::SetCursorScreenPos(logo_pos);
    ImGui::InvisibleButton("##brand", ImVec2(avail_w, std::max(1.0f, logo_h)));
    const bool brand_hover = ImGui::IsItemHovered();
    const bool brand_click = ImGui::IsItemClicked();
    if (brand_hover)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (brand_click)
    {
        if (l.sidebar_rail)
        {
            state.sidebar_collapsed = false;
            state.sidebar_force_expanded = true;
        }
        else
        {
            state.sidebar_collapsed = true;
            state.sidebar_force_expanded = false;
        }
        state.repaint_requested = true;
    }
    if (brand_hover)
        ImGui::SetTooltip(l.sidebar_rail ? "Expand sidebar (S / Ctrl+B)"
                                         : "Collapse sidebar (S / Ctrl+B)");

    const float mark = std::max(1.0f, std::floor(32.0f * m.layout_scale + 0.5f));
    const float expanded_mark_cx =
        logo_pos.x + m.space_1 * 0.5f + mark * 0.5f;
    const float collapsed_mark_cx = wp.x + l.sidebar_rail_w * 0.5f;
    const float mark_cx = mixf(collapsed_mark_cx, expanded_mark_cx, t);
    const ImVec2 m0(std::floor(mark_cx - mark * 0.5f + 0.5f),
                    std::floor(logo_pos.y + (logo_h - mark) * 0.5f + 0.5f));
    const ImVec2 m1(m0.x + mark, m0.y + mark);
    const std::string brand_dir = p100_asset_dir();
    const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
    const float fb_x = fb_scale.x > 0.0f ? fb_scale.x : 1.0f;
    const float fb_y = fb_scale.y > 0.0f ? fb_scale.y : 1.0f;
    auto brand_texture = [&](const char *file, int tex_w, int tex_h) {
        TextureInfo tex = texture_local_file_sized(brand_dir + file, tex_w, tex_h);
        if (tex.id == 0)
            tex = texture_local_file_sized(brand_dir + "/fonts" + file, tex_w, tex_h);
        return tex;
    };
    if (brand_hover)
    {
        const ImVec2 mc((m0.x + m1.x) * 0.5f, (m0.y + m1.y) * 0.5f);
        dl->AddCircleFilled(mc, mark * 0.64f, ui_accent_u32(0.14f), 28);
    }

    // Expanded sidebar: the horizontal lockup (mark + wordmark) replaces the
    // old rail mark plus separate "crossfade" text. The source art is 860x200
    // (4.3:1); snap to whole pixels and resize the texture to that exact
    // physical size so the wordmark is drawn 1:1 instead of GPU-blurred.
    if (text_alpha > 0.01f)
    {
        const char *file =
            light ? "/crossfade-logo-light-860.png" : "/crossfade-logo-dark-860.png";
        const float slide = -6.0f * m.layout_scale * (1.0f - text_alpha);
        const float x0 = logo_pos.x + m.space_1 * 0.5f + slide;
        const float max_w = std::max(0.0f, (wp.x + ws.x - pad) - x0);
        const float aspect = 860.0f / 200.0f;
        float h = std::min(logo_h, 34.0f * m.layout_scale);
        float w = h * aspect;
        if (w > max_w && max_w > 1.0f)
        {
            w = max_w;
            h = w / aspect;
        }
        const float draw_w = std::max(1.0f, std::floor(w + 0.5f));
        const float draw_h = std::max(1.0f, std::floor(h + 0.5f));
        const ImVec2 p0(std::floor(x0 + 0.5f),
                        std::floor(logo_pos.y + (logo_h - draw_h) * 0.5f + 0.5f));
        const ImVec2 p1(p0.x + draw_w, p0.y + draw_h);
        const int tex_w = std::max(1, (int)std::lround(draw_w * fb_x));
        const int tex_h = std::max(1, (int)std::lround(draw_h * fb_y));
        TextureInfo brand_tex = brand_texture(file, tex_w, tex_h);
        if (brand_tex.id != 0)
        {
            dl->PushClipRect(ImVec2(wp.x, wp.y),
                             ImVec2(wp.x + ws.x, wp.y + l.header_h), true);
            dl->AddImage((ImTextureID)(intptr_t)brand_tex.id, p0, p1,
                         ImVec2(0, 0), ImVec2(1, 1),
                         IM_COL32(255, 255, 255, (int)(text_alpha * 255.0f)));
            dl->PopClipRect();
        }
        else if (max_w > 10.0f)
        {
            // Fallback if the bundled logo image is missing.
            const float title_fs = 18.0f * m.text_scale;
            const std::string brand_title =
                ui_ellipsize(g_ui_fonts.semibold, 18.0f, "crossfade", max_w);
            const float title_line =
                g_ui_fonts.semibold->CalcTextSizeA(title_fs, FLT_MAX, 0.0f, "Ag").y;
            const float ty = logo_pos.y + (logo_h - title_line) * 0.5f;
            dl->PushClipRect(ImVec2(wp.x, wp.y),
                             ImVec2(wp.x + ws.x, wp.y + l.header_h), true);
            dl->AddText(g_ui_fonts.semibold, title_fs,
                        ImVec2(std::floor(x0 + 0.5f), ty),
                        ui_with_alpha(ui_text_u32(), text_alpha),
                        brand_title.c_str());
            dl->PopClipRect();
        }
    }

    // Collapsed rail: the standalone mark fades in as the sidebar shrinks.
    const float rail_alpha = 1.0f - text_alpha;
    if (rail_alpha > 0.01f)
    {
        const char *file =
            light ? "/crossfade-mark-light-256.png" : "/crossfade-mark-dark-256.png";
        const int tex_w = std::max(1, (int)std::lround(mark * fb_x));
        const int tex_h = std::max(1, (int)std::lround(mark * fb_y));
        TextureInfo mark_tex = brand_texture(file, tex_w, tex_h);
        if (mark_tex.id != 0)
        {
            dl->AddImage((ImTextureID)(intptr_t)mark_tex.id, m0, m1,
                         ImVec2(0, 0), ImVec2(1, 1),
                         IM_COL32(255, 255, 255, (int)(rail_alpha * 255.0f)));
        }
        else
        {
            dl->AddRectFilled(m0, m1, ui_accent_u32(rail_alpha), mark * 0.24f);
            ui_draw_icon(dl, UiIcon::Equalizer,
                         ImVec2((m0.x + m1.x) * 0.5f, (m0.y + m1.y) * 0.5f),
                         mark * 0.48f, ui_col(ui_c().on_accent), 1.6f);
        }
    }

    // ---- Footer geometry (interpolated between expanded and rail states) ----
    const float bottom_y = wp.y + ws.y - m.space_3;
    const float exp_inner_w = std::max(0.0f, l.sidebar_expanded_w - pad * 2.0f);
    const float bottom_row_h = m.control_h;
    const float bottom_row_y = bottom_y - bottom_row_h;
    const float exp_theme_w = bottom_row_h;
    const float exp_settings_w =
        std::max(60.0f * m.layout_scale, exp_inner_w - exp_theme_w - m.space_2);
    const float exp_foot_x = wp.x + pad;
    const float rail_cx = wp.x + l.sidebar_rail_w * 0.5f;
    const float settings_x = mixf(rail_cx - bottom_row_h * 0.5f, exp_foot_x, t);
    const float settings_w = mixf(bottom_row_h, exp_settings_w, t);
    const float settings_cy = bottom_row_y + bottom_row_h * 0.5f;
    const float exp_theme_cx =
        exp_foot_x + exp_settings_w + m.space_2 + exp_theme_w * 0.5f;
    const float rail_theme_cy = settings_cy - bottom_row_h - m.space_2;
    const float theme_cx = mixf(rail_cx, exp_theme_cx, t);
    const float theme_cy = mixf(rail_theme_cy, settings_cy, t);

    const bool guest = backend_is_guest();
    const float guest_factor = guest ? text_alpha : 0.0f;
    const float guest_h = m.control_h * guest_factor;
    const float guest_reserve =
        guest && guest_factor > 0.01f ? guest_h + m.space_2 * guest_factor : 0.0f;
    const float footer_reserve =
        mixf(m.control_h * 2.0f + m.space_2, m.control_h + m.space_3, t) +
        m.space_4 + guest_reserve;

    const float content_top = wp.y + l.header_h + m.space_2;
    const float body_h =
        std::max(0.0f, (ws.y - (content_top - wp.y)) - footer_reserve);

    const bool collapsing = t < 0.999f;
    const bool show_separators = state.settings.classic_separators;
    ImGui::SetCursorScreenPos(ImVec2(wp.x + pad, content_top));
    ImGui::BeginChild("##sidebar_scroll", ImVec2(avail_w, body_h), ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoScrollWithMouse);
    ImDrawList *side_dl = ImGui::GetWindowDrawList();
    const ImDrawListFlags side_saved_flags = side_dl->Flags;
    if (collapsing)
        side_dl->Flags |= ImDrawListFlags_TextNoPixelSnap;
    if (collapsing)
    {
        // While morphing, pin the rail content to the top for the current
        // frame too (not just the next ImGui Begin); a stale scrolled offset
        // during the width change leaves clipped rows and ghost playlist text.
        if (ImGuiWindow *sw = ImGui::GetCurrentWindow())
        {
            sw->Scroll.y = 0.0f;
            sw->ScrollTarget.y = 0.0f;
            ImGui::SetCursorPosY(0.0f);
        }
    }
    else
    {
        // Same sub-pixel wheel/touch chase as the list views. Without this the
        // sidebar fell through to ImGui's native wheel path, which rounds the
        // scroll target to whole pixels every frame and drops sub-pixel steps.
        smooth_scroll_child();
    }

    // Keep our own float Y for the animated stack. ImGui::ItemSize() truncates
    // CursorPos.y after each item, so during expand/collapse every row's
    // animated height would otherwise quantize to whole pixels and the rows
    // below would settle then jump.
    const ImVec2 side_view_pos = ImGui::GetWindowPos();
    float sidebar_y = ImGui::GetCursorPosY();
    auto sidebar_next_item_y = [&]() {
        return ImGui::GetItemRectMax().y - side_view_pos.y +
               ImGui::GetScrollY() + ImGui::GetStyle().ItemSpacing.y;
    };
    auto sidebar_place = [&](auto &&fn) {
        ImGui::SetCursorPosY(sidebar_y);
        fn();
        sidebar_y = sidebar_next_item_y();
    };
    auto sidebar_spacing = [&](float h) {
        ImGui::SetCursorPosY(sidebar_y);
        ImGui::Dummy(ImVec2(0.0f, h));
        sidebar_y = sidebar_next_item_y();
    };

    const float sidebar_x = wp.x;
    sidebar_place([&] { section_label("BROWSE", false, t, show_separators); });
    sidebar_place([&] { nav_item(state, Tab::Home, UiIcon::Home, "Home", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Downloads, UiIcon::Download, "Downloads", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Radio, UiIcon::Radio, "Radio", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Podcasts, UiIcon::Podcast, "Podcasts", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Liked, UiIcon::Heart, "Liked", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::History, UiIcon::History, "History", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Stats, UiIcon::Stats, "Stats", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Party, UiIcon::Party, "Party", t, sidebar_x); });
    sidebar_place([&] { nav_item(state, Tab::Studio, UiIcon::Studio, "Studio", t, sidebar_x); });

    sidebar_spacing(m.space_3);
    sidebar_place([&] { section_label("LIBRARY", false, t, show_separators); });
    sidebar_place([&] {
        nav_item(state, Tab::Albums, UiIcon::Album, "Albums", t, sidebar_x,
                 state.current_tab == Tab::Album,
                 state.current_tab == Tab::Album || state.current_tab == Tab::Albums);
    });
    sidebar_place([&] {
        nav_item(state, Tab::Artists, UiIcon::Artist, "Artists", t, sidebar_x,
                 state.current_tab == Tab::Artist,
                 state.current_tab == Tab::Artist || state.current_tab == Tab::Artists);
    });
    // The Playlists tab is reached directly from the MY PLAYLISTS / YOUTUBE
    // MUSIC rows below; a separate nav item is redundant.

    const float playlist_factor = sidebar_playlist_factor(t);
    if (playlist_factor > 0.01f)
    {
        if (!backend_is_guest() && !state.youtube_playlists.empty())
        {
            if (m.space_3 * playlist_factor > 0.5f)
                sidebar_spacing(m.space_3 * playlist_factor);
            bool toggle_yt = false;
            sidebar_place([&] {
                section_label("YOUTUBE MUSIC", true, t, show_separators, 0.0f, true,
                              sidebar_yt_collapsed, &toggle_yt);
            });
            if (toggle_yt)
                sidebar_yt_collapsed = !sidebar_yt_collapsed;
            if (!sidebar_yt_collapsed)
            {
                for (int i = 0; i < (int)state.youtube_playlists.size(); ++i)
                {
                    ImGui::SetCursorPosY(sidebar_y);
                    const float h =
                        sidebar_youtube_playlist(state, state.youtube_playlists[i], i, t);
                    if (h > 0.0f)
                        sidebar_y += h + ImGui::GetStyle().ItemSpacing.y;
                }
            }
        }

        static char s_new_playlist_name[128] = "";
        static bool s_focus_new_playlist = false;
        if (m.space_2 * playlist_factor > 0.5f)
            sidebar_spacing(m.space_2 * playlist_factor);
        const float hdr_btn = 28.0f * m.layout_scale;
        const float hdr_gap = 4.0f * m.layout_scale;
        const float hdr_actions_w = hdr_btn * 2.0f + hdr_gap;
        ImGui::SetCursorPosY(sidebar_y);
        const ImVec2 hdr_origin = ImGui::GetCursorScreenPos();
        const float hdr_avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
        bool toggle_my = false;
        const float hdr_h =
            section_label("MY PLAYLISTS", true, t, show_separators,
                          hdr_actions_w + m.space_2, true, sidebar_my_collapsed,
                          &toggle_my);
        if (toggle_my)
            sidebar_my_collapsed = !sidebar_my_collapsed;
        sidebar_y = ImGui::GetItemRectMax().y - side_view_pos.y +
                    ImGui::GetScrollY() + ImGui::GetStyle().ItemSpacing.y;
        const ImVec2 hdr_btn_pos(hdr_origin.x + hdr_avail - hdr_actions_w,
                                 hdr_origin.y + (hdr_h - hdr_btn) * 0.5f);
        if (sidebar_playlist_header_action("##pl_header_new", UiIcon::Plus,
                                           hdr_btn_pos, hdr_btn, playlist_factor,
                                           "New playlist"))
        {
            s_new_playlist_name[0] = '\0';
            s_focus_new_playlist = true;
            ImGui::OpenPopup("##sidebar_new_playlist");
        }
        if (sidebar_playlist_header_action(
                "##pl_header_import", UiIcon::Download,
                ImVec2(hdr_btn_pos.x + hdr_btn + hdr_gap, hdr_btn_pos.y), hdr_btn,
                playlist_factor, "Import from Spotify"))
        {
            state.spotify_open_import_requested = true;
            if (state.current_tab != Tab::Playlists)
                ui_activate_tab(state, Tab::Playlists);
            state.repaint_requested = true;
        }
        if (ImGui::BeginPopup("##sidebar_new_playlist"))
        {
            ui_push_medium(17.0f);
            ImGui::TextUnformatted("New playlist");
            ImGui::PopFont();
            ImGui::SetNextItemWidth(230.0f * m.layout_scale);
            if (s_focus_new_playlist)
            {
                ImGui::SetKeyboardFocusHere();
                s_focus_new_playlist = false;
            }
            const bool entered = ImGui::InputTextWithHint(
                "##sidebar_new_playlist_name", "Playlist name", s_new_playlist_name,
                sizeof(s_new_playlist_name), ImGuiInputTextFlags_EnterReturnsTrue);
            const float bh = m.button_h;
            bool create = entered;
            if (ui_primary_button("Create", ImVec2(96.0f * m.layout_scale, bh)))
                create = true;
            ImGui::SameLine();
            if (ui_ghost_button("Cancel", ImVec2(88.0f * m.layout_scale, bh)))
                ImGui::CloseCurrentPopup();
            if (create)
            {
                create_local_playlist_from_sidebar(state, s_new_playlist_name);
                s_new_playlist_name[0] = '\0';
                ImGui::CloseCurrentPopup();
            }
            ImGui::EndPopup();
        }
        if (!sidebar_my_collapsed)
        {
            for (int i = 0; i < (int)state.playlists.size(); ++i)
            {
                ImGui::SetCursorPosY(sidebar_y);
                const float h = sidebar_playlist(state, state.playlists[i], i, t);
                if (h > 0.0f)
                    sidebar_y += h + ImGui::GetStyle().ItemSpacing.y;
            }
        }
    }

    sidebar_spacing(std::max(m.space_5 * t,
                             (m.bottom_h + 20.0f * m.layout_scale) * playlist_factor));

    if (state.settings.edge_fade_height > 0.5f && ImGui::GetScrollMaxY() > 1.0f)
    {
        ImDrawList *side_dl = ImGui::GetWindowDrawList();
        const ImVec2 swp = ImGui::GetWindowPos();
        const ImVec2 sws = ImGui::GetWindowSize();
        const float fade_h = std::min(
            ui_px(std::max(44.0f, state.settings.edge_fade_height)), sws.y * 0.16f);
        if (fade_h > 1.0f)
        {
            if (ImGui::GetScrollY() > 1.0f)
                ui_draw_vertical_fade(side_dl, ImVec2(swp.x, swp.y),
                                      ImVec2(swp.x + sws.x, swp.y + fade_h), true, 0.55f);
            ui_draw_vertical_fade(side_dl, ImVec2(swp.x, swp.y + sws.y - fade_h),
                                  ImVec2(swp.x + sws.x, swp.y + sws.y), false, 0.74f);
        }
    }
    side_dl->Flags = side_saved_flags;
    ImGui::EndChild();

    // ---- Guest chip (folds away with the expanded layout) ----
    if (guest && guest_factor > 0.02f)
    {
        const float side_w = std::max(1.0f, ws.x - pad * 2.0f);
        const float gh = std::max(1.0f, guest_h);
        const float gx = wp.x + pad;
        const float gy = (bottom_y - bottom_row_h - m.space_2) - gh;
        ImGui::SetCursorScreenPos(ImVec2(gx, gy));
        ImGui::InvisibleButton("##sidebar_guest_chip", ImVec2(side_w, gh));
        const ui_kbd::ItemResult gkb = ui_kbd::item(m.radius_sm);
        const bool ghost_hov = ImGui::IsItemHovered() || gkb.focused;
        const bool ghost_clk = ImGui::IsItemClicked() || gkb.activated;
        if (ghost_hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec2 gp0(gx, gy);
        const ImVec2 gp1(gx + side_w, gy + gh);
        dl->PushClipRect(gp0, gp1, true);
        const float rounding = std::min(m.radius_sm, gh * 0.5f);
        dl->AddRectFilled(gp0, gp1,
                          ui_with_alpha(ui_overlay_u32(ghost_hov ? 0.085f : 0.045f),
                                        guest_factor), rounding);
        dl->AddRect(gp0, gp1,
                    ui_with_alpha(ui_border_u32(), 0.85f * guest_factor), rounding, 0,
                    1.0f);
        const float fs = 18.0f * m.text_scale;
        std::string label = ui_ellipsize(g_ui_fonts.medium, 18.0f,
                                         "Guest mode \xC2\xB7 Sign in",
                                         std::max(1.0f, side_w - m.space_4 * 2.0f));
        const ImVec2 ts =
            g_ui_fonts.medium->CalcTextSizeA(fs, FLT_MAX, 0.0f, label.c_str());
        const ImVec4 warm(0.95f, 0.72f, 0.35f, guest_factor);
        dl->AddText(g_ui_fonts.medium, fs,
                    ImVec2(gx + (side_w - ts.x) * 0.5f, gy + (gh - ts.y) * 0.5f),
                    ui_col(warm), label.c_str());
        dl->PopClipRect();
        if (ghost_clk)
        {
            state.settings_focus_auth = true;
            activate_tab(state, Tab::Settings);
            state.repaint_requested = true;
        }
    }

    // ---- Morphing footer: Settings (gear) + theme toggle ----
    {
        const bool set_active = state.current_tab == Tab::Settings;
        ImGui::SetCursorScreenPos(ImVec2(settings_x, bottom_row_y));
        ImGui::InvisibleButton("##sidebar_settings_btn",
                               ImVec2(std::max(1.0f, settings_w), bottom_row_h));
        const ui_kbd::ItemResult set_kb = ui_kbd::item(m.radius_sm);
        const bool set_hov = ImGui::IsItemHovered() || set_kb.focused;
        const bool set_clk = ImGui::IsItemClicked() || set_kb.activated;
        if (set_hov)
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const ImVec2 s0(settings_x, bottom_row_y);
        const ImVec2 s1(settings_x + settings_w, bottom_row_y + bottom_row_h);
        if (set_active)
            dl->AddRectFilled(s0, s1, ui_accent_u32(0.13f), m.radius_sm);
        else if (set_hov)
            dl->AddRectFilled(s0, s1, ui_overlay_u32(0.055f), m.radius_sm);
        const float s_ico = 18.0f * m.layout_scale;
        const float exp_icon_cx = exp_foot_x + m.space_3 + s_ico * 0.5f;
        const float icon_cx = mixf(rail_cx, exp_icon_cx, t);
        const ImU32 scol = set_active ? ui_accent_text_u32()
                                      : (set_hov ? ui_text_u32() : ui_text_dim_u32());
        const ImU32 sicon_col =
            set_active ? ui_accent_text_u32()
                       : ui_with_alpha(ui_text_u32(), set_hov ? 0.92f : 0.75f);
        ui_draw_icon(dl, UiIcon::Settings,
                     ImVec2(icon_cx, bottom_row_y + bottom_row_h * 0.5f),
                     s_ico, sicon_col, 1.6f);
        if (text_alpha > 0.01f)
        {
            const float slide = -6.0f * m.layout_scale * (1.0f - text_alpha);
            const float tx =
                exp_foot_x + m.space_3 + s_ico + m.space_2 + 2.0f * m.layout_scale + slide;
            const float tw = std::max(0.0f, settings_x + settings_w - tx - m.space_2);
            if (tw > 8.0f)
            {
                const float sfs = 18.0f * m.text_scale;
                std::string label =
                    ui_ellipsize(g_ui_fonts.medium, 18.0f, "Settings", tw);
                const ImVec2 sts = g_ui_fonts.medium->CalcTextSizeA(
                    sfs, FLT_MAX, 0.0f, label.c_str());
                dl->AddText(g_ui_fonts.medium, sfs,
                            ImVec2(tx, bottom_row_y + (bottom_row_h - sts.y) * 0.5f),
                            ui_with_alpha(scol, text_alpha), label.c_str());
            }
        }
        if (set_clk)
            activate_tab(state, Tab::Settings);
        if (set_hov && t < 0.25f)
            ImGui::SetTooltip("Settings");
        if (backend_is_guest())
        {
            const float r = std::max(3.0f, 4.0f * m.layout_scale);
            const float dot_a = 1.0f - std::clamp((t - 0.15f) / 0.25f, 0.0f, 1.0f);
            if (dot_a > 0.01f)
            {
                const ImVec2 dc(icon_cx + s_ico * 0.52f, bottom_row_y + 4.0f * m.layout_scale);
                dl->AddCircleFilled(dc, r, ui_with_alpha(ui_accent_u32(1.0f), dot_a), 12);
            }
        }
        sidebar_theme_toggle(state, ImVec2(theme_cx, theme_cy), t);
    }

    dl->Flags = win_saved_flags;
    ImGui::End();

    if (side_cache_allowed)
    {
        const int x0 = std::clamp((int)std::floor(l.sidebar_pos.x * side_fb_scale_x), 0,
                                  side_fb_w);
        const int x1 = std::clamp((int)std::ceil((l.sidebar_pos.x + l.sidebar_size.x) *
                                                 side_fb_scale_x),
                                  0, side_fb_w);
        const int y_top = std::clamp((int)std::floor(l.sidebar_pos.y * side_fb_scale_y), 0,
                                     side_fb_h);
        const int y_bot = std::clamp((int)std::ceil((l.sidebar_pos.y + l.sidebar_size.y) *
                                                    side_fb_scale_y),
                                     0, side_fb_h);
        const int cw = x1 - x0;
        const int ch = y_bot - y_top;
        if (cw >= 8 && ch >= 8 && sidebar_cache_ensure_texture(cw, ch))
        {
            g_side_cache.valid = false;
            g_side_cache.fb_w = side_fb_w;
            g_side_cache.fb_h = side_fb_h;
            g_side_cache.scale_x = side_fb_scale_x;
            g_side_cache.scale_y = side_fb_scale_y;
            g_side_cache.pos = l.sidebar_pos;
            g_side_cache.size = l.sidebar_size;
            g_side_cache.sidebar_t = t;
            g_side_cache.sidebar_w = l.sidebar_w;
            g_side_cache.rail = l.sidebar_rail ? 1.0f : 0.0f;
            g_side_cache.colors = ui_c();
            g_side_cache.metrics = m;
            g_side_cache.backdrop = side_backdrop;
            g_side_cache.data_sig = side_data_sig;
            g_side_cache.draw_min =
                ImVec2((float)x0 / side_fb_scale_x, (float)y_top / side_fb_scale_y);
            g_side_cache.draw_max =
                ImVec2((float)x1 / side_fb_scale_x, (float)y_bot / side_fb_scale_y);
            g_side_cap_x = x0;
            g_side_cap_y = side_fb_h - y_bot;
            g_side_cap_w = cw;
            g_side_cap_h = ch;
            g_side_capture_pending = true;
            ImGui::GetForegroundDrawList()->AddCallback(&sidebar_cache_capture_cb, nullptr);
        }
    }

    if (ImGui::IsPopupOpen("##sidebar_playlist_ctx") ||
        ImGui::IsPopupOpen("##sidebar_yt_ctx"))
    {
        // Context menus are popped while the sidebar is live; never leave a
        // capture pending across an interaction edge.
        g_side_cache.valid = false;
    }
}

static double s_suggest_edit_time = 0.0;
static bool s_suggest_pending = false;
static bool s_suggest_suppress = false;
static bool s_suggest_enter_consumed = false;
static int s_suggest_index = -1;

static void on_search_edit(AppState &state, bool commit)
{
    // Every draft gets its own generation so the prefetch worker for the
    // latest text wins. With "Search only on Enter" the results are parked
    // in the prefetch slot and the visible page stays put until commit.
    ++state.search_id;
    const bool dispatch_now = commit || !state.settings.search_on_enter;
    // The top-bar query is global now; page-local searches have their own
    // buffers and are never driven by this field.
    state.local_search_active = false;
    state.local_search_results.clear();
    if (!dispatch_now)
    {
        // A fresh draft is not committed; a prefetch that finishes for it
        // must not replace the page on screen.
        state.search_promote_id.store(-1);
    }
    s_last_edit_time = ImGui::GetTime();
    s_pending_search = true;
    s_pending_commit = dispatch_now;
    s_suggest_edit_time = ImGui::GetTime();
    s_suggest_pending = true;
    s_suggest_suppress = false;
    s_suggest_index = -1;
}

// Enter commits the draft (when the option is on). If the matching background
// prefetch already finished, its page is swapped in immediately.
static void commit_search(AppState &state)
{
    s_suggest_pending = false;
    s_suggest_suppress = true;

    if (search_edit_buffer(state)[0] != '\0' && state.current_tab != Tab::Home)
        enter_home_for_global_search(state);

    if (!state.settings.search_on_enter)
    {
        s_last_edit_time = 0.0;
        s_pending_search = true;
        s_pending_commit = true;
        return;
    }

    std::snprintf(state.search_buffer, sizeof(state.search_buffer), "%s",
                  state.search_draft);
    const int id = state.search_id.load();
    if (state.search_prefetch_id.load() == id)
    {
        std::atomic_store(&state.search_results,
                          std::atomic_load(&state.search_prefetch_results));
        std::atomic_store(&state.search_album_results,
                          std::atomic_load(&state.search_prefetch_album_results));
        std::atomic_store(&state.search_artist_results,
                          std::atomic_load(&state.search_prefetch_artist_results));
        std::atomic_store(&state.search_top,
                          std::atomic_load(&state.search_prefetch_top));
        // Consumed: do not let a second Enter reuse this page.
        state.search_prefetch_id.store(-1);
        std::atomic_store(&state.search_prefetch_results,
                          std::make_shared<const std::vector<Track>>());
        std::atomic_store(&state.search_prefetch_album_results,
                          std::make_shared<const std::vector<AlbumSummary>>());
        std::atomic_store(&state.search_prefetch_artist_results,
                          std::make_shared<const std::vector<ArtistSummary>>());
        std::atomic_store(&state.search_prefetch_top,
                          std::make_shared<const TopResult>());
        {
            std::lock_guard<std::mutex> lock(state.fetch_error_mutex);
            state.search_failed = false;
            state.search_error_msg.clear();
        }
        state.current_playlist_source = PlaylistSource::SEARCH;
        state.search_loading = false;
        state.search_promote_id.store(-1);
        s_pending_search = false;
        s_pending_commit = false;
        s_last_edit_time = 0.0;
    }
    else
    {
        // No prefetched page yet: let the in-flight request (if it is the
        // same generation) publish visibly, or queue one now.
        state.search_promote_id.store(id);
        state.search_loading = true;
        const bool same_in_flight = state.search_worker_active.load() &&
                                    state.search_worker_id.load() == id;
        s_pending_search = !same_in_flight;
        s_pending_commit = !same_in_flight;
        s_last_edit_time = 0.0;
    }
    state.repaint_requested = true;
}

// Typeahead has its own, shorter debounce than the full search: the dropdown
// should follow the typing, while the search itself waits for a real pause.
static void dispatch_suggestions(AppState &state)
{
    if (!s_suggest_pending || ImGui::GetTime() - s_suggest_edit_time < tunable("search.suggest_debounce_sec"))
        return;
    s_suggest_pending = false;
    const char *edit = search_edit_buffer(state);
    if (edit[0] == '\0')
        return;
    state.queued_search_suggest = edit;
    state.search_suggest_dirty = true;
    state.search_suggest_loading = true;
    ++state.search_suggest_id;
}

static void dispatch_search(AppState &state)
{
    if (!s_pending_search)
        return;
    const bool prefetch = state.settings.search_on_enter && !s_pending_commit;
    // Prefetch a little sooner than the visible search: by the time Enter is
    // pressed the page is usually already parked and ready to swap in.
    const double debounce = prefetch
                                ? std::min(0.35, (double)tunable("search.debounce_sec"))
                                : (double)tunable("search.debounce_sec");
    if ((ImGui::GetTime() - s_last_edit_time) < debounce)
        return;
    s_pending_search = false;
    s_pending_commit = false;
    const int current_id = state.search_id;
    const std::string query = prefetch ? std::string(search_edit_buffer(state))
                                       : std::string(state.search_buffer);
    if (prefetch && query.empty())
        return;

    if (query.empty())
    {
        if (state.search_id == current_id)
        {
            std::atomic_store(&state.search_results,
                              std::make_shared<const std::vector<Track>>());
            std::atomic_store(&state.search_album_results,
                              std::make_shared<const std::vector<AlbumSummary>>());
            std::atomic_store(&state.search_artist_results,
                              std::make_shared<const std::vector<ArtistSummary>>());
            std::atomic_store(&state.search_top,
                              std::make_shared<const TopResult>());
            state.search_loading = false;
            state.search_category_dirty.store(0);
            if (state.current_tab == Tab::Home)
                state.current_playlist_source = PlaylistSource::HOME;
        }
        return;
    }

    // Global search always shows its results on Home. With "Search only on
    // Enter", background prefetching happens while staying on the current
    // page; Enter commits and switches to Home. Otherwise switch as soon as
    // the debounced query is dispatched. Page-local searches (Downloads,
    // Playlists, Podcasts, Artists) have separate fields and are untouched.
    if (!prefetch && state.current_tab != Tab::Home)
        enter_home_for_global_search(state);

    // Only a committed/visible query becomes a recent search; prefetches for
    // text the user is still editing do not.
    if (!prefetch)
    {
        auto it = std::find(state.search_recent.begin(), state.search_recent.end(), query);
        if (it != state.search_recent.end())
            state.search_recent.erase(it);
        state.search_recent.insert(state.search_recent.begin(), query);
        if (state.search_recent.size() > (size_t)tunable_int("search.recent_max"))
            state.search_recent.resize((size_t)tunable_int("search.recent_max"));
        save_search_recent(state.search_recent);
        state.search_loading = true;
        state.search_category_dirty.store(0);
    }

    // Keep the previous results and top card on screen until the new ones
    // land: clearing here made every pause while typing blank the page for
    // the whole round trip. The worker publishes local and online rows
    // together (merge_local_search_results).
    state.queued_search = query;
    state.queued_search_prefetch = prefetch;
    state.search_dirty = true;
}

// Fixed-slot Back / Forward button: subtle 28px circular icon button with a
// faint translucent fill so it stays readable over dark/accent backdrops.
static bool header_nav_button(const char *id, UiIcon icon, ImVec2 pos, float size,
                              bool enabled, const char *tooltip)
{
    ImGui::SetCursorPos(pos);
    if (!enabled)
        ImGui::BeginDisabled();
    ImGui::PushID(id);
    ImGui::InvisibleButton("##nav", ImVec2(size, size));
    const ImVec2 nav_min = ImGui::GetItemRectMin();
    const ImVec2 nav_max = ImGui::GetItemRectMax();
    const ui_kbd::ItemResult kb = enabled ? ui_kbd::item(size * 0.5f)
                                          : ui_kbd::ItemResult{};
    const bool item_hovered = ImGui::IsItemHovered();
    const bool hovered = enabled && (item_hovered || kb.focused);
    const bool clicked = enabled && (ImGui::IsItemClicked() || kb.activated);
    ImGui::PopID();
    if (!enabled)
        ImGui::EndDisabled();

    const ImVec2 center((nav_min.x + nav_max.x) * 0.5f,
                        (nav_min.y + nav_max.y) * 0.5f);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float radius = size * 0.5f;
    const ImU32 bg = ui_overlay_u32(enabled ? (hovered ? 0.16f : 0.10f) : 0.04f);
    dl->AddCircleFilled(center, radius, bg, 28);
    dl->AddCircle(center, radius,
                  hovered ? ui_accent_u32(0.50f)
                          : ui_overlay_u32(enabled ? 0.10f : 0.045f),
                  28, 1.0f);
    const ImU32 col = !enabled
                          ? ui_with_alpha(ui_text_u32(), 0.40f)
                          : ui_with_alpha(ui_text_u32(), hovered ? 1.0f : 0.92f);
    const float icon_s = size * 0.48f;
    ui_draw_icon(dl, icon, center, icon_s, col, 1.7f);
    if (hovered)
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
    if (enabled && item_hovered && tooltip && *tooltip)
        ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

// Compact circular icon-only Refresh button beside the Search pill.
static bool header_refresh_button(AppState &state, const ImVec2 &pos, float diameter)
{
    const UiMetrics &m = ui_m();
    const ImVec2 p0(pos.x, pos.y);
    const ImVec2 p1(p0.x + diameter, p0.y + diameter);
    const ImVec2 center((p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f);

    ImGui::SetCursorScreenPos(p0);
    ImGui::InvisibleButton("##header_refresh", ImVec2(diameter, diameter));
    const bool hovered = ImGui::IsItemHovered();
    const bool held = ImGui::IsItemActive();
    const bool clicked = ImGui::IsItemClicked();
    const bool busy = state.home_refreshing.load();
    if (hovered)
    {
        ImGui::SetMouseCursor(busy ? ImGuiMouseCursor_Arrow : ImGuiMouseCursor_Hand);
        ImGui::SetTooltip(busy ? "Refreshing Home feed..."
                               : "Refresh Home feed (does not re-run search)");
    }

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float radius = diameter * 0.5f;
    const float pulse = busy ? 0.5f + 0.5f * sinf((float)ImGui::GetTime() * 5.0f) : 0.0f;
    const ImU32 bg = busy ? ui_accent_u32(0.06f + 0.035f * pulse)
                          : (held ? ui_accent_u32(0.18f)
                                  : (hovered ? ui_accent_u32(0.10f)
                                             : ui_overlay_u32(0.06f)));
    dl->AddCircleFilled(center, radius, bg, 28);
    const ImU32 border = busy ? ui_accent_u32(0.34f + 0.22f * pulse)
                              : (hovered ? ui_accent_u32(0.55f)
                                         : ui_with_alpha(ui_border_u32(), 0.85f));
    dl->AddCircle(center, radius, border, 28, 1.0f);

    const float icon = 17.0f * m.layout_scale;
    const float spin = busy ? (float)ImGui::GetTime() * 4.5f : 0.0f;
    if (busy && ui_animations_enabled())
        ui_anim_request();
    const ImU32 icon_col = busy ? ui_accent_text_u32()
                                : (hovered ? ui_accent_text_u32() : ui_text_dim_u32());
    ui_draw_icon(dl, UiIcon::Refresh, center, icon, icon_col, 1.7f, spin);
    return clicked && !busy;
}

struct SuggestEntry
{
    int kind = 0; // 0 = recent/local query, 1 = YouTube query, 2 = music item
    std::string text;
    SearchSuggestionItem item;
};

static std::string suggest_lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)std::tolower(c); });
    return s;
}

static void apply_search_suggestion(AppState &state, const SuggestEntry &entry)
{
    if (entry.kind == 2)
    {
        const SearchSuggestionItem &it = entry.item;
        if (it.kind == "song" || it.kind == "video")
        {
            Track t;
            t.id = it.id;
            t.title = it.title;
            t.artist = it.artist;
            t.album = it.album;
            t.thumbnail_url = it.thumbnail_url;
            ui_play_track(state, t, -1);
        }
        else if (it.kind == "album")
            open_album_view(state, it.id);
        else if (it.kind == "artist")
            open_artist_view(state, it.id, it.title);
    }
    else
    {
        ui_set_search(state, entry.text);
        s_last_edit_time = 0.0; // run this query now instead of debouncing
        s_pending_search = true;
        s_suggest_pending = false;
        ++state.search_suggest_id; // drop any in-flight suggestions
        state.search_suggest_loading = false;
        std::atomic_store(&state.search_suggestions,
                          std::make_shared<const SearchSuggestions>());
    }
    s_suggest_suppress = true;
    s_suggest_index = -1;
}

// Dropdown under the search field: local recents, YouTube query suggestions,
// and the songs/albums/artists YouTube recommends for the query. Rendered as
// a popup so it floats above the content and closes on an outside click.
// --- Search typeahead -------------------------------------------------
// The dropdown is a deferred overlay: prepared while the header is drawn
// (it needs the input's rect and this frame's key state) and rendered after
// every other window, which keeps it on top without the focus theft a popup
// causes. Clicking the search field must always leave the caret in the field.
static std::vector<SuggestEntry> s_suggest_entries;
static bool s_suggest_has_query = false;
static bool s_suggest_has_item = false;
static bool s_suggest_field_active = false;
static bool s_suggest_overlay_hovered = false;
static ImVec2 s_suggest_pos(0.0f, 0.0f);
static ImVec2 s_suggest_size(0.0f, 0.0f);
static float s_suggest_row_w = 0.0f;
static float s_suggest_view_h = 0.0f;

static void prepare_search_suggestions(AppState &state, ImVec2 field_min, ImVec2 field_max,
                                       bool search_active)
{
    s_suggest_enter_consumed = false;
    s_suggest_entries.clear();
    s_suggest_has_query = false;
    s_suggest_has_item = false;
    s_suggest_field_active = search_active;

    const UiMetrics &m = ui_m();
    const std::string query(search_edit_buffer(state));
    const std::string ql = suggest_lower(query);

    std::unordered_set<std::string> seen;
    if (query.empty())
    {
        for (const std::string &recent : state.search_recent)
        {
            if (s_suggest_entries.size() >= (size_t)tunable_int("search.suggest_songs"))
                break;
            s_suggest_entries.push_back({0, recent, {}});
        }
    }
    else
    {
        for (const std::string &recent : state.search_recent)
        {
            if (s_suggest_entries.size() >= (size_t)tunable_int("search.suggest_artists"))
                break;
            const std::string rl = suggest_lower(recent);
            if (rl == ql || rl.find(ql) == std::string::npos || !seen.insert(rl).second)
                continue;
            s_suggest_entries.push_back({0, recent, {}});
        }
        auto sugg = std::atomic_load(&state.search_suggestions);
        if (sugg)
        {
            for (const SearchSuggestionQuery &q : sugg->queries)
            {
                if (s_suggest_entries.size() >= (size_t)tunable_int("search.suggest_more"))
                    break;
                const std::string t = suggest_lower(q.text);
                if (t.empty() || !seen.insert(t).second)
                    continue;
                s_suggest_entries.push_back({q.history ? 0 : 1, q.text, {}});
            }
            for (const SearchSuggestionItem &it : sugg->items)
            {
                if (s_suggest_entries.size() >= (size_t)tunable_int("search.suggest_total"))
                    break;
                s_suggest_entries.push_back({2, {}, it});
            }
        }
    }

    const float pad = m.space_2;
    const float query_h = 34.0f * m.layout_scale;
    const float item_h = 54.0f * m.layout_scale;
    float content_h = 0.0f;
    for (const SuggestEntry &e : s_suggest_entries)
    {
        if (e.kind == 2)
        {
            content_h += item_h;
            s_suggest_has_item = true;
        }
        else
        {
            content_h += query_h;
            s_suggest_has_query = true;
        }
    }
    if (s_suggest_has_query && s_suggest_has_item)
        content_h += m.space_1 + 1.0f;
    if (state.search_suggest_loading.load() && s_suggest_entries.empty())
        content_h = query_h;
    s_suggest_view_h = std::min(content_h, (float)tunable_int("search.suggest_height") * m.layout_scale);
    const float width = std::max(300.0f * m.layout_scale, field_max.x - field_min.x);
    s_suggest_pos = ImVec2(field_min.x, field_max.y + 6.0f * m.layout_scale);
    s_suggest_size = ImVec2(width, s_suggest_view_h + pad * 2.0f);
    s_suggest_row_w = width - pad * 2.0f;

    const int n = (int)s_suggest_entries.size();
    if (search_active && n > 0)
    {
        if (ImGui::IsKeyPressed(ImGuiKey_DownArrow))
        {
            s_suggest_index = s_suggest_index + 1 >= n ? 0 : s_suggest_index + 1;
            ui_anim_request();
        }
        else if (ImGui::IsKeyPressed(ImGuiKey_UpArrow))
            s_suggest_index = s_suggest_index <= 0 ? n - 1 : s_suggest_index - 1;
        else if (ImGui::IsKeyPressed(ImGuiKey_Escape))
        {
            s_suggest_suppress = true;
            s_suggest_index = -1;
        }
        else if ((ImGui::IsKeyPressed(ImGuiKey_Enter) || ImGui::IsKeyPressed(ImGuiKey_KeypadEnter)) &&
                 s_suggest_index >= 0 && s_suggest_index < n)
        {
            s_suggest_enter_consumed = true;
            apply_search_suggestion(state, s_suggest_entries[s_suggest_index]);
        }
    }
}

// Input id of the last guest-home search field, so the page can keep that
// field mounted while the user is typing in it without leaving a duplicate
// search box above results when the query came from the top bar.
static ImGuiID g_home_search_input_id = 0;

// Home carries its own search field. The feed can legitimately be empty --
// guest mode, a failed refresh, or no recommendations yet -- and an empty page
// is the worst place to discover that search still works without an account.
// It writes the shared buffer and reuses the top bar's debounce, so typing
// here behaves exactly like typing in the header field.
void ui_home_search_field(AppState &state, float width)
{
    const UiMetrics &m = ui_m();
    const float avail = ImGui::GetContentRegionAvail().x;
    if (width <= 0.0f)
        width = std::min(avail, 620.0f * m.layout_scale);
    width = std::max(120.0f, std::min(width, avail));
    const float field_h = std::max(m.control_h, 46.0f * m.layout_scale);

    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(40.0f * m.layout_scale,
                               (field_h - ImGui::GetFontSize()) * 0.5f));
    ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, m.radius_sm);
    ImGui::PushStyleColor(ImGuiCol_FrameBg, ui_c().frame_bg);
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ui_c().frame_bg_hovered);
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ui_c().frame_bg_active);
    // The border and the icon are drawn manually below so focus can tint them.
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
    ImGui::SetNextItemWidth(width);
    ImGui::SetNextItemAllowOverlap();
    if (state.focus_search_requested)
    {
        ImGui::SetKeyboardFocusHere();
        state.focus_search_requested = false;
    }
    const bool home_entered =
        ImGui::InputTextWithHint("##home_search", "Search songs, albums, artists",
                                 search_edit_buffer(state), 512,
                                 ImGuiInputTextFlags_EnterReturnsTrue);
    g_home_search_input_id = ImGui::GetItemID();
    if (ImGui::IsItemEdited() && !home_entered)
        on_search_edit(state);
    const ui_kbd::ItemResult home_search_kb = ui_kbd::item(m.radius_sm);
    if (home_search_kb.activated)
        state.focus_search_requested = true;
    if (home_entered)
    {
        commit_search(state);
        if (ui_kbd::enabled())
        {
            ImGui::ClearActiveID();
            ui_kbd::request_default_focus();
        }
    }
    ImGui::PopStyleColor(6);
    ImGui::PopStyleVar(2);

    const ImVec2 field_pos = ImGui::GetItemRectMin();
    const ImVec2 field_max = ImGui::GetItemRectMax();
    const bool active = ImGui::IsItemActive();
    state.search_editing = state.search_editing || active;
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRect(field_pos, field_max,
                (active || hovered) ? ui_accent_u32(0.45f) : ui_border_u32(),
                m.radius_sm, 0, 1.0f);
    ui_draw_icon(dl, UiIcon::Search,
                 ImVec2(field_pos.x + 15.0f * m.layout_scale,
                        (field_pos.y + field_max.y) * 0.5f),
                 16.0f * m.layout_scale,
                 (active || hovered) ? ui_accent_text_u32() : ui_text_muted_u32(), 1.5f);
    if (search_edit_buffer(state)[0])
    {
        const float cb_size = field_h * 0.82f;
        ImGui::SetCursorScreenPos(
            ImVec2(field_max.x - cb_size - 4.0f * m.layout_scale,
                   field_pos.y + (field_h - cb_size) * 0.5f));
        if (ui_icon_button("##home_clear_search", UiIcon::Close, cb_size, false, 0, "Clear"))
        {
            ui_reset_search(state);
            std::atomic_store(&state.search_results,
                              std::make_shared<const std::vector<Track>>());
            s_pending_search = false;
            s_last_edit_time = 0.0;
            state.current_playlist_source = PlaylistSource::HOME;
        }
    }
}

bool ui_home_search_field_active()
{
    return g_home_search_input_id != 0 &&
           ImGui::GetActiveID() == g_home_search_input_id;
}

// Called once after every other window has been submitted, so the dropdown
// floats above the content without a popup's focus behaviour.
void draw_search_suggestions_overlay(AppState &state)
{
    if (s_suggest_entries.empty() || s_suggest_suppress)
    {
        s_suggest_overlay_hovered = false;
        return;
    }
    if (!s_suggest_field_active && !s_suggest_overlay_hovered)
        return;

    const UiMetrics &m = ui_m();
    const float pad = m.space_2;
    const float query_h = 34.0f * m.layout_scale;
    const float item_h = 54.0f * m.layout_scale;

    ImGui::SetNextWindowPos(s_suggest_pos);
    ImGui::SetNextWindowSize(s_suggest_size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pad, pad));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, m.radius_md);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    // The pane is painted below, on top of a soft shadow: a flat WindowBg
    // reads as a translucent rectangle floating over text, which looks muddy
    // without a real backdrop blur. Frosted tint + edge highlight matches the
    // hero band's glass treatment.
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    const ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
        ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoNav |
        ImGuiWindowFlags_NoCollapse;
    ImGui::Begin("##search_suggestions", nullptr, flags);
    // Keep the dropdown above the content and the header in ImGui's window
    // order without focusing it (focus would steal the caret from the search
    // field; plain submission order alone is not stable once other windows
    // are focused).
    ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());
    s_suggest_overlay_hovered = ImGui::IsWindowHovered(
        ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByActiveItem);

    {
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 a = ImGui::GetWindowPos();
        const ImVec2 b(a.x + ImGui::GetWindowSize().x, a.y + ImGui::GetWindowSize().y);
        dl->PushClipRectFullScreen();
        for (int i = 4; i >= 1; --i)
        {
            const float grow = (float)i * 2.0f * m.layout_scale;
            dl->AddRectFilled(ImVec2(a.x - grow, a.y - grow * 0.4f + 5.0f),
                              ImVec2(b.x + grow, b.y + grow + 5.0f),
                              IM_COL32(0, 0, 0, 16), m.radius_md + grow);
        }
        dl->PopClipRect();
        ImVec4 bg = ui_c().surface;
        bg.w = 0.97f;
        const ImVec4 tint = ui_backdrop_tint();
        dl->AddRectFilled(a, b, ui_col(bg), m.radius_md);
        dl->AddRectFilled(a, b, ui_col(ImVec4(tint.x, tint.y, tint.z, 0.10f)), m.radius_md);
        if (state.settings.classic_separators)
            dl->AddLine(ImVec2(a.x + m.radius_md * 0.6f, a.y + 1.0f),
                        ImVec2(b.x - m.radius_md * 0.6f, a.y + 1.0f),
                        IM_COL32(255, 255, 255, 16), 1.0f);
        dl->AddRect(a, b, ui_col(ui_c().border), m.radius_md, 0, 1.0f);
    }

    const int n = (int)s_suggest_entries.size();
    if (n == 0)
    {
        ImGui::TextDisabled("Searching suggestions...");
    }
    else
    {
        ImGui::BeginChild("##suggest_list", ImVec2(0.0f, s_suggest_view_h), false,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollbar);
        ImDrawList *dl = ImGui::GetWindowDrawList();
        const ImVec2 base = ImGui::GetCursorScreenPos();
        const float row_w = s_suggest_row_w;
        float y = base.y;
        bool separator_done = false;
        int apply_index = -1;

        for (int i = 0; i < n; ++i)
        {
            const SuggestEntry &e = s_suggest_entries[i];
            if (e.kind == 2 && s_suggest_has_query && !separator_done)
            {
                if (state.settings.classic_separators)
                {
                    dl->AddLine(ImVec2(base.x + m.space_1, y),
                                ImVec2(base.x + row_w - m.space_1, y),
                                ui_border_soft_u32(), 1.0f);
                    y += m.space_1 + 1.0f;
                }
                separator_done = true;
            }
            const float h = e.kind == 2 ? item_h : query_h;
            ImGui::PushID(i);
            ImGui::SetCursorScreenPos(ImVec2(base.x, y));
            ImGui::InvisibleButton("##suggestion", ImVec2(row_w, h));
            const bool hovered = ImGui::IsItemHovered();
            const bool clicked = ImGui::IsItemClicked();
            if (hovered)
            {
                s_suggest_index = i;
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            }
            if (clicked)
                apply_index = i;

            const ImVec2 rmin(base.x, y);
            const ImVec2 rmax(base.x + row_w, y + h);
            if (s_suggest_index == i)
                dl->AddRectFilled(rmin, rmax, ui_accent_u32(0.12f), m.radius_sm);
            else if (hovered)
                dl->AddRectFilled(rmin, rmax, ui_overlay_u32(0.05f), m.radius_sm);

            if (e.kind == 2)
            {
                const float art = 36.0f * m.layout_scale;
                const ImVec2 amin(rmin.x + m.space_2, y + (h - art) * 0.5f);
                const ImVec2 amax(amin.x + art, amin.y + art);
                const UiIcon fallback = e.item.kind == "album" ? UiIcon::Album
                                        : e.item.kind == "artist" ? UiIcon::Artist
                                                                  : UiIcon::Play;
                ui_draw_cover(dl, e.item.thumbnail_url, amin, amax, m.radius_sm, 1.0f,
                              fallback, "search_suggest", false, true);
                const float tx = amax.x + m.space_3;
                const float tw = std::max(20.0f, rmax.x - tx - m.space_2);
                const std::string title =
                    ui_ellipsize(g_ui_fonts.medium, 17.0f, e.item.title, tw);
                const std::string sub =
                    ui_ellipsize(g_ui_fonts.body, 14.0f, e.item.subtitle, tw);
                const float title_fs = 17.0f * m.text_scale;
                const float sub_fs = 14.0f * m.text_scale;
                const float text_h = title_fs + (sub.empty() ? 0.0f : sub_fs + 2.0f);
                const float ty = y + (h - text_h) * 0.5f;
                dl->AddText(g_ui_fonts.medium, title_fs, ImVec2(tx, ty),
                            ui_text_u32(), title.c_str());
                if (!sub.empty())
                    dl->AddText(g_ui_fonts.body, sub_fs,
                                ImVec2(tx, ty + title_fs + 2.0f),
                                ui_text_dim_u32(), sub.c_str());
            }
            else
            {
                ui_draw_icon(dl, e.kind == 0 ? UiIcon::History : UiIcon::Search,
                             ImVec2(rmin.x + m.space_2 + 8.0f * m.layout_scale,
                                    y + h * 0.5f),
                             15.0f * m.layout_scale, ui_text_muted_u32(), 1.5f);
                const float tx = rmin.x + m.space_2 + 26.0f * m.layout_scale;
                const float tw = std::max(20.0f, rmax.x - tx - m.space_2);
                const std::string text =
                    ui_ellipsize(g_ui_fonts.body, 16.5f, e.text, tw);
                const float fs = 16.5f * m.text_scale;
                dl->AddText(g_ui_fonts.body, fs, ImVec2(tx, y + (h - fs) * 0.5f),
                            ui_text_dim_u32(), text.c_str());
            }
            ImGui::PopID();
            y += h;
        }
        ImGui::EndChild();

        if (apply_index >= 0 && apply_index < n)
        {
            apply_search_suggestion(state, s_suggest_entries[apply_index]);
            s_suggest_overlay_hovered = false;
        }
    }
    ImGui::End();
    ImGui::PopStyleColor(1);
    ImGui::PopStyleVar(3);
}

void ui_close_search_overlay(AppState &state)
{
    s_suggest_entries.clear();
    s_suggest_has_query = false;
    s_suggest_has_item = false;
    s_suggest_pending = false;
    s_suggest_suppress = true;
    s_suggest_field_active = false;
    s_suggest_overlay_hovered = false;
    s_suggest_index = -1;
    state.search_editing = false;
    state.focus_search_requested = false;
}

void draw_content_header(AppState &state)
{
    const AppLayout l = ui_compute_layout(state, ImGui::GetIO());
    const UiMetrics &m = ui_m();
    ImGuiIO &cache_io = ImGui::GetIO();
    const ImVec2 cache_mouse = cache_io.MousePos;
    const bool cache_mouse_in =
        cache_mouse.x >= l.header_pos.x &&
        cache_mouse.x <= l.header_pos.x + l.header_size.x &&
        cache_mouse.y >= l.header_pos.y &&
        cache_mouse.y <= l.header_pos.y + l.header_size.y;
    static UiRegionCache s_header_cache;
    static uint64_t s_header_cache_sig = 0;
    static bool s_header_cache_have_sig = false;
    static int s_header_fb_w = 0, s_header_fb_h = 0;
    static float s_header_sx = 1.0f, s_header_sy = 1.0f;
    static ImVec2 s_header_pos, s_header_size;
    static double s_header_last_mouse_inside = -100.0;
    static double s_header_stable_since = -100.0;
    static uint64_t s_header_seen_sig = 0;
    const double header_now = ImGui::GetTime();
    if (cache_mouse_in)
        s_header_last_mouse_inside = header_now;
    const float s_header_sx_cur =
        cache_io.DisplayFramebufferScale.x > 0.0f ? cache_io.DisplayFramebufferScale.x
                                                  : 1.0f;
    const float s_header_sy_cur =
        cache_io.DisplayFramebufferScale.y > 0.0f ? cache_io.DisplayFramebufferScale.y
                                                  : 1.0f;
    const int s_header_fb_w_cur =
        (int)(cache_io.DisplaySize.x * s_header_sx_cur);
    const int s_header_fb_h_cur =
        (int)(cache_io.DisplaySize.y * s_header_sy_cur);
    bool header_key_down = false;
    for (int k = ImGuiKey_NamedKey_BEGIN; k < ImGuiKey_NamedKey_END; ++k)
        if (ImGui::IsKeyDown((ImGuiKey)k))
        {
            header_key_down = true;
            break;
        }
    const bool header_io_busy =
        header_key_down || cache_io.WantTextInput ||
        ImGui::IsAnyItemActive() ||
        ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
        ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
        ImGui::IsMouseDown(ImGuiMouseButton_Middle) ||
        cache_io.MouseWheel != 0.0f;
    const bool header_pointer_away =
        !cache_mouse_in && header_now - s_header_last_mouse_inside > 0.6;
    const bool header_kbd_busy =
        ui_kbd::enabled() || ui_kbd::hint_mode() || ui_kbd::popup_open();
    const bool header_popup_open =
        ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel) ||
        ui_tooltip_window_active();
    const bool header_search_busy =
        state.search_editing || state.focus_search_requested ||
        state.search_buffer[0] != '\0' || state.search_draft[0] != '\0' ||
        s_pending_search || s_pending_commit || s_suggest_pending ||
        state.home_refreshing.load();
    const bool header_cache_eligible =
        header_pointer_away && !header_io_busy && !header_kbd_busy &&
        !header_popup_open && !header_search_busy && !state.lyrics_immersive &&
        !state.video_active && state.video_page_alpha <= 0.001f;

    uint64_t header_sig = 0x9e3779b97f4a7c15ULL;
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)state.current_tab);
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)state.right_panel_tab);
    header_sig = side_sig_mix(header_sig, ui_can_go_back(state) ? 1u : 0u);
    header_sig = side_sig_mix(header_sig, ui_can_go_forward(state) ? 1u : 0u);
    header_sig = side_sig_mix(header_sig, l.lyrics_open ? 1u : 0u);
    header_sig = side_sig_mix(header_sig, l.lyrics_docked ? 1u : 0u);
    header_sig = side_sig_float(header_sig, l.lyrics_w);
    header_sig = side_sig_float(header_sig, l.gap);
    header_sig = side_sig_float(header_sig, l.header_pos.x);
    header_sig = side_sig_float(header_sig, l.header_pos.y);
    header_sig = side_sig_float(header_sig, l.header_size.x);
    header_sig = side_sig_float(header_sig, l.header_size.y);
    header_sig = side_sig_mix(header_sig, (uint64_t)s_header_fb_w_cur);
    header_sig = side_sig_mix(header_sig, (uint64_t)s_header_fb_h_cur);
    header_sig = side_sig_float(header_sig, s_header_sx_cur);
    header_sig = side_sig_float(header_sig, s_header_sy_cur);
    header_sig = side_sig_mix(header_sig, (uint64_t)ui_accent_u32(1.0f));
    {
        const UiColors &cols = ui_c();
        header_sig = side_sig_bytes(header_sig, &cols, sizeof(cols));
        const UiMetrics &met = ui_m();
        header_sig = side_sig_bytes(header_sig, &met, sizeof(met));
        const BackdropSampleInputs bi = ui_backdrop_sample_inputs();
        auto bq = [](float v) { return std::roundf(v * 1024.0f) / 1024.0f; };
        header_sig = side_sig_float(header_sig, bq(bi.tint.x));
        header_sig = side_sig_float(header_sig, bq(bi.tint.y));
        header_sig = side_sig_float(header_sig, bq(bi.tint.z));
        header_sig = side_sig_float(header_sig, bq(bi.tint.w));
        header_sig = side_sig_float(header_sig, bq(bi.visibility));
        header_sig = side_sig_float(header_sig, bq(bi.strength));
        header_sig = side_sig_float(header_sig, bq(bi.pulse));
        header_sig = side_sig_float(header_sig, bq(bi.spin));
        header_sig = side_sig_mix(header_sig, (uint64_t)(int)bi.theme);
        header_sig = side_sig_float(header_sig, bi.display_w);
        header_sig = side_sig_float(header_sig, bi.display_h);
        header_sig = side_sig_mix(header_sig, bi.accent_fallback ? 1u : 0u);
        header_sig = side_sig_mix(header_sig, bi.shader ? 1u : 0u);
    }
    const Settings &hs = state.settings;
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)hs.day_mode);
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)hs.classic_separators);
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)hs.animations);
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)hs.glow_separators);
    header_sig = side_sig_mix(header_sig, (uint64_t)(int)hs.accent_from_cover);
    header_sig = side_sig_float(header_sig, hs.ui_scale);
    header_sig = side_sig_float(header_sig, hs.ui_text_scale);
    header_sig = side_sig_float(header_sig, hs.ui_widget_scale);
    header_sig = side_sig_float(header_sig, hs.ui_layout_scale);
    header_sig = side_sig_float(header_sig, hs.glow_separator_strength);
    header_sig = side_sig_float(header_sig, hs.lyrics_panel_width);
    header_sig = side_sig_string(header_sig, hs.accent_color);
    header_sig = side_sig_bytes(header_sig, state.search_buffer,
                                std::strlen(state.search_buffer));
    header_sig = side_sig_bytes(header_sig, state.search_draft,
                                std::strlen(state.search_draft));
    header_sig = side_sig_mix(header_sig, hs.search_on_enter ? 1u : 0u);
    header_sig = side_sig_float(header_sig, ui_theme_is_light() ? 1u : 0u);
    header_sig = side_sig_float(header_sig,
                                std::roundf(ui_theme_progress() * 1024.0f) / 1024.0f);
    if (!s_header_cache_have_sig || header_sig != s_header_seen_sig)
    {
        s_header_seen_sig = header_sig;
        s_header_cache_have_sig = true;
        s_header_stable_since = header_now;
    }
    const bool header_cache_stable = header_now - s_header_stable_since >= 0.5;
    static const bool header_cache_env = []() {
        const char *v = std::getenv("P100_HEADER_CACHE");
        return !(v && v[0] == '0' && v[1] == '\0');
    }();
    const bool header_cache_allowed =
        header_cache_env && header_cache_eligible && header_cache_stable;
    const bool header_cache_matches =
        s_header_cache.valid && s_header_cache_sig == header_sig &&
        s_header_fb_w == s_header_fb_w_cur && s_header_fb_h == s_header_fb_h_cur &&
        s_header_sx == s_header_sx_cur && s_header_sy == s_header_sy_cur &&
        s_header_pos.x == l.header_pos.x && s_header_pos.y == l.header_pos.y &&
        s_header_size.x == l.header_size.x && s_header_size.y == l.header_size.y;

    if (header_cache_allowed && header_cache_matches)
    {
        state.search_editing = false;
        s_suggest_entries.clear();
        s_suggest_field_active = false;
        s_suggest_enter_consumed = false;
        dispatch_search(state);
        dispatch_suggestions(state);
        ui_shell_add_or_draw(ImGui::GetBackgroundDrawList(), s_header_cache.tex,
                             s_header_cache.draw_min, s_header_cache.draw_max,
                             s_header_cache.version);
        return;
    }

    ScopedNoMinSize no_min_size;
    ImGui::SetNextWindowPos(l.header_pos);
    ImGui::SetNextWindowSize(l.header_size);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ui_backdrop_window_bg());
    ImGui::Begin("ContentHeader", nullptr,
                 ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                     ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 wp = ImGui::GetWindowPos();
    const ImVec2 ws = ImGui::GetWindowSize();
    const float header_h = l.header_h;

    // ---- Panel view switcher in the top-right slot ----
    const bool video_visible = state.video_active || state.video_page_alpha > 0.001f;
    const bool panel_docked = l.lyrics_open && l.lyrics_docked;
    const bool show_tabs = l.lyrics_open && (l.lyrics_docked || !video_visible);
    const float tray_w = show_tabs ? ui_right_panel_tabs_width() : 0.0f;
    const float tray_h = ui_right_panel_tabs_height();
    const float edge_pad = 16.0f * m.layout_scale;
    const float main_list_w =
        panel_docked ? std::max(0.0f, ws.x - l.lyrics_w - l.gap) : ws.x;
    float toolbar_right = edge_pad <= main_list_w ? main_list_w - edge_pad : 0.0f;
    if (panel_docked && state.settings.classic_separators)
    {
        const float panel_x = ws.x - l.lyrics_w;
        dl->AddLine(ImVec2(wp.x + panel_x, wp.y),
                    ImVec2(wp.x + panel_x, wp.y + header_h),
                    ui_overlay_u32(0.04f), 1.0f);
    }
    if (show_tabs)
    {
        const float tray_y = (header_h - tray_h) * 0.5f;
        float tray_x;
        if (panel_docked)
        {
            const float panel_x = ws.x - l.lyrics_w;
            tray_x = panel_x + std::max(0.0f, (l.lyrics_w - tray_w) * 0.5f);
        }
        else
        {
            tray_x = std::max(0.0f, ws.x - edge_pad - tray_w);
            toolbar_right = std::min(toolbar_right, tray_x - m.space_4);
        }
        draw_right_panel_tabs(state, ImVec2(wp.x + tray_x, wp.y + tray_y));
    }

    // ---- Back / Forward: fixed left slot on every page ----
    const float nav_size = 28.0f * m.layout_scale;
    const float nav_gap = m.space_2;
    const float nav_y = (header_h - nav_size) * 0.5f;
    const float pad_left = 16.0f * m.layout_scale;
    const bool back_enabled = ui_can_go_back(state);
    const bool forward_enabled = ui_can_go_forward(state);
    if (header_nav_button("##back", UiIcon::ChevronLeft,
                          ImVec2(pad_left, nav_y), nav_size, back_enabled, "Back"))
        ui_go_back(state);
    if (header_nav_button("##forward", UiIcon::ChevronRight,
                          ImVec2(pad_left + nav_size + nav_gap, nav_y), nav_size,
                          forward_enabled, "Forward"))
        ui_go_forward(state);

    // ---- Search pill + separately anchored Home-feed refresh ----
    const float field_h = m.control_h;
    const float field_r = field_h * 0.5f;
    const float fy = (header_h - field_h) * 0.5f;
    const float nav_right = pad_left + nav_size * 2.0f + nav_gap;
    const float refresh_w = field_h;
    const float refresh_gap = m.space_4;
    const float safe_left = nav_right + m.space_4;
    const float max_search_w =
        std::min(420.0f * m.layout_scale,
                 std::max(140.0f * m.layout_scale, main_list_w * 0.55f));
    // Keep Refresh visually detached at the right edge of the list column:
    // it reloads the Home feed, it is not a search control.
    const float refresh_x = std::max(safe_left, toolbar_right - refresh_w);
    const float max_search_right = std::max(safe_left, refresh_x - refresh_gap);
    const float search_w =
        std::max(0.0f, std::min(max_search_w, max_search_right - safe_left));
    const float search_x =
        std::clamp(main_list_w * 0.5f - search_w * 0.5f, safe_left,
                   std::max(safe_left, max_search_right - search_w));
    const bool show_search = search_w >= 44.0f * m.layout_scale;

    state.search_editing = false;
    if (show_search)
    {
        ImGui::SetCursorPos(ImVec2(search_x, fy));
        ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                            ImVec2(36.0f * m.layout_scale,
                                   (field_h - ImGui::GetFontSize()) * 0.5f));
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, field_r);
        ImGui::PushStyleColor(ImGuiCol_FrameBg, ui_c().frame_bg);
        ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, ui_c().frame_bg_hovered);
        ImGui::PushStyleColor(ImGuiCol_FrameBgActive, ui_c().frame_bg_active);
        // Border is drawn manually below so it can animate to the accent on focus.
        ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0, 0, 0, 0));
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ui_c().text_muted);
        ImGui::SetNextItemWidth(search_w);
        // Let the clear button on the right receive clicks while the field is
        // focused; without this the active InputText swallows the first click.
        ImGui::SetNextItemAllowOverlap();
        if (state.focus_search_requested)
        {
            ImGui::SetKeyboardFocusHere();
            state.focus_search_requested = false;
        }
        const bool search_entered =
            ImGui::InputTextWithHint("##global_search", "Search music, artists...",
                                     search_edit_buffer(state), 512,
                                     ImGuiInputTextFlags_EnterReturnsTrue);
        if (ImGui::IsItemEdited() && !search_entered)
            on_search_edit(state);
        const ui_kbd::ItemResult search_kb = ui_kbd::item(field_r);
        if (search_kb.activated)
            state.focus_search_requested = true;
        ImGui::PopStyleColor(6);
        ImGui::PopStyleVar(2);

        const ImVec2 field_pos = ImGui::GetItemRectMin();
        const ImVec2 field_max = ImGui::GetItemRectMax();
        const bool search_active = ImGui::IsItemActive();
        state.search_editing = search_active;
        const bool search_hovered = ImGui::IsItemHovered();
        static float s_search_glow = 0.0f;
        const float glow_target = search_active ? 1.0f : (search_hovered ? 0.35f : 0.0f);
        s_search_glow = ui_anim_approach(s_search_glow, glow_target, 18.0f);
        if (std::fabs(s_search_glow - glow_target) < 0.002f)
            s_search_glow = glow_target;
        else
            ui_anim_request();

        dl = ImGui::GetWindowDrawList();
        if (s_search_glow > 0.01f)
        {
            dl->AddRect(ImVec2(field_pos.x - 1.5f, field_pos.y - 1.5f),
                        ImVec2(field_max.x + 1.5f, field_max.y + 1.5f),
                        ui_accent_u32(0.11f * s_search_glow), field_r + 1.5f, 0, 3.0f);
        }
        const bool light_hdr = ui_theme_is_light();
        const ImU32 border =
            s_search_glow > 0.01f
                ? ui_accent_u32(0.32f + 0.36f * s_search_glow)
                : ui_with_alpha(ui_border_u32(), light_hdr ? 0.82f : 0.78f);
        dl->AddRect(field_pos, field_max, border, field_r, 0, 1.0f);
        ui_draw_icon(dl, UiIcon::Search,
                     ImVec2(field_pos.x + 17.0f * m.layout_scale,
                            (field_pos.y + field_max.y) * 0.5f),
                     15.5f * m.layout_scale,
                     s_search_glow > 0.01f ? ui_accent_text_u32() : ui_text_muted_u32(),
                     1.5f);
        if (!search_active && !search_edit_buffer(state)[0] &&
            search_w > 220.0f * m.layout_scale)
        {
            // Minimalist "/" shortcut keycap badge tucked cleanly at the right
            const float ksz = 19.0f * m.layout_scale;
            const ImVec2 k0(field_max.x - ksz - 10.0f * m.layout_scale,
                            field_pos.y + (field_h - ksz) * 0.5f);
            const ImVec2 k1(k0.x + ksz, k0.y + ksz);
            dl->AddRectFilled(k0, k1, ui_overlay_u32(0.055f), 5.0f * m.layout_scale);
            dl->AddRect(k0, k1, ui_hairline_u32(), 5.0f * m.layout_scale, 0, 1.0f);
            const float kfs = 12.0f * m.text_scale;
            const ImVec2 kts = g_ui_fonts.medium->CalcTextSizeA(kfs, FLT_MAX, 0.0f, "/");
            dl->AddText(g_ui_fonts.medium, kfs,
                        ImVec2((k0.x + k1.x - kts.x) * 0.5f,
                               (k0.y + k1.y - kts.y) * 0.5f),
                        ui_text_muted_u32(), "/");
        }
        if (search_edit_buffer(state)[0])
        {
            const float cb_size = field_h * 0.82f;
            ImGui::SetCursorScreenPos(
                ImVec2(field_max.x - cb_size - 4.0f * m.layout_scale,
                       field_pos.y + (field_h - cb_size) * 0.5f));
            if (ui_icon_button("##clear_search", UiIcon::Close, cb_size, false, 0, "Clear"))
            {
                // Drop every bit of search state so Home falls straight back
                // to its feed. The input releases the active id on this click
                // thanks to SetNextItemAllowOverlap above.
                ui_reset_search(state);
                std::atomic_store(&state.search_results,
                                  std::make_shared<const std::vector<Track>>());
                s_pending_search = false;
                s_last_edit_time = 0.0;
                if (state.current_tab == Tab::Home)
                    state.current_playlist_source = PlaylistSource::HOME;
            }
        }

        if (refresh_x > nav_right)
        {
            if (header_refresh_button(state, ImVec2(wp.x + refresh_x, wp.y + fy),
                                      refresh_w))
                state.refresh_requested = true;
        }

        prepare_search_suggestions(state, field_pos, field_max, search_active);
        // Enter with no highlighted suggestion dispatches the typed query
        // instead of waiting out the debounce (and closes the dropdown).
        if (search_entered)
        {
            if (!s_suggest_enter_consumed)
                commit_search(state);
            // Vim navigation: Enter commits and hands the cursor back to the
            // results, so typing a query never traps the keyboard in the
            // field. Plain mode keeps the old stay-focused behaviour.
            if (ui_kbd::enabled())
            {
                ImGui::ClearActiveID();
                ui_kbd::request_default_focus();
            }
        }
    }
    else if (refresh_x > nav_right)
    {
        if (header_refresh_button(state, ImVec2(wp.x + refresh_x, wp.y + fy),
                                  refresh_w))
            state.refresh_requested = true;
    }

    dispatch_search(state);
    dispatch_suggestions(state);
    if (header_cache_allowed)
    {
        const int x0 = std::clamp(
            (int)std::floor(l.header_pos.x * s_header_sx_cur), 0, s_header_fb_w_cur);
        const int x1 = std::clamp(
            (int)std::floor((l.header_pos.x + l.header_size.x) * s_header_sx_cur), 0,
            s_header_fb_w_cur);
        const int y_top = std::clamp(
            (int)std::floor(l.header_pos.y * s_header_sy_cur), 0, s_header_fb_h_cur);
        const int y_bot = std::clamp(
            (int)std::floor((l.header_pos.y + l.header_size.y) * s_header_sy_cur), 0,
            s_header_fb_h_cur);
        if (x1 - x0 >= 8 && y_bot - y_top >= 8)
        {
            s_header_cache.queue_capture(
                x0, y_top, x1, y_bot, s_header_fb_w_cur, s_header_fb_h_cur,
                s_header_sx_cur, s_header_sy_cur,
                ImVec2((float)x0 / s_header_sx_cur, (float)y_top / s_header_sy_cur),
                ImVec2((float)x1 / s_header_sx_cur, (float)y_bot / s_header_sy_cur));
            s_header_cache_sig = header_sig;
            s_header_fb_w = s_header_fb_w_cur;
            s_header_fb_h = s_header_fb_h_cur;
            s_header_sx = s_header_sx_cur;
            s_header_sy = s_header_sy_cur;
            s_header_pos = l.header_pos;
            s_header_size = l.header_size;
            ImGui::GetWindowDrawList()->AddCallback(&ui_region_cache_capture_cb,
                                                    &s_header_cache);
        }
    }
    ImGui::End();
}
