#include "playback/automix.h"

#include "align/align_audio.h"
#include "align/align_cache.h"
#include "align/align_fft.h"
#include "align/align_onnx.h"
#include "align/align_profile.h"
#include "json_value.h"
#include "paths.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstring>
#include <chrono>
#include <cstdlib>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>


#include "playback/automix_internal.h"
#include "atomic_file.h"

namespace automix
{
using detail::clampd;
using detail::read_all;
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kSampleRate = 16000;
constexpr double kHighBeatConfidence = 0.45;

std::string json_escape(const std::string &s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s)
    {
        switch (c)
        {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20)
            {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            }
            else
                out.push_back((char)c);
        }
    }
    return out;
}


void append_double_array(std::string &out, const std::vector<double> &v)
{
    out += "[";
    for (size_t i = 0; i < v.size(); ++i)
    {
        if (i)
            out += ",";
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.5f", v[i]);
        out += buf;
    }
    out += "]";
}

void append_float_array(std::string &out, const std::vector<float> &v)
{
    out += "[";
    for (size_t i = 0; i < v.size(); ++i)
    {
        if (i)
            out += ",";
        char buf[48];
        std::snprintf(buf, sizeof(buf), "%.4f", (double)v[i]);
        out += buf;
    }
    out += "]";
}

void read_double_array(const jsonv::Value &root, const char *key,
                       std::vector<double> &out)
{
    out.clear();
    const jsonv::Value &v = root.get(key);
    if (!v.is_array())
        return;
    for (const jsonv::Value &it : v.items())
        out.push_back(it.as_double(0.0));
}

void read_float_array(const jsonv::Value &root, const char *key,
                      std::vector<float> &out)
{
    out.clear();
    const jsonv::Value &v = root.get(key);
    if (!v.is_array())
        return;
    for (const jsonv::Value &it : v.items())
        out.push_back((float)it.as_double(0.0));
}


} // namespace

const char *mode_name(TransitionMode mode)
{
    switch (mode)
    {
    case TransitionMode::Gapless: return "Gapless";
    case TransitionMode::SimpleCrossfade: return "crossfade";
    case TransitionMode::TrimCrossfade: return "SmartTrimFade";
    case TransitionMode::BeatMatch: return "BeatMatchPhrase";
    case TransitionMode::SmoothFilterFade: return "SmoothFilterFade";
    }
    return "crossfade";
}

std::string mix_cache_dir()
{
    if (const char *env = std::getenv("CROSSFADE_MIX_CACHE_DIR"))
        if (*env)
            return env;
    return p100_config_path("mix_cache");
}

std::string default_beat_model_path()
{
    if (const char *env = std::getenv("CROSSFADE_BEAT_MODEL"))
        if (*env && std::filesystem::is_regular_file(env))
            return env;
    const std::string p = align::default_models_dir() + "/beat_this.onnx";
    std::error_code ec;
    return std::filesystem::is_regular_file(p, ec) ? p : std::string();
}

std::string beat_model_id_for(const std::string &beat_model)
{
    if (beat_model.empty())
        return "builtin-dsp";
    std::error_code ec;
    if (!std::filesystem::is_regular_file(beat_model, ec))
        return "builtin-dsp";
    return align::model_id(beat_model);
}

std::string mix_cache_key(const std::string &audio_fp, int schema_version,
                          const std::string &beat_model_id)
{
    return align::hash_hex("mix-v" + std::to_string(schema_version) + "|" + audio_fp +
                           "|" + beat_model_id);
}

std::string mix_cache_path(const std::string &audio_fp, const std::string &beat_model_id)
{
    return mix_cache_dir() + "/" +
           mix_cache_key(audio_fp, kSchemaVersion, beat_model_id) + ".json";
}

