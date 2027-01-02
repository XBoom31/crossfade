#include "ui.h"
#include "tunables.h"
#include "ui_backdrop.h"
#include "ui_components.h"
#include "ui_kbd.h"
#include "ui_theme.h"
#include "jokes.h"
#include "ui_icons.h"
#include "auto_sync.h"
#include "lyrics_clock.h"
#include "playback/automix.h"
#include "mpvplayer.h"
#include "texture.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <vector>
#include <cstring>
#include <cmath>
#include <cfloat>
#include <unordered_map>
#include <unordered_set>
#include <mutex>

// ----------------------------------------------------------------------
// Lyrics side panel. Shown next to the track list on the list tabs when
// the bottom-bar toggle is on. The payload is published atomically by the
// fetch worker (see load_lyrics_worker in main.cpp) as a LyricsView that
// bundles the track id with the lines, so a reader never sees lyrics for
// the wrong track.
//
// Layout: a header (album art / track / artist / source) is pinned to the top
// of the panel, above an inner, self-driven scroll region. Every row -- album
// art, title, artist, the sync status and each lyric line -- is centred
// horizontally in the panel. The header deliberately never moves: sizing the
// scroll region from the previous frame's measured height made the first frame
// after a track change lay out differently from the second, so the lyrics
// appeared half-way down the panel and then jumped up. Lyrics now always start
// at the top of the region (with just enough clearance for the edge fade) and
// the active line eases toward the centre of the viewport, clamped to whatever
// scroll range actually exists.
//
// Motion (Spotify-ish): the active line is larger and painted in the app
// accent; other lines dim with distance from it. On a verse change that
// emphasis morphs -- size, colour and the glow used to weight the scroll all
// ease from the old line to the new one (exponential decay, the same feel as
// the app's wheel scroll), and the list eases toward a centre that glides
// along with the morph instead of snapping to the new line. Content fades in
// on load and the top/bottom edges fade into the background. While any of
// that is in motion the panel flags the main loop to hold 60 FPS
// (set_lyrics_animating) so the app's power-saving frame throttling doesn't
// make it choppy.
//
// ImGui 1.92 (vendored here) rasterises fonts on demand, so per-line sizes
// are pushed with PushFont(NULL, size) rather than needing extra fonts.
// ----------------------------------------------------------------------

namespace
{
// Progressive lyric highlight tuning (sidebar; shared timing kernel in
// ui_lyrics_immersive uses the same values).
constexpr float kSweepFeatherScale = 1.4f; // feather = clamp(font * this, 26..44px)
constexpr float kActiveWordLiftPx = 1.9f;    // active word buoyancy (1.5-2.2 px)
constexpr float kLineSettleSec = 0.32f;      // active -> past line settle (280-350 ms)
// Scroll follows an exponential ease; below half a pixel the remaining tail
// is sub-pixel and imperceptible, so snap and stop requesting frames.
constexpr float kScrollSettlePx = 0.5f;
// Set by the sweep spring/handoff when it actually moved this step; consumed
// by the lyrics panel to know whether a frame can be left un-presented.
bool g_sweep_step_moved = false;

// Session-local "this track is instrumental" marks made from the Lyrics
// empty state. Kept separate from fetched payloads so providers can still be
// retried and an explicit user mark always wins for the session. Read by the
// off-thread Auto-Sync scan worker, so protect it with a mutex.
std::unordered_set<std::string> g_instrumental_ids;
std::mutex g_instrumental_mutex;

// App accent (daily colour, synced with dwm/dmenu).

// Ease rate: higher settles faster. ~0.5 s to visually settle.

// Line morph rate: how fast a line slides to its new size/colour when the
// active line moves on. ~0.5 s to settle.

// How long the auto-centre keeps owning the scroll target after the morph
// has finished, before handing control back to manual wheel scrolling.

// Font scale of the active line (1.0 = ordinary lines).

// Draw a single-line string horizontally centred in the available width,
// using the currently-pushed font/colour. Advances the cursor like Text().
void centered_text(const char *text)
{
    float avail = ImGui::GetContentRegionAvail().x;
    float w = ImGui::CalcTextSize(text).x;
    float x = ImGui::GetCursorPosX();
    if (w < avail)
        ImGui::SetCursorPosX(x + (avail - w) * 0.5f);
    ImGui::TextUnformatted(text);
}

// A centred text link. Draws with the currently-pushed font/colour and
// submits a hit-box matching the glyph width. Returns true on click.
bool centered_link(const char *id, const char *text, bool enabled,
                   const char *tooltip)
{
    ImFont *font = ImGui::GetFont();
    const float font_size = ImGui::GetFontSize();
    const ImVec2 ts = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, text);
    float avail = ImGui::GetContentRegionAvail().x;
    float x = ImGui::GetCursorPosX();
    if (ts.x < avail)
        ImGui::SetCursorPosX(x + (avail - ts.x) * 0.5f);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton(id, ImVec2(std::max(1.0f, ts.x), ImGui::GetTextLineHeight()));
    const ui_kbd::ItemResult kb = enabled ? ui_kbd::item(3.0f) : ui_kbd::ItemResult{};
    const bool hovered = enabled && (ImGui::IsItemHovered() || kb.focused);
    const bool clicked = enabled && (ImGui::IsItemClicked() || kb.activated);

    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddText(font, font_size, pos, ImGui::GetColorU32(ImGuiCol_Text), text);
    if (hovered)
    {
        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
        const float y = pos.y + ImGui::GetTextLineHeight() - ui_px(1.0f);
        dl->AddLine(ImVec2(pos.x, y), ImVec2(pos.x + ts.x, y),
                    ui_accent_text_u32(), ui_px(1.2f));
        if (tooltip && *tooltip)
            ImGui::SetTooltip("%s", tooltip);
    }
    return clicked;
}

// Button horizontally centred in the available width.
bool centered_button(const char *label)
{
    float avail = ImGui::GetContentRegionAvail().x;
    float w = ImGui::CalcTextSize(label).x + ImGui::GetStyle().FramePadding.x * 2.0f;
    float x = ImGui::GetCursorPosX();
    if (w < avail)
        ImGui::SetCursorPosX(x + (avail - w) * 0.5f);
    const bool clicked = ImGui::Button(label);
    const ui_kbd::ItemResult kb = ui_kbd::item(ui_m().radius_sm);
    return clicked || kb.activated;
}

// Compact capsule button horizontally centred in the available width.
// ui_pill_button() submits its own hit item, which also advances the cursor to
// the next line; no manual cursor restore is needed (and an unpaired
// SetCursor* would trip ImGui's parent-boundary check).
bool centered_pill(const char *id, const char *label, UiIcon icon, bool primary = false)
{
    const UiMetrics &pm = ui_m();
    const float pill_h = 32.0f * pm.layout_scale;
    const float text_w =
        (label && label[0])
            ? g_ui_fonts.medium
                  ->CalcTextSizeA(16.0f * pm.text_scale, FLT_MAX, 0.0f, label)
                  .x
            : 0.0f;
    const ImVec2 base = ImGui::GetCursorScreenPos();
    const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float pill_w = std::min(
        avail,
        15.0f * pm.layout_scale +
            (text_w > 0.0f ? 8.0f * pm.layout_scale + text_w : 0.0f) +
            pill_h * 0.9f);
    const float x = base.x + std::max(0.0f, (avail - pill_w) * 0.5f);
    return ui_pill_button(id, label, icon, ImVec2(x, base.y),
                          ImVec2(pill_w, pill_h), primary, 1.0f, true);
}

// Loading treatment: three breathing dots plus a shimmering skeleton of
// lyric lines. The skeleton fades in place, so the panel never looks frozen
// while the multi-provider lyrics cascade is running.
void draw_lyrics_loading(const std::string &request_key)
{
    const float avail = ImGui::GetContentRegionAvail().x;
    const float scale = ui_m().layout_scale;
    const double now = ImGui::GetTime();
    const float anim = ui_animations_enabled() ? 1.0f : 0.0f;

    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_dim);
    centered_text(jokes::pick("loading|lyrics|" + request_key, "loading",
                              jokes::kLoadingLines)
                      .c_str());
    ImGui::PopStyleColor();

    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 dot_pos = ImGui::GetCursorScreenPos();
    const float dot_r = 3.2f * scale;
    const float dot_gap = 13.0f * scale;
    const float dots_w = dot_gap * 2.0f;
    for (int i = 0; i < 3; ++i)
    {
        const float phase = (float)now * 2.8f - (float)i * 0.55f;
        const float bob = sinf(phase) * 2.2f * scale * anim;
        const float a = 0.20f + 0.55f * (0.5f + 0.5f * sinf(phase)) * anim;
        const ImVec2 c(dot_pos.x + (avail - dots_w) * 0.5f + (float)i * dot_gap,
                       dot_pos.y + 6.0f * scale + bob);
        dl->AddCircleFilled(c, dot_r, ui_with_alpha(ui_accent_u32(), a), 14);
    }
    ImGui::Dummy(ImVec2(0.0f, 16.0f * scale + ui_px(10.0f)));

    static const float widths[] = {0.62f, 0.80f, 0.48f, 0.72f, 0.56f};
    const float bar_h = 9.0f * scale;
    const float row_gap = 13.0f * scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    for (int i = 0; i < 5; ++i)
    {
        const float w = std::max(24.0f, avail * widths[i]);
        const float x = origin.x + (avail - w) * 0.5f;
        const float y = origin.y + (float)i * (bar_h + row_gap);
        const float breath = 0.5f + 0.5f * sinf((float)now * 1.8f + (float)i * 0.7f);
        const float base_a = anim > 0.0f ? 0.028f + 0.026f * breath : 0.045f;
        dl->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + bar_h),
                          ImGui::GetColorU32(ImVec4(1, 1, 1, base_a)), bar_h * 0.5f);

        const float phase = fmodf((float)now * 0.42f + (float)i * 0.17f, 1.55f) - 0.25f;
        if (anim > 0.0f && phase > 0.0f && phase < 1.0f)
        {
            const float band = w * 0.18f;
            const float centre = x + w * phase;
            const float x0 = std::max(x, centre - band);
            const float x1 = std::min(x + w, centre + band);
            if (x1 > x0)
            {
                const ImU32 clear = ui_with_alpha(ui_accent_u32(), 0.0f);
                const ImU32 glow = ui_with_alpha(ui_accent_u32(), 0.085f);
                dl->AddRectFilledMultiColor(ImVec2(x0, y), ImVec2(centre, y + bar_h),
                                            clear, glow, glow, clear);
                dl->AddRectFilledMultiColor(ImVec2(centre, y), ImVec2(x1, y + bar_h),
                                            glow, clear, clear, glow);
            }
        }
    }
    ImGui::Dummy(ImVec2(0.0f, 5.0f * bar_h + 4.0f * row_gap));
    if (anim > 0.0f)
        ui_anim_request();
}

void centered_wrapped_text(const char *text, ImU32 col, float wrap_size = 0.0f,
                           float max_width = 0.0f, int align = 0,
                           float draw_font_size = 0.0f,
                           float draw_line_height = 0.0f);

// Styled lyrics-only empty state: never falls back to the About/description
// card inside this tab. Text stays at the panel's standard sizes; the state
// uses a roomy icon medallion, a quiet wrapped explanation and compact
// recovery pills instead of the old cramped 13 px badge.
void draw_lyrics_empty_state(AppState &state, const Track &display, bool instrumental)
{
    const UiMetrics &m = ui_m();
    const float avail = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    ImGui::Dummy(ImVec2(0.0f, m.space_5));

    // Icon medallion. The Dummy matches the hand-painted geometry so the
    // cursor advances by exactly the space the circle occupies.
    const float medallion = 48.0f * m.layout_scale;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    const ImVec2 centre(origin.x + avail * 0.5f, origin.y + medallion * 0.5f);
    const float badge_r = medallion * 0.5f;
    const bool light = ui_theme_is_light();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddCircleFilled(centre, badge_r,
                        instrumental ? ui_accent_u32(0.15f)
                                     : (light ? ui_overlay_u32(0.055f)
                                              : ui_overlay_u32(0.045f)),
                        40);
    dl->AddCircleFilled(centre, badge_r, ui_accent_u32(0.045f), 40);
    dl->AddCircle(centre, badge_r,
                  instrumental ? ui_accent_u32(0.48f)
                               : ui_with_alpha(ui_border_u32(), 0.78f),
                  40, 1.0f);
    ui_draw_icon(dl, instrumental ? UiIcon::Equalizer : UiIcon::Lyrics, centre,
                 22.0f * m.layout_scale,
                 instrumental ? ui_accent_text_u32()
                              : ui_with_alpha(ui_text_muted_u32(), 0.96f),
                 1.5f);
    ImGui::Dummy(ImVec2(0.0f, medallion));

    // Standard-size title and wrapped explanation.
    ImGui::Dummy(ImVec2(0.0f, m.space_2));
    ui_push_medium(22.0f);
    ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text);
    centered_text(instrumental ? "Instrumental" : "No lyrics found");
    ImGui::PopStyleColor();
    ImGui::PopFont();

    const char *helper =
        instrumental
            ? "No lyrics are expected for this track."
            : "No lyrics matched this track. Retry the lookup, edit the lyrics in Studio, or mark it as instrumental.";
    const float helper_w = std::min(avail, 310.0f * m.layout_scale);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::max(0.0f, (avail - helper_w) * 0.5f));
    ui_push_small();
    centered_wrapped_text(helper, ui_text_muted_u32(), 0.0f, helper_w, 0);
    ImGui::PopFont();
    ImGui::Dummy(ImVec2(0.0f, m.space_3));

    // Compact action stack, evenly spaced by the shared pill rhythm.
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x, m.space_2));
    if (centered_pill("lyrics_empty_retry", "Retry lyrics", UiIcon::Refresh,
                      !instrumental))
    {
        state.lyrics_refresh_requested = true;
        state.lyrics_force_refresh_requested = true;
    }
    if (centered_pill("lyrics_empty_studio", "Open in Studio", UiIcon::Studio))
        ui_activate_tab(state, Tab::Studio);
    if (instrumental)
    {
        if (centered_pill("lyrics_empty_unmark", "Not instrumental", UiIcon::Close))
        {
            {
                std::lock_guard<std::mutex> lock(g_instrumental_mutex);
                g_instrumental_ids.erase(display.id);
            }
            state.lyrics_refresh_requested = true;
            state.lyrics_force_refresh_requested = true;
            state.repaint_requested = true;
        }
    }
    else if (centered_pill("lyrics_empty_instrumental", "Mark as instrumental",
                           UiIcon::Check))
    {
        if (!display.id.empty())
        {
            std::lock_guard<std::mutex> lock(g_instrumental_mutex);
            g_instrumental_ids.insert(display.id);
        }
        state.repaint_requested = true;
    }
    ImGui::PopStyleVar(); // ItemSpacing
    ImGui::Dummy(ImVec2(0.0f, m.space_3));
}

