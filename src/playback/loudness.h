#pragma once

// Measured per-track loudness normalization (EBU R128 via ffmpeg ebur128).
//
// Measurements are indexed by track id, cached under <config>/loudness/, and
// invalidated when a local/cached audio file's byte size changes. The gain is
// a static track gain (target LUFS minus measured integrated loudness) limited
// by the true-peak ceiling and max boost/cut. It is applied to the audio filter
// chain without changing gain dynamically inside the track.

#include <string>

namespace loudness
{
struct Measurement
{
    bool ok = false;
    double integrated_lufs = 0.0;
    double true_peak_db = 0.0;
    double lra_lu = 0.0;
    long long audio_bytes = 0;
    long long measured_at = 0;
};

struct Gain
{
    bool available = false;
    double gain_db = 0.0;
    double integrated_lufs = 0.0;
    double true_peak_db = 0.0;
    bool peak_limited = false;
    bool range_limited = false;
};

// Parse the final Summary block printed by ffmpeg's `ebur128=peak=true` filter.
bool parse_ebur128_summary(const std::string &output, Measurement &out);

// Compute the static gain for a measurement. Pure helper so it is unit-tested
// independently of ffmpeg and settings.
Gain compute_gain(const Measurement &measurement, double target_lufs,
                  double true_peak_ceiling_db, double max_boost_db,
                  double max_cut_db);

// Mid-track loudness ramps are deliberately slow: the default exponential
// time constant gives ~95% of the change after 2.0 seconds.
inline constexpr double kGainRampSeconds = 2.0;
inline constexpr double kGainRampTau = kGainRampSeconds / 3.0;

// Smoothly step a gain ramp towards target_db (exponential, time constant in
// seconds). Used for mid-track loudness gain changes so the volume never jumps.
double smooth_gain_step(double current_db, double target_db, double dt_sec,
                        double time_constant_sec = kGainRampTau);

// Locate ffmpeg (P100_FFMPEG, executable/runtime dirs, then PATH).
std::string find_ffmpeg();
bool ffmpeg_available();

// Run ffmpeg ebur128 on a local file (or URL) and parse the summary.
bool measure_file(const std::string &audio_path, Measurement &out,
                  std::string *error = nullptr);

// Cache directory / per-track cache path under the config dir.
std::string cache_dir();
std::string cache_file_path(const std::string &track_id);
bool write_cache_entry(const std::string &track_id, const Measurement &m);
bool read_cache_entry(const std::string &track_id, const std::string &audio_path,
                      Measurement &out);

// True when a measurement is already in memory or on disk (optionally also
// enforces the local-file byte-size check when audio_path is given).
bool has_measurement(const std::string &track_id,
                     const std::string &audio_path = std::string());

// Ensure a measurement exists. Thread-safe and deduplicates concurrent calls
// for the same track; may block while ffmpeg runs. Call from a worker thread.
bool ensure_measured(const std::string &track_id, const std::string &audio_path);

// True while an ffmpeg measurement for track_id is running.
bool measurement_in_flight(const std::string &track_id);

// Return the current static gain for track_id using the current target/peak
// tunables. Never runs ffmpeg; returns available=false when unmeasured.
Gain gain_for_track(const std::string &track_id);

// Drop the in-memory cache (tests / config-dir changes); disk cache is kept.
void clear_memory_cache();
} // namespace loudness