bool save_mix_analysis_json(const std::string &path, const MixAnalysis &a,
                            std::string &error)
{
    if (path.empty())
    {
        error = "Missing mix analysis output path";
        return false;
    }
    std::error_code ec;
    const auto parent = std::filesystem::path(path).parent_path();
    if (!parent.empty())
        std::filesystem::create_directories(parent, ec);
    std::string json;
    json.reserve(8192);
    json += "{\"schema_version\":" + std::to_string(a.schema_version);
    json += ",\"analyzer_schema_version\":" + std::to_string(a.analyzer_schema_version);
    json += ",\"audio_fingerprint\":\"" + json_escape(a.audio_fingerprint) + "\"";
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.5f", a.duration_sec);
    json += ",\"duration_sec\":" + std::string(buf);
    std::snprintf(buf, sizeof(buf), "%.5f", a.bpm);
    json += ",\"bpm\":" + std::string(buf);
    std::snprintf(buf, sizeof(buf), "%.5f", a.bpm_confidence);
    json += ",\"bpm_confidence\":" + std::string(buf);
    json += ",\"beat_times\":";
    append_double_array(json, a.beat_times);
    json += ",\"downbeat_times\":";
    append_double_array(json, a.downbeat_times);
    json += ",\"key\":\"" + json_escape(a.key) + "\"";
    json += ",\"camelot\":\"" + json_escape(a.camelot) + "\"";
    json += ",\"key_source\":\"" + json_escape(a.key_source) + "\"";
    json += ",\"beat_source\":\"" + json_escape(a.beat_source) + "\"";
    std::snprintf(buf, sizeof(buf), "%.4f", a.trim_start_sec);
    json += ",\"trim_start_sec\":" + std::string(buf);
    std::snprintf(buf, sizeof(buf), "%.4f", a.trim_end_sec);
    json += ",\"trim_end_sec\":" + std::string(buf);
    json += ",\"energy_curve\":";
    append_float_array(json, a.energy_curve);
    json += ",\"vocal_density\":";
    append_float_array(json, a.vocal_density);
    std::snprintf(buf, sizeof(buf), "%.4f", a.first_vocal_sec);
    json += ",\"first_vocal_sec\":" + std::string(buf);
    std::snprintf(buf, sizeof(buf), "%.4f", a.last_vocal_sec);
    json += ",\"last_vocal_sec\":" + std::string(buf);
    json += ",\"sections\":[";
    for (size_t i = 0; i < a.sections.size(); ++i)
    {
        if (i)
            json += ",";
        const MixSection &sec = a.sections[i];
        char sbuf[192];
        std::snprintf(sbuf, sizeof(sbuf),
                      "{\"start_sec\":%.4f,\"end_sec\":%.4f,\"energy\":%.4f,"
                      "\"novelty\":%.4f,\"label_hint\":\"%s\"}",
                      sec.start_sec, sec.end_sec, (double)sec.energy,
                      (double)sec.novelty, json_escape(sec.label_hint).c_str());
        json += sbuf;
    }
    json += "]";
    std::snprintf(buf, sizeof(buf), "%.4f", a.mix_out_sec);
    json += ",\"mix_out_sec\":" + std::string(buf);
    std::snprintf(buf, sizeof(buf), "%.4f", a.mix_in_sec);
    json += ",\"mix_in_sec\":" + std::string(buf);
    json += "}";
    if (!atomic_file::replace_text(path, json))
    {
        error = "Could not write mix analysis: " + path;
        return false;
    }
    return true;
}

bool parse_mix_analysis_json(const std::string &json, MixAnalysis &out,
                             std::string &error)
{
    out = MixAnalysis{};
    jsonv::Value root;
    std::string perr;
    if (!jsonv::Value::parse(json, root, perr) || !root.is_object())
    {
        error = "Invalid mix analysis JSON: " + perr;
        return false;
    }
    out.schema_version = (int)root.get("schema_version").as_int(0);
    out.analyzer_schema_version =
        root.get("analyzer_schema_version").is_number()
            ? (int)root.get("analyzer_schema_version").as_int(0)
            : out.schema_version;
    out.audio_fingerprint = root.str("audio_fingerprint");
    out.duration_sec = root.get("duration_sec").as_double(0.0);
    out.bpm = root.get("bpm").as_double(0.0);
    out.bpm_confidence = root.get("bpm_confidence").as_double(0.0);
    read_double_array(root, "beat_times", out.beat_times);
    read_double_array(root, "downbeat_times", out.downbeat_times);
    out.key = root.str("key");
    out.camelot = root.str("camelot");
    out.key_source = root.str("key_source");
    out.beat_source = root.str("beat_source");
    out.trim_start_sec = root.get("trim_start_sec").as_double(0.0);
    out.trim_end_sec = root.get("trim_end_sec").as_double(out.duration_sec);
    read_float_array(root, "energy_curve", out.energy_curve);
    read_float_array(root, "vocal_density", out.vocal_density);
    out.first_vocal_sec = root.get("first_vocal_sec").as_double(-1.0);
    out.last_vocal_sec = root.get("last_vocal_sec").as_double(-1.0);
    out.sections.clear();
    const jsonv::Value &sections = root.get("sections");
    if (sections.is_array())
    {
        for (const jsonv::Value &sv : sections.items())
        {
            if (!sv.is_object())
                continue;
            MixSection sec;
            sec.start_sec = sv.get("start_sec").as_double(0.0);
            sec.end_sec = sv.get("end_sec").as_double(sec.start_sec);
            sec.energy = (float)sv.get("energy").as_double(0.0);
            sec.novelty = (float)sv.get("novelty").as_double(0.0);
            sec.label_hint = sv.str("label_hint");
            if (sec.end_sec > sec.start_sec)
                out.sections.push_back(std::move(sec));
        }
    }
    out.mix_out_sec = root.get("mix_out_sec").as_double(0.0);
    out.mix_in_sec = root.get("mix_in_sec").as_double(0.0);
    if (out.schema_version <= 0 || !std::isfinite(out.duration_sec) ||
        out.duration_sec <= 0.0 || !std::isfinite(out.bpm) ||
        !std::isfinite(out.bpm_confidence) || !std::isfinite(out.mix_out_sec) ||
        !std::isfinite(out.mix_in_sec) || !std::isfinite(out.trim_start_sec) ||
        !std::isfinite(out.trim_end_sec))
    {
        error = "Mix analysis JSON is missing required or finite fields";
        return false;
    }
    return true;
}