// Draw a word-wrapped paragraph with EACH visual line centred in the available
// width. Submits a single Dummy of the total height so the caller can hover /
// click / measure the paragraph as one item.
//
// wrap_size: the font size the BREAK DECISIONS are measured at (0 = use the
// size currently drawn at). Splitting it from the draw size is what keeps the
// synced lyrics from re-wrapping mid-morph: those lines are eased between
// base and active size every verse change, and letting the break points follow
// that size made words jump between visual lines and the line snap to a new
// centre. Measuring at a fixed size -- the active size, which is the widest
// the line is ever drawn -- pins the breaks for the payload's lifetime, so a
// verse change only changes glyph size/colour (continuous) and row height.
// Centring and AddText stay on the drawn size, and drawn is never wider than
// the measured one, so nothing overflows.
void centered_wrapped_text(const char *text, ImU32 col, float wrap_size,
                           float max_width, int align,
                           float draw_font_size,
                           float draw_line_height)
{
    ImFont *font = ImGui::GetFont();
    const float font_size =
        draw_font_size > 0.0f ? draw_font_size : ImGui::GetFontSize();
    const float line_h =
        draw_line_height > 0.0f ? draw_line_height : ImGui::GetTextLineHeight();
    float wrap_w = ImGui::GetContentRegionAvail().x;
    if (max_width > 0.0f)
        wrap_w = std::min(wrap_w, max_width);
    if (wrap_w < 1.0f)
        wrap_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float side_pad = (align != 0) ? ui_px(14.0f) : 0.0f;
    const float inner_w = std::max(1.0f, wrap_w - side_pad * 2.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();

    if (wrap_size <= 0.0f)
        wrap_size = font_size;

    // Text never changes while a panel is open, yet the greedy wrap below
    // measures every growing prefix at O(n^2) cost -- and this runs for every
    // lyric line on every 60 FPS karaoke frame. Cache the break offsets per
    // (text, font, wrap size, available width); drawing still uses the live
    // font_size/colour/origin, so morphs and scrolling stay exact.
    struct WrapCacheEntry
    {
        bool used = false;
        uint64_t hash = 0;
        std::string text;
        ImFont *font = nullptr;
        float wrap_size = 0.0f;
        float inner_w = 0.0f;
        std::vector<std::pair<int, int>> lines;
    };
    static WrapCacheEntry s_wrap_cache[256];
    static int s_wrap_next = 0;
    const size_t text_len = std::strlen(text);
    uint64_t wrap_hash = 1469598103934665603ULL;
    for (size_t i = 0; i < text_len; ++i)
    {
        wrap_hash ^= (unsigned char)text[i];
        wrap_hash *= 1099511628211ULL;
    }
    wrap_hash ^= (uint64_t)text_len * 0x9e3779b97f4a7c15ULL;
    uint32_t ws_bits = 0, iw_bits = 0;
    std::memcpy(&ws_bits, &wrap_size, sizeof(ws_bits));
    std::memcpy(&iw_bits, &inner_w, sizeof(iw_bits));
    wrap_hash ^= ((uint64_t)ws_bits << 32) ^ (uint64_t)iw_bits;
    wrap_hash ^= (uint64_t)(uintptr_t)font * 0xbf58476d1ce4e5b9ULL;

    WrapCacheEntry *cached = nullptr;
    if (text_len <= 2048)
    {
        for (WrapCacheEntry &e : s_wrap_cache)
        {
            if (e.used && e.hash == wrap_hash && e.font == font &&
                e.wrap_size == wrap_size && e.inner_w == inner_w &&
                e.text.size() == text_len &&
                std::memcmp(e.text.data(), text, text_len) == 0)
            {
                cached = &e;
                break;
            }
        }
    }

    const ImDrawListFlags saved_flags = dl->Flags;
    dl->Flags |= ImDrawListFlags_TextNoPixelSnap;
    dl->PushClipRect(origin, ImVec2(origin.x + wrap_w, origin.y + 1.0e6f), true);

    float y = origin.y;
    if (cached)
    {
        for (const auto &seg : cached->lines)
        {
            const char *line_start = text + seg.first;
            const char *line_end = text + seg.second;
            float w = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, line_start, line_end).x;
            float x = origin.x;
            if (align < 0)
                x = origin.x + side_pad;
            else if (align > 0)
                x = origin.x + wrap_w - side_pad - w;
            else
                x = origin.x + (wrap_w - w) * 0.5f;
            if (x < origin.x)
                x = origin.x;
            dl->AddText(font, font_size, ImVec2(x, y), col, line_start, line_end);
            y += line_h;
        }
    }
    else
    {
        WrapCacheEntry *store = nullptr;
        if (text_len <= 2048)
        {
            store = &s_wrap_cache[s_wrap_next];
            s_wrap_next = (s_wrap_next + 1) % 256;
            store->used = true;
            store->hash = wrap_hash;
            store->text.assign(text, text_len);
            store->font = font;
            store->wrap_size = wrap_size;
            store->inner_w = inner_w;
            store->lines.clear();
        }
        const char *p = text;
        while (*p)
        {
            while (*p == ' ')
                ++p;
            if (!*p)
                break;

            const char *line_start = p;
            const char *line_end = p;
            const char *last_space = nullptr;
            const char *q = p;
            while (*q)
            {
                if (*q == '\n')
                {
                    line_end = q; // forced break (long verse split)
                    break;
                }
                if (*q == ' ')
                    last_space = q;
                const char *cand = q + 1;
                float w = font->CalcTextSizeA(wrap_size, FLT_MAX, 0.0f, line_start, cand).x;
                if (w > inner_w)
                {
                    if (last_space && last_space > line_start)
                        line_end = last_space; // break on the last word boundary
                    else if (q > line_start)
                        line_end = q; // unbreakable word: break just before it
                    else
                        line_end = cand; // single glyph wider than the line
                    break;
                }
                line_end = cand;
                ++q;
            }
            if (*q == '\0')
                line_end = q;

            if (store)
                store->lines.emplace_back((int)(line_start - text), (int)(line_end - text));
            float w = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, line_start, line_end).x;
            float x = origin.x;
            if (align < 0)
                x = origin.x + side_pad;
            else if (align > 0)
                x = origin.x + wrap_w - side_pad - w;
            else
                x = origin.x + (wrap_w - w) * 0.5f;
            if (x < origin.x)
                x = origin.x;
            dl->AddText(font, font_size, ImVec2(x, y), col, line_start, line_end);
            y += line_h;

            p = line_end;
            if (*p == '\n')
                ++p;
            while (*p == ' ')
                ++p;
        }
    }

    dl->PopClipRect();
    dl->Flags = saved_flags;

    float h = y - origin.y;
    if (h <= 0.0f)
        h = line_h;
    ImGui::Dummy(ImVec2(wrap_w, h));
}

// Resolve whether `line_index` is before, at, or after the ratcheted lead
// progress line.
static void lyric_progress_line_state(const LyricsProgressView &p, int line_index,
                                      bool &past, bool &active, bool &future)
{
    past = active = future = false;
    if (p.line < 0 || line_index > p.line)
        future = true;
    else if (line_index < p.line)
        past = true;
    else
        active = true;
}

static float lyric_fill_clamped(float v)
{
    if (!std::isfinite(v))
        return 0.0f;
    return std::max(0.0f, std::min(1.0f, v));
}

// Pixel width of the filled portion of word `wi` using the ratcheted
// line/word/syllable/fill tuple. Each syllable's own laid-out width is
// measured at the exact rendered font size; never interpolate across a
// multi-line/total-layout width.
static float lyric_progress_word_fill_px(const LyricWord &w, int wi,
                                         const LyricsProgressView &p,
                                         bool line_past, bool line_active,
                                         ImFont *font, float font_size,
                                         float word_width)
{
    if (word_width <= 0.0f || line_past)
        return std::max(0.0f, word_width);
    if (!line_active || p.word < 0 || wi > p.word)
        return 0.0f;
    if (wi < p.word)
        return std::max(0.0f, word_width);
    const float fill01 = lyric_fill_clamped(p.fill);
    if (w.syllables.empty())
        return std::clamp(word_width * fill01, 0.0f, word_width);
    if (p.syllable < 0)
        return 0.0f;
    float cursor = 0.0f;
    for (std::size_t si = 0; si < w.syllables.size(); ++si)
    {
        const LyricSyllable &s = w.syllables[si];
        const float sw = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f,
                                             s.text.c_str()).x;
        if (sw <= 0.01f)
            continue;
        if ((int)si < p.syllable)
        {
            cursor += sw;
            continue;
        }
        if ((int)si == p.syllable)
            return std::clamp(cursor + sw * fill01, 0.0f, word_width);
        break;
    }
    return std::clamp(cursor, 0.0f, word_width);
}

// Word-by-word renderer for the docked sidebar lyrics panel. Wraps cleanly into
// rows at `wrap_size` (matching centered_wrapped_text so active lines never
// re-wrap mid-morph), aligns left/center/right for duets, and sweeps each word
// from dim to crisp accent with a subtle vocal cadence lift.
bool draw_sidebar_word_line(const std::vector<LyricWord> &words,
                            const std::string &full_text,
                            int line_index, const LyricsProgressView &progress,
                            double tplay, ImVec4 lit_col, ImVec4 dim_col,
                            float wrap_size, float max_width, int align,
                            float draw_font_size, float draw_line_height,
                            bool motion, int span_id = 0,
                            double next_line_start = -1.0,
                            bool past_handoff = false,
                            float past_finish_t = 1.0f,
                            float past_settle_t = 1.0f,
                            ImVec4 past_col = ImVec4(0.0f, 0.0f, 0.0f, 0.0f),
                            bool *visual_motion = nullptr)
{
    if (visual_motion)
        *visual_motion = false;
    if (words.empty())
        return false;
    ImFont *font = ImGui::GetFont();
    const float font_size =
        draw_font_size > 0.0f ? draw_font_size : ImGui::GetFontSize();
    const float line_h =
        draw_line_height > 0.0f ? draw_line_height : ImGui::GetTextLineHeight();
    float wrap_w = ImGui::GetContentRegionAvail().x;
    if (max_width > 0.0f)
        wrap_w = std::min(wrap_w, max_width);
    if (wrap_w < 1.0f)
        wrap_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);
    const float side_pad = (align != 0) ? ui_px(14.0f) : 0.0f;
    const float inner_w = std::max(1.0f, wrap_w - side_pad * 2.0f);
    if (wrap_size <= 0.0f)
        wrap_size = font_size;

    const bool has_spaces = full_text.find(' ') != std::string::npos;
    bool provider_encodes_spaces = false;
    for (const LyricWord &w : words)
    {
        if (!w.text.empty() && (w.text.back() == ' ' || w.text.back() == '\t'))
        {
            provider_encodes_spaces = true;
            break;
        }
    }
    const float sp_wrap = font->CalcTextSizeA(wrap_size, FLT_MAX, 0.0f, " ").x;
    const float sp_draw = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, " ").x;

    // Reused scratch (the active + background word lines call this every
    // 60 FPS frame; avoid five heap allocations per call).
    static std::vector<float> w_wrap, adv_wrap, w_draw, adv_draw;
    w_wrap.resize(words.size());
    adv_wrap.resize(words.size());
    w_draw.resize(words.size());
    adv_draw.resize(words.size());
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        const std::string &wt = words[i].text;
        const bool trail_sp = !wt.empty() && (wt.back() == ' ' || wt.back() == '\t');
        const bool need_sp = !provider_encodes_spaces && !trail_sp &&
                             i + 1 < words.size() && has_spaces;
        w_wrap[i] = font->CalcTextSizeA(wrap_size, FLT_MAX, 0.0f, wt.c_str()).x;
        adv_wrap[i] = w_wrap[i] + (need_sp ? sp_wrap : 0.0f);
        w_draw[i] = font->CalcTextSizeA(font_size, FLT_MAX, 0.0f, wt.c_str()).x;
        adv_draw[i] = w_draw[i] + (need_sp ? sp_draw : 0.0f);
    }

    struct Row { std::size_t b, e; float draw_w; };
    static std::vector<Row> rows;
    rows.clear();
    std::size_t rb = 0;
    float rw = 0.0f;
    for (std::size_t i = 0; i < words.size(); ++i)
    {
        if (i > rb && rw + w_wrap[i] > inner_w)
        {
            float dw = 0.0f;
            for (std::size_t k = rb; k < i; ++k)
                dw += (k + 1 < i) ? adv_draw[k] : w_draw[k];
            rows.push_back({rb, i, dw});
            rb = i;
            rw = adv_wrap[i];
        }
        else
        {
            rw += adv_wrap[i];
        }
    }
    if (rb < words.size())
    {
        float dw = 0.0f;
        for (std::size_t k = rb; k < words.size(); ++k)
            dw += (k + 1 < words.size()) ? adv_draw[k] : w_draw[k];
        rows.push_back({rb, words.size(), dw});
    }
    if (rows.empty())
        return false;

    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImDrawListFlags saved_dl_flags = dl->Flags;
    dl->Flags |= ImDrawListFlags_TextNoPixelSnap;
    dl->PushClipRect(origin, ImVec2(origin.x + wrap_w, origin.y + 1.0e6f), true);

    const ImU32 lit_u32 = ImGui::ColorConvertFloat4ToU32(lit_col);
    const ImU32 dim_u32 = ImGui::ColorConvertFloat4ToU32(dim_col);
    const float lift_max = motion ? ui_px(kActiveWordLiftPx) : 0.0f;
    const float feather_px =
        std::clamp(font_size * kSweepFeatherScale, 26.0f, 44.0f);
    const float smooth_dt =
        (float)std::clamp((double)ImGui::GetIO().DeltaTime, 0.0, 0.10);
    const std::uint64_t track_gen = lyrics_track_generation();
    const std::uint64_t seek_epoch = lyrics_seek_epoch();
    bool line_past = false, line_active = false, line_future = false;
    lyric_progress_line_state(progress, line_index, line_past, line_active,
                              line_future);
    (void)line_future;
    const std::vector<lyrics_clock::WordSweepSpans> sweep_spans =
        lyrics_clock::build_word_sweep_spans(
            words,
            next_line_start > 0.0 ? next_line_start
                                  : words.back().end_ms / 1000.0,
            next_line_start);

    // Past-line handoff: keep the outgoing verse bright while it glides up,
    // continue its wipe to the row's right edge over the linger window, then
    // fade into the muted past-line colour.
    if (past_handoff)
    {
        const float finish = std::clamp(past_finish_t, 0.0f, 1.0f);
        const float settle = std::clamp(past_settle_t, 0.0f, 1.0f);
        const float settle_ease = settle * settle * (3.0f - 2.0f * settle);
        ImVec4 blended(
            lit_col.x + (past_col.x - lit_col.x) * settle_ease,
            lit_col.y + (past_col.y - lit_col.y) * settle_ease,
            lit_col.z + (past_col.z - lit_col.z) * settle_ease,
            lit_col.w + (past_col.w - lit_col.w) * settle_ease);
        const ImU32 handoff_lit = ImGui::ColorConvertFloat4ToU32(blended);
        const ImU32 handoff_dim = ImGui::ColorConvertFloat4ToU32(past_col);
        const float feather_half = feather_px * 0.5f;
        float py = origin.y;
        for (std::size_t ri = 0; ri < rows.size(); ++ri)
        {
            const Row &row = rows[ri];
            float x = origin.x;
            if (align < 0)
                x = origin.x + side_pad;
            else if (align > 0)
                x = origin.x + wrap_w - side_pad - row.draw_w;
            else
                x = origin.x + (wrap_w - row.draw_w) * 0.5f;
            if (x < origin.x)
                x = origin.x;
            const float row_x0 = x;
            const float row_x1 = x + row.draw_w;
            const float target_x = row_x1 + feather_half;
            g_sweep_step_moved = false;
            const float sweep_x = ui_lyrics_handoff_sweep(
                track_gen, seek_epoch, line_index, (int)ri, span_id, row_x0,
                row_x1, feather_half, finish);
            if (visual_motion && g_sweep_step_moved)
                *visual_motion = true;
            const bool full = finish >= 1.0f || sweep_x >= target_x - 0.5f;
            auto draw_row = [&](ImU32 col) {
                float cx = x;
                for (std::size_t wi = row.b; wi < row.e; ++wi)
                {
                    dl->AddText(font, font_size, ImVec2(cx, py), col,
                                words[wi].text.c_str());
                    cx += adv_draw[wi];
                }
            };
            if (full)
            {
                draw_row(handoff_lit);
            }
            else
            {
                draw_row(handoff_dim);
                const int v0 = dl->VtxBuffer.Size;
                draw_row(handoff_lit);
                const int v1 = dl->VtxBuffer.Size;
                apply_horizontal_alpha_sweep(
                    dl, v0, v1, sweep_x, feather_px, 1.0f);
            }
            py += line_h;
        }
        dl->PopClipRect();
        dl->Flags = saved_dl_flags;
        ImGui::Dummy(ImVec2(wrap_w, std::max(line_h, py - origin.y)));
        return true;
    }

    float y = origin.y;
    for (std::size_t ri = 0; ri < rows.size(); ++ri)
    {
        const Row &row = rows[ri];
        float x = origin.x;
        if (align < 0)
            x = origin.x + side_pad;
        else if (align > 0)
            x = origin.x + wrap_w - side_pad - row.draw_w;
        else
            x = origin.x + (wrap_w - row.draw_w) * 0.5f;
        if (x < origin.x)
            x = origin.x;
        const float row_x0 = x;
        const float row_x1 = x + row.draw_w;

        int gap_next_wi = -1;
        float gap_lead_sweep_x = 0.0f;
        for (std::size_t wi = row.b; wi < row.e; ++wi)
        {
            const LyricWord &w = words[wi];
            const bool past_word =
                line_past ||
                (line_active && progress.word >= 0 &&
                 (int)wi < progress.word);
            const bool active_word =
                line_active && progress.word >= 0 &&
                (int)wi == progress.word;
            const float fill_w =
                (past_word || active_word)
                    ? lyric_progress_word_fill_px(w, (int)wi, progress,
                                                  line_past, line_active, font,
                                                  font_size, w_draw[wi])
                    : 0.0f;
            const lyrics_clock::WordSweepSpans &wsp = sweep_spans[wi];
            const bool complete =
                past_word ||
                (active_word && fill_w >= w_draw[wi] - 0.01f);
            float lift = 0.0f;
            if (complete)
            {
                const double we = wsp.end_sec;
                const float settle = lyric_fill_clamped(
                    (float)((tplay - we) / 0.22));
                lift = -lift_max * (1.0f - settle * settle);
                if (visual_motion && settle < 0.999f)
                    *visual_motion = true;
            }
            else if (active_word)
            {
                const float p01 = w_draw[wi] > 0.01f
                                      ? lyric_fill_clamped(fill_w / w_draw[wi])
                                      : 0.0f;
                const float eo = 1.0f - (1.0f - p01) * (1.0f - p01);
                lift = -lift_max * eo;
            }
            const float draw_y = y + lift;

            if (!active_word)
            {
                if (past_word)
                {
                    // Match the active word's two-pass draw (dim base + lit
                    // overlay) so a word keeps the exact same colour and weight
                    // once sung instead of darkening as the highlight moves on.
                    dl->AddText(font, font_size, ImVec2(x, draw_y), dim_u32,
                                w.text.c_str());
                    dl->AddText(font, font_size, ImVec2(x, draw_y), lit_u32,
                                w.text.c_str());
                }
                else
                {
                    dl->AddText(font, font_size, ImVec2(x, draw_y), dim_u32,
                                w.text.c_str());
                    if ((int)wi == gap_next_wi && gap_lead_sweep_x > 0.0f)
                    {
                        // Short inter-word gap lead-in: feather the next
                        // word's leading glyphs into the completed sweep.
                        const int v0 = dl->VtxBuffer.Size;
                        dl->AddText(font, font_size, ImVec2(x, draw_y), lit_u32,
                                    w.text.c_str());
                        const int v1 = dl->VtxBuffer.Size;
                        apply_horizontal_alpha_sweep(
                            dl, v0, v1, gap_lead_sweep_x, feather_px, 1.0f);
                    }
                }
                x += adv_draw[wi];
                continue;
            }

            // Compute the exact laid-out active syllable/word segment from the
            // ratcheted visual-time progress tuple.
            float fill01 =
                std::isfinite(progress.fill)
                    ? std::clamp(progress.fill, 0.0f, 1.0f)
                    : 0.0f;
            if (visual_motion && fill01 > 0.0005f && fill01 < 0.9995f)
                *visual_motion = true;
            bool valid_seg = true;
            if (!w.syllables.empty() && progress.syllable < 0)
                valid_seg = false;
            if (!valid_seg)
                fill01 = 0.0f;
            float seg_x0 = x;
            float seg_x1 = x + w_draw[wi];
            double seg_start = wsp.start_sec;
            double seg_end = wsp.end_sec;
            const bool row_final_word = (wi + 1 == row.e);
            const float feather_half = feather_px * 0.5f;
            const int last_syllable = (int)w.syllables.size() - 1;
            const bool at_word_tail =
                w.syllables.empty() || progress.syllable == last_syllable;
            if (!w.syllables.empty() && progress.syllable >= 0)
            {
                float cursor = 0.0f;
                int si = 0;
                for (const LyricSyllable &s : w.syllables)
                {
                    const float sw = font->CalcTextSizeA(
                        font_size, FLT_MAX, 0.0f, s.text.c_str()).x;
                    if (sw <= 0.01f)
                        continue;
                    if (si == progress.syllable)
                    {
                        seg_x0 = x + cursor;
                        seg_x1 = seg_x0 + sw;
                        if ((std::size_t)si < wsp.syllables.size())
                        {
                            seg_start = wsp.syllables[(std::size_t)si].start_sec;
                            seg_end = wsp.syllables[(std::size_t)si].end_sec;
                        }
                        break;
                    }
                    cursor += sw;
                    ++si;
                }
            }
            // The final word on a wrapped row sweeps past the last glyph's
            // right edge by half the feather so its edge fully opens instead
            // of stopping at row_x1 with a gray sliver.
            const float sweep_end_x =
                seg_x1 + (row_final_word ? feather_half : 0.0f);
            float target_x = seg_x0 + fill01 * (sweep_end_x - seg_x0);
            float max_x = sweep_end_x;
            const float min_x = row_x0;
            const double seg_dur = std::max(0.001, seg_end - seg_start);
            const float lag_fill = lyric_fill_clamped(
                (float)((tplay - 0.05 - seg_start) / seg_dur));
            float lag_floor_x =
                seg_x0 + lag_fill * (sweep_end_x - seg_x0);
            bool gap_lead = false;
            const double word_end_eff = wsp.end_sec;
            if (at_word_tail && fill01 >= 0.999f)
            {
                target_x = sweep_end_x;
                max_x = sweep_end_x;
                if (wi + 1 < row.e)
                {
                    const double we = word_end_eff;
                    const double ns = sweep_spans[wi + 1].start_sec;
                    const double gap = ns - we;
                    if (gap > 0.0 && gap <= 0.180 && tplay >= we && tplay < ns)
                    {
                        const float word_end_x = x + w_draw[wi];
                        const float next_x = x + adv_draw[wi];
                        const float ratio =
                            std::clamp((float)((tplay - we) / gap), 0.0f, 1.0f);
                        target_x =
                            word_end_x + ratio * (next_x - word_end_x);
                        max_x = next_x;
                        const float lag_ratio = std::clamp(
                            (float)((tplay - 0.05 - we) / gap), 0.0f, 1.0f);
                        lag_floor_x =
                            word_end_x + lag_ratio * (next_x - word_end_x);
                        gap_lead = true;
                    }
                }
            }
            const float row_hard_max = row_x1 + feather_half;
            if (row_final_word && max_x > row_hard_max)
                max_x = row_hard_max;
            if (max_x > row_hard_max)
                max_x = row_hard_max;
            if (max_x < min_x)
                max_x = min_x;
            double remaining = seg_end - tplay;
            if (next_line_start > tplay)
                remaining = std::min(remaining, next_line_start - tplay);
            g_sweep_step_moved = false;
            const float sweep_x = ui_lyrics_smooth_sweep(
                track_gen, seek_epoch, line_index, (int)ri, span_id, target_x,
                min_x, max_x, lag_floor_x, smooth_dt, remaining);
            if (visual_motion && g_sweep_step_moved)
                *visual_motion = true;
            if (gap_lead)
            {
                gap_next_wi = (int)wi + 1;
                gap_lead_sweep_x = sweep_x;
                if (visual_motion)
                    *visual_motion = true;
            }

            if (complete)
            {
                // Completed active word: same dim base + lit overlay as the
                // in-progress sweep and the settled past-word draw.
                dl->AddText(font, font_size, ImVec2(x, draw_y), dim_u32,
                            w.text.c_str());
                dl->AddText(font, font_size, ImVec2(x, draw_y), lit_u32,
                            w.text.c_str());
            }
            else
            {
                // Dim base text first, unclipped.
                dl->AddText(font, font_size, ImVec2(x, draw_y), dim_u32,
                            w.text.c_str());
                if (fill01 > 0.001f && fill_w > 0.01f)
                {
                    if (at_word_tail && fill01 >= 0.999f)
                    {
                        dl->AddText(font, font_size, ImVec2(x, draw_y),
                                    lit_u32, w.text.c_str());
                    }
                    else
                    {
                        const int v0 = dl->VtxBuffer.Size;
                        dl->AddText(font, font_size, ImVec2(x, draw_y),
                                    lit_u32, w.text.c_str());
                        const int v1 = dl->VtxBuffer.Size;
                        apply_horizontal_alpha_sweep(
                            dl, v0, v1, sweep_x, feather_px, 1.0f);
                    }
                }
            }
            x += adv_draw[wi];
        }
        y += line_h;
    }

    dl->PopClipRect();
    dl->Flags = saved_dl_flags;
    ImGui::Dummy(ImVec2(wrap_w, std::max(line_h, y - origin.y)));
    return true;
}

