#pragma once

#include "ytdlp.h"

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// ----------------------------------------------------------------------
// Studio songwriting project (schema v2).
//
// A project can be beat-backed (local file or YouTube Music) or beatless
// ("Lyrics only"). Multiple projects may reference the same beat. The
// canonical project file is <config>/studio/projects/<project_id>.studio.json
// with a lightweight index.json cache and non-destructive legacy .cfproj
// migration.
// ----------------------------------------------------------------------

struct LyricLine
{
    std::string id;
    std::string text;
    std::string cue_id;    // legacy/compat link to a section cue
    double start_sec = -1.0; // -1 = untimed
    double end_sec = -1.0;
    std::string section_id;
};

struct Cue
{
    std::string id;
    double time = 0.0;
    int type = 0;  // 0 marker, 1 section, 2 note (legacy)
    int color = 0; // palette index
    std::string label;
    std::string lyric_id; // optional legacy 1:1 link
    // New structured section type: Intro, Verse, Pre, Hook, Bridge, Outro, Custom.
    std::string section_type = "Section";
};

struct SongProject
{
    int schema_version = 2;
    std::string id;
    std::string title;
    std::string artist;
    std::int64_t created_at = 0;
    std::int64_t updated_at = 0;
    std::int64_t last_opened_at = 0;

    // Beat provenance.
    std::string beat_source = "none"; // none | local | ytmusic
    std::string audio_path;
    std::string yt_video_id;
    std::string beat_title;
    std::string beat_artist;
    std::string thumbnail;
    double duration_sec = 0.0;
    double bpm = 0.0;
    double bpm_multiplier = 1.0; // 0.5 | 1.0 | 2.0

    std::string snap_mode = "bar"; // bar | beat | off
    int pre_roll_mode = 0;         // 0 off, 1 1 bar, 2 2 s
    int reaction_offset_ms = 0;
    bool loop_enabled = false;
    double loop_a = -1.0;
    double loop_b = -1.0;
    std::string scratchpad;

    // Compatibility/legacy fields (still used by auto-sync and the timeline).
    Track beat;
    std::vector<LyricLine> lyrics;
    std::vector<Cue> cues;
    float zoom = 90.0f;
    bool following = true;
    bool snap = true;

    // Compatibility aliases for schema terminology.
    std::vector<Cue> &sections() { return cues; }
    const std::vector<Cue> &sections() const { return cues; }
};

struct StudioProjectSummary
{
    std::string id;
    std::string title;
    std::string artist;
    std::string beat_source = "none";
    std::string audio_path;
    std::string yt_video_id;
    std::string beat_title;
    std::string beat_artist;
    std::string thumbnail;
    double duration_sec = 0.0;
    double bpm = 0.0;
    double bpm_multiplier = 1.0;
    int total_lines = 0;
    int timed_lines = 0;
    int section_count = 0;
    bool beatless = true;
    bool missing_beat = false;
    std::int64_t created_at = 0;
    std::int64_t updated_at = 0;
    std::int64_t last_opened_at = 0;
};

// ---- Paths / ids ----
std::string studio_project_id_for_beat(const std::string &beat_id);
std::string studio_projects_dir();
std::string studio_project_path(const std::string &project_id);
std::string studio_project_index_path();
std::string studio_legacy_marker_path();
std::string new_project_id(const std::string &beat_key);
std::string new_studio_id(const char *prefix);
std::string studio_project_id_from_title(const std::string &title,
                                         const std::string &beat_key = "");

// ---- Persistence (atomic .tmp -> flush -> rename) ----
bool save_song_project(const SongProject &project);
bool load_song_project(const std::string &project_id, SongProject &out);
bool studio_load_project_json(const std::string &json, SongProject &out);
bool delete_song_project(const std::string &project_id);
bool duplicate_song_project(const std::string &project_id,
                            const std::string &new_title, std::string &out_id);
bool rename_song_project(const std::string &project_id,
                         const std::string &new_title);