bool load_cached_mix_analysis(const std::string &audio_path,
                              const std::string &beat_model_path, MixAnalysis &out)
{
    if (audio_path.empty())
        return false;
    const std::string fp = align::audio_fingerprint(audio_path);
    const std::string path =
        mix_cache_path(fp, beat_model_id_for(beat_model_path));
    const std::string text = read_all(path);
    if (text.empty())
        return false;
    std::string err;
    if (!parse_mix_analysis_json(text, out, err))
        return false;
    if (out.schema_version != kSchemaVersion ||
        out.analyzer_schema_version != kAnalyzerSchemaVersion ||
        out.audio_fingerprint != fp)
        return false;
    return true;
}

bool mix_cache_contains(const std::string &audio_path,
                        const std::string &beat_model_path)
{
    if (audio_path.empty())
        return false;
    const std::string fp = align::audio_fingerprint(audio_path);
    const std::string path = mix_cache_path(fp, beat_model_id_for(beat_model_path));
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
        return false;
    MixAnalysis cached;
    std::string parse_error;
    return parse_mix_analysis_json(read_all(path), cached, parse_error) &&
           cached.schema_version == kSchemaVersion &&
           cached.analyzer_schema_version == kAnalyzerSchemaVersion &&
           cached.audio_fingerprint == fp && cached.duration_sec > 0.0;
}

CacheStats mix_cache_stats()
{
    CacheStats st;
    std::error_code ec;
    const auto dir = std::filesystem::path(mix_cache_dir());
    if (!std::filesystem::is_directory(dir, ec))
        return st;
    for (const auto &it : std::filesystem::directory_iterator(dir, ec))
    {
        if (ec)
            break;
        if (!it.is_regular_file(ec) || it.path().extension() != ".json")
            continue;
        const std::string name = it.path().filename().string();
        if (name == "negative_cache.json")
            continue;
        ++st.count;
        st.bytes += (uint64_t)it.file_size(ec);
    }
    return st;
}

void clear_mix_cache()
{
    std::error_code ec;
    std::filesystem::remove_all(mix_cache_dir(), ec);
}


// ---------------------------------------------------------------------------
// Transition planner (pure)
// ---------------------------------------------------------------------------
TempoMatch choose_tempo_ratio(double out_bpm, double in_bpm, int max_shift_pct)
{
    TempoMatch m;
    if (out_bpm <= 0.0 || in_bpm <= 0.0)
        return m;
    struct Cand
    {
        double out_ref;
        int mult;
    };
    const Cand cands[3] = {{out_bpm, 1}, {out_bpm * 2.0, 2}, {out_bpm * 0.5, 0}};
    double best_dist = 1e9;
    for (const Cand &c : cands)
    {
        const double ratio = c.out_ref / in_bpm;
        const double dist = std::fabs(ratio - 1.0);
        if (dist < best_dist)
        {
            best_dist = dist;
            m.ratio = ratio;
            m.out_multiple = c.mult;
        }
    }
    m.within_threshold =
        std::fabs(m.ratio - 1.0) <= (double)std::max(0, max_shift_pct) / 100.0 + 1e-9;
    return m;
}

double camelot_compatibility(const std::string &a, const std::string &b)
{
    auto parse = [](const std::string &s, int &num, char &letter) -> bool {
        if (s.size() < 2)
            return false;
        letter = (char)std::toupper((unsigned char)s.back());
        if (letter != 'A' && letter != 'B')
            return false;
        int v = 0;
        for (size_t i = 0; i + 1 < s.size(); ++i)
        {
            if (!std::isdigit((unsigned char)s[i]))
                return false;
            v = v * 10 + (s[i] - '0');
        }
        if (v < 1 || v > 12)
            return false;
        num = v;
        return true;
    };
    int na = 0, nb = 0;
    char la = 0, lb = 0;
    if (!parse(a, na, la) || !parse(b, nb, lb))
        return 0.4;
    if (na == nb && la == lb)
        return 1.0;
    if (na == nb)
        return 0.85; // relative major/minor
    int diff = std::abs(na - nb);
    diff = std::min(diff, 12 - diff);
    if (diff == 1)
        return 0.78;
    if (diff == 2)
        return 0.55;
    return 0.20;
}

double speed_at_progress(double target_ratio, double user_speed, double progress,
                         double ramp_start)
{
    const double p = clampd(progress, 0.0, 1.0);
    ramp_start = clampd(ramp_start, 0.0, 0.95);
    const double start = user_speed * target_ratio;
    if (p <= ramp_start)
        return start;
    if (p >= 1.0)
        return user_speed;
    const double u = (p - ramp_start) / (1.0 - ramp_start);
    const double e = u * u * (3.0 - 2.0 * u);
    return start + (user_speed - start) * e;
}

