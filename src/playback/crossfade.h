#pragma once

#include "ui.h"
#include "playback/automix.h"

#include <atomic>
#include <chrono>
#include <string>

// crossfade state and pure decisions. The mpv handoff itself stays in the app
// loop for now: moving it would require threading a large set of playback
// callbacks through this module, which is a behavior-risk refactor rather
// than the testable extraction this file is for.
namespace crossfade
{
struct State
{
    // pending: the helper player was asked to start the incoming track.
    // active: the helper actually started, so the outgoing "end" must promote
    // it instead of advancing normally.
    std::atomic<bool> pending{false};
    std::atomic<bool> active{false};
    // manual: the fade was started by a click/Next rather than by the
    // end-of-track watcher, so it finishes on a timer instead of EOF.
    std::atomic<bool> manual{false};

    float applied_duration = -1.0f;
    Track track;
    int index = -1;
    std::chrono::steady_clock::time_point start;
    float user_volume = 100.0f;
    double seconds = 0.0;
    // Smart AutoMix planning state for the active transition.
    automix::TransitionPlan mix_plan;
    bool automix_active = false;
    std::string automix_next_title;
    std::string automix_next_id;

    void clear_track()
    {
        track = Track{};
        index = -1;
    }

    void reset_flags()
    {
        pending = false;
        active = false;
        manual = false;
    }
};

enum class ManualAction
{
    None,
    Finish,
    StartFailed,
    Cancel
};

// Decide what to do with a manual (timer-driven) fade. Mirrors the branches
// that used to live inline in maybe_start_crossfade().
ManualAction plan_manual(bool manual, bool pending, bool active, double elapsed,
                         double seconds);

struct NaturalInputs
{
    double crossfade_duration = 0.0;
    double track_duration = 0.0;
    double position = 0.0;
    bool playing = false;
    bool loading = false;
    bool already_fading = false;
    bool repeat_one = false;
    bool target_cached = false;
};

// True when the end-of-track watcher should start a natural crossfade.
bool should_start_natural(const NaturalInputs &in);

struct Gains
{
    double incoming = 0.0;
    double outgoing = 1.0;
};

// Symmetric constant-power ramp. `progress` is 0..1. Values are linear
// amplitude gains; convert them for mpv with volume_for_linear_gain().
Gains gains(double progress);

// mpv's `volume` property is cubic: volume/100 gives amplitude only after
// cubing. These helpers apply/remove that mapping so a linear fade gain lands
// as the intended amplitude instead of sagging in the middle of the fade.
double linear_gain_for_volume(double mpv_volume);
double volume_for_linear_gain(double user_volume, double linear_gain);

// Structural mpv audio filter chain (silence trim, EQ, room EQ, tone, echo,
// extra chain) without the loudness gain filter.
std::string audio_filter_base(const Settings &settings,
                              const std::string &extra_chain = std::string());

// Prefix a chain with the named `@loudness:volume=volume=...dB` filter. The
// name lets the app update the gain live via mpv's `af-command` without
// rebuilding the rest of the chain. Returns the bare loudness filter when the
// base chain is empty.
std::string with_loudness_filter(const std::string &base_chain,
                                 double loudness_gain_db);

// Complete chain: base + loudness filter when volume_normalization is on.
std::string audio_filter(const Settings &settings,
                         const std::string &extra_chain = std::string(),
                         double loudness_gain_db = 0.0);
} // namespace crossfade