bool load_latest_song_project(SongProject &out);
std::vector<std::pair<std::string, std::string>> list_projects_for_beat(
    const std::string &beat_id);

// ---- Index + migration ----
std::vector<StudioProjectSummary> load_project_index(bool force_rebuild = false);
bool rebuild_project_index(
    std::vector<StudioProjectSummary> *out = nullptr);
std::vector<StudioProjectSummary> search_projects(const std::string &query,
                                                  const std::string &sort_mode);
std::vector<StudioProjectSummary> list_all_projects(const std::string &sort_mode);
void migrate_legacy_projects();

// ---- Project helpers ----
StudioProjectSummary summarize_project(const SongProject &project);
bool project_has_beat(const SongProject &project);
bool project_beat_missing(const SongProject &project);
std::string project_effective_beat_source(const SongProject &project);
std::string project_beat_label(const SongProject &project);
void project_touch_updated(SongProject &project);
void project_mark_opened(SongProject &project);
void project_apply_beat(SongProject &project, const Track &beat,
                        bool ytmusic_source, const std::string &audio_path);
void project_remove_beat(SongProject &project);
void project_normalize(SongProject &project);

// ---- Templates / Write <-> Time reconciliation ----
std::vector<std::string> studio_template_headers(const std::string &template_id);
bool studio_text_is_section_header(const std::string &text,
                                   std::string *section_name = nullptr);
std::string studio_section_type_from_header(const std::string &header);
std::string studio_build_write_text(const SongProject &project);
void studio_apply_template(SongProject &project, const std::string &template_id);
bool studio_reconcile_write_text(
    SongProject &project, const std::string &text,
    std::vector<std::string> *missing_sections = nullptr);
std::vector<std::string> studio_find_missing_sections(
    const std::string &text, const SongProject &project);

// ---- Pure timing / text helpers ----
double studio_effective_bpm(double base_bpm, double multiplier);
double studio_beat_duration(double base_bpm, double multiplier);
double studio_bar_duration(double base_bpm, double multiplier);
double studio_pre_roll_seconds(int pre_roll_mode, double base_bpm,
                               double multiplier);
double studio_snap_time(double t, double base_bpm, double multiplier,
                        const std::string &snap_mode, double bar_origin = 0.0);
double studio_apply_reaction_offset(double t, int offset_ms);
std::string studio_format_clock(double seconds);
int studio_count_syllables_utf8(const std::string &text);
std::string studio_format_lrc_time(double seconds);
std::string studio_export_lrc(const SongProject &project);
std::string studio_export_plain(const SongProject &project,
                                bool include_section_headers);
std::string studio_project_json(const SongProject &project);
std::string studio_relative_time(std::int64_t epoch_sec, std::int64_t now_sec);

// ---- Studio transfer / follow / frame-pacing pure helpers ----
// Play/pause toggles and transport actions never re-enable Follow; only the
// Follow button or F toggle does. Manual waveform navigation forces it off.
bool studio_follow_after_transport(bool current_follow);
bool studio_follow_after_manual_waveform(bool current_follow);
// True when Studio needs full smooth 60 FPS / monitor-vsync pacing.
bool studio_should_render_smooth(bool studio_active, bool audio_playing,
                                 bool recent_interaction, bool waveform_settling,
                                 bool modal_open);

// ---- Section timing helpers ----
// Clamp a dragged section against its current neighbors by stable id so two
// dividers can never cross or tangle.
double studio_clamp_section_time(const SongProject &project,
                                 const std::string &section_id,
                                 double proposed_time, double duration,
                                 double min_gap = 0.25);
// Sort sections monotonically and enforce 0 <= time <= duration with a minimum
// gap between consecutive markers. Stable by id when timestamps tie.
void studio_normalize_section_times(SongProject &project, double duration,
                                    double min_gap = 0.25);
bool studio_section_is_active_loop(const SongProject &project,
                                   const std::string &section_id);

// ---- Write / preview / grid / layout pure helpers ----
struct StudioWriteStats
{
    int lines = 0;     // non-header lyric lines
    int syllables = 0; // syllables across non-header lyric lines only
};
StudioWriteStats studio_write_stats(const std::string &write_text);