RuntimeMixState runtime_state_at(const TransitionPlan &plan, double progress,
                                 double user_speed)
{
    RuntimeMixState st;
    const double p = clampd(progress, 0.0, 1.0);
    st.incoming_speed = speed_at_progress(plan.target_speed_ratio, user_speed, p);
    if (plan.use_bass_swap)
    {
        const double out_cut = clampd((p - 0.35) / 0.15, 0.0, 1.0);
        const double in_open = clampd((p - 0.50) / 0.15, 0.0, 1.0);
        st.outgoing_low_db = -12.0 * out_cut;
        st.incoming_low_db = -12.0 * (1.0 - in_open);
        st.bass_swap = true;
    }
    if (plan.use_vocal_dip)
    {
        // Duck the outgoing deck in a smooth bell around the middle of the
        // blend so its vocal tail doesn't collide with the incoming vocal.
        const double x = clampd((p - 0.5) / 0.38, -1.0, 1.0);
        const double bell = 0.5 + 0.5 * std::cos(x * kPi);
        st.outgoing_gain = 1.0 - 0.32 * bell; // ~ -3.4 dB at the midpoint
        st.vocal_dip = true;
    }
    st.warm_filter = plan.use_warm_filter;
    return st;
}

RuntimeMixState reset_runtime_state(double user_speed)
{
    RuntimeMixState st;
    st.incoming_speed = user_speed;
    st.outgoing_low_db = 0.0;
    st.incoming_low_db = 0.0;
    st.outgoing_gain = 1.0;
    st.incoming_gain = 1.0;
    st.bass_swap = false;
    st.vocal_dip = false;
    st.warm_filter = false;
    return st;
}

namespace
{
TransitionPlan make_gapless(double out_dur, const char *reason)
{
    TransitionPlan p;
    p.mode = TransitionMode::Gapless;
    p.out_start_sec = std::max(0.0, out_dur);
    p.in_start_sec = 0.0;
    p.duration_sec = 0.0;
    p.target_speed_ratio = 1.0;
    p.bar_count = 0;
    p.use_bass_swap = false;
    p.compatibility_score = 0.0;
    p.reason = reason;
    return p;
}

std::mutex g_last_decision_mutex;
std::string g_last_decision_line;
std::deque<std::string> g_log_ring;

void append_line_locked(const std::string &line)
{
    if (line.empty())
        return;
    g_log_ring.push_back(line);
    while (g_log_ring.size() > 60)
        g_log_ring.pop_front();
}

TransitionPlan make_simple(const PlannerInput &in, const char *reason)
{
    double out_dur = in.out_duration_sec;
    if ((!std::isfinite(out_dur) || out_dur <= 0.0) && in.out &&
        std::isfinite(in.out->duration_sec))
        out_dur = in.out->duration_sec;
    if (!std::isfinite(out_dur) || out_dur < 0.0)
        out_dur = 0.0;
    // Smart AutoMix never silently hard-cuts on missing/pending/stale/error
    // analysis: if the plain crossfade is disabled or 0 s, use a 4 s fallback.
    double dur = in.fallback_crossfade_sec > 0.05
                     ? in.fallback_crossfade_sec
                     : kFallbackCrossfadeSec;
    if (out_dur > 0.0)
        dur = std::min(dur, out_dur * 0.5);
    if (dur <= 0.05)
        dur = kFallbackCrossfadeSec;
    TransitionPlan p;
    p.mode = TransitionMode::SimpleCrossfade;
    p.duration_sec = dur;
    p.out_start_sec = std::max(0.0, out_dur - dur);
    p.in_start_sec = 0.0;
    p.target_speed_ratio = 1.0;
    p.compatibility_score = 0.0;
    p.reason = reason;
    return p;
}

TransitionPlan make_trim(const PlannerInput &in, const char *reason)
{
    const MixAnalysis *o = in.out;
    const MixAnalysis *i = in.in;
    double out_dur = in.out_duration_sec > 0.0 && std::isfinite(in.out_duration_sec)
                         ? in.out_duration_sec
                         : (o && std::isfinite(o->duration_sec) ? o->duration_sec : 0.0);
    double in_dur = in.in_duration_sec > 0.0 && std::isfinite(in.in_duration_sec)
                        ? in.in_duration_sec
                        : (i && std::isfinite(i->duration_sec) ? i->duration_sec : 0.0);
    if (!o || !i || !std::isfinite(out_dur) || !std::isfinite(in_dur) ||
        out_dur <= 0.0 || in_dur <= 0.0)
        return make_simple(in, reason);
    const double o_trim_end =
        std::isfinite(o->trim_end_sec) && o->trim_end_sec > 0.0 ? o->trim_end_sec
                                                                 : out_dur;
    const double i_trim_start =
        std::isfinite(i->trim_start_sec) && i->trim_start_sec > 0.0
            ? i->trim_start_sec
            : 0.0;
    const double out_trim = in.trim_silence
                                ? clampd(o_trim_end, 0.0, out_dur)
                                : out_dur;
    const double in_trim = in.trim_silence
                               ? clampd(i_trim_start, 0.0, std::max(0.0, in_dur - 0.2))
                               : 0.0;
    double dur = 2.4;
    if (in.transition_length == 1)
        dur = 1.5;
    else if (in.transition_length == 2)
        dur = 2.2;
    else if (in.transition_length == 3)
        dur = 3.0;
    if (out_dur > 0.0)
        dur = std::min(dur, out_dur * 0.5);
    dur = clampd(dur, 1.5, 3.0);
    if (out_dur <= dur)
        return make_simple(in, reason);
    TransitionPlan p;
    p.mode = TransitionMode::TrimCrossfade;
    p.duration_sec = dur;
    p.out_start_sec = std::max(0.0, std::min(out_trim, out_dur - dur));
    p.out_start_sec = std::max(0.0, out_dur - dur < p.out_start_sec
                                        ? out_dur - dur
                                        : p.out_start_sec);
    p.in_start_sec = in_trim;
    p.target_speed_ratio = 1.0;
    p.bar_count = 0;
    p.use_bass_swap = false;
    p.compatibility_score = 0.0;
    p.reason = reason;
    return p;
}

double snap_to_incoming_grid(const MixAnalysis &in, double t, double limit)
{
    if (!std::isfinite(t))
        t = 0.0;
    if (!std::isfinite(limit) || limit < 0.0)
        limit = 0.0;
    double best = clampd(t, 0.0, std::max(0.0, limit - 0.05));
    double best_d = 1e9;
    const auto &grid = !in.downbeat_times.empty() ? in.downbeat_times : in.beat_times;
    for (double b : grid)
    {
        if (b < 0.0 || b >= limit - 0.05)
            continue;
        const double d = std::fabs(b - t);
        if (d < best_d)
        {
            best_d = d;
            best = b;
        }
    }
    if (best_d > 1e8)
        return clampd(t, 0.0, std::max(0.0, limit - 0.05));
    return clampd(best, 0.0, std::max(0.0, limit - 0.05));
}
} // namespace

