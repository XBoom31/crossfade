#pragma once

struct UiMetrics;

#include "imgui.h"
#include "ui_icons.h"
#include <string>
#include <vector>

struct AppState;
struct Track;

enum class TrackQuickActions
{
    Default, // Like / Play next / Add to queue
    Queue,   // Like / Move to top / Remove from queue
};

struct TrackRowOptions
{
    bool show_rank = false;
    int rank = 0;
    bool show_album = false;
    bool show_duration = true;
    bool show_plays = false;
    bool show_size = false;
    std::string size_text;
    std::string size_tooltip;
    // Queue-style middle column: party/video provenance takes precedence over
    // the album name instead of showing only the album.
    bool source_context = false;
    // Fallback middle column for queues without album metadata.
    bool show_source = false;
    bool show_delete = false;
    const char *delete_label = "Delete";
    // Draw the inline Delete pill when show_delete is on. Downloads turn this
    // off so deletion stays behind the "Delete offline copy" confirmation.
    bool inline_delete = true;
    // Allow the context-menu / Vim delete action without an inline button.
    bool allow_delete = false;
    bool show_download = false;
    bool show_art_play = true;
    bool compact = false;
    float art_size = 0.0f;
    float progress = -1.0f;
    // Staggered list reveal: the caller passes the list's reveal timestamp
    // (from ui_anim_track_list_reveal) and this row's position.
    double reveal_start = -1.0;
    int reveal_index = 0;
    // Keep the reveal_index stagger even when the scroll-reveal path takes
    // over (used by Home for rows appended by endless scroll, which enter the
    // viewport after the append itself).
    bool stagger_scroll_reveal = false;
    std::string secondary;
    std::string right_text;
    bool selected = false;
    bool auto_play_double_click = true;
    // Draw the shared right-click menu / "More" button. Studio turns this off
    // so its local/beat lists don't offer YouTube-only actions.
    bool show_context_menu = true;
    TrackQuickActions quick_actions = TrackQuickActions::Default;
    // Queue panel: row activation sets queue_play_index instead of calling
    // ui_play_track() (starting a queue row consumes the rows before it).
    bool queue_play = false;
    // Artwork click plays immediately, optionally toggling the active track.
    bool art_click_plays = false;
    bool art_click_toggle_current = false;
    // Highlight a row whose id matches the current track.
    bool mark_current = true;
    // Override the title/secondary copy (e.g. unresolved queue entries).
    std::string title_override;
    bool title_muted = false;
    bool draggable = false;
    const char *drag_type = nullptr;
    // Reserve extra space on the right (e.g. the album page's floating
    // scroll-to-top button column).
    float right_pad = 0.0f;
    // Make the secondary line (artist subtitle) a hoverable link.
    bool artist_link = false;
    // Decouple the row's list/UI index from the source-list index used when
    // starting playback (sorted/filtered views need both).
    int play_index = -1;
    // Duplicate-safe active-row matching: when enabled, only the occurrence at
    // active_entry_index is marked as playing instead of every row sharing the
    // current track id.
    bool use_entry_active = false;
    int entry_index = -1;
    int active_entry_index = -1;
};

struct TrackRowResult
{
    bool hovered = false;
    bool double_clicked = false;
    bool deleted = false;
    std::string deleted_id; // caller performs the actual erase after iteration
    bool menu_open = false;
    bool download_requested = false;
    bool download_remove = false;
    bool clicked = false;
    bool ctrl_clicked = false;
    bool shift_clicked = false;
    // Vim navigation: Enter on the keyboard cursor row. Callers that own a
    // custom play path (auto_play_double_click == false) treat this like a
    // click; the shared row already plays when auto_play is on.
    bool activated = false;
    bool keyboard_focused = false;
    // J / K (Shift) on an editable list: -1 / +1. The page defers the move
    // until after its row loop.
    int move_by = 0;
    bool drop_received = false;
    int drag_from = -1;
    int drop_to = -1;
    // Queue-style quick actions handled by the caller after the row loop.
    bool queue_move_top = false;
    bool queue_remove = false;
    // Vim Delete on a row where context deletion isn't enabled (Queue).
    bool delete_action = false;
    // The artwork itself was clicked (play/toggle already handled by the row).
    bool art_clicked = false;
};

// Shared sizing for track-list rows across Playlists, Downloads and Radio.
// Row height, thumbnail size, padding and title/artist typography all come
// from here so switching tabs never causes a scale jump.
struct UiTrackListMetrics
{
    float art = 0.0f;
    float title_base = 0.0f;
    float meta_base = 0.0f;
    float title_line = 0.0f;
    float meta_line = 0.0f;
    float inner_gap = 0.0f;
    float pad_y = 0.0f;
    float row_h = 0.0f;
    float pitch = 0.0f;
    float row_pad_x = 0.0f;
    float rank_w = 0.0f;
};
UiTrackListMetrics ui_track_list_metrics(float art_size = 0.0f, bool compact = false);
// Shared album-column eligibility: a list shows ALBUM when any row has real
// album metadata (the placeholder "Unknown Album" does not count).
bool ui_track_has_album(const Track &track);
bool ui_tracks_have_album(const std::vector<Track> &tracks);

TrackRowResult ui_track_row(AppState &state, const Track &track, int index, const TrackRowOptions &options = {});
// Column labels matching ui_track_row() geometry (# / TRACK / optional ALBUM /
// DURATION). Options describe the same row shape used by the list below.
void ui_track_row_header(const TrackRowOptions &options, float art_size = 0.0f,
                         bool compact = false);