// Compact instrumental wait indicator (3-dot progress bar) for the sidebar.
// `presence` eases 1 -> 0 when the wait ends so the lyric lines slide up under
// the fading dots instead of jumping as the row disappears.
void draw_sidebar_wait_indicator(float progress, float alpha, float max_width,
                                 bool animate, float presence)
{
    const float p = std::clamp(progress, 0.0f, 1.0f);
    const float pres = std::clamp(presence, 0.0f, 1.0f);
    const float s = pres * pres * (3.0f - 2.0f * pres);
    // Symmetric vertical breathing room around the dots keeps descenders of
    // the finished line above and the incoming line below clear of them.
    const float h = std::max(ui_px(22.0f), ImGui::GetTextLineHeight() + ui_px(8.0f));
    const float slot_h = h * s;
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const float cx = origin.x + max_width * 0.5f;
    const float cy = origin.y + slot_h * 0.5f;
    const float out_alpha = alpha;
    const float t = (float)ImGui::GetTime();
    const ImVec4 acc = ui_c().accent_text;
    const ImVec4 dim = ui_c().text_muted;
    const float spacing = ui_px(12.0f);
    const float base_r = ui_px(3.0f);
    const float wave_gate = animate ? 1.0f : 0.0f;
    const float bob_amp = ui_px(2.2f) * wave_gate * s;
    for (int i = 0; i < 3; ++i)
    {
        const float seg_start = (float)i / 3.0f;
        const float seg_fill = std::clamp((p - seg_start) * 3.0f, 0.0f, 1.0f);
        // A continuous staggered wave keeps the indicator visibly alive while
        // a long intro/gap slowly crawls through one third of its progress.
        // The colour/radius fill still carries the actual wait progress.
        const float phase = t * 7.2f - (float)i * 0.85f;
        const float wave = sinf(phase);
        const float r = base_r * (0.85f + 0.30f * seg_fill) *
                        (0.72f + 0.28f * s) *
                        (1.0f + 0.08f * wave * wave_gate * s);
        ImVec4 c(
            dim.x + (acc.x - dim.x) * seg_fill,
            dim.y + (acc.y - dim.y) * seg_fill,
            dim.z + (acc.z - dim.z) * seg_fill,
            (0.28f + 0.67f * seg_fill) * out_alpha * s);
        const float dx = ((float)i - 1.0f) * spacing;
        dl->AddCircleFilled(ImVec2(cx + dx, cy + wave * bob_amp), r,
                            ImGui::ColorConvertFloat4ToU32(c), 16);
    }
    if (s < 0.999f)
    {
        // Item spacing is still added after a collapsed Dummy; scale it down
        // with presence so the row's total height eases to exactly zero with
        // the indicator. Done via style spacing so no dangling SetCursorPos
        // is left for ImGui's parent-boundary check.
        const float gap_y = ImGui::GetStyle().ItemSpacing.y;
        ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                            ImVec2(ImGui::GetStyle().ItemSpacing.x, gap_y * s));
        ImGui::Dummy(ImVec2(max_width, slot_h));
        ImGui::PopStyleVar();
    }
    else
    {
        ImGui::Dummy(ImVec2(max_width, slot_h));
    }
}

// Per-line eased state. A verse change morphs size/colour/glow from the old
// active line to the new one rather than snapping both in one frame, which is
// what makes the transition read as a single continuous movement.
struct LineState
{
    float scale = 1.0f;     // font scale (1.0 .. tunable("lyrics.active_scale"))
    float glow = 0.0f;      // eased active-ness 0..1 (weights the scroll centre)
    ImVec4 col = ImVec4(0.0f, 0.0f, 0.0f, 0.0f); // colour before the global fade
    lyrics_clock::LineTransition handoff; // active -> past finish/settle
};

ImVec4 sidebar_past_line_color()
{
    const ImVec4 base = ui_c().text_dim;
    return ImVec4(base.x, base.y, base.z, 0.78f);
}

// Unplayed / upcoming lyric text. Distance 0 is the active line's unsung
// tail, which must stay brighter than the next line so the highlight never
// reads as darker than the lyrics below it. Future lines step down gently;
// both themes use the foreground colour so light mode stays dark and legible
// instead of washing out toward white.
ImVec4 sidebar_future_line_color(float dist)
{
    const ImVec4 base = ui_c().text;
    const bool light_mode = ui_theme_is_light();
    const float f = std::clamp((dist - 1.0f) / 8.0f, 0.0f, 1.0f);
    float alpha;
    if (dist <= 0.01f)
        alpha = light_mode ? 0.86f : 0.84f;
    else if (light_mode)
        alpha = 0.74f - 0.24f * f;
    else
        alpha = 0.68f - 0.34f * f;
    return ImVec4(base.x, base.y, base.z, alpha);
}

// Per-track UI animation state (main-thread render only).
struct LyricsAnim
{
    std::string track;
    int last_active = -2;
    bool scroll_init = false;
    float scroll_target = 0.0f;
    // Fractional scroll position owned by the lyrics view. ImGui rounds the
    // real scroll to whole pixels, so easing against GetScrollY() loses any
    // step below 0.5 px and stalls. This accumulator keeps the fraction and
    // only feeds an absolute value to ImGui.
    float scroll_pos = 0.0f;
    bool scroll_pos_valid = false;
    float alpha = 1.0f; // fade-in on load
    float enter = 1.0f; // whole-panel fade/slide when the track changes
    std::vector<LineState> lines;
    bool auto_scroll = false; // auto-centre currently owns scroll_target
    float hold = 0.0f;        // seconds left before it hands control back
    // Manual reading mode: once the user scrolls (wheel or keyboard line
    // focus) auto-follow stays off across verse changes until Resync is
    // pressed. The floating round button eases in while this is set.
    bool manual_scroll = false;
    float resync_alpha = 0.0f;
    float resync_hover = 0.0f;
    // Intro/gap wait dots. key 0 = before the first line, i + 1 = gap after
    // line i. presence eases 1 -> 0 after the wait ends so the row collapses
    // smoothly instead of the lyrics jumping up when it vanishes.
    int wait_key = -1;
    float wait_presence = 0.0f;
    float wait_progress = 0.0f;
};
LyricsAnim g_anim;

bool lyrics_marked_instrumental(const std::string &id)
{
    if (id.empty())
        return false;
    std::lock_guard<std::mutex> lock(g_instrumental_mutex);
    return g_instrumental_ids.find(id) != g_instrumental_ids.end();
}

bool lyrics_track_has_no_lyrics(AppState &state, const Track &display,
                                const std::shared_ptr<const LyricsView> &snap)
{
    (void)state;
    if (display.id.empty())
        return false;
    if (lyrics_marked_instrumental(display.id))
        return true;
    if (snap && snap->track_id == display.id)
        return snap->lyrics.ok &&
               (snap->lyrics.none || snap->lyrics.lines.empty());
    Lyrics cached;
    if (load_lyrics_cache(display.id, cached))
        return cached.ok && (cached.none || cached.lines.empty());
    return false;
}

// The full-page Queue already owns the Up Next list. Entering that page
// redirects the docked right panel away from its own Up Next tab (one-shot)
// and leaving restores whatever tab the user had open before.
void sync_right_panel_for_queue(AppState &state, const Track &display,
                                const std::shared_ptr<const LyricsView> &snap)
{
    const bool on_queue = state.current_tab == Tab::Queue;
    if (on_queue)
    {
        if (state.right_panel_pre_queue_tab < 0)
        {
            state.right_panel_pre_queue_tab =
                std::clamp(state.right_panel_tab, 0, 2);
            const bool no_lyrics = lyrics_track_has_no_lyrics(state, display, snap);
            state.right_panel_tab = no_lyrics ? 2 : 0;
            state.right_panel_auto_about = false;
            state.repaint_requested = true;
        }
        else if (state.right_panel_tab == 1)
        {
            state.right_panel_tab =
                lyrics_track_has_no_lyrics(state, display, snap) ? 2 : 0;
            state.right_panel_auto_about = false;
            state.repaint_requested = true;
        }
    }
    else if (state.right_panel_pre_queue_tab >= 0)
    {
        state.right_panel_tab =
            std::clamp(state.right_panel_pre_queue_tab, 0, 2);
        state.right_panel_pre_queue_tab = -1;
        state.right_panel_auto_about = false;
        state.repaint_requested = true;
    }
}

} // namespace

void apply_horizontal_alpha_sweep(ImDrawList *draw_list, int v0, int v1,
                                  float sweep_x, float feather_px,
                                  float base_alpha)
{
    if (!draw_list || v1 <= v0)
        return;
    const int n = draw_list->VtxBuffer.Size;
    v0 = std::clamp(v0, 0, n);
    v1 = std::clamp(v1, v0, n);
    if (v1 <= v0)
        return;
    const float feather = std::max(0.001f, feather_px);
    const float half = feather * 0.5f;
    const float base = std::clamp(base_alpha, 0.0f, 1.0f);
    for (int i = v0; i < v1; ++i)
    {
        ImDrawVert &vtx = draw_list->VtxBuffer[i];
        // Reversed-edge smoothstep: 1.0 left of the band, tapering to 0.0
        // right of the band, across ~1.5-2 glyphs at the lit edge.
        const float t = std::clamp((sweep_x + half - vtx.pos.x) / feather,
                                  0.0f, 1.0f);
        const float weight = t * t * (3.0f - 2.0f * t) * base;
        if (weight >= 0.9995f)
            continue;
        ImU32 &col = vtx.col;
        const ImU32 a = (col >> IM_COL32_A_SHIFT) & 0xFFu;
        const ImU32 na = (ImU32)((float)a * weight + 0.5f);
        col = (col & ~IM_COL32_A_MASK) | (na << IM_COL32_A_SHIFT);
    }
}

bool lyrics_ui_marked_instrumental(const std::string &id)
{
    return lyrics_marked_instrumental(id);
}

// ----------------------------------------------------------------------
// Shared lyrics-view helpers
//
// The docked panel and the immersive view both need the same answers to
// "which track am I showing?" (crossfade midpoint) and "which line is
// active?" (playback position + user timing offset). Keeping the logic here
// means seeking, pausing, the offset slider and crossfades can never make the
// two views drift apart.
// ----------------------------------------------------------------------

Track lyrics_display_track(const AppState &state)
{
    // Keep the outgoing track on screen until the midpoint of a crossfade,
    // matching the bottom bar. `crossfade_from_track` is captured by the main
    // loop when the fade starts; lyrics are only requested for the incoming
    // track once the visual hand-off happens.
    const bool show_incoming = !state.crossfade_active ||
                               state.crossfade_progress >= 0.5f;
    if (!show_incoming && !state.crossfade_from_track.id.empty())
        return state.crossfade_from_track;

    Track display;
    display.id = state.current_track_id;
    display.title = state.current_title;
    display.artist = state.current_artist;
    display.thumbnail_url = state.current_thumbnail_url;
    display.url = state.current_track_url;
    display.album_id = state.current_album_id;
    display.artist_id = state.current_artist_id;
    return display;
}