namespace
{
double snap_hook_grid(const MixAnalysis &a, double target)
{
    const auto &grid = !a.downbeat_times.empty() ? a.downbeat_times : a.beat_times;
    double best = target;
    double best_d = 0.85;
    for (double g : grid)
    {
        if (!std::isfinite(g) || g < 0.0 || g > a.duration_sec)
            continue;
        // Prefer a musical boundary at or just before the event so the vocal
        // or drop still lands after the incoming track reaches full level.
        if (g > target + 0.30)
            continue;
        const double d = std::fabs(g - target);
        if (d < best_d)
        {
            best_d = d;
            best = g;
        }
    }
    return best;
}
} // namespace

HookTarget find_hook_target(const MixAnalysis &a)
{
    HookTarget out;
    const double dur = a.duration_sec;
    if (!std::isfinite(dur) || dur <= 0.0)
        return out;
    constexpr double kMinSkipSec = 3.0;
    // Never jump to something in the tail of the track: leave at least 35%
    // (and never less than 30 s) and only target the first half of the song.
    const double min_remaining = std::max(30.0, dur * 0.35);
    const double max_target = std::min(dur * 0.5, dur - min_remaining);
    auto valid = [&](double t) {
        return std::isfinite(t) && t >= kMinSkipSec && t <= max_target;
    };

    // Vocals right at the start mean there is no intro to skip; don't jump
    // ahead to a later chorus/drop and cut the first verse.
    if (a.first_vocal_sec >= 0.0 && a.first_vocal_sec < kMinSkipSec)
        return out;

    double earliest = 1e9;
    bool is_vocal = false;
    std::string why;
    if (valid(a.first_vocal_sec))
    {
        earliest = a.first_vocal_sec;
        is_vocal = true;
        why = "first vocal";
    }

    if (!a.energy_curve.empty())
    {
        const int n = (int)a.energy_curve.size();
        float peak = 0.0f;
        for (float v : a.energy_curve)
            peak = std::max(peak, v);
        if (peak > 0.08f)
        {
            const int first_bin = std::max(1, (int)std::ceil(kMinSkipSec / 0.5));
            for (int i = first_bin; i + 1 < n; ++i)
            {
                const double t = (double)i * 0.5;
                if (!valid(t) || t >= earliest)
                    break;
                const int b0 = std::max(0, i - 4);
                double before = 0.0;
                int before_n = 0;
                for (int k = b0; k < i; ++k)
                {
                    before += (double)a.energy_curve[(size_t)k];
                    ++before_n;
                }
                if (before_n > 0)
                    before /= (double)before_n;
                const int a1 = std::min(n, i + 4);
                double after = 0.0;
                float after_peak = 0.0f;
                int after_n = 0;
                for (int k = i; k < a1; ++k)
                {
                    after += (double)a.energy_curve[(size_t)k];
                    after_peak = std::max(after_peak, a.energy_curve[(size_t)k]);
                    ++after_n;
                }
                if (after_n > 0)
                    after /= (double)after_n;
                const bool drop =
                    after_peak >= peak * 0.78f &&
                    after >= peak * 0.58 &&
                    before <= peak * 0.55 &&
                    after >= before * 1.55 + 0.06;
                if (drop)
                {
                    // The look-ahead window can straddle the drop by a bin.
                    // Pin the target to the first bin that actually crosses
                    // into the new high-energy level.
                    const double jump_level =
                        std::max(peak * 0.55, before * 1.45);
                    int first_high = i;
                    for (int k = i; k < a1; ++k)
                    {
                        if ((double)a.energy_curve[(size_t)k] >= jump_level)
                        {
                            first_high = k;
                            break;
                        }
                    }
                    earliest = (double)first_high * 0.5;
                    is_vocal = false;
                    why = "first energy drop";
                    break;
                }
            }
        }
    }

    if (earliest >= 1e8)
        return out;
    const double snapped = snap_hook_grid(a, earliest);
    out.found = true;
    out.vocal = is_vocal;
    out.target_sec = snapped;
    out.reason = why;
    return out;
}

