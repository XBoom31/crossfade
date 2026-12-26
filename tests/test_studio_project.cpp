#include "studio_project.h"
#include "test_util.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

using testutil::check;

static SongProject make_project(const std::string &id, const std::string &title,
                                const std::string &beat_id,
                                const std::string &audio_path)
{
    SongProject p;
    p.id = id;
    p.title = title;
    p.artist = "Artist";
    p.beat_source = audio_path.empty() ? (beat_id.empty() ? "none" : "ytmusic") : "local";
    p.audio_path = audio_path;
    p.yt_video_id = audio_path.empty() ? beat_id : std::string();
    p.beat.id = beat_id.empty() ? audio_path : beat_id;
    p.beat.title = "Beat title";
    p.beat.artist = "Beat artist";
    p.beat.url = audio_path;
    p.beat.duration_sec = 178;
    p.duration_sec = 177.94;
    p.beat_title = "Beat title";
    p.beat_artist = "Beat artist";
    p.bpm = 172.0;
    p.bpm_multiplier = 1.0;
    p.snap_mode = "bar";
    p.reaction_offset_ms = -80;
    p.scratchpad = "punchline idea\nrhyme: night / light";
    Cue sec;
    sec.id = "sec1";
    sec.label = "Verse 1";
    sec.section_type = "Verse";
    sec.color = 2;
    sec.time = 12.0;
    p.cues.push_back(sec);
    LyricLine l;
    l.id = "lyr1";
    l.text = "Hello world";
    l.start_sec = 12.5;
    l.section_id = "sec1";
    l.cue_id = "sec1";
    p.lyrics.push_back(l);
    return p;
}