namespace
{
int lyrics_time_to_ms(double t)
{
    if (!std::isfinite(t))
        return 0;
    const double ms = t * 1000.0;
    const double lo = (double)std::numeric_limits<int>::min() + 1.0;
    const double hi = (double)std::numeric_limits<int>::max() - 1.0;
    if (ms <= lo)
        return std::numeric_limits<int>::min() + 1;
    if (ms >= hi)
        return std::numeric_limits<int>::max() - 1;
    return (int)std::lround(ms);
}

int lyric_line_start_ms_at(const Lyrics &lx, int i)
{
    if (i < 0)
        return 0;
    if (i < (int)lx.rich.size())
        return std::max(0, lx.rich[(std::size_t)i].start_ms);
    if (i < (int)lx.times.size())
        return std::max(0, lx.times[(std::size_t)i]) * 1000;
    return 0;
}

double lyric_next_line_start_sec(const Lyrics &lx, int line_index)
{
    if (line_index < 0 || line_index + 1 >= (int)lx.lines.size())
        return -1.0;
    return lyric_line_start_ms_at(lx, line_index + 1) / 1000.0;
}

// Raw (pre-ratchet) progress inside one word list at `t` seconds. Uses
// std::upper_bound on sanitized monotonic start times, so duplicate starts
// deterministically select the last item and gaps hold the finished previous
// word/syllable at 1.0 instead of resetting to index 0.
lyrics_clock::LyricProgress
raw_word_progress(const std::vector<LyricWord> &words, double t, int line,
                  double next_line_start = -1.0)
{
    lyrics_clock::LyricProgress p;
    p.line = line;
    if (words.empty())
        return p;
    const int t_ms = lyrics_time_to_ms(t);
    const std::vector<lyrics_clock::WordSweepSpans> spans =
        lyrics_clock::build_word_sweep_spans(
            words, next_line_start > 0.0 ? next_line_start : -1.0,
            next_line_start);
    std::vector<int> starts;
    starts.reserve(spans.size());
    int prev = 0;
    for (const lyrics_clock::WordSweepSpans &sp : spans)
    {
        int s = (int)std::lround(std::max(0.0, sp.start_sec) * 1000.0);
        if (s < prev)
            s = prev;
        prev = s;
        starts.push_back(s);
    }
    auto wit = std::upper_bound(starts.begin(), starts.end(), t_ms);
    if (wit == starts.begin())
        return p;
    const int wi = (int)(wit - starts.begin()) - 1;
    p.word = wi;
    const LyricWord &w = words[(std::size_t)wi];
    const lyrics_clock::WordSweepSpans &wsp = spans[(std::size_t)wi];
    if (!w.syllables.empty() && !wsp.syllables.empty())
    {
        std::vector<int> sstarts;
        sstarts.reserve(wsp.syllables.size());
        int sprev = 0;
        for (const lyrics_clock::SweepSpan &ss : wsp.syllables)
        {
            int s_ms = (int)std::lround(std::max(0.0, ss.start_sec) * 1000.0);
            if (s_ms < sprev)
                s_ms = sprev;
            sprev = s_ms;
            sstarts.push_back(s_ms);
        }
        auto sit = std::upper_bound(sstarts.begin(), sstarts.end(), t_ms);
        if (sit != sstarts.begin())
        {
            const int si = (int)(sit - sstarts.begin()) - 1;
            p.syllable = si;
            const lyrics_clock::SweepSpan &ss =
                wsp.syllables[(std::size_t)si];
            p.fill = lyrics_clock::span_fill(ss.start_sec, ss.end_sec, t);
        }
    }
    else
    {
        p.fill = lyrics_clock::span_fill(wsp.start_sec, wsp.end_sec, t);
    }
    return p;
}

float raw_line_fill(const Lyrics &lx, int line, int count, double t)
{
    const int start_ms = lyric_line_start_ms_at(lx, line);
    const double start = start_ms / 1000.0;
    const double next_start =
        (line + 1 < count)
            ? lyric_line_start_ms_at(lx, line + 1) / 1000.0
            : -1.0;
    double end = -1.0;
    if (line >= 0 && line < (int)lx.rich.size())
    {
        const RichLyricLine &rl = lx.rich[(std::size_t)line];
        if (rl.end_ms > start_ms)
            end = rl.end_ms / 1000.0;
    }
    if (!(end > start) && next_start > start)
        end = next_start;
    if (!(end > start))
        end = start + 2.5;
    return lyrics_clock::handoff_span_fill(start, end, next_start, t);
}

lyrics_clock::LyricProgress raw_lead_progress(const Lyrics &lx, double t)
{
    lyrics_clock::LyricProgress raw;
    if (!lx.synced || lx.lines.empty())
        return raw;
    const int count = (int)lx.lines.size();
    std::vector<int> starts;
    starts.reserve((std::size_t)count);
    int prev = 0;
    for (int i = 0; i < count; ++i)
    {
        int s = lyric_line_start_ms_at(lx, i);
        if (s < prev)
            s = prev;
        prev = s;
        starts.push_back(s);
    }
    const int t_ms = lyrics_time_to_ms(t);
    auto it = std::upper_bound(starts.begin(), starts.end(), t_ms);
    if (it == starts.begin())
        return raw;
    const int line = (int)(it - starts.begin()) - 1;
    raw.line = line;
    const double next_start =
        (line + 1 < count)
            ? lyric_line_start_ms_at(lx, line + 1) / 1000.0
            : -1.0;
    if (line < (int)lx.rich.size() &&
        !lx.rich[(std::size_t)line].words.empty())
    {
        const lyrics_clock::LyricProgress wp = raw_word_progress(
            lx.rich[(std::size_t)line].words, t, line, next_start);
        raw.word = wp.word;
        raw.syllable = wp.syllable;
        raw.fill = wp.fill;
    }
    else
    {
        raw.fill = raw_line_fill(lx, line, count, t);
    }
    return raw;
}

struct LyricsClockSession
{
    lyrics_clock::State clock;
    lyrics_clock::FrameGate frame_gate;
    bool have_key = false;
    std::string track_key;
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    std::uint64_t lyrics_version = 0;
    const void *dataset_key = nullptr;
    const void *player_key = nullptr;
    std::uint64_t last_seek_gen = 0;
    std::uint64_t last_load_gen = 0;
    bool was_crossfading = false;
    bool pending_seek = false;
    double pending_seek_target = -1.0;
    double pending_seek_since = 0.0;
    lyrics_clock::ProgressLatch lead_latch;
    std::unordered_map<int, lyrics_clock::SpanLatch> span_latches;
    bool have_progress = false;
    std::uint64_t progress_frame = 0;
    const void *progress_dataset = nullptr;
    std::uint64_t progress_track_gen = 0;
    std::uint64_t progress_seek_epoch = 0;
    LyricsProgressView progress;
};
LyricsClockSession g_lyrics_clk;

void lyrics_clear_session_latches()
{
    g_lyrics_clk.lead_latch.reset();
    g_lyrics_clk.span_latches.clear();
    g_lyrics_clk.have_progress = false;
    g_lyrics_clk.progress_dataset = nullptr;
}

// The ONLY per-frame raw mpv time read. Everything in both lyrics views reads
// the resulting monotonic value/latches through the helpers below.
void lyrics_clock_tick(const AppState &state, const MpvPlayer &player)
{
    const std::uint64_t frame = (std::uint64_t)ImGui::GetFrameCount();
    LyricsClockSession &s = g_lyrics_clk;
    if (s.frame_gate.valid && s.frame_gate.frame_id == frame)
        return;

    const Track display = lyrics_display_track(state);
    auto snap = std::atomic_load(&state.lyrics);
    const void *ds = snap ? (const void *)snap.get() : nullptr;
    const double now = ImGui::GetTime();
    bool event = false;
    if (!s.have_key)
    {
        s.have_key = true;
        s.track_key = display.id;
        s.dataset_key = ds;
        s.track_gen = 1;
        s.seek_epoch = 1;
        s.player_key = &player;
        s.last_seek_gen = player.seek_generation();
        s.last_load_gen = player.load_generation();
        s.was_crossfading = state.crossfade_active;
        s.lyrics_version = 1;
        event = true;
    }
    else
    {
        if (display.id != s.track_key)
        {
            s.track_key = display.id;
            ++s.track_gen;
            s.pending_seek = false;
            event = true;
        }
        if (ds != s.dataset_key)
        {
            s.dataset_key = ds;
            ++s.lyrics_version;
            event = true;
        }
        const bool crossing = state.crossfade_active;
        if (s.was_crossfading && !crossing)
            event = true; // crossfade promoted/aborted: new active deck/cue
        s.was_crossfading = crossing;
        if (&player != s.player_key)
        {
            s.player_key = &player;
            s.pending_seek = false;
            event = true; // deck swap
        }
        const std::uint64_t sg = player.seek_generation();
        if (sg != s.last_seek_gen)
        {
            s.last_seek_gen = sg;
            s.pending_seek = true;
            s.pending_seek_target = player.seek_target();
            s.pending_seek_since = now;
            event = true; // explicit user/player seek epoch
        }
        const std::uint64_t lg = player.load_generation();
        if (lg != s.last_load_gen)
        {
            s.last_load_gen = lg;
            s.pending_seek = false;
            event = true; // replay / loop restart / file load
        }
    }
    if (event)
    {
        ++s.seek_epoch;
        lyrics_clear_session_latches();
    }

    // Never read the outgoing deck's time-pos for incoming lyrics: choose the
    // raw source by which deck the displayed lyric track is actually on.
    const bool display_incoming =
        state.crossfade_active && !display.id.empty() &&
        display.id == state.current_track_id;
    double raw = display_incoming ? state.crossfade_position
                                  : player.cached_time_pos();
    if (!std::isfinite(raw) || raw < 0.0)
        raw = 0.0;

    // mpv applies seek() asynchronously and can report the pre-seek time-pos
    // for a frame or two. Hold the explicit seek target until mpv catches up
    // so a backward click never resets to the stale old position.
    if (s.pending_seek)
    {
        if (s.pending_seek_target >= 0.0 &&
            std::isfinite(s.pending_seek_target) &&
            (player.is_seeking() || now - s.pending_seek_since < 0.25))
        {
            raw = s.pending_seek_target;
        }
        else
        {
            s.pending_seek = false;
        }
    }
    if (display_incoming && state.current_track_start_offset > 0.0 &&
        raw < state.current_track_start_offset)
        raw = state.current_track_start_offset;

    const double dt = (double)ImGui::GetIO().DeltaTime;
    const lyrics_clock::UpdateResult res = lyrics_clock::advance_frame(
        s.clock, s.frame_gate, frame, s.track_key, s.track_gen, s.seek_epoch,
        raw, state.playing.load(), dt, event, now);
    if (res.reset)
        lyrics_clear_session_latches();
}
} // namespace

std::uint64_t lyrics_track_generation()
{
    return g_lyrics_clk.track_gen;
}

std::uint64_t lyrics_seek_epoch()
{
    return g_lyrics_clk.seek_epoch;
}

namespace
{
struct SweepRowKey
{
    std::uint64_t track_gen = 0;
    std::uint64_t seek_epoch = 0;
    int line = -1;
    int row = -1;
    int span = 0;
    bool operator==(const SweepRowKey &o) const
    {
        return track_gen == o.track_gen && seek_epoch == o.seek_epoch &&
               line == o.line && row == o.row && span == o.span;
    }
};

struct SweepRowKeyHash
{
    std::size_t operator()(const SweepRowKey &k) const
    {
        std::uint64_t h = k.track_gen * 0x9E3779B97F4A7C15ull;
        h ^= k.seek_epoch + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
        h ^= (std::uint64_t)(k.line + 2) * 0xBF58476D1CE4E5B9ull;
        h ^= (std::uint64_t)(k.row + 2) * 0x94D049BB133111EBull;
        h ^= (std::uint64_t)(k.span + 2) * 0xD6E8FEB86659FD93ull;
        return (std::size_t)(h ^ (h >> 32));
    }
};

struct SweepRowState
{
    float sweep_x = 0.0f;
    float sweep_vel = 0.0f;
    bool valid = false;
    bool handoff = false;
    float handoff_frac = 0.0f;
};

std::unordered_map<SweepRowKey, SweepRowState, SweepRowKeyHash> g_sweep_rows;
std::uint64_t g_sweep_rows_gen = 0;
std::uint64_t g_sweep_rows_epoch = 0;
} // namespace

float ui_lyrics_smooth_sweep(std::uint64_t track_gen, std::uint64_t seek_epoch,
                             int line_index, int row_index, int span_id,
                             float target_x, float min_x, float max_x,
                             float lag_floor_x, float dt,
                             double remaining_to_end_sec)
{
    if (track_gen != g_sweep_rows_gen || seek_epoch != g_sweep_rows_epoch)
    {
        g_sweep_rows.clear();
        g_sweep_rows_gen = track_gen;
        g_sweep_rows_epoch = seek_epoch;
    }
    if (max_x < min_x)
        max_x = min_x;
    SweepRowKey key{track_gen, seek_epoch, line_index, row_index, span_id};
    SweepRowState &st = g_sweep_rows[key];
    st.handoff = false;
    const float target = std::clamp(target_x, min_x, max_x);
    if (!st.valid)
    {
        st.valid = true;
        st.sweep_x = target;
        st.sweep_vel = 0.0f;
        return st.sweep_x;
    }
    const float prev = st.sweep_x;
    // Never regress inside the same (gen, epoch, line, row, span) key.
    const float aim = std::max(prev, target);
    // Near the word/line end, tighten the smoothing dynamically so fast
    // lines/syllables finish on time instead of trailing behind.
    const bool catch_up = remaining_to_end_sec >= 0.0 &&
                          remaining_to_end_sec <=
                              lyrics_clock::kSweepCatchupWindowSec;
    if (catch_up && remaining_to_end_sec <= 0.0)
    {
        if (max_x >= prev)
            st.sweep_x = std::min(aim, max_x);
        else
            st.sweep_x = prev;
        st.sweep_vel = 0.0f;
        if (std::fabs(st.sweep_x - prev) > 0.002f)
            g_sweep_step_moved = true;
        return st.sweep_x;
    }
    const double tau = lyrics_clock::adaptive_sweep_tau(
        remaining_to_end_sec);
    lyrics_clock::SweepSpring spring{prev, st.sweep_vel};
    spring = lyrics_clock::sweep_spring_step(spring, aim, min_x, max_x, dt,
                                             tau);
    float next = spring.x;
    if (next < prev)
        next = prev;
    // Tight lag clamp: never trail the vocal timestamp by more than ~50 ms.
    if (lag_floor_x > next)
    {
        next = std::min(aim, std::max(next, lag_floor_x));
        spring.v = std::max(0.0f, spring.v * 0.5f);
    }
    if (max_x >= prev)
        next = std::min(next, max_x);
    else
        next = prev;
    if (next < prev)
        next = prev;
    st.sweep_x = next;
    st.sweep_vel = spring.v;
    if (std::fabs(next - prev) > 0.002f)
        g_sweep_step_moved = true;
    return st.sweep_x;
}

float ui_lyrics_handoff_sweep(std::uint64_t track_gen,
                              std::uint64_t seek_epoch, int line_index,
                              int row_index, int span_id, float row_x0,
                              float row_x1, float feather_half,
                              float finish_t)
{
    if (track_gen != g_sweep_rows_gen || seek_epoch != g_sweep_rows_epoch)
    {
        g_sweep_rows.clear();
        g_sweep_rows_gen = track_gen;
        g_sweep_rows_epoch = seek_epoch;
    }
    if (row_x1 < row_x0)
        row_x1 = row_x0;
    const float sweep_min = row_x0;
    const float sweep_max = row_x1 + std::max(0.0f, feather_half);
    SweepRowKey key{track_gen, seek_epoch, line_index, row_index, span_id};
    SweepRowState &st = g_sweep_rows[key];
    if (!st.valid)
    {
        st.valid = true;
        st.sweep_x = sweep_min;
        st.sweep_vel = 0.0f;
        st.handoff = false;
    }
    const float span = std::max(1.0f, sweep_max - sweep_min);
    if (!st.handoff)
    {
        st.handoff = true;
        st.handoff_frac =
            std::clamp((st.sweep_x - sweep_min) / span, 0.0f, 1.0f);
    }
    const float finish = std::clamp(finish_t, 0.0f, 1.0f);
    const float eased = finish * finish * (3.0f - 2.0f * finish);
    const float frac =
        st.handoff_frac + (1.0f - st.handoff_frac) * eased;
    float next = sweep_min + frac * span;
    next = std::clamp(next, sweep_min, sweep_max);
    // Keep the visual wipe from jumping backward if line scaling shifts the
    // row left while the previous verse glides up.
    if (next < st.sweep_x)
        next = std::clamp(st.sweep_x, sweep_min, sweep_max);
    if (std::fabs(next - st.sweep_x) > 0.002f)
        g_sweep_step_moved = true;
    st.sweep_x = next;
    st.sweep_vel = 0.0f;
    return st.sweep_x;
}

double lyrics_visual_time(const AppState &state, const MpvPlayer &player)
{
    lyrics_clock_tick(state, player);
    return g_lyrics_clk.clock.visual_time;
}

double lyrics_playback_time(const AppState &state, const MpvPlayer &player)
{
    return lyrics_visual_time(state, player);
}

const std::vector<float> *lyrics_cached_vocal_density(const std::string &track_id)
{
    static std::string s_track;
    static std::vector<float> s_density;
    if (s_track != track_id)
    {
        s_track = track_id;
        s_density.clear();
        if (!track_id.empty())
        {
            const std::string audio = find_cached_audio_path(track_id);
            if (!audio.empty())
            {
                automix::MixAnalysis mix;
                if (automix::load_cached_mix_analysis(
                        audio, automix::default_beat_model_path(), mix) &&
                    !mix.vocal_density.empty())
                    s_density = std::move(mix.vocal_density);
            }
        }
    }
    return s_density.empty() ? nullptr : &s_density;
}

void lyrics_log_dots_telemetry(const std::string &track_id,
                               const lyrics_clock::InterludeDotsState &state)
{
    static bool checked = false;
    static bool enabled = false;
    if (!checked)
    {
        checked = true;
        const char *env = std::getenv("CROSSFADE_LYRICS_DEBUG");
        enabled = env && *env && std::string(env) != "0";
    }
    if (!enabled)
        return;
    static std::string last_track;
    static std::string last_line;
    const std::string line =
        lyrics_clock::format_interlude_dots_telemetry(state);
    if (track_id != last_track || line != last_line)
    {
        std::printf("%s\n", line.c_str());
        std::fflush(stdout);
        last_track = track_id;
        last_line = line;
    }
}

int lyrics_active_line(const Lyrics &lx, const AppState &state, const MpvPlayer &player)
{
    if (!lx.synced || lx.lines.empty())
        return -1;
    return lyrics_current_progress(state, player, lx).line;
}

LyricsProgressView lyrics_current_progress(const AppState &state,
                                           const MpvPlayer &player,
                                           const Lyrics &lx)
{
    lyrics_clock_tick(state, player);
    LyricsClockSession &s = g_lyrics_clk;
    const std::uint64_t frame = (std::uint64_t)ImGui::GetFrameCount();
    if (s.have_progress && s.progress_frame == frame &&
        s.progress_dataset == &lx && s.progress_track_gen == s.track_gen &&
        s.progress_seek_epoch == s.seek_epoch)
        return s.progress;

    lyrics_clock::LyricProgress raw;
    if (lx.synced && !lx.lines.empty())
    {
        const double t = s.clock.visual_time -
                         (double)state.settings.lyrics_offset;
        raw = raw_lead_progress(lx, t);
    }
    const lyrics_clock::LyricProgress latched =
        s.lead_latch.update(s.track_gen, s.seek_epoch, raw);
    s.progress = {latched.line, latched.word, latched.syllable, latched.fill};
    s.have_progress = true;
    s.progress_frame = frame;
    s.progress_dataset = &lx;
    s.progress_track_gen = s.track_gen;
    s.progress_seek_epoch = s.seek_epoch;
    return s.progress;
}