HookFadePlan plan_hook_fade(const MixAnalysis &analysis, double crossfade_sec,
                            int overlap_mode, double lead_in_sec)
{
    HookFadePlan out;
    if (!std::isfinite(crossfade_sec) || crossfade_sec <= 0.05)
        return out;
    const HookTarget target = find_hook_target(analysis);
    if (!target.found)
        return out;
    double window = crossfade_sec;
    if (overlap_mode == 1)
    {
        const double lead = std::isfinite(lead_in_sec) ? lead_in_sec : 4.0;
        window = std::min(crossfade_sec, std::max(0.5, lead));
    }
    const double fade = std::min(window, target.target_sec);
    if (fade <= 0.05)
        return out;
    out.active = true;
    out.vocal = target.vocal;
    out.target_sec = target.target_sec;
    out.fade_sec = fade;
    out.in_start_sec = std::max(0.0, target.target_sec - fade);
    out.reason = target.reason +
                 (overlap_mode == 1 ? " / short lead-in" : " / full crossfade");
    return out;
}

double average_energy_curve(const MixAnalysis *a)
{
    if (!a || a->energy_curve.empty())
        return 0.5;
    double sum = 0.0;
    int count = 0;
    for (float v : a->energy_curve)
    {
        if (std::isfinite((double)v))
        {
            sum += (double)v;
            ++count;
        }
    }
    return count > 0 ? sum / (double)count : 0.5;
}

double first_vocal_of(const MixAnalysis &a)
{
    if (a.first_vocal_sec >= 0.0)
        return a.first_vocal_sec;
    if (!a.vocal_density.empty())
    {
        for (size_t i = 0; i < a.vocal_density.size(); ++i)
            if (a.vocal_density[i] >= 0.12f)
                return (double)i;
    }
    return -1.0;
}

double last_vocal_of(const MixAnalysis &a)
{
    if (a.last_vocal_sec >= 0.0)
        return a.last_vocal_sec;
    if (!a.vocal_density.empty())
    {
        for (size_t i = a.vocal_density.size(); i-- > 0;)
            if (a.vocal_density[i] >= 0.12f)
                return (double)i + 1.0;
    }
    return -1.0;
}

double vocal_clash_score_at(const MixAnalysis &o, const MixAnalysis &i,
                            double out_start, double in_start, double dur)
{
    if (!std::isfinite(dur) || !std::isfinite(out_start) ||
        !std::isfinite(in_start) || dur <= 0.0)
        return 0.0;
    const double out_end = last_vocal_of(o);
    const double in_begin = first_vocal_of(i);
    if (out_end < 0.0 || in_begin < 0.0)
        return 0.0;
    // Active vocal intervals relative to the transition start.
    const double out_active_end = std::min(dur, out_end - out_start);
    if (out_active_end <= 0.0)
        return 0.0;
    const double in_active_start = std::max(0.0, in_begin - in_start);
    if (in_active_start >= out_active_end)
        return 0.0;
    const double overlap = std::min(out_active_end, dur) - in_active_start;
    return clampd(overlap / dur, 0.0, 1.0);
}