// Shared muted, letter-spaced ALL-CAPS table header label (Downloads +
// Playlists). `align`: 0 = left, 1 = centre, 2 = right.
void ui_table_header_label(const char *text, const ImVec2 &origin, float height, float x,
                           int align = 0);

// True shortly after main.cpp synthesized a click from a touch tap. Rows use
// it to make a single tap act like the double-click "play" gesture.
extern double g_touch_click_time;
bool ui_touch_tap_recent();
// Matching row pitch for ImGuiListClipper users of ui_track_row().
float ui_track_row_pitch(float art_size, bool compact = false);

// Index of the first row at the top of the current scroll child, for
// viewport-relative reveal staggers: pass `i - ui_reveal_base(list_top, pitch)`
// as TrackRowOptions::reveal_index. Without it a list that is scrolled down
// staggers from the absolute list position, so every visible row waits out the
// full stagger before appearing. `list_top` is the screen Y of the first row
// (GetCursorScreenPos() before the loop). Clipper-based loops can use
// clipper.DisplayStart instead.
int ui_reveal_base(float list_top_screen_y, float row_pitch);

// Hero pill button (Radio / list-page heroes): outlined or accent-filled
// rounded button with icon+label, hover ease and click pulse. Returns true
// when clicked.
bool ui_pill_button(const char *id, const char *label, UiIcon icon, ImVec2 pos,
                    ImVec2 size, bool primary, float alpha, bool enabled,
                    float icon_rotation = 0.0f, bool active = false);
float ui_pill_hover_value(ImGuiID id, bool hovered);
float ui_pill_pulse_value(ImGuiID id, double now, bool clicked);

// Cover-art tile: draws the surface, a fallback icon, then the cached
// thumbnail (fetched async if needed) cover-fitted on top. `scope` tags the
// caller (e.g. "radio", "liked"): while the requested URL has no ready
// texture yet, the last texture that actually rendered for this scope stays
// on screen, so a background list re-scan can never flash
// cover -> placeholder -> cover.
void ui_draw_cover(ImDrawList *dl, const std::string &url, ImVec2 pmin, ImVec2 pmax,
                   float rounding, float alpha, UiIcon fallback, const char *scope = "",
                   bool instant = false, bool skip_texture_fade = false);

// Styled pill-shaped local search/filter field used by pages that keep their
// own filter (Playlists, Downloads, Podcasts, Artists...). Returns true when
// the text changed or the clear button was clicked.
bool ui_filter_field(const char *id, const char *hint, char *buf, size_t buf_size,
                     float width);

// Small outlined pill for hero metadata; returns its width.
float ui_meta_chip(ImDrawList *dl, const UiMetrics &m, const char *text, ImVec2 pos,
                   bool accent, float alpha);

// Hover/pulse maps are keyed by row ImGuiIDs, which embed the row index --
// scrolling a long list grows them without bound. Entries whose eased value
// has settled back to rest are visually identical to a fresh entry, so they
// can be dropped. Call from the owning site when the map gets large.
#include <unordered_map>
#include <cmath>
template <typename MapT>
inline void ui_prune_hover_map(MapT &m)
{
    if (m.size() < 512)
        return;
    for (auto it = m.begin(); it != m.end();)
    {
        if (std::fabs((double)it->second) < 0.003)
            it = m.erase(it);
        else
            ++it;
    }
}
void ui_track_context_menu(AppState &state, const Track &track, bool allow_delete,
                           bool show_download = false, bool *download_requested = nullptr,
                           bool *download_remove = nullptr, bool *delete_requested = nullptr);
void ui_play_track(AppState &state, const Track &track, int index);
void ui_selection_bar(AppState &state, const std::vector<Track> &visible, const char *context,
                      bool allow_like, bool allow_delete, int playlist_index = -1,
                      std::vector<std::string> *deferred_deletes = nullptr);

bool ui_section_header(const char *title, const char *meta = nullptr, const char *action = nullptr);
// Glowing rule for section headers: a soft album-coloured light streak that
// holds near its left end and tapers to nothing at the right. Reserves its own
// vertical space whether or not the effect is enabled, so layout never jumps.
void ui_glow_separator(float width = 0.0f);
bool ui_primary_button(const char *label, const ImVec2 &size = ImVec2(0, 0));
bool ui_secondary_button(const char *label, const ImVec2 &size = ImVec2(0, 0));
bool ui_ghost_button(const char *label, const ImVec2 &size = ImVec2(0, 0));
// Frosted-popup row used by the context menus (track + playlist). Returns true
// when clicked. Matches the track menu styling.
bool ui_menu_row(const char *label, UiIcon icon, bool danger = false,
                 bool chevron = false, bool active = false);
void ui_empty_state(UiIcon icon, const char *title, const char *subtitle = nullptr);
void ui_searching_state(UiIcon icon, const char *title, const char *subtitle = nullptr);
// Inline error state for a failed fetch: error icon, reason, Retry button.
// Returns true in the frame Retry is pressed.
bool ui_error_state(const char *message, const char *retry_label = "Retry");
// Centered guest/sign-in prompt for account-only surfaces. Returns 1 when
// "Sign in" is pressed, 2 for the optional secondary action, 0 otherwise.
int ui_sign_in_state(const char *title, const char *subtitle,
                     const char *secondary_label = nullptr);

struct MediaCardResult
{
    bool hovered = false;
    bool clicked = false;
    bool double_clicked = false;
    bool right_clicked = false;
};

MediaCardResult ui_media_card(const char *id, const std::string &title, const std::string &meta,
                              const std::string &thumb_url, float width, float art_size,
                              bool circular, bool current = false, float alpha = 1.0f,
                              int nav_index = -1);