LyricsProgressView lyrics_bg_progress(const AppState &state,
                                      const MpvPlayer &player,
                                      const Lyrics &lx, int line_index)
{
    lyrics_clock_tick(state, player);
    LyricsClockSession &s = g_lyrics_clk;
    LyricsProgressView out;
    out.line = line_index;
    if (line_index < 0 || line_index >= (int)lx.rich.size() ||
        lx.rich[(std::size_t)line_index].bg_words.empty())
        return out;
    const double t = s.clock.visual_time -
                     (double)state.settings.lyrics_offset;
    const double next_start =
        (line_index + 1 < (int)lx.lines.size())
            ? lyric_line_start_ms_at(lx, line_index + 1) / 1000.0
            : -1.0;
    const lyrics_clock::LyricProgress raw = raw_word_progress(
        lx.rich[(std::size_t)line_index].bg_words, t, line_index,
        next_start);
    lyrics_clock::SpanLatch &latch = s.span_latches[line_index];
    const lyrics_clock::LyricProgress latched =
        latch.update(s.track_gen, s.seek_epoch, raw);
    out.line = line_index;
    out.word = latched.word;
    out.syllable = latched.syllable;
    out.fill = latched.fill;
    return out;
}

float ui_right_panel_tabs_height()
{
    const UiMetrics &tm = ui_m();
    return 36.0f * tm.layout_scale; // 30px segment + 3px tray padding top/bottom
}

float ui_right_panel_tabs_width()
{
    const UiMetrics &tm = ui_m();
    const float seg_fs = 14.5f * tm.text_scale;
    const float seg_pad_x = 13.0f * tm.layout_scale;
    const float tray_pad = 3.0f * tm.layout_scale;
    const char *labels[3] = {"Lyrics", "Up Next", "About"};
    float total = 0.0f;
    for (int i = 0; i < 3; ++i)
        total += g_ui_fonts.medium->CalcTextSizeA(seg_fs, FLT_MAX, 0.0f, labels[i]).x +
                 seg_pad_x * 2.0f;
    return total + tray_pad * 2.0f;
}

void draw_right_panel_tabs(AppState &state, ImVec2 origin)
{
    const UiMetrics &tm = ui_m();
    const int active_tab = std::clamp(state.right_panel_tab, 0, 2);
    const bool queue_page_active = state.current_tab == Tab::Queue;
    bool tab_disabled[3] = {false, queue_page_active, false};
    const char *tab_labels[3] = {"Lyrics", "Up Next", "About"};
    const float seg_fs = 14.5f * tm.text_scale;
    const float seg_h = 30.0f * tm.layout_scale;
    const float seg_pad_x = 13.0f * tm.layout_scale;
    const float tray_pad = 3.0f * tm.layout_scale;
    const float tray_h = seg_h + tray_pad * 2.0f;
    float seg_w[3] = {0.0f, 0.0f, 0.0f};
    float total_seg_w = 0.0f;
    for (int i = 0; i < 3; ++i)
    {
        seg_w[i] = g_ui_fonts.medium->CalcTextSizeA(seg_fs, FLT_MAX, 0.0f,
                                                    tab_labels[i]).x + seg_pad_x * 2.0f;
        total_seg_w += seg_w[i];
    }
    const float tray_w = total_seg_w + tray_pad * 2.0f;
    const float tray_r = tray_h * 0.5f;
    const float tray_x = origin.x;
    const float tray_y = origin.y;
    const ImVec2 tp0(tray_x, tray_y);
    const ImVec2 tp1(tray_x + tray_w, tray_y + tray_h);
    ImDrawList *tdl = ImGui::GetWindowDrawList();
    const bool light = ui_theme_is_light();
    tdl->AddRectFilled(tp0, tp1,
                       light ? ui_overlay_u32(0.055f) : ui_overlay_u32(0.045f),
                       tray_r);
    tdl->AddRect(tp0, tp1, ui_with_alpha(ui_border_u32(), 0.75f), tray_r, 0, 1.0f);

    float seg_x[3] = {0.0f, 0.0f, 0.0f};
    float cx = tray_x + tray_pad;
    for (int i = 0; i < 3; ++i)
    {
        seg_x[i] = cx;
        cx += seg_w[i];
    }

    bool hov[3] = {false, false, false};
    int clicked_tab = -1;
    for (int i = 0; i < 3; ++i)
    {
        ImGui::PushID(9750 + i);
        ImGui::SetCursorScreenPos(ImVec2(seg_x[i], tray_y + tray_pad));
        ImGui::InvisibleButton("##right_panel_tab", ImVec2(seg_w[i], seg_h));
        hov[i] = !tab_disabled[i] && ImGui::IsItemHovered();
        if (tab_disabled[i] && ImGui::IsItemHovered())
            ImGui::SetTooltip("Up Next is open in the main view");
        if (!tab_disabled[i] && ImGui::IsItemClicked())
            clicked_tab = i;
        ImGui::PopID();
    }
    if (clicked_tab >= 0)
    {
        if (clicked_tab == 0)
            state.right_panel_lyrics_fallback_done = true;
        state.right_panel_auto_about = false;
        if (clicked_tab != active_tab)
        {
            state.right_panel_tab = clicked_tab;
            state.repaint_requested = true;
        }
    }

    // Sliding active pill, anchored relative to the tray so it follows the
    // toolbar as the sidebar and right panel resize.
    static float s_pill_off = -1.0f;
    static float s_pill_w = -1.0f;
    static int s_pill_tab = -1;
    const float target_off = seg_x[active_tab] - tray_x;
    const float target_w = seg_w[active_tab];
    const float tab_dt = std::clamp(ImGui::GetIO().DeltaTime, 0.0f, 0.05f);
    if (s_pill_off < 0.0f || s_pill_tab < 0 || !ui_animations_enabled())
    {
        s_pill_off = target_off;
        s_pill_w = target_w;
        s_pill_tab = active_tab;
    }
    else
    {
        const float e = 1.0f - std::exp(-20.0f * tab_dt);
        s_pill_off += (target_off - s_pill_off) * e;
        s_pill_w += (target_w - s_pill_w) * e;
        if (std::fabs(target_off - s_pill_off) > 0.35f ||
            std::fabs(target_w - s_pill_w) > 0.35f)
            ui_anim_request();
        else
        {
            s_pill_off = target_off;
            s_pill_w = target_w;
        }
        s_pill_tab = active_tab;
    }
    const float pill_x = tray_x + s_pill_off;
    const ImVec2 pill0(pill_x, tray_y + tray_pad);
    const ImVec2 pill1(pill_x + s_pill_w, tray_y + tray_pad + seg_h);
    for (int i = 0; i < 3; ++i)
    {
        if (hov[i])
        {
            ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (i != active_tab)
                tdl->AddRectFilled(ImVec2(seg_x[i], tray_y + tray_pad),
                                   ImVec2(seg_x[i] + seg_w[i], tray_y + tray_pad + seg_h),
                                   ui_overlay_u32(0.07f), seg_h * 0.5f);
        }
    }
    tdl->AddRectFilled(pill0, pill1, ui_accent_u32(0.95f), seg_h * 0.5f);
    tdl->AddRect(pill0, pill1,
                 light ? IM_COL32(255, 255, 255, 75) : IM_COL32(255, 255, 255, 42),
                 seg_h * 0.5f, 0, 1.0f);
    for (int i = 0; i < 3; ++i)
    {
        const ImVec2 ts = g_ui_fonts.medium->CalcTextSizeA(seg_fs, FLT_MAX, 0.0f,
                                                           tab_labels[i]);
        const ImU32 tcol =
            tab_disabled[i]
                ? ui_with_alpha(ui_text_muted_u32(), 0.48f)
                : (active_tab == i
                       ? ui_col(ui_c().on_accent)
                       : (hov[i] ? ui_text_u32() : ui_text_dim_u32()));
        tdl->AddText(g_ui_fonts.medium, seg_fs,
                     ImVec2(seg_x[i] + (seg_w[i] - ts.x) * 0.5f,
                            tray_y + tray_pad + (seg_h - ts.y) * 0.5f),
                     tcol, tab_labels[i]);
    }
}

static void draw_right_panel_track_header(AppState &state, const Track &display,
                                         float content_w, float height, bool is_lyrics)
{
    // ---- Header: album art + the track the panel is showing (fixed) ----
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x, ui_px(6.0f)));

    if (!display.thumbnail_url.empty())
    {
        float art = ui_elem("lyrics_art", 220.0f);
        art = std::min(art, std::max(96.0f, height * 0.32f));
        art = std::min(art, content_w);
        float avail = content_w;
        float x = ImGui::GetCursorPosX() + (avail - art) * 0.5f;
        if (x < ImGui::GetCursorPosX())
            x = ImGui::GetCursorPosX();
        ImGui::SetCursorPosX(x);

        // Same lazy high-resolution art as the immersive view: the best
        // available cover (maxres -> 640px -> original), falling back while
        // the upgrade loads.
        TextureInfo ti = texture_cover_info_hires(display.thumbnail_url, display.id);
        if (ti.id)
        {
            float u0, v0, u1, v1;
            cover_uv(ti, art, art, u0, v0, u1, v1);
            const ImVec2 ip = ImGui::GetCursorScreenPos();
            ImGui::InvisibleButton("##lyrics_cover", ImVec2(art, art));
            const ImGuiID cover_id = ImGui::GetItemID();
            const ImVec2 cover_min = ImGui::GetItemRectMin();
            const ImVec2 cover_max = ImGui::GetItemRectMax();
            const bool cover_mouse = ImGui::IsItemHovered();
            const bool cover_mouse_clicked = ImGui::IsItemClicked();
            ImDrawList *cover_dl = ImGui::GetWindowDrawList();
            const ImVec2 iq(ip.x + art, ip.y + art);
            const float cover_r = std::max(8.0f, art * 0.055f);
            // Soft ambient elevation shadow behind the rounded album cover
            cover_dl->AddRectFilled(
                ImVec2(ip.x + ui_px(2.0f), ip.y + ui_px(6.0f)),
                ImVec2(iq.x + ui_px(2.0f), iq.y + ui_px(8.0f)),
                IM_COL32(0, 0, 0, ui_theme_is_light() ? 32 : 76), cover_r);
            cover_dl->AddImageRounded((ImTextureID)(intptr_t)ti.id, ip, iq,
                                      ImVec2(u0, v0), ImVec2(u1, v1),
                                      cover_mouse ? IM_COL32(255, 255, 255, 238)
                                                  : IM_COL32(255, 255, 255, 255),
                                      cover_r);
            cover_dl->AddRect(ip, iq,
                              cover_mouse ? ui_accent_u32(0.55f)
                                          : ui_overlay_u32(0.14f),
                              cover_r, 0, 1.0f);
            if (cover_mouse)
            {
                const ImVec2 cc((ip.x + iq.x) * 0.5f, (ip.y + iq.y) * 0.5f);
                const float br = ui_px(20.0f);
                cover_dl->AddCircleFilled(cc, br, IM_COL32(0, 0, 0, 145), 28);
                ui_draw_icon(cover_dl, UiIcon::Expand, cc, ui_px(16.0f),
                             IM_COL32(255, 255, 255, 240), 1.7f);
            }
            // Register after the image so the keyboard focus ring is painted
            // on top of the cover instead of being hidden underneath it.
            const ui_kbd::ItemResult cover_kb =
                ui_kbd::item_rect(cover_id, cover_min, cover_max, cover_r);
            if (cover_mouse || cover_kb.focused)
                ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
            if (cover_mouse && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
                ImGui::OpenPopup("TrackContextMenu");
            // Same gesture as the full-screen lyrics button: click the art to
            // dive into the immersive view, click it there to come back.
            if (cover_mouse_clicked || cover_kb.activated)
            {
                if (is_lyrics)
                    ui_toggle_immersive_lyrics(state);
                else
                {
                    Track t = display;
                    open_album_from_track(state, t);
                }
            }
        }
        else
        {
            ImGui::Dummy(ImVec2(art, art));
        }
    }

    std::string title = display.title.empty() ? (is_lyrics ? "Lyrics" : "Track") : display.title;
    std::string title_str = ui_ellipsize(state.title_font, 34.0f, title, content_w);
    ImGui::PushFont(state.title_font);
    if (centered_link("##lyrics_album_link", title_str.c_str(),
                      !display.id.empty(), "Open album"))
    {
        Track t;
        t.id = display.id;
        t.title = display.title;
        t.artist = display.artist;
        t.thumbnail_url = display.thumbnail_url;
        t.url = display.url;
        t.album_id = display.album_id;
        t.artist_id = display.artist_id;
        open_album_from_track(state, t);
    }
    ImGui::PopFont();
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup("TrackContextMenu");
    if (!display.artist.empty())
    {
        const std::vector<std::string> names = split_artist_names(display.artist);
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_dim);
        if (names.size() > 1)
        {
            ImFont *font = ImGui::GetFont();
            const float fs = ImGui::GetFontSize();
            // `fs` already includes the text scale (GetFontSize returns the
            // scaled size), so measure at exactly the size the glyphs are
            // drawn at. ui_measure_width() takes an unscaled base size and
            // would shrink every credit by text_scale, letting the comma and
            // the next name overlap.
            auto measure = [&](const std::string &s) {
                return font->CalcTextSizeA(fs, FLT_MAX, 0.0f, s.c_str()).x;
            };
            // Comma and a real word gap: the comma is drawn with the name, so
            // this is the advance from one name to the next. space_1 is the
            // design-system gap, not a magic pixel value.
            const float sep_w = measure(", ") + ui_m().space_1;
            std::vector<float> widths(names.size());
            float total = 0.0f;
            for (size_t i = 0; i < names.size(); ++i)
            {
                widths[i] = measure(names[i]);
                total += widths[i] + (i + 1 < names.size() ? sep_w : 0.0f);
            }
            const float avail = ImGui::GetContentRegionAvail().x;
            if (total > avail)
            {
                // The row would be cut off: one link asks which credit to open.
                // ui_ellipsize takes an unscaled base size, while fs is the
                // final drawn size.
                const float base_fs = fs / std::max(0.01f, ui_m().text_scale);
                std::string artist_str =
                    ui_ellipsize(font, base_fs, ui_format_artists(display.artist),
                                 std::min(content_w, avail));
                if (centered_link("##lyrics_artist_link", artist_str.c_str(),
                                  !display.id.empty(), "Choose artist"))
                    ImGui::OpenPopup("##lyrics_artist_pick");
            }
            else
            {
                // Every credit is visible: make each name its own link.
                const ImVec2 row_start = ImGui::GetCursorScreenPos();
                float x = row_start.x;
                if (total < avail)
                    x += (avail - total) * 0.5f;
                const float base_x = x;
                const float y = row_start.y;
                const float line_h = ImGui::GetTextLineHeight();
                ImDrawList *dl = ImGui::GetWindowDrawList();
                std::vector<bool> hovered(names.size(), false);
                std::vector<bool> clicked(names.size(), false);
                for (size_t i = 0; i < names.size(); ++i)
                {
                    ImGui::PushID((int)i);
                    ImGui::SetCursorScreenPos(ImVec2(x, y));
                    ImGui::InvisibleButton("##lyrics_artist_part",
                                           ImVec2(std::max(1.0f, widths[i]), line_h));
                    hovered[i] = ImGui::IsItemHovered();
                    clicked[i] = ImGui::IsItemClicked();
                    if (hovered[i])
                    {
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        ImGui::SetTooltip("Open artist");
                    }
                    ImGui::PopID();
                    x += widths[i] + (i + 1 < names.size() ? sep_w : 0.0f);
                }
                x = base_x;
                const ImU32 base = ImGui::GetColorU32(ImGuiCol_Text);
                for (size_t i = 0; i < names.size(); ++i)
                {
                    // The comma rides with the name so it can never overlap
                    // the next credit, whatever the scale.
                    const std::string label =
                        names[i] + (i + 1 < names.size() ? "," : "");
                    dl->AddText(font, fs, ImVec2(x, y),
                                hovered[i] ? ui_accent_text_u32() : base,
                                label.c_str());
                    if (hovered[i])
                        dl->AddLine(ImVec2(x, y + line_h - ui_px(1.0f)),
                                    ImVec2(x + widths[i], y + line_h - ui_px(1.0f)),
                                    ui_accent_text_u32(), ui_px(1.2f));
                    if (clicked[i])
                        open_artist_by_name(state, names[i],
                                            i == 0 ? display.artist_id
                                                   : std::string());
                    x += widths[i] + (i + 1 < names.size() ? sep_w : 0.0f);
                }
                ImGui::SetCursorScreenPos(ImVec2(row_start.x, y + line_h));
            }
            ui_artist_picker_popup(state, "##lyrics_artist_pick", names,
                                   display.artist_id);
        }
        else
        {
            std::string artist_str = ui_ellipsize(g_ui_fonts.body, 26.0f,
                                                 ui_format_artists(display.artist),
                                                 content_w);
            if (centered_link("##lyrics_artist_link", artist_str.c_str(),
                              !display.id.empty(), "Open artist"))
            {
                Track t;
                t.id = display.id;
                t.title = display.title;
                t.artist = display.artist;
                t.thumbnail_url = display.thumbnail_url;
                t.url = display.url;
                t.album_id = display.album_id;
                t.artist_id = display.artist_id;
                open_artist_from_track(state, t);
            }
        }
        ImGui::PopStyleColor();
    }
    if (ImGui::IsItemHovered() && ImGui::IsMouseClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup("TrackContextMenu");


    ImGui::PopStyleVar();
}