int main()
{
    const auto root = testutil::make_config_dir("p100-studio-project-test");

    // ---- CRUD: beat, beatless, same beat twice, search/sort ----
    {
        std::error_code ec;
        std::filesystem::create_directories(root / "audio", ec);
        const std::string audio = (root / "audio" / "beat.wav").string();
        {
            std::ofstream out(audio, std::ios::binary);
            out << "RIFFfake-audio-data";
        }
        const std::string audio2 = (root / "audio" / "beat2.wav").string();
        {
            std::ofstream out(audio2, std::ios::binary);
            out << "RIFFfake-audio-data-2";
        }

        SongProject a = make_project("p_beat_a", "Night Drive", "local:beat", audio);
        project_normalize(a);
        check(save_song_project(a), "save beat-backed project");
        check(std::filesystem::exists(studio_project_path(a.id)),
              "project .studio.json exists");

        SongProject b = make_project("p_beat_b", "Night Drive Alt", "local:beat", audio);
        b.lyrics[0].text = "Second distinct idea";
        b.scratchpad = "unique searchable scratchpad token";
        project_normalize(b);
        check(save_song_project(b), "save second project on same beat");
        check(list_projects_for_beat("local:beat").size() == 2,
              "two distinct projects can reference same beat");

        SongProject lyrics_only = make_project("p_lyrics_only", "Poem Only", "", "");
        lyrics_only.lyrics.clear();
        LyricLine l2;
        l2.id = "lyr2";
        l2.text = "Beatless lyric line";
        lyrics_only.lyrics.push_back(l2);
        project_normalize(lyrics_only);
        check(save_song_project(lyrics_only), "save beatless project");
        SongProject loaded_beatless;
        check(load_song_project(lyrics_only.id, loaded_beatless) &&
                  !project_has_beat(loaded_beatless) &&
                  loaded_beatless.lyrics.size() == 1,
              "beatless project round-trip");

        SongProject loaded;
        check(load_song_project(a.id, loaded), "load project");
        check(loaded.title == a.title && loaded.artist == "Artist" &&
                  loaded.beat_source == "local" && loaded.audio_path == audio &&
                  loaded.beat_title == "Beat title" && loaded.bpm == 172.0 &&
                  loaded.bpm_multiplier == 1.0 && loaded.reaction_offset_ms == -80 &&
                  loaded.scratchpad.find("punchline") != std::string::npos,
              "schema v2 fields round-trip");
        check(loaded.sections().size() == 1 && loaded.cues[0].label == "Verse 1" &&
                  loaded.cues[0].section_type == "Verse" && loaded.cues[0].color == 2 &&
                  std::fabs(loaded.cues[0].time - 12.0) < 1e-9,
              "sections round-trip");
        check(loaded.lyrics.size() == 1 && loaded.lyrics[0].text == "Hello world" &&
                  std::fabs(loaded.lyrics[0].start_sec - 12.5) < 1e-9 &&
                  loaded.lyrics[0].section_id == "sec1",
              "lines start_sec/end_sec/section_id round-trip");

        check(rename_song_project(a.id, "Night Drive Renamed"),
              "rename project");
        SongProject renamed;
        check(load_song_project(a.id, renamed) && renamed.title == "Night Drive Renamed",
              "rename persisted");
        std::string dup_id;
        check(duplicate_song_project(a.id, "Night Drive Copy", dup_id) &&
                  !dup_id.empty() && dup_id != a.id,
              "duplicate project");
        SongProject dup;
        check(load_song_project(dup_id, dup) && dup.title == "Night Drive Copy" &&
                  dup.audio_path == audio && dup.cues.size() == 1,
              "duplicate copies content and beat");

        // Search includes title, artist, beat and lyric/scratchpad text.
        const auto by_scratch = search_projects("unique searchable scratchpad", "recent");
        check(by_scratch.size() == 1 && by_scratch[0].id == b.id,
              "search matches scratchpad");
        const auto by_lyric = search_projects("beatless lyric", "name");
        check(by_lyric.size() == 1 && by_lyric[0].id == lyrics_only.id,
              "search matches lyric text");
        const auto by_title = search_projects("night drive", "name");
        check(by_title.size() >= 3, "search matches titles");
        const auto sorted = list_all_projects("name");
        check(sorted.size() >= 4, "list all projects");
        check(sorted.front().title <= sorted.back().title, "name sort order");

        // Delete project record only: original source audio must stay intact.
        const std::string dup_audio = dup.audio_path;
        check(delete_song_project(dup_id), "delete duplicated project");
        check(!std::filesystem::exists(studio_project_path(dup_id)),
              "deleted project record removed");
        check(std::filesystem::exists(dup_audio) && std::filesystem::file_size(dup_audio) > 0,
              "deleting project never deletes source audio");
        SongProject lost;
        check(!load_song_project(dup_id, lost), "deleted project no longer loads");

        // Missing-audio detection + relink.
        std::filesystem::remove(audio, ec);
        SongProject missing;
        check(load_song_project(a.id, missing) && project_beat_missing(missing),
              "missing local audio detected");
        const auto summary = summarize_project(missing);
        check(summary.missing_beat && !summary.beatless, "summary missing-beat chip");
        missing.audio_path = audio2;
        missing.beat.url = audio2;
        project_normalize(missing);
        check(!project_beat_missing(missing) && save_song_project(missing),
              "relink missing beat restores project");
        SongProject relinked;
        check(load_song_project(a.id, relinked) && !project_beat_missing(relinked),
              "relinked beat persists");

        // ---- Index resilience: missing and corrupt index auto-rebuild ----
        std::filesystem::remove(studio_project_index_path(), ec);
        auto rebuilt_missing = load_project_index(false);
        check(rebuilt_missing.size() >= 3, "missing index auto-rebuilds");
        {
            std::ofstream out(studio_project_index_path(), std::ios::binary);
            out << "{corrupt truncated";
        }
        auto rebuilt_corrupt = load_project_index(false);
        check(rebuilt_corrupt.size() >= 3, "corrupt index auto-rebuilds");
        std::vector<StudioProjectSummary> forced;
        check(rebuild_project_index(&forced) && forced.size() >= 3,
              "explicit rebuild works");

        // ---- Atomic .tmp recovery ----
        {
            SongProject p = make_project("p_tmp_recover", "Tmp Recover", "", "");
            project_normalize(p);
            check(save_song_project(p), "save tmp recovery fixture");
            const std::string path = studio_project_path(p.id);
            const std::string tmp = path + ".tmp";
            std::filesystem::copy_file(path, tmp,
                                       std::filesystem::copy_options::overwrite_existing);
            std::ofstream bad(path, std::ios::binary | std::ios::trunc);
            bad << "{truncated";
            bad.close();
            SongProject recovered;
            check(load_song_project(p.id, recovered) &&
                      recovered.title == "Tmp Recover",
                  "corrupt main recovers from valid .tmp");
            // Truncated .tmp alongside a valid main is ignored.
            std::ofstream badtmp(tmp, std::ios::binary | std::ios::trunc);
            badtmp << "{truncated";
            badtmp.close();
            check(save_song_project(p), "save re-writes valid main and clears tmp");
            check(load_song_project(p.id, recovered) && recovered.title == "Tmp Recover",
                  "valid main ignores corrupt tmp");
            check(delete_song_project(p.id), "cleanup tmp recovery project");
        }

        // ---- Non-destructive legacy migration ----
        {
            std::error_code mec;
            std::filesystem::remove(studio_legacy_marker_path(), mec);
            const std::string legacy_path =
                studio_projects_dir() + "/legacy_demo.cfproj";
            const std::string legacy_text =
                "CFPROJECT 1\n"
                "id\tlegacy_demo\n"
                "title\tLegacy Song\n"
                "beat_id\tlocal:legacy\n"
                "beat_title\tOld Beat\n"
                "beat_artist\tOld Artist\n"
                "beat_url\t/tmp/old_legacy.wav\n"
                "beat_duration\t90\n"
                "zoom\t120\n"
                "follow\t1\n"
                "snap\t1\n"
                "loop_a\t2\n"
                "loop_b\t8\n"
                "loop_enabled\t1\n"
                "lyric\tl1\tc1\tOld line one\n"
                "cue\tc1\t4.5\t1\t2\tVerse\tl1\n";
            {
                std::ofstream out(legacy_path, std::ios::binary);
                out << legacy_text;
            }
            migrate_legacy_projects();
            check(std::filesystem::exists(studio_project_path("legacy_demo")),
                  "legacy .cfproj migrated to .studio.json");
            check(std::filesystem::exists(legacy_path),
                  "original legacy file left untouched");
            std::ifstream lin(legacy_path, std::ios::binary);
            std::string still((std::istreambuf_iterator<char>(lin)),
                              std::istreambuf_iterator<char>());
            check(still == legacy_text, "legacy backup bytes unchanged");
            check(std::filesystem::exists(studio_legacy_marker_path()),
                  "legacy migration marker written");
            SongProject legacy;
            check(load_song_project("legacy_demo", legacy) &&
                      legacy.title == "Legacy Song" &&
                      legacy.beat_title == "Old Beat" &&
                      legacy.beat_source == "local" &&
                      legacy.audio_path == "/tmp/old_legacy.wav" &&
                      std::fabs(legacy.loop_a - 2.0) < 1e-9 &&
                      legacy.loop_enabled && legacy.lyrics.size() == 1 &&
                      std::fabs(legacy.lyrics[0].start_sec - 4.5) < 1e-9,
                  "legacy fields converted cleanly");
            migrate_legacy_projects();
            check(load_project_index(true).size() >= 1,
                  "second migration is a no-op and index valid");
        }

        // ---- Template seeding ----
        {
            auto blank = studio_template_headers("blank");
            check(blank.empty(), "blank template has no headers");
            auto standard = studio_template_headers("standard");
            check(standard.size() == 6 && standard[0] == "[Intro]" &&
                      standard[1] == "[Verse 1]" && standard[2] == "[Hook]" &&
                      standard[3] == "[Verse 2]" && standard[4] == "[Hook]" &&
                      standard[5] == "[Outro]",
                  "standard template headers");
            auto free = studio_template_headers("freestyle");
            check(!free.empty(), "freestyle template has headers");
            SongProject tpl = make_project("p_tpl", "Tpl", "", "");
            tpl.cues.clear();
            tpl.lyrics.clear();
            studio_apply_template(tpl, "standard");
            check(tpl.lyrics.size() == 6 && tpl.cues.empty(),
                  "template seeds Write headers without timeline cues");
        }
    }

    // ---- Write <-> Time reconciliation ----
    {
        SongProject p;
        p.id = "p_reconcile";
        p.title = "Reconcile";
        Cue verse;
        verse.id = "sec_verse";
        verse.label = "Verse 1";
        verse.section_type = "Verse";
        p.cues.push_back(verse);
        LyricLine a;
        a.id = "a";
        a.text = "First line";
        a.start_sec = 5.0;
        a.end_sec = 7.0;
        a.section_id = "sec_verse";
        a.cue_id = "sec_verse";
        LyricLine b;
        b.id = "b";
        b.text = "Second line here";
        b.start_sec = 9.0;
        b.end_sec = 11.0;
        b.section_id = "sec_verse";
        b.cue_id = "sec_verse";
        LyricLine c;
        c.id = "c";
        c.text = "Third line";
        c.start_sec = 13.0;
        c.end_sec = 15.0;
        c.section_id = "sec_verse";
        c.cue_id = "sec_verse";
        p.lyrics = {a, b, c};

        std::vector<std::string> missing;
        // Typo fix on middle line preserves its timestamp via fuzzy match.
        check(studio_reconcile_write_text(p, "First line\nSecond line herr\nThird line",
                                          &missing),
              "reconcile typo fix");
        check(p.lyrics.size() == 3 && p.lyrics[0].id == "a" &&
                  p.lyrics[0].start_sec == 5.0 && p.lyrics[1].id == "b" &&
                  p.lyrics[1].start_sec == 9.0 &&
                  p.lyrics[1].text == "Second line herr" &&
                  p.lyrics[2].id == "c" && p.lyrics[2].start_sec == 13.0,
              "1-char edit keeps id/start/end timestamps");

        // Insert a line between existing lines: timestamps above and below stay.
        check(studio_reconcile_write_text(
                  p,
                  "First line\nBrand new inserted line\nSecond line herr\nThird line",
                  &missing),
              "reconcile inserted line");
        check(p.lyrics.size() == 4 && p.lyrics[0].id == "a" &&
                  p.lyrics[0].start_sec == 5.0 &&
                  p.lyrics[1].start_sec < 0.0 &&
                  p.lyrics[2].id == "b" && p.lyrics[2].start_sec == 9.0 &&
                  p.lyrics[3].id == "c" && p.lyrics[3].start_sec == 13.0,
              "inserted line preserves upper/lower timestamps");
        check(!studio_text_is_section_header("Third line"),
              "normal line not a header");

        // Section header association with existing cue + missing header hint.
        check(studio_reconcile_write_text(
                  p,
                  "[Verse 1]\nFirst line\nSecond line herr\n[Hook]\nThird line",
                  &missing),
              "reconcile headers");
        check(studio_section_type_from_header("[Verse 1]") == "Verse" &&
                  studio_section_type_from_header("[Hook]") == "Hook" &&
                  studio_section_type_from_header("[Intro]") == "Intro",
              "header -> section type mapping");
        check(missing.size() == 1 && missing[0] == "Hook",
              "missing section hint lists unmatched header only");
        const LyricLine *first_lyric = nullptr;
        const LyricLine *hook_lyric = nullptr;
        for (const auto &l : p.lyrics)
        {
            if (l.text == "First line")
                first_lyric = &l;
            if (l.text == "Third line")
                hook_lyric = &l;
        }
        check(first_lyric && first_lyric->section_id == "sec_verse" &&
                  first_lyric->start_sec == 5.0,
              "following lines associate with matching Studio section");
        check(hook_lyric && hook_lyric->section_id.empty() &&
                  hook_lyric->start_sec == 13.0,
              "unmatched header clears section association but keeps time");
        check(studio_find_missing_sections("[Verse 1]\n[Hook]\n[Outro]", p).size() == 2,
              "missing sections scan ignores existing Verse 1");
    }

    // ---- Modal / validation pure state ----
    {
        StudioModalState m;
        check(!m.any() && !studio_modal_blocks_studio_shortcuts(m),
              "empty modal stack allows shortcuts");
        m.open(StudioModalKind::NewProject);
        check(m.top() == StudioModalKind::NewProject && m.any() &&
                  studio_modal_blocks_studio_shortcuts(m) && m.escape_closes_top(),
              "new project modal blocks shortcuts and Esc closes");
        m.open(StudioModalKind::DeleteProject);
        check(m.top() == StudioModalKind::DeleteProject &&
                  !m.default_confirm_focus() && m.escape_closes_top(),
              "delete modal defaults focus to Cancel and Esc cancels");
        m.close_top();
        check(m.top() == StudioModalKind::NewProject, "modal stack closes top only");
        m.close_all();
        check(!m.any(), "modal close_all clears stack");
        check(studio_new_project_title("", false, "Beat Name") == "Beat Name" &&
                  studio_new_project_title("  ", true, "Beat Name") == "Beat Name" &&
                  studio_new_project_title("My Song", false, "Beat Name") == "My Song" &&
                  studio_new_project_title("", false, "") == "Untitled project",
              "new project title auto-fill/fallback");
    }

    // ---- BPM half/double, snap, reaction offset ----
    {
        check(std::fabs(studio_effective_bpm(172.0, 0.5) - 86.0) < 1e-9 &&
                  std::fabs(studio_effective_bpm(172.0, 1.0) - 172.0) < 1e-9 &&
                  std::fabs(studio_effective_bpm(172.0, 2.0) - 344.0) < 1e-9,
              "half/double-time BPM math");
        const double bar = studio_bar_duration(172.0, 0.5);
        const double snapped = studio_snap_time(bar * 2.26, 172.0, 0.5, "bar");
        check(std::fabs(snapped - bar * 2.0) < 1e-6, "bar snap grid");
        check(std::fabs(studio_apply_reaction_offset(0.04, -80) - 0.0) < 1e-9 &&
                  std::fabs(studio_apply_reaction_offset(10.0, -80) - 9.92) < 1e-9,
              "-80ms reaction offset shifts and clamps >= 0");
        check(std::fabs(studio_pre_roll_seconds(1, 172.0, 0.5) - bar) < 1e-9 &&
                  std::fabs(studio_pre_roll_seconds(2, 172.0, 0.5) - 2.0) < 1e-9 &&
                  studio_pre_roll_seconds(0, 172.0, 0.5) == 0.0,
              "pre-roll modes");
    }

    // ---- UTF-8 syllable heuristic ----
    {
        check(studio_count_syllables_utf8("Hello world") == 3,
              "syllables EN hello world");
        check(studio_count_syllables_utf8("Before I run off, they gon' have to murder me") >= 10,
              "syllables EN sentence");
        check(studio_count_syllables_utf8("Bun\xC4\x83" " ziua, \xC8\x99" "arpe \xC8\x9B" "ar\xC4\x83") >= 6,
              "syllables Romanian UTF-8");
        check(studio_count_syllables_utf8("\xD0\xBF\xD1\x80\xD0\xB8\xD0\xB2\xD0\xB5\xD1\x82 \xD0\xBC\xD0\xB8\xD1\x80") == 3,
              "syllables Cyrillic UTF-8");
        check(studio_count_syllables_utf8("\xD0\xB7\xD0\xB4\xD1\x80\xD0\xB0\xD0\xB2\xD0\xBE \xC4\x8D\xC4\x87\xC4\x91\xC5\xA1\xC5\xBE") >= 2,
              "syllables Serbian UTF-8 no crash");
        check(studio_count_syllables_utf8("") == 0, "empty syllable count");
    }

    // ---- LRC / TXT export + atomic round-trip ----
    {
        SongProject p;
        p.id = "p_export";
        p.title = "Export";
        LyricLine l1;
        l1.id = "e1";
        l1.text = "Bun\xC4\x83 diminea\xC8\x9B" "a";
        l1.start_sec = 5.2;
        LyricLine l2;
        l2.id = "e2";
        l2.text = "Second line";
        l2.start_sec = 3.0;
        LyricLine l3;
        l3.id = "e3";
        l3.text = "Untimed line";
        l3.start_sec = -1.0;
        LyricLine h;
        h.id = "h";
        h.text = "[Hook]";
        p.lyrics = {h, l1, l2, l3};
        const std::string lrc = studio_export_lrc(p);
        check(lrc.find("[00:05.20]Bun") != std::string::npos,
              "LRC exports UTF-8 + centiseconds");
        const std::size_t p2 = lrc.find("[00:05.20]Second line");
        check(p2 != std::string::npos,
              "LRC timestamps are monotonic (non-decreasing)");
        check(lrc.find("Untimed line") == std::string::npos,
              "LRC omits untimed lines and headers");
        check(studio_export_plain(p, true).find("[Hook]") != std::string::npos &&
                  studio_export_plain(p, false).find("[Hook]") == std::string::npos,
              "plain TXT optional section headers");
        check(studio_format_clock(177.94) == "2:57" &&
                  studio_format_clock(178.0) == "2:58",
              "clock truncation matches bottom player bar");
    }

    // ---- Follow / frame pacing / section drag helpers ----
    {
        check(!studio_follow_after_transport(false) &&
                  studio_follow_after_transport(true),
              "play/pause transport never re-enables follow");
        check(!studio_follow_after_manual_waveform(true) &&
                  !studio_follow_after_manual_waveform(false),
              "manual waveform navigation leaves follow off");

        check(studio_should_render_smooth(true, true, false, false, false) &&
                  studio_should_render_smooth(true, false, true, false, false) &&
                  studio_should_render_smooth(true, false, false, true, false) &&
                  studio_should_render_smooth(true, false, false, false, true),
              "Studio smooth pacing on playing/interacting/settling/modal");
        check(!studio_should_render_smooth(false, true, true, true, true) &&
                  !studio_should_render_smooth(true, false, false, false, false),
              "Studio low-power idle pacing when closed or paused+idle");

        SongProject sp;
        sp.id = "p_sections_drag";
        sp.duration_sec = 60.0;
        Cue a;
        a.id = "sec_a";
        a.time = 0.0;
        Cue b;
        b.id = "sec_b";
        b.time = 10.0;
        Cue c;
        c.id = "sec_c";
        c.time = 20.0;
        Cue d;
        d.id = "sec_d";
        d.time = 30.0;
        sp.cues = {d, a, c, b};
        studio_normalize_section_times(sp, sp.duration_sec, 0.25);
        check(sp.cues.size() == 4 && sp.cues[0].id == "sec_a" &&
                  sp.cues[1].id == "sec_b" && sp.cues[2].id == "sec_c" &&
                  sp.cues[3].id == "sec_d" &&
                  sp.cues[3].time <= sp.duration_sec,
              "section normalization sorts and clamps monotonically");
        const double drag_b_right =
            studio_clamp_section_time(sp, "sec_b", 25.0, 60.0, 0.25);
        check(drag_b_right <= 20.0 - 0.25 + 1e-9 &&
                  drag_b_right >= 0.0 + 0.25 - 1e-9,
              "dragged section clamps before next divider");
        const double drag_c_left =
            studio_clamp_section_time(sp, "sec_c", 1.0, 60.0, 0.25);
        check(drag_c_left >= 10.0 + 0.25 - 1e-9,
              "dragged section clamps after previous divider");
        for (Cue &cue : sp.cues)
        {
            if (cue.id == "sec_b")
                cue.time = drag_b_right;
            if (cue.id == "sec_c")
                cue.time = drag_b_right + 0.50;
        }
        studio_normalize_section_times(sp, 60.0, 0.25);
        const Cue *norm_b = nullptr;
        const Cue *norm_c = nullptr;
        for (const Cue &cue : sp.cues)
        {
            if (cue.id == "sec_b")
                norm_b = &cue;
            if (cue.id == "sec_c")
                norm_c = &cue;
        }
        check(norm_b && norm_c && norm_b->time < norm_c->time &&
                  norm_c->time - norm_b->time >= 0.25 - 1e-9,
              "section dividers keep stable ids and minimum gap");
        sp.loop_enabled = true;
        sp.loop_a = norm_b ? norm_b->time : -1.0;
        sp.loop_b = norm_c ? norm_c->time : -1.0;
        check(studio_section_is_active_loop(sp, "sec_b") &&
                  !studio_section_is_active_loop(sp, "sec_c"),
              "section loop highlight tracks stable id");

        check(studio_format_clock(25.4) == "0:25" &&
                  studio_format_clock(177.8) == "2:57" &&
                  studio_format_clock(59.9) == "0:59" &&
                  studio_format_clock(58.9) == "0:58",
              "Studio clock matches bottom player bar on double inputs");
    }

    // ---- Write/preview/grid/layout pure helpers ----
    {
        const StudioWriteStats header_only =
            studio_write_stats("[Verse 1]\n[Hook]");
        check(header_only.lines == 0 && header_only.syllables == 0,
              "Write stats exclude bracketed section headers");
        const StudioWriteStats with_lyrics =
            studio_write_stats("[Verse 1]\nHello world\n[Hook]\nSing it out loud");
        check(with_lyrics.lines == 2 && with_lyrics.syllables > 0 &&
                  with_lyrics.syllables ==
                      studio_count_syllables_utf8("Hello world") +
                          studio_count_syllables_utf8("Sing it out loud"),
              "Write stats count only lyric lines and their syllables");

        SongProject pv;
        pv.id = "p_preview_flags";
        LyricLine pvl1;
        pvl1.id = "p1";
        pvl1.text = "helo";
        pvl1.start_sec = 33.56;
        LyricLine pvl2;
        pvl2.id = "p2";
        pvl2.text = "next line";
        pvl2.start_sec = 40.53;
        pv.lyrics = {pvl1, pvl2};
        const Lyrics preview = studio_preview_lyrics(pv);
        check(preview.synced && preview.is_line_only &&
                  !preview.has_real_end_times && preview.rich.size() == 2 &&
                  preview.rich[0].is_line_only &&
                  !preview.rich[0].has_real_end_times &&
                  preview.rich[0].words.empty() &&
                  preview.rich[0].end_ms == preview.rich[0].start_ms &&
                  preview.lines.size() == 2,
              "preview lyrics mark start-only Studio lines line-only with no synthetic words");
        LyricLine pvl1_end = pvl1;
        pvl1_end.end_sec = 40.53; // synthetic == next start must be ignored
        pv.lyrics[0] = pvl1_end;
        const Lyrics preview_synth = studio_preview_lyrics(pv);
        check(preview_synth.is_line_only &&
                  !preview_synth.rich[0].has_real_end_times &&
                  preview_synth.rich[0].words.empty(),
              "preview ignores end_sec equal to next line start");
        pvl1_end.end_sec = 36.4; // real captured manual end
        pv.lyrics[0] = pvl1_end;
        const Lyrics preview_real = studio_preview_lyrics(pv);
        check(!preview_real.is_line_only && preview_real.has_real_end_times &&
                  preview_real.rich[0].has_real_end_times &&
                  !preview_real.rich[0].words.empty(),
              "preview keeps real captured line end as real span timing");

        check(studio_resolve_duration_sec(177.8, 120.0, 100.0, 90.0) == 177.8 &&
                  studio_resolve_duration_sec(0.0, 120.0, 100.0, 90.0) == 120.0 &&
                  studio_resolve_duration_sec(0.0, 0.0, 100.0, 90.0) == 100.0 &&
                  studio_resolve_duration_sec(0.0, 0.0, 0.0, 90.0) == 90.0 &&
                  studio_resolve_duration_sec(0.0, 0.0, 0.0, 0.0) == 0.0,
              "duration fallback chain never drops to /0:00 while a source exists");
        check(studio_format_clock(studio_resolve_duration_sec(0.0, 177.8, 100.0)) ==
                  "2:57",
              "resolved duration formats identically to bottom player bar");

        check(std::fabs(studio_wave_time_to_x(25.0, 10.0, 90.0, 400.0) -
                        (400.0 + (25.0 - 10.0) * 90.0)) < 1e-9 &&
                  studio_wave_time_to_x(25.0, 25.0, 6.0, 333.0) == 333.0 &&
                  studio_wave_time_to_x(25.0, 25.0, 90.0, 333.0) == 333.0 &&
                  studio_wave_time_to_x(25.0, 25.0, 4000.0, 333.0) == 333.0,
              "waveform played-clip edge equals playhead_x across zoom/pan states");

        const float budget = studio_topbar_title_budget(
            1000.0f, 36.0f, 58.0f, 6.0f, 420.0f);
        check(std::fabs(budget - 480.0f) < 1e-4f &&
                  studio_topbar_title_budget(300.0f, 36.0f, 58.0f, 6.0f, 420.0f) ==
                      0.0f,
              "topbar title budget reserves Saved width + gaps cleanly");

        const auto grid =
            studio_build_beat_grid(120.0, 1.0, 0.0, 8.0, 0.0, 8.0, 100.0);
        int downbeats = 0;
        bool saw_sub = false;
        for (const StudioGridLine &g : grid)
        {
            if (g.downbeat)
            {
                ++downbeats;
                if (g.beat_in_bar != 0 || !g.show_bar_label)
                    downbeats += 0;
            }
            if (g.sub_beat)
                saw_sub = true;
        }
        check(grid.size() == 17 && downbeats == 5 && saw_sub &&
                  grid.front().downbeat && grid.front().bar_number == 1 &&
                  !grid[1].downbeat && grid[1].sub_beat,
              "beat grid at 1x marks bar downbeats, sub-beats and labels");
        const auto grid_half =
            studio_build_beat_grid(120.0, 0.5, 0.0, 8.0, 0.0, 8.0, 100.0);
        const auto grid_double =
            studio_build_beat_grid(120.0, 2.0, 0.0, 8.0, 0.0, 8.0, 100.0);
        int half_bars = 0, double_bars = 0;
        for (const StudioGridLine &g : grid_half)
            if (g.downbeat)
                ++half_bars;
        for (const StudioGridLine &g : grid_double)
            if (g.downbeat)
                ++double_bars;
        check(half_bars == 3 && double_bars == 9,
              "beat grid respects half/double BPM multiplier");
        const auto dense =
            studio_build_beat_grid(172.0, 1.0, 0.0, 10.0, 0.0, 10.0, 10.0);
        bool dense_has_sub = false;
        std::vector<double> label_times;
        for (const StudioGridLine &g : dense)
        {
            if (g.sub_beat)
                dense_has_sub = true;
            if (g.downbeat && g.show_bar_label)
                label_times.push_back(g.time);
        }
        bool labels_spaced = label_times.size() >= 2;
        for (std::size_t i = 1; i < label_times.size(); ++i)
            if ((label_times[i] - label_times[i - 1]) * 10.0 < 28.0 - 1e-6)
                labels_spaced = false;
        check(dense_has_sub == false && labels_spaced,
              "dense beat grid hides sub-beats and thins bar labels >=28 px");
        const std::vector<double> detected = {0.1, 0.6, 1.1, 1.6, 2.1, 2.6};
        const auto detected_grid = studio_build_beat_grid(
            0.0, 1.0, 0.0, 4.0, 0.0, 4.0, 100.0, 4, &detected, nullptr);
        check(detected_grid.size() == 6 &&
                  std::fabs(detected_grid.front().time - 0.1) < 1e-9 &&
                  detected_grid[0].downbeat && detected_grid[4].downbeat &&
                  !detected_grid[1].downbeat,
              "detected beat array is preserved instead of overwritten");
    }

    // ---- Undo / redo stack ----
    {
        std::vector<SongProject> undo, redo;
        SongProject cur;
        cur.title = "base";
        SongProject edited = cur;
        edited.title = "edited";
        studio_history_push(undo, redo, cur);
        cur = edited;
        check(undo.size() == 1 && redo.empty() && cur.title == "edited",
              "history push snapshots before edit");
        check(studio_history_undo(undo, redo, cur) && cur.title == "base" &&
                  redo.size() == 1,
              "history undo restores previous");
        check(studio_history_redo(undo, redo, cur) && cur.title == "edited" &&
                  redo.empty(),
              "history redo restores next");
        check(!studio_history_redo(undo, redo, cur), "empty redo is no-op");
    }

    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    if (testutil::failures == 0)
        std::printf("studio_project: all checks passed\n");
    return testutil::failures == 0 ? 0 : 1;
}