TransitionPlan plan_transition(const PlannerInput &in)
{
    double out_dur = in.out_duration_sec;
    double in_dur = in.in_duration_sec;
    if ((!std::isfinite(out_dur) || out_dur <= 0.0) && in.out)
        out_dur = in.out->duration_sec;
    if ((!std::isfinite(in_dur) || in_dur <= 0.0) && in.in)
        in_dur = in.in->duration_sec;
    if (!std::isfinite(out_dur) || out_dur < 0.0)
        out_dur = 0.0;
    if (!std::isfinite(in_dur) || in_dur < 0.0)
        in_dur = 0.0;

    if (in.respect_album_order && in.same_album_consecutive)
        return make_gapless(out_dur, "same-album consecutive track");
    if (in.exclusive_audio)
        return make_gapless(out_dur, "exclusive audio output");
    if (in.podcast || in.long_mix)
        return make_simple(in, "podcast/spoken/long mix fallback");
    if (in.low_power)
        return make_simple(in, "low power: AutoMix disabled");
    if (!in.out || !in.in)
        return make_simple(in, "missing mix analysis");
    const MixAnalysis &o = *in.out;
    const MixAnalysis &i = *in.in;
    if (!std::isfinite(o.duration_sec) || !std::isfinite(i.duration_sec) ||
        o.duration_sec <= 0.0 || i.duration_sec <= 0.0)
        return make_simple(in, "invalid mix analysis");

    if (!std::isfinite(o.bpm) || !std::isfinite(i.bpm) || o.bpm <= 0.0 ||
        i.bpm <= 0.0)
        return make_simple(in, "missing BPM analysis");
    if (!std::isfinite(o.bpm_confidence) || !std::isfinite(i.bpm_confidence))
        return make_simple(in, "invalid beat confidence");
    if (o.bpm_confidence < kHighBeatConfidence ||
        i.bpm_confidence < kHighBeatConfidence)
        return make_simple(in, "low beat confidence: plain crossfade");

    const double o_mix_out =
        std::isfinite(o.mix_out_sec) && o.mix_out_sec > 0.0 ? o.mix_out_sec : 0.0;
    const double o_energy = average_energy_curve(&o);
    const double i_energy = average_energy_curve(&i);

    if (in.fullscreen_video || std::fabs(in.playback_speed - 1.0) > 1e-4)
        return make_trim(in, "video/custom speed: smart trim fade");

    const double key_score = camelot_compatibility(o.camelot, i.camelot);
    const TempoMatch match = choose_tempo_ratio(o.bpm, i.bpm, in.max_tempo_shift_pct);
    if (!match.within_threshold)
        return make_trim(in, "tempo gap exceeds threshold: smart trim fade");
    if (key_score < 0.45)
        return make_trim(in, "clashing keys: smart trim fade");

    const double avg_energy = 0.5 * (o_energy + i_energy);
    const bool tempo_neutral = std::fabs(match.ratio - 1.0) <= 0.02;

    if (tempo_neutral && avg_energy < 0.45)
    {
        // SmoothFilterFade: similar low-energy/acoustic mood where stretching
        // would sound artificial. No tempo shift, no loops, equal-power fade.
        double dur = 6.0;
        if (in.transition_length == 1)
            dur = 4.0;
        else if (in.transition_length == 2)
            dur = 6.0;
        else if (in.transition_length == 3)
            dur = 8.0;
        if (out_dur > 0.0)
            dur = std::min(dur, std::max(2.0, out_dur * 0.75));
        dur = clampd(dur, 2.0, 8.0);
        double out_start = o_mix_out > 0.0 ? o_mix_out
                                           : std::max(0.0, out_dur - dur);
        out_start = clampd(out_start, 0.0, std::max(0.0, out_dur - dur));
        const double i_mix_in =
            std::isfinite(i.mix_in_sec) && i.mix_in_sec > 0.0 ? i.mix_in_sec : 0.0;
        double in_start = snap_to_incoming_grid(i, i_mix_in, in_dur);
        double clash = vocal_clash_score_at(o, i, out_start, in_start, dur);
        if (clash > 0.35)
        {
            const double last_v = last_vocal_of(o);
            if (last_v > 0.0)
            {
                const double alt = clampd(std::max(out_start, last_v + 0.15), 0.0,
                                          std::max(0.0, out_dur - dur));
                const double alt_clash =
                    vocal_clash_score_at(o, i, alt, in_start, dur);
                if (alt_clash < clash)
                {
                    out_start = alt;
                    clash = alt_clash;
                }
            }
        }
        TransitionPlan p;
        p.mode = TransitionMode::SmoothFilterFade;
        p.out_start_sec = out_start;
        p.in_start_sec = in_start;
        p.duration_sec = dur;
        p.target_speed_ratio = 1.0;
        p.bar_count = 0;
        p.use_bass_swap = false;
        p.use_vocal_dip = clash > 0.25;
        p.use_warm_filter = true;
        p.vocal_clash_score = clash;
        p.compatibility_score =
            clampd(0.6 * key_score + 0.4 * (1.0 - std::min(1.0, clash)), 0.0, 1.0);
        p.reason = "smooth filter fade (low-energy tempo-neutral)";
        return p;
    }

    double bars = 8;
    if (in.transition_length == 1)
        bars = 4;
    else if (in.transition_length == 2)
        bars = 8;
    else if (in.transition_length == 3)
        bars = 16;
    else
    {
        if (key_score >= 0.75)
            bars = 8;
        else if (key_score >= 0.55)
            bars = 8;
        else
            bars = 4;
    }
    double duration = bars * 4.0 * (60.0 / o.bpm);
    if (duration > 24.0)
    {
        duration = 24.0;
        bars = std::max(1.0, std::round(duration / (4.0 * 60.0 / o.bpm)));
    }
    if (duration < 2.0)
    {
        duration = 2.0;
        bars = 1.0;
    }
    if (out_dur > 0.0 && duration > out_dur * 0.75)
    {
        duration = std::max(2.0, out_dur * 0.5);
        bars = std::max(1.0, std::round(duration / (4.0 * 60.0 / o.bpm)));
    }
    double out_start = o_mix_out;
    if (out_start <= 0.0)
        out_start = std::max(0.0, out_dur - duration);
    out_start = clampd(out_start, 0.0, std::max(0.0, out_dur - duration));
    const double i_mix_in =
        std::isfinite(i.mix_in_sec) && i.mix_in_sec > 0.0 ? i.mix_in_sec : 0.0;
    double in_start = snap_to_incoming_grid(i, i_mix_in, in_dur);
    double clash = vocal_clash_score_at(o, i, out_start, in_start, duration);
    if (clash > 0.35)
    {
        // Slide the fade toward the outgoing vocal tail when that clearly
        // reduces clash (within the allowed phrase window); otherwise shorten
        // the overlap and mark the optional vocal-pocket dip.
        const double last_v = last_vocal_of(o);
        if (last_v > 0.0)
        {
            const double alt = clampd(std::max(out_start, last_v + 0.15), 0.0,
                                      std::max(0.0, out_dur - duration));
            const double alt_clash = vocal_clash_score_at(o, i, alt, in_start, duration);
            if (alt_clash + 0.05 < clash)
            {
                out_start = alt;
                clash = alt_clash;
            }
        }
        if (clash > 0.45)
        {
            const double shorter = std::max(1.5, duration * 0.7);
            const double short_clash =
                vocal_clash_score_at(o, i, out_start, in_start, shorter);
            if (short_clash < clash)
            {
                duration = shorter;
                clash = short_clash;
                bars = std::max(1.0, std::round(duration / (4.0 * 60.0 / o.bpm)));
                out_start = clampd(out_start, 0.0, std::max(0.0, out_dur - duration));
            }
        }
    }
    TransitionPlan p;
    p.mode = TransitionMode::BeatMatch;
    p.bar_count = (int)bars;
    p.duration_sec = duration;
    p.out_start_sec = out_start;
    p.in_start_sec = in_start;
    p.target_speed_ratio = match.ratio;
    p.use_bass_swap = in.bass_swap_enabled && in.bass_swap_supported;
    p.use_vocal_dip = clash > 0.25;
    p.use_stem_bridge = false; // optional Signalsmith stem-bridge is opt-in/deferred
    p.vocal_clash_score = clash;
    p.compatibility_score =
        clampd(0.45 * key_score + 0.35 * std::min(o.bpm_confidence, i.bpm_confidence) +
                   0.20 * (1.0 - clash),
               0.0, 1.0);
    p.reason = "beat match phrase";
    return p;
}