void draw_lyrics_panel(AppState &state, MpvPlayer &player, float width, float height)
{
    (void)lyrics_visual_time(state, player); // one shared clock tick per frame
    const float panel_w = std::max(1.0f, width);
    const UiMetrics &panel_metrics = ui_m();
    const float panel_pad_x = std::max(18.0f, 20.0f * panel_metrics.layout_scale);
    const float panel_pad_y = std::max(panel_metrics.space_3, 12.0f * panel_metrics.layout_scale);

    // One consistent horizontal gutter for the whole panel: header, tabs,
    // lyrics, empty state and the About tab all share the same content edge,
    // so long titles/credits and wrapped copy never crowd the border.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(panel_pad_x, panel_pad_y));
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0, 0, 0, 0));
    ImGui::BeginChild("LyricsPanel", ImVec2(panel_w, height),
                      state.settings.classic_separators ? ImGuiChildFlags_Borders
                                                        : ImGuiChildFlags_None,
                      ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
    ImGui::PopStyleColor();

    const float content_w = std::max(1.0f, ImGui::GetContentRegionAvail().x);

    auto snap = std::atomic_load(&state.lyrics);

    const Track display = lyrics_display_track(state);
    const std::string &current_id = display.id;
    const bool has_payload = snap && snap->track_id == current_id;

    // Track-change reset for the one-shot Lyrics -> About fallback. If the
    // panel was only on About because of the previous track's fallback, slide
    // back to Lyrics so the next track gets a chance to show its own lyrics.
    if (state.right_panel_track_id != current_id)
    {
        const bool return_from_auto_about =
            state.right_panel_auto_about && state.right_panel_tab == 2 &&
            state.right_panel_pre_queue_tab < 0;
        state.right_panel_track_id = current_id;
        state.right_panel_lyrics_fallback_done = false;
        if (return_from_auto_about)
        {
            state.right_panel_tab = 0;
            state.right_panel_auto_about = false;
            state.repaint_requested = true;
        }
    }

    // Full-page Queue and docked right panel must never show two copies of
    // the same Up Next list. The switch is one-shot on page entry and the
    // previous right-panel tab is restored on the way out.
    sync_right_panel_for_queue(state, display, snap);

    // If Lyrics has definitively no content for this track, auto-switch to
    // About exactly once per track. A manual click on the Lyrics pill marks
    // the fallback consumed, so the empty state stays put instead of bouncing.
    if (state.right_panel_tab == 0 && has_payload && snap->lyrics.ok &&
        (snap->lyrics.none || snap->lyrics.lines.empty()) &&
        !lyrics_marked_instrumental(current_id) &&
        !state.right_panel_lyrics_fallback_done)
    {
        state.right_panel_lyrics_fallback_done = true;
        state.right_panel_tab = 2;
        state.right_panel_auto_about = true;
        state.repaint_requested = true;
    }

    // Reset the per-track animation/layout state.
    if (g_anim.track != current_id)
    {
        g_anim.track = current_id;
        g_anim.last_active = -2;
        g_anim.scroll_init = false;
        g_anim.scroll_target = 0.0f;
        g_anim.scroll_pos = 0.0f;
        g_anim.scroll_pos_valid = false;
        g_anim.alpha = 0.0f;
        g_anim.enter = 0.0f;
        g_anim.lines.clear();
        g_anim.auto_scroll = false;
        g_anim.hold = 0.0f;
        g_anim.manual_scroll = false;
        g_anim.resync_alpha = 0.0f;
        g_anim.resync_hover = 0.0f;
        g_anim.wait_key = -1;
        g_anim.wait_presence = 0.0f;
        g_anim.wait_progress = 0.0f;
    }

    float panel_dt = ImGui::GetIO().DeltaTime;
    if (!(panel_dt > 0.0f) || panel_dt > 0.1f)
        panel_dt = 1.0f / 60.0f;
    if (!ui_animations_enabled())
    {
        g_anim.enter = 1.0f;
    }
    else if (g_anim.enter < 1.0f)
    {
        const float enter_dur = std::max(0.001f, ui_anim_duration(0.32f));
        g_anim.enter = std::min(1.0f, g_anim.enter + panel_dt / enter_dur);
        ui_anim_request();
    }
    const float panel_alpha = ui_anim_ease_out(g_anim.enter);
    const float panel_slide = (1.0f - panel_alpha) * ui_px(10.0f);

    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panel_alpha);
    if (panel_slide > 0.0f)
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + panel_slide);

    const ImVec2 panel_win_pos = ImGui::GetWindowPos();
    const ImVec2 panel_win_size = ImGui::GetWindowSize();

    // The right panel shares the same continuous backdrop surface as the
    // main content: no darker scrim or seam around the drawer.
    if (state.settings.classic_separators)
    {
        ImDrawList *bgdl = ImGui::GetWindowDrawList();
        const ImVec2 panel_end(panel_win_pos.x + panel_win_size.x,
                               panel_win_pos.y + panel_win_size.y);
        bgdl->AddLine(panel_win_pos, ImVec2(panel_win_pos.x, panel_end.y),
                      ui_overlay_u32(0.04f), 1.0f);
    }

    const int panel_tab = std::clamp(state.right_panel_tab, 0, 2);
    const double tab_now = ImGui::GetTime();
    static int s_last_panel_tab = -1;
    static double s_panel_switch_time = -1.0;
    if (s_last_panel_tab < 0)
    {
        s_last_panel_tab = panel_tab;
        s_panel_switch_time = -1.0;
    }
    else if (s_last_panel_tab != panel_tab)
    {
        s_last_panel_tab = panel_tab;
        s_panel_switch_time = tab_now;
    }
    float tab_vis = 1.0f;
    if (ui_animations_enabled() && s_panel_switch_time >= 0.0)
    {
        const float switch_dur = std::max(0.001f, ui_anim_duration(0.24f));
        const float st = (float)std::clamp(
            (tab_now - s_panel_switch_time) / (double)switch_dur, 0.0, 1.0);
        if (st < 1.0f)
            ui_anim_request();
        tab_vis = ui_anim_ease_out(st);
    }
    const float content_slide = (1.0f - tab_vis) * ui_px(10.0f);

    const bool has_track_header = !display.id.empty();
    if (has_track_header)
        draw_right_panel_track_header(state, display, content_w, height, panel_tab == 0);
    auto finish_shared_header = [&]() {
        if (!has_track_header)
            return;
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
        if (state.settings.classic_separators)
        {
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
        }
        else
        {
            ImGui::Dummy(ImVec2(0.0f, ui_px(12.0f)));
        }
    };

    if (panel_tab == 1)
    {
        finish_shared_header();
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panel_alpha * tab_vis);
        if (content_slide > 0.01f)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + content_slide);
        const float tab_h = std::max(40.0f, ImGui::GetContentRegionAvail().y);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
        ImGui::BeginChild("##right_queue", ImVec2(content_w, tab_h), ImGuiChildFlags_None,
                          ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoScrollWithMouse |
                              ImGuiWindowFlags_NoScrollbar);
        draw_queue_panel(state, player, true);
        ImGui::EndChild();
        if (has_track_header)
            ui_track_context_menu(state, display, false, false, nullptr, nullptr, nullptr);
        ImGui::PopStyleVar(); // child window padding
        ImGui::PopStyleVar(); // tab body brightness
        ImGui::PopStyleVar(); // panel alpha
        ImGui::EndChild();
        ImGui::PopStyleVar(); // panel padding
        return;
    }
    if (panel_tab == 2)
    {
        finish_shared_header();
        ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panel_alpha * tab_vis);
        if (content_slide > 0.01f)
            ImGui::SetCursorPosY(ImGui::GetCursorPosY() + content_slide);
        if (display.id.empty())
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_muted);
            centered_text("Nothing playing.");
            ImGui::PopStyleColor();
        }
        else
        {
            const float avail_h = std::max(80.0f, ImGui::GetContentRegionAvail().y);
            ui_song_about_inline(state, display, content_w, avail_h);
        }
        if (has_track_header)
            ui_track_context_menu(state, display, false, false, nullptr, nullptr, nullptr);
        ImGui::PopStyleVar(); // tab body brightness
        ImGui::PopStyleVar(); // panel alpha
        ImGui::EndChild();
        ImGui::PopStyleVar(); // panel padding
        return;
    }

    // ---- Header sits pinned to the top of the panel ----
    // (The whole block used to be vertically centred on the previous frame's
    // height, which made the header sit low while lyrics were still loading
    // and then jump up the moment they arrived. Keeping it pinned means the
    // header never moves.)

    // ---- Header stays steady; only the tab body eases in brightness ----
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, panel_alpha * tab_vis);
    if (content_slide > 0.01f)
        ImGui::SetCursorPosY(ImGui::GetCursorPosY() + content_slide);
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing,
                        ImVec2(ImGui::GetStyle().ItemSpacing.x, ui_px(6.0f)));
    // Sync status -- shown for both states, so it's obvious whether the lines
    // can highlight / be clicked to seek. Centred as a single row.
    if (has_payload && snap->lyrics.ok && !snap->lyrics.none)
    {
        const char *bullet = "\xe2\x97\x8f "; // U+25CF black circle
        std::string stat = std::string(bullet) +
                           (snap->lyrics.synced ? "Synced" : "Not synced (plain text)");
        const bool light_mode = ui_theme_is_light();
        ImVec4 stat_col = snap->lyrics.synced
                              ? (light_mode ? ui_c().accent_text : g_accent_active)
                              : (light_mode ? ui_c().accent : g_accent_hover);
        std::string src;
        if (!snap->lyrics.source.empty())
            src = std::string("\xc2\xb7 ") + snap->lyrics.source;

        float w1 = ImGui::CalcTextSize(stat.c_str()).x;
        float w2 = src.empty() ? 0.0f : ImGui::CalcTextSize(src.c_str()).x;
        float sp = src.empty() ? 0.0f : ImGui::GetStyle().ItemSpacing.x;
        if (w1 + sp + w2 > content_w)
        {
            src.clear();
            w2 = 0.0f;
            sp = 0.0f;
        }
        if (w1 > content_w)
        {
            stat = ui_ellipsize(g_ui_fonts.body, 26.0f, stat, content_w);
            w1 = ImGui::CalcTextSize(stat.c_str()).x;
        }
        float x = ImGui::GetCursorPosX() + (content_w - (w1 + sp + w2)) * 0.5f;
        if (x < ImGui::GetCursorPosX())
            x = ImGui::GetCursorPosX();
        ImGui::SetCursorPosX(x);
        ImGui::TextColored(stat_col, "%s", stat.c_str());
        if (!src.empty())
        {
            ImGui::SameLine();
            ImGui::TextColored(ui_c().text_muted, "%s", src.c_str());
        }
    }
    else if (!has_payload)
    {
        // Hold the status row's slot while the lyrics are still loading so the
        // separator below doesn't shift when the status appears.
        ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
    }

    ImGui::PopStyleVar();
    if (state.settings.classic_separators)
    {
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
    }
    else
    {
        ImGui::Dummy(ImVec2(0.0f, ui_px(14.0f)));
    }

    bool loading = state.lyrics_loading.load();
    static bool s_lyrics_loading_prev = false;
    static uint64_t s_lyrics_loading_episode = 0;
    if (loading && !s_lyrics_loading_prev)
        ++s_lyrics_loading_episode;
    s_lyrics_loading_prev = loading;

    // In-progress lyric alignment: calm centered status only. No badge/button
    // row, no wrapper gap when idle; the lyrics scroll region starts
    // immediately below the single status line.
    if (!display.id.empty() && autosync::is_busy_for(display.id))
    {
        const int pct = std::clamp(autosync::progress_percent(display.id), 0, 100);
        char status[32];
        std::snprintf(status, sizeof(status), "Syncing %d%%", pct);
        ImFont *font = ImGui::GetFont();
        const float fs = ImGui::GetFontSize();
        const float line_h = ImGui::GetTextLineHeight();
        const float text_w =
            font->CalcTextSizeA(fs, FLT_MAX, 0.0f, status).x;
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImDrawList *dl = ImGui::GetWindowDrawList();
        dl->AddText(font, fs,
                    ImVec2(origin.x + (content_w - text_w) * 0.5f, origin.y),
                    ui_text_dim_u32(), status);
        const float bar_w = std::min(content_w * 0.42f, ui_px(160.0f));
        const float bar_h = ui_px(2.0f);
        const float gap = ui_px(5.0f);
        if (bar_w > 1.0f)
        {
            const float bx = origin.x + (content_w - bar_w) * 0.5f;
            const float by = origin.y + line_h + gap;
            dl->AddRectFilled(ImVec2(bx, by), ImVec2(bx + bar_w, by + bar_h),
                              ui_overlay_u32(0.10f), bar_h * 0.5f);
            const float fill = std::clamp(pct / 100.0f, 0.0f, 1.0f);
            if (fill > 0.001f)
            {
                dl->AddRectFilled(ImVec2(bx, by),
                                  ImVec2(bx + bar_w * fill, by + bar_h),
                                  ui_accent_u32(0.88f), bar_h * 0.5f);
            }
        }
        ImGui::Dummy(ImVec2(0.0f, line_h + gap + bar_h + ui_px(6.0f)));
    }

    if (current_id.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_muted);
        centered_text("Nothing playing.");
        ImGui::PopStyleColor();
    }
    else if (!has_payload)
    {
        g_anim.wait_key = -1;
        g_anim.wait_presence = 0.0f;
        if (loading)
        {
            const std::string request_key =
                (state.lyrics_requested_id.empty() ? current_id
                                                   : state.lyrics_requested_id) +
                "|" + std::to_string(s_lyrics_loading_episode);
            draw_lyrics_loading(request_key);
        }
        else
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ui_c().text_muted);
            centered_text("Lyrics not loaded.");
            ImGui::PopStyleColor();
            if (centered_button("Load lyrics"))
                state.lyrics_refresh_requested = true;
        }
    }
    else
    {
        const Lyrics &lx = snap->lyrics;

        if (!lx.ok)
        {
            g_anim.wait_key = -1;
            g_anim.wait_presence = 0.0f;
            ImGui::PushStyleColor(ImGuiCol_Text, ui_c().accent_text);
            centered_text("Couldn't load lyrics.");
            ImGui::PopStyleColor();
            ImGui::Spacing();
            if (centered_button("Retry"))
                state.lyrics_refresh_requested = true;
        }
        else if (lx.none || lx.lines.empty())
        {
            g_anim.wait_key = -1;
            g_anim.wait_presence = 0.0f;
            draw_lyrics_empty_state(state, display,
                                    lyrics_marked_instrumental(display.id));
        }
        else
        {
            // ---- Animation clocks ----
            ImGuiIO &io = ImGui::GetIO();
            float dt = io.DeltaTime;
            if (dt <= 0.0f)
                dt = 1.0f / 60.0f;
            if (dt > 0.1f)
                dt = 0.1f;
            if (!ui_animations_enabled())
            {
                g_anim.alpha = 1.0f;
            }
            else if (g_anim.alpha < 1.0f)
            {
                g_anim.alpha += dt / 0.28f;
                if (g_anim.alpha > 1.0f)
                    g_anim.alpha = 1.0f;
            }
            const float alpha = g_anim.alpha;

            ImGuiStyle &st = ImGui::GetStyle();
            // GetFontSize() is already scaled by FontScaleMain. PushFont()
            // expects the unscaled base and applies that scale itself, so keep
            // both values: draw_size is what the glyphs end up at, font_base is
            // what we hand back to ImGui for the per-line size animation.
            const float draw_size = ImGui::GetFontSize();
            const float font_base = draw_size / std::max(0.0001f, st.FontScaleMain);
            const float item_sp_y = ui_px(12.0f);

            // The scroll region always fills the space under the header, and the
            // lyrics always start at the top of it. The old version sized the
            // child from the *previous* frame's measured content height and
            // branched on "does it fit": that read 0 on the first frame after a
            // track change, snapped the lines into a half-viewport pad, then
            // jumped up to the top on the very next frame once the measurement
            // arrived. Pinning the layout makes frame 1 identical to frame 2.
            // (The active line still eases toward the centre, just clamped to
            // whatever scroll range actually exists -- no big blank above the
            // first line.)
            const float remaining = ImGui::GetContentRegionAvail().y;
            const float child_h = remaining > ui_px(40.0f) ? remaining : ui_px(40.0f);
            // Clearance so the top edge fade never dims the first line at rest.
            const float soft_fade_px =
                state.settings.edge_fade_height > 0.5f
                    ? std::max(42.0f, state.settings.edge_fade_height)
                    : 0.0f;
            const float pad = ui_px(soft_fade_px) + ui_px(6.0f);

            // Zero the child's window padding so the lyrics align with the
            // header and the pad measurements stay exact.
            ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
            ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
            ImGui::BeginChild("LyricsScroll", ImVec2(content_w, child_h), ImGuiChildFlags_None,
                              ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoScrollbar);
            ImGui::PopStyleColor();
            const ImVec2 lyrics_view_pos = ImGui::GetWindowPos();

            ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(st.ItemSpacing.x, item_sp_y));

            // Same smooth wheel/touch pipeline as the main lists: consume the
            // frame's chased scroll pixels before anything else this frame.
            // The helper schedules the new scroll target for the next frame.
            float smooth_scroll_target = 0.0f;
            const bool smooth_scrolled =
                smooth_scroll_child_ex(&smooth_scroll_target);

            if (pad > 0.0f)
                ImGui::Dummy(ImVec2(0.0f, pad));

            // Continuous content-local Y for lyric blocks. ImGui's ItemSize()
            // truncates the cursor to whole pixels after each Dummy, which makes
            // an animated line scale jump rows below it in 1 px steps; we keep
            // our own float Y and place each block explicitly instead.
            const float base_font_size = ImGui::GetFontSize();
            const float base_line_height = ImGui::GetTextLineHeight();
            const float lyric_line_ratio =
                base_line_height / std::max(1.0f, base_font_size);
            auto content_y_from_screen = [&](float screen_y) {
                return screen_y - lyrics_view_pos.y + ImGui::GetScrollY();
            };
            auto last_item_next_y = [&]() {
                return content_y_from_screen(ImGui::GetItemRectMax().y) + item_sp_y;
            };
            float layout_y = pad > 0.0f ? pad + item_sp_y : 0.0f;

            // Floating Resync pill: claim its hit target before the lyric rows
            // so a line underneath can't steal the click, then paint it after
            // the rows/fades. Visibility eases with resync_alpha.
            bool resync_btn_hovered = false;
            bool resync_btn_clicked = false;
            ImVec2 resync_btn_min(0.0f, 0.0f);
            ImVec2 resync_btn_max(0.0f, 0.0f);
            if (lx.synced && g_anim.resync_alpha > 0.01f)
            {
                const UiMetrics &rm = ui_m();
                const float pill_h = ui_px(40.0f);
                const float rmarg = rm.space_4;
                const float pill_fs = 16.0f * rm.text_scale;
                const ImVec2 label_sz =
                    g_ui_fonts.medium
                        ? g_ui_fonts.medium->CalcTextSizeA(pill_fs, FLT_MAX, 0.0f,
                                                           "Resync")
                        : ImVec2(0.0f, 0.0f);
                const float icon_sz = 15.0f * rm.layout_scale;
                const float pill_gap = 8.0f * rm.layout_scale;
                const float pill_pad = 18.0f * rm.layout_scale;
                const float pill_w = pill_pad * 2.0f + icon_sz + pill_gap + label_sz.x;
                const ImVec2 wpos = ImGui::GetWindowPos();
                const ImVec2 wsize = ImGui::GetWindowSize();
                resync_btn_min = ImVec2(wpos.x + wsize.x - rmarg - pill_w,
                                        wpos.y + wsize.y - rmarg - pill_h);
                resync_btn_max = ImVec2(resync_btn_min.x + pill_w,
                                        resync_btn_min.y + pill_h);
                const ImVec2 saved = ImGui::GetCursorScreenPos();
                ImGui::SetCursorScreenPos(resync_btn_min);
                ImGui::InvisibleButton("##lyrics_resync",
                                       ImVec2(pill_w, pill_h));
                resync_btn_hovered = ImGui::IsItemHovered();
                resync_btn_clicked = ImGui::IsItemClicked();
                ImGui::SetCursorScreenPos(saved);
            }

            float active_center = -1.0f;
            float active_center_sum = 0.0f;
            int active_center_count = 0;
            int active = -1;
            bool seek_requested = false;
            double seek_pos = 0.0f;
            bool lyric_focus_scrolled = false;
            float lyric_focus_centre = -1.0f;
            // Glow-weighted centre of the lyrics: a continuous blend of the
            // line centres, each weighted by that line's eased active-ness.
            // When the active line changes the weight slides from the old line
            // to the new one, so the value glides between the two centres and
            // the scroll follows along instead of jumping.
            float centre_sum = 0.0f;
            float centre_acc = 0.0f;
            bool morphing = false;
            if (lx.synced)
            {
                const LyricsProgressView progress =
                    lyrics_current_progress(state, player, lx);
                active = progress.line;
                // Repeated ("alike") verses and simultaneous rows share one
                // start timestamp. `active_line_binary_search` resolves a
                // duplicate start to the last duplicate, so expand it back to
                // the whole group and treat every row in it as active together
                // instead of skipping the earlier rows (which made the
                // highlight and the auto-scroll jump over repeated verses).
                int active_first = active;
                int active_last = active;
                if (active >= 0)
                {
                    lyrics_clock::line_group_for_index(lx, active, active_first,
                                                       active_last);
                    // A group may also contain rows whose start lies in the
                    // future (an overlapping duet partner). Those stay future
                    // until the latch actually reaches them.
                    active_last = std::min(active_last, active);
                }
                const double tplay = lyrics_visual_time(state, player) -
                                     state.settings.lyrics_offset;

                // Detect multi-singer duet tracks so v1/v2 align cleanly to
                // opposite edges while solo tracks remain centered.
                bool has_duet = false;
                {
                    std::string first_ag;
                    for (const auto &rl : lx.rich)
                    {
                        if (rl.agent.empty())
                            continue;
                        if (first_ag.empty())
                            first_ag = rl.agent;
                        else if (rl.agent != first_ag)
                        {
                            has_duet = true;
                            break;
                        }
                    }
                }

                const lyrics_clock::InterludeDotsState wait_state =
                    lyrics_clock::should_show_interlude_dots(
                        lx, tplay, lyrics_cached_vocal_density(display.id));
                lyrics_log_dots_telemetry(display.id, wait_state);
                const int live_wait_key =
                    wait_state.show ? wait_state.key : -1; // 0 intro, i+1 gap
                if (live_wait_key >= 0)
                {
                    g_anim.wait_key = live_wait_key;
                    g_anim.wait_progress =
                        std::clamp(wait_state.progress, 0.0f, 1.0f);
                    // The helper's own envelope eases opacity in/out and the
                    // row height follows the same presence value; no trailing
                    // lag leaves dots after the hide cushion.
                    g_anim.wait_presence =
                        ui_animations_enabled()
                            ? std::clamp(wait_state.alpha, 0.0f, 1.0f)
                            : 1.0f;
                }
                else if (g_anim.wait_key >= 0)
                {
                    g_anim.wait_key = -1;
                    g_anim.wait_presence = 0.0f;
                }
                if (g_anim.wait_key >= 0 && ui_animations_enabled() &&
                    (live_wait_key < 0 || state.playing.load()))
                    morphing = true;

                if (g_anim.wait_key == 0)
                {
                    const bool wait_anim =
                        ui_animations_enabled() &&
                        (live_wait_key != 0 || state.playing.load());
                    ImGui::SetCursorPosY(layout_y);
                    draw_sidebar_wait_indicator(g_anim.wait_progress,
                                                alpha * panel_alpha, content_w,
                                                wait_anim, g_anim.wait_presence);
                    layout_y = last_item_next_y();
                }

                // (Re)size the per-line animation state. A fresh set is snapped
                // straight to its target so a newly arrived payload never
                // morphs in from black.
                bool snap_lines = false;
                if (g_anim.lines.size() != lx.lines.size())
                {
                    g_anim.lines.clear();
                    g_anim.lines.resize(lx.lines.size());
                    snap_lines = true;
                }
                const bool animate_lines = ui_animations_enabled() && !snap_lines;
                const float line_settle_rate =
                    1.0f / std::max(0.05f, kLineSettleSec);
                const float line_morph_rate =
                    std::max(1.0f, std::max(tunable("lyrics.morph_rate"),
                                            line_settle_rate));
                const float ease = animate_lines ? 1.0f - std::exp(-line_morph_rate * dt) : 1.0f;
                if (!animate_lines)
                    snap_lines = true;
                // Constant break size in final screen pixels (the widest the
                // line is ever drawn), so the morph can never re-wrap a line
                // mid-transition. The actual draw size follows ls.scale and is
                // never above this.
                const float wrap_size = draw_size * tunable("lyrics.active_scale");
                // Breathing room on both sides for the active-line accent bar
                // so a full-width verse never touches it. Text stays centred
                // in the panel; the bar sits just outside the inner gutter.
                const float line_gutter = ui_px(16.0f);
                const float lines_w = std::max(1.0f, content_w - line_gutter * 2.0f);
                const std::uint64_t line_track_gen = lyrics_track_generation();
                const std::uint64_t line_seek_epoch = lyrics_seek_epoch();

                for (int i = 0; i < (int)lx.lines.size(); ++i)
                {
                    LineState &ls = g_anim.lines[i];
                    // During a genuine long interlude the previous line's
                    // timestamps are finished even though the clock still
                    // points at it; ease it into the past-line style while the
                    // wait dots carry the gap.
                    const bool finished_wait_line =
                        wait_state.gap_qualifies && wait_state.prev_finished &&
                        wait_state.gap_after == i;
                    const bool in_active_group =
                        active >= 0 && i >= active_first && i <= active_last &&
                        !finished_wait_line;
                    const bool is_active = in_active_group;
                    const bool is_past =
                        (active >= 0 && i < active_first) || finished_wait_line;

                    ls.handoff.update(line_track_gen, line_seek_epoch,
                                      is_active, is_past, dt);
                    const bool handoff_anim =
                        ui_animations_enabled() && is_past &&
                        ls.handoff.animating();
                    if (handoff_anim)
                        morphing = true;

                    const float tgt_scale = is_active ? tunable("lyrics.active_scale") : 1.0f;
                    const float tgt_glow = is_active ? 1.0f : 0.0f;
                    const bool light_mode = ui_theme_is_light();
                    ImVec4 active_base;
                    if (light_mode)
                    {
                        // Deepen accent on light paper and cap its luminance so
                        // the active line always reads darker/higher-contrast
                        // than the paper and the muted lines around it.
                        const ImVec4 acc = ui_c().accent_text;
                        active_base = ImVec4(acc.x * 0.78f, acc.y * 0.74f,
                                             acc.z * 0.86f, 1.0f);
                        const float luma = 0.2126f * active_base.x +
                                           0.7152f * active_base.y +
                                           0.0722f * active_base.z;
                        if (luma > 0.42f)
                        {
                            const float k = 0.42f / luma;
                            active_base.x *= k;
                            active_base.y *= k;
                            active_base.z *= k;
                        }
                    }
                    else
                    {
                        active_base = ui_c().accent_text;
                    }
                    const ImVec4 past_base = sidebar_past_line_color();
                    ImVec4 tgt_col;
                    if (is_active)
                    {
                        tgt_col = active_base;
                    }
                    else if (is_past)
                    {
                        // Settled past lines use one uniform muted past-line
                        // colour, never the active accent.
                        tgt_col = past_base;
                    }
                    else
                    {
                        const float dist = active < 0 ? 1.0f : (float)(i - active);
                        tgt_col = sidebar_future_line_color(dist);
                    }

                    ls.scale += (tgt_scale - ls.scale) * ease;
                    ls.glow += (tgt_glow - ls.glow) * ease;
                    ls.col.x += (tgt_col.x - ls.col.x) * ease;
                    ls.col.y += (tgt_col.y - ls.col.y) * ease;
                    ls.col.z += (tgt_col.z - ls.col.z) * ease;
                    ls.col.w += (tgt_col.w - ls.col.w) * ease;
                    if (std::fabs(ls.scale - tgt_scale) > 0.003f ||
                        std::fabs(ls.glow - tgt_glow) > 0.005f ||
                        std::fabs(ls.col.x - tgt_col.x) > 0.004f ||
                        std::fabs(ls.col.w - tgt_col.w) > 0.005f)
                        morphing = true;

                    const float global_a = alpha * panel_alpha;
                    ImVec4 active_draw = active_base;
                    active_draw.w *= global_a;
                    ImVec4 past_draw = past_base;
                    past_draw.w *= global_a;
                    ImVec4 col = ls.col;
                    col.w *= global_a;
                    float settle_ease = 1.0f;
                    if (is_past)
                    {
                        if (handoff_anim)
                        {
                            const float st =
                                std::clamp(ls.handoff.settle_t, 0.0f, 1.0f);
                            settle_ease = st * st * (3.0f - 2.0f * st);
                            col = ImVec4(
                                active_draw.x + (past_draw.x - active_draw.x) *
                                                    settle_ease,
                                active_draw.y + (past_draw.y - active_draw.y) *
                                                    settle_ease,
                                active_draw.z + (past_draw.z - active_draw.z) *
                                                    settle_ease,
                                active_draw.w + (past_draw.w - active_draw.w) *
                                                    settle_ease);
                        }
                        else
                        {
                            col = past_draw;
                        }
                    }

                    int align = 0;
                    if (has_duet && i < (int)lx.rich.size())
                    {
                        const std::string &ag = lx.rich[(std::size_t)i].agent;
                        if (ag == "v1")
                            align = -1;
                        else if (ag == "v2" || ag == "v2000" || (!ag.empty() && ag[0] == 'o'))
                            align = 1;
                    }

                    ImGui::SetCursorPosY(layout_y);
                    const ImVec2 block_screen_min = ImGui::GetCursorScreenPos();
                    float top_y = layout_y;
                    std::string lyric_line = lx.lines[i];
                    const bool has_words =
                        i < (int)lx.rich.size() && !lx.rich[(std::size_t)i].words.empty();
                    if (!has_words)
                    {
                        const std::vector<std::string> halves =
                            split_lyric_display(lyric_line);
                        if (halves.size() == 2)
                            lyric_line = halves[0] + "\n" + halves[1];
                    }

                    ImGui::SetCursorScreenPos(
                        ImVec2(block_screen_min.x + line_gutter, block_screen_min.y));
                    // Continuous draw size: PushFont(NULL, ...) would round the
                    // font size to a whole pixel and make the scale animation
                    // jump 19 -> 20 -> 21 px. AddText accepts a float size and
                    // scales glyph quads continuously.
                    const float line_font_size = base_font_size * ls.scale;
                    const float line_font_line_h =
                        line_font_size * lyric_line_ratio;
                    bool drew_word_sync = false;
                    bool word_motion = false;
                    const double next_line_start =
                        lyric_next_line_start_sec(lx, i);
                    if (is_active && has_words)
                    {
                        ImVec4 dim_w = sidebar_future_line_color(0.0f);
                        dim_w.w *= global_a;
                        // Simultaneous peers (repeated rows sharing a start or
                        // a duet overlap) get their own word progress so each
                        // row sweeps on its own line index instead of being
                        // rendered as already-past by the latched lead line.
                        LyricsProgressView line_progress = progress;
                        if (i != active)
                        {
                            const lyrics_clock::LyricProgress raw =
                                raw_word_progress(
                                    lx.rich[(std::size_t)i].words, tplay, i,
                                    next_line_start);
                            line_progress.line = i;
                            line_progress.word = raw.word;
                            line_progress.syllable = raw.syllable;
                            line_progress.fill = raw.fill;
                        }
                        drew_word_sync = draw_sidebar_word_line(
                            lx.rich[(std::size_t)i].words, lx.lines[i], i,
                            line_progress, tplay, col, dim_w, wrap_size,
                            lines_w, align, line_font_size, line_font_line_h,
                            ui_animations_enabled(), 0, next_line_start, false,
                            1.0f, 1.0f, ImVec4(0.0f, 0.0f, 0.0f, 0.0f),
                            &word_motion);
                        // Hold the display cadence only while the sweep or a
                        // word lift actually moves; a held line with no active
                        // word is static and must not pin 60 FPS.
                        if (word_motion && state.playing && ui_animations_enabled())
                            morphing = true;
                    }
                    else if (handoff_anim && has_words)
                    {
                        // Finish any remaining tail to 100% and settle from
                        // active accent to the uniform muted past-line tone.
                        drew_word_sync = draw_sidebar_word_line(
                            lx.rich[(std::size_t)i].words, lx.lines[i], i,
                            progress, tplay, active_draw, past_draw, wrap_size,
                            lines_w, align, line_font_size, line_font_line_h,
                            ui_animations_enabled(), 0, next_line_start, true,
                            ls.handoff.finish_t, ls.handoff.settle_t, past_draw,
                            &word_motion);
                        if (word_motion && ui_animations_enabled())
                            morphing = true;
                    }
                    if (!drew_word_sync)
                    {
                        centered_wrapped_text(lyric_line.c_str(),
                                              ImGui::ColorConvertFloat4ToU32(col),
                                              wrap_size, lines_w, align,
                                              line_font_size, line_font_line_h);
                    }
                    ImVec2 item_rmin = ImGui::GetItemRectMin();
                    ImVec2 item_rmax = ImGui::GetItemRectMax();

                    // Echo / background vocal directly below its parent line.
                    if (i < (int)lx.rich.size() && !lx.rich[(std::size_t)i].bg_text.empty())
                    {
                        const RichLyricLine &rl = lx.rich[(std::size_t)i];
                        const float bg_scale = ls.scale * 0.78f;
                        const float bg_font_size = base_font_size * bg_scale;
                        const float bg_font_line_h =
                            bg_font_size * lyric_line_ratio;
                        ImGui::SetCursorScreenPos(ImVec2(
                            block_screen_min.x + line_gutter,
                            item_rmax.y + ui_px(2.0f)));
                        ImVec4 bg_col = col;
                        bg_col.w *= is_active ? 0.86f : 0.62f;
                        bool drew_bg_w = false;
                        if (is_active && !rl.bg_words.empty())
                        {
                            ImVec4 bg_dim = ui_c().text_dim;
                            bg_dim.w = bg_col.w * 0.55f;
                            const LyricsProgressView bg_progress =
                                lyrics_bg_progress(state, player, lx, i);
                            drew_bg_w = draw_sidebar_word_line(
                                rl.bg_words, rl.bg_text, i, bg_progress, tplay,
                                bg_col, bg_dim, wrap_size * 0.78f, lines_w,
                                align, bg_font_size, bg_font_line_h,
                                ui_animations_enabled(), 1,
                                next_line_start, false, 1.0f, 1.0f,
                                ImVec4(0.0f, 0.0f, 0.0f, 0.0f), &word_motion);
                            if (word_motion && state.playing && ui_animations_enabled())
                                morphing = true;
                        }
                        else if (handoff_anim && !rl.bg_words.empty())
                        {
                            ImVec4 bg_active = active_draw;
                            bg_active.w *= 0.86f;
                            ImVec4 bg_past = past_draw;
                            bg_past.w *= 0.62f;
                            drew_bg_w = draw_sidebar_word_line(
                                rl.bg_words, rl.bg_text, i, progress, tplay,
                                bg_active, bg_past, wrap_size * 0.78f, lines_w,
                                align, bg_font_size, bg_font_line_h,
                                ui_animations_enabled(), 1,
                                next_line_start, true, ls.handoff.finish_t,
                                ls.handoff.settle_t, bg_past, &word_motion);
                            if (word_motion && ui_animations_enabled())
                                morphing = true;
                        }
                        if (!drew_bg_w)
                        {
                            centered_wrapped_text(rl.bg_text.c_str(),
                                                  ImGui::ColorConvertFloat4ToU32(bg_col),
                                                  wrap_size * 0.78f, lines_w, align,
                                                  bg_font_size, bg_font_line_h);
                        }
                        ImVec2 bg_rmax = ImGui::GetItemRectMax();
                        item_rmax.y = std::max(item_rmax.y, bg_rmax.y);
                    }

                    // Architectural accent bar on the leading edge of the
                    // active line (fades cleanly with ls.glow). Opt-in from
                    // Settings -> Lyrics.
                    if (state.settings.lyrics_line_bar && ls.glow > 0.04f)
                    {
                        const float bar_w = ui_px(2.5f);
                        const float bar_x = (align > 0)
                                                ? (block_screen_min.x + content_w - bar_w - ui_px(3.0f))
                                                : (block_screen_min.x + ui_px(3.0f));
                        ImVec4 bar_c = ui_c().accent_text;
                        bar_c.w = 0.75f * ls.glow * alpha * panel_alpha;
                        ImGui::GetWindowDrawList()->AddRectFilled(
                            ImVec2(bar_x, item_rmin.y + ui_px(3.0f)),
                            ImVec2(bar_x + bar_w, item_rmax.y - ui_px(3.0f)),
                            ImGui::ColorConvertFloat4ToU32(bar_c), bar_w * 0.5f);
                    }

                    const float block_bottom_screen = item_rmax.y;
                    const float centre =
                        top_y + (block_bottom_screen - block_screen_min.y) * 0.5f;

                    centre_sum += ls.glow;
                    centre_acc += ls.glow * centre;
                    if (is_active)
                    {
                        // Fallback centre is the centroid of the whole active
                        // group, so a multi-row repeated verse never snaps the
                        // target to its last row when the weighted sum is tiny.
                        active_center_sum += centre;
                        ++active_center_count;
                    }

                    // Keyboard focus target for this line (Vim navigation).
                    ImGui::PushID(i);
                    const ImGuiID line_id = ImGui::GetID("##lyric_line");
                    ImGui::PopID();
                    const ui_kbd::ItemResult line_kb = ui_kbd::item_rect(
                        line_id, item_rmin, item_rmax, 4.0f);
                    if (line_kb.scrolled)
                    {
                        lyric_focus_scrolled = true;
                        lyric_focus_centre = centre;
                    }
                    if (line_kb.activated && i < (int)lx.times.size())
                    {
                        seek_pos = lyric_line_start_ms_at(lx, i) / 1000.0 +
                                   (double)state.settings.lyrics_offset;
                        seek_requested = true;
                        g_anim.manual_scroll = false;
                    }

                    // Click a line to seek to its timestamp; soft tonal hover +
                    // compact timestamp tag.
                    const ImVec2 mp_side = io.MousePos;
                    const bool over_line =
                        ImGui::IsWindowHovered() &&
                        mp_side.x >= item_rmin.x && mp_side.x <= item_rmax.x &&
                        mp_side.y >= item_rmin.y && mp_side.y <= item_rmax.y;
                    if (lx.synced && i < (int)lx.times.size() && over_line)
                    {
                        ImDrawList *sdl = ImGui::GetWindowDrawList();
                        sdl->AddRectFilled(
                            ImVec2(item_rmin.x + ui_px(2.0f), item_rmin.y - ui_px(3.0f)),
                            ImVec2(item_rmax.x - ui_px(2.0f), item_rmax.y + ui_px(3.0f)),
                            ui_overlay_u32(0.055f), ui_px(8.0f));
                        const int tsec =
                            std::max(0, lyric_line_start_ms_at(lx, i) / 1000);
                        char ts_buf[16];
                        std::snprintf(ts_buf, sizeof(ts_buf), "%d:%02d", tsec / 60, tsec % 60);
                        const std::string ts(ts_buf);
                        const float ts_sz = ui_px(10.5f);
                        const float ts_w = g_ui_fonts.medium->CalcTextSizeA(ts_sz, FLT_MAX, 0.0f, ts.c_str()).x;
                        sdl->AddText(g_ui_fonts.medium, ts_sz,
                                     ImVec2(item_rmax.x - ts_w - ui_px(6.0f),
                                            item_rmin.y + ui_px(1.0f)),
                                     ui_with_alpha(ui_accent_text_u32(), 0.72f * alpha * panel_alpha),
                                     ts.c_str());
                        ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                        if (ImGui::IsMouseClicked(ImGuiMouseButton_Left))
                        {
                            seek_pos = lyric_line_start_ms_at(lx, i) / 1000.0 +
                                       (double)state.settings.lyrics_offset;
                            seek_requested = true;
                            g_anim.manual_scroll = false;
                        }
                    }

                    // Gap wait indicator (live, or collapsing out after the
                    // next line has taken over).
                    float block_layout_bottom = block_bottom_screen;
                    if (g_anim.wait_key == i + 1)
                    {
                        const bool wait_anim =
                            ui_animations_enabled() &&
                            (live_wait_key != i + 1 || state.playing.load());
                        ImGui::SetCursorPosY(
                            content_y_from_screen(block_bottom_screen) + item_sp_y);
                        draw_sidebar_wait_indicator(g_anim.wait_progress,
                                                    alpha * panel_alpha, content_w,
                                                    wait_anim, g_anim.wait_presence);
                        block_layout_bottom =
                            std::max(block_layout_bottom, ImGui::GetItemRectMax().y);
                    }
                    layout_y =
                        content_y_from_screen(block_layout_bottom) + item_sp_y;
                }
            }
            else
            {
                // No active line here: make sure a leftover auto-centre from
                // the previous (synced) payload can't keep pinning 60 FPS.
                g_anim.wait_key = -1;
                g_anim.wait_presence = 0.0f;
                g_anim.auto_scroll = false;
                g_anim.hold = 0.0f;
                g_anim.manual_scroll = false;
                g_anim.resync_alpha = 0.0f;
                g_anim.resync_hover = 0.0f;
                g_anim.last_active = -2;

                // Unsynced lyrics: a plain, evenly dimmed block (no highlight).
                for (int i = 0; i < (int)lx.lines.size(); ++i)
                {
                    const ImU32 ucol = ui_with_alpha(
                        ui_text_dim_u32(), alpha * panel_alpha * 0.85f);
                    std::string lyric_line = lx.lines[i];
                    const std::vector<std::string> halves =
                        split_lyric_display(lyric_line);
                    if (halves.size() == 2)
                        lyric_line = halves[0] + "\n" + halves[1];
                    centered_wrapped_text(lyric_line.c_str(), ucol, 0.0f, content_w);
                    ImGui::PushID(i);
                    const ImGuiID line_id = ImGui::GetID("##lyric_line_plain");
                    ImGui::PopID();
                    const ui_kbd::ItemResult line_kb = ui_kbd::item_rect(
                        line_id, ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), 4.0f);
                    if (line_kb.scrolled)
                    {
                        lyric_focus_scrolled = true;
                        lyric_focus_centre =
                            (ImGui::GetItemRectMin().y + ImGui::GetItemRectMax().y) * 0.5f -
                            ImGui::GetWindowPos().y + ImGui::GetScrollY();
                    }
                }
            }

            if (active_center_count > 0)
                active_center =
                    active_center_sum / (float)active_center_count;

            if (lx.synced)
                ImGui::SetCursorPosY(layout_y);
            ImGui::Dummy(ImVec2(0.0f, pad)); // symmetric bottom padding
            ImGui::PopStyleVar();

            // ---- Scroll: unified target eased toward (wheel + auto-centre) ----
            float real = ImGui::GetScrollY();
            float max_scroll = ImGui::GetScrollMaxY();
            if (!g_anim.scroll_pos_valid)
            {
                g_anim.scroll_pos = std::clamp(real, 0.0f, max_scroll);
                g_anim.scroll_pos_valid = true;
            }
            // smooth_scroll_child_ex() above scheduled this frame's chased
            // wheel/touch pixels (the shared main-area path), so adopt that
            // target and enter manual reading mode. Do not overwrite the
            // scheduled ImGui target later this frame.
            if (smooth_scrolled && max_scroll > 0.0f)
            {
                g_anim.manual_scroll = true;
                g_anim.auto_scroll = false;
                g_anim.hold = 0.0f;
                g_anim.scroll_target = std::clamp(smooth_scroll_target, 0.0f, max_scroll);
                g_anim.scroll_pos = g_anim.scroll_target;
            }
            if (!smooth_scrolled && lyric_focus_scrolled && lyric_focus_centre >= 0.0f)
            {
                // Keyboard cursor moved to a line: centre it and enter manual
                // reading mode so a verse change can't yank the view away.
                g_anim.manual_scroll = true;
                g_anim.auto_scroll = false;
                g_anim.hold = 0.0f;
                float tgt = lyric_focus_centre - child_h * 0.5f;
                tgt = std::max(0.0f, std::min(max_scroll, tgt));
                g_anim.scroll_target = tgt;
            }
            if (!g_anim.scroll_init)
            {
                g_anim.scroll_init = true;
                // Start at the top: before the first lyric timestamp the
                // active line is -1, and the lyrics should be pinned to the
                // top of the panel instead of wherever the previous song left
                // the scroll position.
                g_anim.scroll_target = 0.0f;
                g_anim.scroll_pos = 0.0f;
            }

            if (resync_btn_clicked)
            {
                // The click also cancelled any kinetic wheel state in the
                // input layer; make sure the follow target starts clean.
                reset_wheel_scroll();
                g_anim.manual_scroll = false;
                if (lx.synced)
                {
                    g_anim.auto_scroll = (active >= 0);
                    g_anim.hold = g_anim.auto_scroll ? tunable("lyrics.hold_sec") : 0.0f;
                    if (active < 0)
                        g_anim.scroll_target = 0.0f;
                }
            }

            if (lx.synced)
            {
                if (active != g_anim.last_active)
                {
                    g_anim.last_active = active;
                    if (!g_anim.manual_scroll)
                    {
                        // Nothing to centre on before the first line, and an
                        // inactive state must not keep owning the target (the
                        // hold is only ever decremented below, while active >= 0).
                        g_anim.auto_scroll = (active >= 0);
                        g_anim.hold = g_anim.auto_scroll ? tunable("lyrics.hold_sec") : 0.0f;
                        // Before the first timestamp the lyrics should sit at
                        // the top of the panel, not wherever the previous song
                        // left the scroll position.
                        if (active < 0)
                            g_anim.scroll_target = 0.0f;
                    }
                }

                // Follow the glow-weighted centre every frame while the auto-
                // centre owns the target, so the scroll eases along with the
                // morphing lines rather than waiting for the index to flip.
                // active/centre are content-space (GetCursorPosY ignores
                // scroll), so the target is the centre minus half a viewport,
                // clamped to [0, max_scroll] -- which keeps the early lines
                // pinned to the top when there is no range above them yet.
                if (!g_anim.manual_scroll && g_anim.auto_scroll && active >= 0)
                {
                    float centre = centre_sum > 1.0e-3f ? centre_acc / centre_sum
                                                        : active_center;
                    if (centre >= 0.0f)
                    {
                        float tgt = centre - child_h * 0.5f;
                        if (tgt < 0.0f)
                            tgt = 0.0f;
                        if (tgt > max_scroll)
                            tgt = max_scroll;
                        g_anim.scroll_target = tgt;
                    }
                    if (morphing)
                        g_anim.hold = tunable("lyrics.hold_sec"); // the hold only starts once settled
                    else if ((g_anim.hold -= dt) <= 0.0f)
                        g_anim.auto_scroll = false; // hand the target back
                }
            }

            bool scroll_anim = smooth_scrolled;
            if (!smooth_scrolled)
            {
                g_anim.scroll_target =
                    std::clamp(g_anim.scroll_target, 0.0f, max_scroll);
                g_anim.scroll_pos =
                    std::clamp(g_anim.scroll_pos, 0.0f, max_scroll);
                float diff = g_anim.scroll_target - g_anim.scroll_pos;
                const bool animate_scroll = ui_animations_enabled();
                scroll_anim = animate_scroll && std::fabs(diff) > kScrollSettlePx;
                if (!animate_scroll)
                {
                    g_anim.scroll_pos = g_anim.scroll_target;
                    ImGui::SetScrollY(g_anim.scroll_pos);
                }
                else if (scroll_anim)
                {
                    float e = 1.0f - std::exp(-tunable("lyrics.ease_rate") * dt);
                    g_anim.scroll_pos += diff * e;
                    if (std::fabs(g_anim.scroll_target - g_anim.scroll_pos) < kScrollSettlePx)
                        g_anim.scroll_pos = g_anim.scroll_target;
                    ImGui::SetScrollY(g_anim.scroll_pos);
                }
                else
                {
                    g_anim.scroll_pos = g_anim.scroll_target;
                    ImGui::SetScrollY(g_anim.scroll_pos);
                }
            }

            // Floating Resync button visibility/hover easing. Shown only
            // while the panel is in manual reading mode with a scrollable
            // synced list to return to.
            bool resync_moving = false;
            {
                const float target =
                    (lx.synced && g_anim.manual_scroll && max_scroll > 0.0f) ? 1.0f : 0.0f;
                const float hover_target = resync_btn_hovered ? 1.0f : 0.0f;
                if (ui_animations_enabled())
                {
                    const float e = 1.0f - std::exp(-16.0f * dt);
                    g_anim.resync_alpha += (target - g_anim.resync_alpha) * e;
                    g_anim.resync_hover += (hover_target - g_anim.resync_hover) * e;
                    if (std::fabs(g_anim.resync_alpha - target) > 0.002f ||
                        std::fabs(g_anim.resync_hover - hover_target) > 0.002f)
                        resync_moving = true;
                }
                else
                {
                    g_anim.resync_alpha = target;
                    g_anim.resync_hover = hover_target;
                }
                if (g_anim.resync_alpha < 0.002f)
                    g_anim.resync_alpha = 0.0f;
            }

            // Top/bottom edge gradients dissolve the scrolling lyrics into the
            // ambient backdrop (sampled from the actual backdrop, never a flat
            // black/white mask), matching the other scrollable panels.
            ui_draw_scroll_edge_fades(state.settings.edge_fade_height);
            if (state.settings.edge_fade_height > 0.5f)
            {
                ImDrawList *fdl = ImGui::GetWindowDrawList();
                const ImVec2 fwp = ImGui::GetWindowPos();
                const ImVec2 fws = ImGui::GetWindowSize();
                const float fade_h = std::min(
                    ui_px(std::max(42.0f, state.settings.edge_fade_height)),
                    fws.y * 0.15f);
                if (fade_h > 1.0f)
                {
                    ui_draw_vertical_fade(fdl, ImVec2(fwp.x, fwp.y),
                                          ImVec2(fwp.x + fws.x, fwp.y + fade_h), true, 0.58f);
                    ui_draw_vertical_fade(fdl,
                                          ImVec2(fwp.x, fwp.y + fws.y - fade_h),
                                          ImVec2(fwp.x + fws.x, fwp.y + fws.y), false, 0.76f);
                }
            }

            // Floating Resync pill: surface + accent treatment coherent with
            // the app's other round/pill controls. Painted after the fades so
            // it stays crisp over the bottom edge wash.
            if (resync_btn_max.x > resync_btn_min.x && g_anim.resync_alpha > 0.002f)
            {
                const float a = std::clamp(g_anim.resync_alpha, 0.0f, 1.0f);
                const float hv = std::clamp(g_anim.resync_hover, 0.0f, 1.0f);
                const ImVec2 pmin = resync_btn_min;
                const ImVec2 pmax = resync_btn_max;
                const ImVec2 c((pmin.x + pmax.x) * 0.5f, (pmin.y + pmax.y) * 0.5f);
                const float rounding = (pmax.y - pmin.y) * 0.5f;
                ImDrawList *rdl = ImGui::GetWindowDrawList();
                const ImVec4 surf = ui_c().surface;
                rdl->AddRectFilled(ImVec2(pmin.x, pmin.y + ui_px(2.0f)),
                                   ImVec2(pmax.x, pmax.y + ui_px(2.0f)),
                                   IM_COL32(0, 0, 0, (int)(55.0f * a)), rounding);
                rdl->AddRectFilled(pmin, pmax,
                                   ui_col(ImVec4(surf.x, surf.y, surf.z, a)), rounding);
                rdl->AddRectFilled(pmin, pmax,
                                   ui_accent_u32((0.16f + 0.10f * hv) * a), rounding);
                rdl->AddRect(pmin, pmax,
                             ui_accent_u32((0.60f + 0.30f * hv) * a), rounding, 0, 1.0f);

                const UiMetrics &rm = ui_m();
                const float fs = 16.0f * rm.text_scale;
                ImFont *font = g_ui_fonts.medium;
                const ImVec2 ts =
                    font ? font->CalcTextSizeA(fs, FLT_MAX, 0.0f, "Resync")
                         : ImVec2(0.0f, 0.0f);
                const float icon_sz = 15.0f * rm.layout_scale;
                const float gap = 8.0f * rm.layout_scale;
                const float group_w = icon_sz + gap + ts.x;
                const float gx = pmin.x + (pmax.x - pmin.x - group_w) * 0.5f;
                const float gy = pmin.y + (pmax.y - pmin.y - ts.y) * 0.5f;
                const ImU32 col = ui_with_alpha(ui_accent_text_u32(), a);
                ui_draw_icon(rdl, UiIcon::Refresh,
                             ImVec2(gx + icon_sz * 0.5f, c.y), icon_sz, col, 1.7f);
                if (font && ts.x > 0.0f)
                    rdl->AddText(font, fs, ImVec2(gx + icon_sz + gap, gy), col,
                                 "Resync");
                if (resync_btn_hovered)
                {
                    ImGui::SetMouseCursor(ImGuiMouseCursor_Hand);
                    ImGui::SetTooltip("Resync to current line");
                }
            }
            ImGui::EndChild();
            ImGui::PopStyleVar(); // WindowPadding

            if (seek_requested)
                player.seek(seek_pos);

            // Keep the main loop at the display cadence while any of it is
            // in motion. The morph must be included: without it a verse
            // change would render at the slow playback cadence and look choppy.
            set_lyrics_animating(ui_animations_enabled() &&
                                 (scroll_anim || alpha < 1.0f || morphing ||
                                  g_anim.auto_scroll || resync_moving));
        }
    }

    // Right-clicked from the header (art, title or artist): the same menu as
    // the list rows, drawn inside this panel's window.
    ui_track_context_menu(state, display, false, false, nullptr, nullptr, nullptr);

    ImGui::PopStyleVar(); // tab body brightness
    ImGui::PopStyleVar(); // lyrics panel enter alpha
    ImGui::EndChild();
    ImGui::PopStyleVar(); // panel padding
}