// True only when the line has a genuinely captured end (not -1, not a
// synthetic copy of the next line's start timestamp).
bool studio_line_has_captured_end(const LyricLine &line,
                                  double next_start_sec = -1.0);
// Build the lightweight Lyrics view Preview passes to the shared
// should_show_interlude_dots() helper. Line-only Studio lines get
// is_line_only=true / has_real_end_times=false and no synthetic word spans.
Lyrics studio_preview_lyrics(const SongProject &project);

// Single source of truth for Studio duration display:
// live mpv duration -> cached analysis duration -> project/beat duration.
double studio_resolve_duration_sec(double mpv_duration,
                                   double analysis_duration,
                                   double project_duration,
                                   double beat_duration = 0.0);
// Shared waveform x mapping used by grid/playhead/played-clip edge so they
// can never disagree by even one pixel across zoom/pan.
double studio_wave_time_to_x(double time_sec, double view_time_sec,
                             double pixels_per_second, double playhead_x);

// Top-bar title width budget after reserving the Saved chip + gaps + right-side
// controls so Save status never crowds or overlaps the project title.
float studio_topbar_title_budget(float total_width, float fixed_before_title,
                                 float saved_width, float gap_before_saved,
                                 float controls_after_saved);

struct StudioGridLine
{
    double time = 0.0;
    int beat_index = 0;
    int bar_number = 0;
    int beat_in_bar = 0;
    bool downbeat = false;
    bool sub_beat = false;
    bool show_bar_label = false;
};
// Build visible beat/bar grid lines. Uses detected beats when available at
// 1x; otherwise synthesizes a uniform grid from effective BPM (base *
// multiplier). Sub-beats are hidden when zoomed below ~12 px per beat and bar
// labels are thinned to keep at least ~28 px between labels.
std::vector<StudioGridLine> studio_build_beat_grid(
    double base_bpm, double bpm_multiplier, double first_beat_sec,
    double duration, double view_start, double view_end,
    double pixels_per_second, int beats_per_bar = 4,
    const std::vector<double> *detected_beats = nullptr,
    const std::vector<double> *detected_downbeats = nullptr);

// ---- Pure modal / validation / history state (unit-testable) ----
enum class StudioModalKind
{
    None = 0,
    NewProject,
    OpenProject,
    RelinkBeat,
    RenameProject,
    DeleteProject,
    Export,
    Shortcuts
};

struct StudioModalState
{
    std::vector<StudioModalKind> stack;
    bool any() const { return !stack.empty(); }
    StudioModalKind top() const { return stack.empty() ? StudioModalKind::None : stack.back(); }
    void open(StudioModalKind kind) { stack.push_back(kind); }
    void close_top() { if (!stack.empty()) stack.pop_back(); }
    void close_all() { stack.clear(); }
    // Esc always cancels the top modal cleanly (Delete's Esc = Cancel).
    bool escape_closes_top() const { return any(); }
    // Outside click never dismisses destructive/non-trivial modals.
    bool outside_click_dismisses_top() const
    {
        return any() && top() != StudioModalKind::DeleteProject &&
               top() != StudioModalKind::NewProject &&
               top() != StudioModalKind::RenameProject;
    }
    // Delete defaults focus to Cancel; all other forms default to primary.
    bool default_confirm_focus() const
    {
        return !any() || top() != StudioModalKind::DeleteProject;
    }
};

std::string studio_new_project_title(const std::string &typed,
                                     bool user_edited_title,
                                     const std::string &beat_title);
bool studio_modal_blocks_studio_shortcuts(const StudioModalState &state);

// Undo/redo snapshots for sections, drags and timing stamps.
void studio_history_push(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo,
                         const SongProject &before, std::size_t cap = 60);
bool studio_history_undo(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo, SongProject &current);
bool studio_history_redo(std::vector<SongProject> &undo,
                         std::vector<SongProject> &redo, SongProject &current);