void set_last_decision_line(const std::string &line)
{
    std::lock_guard<std::mutex> lock(g_last_decision_mutex);
    g_last_decision_line = line;
}

std::string last_decision_line()
{
    std::lock_guard<std::mutex> lock(g_last_decision_mutex);
    return g_last_decision_line;
}

void push_log_line(const std::string &line)
{
    std::lock_guard<std::mutex> lock(g_last_decision_mutex);
    append_line_locked(line);
}

std::vector<std::string> recent_log_lines(int max_lines)
{
    std::lock_guard<std::mutex> lock(g_last_decision_mutex);
    if (max_lines <= 0 || g_log_ring.empty())
        return {};
    const size_t n = std::min(g_log_ring.size(), (size_t)max_lines);
    return std::vector<std::string>(g_log_ring.end() - (ptrdiff_t)n, g_log_ring.end());
}

std::string format_mix_snapshot(const MixAnalysis *a, const MixAnalysis *b,
                                const TransitionPlan &plan, const char *state)
{
    std::string out = "state=";
    out += state ? state : "Idle";
    out += " profile=";
    out += mode_name(plan.mode);
    out += " reason=";
    out += plan.reason;
    out += " out_start=" + std::to_string(plan.out_start_sec);
    out += " in_start=" + std::to_string(plan.in_start_sec);
    out += " fade=" + std::to_string(plan.duration_sec);
    out += " ratio=" + std::to_string(plan.target_speed_ratio);
    out += " bars=" + std::to_string(plan.bar_count);
    out += " clash=" + std::to_string(plan.vocal_clash_score);
    auto describe = [](const char *label, const MixAnalysis *m) {
        std::string s = std::string(" | ") + label + ":";
        if (!m)
            return s + "MISSING";
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "bpm=%.2f conf=%.2f key=%s/%s source=%s/%s trim=%.1f..%.1f "
                      "mix=%.1f..%.1f vocal=%.1f..%.1f beats=%zu downbeats=%zu "
                      "sections=%zu",
                      m->bpm, m->bpm_confidence, m->key.c_str(), m->camelot.c_str(),
                      m->beat_source.c_str(), m->key_source.c_str(),
                      m->trim_start_sec, m->trim_end_sec, m->mix_in_sec,
                      m->mix_out_sec, m->first_vocal_sec, m->last_vocal_sec,
                      m->beat_times.size(), m->downbeat_times.size(),
                      m->sections.size());
        return s + buf;
    };
    out += describe("A", a);
    out += describe("B", b);
    return out;
}

std::string format_planner_checklist(const PlannerInput &in,
                                     const TransitionPlan &plan)
{
    std::string out;
    auto row = [&](const char *name, bool pass) {
        out += name;
        out += pass ? "=PASS " : "=FAIL ";
    };
    row("analysis", in.out && in.in);
    row("beat_confidence", in.out && in.in &&
                               in.out->bpm_confidence >= kHighBeatConfidence &&
                               in.in->bpm_confidence >= kHighBeatConfidence);
    row("album_order", !(in.respect_album_order && in.same_album_consecutive));
    row("exclusive", !in.exclusive_audio);
    row("podcast_or_long", !in.podcast && !in.long_mix);
    row("fallback_is_not_gapless", plan.mode != TransitionMode::Gapless);
    out += "mode=";
    out += mode_name(plan.mode);
    return out;
}

} // namespace automix
