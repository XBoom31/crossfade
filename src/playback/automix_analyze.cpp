#include "playback/automix.h"
#include "playback/automix_internal.h"

#include "align/align_audio.h"
#include "align/align_cache.h"
#include "align/align_fft.h"
#include "align/align_onnx.h"
#include "align/align_profile.h"
#include "json_value.h"
#include "paths.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cmath>
#include <complex>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <mutex>
#include <numeric>
#include <string>
#include <vector>

#ifdef CROSSFADE_ENABLE_ONNX_SYNC
#include <onnxruntime_cxx_api.h>
#endif
#if defined(CROSSFADE_USE_DML) && defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <dml_provider_factory.h>
#include <windows.h>
#endif

namespace automix
{
using detail::clampd;
using detail::read_all;
namespace
{
constexpr double kPi = 3.14159265358979323846;
constexpr int kSampleRate = 16000;
constexpr double kHighBeatConfidence = 0.45;

// ---- key estimation ----
struct KeyResult
{
    std::string key;
    std::string camelot;
};

KeyResult estimate_key(const std::vector<float> &samples, double start_sec, double end_sec)
{
    KeyResult out;
    const size_t n = samples.size();
    const size_t start = std::min(n, (size_t)std::max(0.0, start_sec * kSampleRate));
    const size_t end = std::min(n, (size_t)std::max(0.0, end_sec * kSampleRate));
    if (end <= start + 2048)
    {
        out.key = "C major";
        out.camelot = "8B";
        return out;
    }
    const int fft_n = 2048;
    const int hop = 1024;
    const int bins = fft_n / 2 + 1;
    const size_t frames = (end - start) / (size_t)hop;
    align::FftPlan plan((size_t)fft_n);
    std::vector<align::FftComplex> in((size_t)fft_n), fft_out((size_t)fft_n),
        scratch((size_t)fft_n);
    std::vector<double> window((size_t)fft_n);
    for (int i = 0; i < fft_n; ++i)
        window[(size_t)i] = 0.5 - 0.5 * std::cos(2.0 * kPi * (double)i / (double)(fft_n - 1));
    // Magnitude matrix for harmonic/percussive separation. Temporal median
    // keeps sustained harmonic partials; subtraction of the per-frame
    // spectral median rejects broadband drum/transient energy.
    std::vector<float> mags(frames * (size_t)bins, 0.0f);
    for (size_t fi = 0; fi < frames; ++fi)
    {
        const size_t base = start + fi * (size_t)hop;
        if (base + (size_t)fft_n > n)
            break;
        for (int i = 0; i < fft_n; ++i)
            in[(size_t)i] = align::FftComplex(
                (double)samples[base + (size_t)i] * window[(size_t)i], 0.0);
        plan.transform(in.data(), fft_out.data(), false, scratch);
        for (int b = 0; b < bins; ++b)
            mags[fi * (size_t)bins + (size_t)b] = (float)std::abs(fft_out[(size_t)b]);
    }
    std::array<double, 12> chroma{};
    std::vector<float> frame_vals;
    frame_vals.reserve(5);
    for (size_t fi = 0; fi < frames; ++fi)
    {
        if (fi * (size_t)hop + start + (size_t)fft_n > n)
            break;
        // Estimate broadband percussive floor from a sparse sample of bins.
        std::vector<float> sample_bins;
        sample_bins.reserve((size_t)bins / 4);
        for (int b = 2; b < bins; b += 4)
            sample_bins.push_back(mags[fi * (size_t)bins + (size_t)b]);
        std::nth_element(sample_bins.begin(),
                         sample_bins.begin() + sample_bins.size() / 2,
                         sample_bins.end());
        const float perc_floor =
            sample_bins.empty() ? 0.0f : sample_bins[sample_bins.size() / 2];
        for (int b = 2; b < bins; ++b)
        {
            frame_vals.clear();
            for (int k = -2; k <= 2; ++k)
            {
                const long j = (long)fi + k;
                const long jj = std::max(0L, std::min((long)frames - 1, j));
                frame_vals.push_back(mags[(size_t)jj * (size_t)bins + (size_t)b]);
            }
            std::nth_element(frame_vals.begin(), frame_vals.begin() + 2,
                             frame_vals.end());
            const double harmonic =
                std::max(0.0, (double)frame_vals[2] - 1.6 * (double)perc_floor);
            if (harmonic <= 1e-9)
                continue;
            const double freq = (double)b * (double)kSampleRate / (double)fft_n;
            if (freq < 65.0 || freq > 1300.0)
                continue;
            const double midi = 69.0 + 12.0 * std::log2(freq / 440.0);
            const int note = (int)std::lround(midi);
            int pc = note % 12;
            if (pc < 0)
                pc += 12;
            // C2..C6 weighting: emphasize the mid octaves where harmony is
            // clearest while keeping bass roots and upper partials present.
            const double oct = (double)note / 12.0;
            const double weight = 1.0 / (1.0 + 0.35 * std::fabs(oct - 4.3));
            chroma[(size_t)pc] += harmonic * harmonic * weight;
        }
    }
    double sum = 0.0;
    for (double v : chroma)
        sum += v;
    if (sum <= 1e-9)
    {
        out.key = "C major";
        out.camelot = "8B";
        return out;
    }
    for (double &v : chroma)
        v /= sum;

    static const double major_profile[12] = {6.35, 2.23, 3.48, 2.33, 4.38, 4.09,
                                             2.52, 5.19, 2.39, 3.66, 2.29, 2.88};
    static const double minor_profile[12] = {6.33, 2.68, 3.52, 5.38, 2.60, 3.53,
                                             2.54, 4.75, 3.98, 2.69, 3.34, 3.17};
    static const char *names[12] = {"C", "C#", "D", "Eb", "E", "F",
                                    "F#", "G", "Ab", "A", "Bb", "B"};
    static const int major_camelot[12] = {8, 3, 10, 5, 12, 7, 2, 9, 4, 11, 6, 1};
    static const int minor_camelot[12] = {5, 12, 7, 2, 9, 4, 11, 6, 1, 8, 3, 10};
    double best_score = -1e9;
    int best_tonic = 0;
    bool best_minor = false;
    for (int tonic = 0; tonic < 12; ++tonic)
    {
        for (int mode = 0; mode < 2; ++mode)
        {
            const double *profile = mode == 0 ? major_profile : minor_profile;
            double dot = 0.0, aa = 0.0, bb = 0.0;
            for (int k = 0; k < 12; ++k)
            {
                const double x = chroma[(size_t)((tonic + k) % 12)];
                const double y = profile[k];
                dot += x * y;
                aa += x * x;
                bb += y * y;
            }
            const double corr = dot / (std::sqrt(aa * bb) + 1e-12);
            if (corr > best_score)
            {
                best_score = corr;
                best_tonic = tonic;
                best_minor = mode == 1;
            }
        }
    }
    out.key = std::string(names[best_tonic]) + (best_minor ? " minor" : " major");
    out.camelot = std::to_string(best_minor ? minor_camelot[best_tonic]
                                            : major_camelot[best_tonic]) +
                  (best_minor ? "A" : "B");
    return out;
}

// ---- tempo / onset estimation ----
struct TempoResult
{
    double bpm = 0.0;
    double confidence = 0.0;
    std::vector<double> beats;
    std::vector<double> downbeats;
};

TempoResult estimate_tempo(const std::vector<float> &samples, double trim_start,
                           double trim_end, double duration)
{
    TempoResult out;
    const int n = (int)samples.size();
    if (n < 2048)
        return out;
    const int fft_n = 1024;
    const int hop = 512; // 32 ms
    const double hop_sec = (double)hop / (double)kSampleRate;
    align::FftPlan plan((size_t)fft_n);
    std::vector<align::FftComplex> in((size_t)fft_n), fft_out((size_t)fft_n),
        scratch((size_t)fft_n);
    std::vector<double> window((size_t)fft_n);
    for (int i = 0; i < fft_n; ++i)
        window[(size_t)i] = 0.5 - 0.5 * std::cos(2.0 * kPi * (double)i / (double)(fft_n - 1));
    const int frames = n / hop;
    std::vector<double> onset((size_t)std::max(0, frames), 0.0);
    std::vector<double> prev_mag((size_t)fft_n / 2, 0.0);
    for (int f = 0; f < frames; ++f)
    {
        const int base = f * hop;
        for (int i = 0; i < fft_n; ++i)
        {
            const int idx = base + i;
            const double s = idx < n ? (double)samples[(size_t)idx] : 0.0;
            in[(size_t)i] = align::FftComplex(s * window[(size_t)i], 0.0);
        }
        plan.transform(in.data(), fft_out.data(), false, scratch);
        double flux = 0.0;
        for (int b = 1; b < fft_n / 2; ++b)
        {
            const double mag = std::abs(fft_out[(size_t)b]);
            const double d = mag - prev_mag[(size_t)b];
            if (d > 0.0)
                flux += d;
            prev_mag[(size_t)b] = mag;
        }
        onset[(size_t)f] = flux;
    }
    double max_flux = 0.0;
    for (double v : onset)
        max_flux = std::max(max_flux, v);
    if (max_flux <= 1e-9)
        return out;
    // Local mean removal + normalization.
    for (int i = 0; i < frames; ++i)
    {
        double m = 0.0;
        int cnt = 0;
        for (int k = -8; k <= 8; ++k)
        {
            const int j = i + k;
            if (j >= 0 && j < frames)
            {
                m += onset[(size_t)j];
                ++cnt;
            }
        }
        onset[(size_t)i] = std::max(0.0, onset[(size_t)i] - m / std::max(1, cnt));
    }
    double norm = 0.0;
    for (double v : onset)
        norm = std::max(norm, v);
    if (norm <= 1e-9)
        return out;
    for (double &v : onset)
        v /= norm;

    // Autocorrelation over 60..190 BPM lags.
    const int min_lag = std::max(1, (int)std::floor(60.0 / 190.0 / hop_sec));
    const int max_lag = std::min(frames - 2, (int)std::ceil(60.0 / 60.0 / hop_sec));
    int best_lag = -1;
    double best_corr = 0.0;
    for (int lag = min_lag; lag <= max_lag; ++lag)
    {
        double dot = 0.0, aa = 0.0, bb = 0.0;
        for (int i = 0; i + lag < frames; ++i)
        {
            const double a = onset[(size_t)i];
            const double b = onset[(size_t)(i + lag)];
            dot += a * b;
            aa += a * a;
            bb += b * b;
        }
        const double corr = dot / (std::sqrt(aa * bb) + 1e-12);
        // Small harmonic support for 2x period helps half-time tracks.
        double corr2 = 0.0;
        if (lag * 2 < frames)
        {
            double d2 = 0, a2 = 0, b2 = 0;
            for (int i = 0; i + lag * 2 < frames; ++i)
            {
                const double a = onset[(size_t)i];
                const double b = onset[(size_t)(i + lag * 2)];
                d2 += a * b;
                a2 += a * a;
                b2 += b * b;
            }
            corr2 = d2 / (std::sqrt(a2 * b2) + 1e-12);
        }
        const double score = corr + 0.35 * corr2;
        if (score > best_corr)
        {
            best_corr = score;
            best_lag = lag;
        }
    }
    if (best_lag <= 0)
        return out;
    double bpm = 60.0 / ((double)best_lag * hop_sec);
    // Fold into a musical 90..190 BPM octave. Autocorrelation ties at integer
    // frame lags can pick a half/double-time period; preferring the 90+ range
    // removes the common 60 BPM half-time bias for 120-130 BPM tracks.
    while (bpm < 90.0)
        bpm *= 2.0;
    while (bpm > 190.0)
        bpm /= 2.0;
    out.bpm = bpm;
    out.confidence = clampd(std::max(0.0, best_corr) * 1.4, 0.0, 1.0);
    const double period_frames = 60.0 / bpm / hop_sec;
    if (period_frames < 2.0)
        return out;
    // Find phase by scoring onset envelope at the beat grid.
    double best_phase = 0.0;
    double best_phase_score = -1.0;
    for (double ph = 0.0; ph < period_frames; ph += 0.25)
    {
        double sum = 0.0;
        int cnt = 0;
        for (double fr = ph; fr < frames; fr += period_frames)
        {
            const int i0 = (int)std::floor(fr);
            const double frac = fr - (double)i0;
            if (i0 < 0 || i0 + 1 >= frames)
                continue;
            sum += onset[(size_t)i0] * (1.0 - frac) +
                   onset[(size_t)(i0 + 1)] * frac;
            ++cnt;
        }
        if (cnt > 0)
        {
            const double score = sum / (double)cnt;
            if (score > best_phase_score)
            {
                best_phase_score = score;
                best_phase = ph;
            }
        }
    }
    const double period_sec = 60.0 / bpm;
    const double start_t = std::max(0.0, trim_start);
    double t = (best_phase * hop_sec);
    if (t < start_t)
        t += std::ceil((start_t - t) / period_sec) * period_sec;
    for (; t <= std::min(duration, trim_end); t += period_sec)
        out.beats.push_back(t);
    if (!out.beats.empty())
    {
        int best_bar_phase = 0;
        double best_bar_score = -1.0;
        for (int ph = 0; ph < 4; ++ph)
        {
            double score = 0.0;
            for (size_t i = (size_t)ph; i < out.beats.size(); i += 4)
                score += onset[(size_t)std::min(frames - 1,
                    std::max(0, (int)(out.beats[i] / hop_sec)))];
            if (score > best_bar_score)
            {
                best_bar_score = score;
                best_bar_phase = ph;
            }
        }
        for (size_t i = (size_t)best_bar_phase; i < out.beats.size(); i += 4)
            out.downbeats.push_back(out.beats[i]);
    }
    return out;
}

// ---- optional Beat This! ONNX ----
#ifdef CROSSFADE_ENABLE_ONNX_SYNC
struct BeatOnnxResult
{
    bool ok = false;
    std::vector<double> beats;
    std::vector<double> downbeats;
    double bpm = 0.0;
    double confidence = 0.0;
    std::string provider;
    std::string error;
};

float slaney_hz_to_mel(float hz)
{
    const double f_min = 0.0;
    const double f_sp = 200.0 / 3.0;
    double mels = ((double)hz - f_min) / f_sp;
    const double min_log_hz = 1000.0;
    const double min_log_mel = (min_log_hz - f_min) / f_sp;
    const double logstep = std::log(6.4) / 27.0;
    if (hz >= min_log_hz)
        mels = min_log_mel + std::log((double)hz / min_log_hz) / logstep;
    return (float)mels;
}

double slaney_mel_to_hz(double mel)
{
    const double f_min = 0.0;
    const double f_sp = 200.0 / 3.0;
    double freqs = f_min + f_sp * mel;
    const double min_log_hz = 1000.0;
    const double min_log_mel = (min_log_hz - f_min) / f_sp;
    const double logstep = std::log(6.4) / 27.0;
    if (mel >= min_log_mel)
        freqs = min_log_hz * std::exp(logstep * (mel - min_log_mel));
    return freqs;
}

// Beat This! uses 22.05 kHz mono, n_fft=1024, hop=441 (50 fps), Slaney 128
// mel bands 30..11000 Hz, amplitude spectrum / sqrt(win), log1p(1000*x).
std::vector<float> beat_mel_spectrogram(const std::vector<float> &audio)
{
    constexpr int sr = 22050;
    constexpr int n_fft = 1024;
    constexpr int hop = 441;
    constexpr int n_mels = 128;
    constexpr double amin = 1e-10;
    constexpr double log_mul = 1000.0;
    const double mel_min = slaney_hz_to_mel(30.0f);
    const double mel_max = slaney_hz_to_mel(11000.0f);
    std::vector<double> hz_points((size_t)n_mels + 2);
    for (int i = 0; i < n_mels + 2; ++i)
        hz_points[(size_t)i] =
            slaney_mel_to_hz(mel_min + (mel_max - mel_min) * (double)i / (double)(n_mels + 1));
    // Sparse triangular filterbank: each FFT bin touches only a few mel
    // bands, so store non-zero weights per bin instead of scanning all 128
    // bands per bin (about 15x fewer multiply-adds per frame).
    std::vector<std::vector<std::pair<int, double>>> filter(
        (size_t)(n_fft / 2 + 1));
    for (int k = 0; k <= n_fft / 2; ++k)
    {
        const double hz = (double)k * (double)sr / (double)n_fft;
        for (int m = 0; m < n_mels; ++m)
        {
            const double left = hz_points[(size_t)m];
            const double center = hz_points[(size_t)m + 1];
            const double right = hz_points[(size_t)m + 2];
            const double up = center > left ? (hz - left) / (center - left) : 0.0;
            const double down = right > center ? (right - hz) / (right - center) : 0.0;
            const double w = std::max(0.0, std::min(up, down));
            if (w > 0.0)
                filter[(size_t)k].emplace_back(m, w);
        }
    }
    const int pad = n_fft / 2;
    const int n_in = (int)audio.size();
    if (n_in <= 0)
        return {};
    std::vector<float> padded;
    padded.reserve((size_t)n_in + (size_t)(2 * pad));
    for (int i = pad; i >= 1; --i)
    {
        const int idx = std::min(n_in - 1, i);
        padded.push_back(audio[(size_t)idx]);
    }
    padded.insert(padded.end(), audio.begin(), audio.end());
    for (int i = 1; i <= pad; ++i)
    {
        const int idx = std::max(0, n_in - 1 - i);
        padded.push_back(audio[(size_t)idx]);
    }
    const int num_frames = ((int)padded.size() - n_fft) / hop + 1;
    if (num_frames <= 0)
        return {};
    std::vector<float> window((size_t)n_fft);
    for (int i = 0; i < n_fft; ++i)
        window[(size_t)i] =
            (float)(0.5 * (1.0 - std::cos(2.0 * kPi * (double)i / (double)n_fft)));
    align::FftPlan plan((size_t)n_fft);
    std::vector<align::FftComplex> in((size_t)n_fft), out((size_t)n_fft),
        scratch((size_t)n_fft);
    std::vector<double> amp((size_t)(n_fft / 2 + 1));
    std::vector<float> result((size_t)num_frames * (size_t)n_mels, 0.0f);
    const double norm = std::sqrt((double)n_fft);
    for (int f = 0; f < num_frames; ++f)
    {
        const int base = f * hop;
        for (int i = 0; i < n_fft; ++i)
            in[(size_t)i] = align::FftComplex(
                (double)padded[(size_t)(base + i)] * window[(size_t)i], 0.0);
        plan.transform(in.data(), out.data(), false, scratch);
        for (int k = 0; k <= n_fft / 2; ++k)
            amp[(size_t)k] = std::abs(out[(size_t)k]) / norm;
        std::array<double, n_mels> mel{};
        for (int k = 0; k <= n_fft / 2; ++k)
        {
            const double a = amp[(size_t)k];
            if (a <= 0.0)
                continue;
            for (const auto &entry : filter[(size_t)k])
                mel[(size_t)entry.first] += a * entry.second;
        }
        for (int m = 0; m < n_mels; ++m)
            result[(size_t)f * (size_t)n_mels + (size_t)m] =
                (float)std::log1p(log_mul * std::max(mel[(size_t)m], amin));
    }
    return result;
}

void postprocess_beat_logits(const std::vector<float> &beat_logits,
                             const std::vector<float> &downbeat_logits, int nframes,
                             double fps, std::vector<double> &beats,
                             std::vector<double> &downbeats)
{
    auto pick = [&](const std::vector<float> &logits) {
        std::vector<int> peaks;
        if ((int)logits.size() < nframes)
            return peaks;
        for (int i = 0; i < nframes; ++i)
        {
            const float v = logits[(size_t)i];
            if (v <= 0.0f)
                continue;
            bool is_max = true;
            for (int k = -3; k <= 3; ++k)
            {
                const int j = i + k;
                if (j < 0 || j >= nframes)
                    continue;
                if (logits[(size_t)j] > v)
                {
                    is_max = false;
                    break;
                }
            }
            if (!is_max)
                continue;
            if (!peaks.empty() && i - peaks.back() <= 1)
                continue;
            peaks.push_back(i);
        }
        return peaks;
    };
    std::vector<int> bf = pick(beat_logits);
    std::vector<int> df = pick(downbeat_logits);
    // Deduplicate within width 1 using the reference mean-cluster rule.
    auto dedupe = [](std::vector<int> p) {
        std::vector<int> out;
        if (p.empty())
            return out;
        double cur = p[0];
        int c = 1;
        for (size_t i = 1; i < p.size(); ++i)
        {
            if ((double)p[i] - cur <= 1.0)
            {
                ++c;
                cur += ((double)p[i] - cur) / c;
            }
            else
            {
                out.push_back((int)std::lround(cur));
                cur = p[i];
                c = 1;
            }
        }
        out.push_back((int)std::lround(cur));
        return out;
    };
    bf = dedupe(bf);
    df = dedupe(df);
    for (int f : bf)
        beats.push_back((double)f / fps);
    std::vector<double> down;
    for (int f : df)
        down.push_back((double)f / fps);
    // Move each downbeat to the nearest beat and deduplicate.
    if (!beats.empty())
    {
        for (double &d : down)
        {
            double best = d, best_diff = 1e9;
            for (double b : beats)
            {
                const double diff = std::fabs(b - d);
                if (diff < best_diff)
                {
                    best_diff = diff;
                    best = b;
                }
            }
            d = best;
        }
        std::sort(down.begin(), down.end());
        down.erase(std::unique(down.begin(), down.end()), down.end());
    }
    downbeats = std::move(down);
}

BeatOnnxResult run_beat_this_onnx(const std::string &model_path,
                                  const std::vector<float> &samples_16k,
                                  const AnalyzeOptions &options)
{
    BeatOnnxResult res;
    if (model_path.empty())
    {
        res.error = "No beat model path";
        return res;
    }
    try
    {
        std::string ep = options.ep;
        for (char &c : ep)
            c = (char)std::tolower((unsigned char)c);
        const bool want_dml = ep.empty() || ep == "auto" || ep == "dml";
        const bool strict = options.require_gpu || align::require_gpu();
        if (strict && !want_dml)
        {
            res.error = "--require-gpu rejects --ep " + ep;
            return res;
        }
        const double sr_in = (double)kSampleRate;
        const double sr_out = 22050.0;
        const size_t out_n =
            (size_t)std::llround((double)samples_16k.size() * sr_out / sr_in);
        std::vector<float> audio(out_n, 0.0f);
        const double step = sr_in / sr_out;
        for (size_t i = 0; i < out_n; ++i)
        {
            const double src = (double)i * step;
            const size_t i0 = (size_t)src;
            const double fr = src - (double)i0;
            if (i0 + 1 < samples_16k.size())
                audio[i] = (float)((1.0 - fr) * samples_16k[i0] +
                                   fr * samples_16k[i0 + 1]);
            else if (i0 < samples_16k.size())
                audio[i] = samples_16k[i0];
        }
        int nframes = (int)(audio.size() / 441) + 1;
        const int n_mels = 128;
        std::vector<float> logmel = beat_mel_spectrogram(audio);
        if ((int)(logmel.size() / (size_t)n_mels) != nframes)
            nframes = (int)(logmel.size() / (size_t)n_mels);
        if (nframes <= 0)
        {
            res.error = "Beat spectrogram is empty";
            return res;
        }
        Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "crossfade-automix-beat");
        Ort::SessionOptions opts;
        const int threads = options.threads > 0 ? options.threads : align::default_align_threads();
        opts.SetIntraOpNumThreads(std::min(threads, 8));
        opts.SetInterOpNumThreads(1);
        opts.SetGraphOptimizationLevel(GraphOptimizationLevel::ORT_ENABLE_ALL);
        bool used_dml = false;
#if defined(CROSSFADE_USE_DML) && defined(_WIN32)
        if (want_dml)
        {
            opts.DisableMemPattern();
            opts.SetExecutionMode(ExecutionMode::ORT_SEQUENTIAL);
            OrtStatus *st = OrtSessionOptionsAppendExecutionProvider_DML(
                opts, std::max(0, options.device_id));
            if (st)
            {
                const char *msg = Ort::GetApi().GetErrorMessage(st);
                res.error = msg ? msg : "DirectML execution provider unavailable";
                Ort::GetApi().ReleaseStatus(st);
                if (strict)
                    return res;
                res.error.clear();
                std::fprintf(stderr, "[AutoMix] Beat This! DirectML unavailable (%s); "
                                     "falling back to CPU\n",
                             msg ? msg : "unknown");
            }
            else
            {
                used_dml = true;
                // Beat This! is exported with a dynamic time axis named "time".
                try
                {
                    opts.AddFreeDimensionOverrideByName("time", 1500);
                }
                catch (const std::exception &e)
                {
                    std::fprintf(stderr, "[AutoMix] Beat This! fixed-shape override: %s\n",
                                 e.what());
                }
            }
        }
#else
        if (want_dml && strict)
        {
            res.error = "DirectML is not compiled in this build (--require-gpu)";
            return res;
        }
#endif
        if (want_dml && strict && !used_dml)
        {
            if (res.error.empty())
                res.error = "Beat This! GPU session unavailable (--require-gpu)";
            return res;
        }
        if (want_dml && !used_dml)
            std::fprintf(stderr, "[AutoMix] Beat This! using CPU execution provider\n");
        const auto st0 = std::chrono::steady_clock::now();
#ifdef _WIN32
        const std::wstring wpath = std::filesystem::u8path(model_path).wstring();
        Ort::Session session(env, wpath.c_str(), opts);
#else
        Ort::Session session(env, model_path.c_str(), opts);
#endif
        const double load_sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - st0).count();
        Ort::AllocatorWithDefaultOptions alloc;
        std::vector<std::string> in_names, out_names;
        for (size_t i = 0; i < session.GetInputCount(); ++i)
        {
            auto name = session.GetInputNameAllocated(i, alloc);
            in_names.emplace_back(name.get());
        }
        for (size_t i = 0; i < session.GetOutputCount(); ++i)
        {
            auto name = session.GetOutputNameAllocated(i, alloc);
            out_names.emplace_back(name.get());
        }
        if (in_names.empty() || out_names.size() < 2)
        {
            res.error = "Beat model must have one input and beat/downbeat outputs";
            return res;
        }
        res.provider = used_dml ? "DirectML" : "CPU";
        std::fprintf(stderr, "[AutoMix] Beat This! model loaded provider=%s time=%.3fs\n",
                     res.provider.c_str(), load_sec);
        const int chunk_size = 1500;
        const int border = 6;
        const int step_frames = chunk_size - 2 * border;
        std::vector<int> starts;
        for (int start = -border; start < nframes - border; start += step_frames)
            starts.push_back(start);
        if (nframes > step_frames)
            starts.back() = nframes - (chunk_size - border);
        std::vector<float> beat_full((size_t)nframes, -1000.0f);
        std::vector<float> down_full((size_t)nframes, -1000.0f);
        std::vector<std::vector<float>> beat_chunks, down_chunks;
        beat_chunks.reserve(starts.size());
        down_chunks.reserve(starts.size());
        std::vector<float> input((size_t)chunk_size * (size_t)n_mels, 0.0f);
        std::vector<const char *> in_ptrs, out_ptrs;
        for (const auto &s : in_names)
            in_ptrs.push_back(s.c_str());
        for (const auto &s : out_names)
            out_ptrs.push_back(s.c_str());
        Ort::MemoryInfo mem =
            Ort::MemoryInfo::CreateCpu(OrtArenaAllocator, OrtMemTypeDefault);
        const std::array<int64_t, 3> shape = {1, (int64_t)chunk_size, (int64_t)n_mels};
        const auto run0 = std::chrono::steady_clock::now();
        double infer_sec = 0.0;
        for (int start : starts)
        {
            std::fill(input.begin(), input.end(), 0.0f);
            const int actual_start = std::max(0, start);
            const int actual_end = std::min(start + chunk_size, nframes);
            const int left_pad = std::max(0, -start);
            for (int f = actual_start; f < actual_end; ++f)
            {
                const int dst = left_pad + (f - actual_start);
                if (dst < 0 || dst >= chunk_size)
                    continue;
                std::memcpy(&input[(size_t)dst * (size_t)n_mels],
                            &logmel[(size_t)f * (size_t)n_mels],
                            (size_t)n_mels * sizeof(float));
            }
            std::vector<Ort::Value> inputs;
            inputs.push_back(Ort::Value::CreateTensor<float>(
                mem, input.data(), input.size(), shape.data(), shape.size()));
            const auto ti0 = std::chrono::steady_clock::now();
            std::vector<Ort::Value> outputs = session.Run(
                Ort::RunOptions{nullptr}, in_ptrs.data(), inputs.data(), inputs.size(),
                out_ptrs.data(), out_ptrs.size());
            infer_sec +=
                std::chrono::duration<double>(std::chrono::steady_clock::now() - ti0)
                    .count();
            if (outputs.size() < 2 || !outputs[0].IsTensor() || !outputs[1].IsTensor())
            {
                res.error = "Beat model returned missing outputs";
                return res;
            }
            auto read = [&](const Ort::Value &v, std::vector<float> &out) {
                auto info = v.GetTensorTypeAndShapeInfo();
                const size_t total = info.GetElementCount();
                out.resize(total);
                const float *ptr = v.GetTensorData<float>();
                std::memcpy(out.data(), ptr, total * sizeof(float));
            };
            std::vector<float> b, d;
            read(outputs[0], b);
            read(outputs[1], d);
            if ((int)b.size() < chunk_size)
                b.resize((size_t)chunk_size, -1000.0f);
            if ((int)d.size() < chunk_size)
                d.resize((size_t)chunk_size, -1000.0f);
            beat_chunks.push_back(std::move(b));
            down_chunks.push_back(std::move(d));
        }
        for (int ci = (int)starts.size() - 1; ci >= 0; --ci)
        {
            const int start = starts[(size_t)ci];
            const auto &b = beat_chunks[(size_t)ci];
            const auto &d = down_chunks[(size_t)ci];
            for (int j = border; j < chunk_size - border; ++j)
            {
                const int target = start + j;
                if (target < 0 || target >= nframes)
                    continue;
                beat_full[(size_t)target] = b[(size_t)j];
                down_full[(size_t)target] = d[(size_t)j];
            }
        }
        const double fps = 22050.0 / 441.0;
        postprocess_beat_logits(beat_full, down_full, nframes, fps, res.beats,
                                res.downbeats);
        if (res.beats.empty())
        {
            res.error = "Beat model produced no beats";
            return res;
        }
        if (res.downbeats.empty())
            for (size_t i = 0; i < res.beats.size(); i += 4)
                res.downbeats.push_back(res.beats[i]);
        std::vector<double> diffs;
        for (size_t i = 1; i < res.beats.size(); ++i)
        {
            const double d = res.beats[i] - res.beats[i - 1];
            if (d > 0.15 && d < 2.0)
                diffs.push_back(d);
        }
        if (!diffs.empty())
        {
            std::sort(diffs.begin(), diffs.end());
            const double med = diffs[diffs.size() / 2];
            if (med > 0.05)
                res.bpm = 60.0 / med;
            double sum = 0.0;
            for (double d : diffs)
                sum += d;
            const double mean = sum / (double)diffs.size();
            double var = 0.0;
            for (double d : diffs)
                var += (d - mean) * (d - mean);
            const double cv = std::sqrt(var / (double)diffs.size()) / std::max(1e-6, mean);
            res.confidence = clampd(1.0 - cv * 2.5, 0.35, 1.0);
        }
        const double total_sec =
            std::chrono::duration<double>(std::chrono::steady_clock::now() - run0)
                .count();
        std::fprintf(stderr,
                     "[AutoMix] Beat This! chunks=%zu provider=%s load=%.3fs infer=%.3fs "
                     "total=%.3fs beats=%zu downbeats=%zu bpm=%.2f\n",
                     starts.size(), res.provider.c_str(), load_sec, infer_sec, total_sec,
                     res.beats.size(), res.downbeats.size(), res.bpm);
        align::profile_add("beat_this_load", load_sec);
        align::profile_add("beat_this_infer", infer_sec);
        res.ok = true;
    }
    catch (const std::exception &e)
    {
        res.error = e.what();
    }
    return res;
}
#endif

void fill_vocal_bounds(MixAnalysis &a)
{
    if (!a.vocal_density.empty())
    {
        const size_t n = a.vocal_density.size();
        double first = -1.0, last = -1.0;
        for (size_t i = 0; i < n; ++i)
        {
            if (a.vocal_density[i] >= 0.12f)
            {
                if (first < 0.0)
                    first = (double)i;
                last = (double)i + 1.0;
            }
        }
        if (first >= 0.0)
        {
            a.first_vocal_sec = std::max(0.0, first);
            a.last_vocal_sec = std::min(a.duration_sec, last);
        }
        else
        {
            a.first_vocal_sec = -1.0;
            a.last_vocal_sec = -1.0;
        }
    }
}

void compute_sections(MixAnalysis &a, const std::vector<float> &samples)
{
    a.sections.clear();
    const double dur = a.duration_sec;
    if (dur < 8.0 || samples.empty())
        return;
    const int frames = std::max(4, (int)std::ceil(dur / 0.5));
    const int dim = 15;
    std::vector<float> feat((size_t)frames * (size_t)dim, 0.0f);
    (void)samples;
    const int fft_n = 2048;
    align::FftPlan plan((size_t)fft_n);
    std::vector<align::FftComplex> in((size_t)fft_n), out((size_t)fft_n),
        scratch((size_t)fft_n);
    std::vector<double> window((size_t)fft_n);
    for (int i = 0; i < fft_n; ++i)
        window[(size_t)i] =
            0.5 - 0.5 * std::cos(2.0 * kPi * (double)i / (double)(fft_n - 1));
    for (int f = 0; f < frames; ++f)
    {
        std::array<double, 12> chroma{};
        double mag_sum = 0.0, centroid = 0.0, flux = 0.0;
        const double t0 = (double)f * 0.5;
        for (int sub = 0; sub < 2; ++sub)
        {
            const size_t base =
                (size_t)std::max(0.0, (t0 + (double)sub * 0.25) * (double)kSampleRate);
            if (base + (size_t)fft_n > samples.size())
                continue;
            for (int i = 0; i < fft_n; ++i)
                in[(size_t)i] = align::FftComplex(
                    (double)samples[base + (size_t)i] * window[(size_t)i], 0.0);
            plan.transform(in.data(), out.data(), false, scratch);
            for (int b = 2; b < fft_n / 2; ++b)
            {
                const double freq = (double)b * (double)kSampleRate / (double)fft_n;
                const double mag2 = std::norm(out[(size_t)b]);
                const double mag = std::sqrt(mag2);
                mag_sum += mag;
                centroid += mag * freq;
                flux += std::fabs(mag - ((size_t)b < 16 ? 0.0 : 0.0));
                if (freq >= 65.0 && freq <= 2100.0 && mag2 > 1e-10)
                {
                    const double midi = 69.0 + 12.0 * std::log2(freq / 440.0);
                    int pc = (int)std::lround(midi) % 12;
                    if (pc < 0)
                        pc += 12;
                    chroma[(size_t)pc] += mag2;
                }
            }
        }
        double csum = 0.0;
        for (double v : chroma)
            csum += v;
        if (csum > 1e-12)
            for (int k = 0; k < 12; ++k)
                feat[(size_t)f * (size_t)dim + (size_t)k] = (float)(chroma[(size_t)k] / csum);
        const float energy =
            f < (int)a.energy_curve.size() ? a.energy_curve[(size_t)f] : 0.0f;
        const float vocal =
            !a.vocal_density.empty()
                ? a.vocal_density[(size_t)std::min((int)a.vocal_density.size() - 1,
                                                    (int)(t0))]
                : 0.0f;
        feat[(size_t)f * (size_t)dim + 12] = energy;
        feat[(size_t)f * (size_t)dim + 13] = vocal;
        feat[(size_t)f * (size_t)dim + 14] =
            mag_sum > 1e-12f ? (float)(centroid / (mag_sum * 11025.0)) : 0.0f;
    }
    // Normalize non-chroma features across time.
    for (int d = 12; d < dim; ++d)
    {
        double mean = 0.0, var = 0.0;
        for (int f = 0; f < frames; ++f)
            mean += feat[(size_t)f * (size_t)dim + (size_t)d];
        mean /= (double)frames;
        for (int f = 0; f < frames; ++f)
        {
            const double v = feat[(size_t)f * (size_t)dim + (size_t)d] - mean;
            var += v * v;
        }
        const double sd = std::sqrt(var / (double)frames);
        for (int f = 0; f < frames; ++f)
        {
            const double v = (double)feat[(size_t)f * (size_t)dim + (size_t)d] - mean;
            // Constant features carry no boundary information; zero them
            // instead of amplifying floating-point/quantisation noise.
            feat[(size_t)f * (size_t)dim + (size_t)d] =
                sd > 1e-3 * std::max(1.0, std::fabs(mean))
                    ? (float)(v / sd)
                    : 0.0f;
        }
    }
    // Unit-normalised frame features so cosine similarity is a plain dot
    // product during the checkerboard novelty scan.
    std::vector<double> normfeat((size_t)frames * (size_t)dim, 0.0);
    for (int f = 0; f < frames; ++f)
    {
        double ss = 0.0;
        for (int d = 0; d < dim; ++d)
        {
            const double v = feat[(size_t)f * (size_t)dim + (size_t)d];
            ss += v * v;
        }
        const double inv = 1.0 / (std::sqrt(ss) + 1e-9);
        for (int d = 0; d < dim; ++d)
            normfeat[(size_t)f * (size_t)dim + (size_t)d] =
                feat[(size_t)f * (size_t)dim + (size_t)d] * inv;
    }
    const int G = 8;
    std::vector<double> novelty((size_t)frames, 0.0);
    double max_nov = 0.0;
    // Foote checkerboard kernel: positive inside the same half-window,
    // negative across the boundary, Gaussian weighted. Its response peaks
    // where the texture/harmony changes (verse->chorus, drop, breakdown).
    for (int i = G; i < frames - G; ++i)
    {
        double val = 0.0;
        double wsum = 0.0;
        for (int u = -G; u <= G; ++u)
        {
            if (u == 0)
                continue;
            for (int v = -G; v <= G; ++v)
            {
                if (v == 0)
                    continue;
                const double w =
                    std::exp(-(double)(u * u + v * v) / (2.0 * 16.0));
                const double sign = ((u < 0) == (v < 0)) ? 1.0 : -1.0;
                const double *a = &normfeat[(size_t)(i + u) * (size_t)dim];
                const double *b = &normfeat[(size_t)(i + v) * (size_t)dim];
                double dot = 0.0;
                for (int d = 0; d < dim; ++d)
                    dot += a[d] * b[d];
                val += sign * w * dot;
                wsum += w;
            }
        }
        novelty[(size_t)i] = std::max(0.0, val / std::max(1e-9, wsum));
        max_nov = std::max(max_nov, novelty[(size_t)i]);
    }
    double mean = 0.0, var = 0.0;
    for (double v : novelty)
        mean += v;
    mean /= (double)frames;
    for (double v : novelty)
        var += (v - mean) * (v - mean);
    const double sd = std::sqrt(var / (double)frames);
    std::vector<double> bounds;
    bounds.push_back(a.trim_start_sec > 0.0 ? a.trim_start_sec : 0.0);
    double last_b = bounds.front();
    for (int i = G; i < frames - G; ++i)
    {
        const double t = (double)i * 0.5;
        if (t < a.trim_start_sec + 2.0 || t > a.trim_end_sec - 2.0)
            continue;
        const double thr =
            std::max(mean + 0.55 * sd, std::max(0.15 * max_nov, 0.02));
        if (max_nov < 0.02 || novelty[(size_t)i] < thr)
            continue;
        if (novelty[(size_t)i] < novelty[(size_t)(i - 1)] ||
            novelty[(size_t)i] < novelty[(size_t)(i + 1)])
            continue;
        if (t - last_b < 8.0)
            continue;
        double snapped = t;
        if (!a.downbeat_times.empty())
        {
            double best_d = 1e9;
            for (double db : a.downbeat_times)
            {
                if (db < a.trim_start_sec || db > a.trim_end_sec)
                    continue;
                const double d = std::fabs(db - t);
                if (d < best_d && d <= 1.6)
                {
                    best_d = d;
                    snapped = db;
                }
            }
        }
        if (snapped > last_b + 4.0 && snapped < a.trim_end_sec - 2.0)
        {
            bounds.push_back(snapped);
            last_b = snapped;
        }
    }
    if (bounds.size() > 1 && a.trim_end_sec - bounds.back() < 4.0)
        bounds.pop_back();
    bounds.push_back(a.trim_end_sec > 0.0 ? a.trim_end_sec : dur);
    for (size_t i = 0; i + 1 < bounds.size(); ++i)
    {
        MixSection sec;
        sec.start_sec = bounds[i];
        sec.end_sec = bounds[i + 1];
        if (sec.end_sec <= sec.start_sec)
            continue;
        const int f0 = std::clamp((int)(sec.start_sec / 0.5), 0, frames - 1);
        const int f1 = std::clamp((int)(sec.end_sec / 0.5), f0 + 1, frames);
        double e = 0.0, vsum = 0.0;
        double nov = 0.0;
        for (int f = f0; f < f1; ++f)
        {
            e += f < (int)a.energy_curve.size() ? a.energy_curve[(size_t)f] : 0.0;
            if (!a.vocal_density.empty())
                vsum += a.vocal_density[(size_t)std::min(
                    (int)a.vocal_density.size() - 1, f * 2)];
            nov = std::max(nov, novelty[(size_t)std::clamp(f, 0, frames - 1)]);
        }
        sec.energy = (float)(e / (double)std::max(1, f1 - f0));
        sec.novelty = max_nov > 1e-9 ? (float)(nov / max_nov) : 0.0f;
        if (i == 0)
            sec.label_hint = "intro";
        else if (i + 2 == bounds.size())
            sec.label_hint = "outro";
        else if (sec.energy < 0.45f)
            sec.label_hint = "breakdown";
        else
            sec.label_hint = "body";
        a.sections.push_back(std::move(sec));
    }
}

void compute_mix_cues(MixAnalysis &a, const std::vector<float> &samples)
{
    (void)samples;
    const double dur = a.duration_sec;
    const double in_floor = a.trim_start_sec;
    const double in_ceiling = std::max(in_floor, a.trim_end_sec);
    auto nearest_bar = [&](double target, double lo, double hi) -> double {
        double best = clampd(target, lo, hi);
        double best_d = 1e9;
        const auto &grid = !a.downbeat_times.empty() ? a.downbeat_times : a.beat_times;
        for (double t : grid)
        {
            if (t < lo - 0.05 || t > hi + 0.05)
                continue;
            const double d = std::fabs(t - target);
            if (d < best_d)
            {
                best_d = d;
                best = t;
            }
        }
        return clampd(best, lo, hi);
    };

    // Mix-in: never cut off a first verse. If vocals begin immediately (or
    // within the first couple of seconds), start at trim_start; otherwise snap
    // to a bar-1 groove before the first vocal entry.
    if (a.first_vocal_sec >= 0.0 &&
        a.first_vocal_sec <= a.trim_start_sec + 2.5)
    {
        a.mix_in_sec = a.trim_start_sec;
    }
    else if (a.first_vocal_sec >= 0.0)
    {
        const double latest = std::min(a.trim_end_sec - 0.5, a.first_vocal_sec - 0.25);
        const double earliest = a.trim_start_sec;
        if (latest > earliest + 0.5)
            a.mix_in_sec = nearest_bar(earliest, earliest, latest);
        else
            a.mix_in_sec = a.trim_start_sec;
    }
    else
    {
        double snap = a.trim_start_sec;
        const auto &grid = !a.downbeat_times.empty() ? a.downbeat_times : a.beat_times;
        for (double t : grid)
        {
            if (t >= a.trim_start_sec - 0.05)
            {
                snap = std::max(a.trim_start_sec, t);
                break;
            }
        }
        const double max_in =
            a.trim_start_sec + std::max(8.0, (a.trim_end_sec - a.trim_start_sec) * 0.25);
        if (snap > max_in)
            snap = a.trim_start_sec;
        a.mix_in_sec = clampd(snap, 0.0, std::max(0.0, dur - 0.1));
    }

    // Mix-out: prefer the fade after the last high-energy hook or a
    // breakdown/outro phrase boundary; never chop the last chorus just after
    // vocals have entered toward the end.
    double candidate = std::max(a.trim_start_sec + 8.0, a.trim_end_sec - 12.0);
    if (!a.energy_curve.empty())
    {
        float peak = 0.0f;
        for (float v : a.energy_curve)
            peak = std::max(peak, v);
        if (peak > 1e-5f)
        {
            const float high = peak * 0.55f;
            int last_high = -1;
            for (int i = (int)a.energy_curve.size() - 1; i >= 0; --i)
                if (a.energy_curve[(size_t)i] >= high)
                {
                    last_high = i;
                    break;
                }
            if (last_high >= 0)
                candidate = ((double)last_high + 0.5) * 0.5;
        }
    }
    // Prefer a section boundary near the candidate when present.
    if (!a.sections.empty())
    {
        double best = candidate, best_d = 1e9;
        for (const MixSection &sec : a.sections)
        {
            if (sec.start_sec < a.trim_start_sec + 4.0 || sec.end_sec > in_ceiling)
                continue;
            const double d = std::fabs(sec.start_sec - candidate);
            if (d < best_d && d <= 12.0)
            {
                best_d = d;
                best = sec.start_sec;
            }
        }
        candidate = best;
    }
    const double upper = std::max(in_floor + 1.0, a.trim_end_sec - 2.0);
    candidate = clampd(candidate, in_floor + 1.0, upper);
    candidate = nearest_bar(candidate, in_floor + 0.5, upper);
    if (a.last_vocal_sec >= 0.0 && a.last_vocal_sec < a.trim_end_sec - 2.0 &&
        candidate < a.last_vocal_sec)
    {
        candidate = nearest_bar(a.last_vocal_sec + 0.25, in_floor + 0.5, upper);
    }
    if (candidate > a.trim_end_sec - 1.5)
        candidate = std::max(in_floor + 0.5, a.trim_end_sec - 2.0);
    a.mix_out_sec = clampd(candidate, 0.0, std::max(0.0, dur - 0.5));
    if (a.mix_out_sec <= a.mix_in_sec + 1.0)
        a.mix_out_sec = clampd(std::max(a.mix_in_sec + 2.0, dur - 2.0), 0.0,
                               std::max(0.0, dur - 0.5));
}

void try_vocal_density(MixAnalysis &a, const std::string &audio_path,
                       const std::string &audio_fp)
{
    const std::string models_dir = align::default_models_dir();
    std::vector<std::string> models;
    const align::ModelFilesStatus mfs = align::detect_model_files(models_dir);
    if (!mfs.vocal_model.empty())
        models.push_back(mfs.vocal_model);
    std::error_code ec;
    for (const auto &it : std::filesystem::directory_iterator(models_dir, ec))
    {
        if (ec)
            break;
        if (!it.is_regular_file(ec) || it.path().extension() != ".onnx")
            continue;
        std::string name = it.path().filename().string();
        for (char &c : name)
            c = (char)std::tolower((unsigned char)c);
        if (name.find("kara") != std::string::npos ||
            name.find("align") != std::string::npos ||
            name.find("mms") != std::string::npos ||
            name.find("wav2vec") != std::string::npos ||
            name.find("beat") != std::string::npos)
            continue;
        if (name.find("vocal") != std::string::npos ||
            name.find("mdx") != std::string::npos ||
            name.find("separat") != std::string::npos)
            models.push_back(it.path().string());
    }
    const std::string cache_dir = align::default_align_cache_dir();
    for (const std::string &model : models)
    {
        const std::string key = align::make_stem_cache_key(
            audio_fp, align::model_id(model), "none", align::kCacheSchemaVersion);
        const std::string path = align::vocal_stem_path(cache_dir, key);
        std::vector<float> stem, rms;
        int hop = 160;
        std::string err;
        if (!align::read_vocal_stem(path, stem, rms, hop, err) || stem.empty())
            continue;
        const double dur = (double)stem.size() / (double)align::kAlignSampleRate;
        const int seconds = std::max(1, (int)std::ceil(dur));
        a.vocal_density.assign((size_t)seconds, 0.0f);
        float peak = 0.0f;
        for (int s = 0; s < seconds; ++s)
        {
            const size_t b = (size_t)s * (size_t)align::kAlignSampleRate;
            const size_t e = std::min(stem.size(), b + (size_t)align::kAlignSampleRate);
            if (b >= e)
                continue;
            double sum = 0.0;
            for (size_t i = b; i < e; ++i)
                sum += (double)stem[i] * (double)stem[i];
            const float v = (float)std::sqrt(sum / (double)(e - b));
            a.vocal_density[(size_t)s] = v;
            peak = std::max(peak, v);
        }
        if (peak > 1e-6f)
            for (float &v : a.vocal_density)
                v = (float)clampd((double)v / (double)peak, 0.0, 1.0);
        break;
    }
    (void)audio_path;
}

} // namespace

bool analyze_audio(const AnalyzeOptions &options, MixAnalysis &out,
                   const AnalyzeProgress &progress, std::string &error)
{
    error.clear();
    out = MixAnalysis{};
    if (options.audio_path.empty())
    {
        error = "Missing --audio path";
        return false;
    }
    std::error_code ec;
    if (!std::filesystem::is_regular_file(options.audio_path, ec))
    {
        error = "Audio file not found: " + options.audio_path;
        return false;
    }
    const std::string fp = align::audio_fingerprint(options.audio_path);
    std::string beat_backend = options.beat_backend;
    for (char &c : beat_backend)
        c = (char)std::tolower((unsigned char)c);
    const bool want_dsp = beat_backend == "dsp" || beat_backend == "builtin" ||
                          beat_backend == "off";
    std::string beat_model = options.beat_model.empty()
                                 ? default_beat_model_path()
                                 : options.beat_model;
    if (want_dsp)
        beat_model.clear();
    if (options.require_gpu)
    {
        if (want_dsp)
        {
            error = "--require-gpu rejects --beat-backend dsp";
            return false;
        }
        if (beat_model.empty() || !std::filesystem::is_regular_file(beat_model, ec))
        {
            error = "--require-gpu requires a Beat This! model file";
            return false;
        }
        std::string ep_l = options.ep;
        for (char &c : ep_l)
            c = (char)std::tolower((unsigned char)c);
        if (!(ep_l.empty() || ep_l == "auto" || ep_l == "dml"))
        {
            error = "--require-gpu rejects --ep " + options.ep;
            return false;
        }
    }
    const std::string beat_id = beat_model_id_for(beat_model);
    const std::string cache_path =
        mix_cache_path(fp, beat_id);
    // --require-gpu must actually exercise the GPU path; never satisfy it
    // from a cached sidecar without running DirectML.
    if (!options.force && !options.require_gpu)
    {
        const std::string text = read_all(cache_path);
        if (!text.empty())
        {
            MixAnalysis cached;
            std::string perr;
            if (parse_mix_analysis_json(text, cached, perr) &&
                cached.schema_version == kSchemaVersion &&
                cached.analyzer_schema_version == kAnalyzerSchemaVersion &&
                cached.audio_fingerprint == fp)
            {
                out = cached;
                if (!options.out_path.empty())
                {
                    std::string werr;
                    if (!save_mix_analysis_json(options.out_path, out, werr))
                    {
                        error = werr;
                        return false;
                    }
                }
                if (progress)
                    progress("Cached", 100);
                return true;
            }
        }
    }
    if (progress)
        progress("Decoding audio", 10);
    std::vector<float> samples;
    if (!align::decode_mono_16k(options.audio_path, samples, error))
        return false;
    if (samples.empty())
    {
        error = "Decoded audio is empty";
        return false;
    }
    const double dur = (double)samples.size() / (double)kSampleRate;
    if (dur > kMaxAnalysisSeconds)
    {
        error = "Audio is longer than the 15-minute AutoMix analysis cap";
        return false;
    }
    out.schema_version = kSchemaVersion;
    out.analyzer_schema_version = kAnalyzerSchemaVersion;
    out.audio_fingerprint = fp;
    out.duration_sec = dur;

    if (progress)
        progress("Analyzing energy", 25);
    // 50 ms RMS envelope.
    const int hop50 = kSampleRate / 20;
    std::vector<float> rms;
    align::compute_rms_envelope(samples, hop50, rms);
    float peak_rms = 0.0f;
    for (float v : rms)
        peak_rms = std::max(peak_rms, v);
    int first_active = -1, last_active = -1;
    const float noise_threshold = std::max(0.0012f, peak_rms * 0.03f);
    if (peak_rms > 1e-5f)
    {
        for (int i = 0; i < (int)rms.size(); ++i)
            if (rms[(size_t)i] >= noise_threshold)
            {
                first_active = i;
                break;
            }
        for (int i = (int)rms.size() - 1; i >= 0; --i)
            if (rms[(size_t)i] >= noise_threshold)
            {
                last_active = i;
                break;
            }
    }
    if (first_active >= 0 && last_active >= first_active)
    {
        out.trim_start_sec = clampd((double)first_active * 0.05 - 0.08, 0.0, dur);
        out.trim_end_sec =
            clampd(((double)last_active + 1.0) * 0.05 + 0.12, 0.0, dur);
        if (out.trim_end_sec - out.trim_start_sec < 1.0)
        {
            out.trim_start_sec = 0.0;
            out.trim_end_sec = dur;
        }
    }
    else
    {
        out.trim_start_sec = 0.0;
        out.trim_end_sec = dur;
    }
    // Coarse 0.5 s energy curve normalized 0..1.
    const int bins = std::max(1, (int)std::ceil(dur / 0.5));
    out.energy_curve.assign((size_t)bins, 0.0f);
    float max_energy = 0.0f;
    for (int b = 0; b < bins; ++b)
    {
        const size_t s0 = (size_t)((double)b * 0.5 * kSampleRate);
        const size_t s1 = std::min(samples.size(), (size_t)((double)(b + 1) * 0.5 * kSampleRate));
        if (s0 >= s1)
            continue;
        double sum = 0.0;
        for (size_t i = s0; i < s1; ++i)
            sum += (double)samples[i] * (double)samples[i];
        const float v = (float)std::sqrt(sum / (double)(s1 - s0));
        out.energy_curve[(size_t)b] = v;
        max_energy = std::max(max_energy, v);
    }
    if (max_energy > 1e-6f)
        for (float &v : out.energy_curve)
            v = (float)clampd((double)v / (double)max_energy, 0.0, 1.0);

    if (progress)
        progress("Estimating key", 45);
    KeyResult key = estimate_key(samples, out.trim_start_sec, out.trim_end_sec);
    out.key = key.key;
    out.camelot = key.camelot;
    out.key_source = "builtin-chroma";

    if (progress)
        progress("Tracking tempo and beats", 60);
    TempoResult tempo = estimate_tempo(samples, out.trim_start_sec, out.trim_end_sec, dur);
    out.bpm = tempo.bpm;
    out.bpm_confidence = tempo.confidence;
    out.beat_times = std::move(tempo.beats);
    out.downbeat_times = std::move(tempo.downbeats);
    out.beat_source = "builtin-dsp";
#ifdef CROSSFADE_ENABLE_ONNX_SYNC
    if (!beat_model.empty() && std::filesystem::is_regular_file(beat_model, ec))
    {
        if (progress)
            progress("Beat This! ONNX", 75);
        BeatOnnxResult br = run_beat_this_onnx(beat_model, samples, options);
        if (br.ok && !br.beats.empty())
        {
            out.beat_times = std::move(br.beats);
            out.downbeat_times = std::move(br.downbeats);
            out.beat_source = "beat-this-onnx";
            if (br.bpm > 0.0)
                out.bpm = br.bpm;
            out.bpm_confidence = std::max(0.55, br.confidence);
        }
        else
        {
            if (options.require_gpu && !br.error.empty())
            {
                error = "Beat This! GPU analysis failed: " + br.error;
                return false;
            }
            std::fprintf(stderr, "[AutoMix] Beat This! fallback to DSP: %s\n",
                         br.error.c_str());
        }
    }
    else if (!want_dsp && !beat_model.empty())
    {
        std::fprintf(stderr, "[AutoMix] Beat This! model missing (%s); using DSP\n",
                     beat_model.c_str());
    }
#else
    (void)beat_model;
#endif
    if (beat_model.empty() && !want_dsp)
    {
        std::fprintf(stderr, "[AutoMix] no Beat This! model configured; using built-in DSP\n");
    }

    if (progress)
        progress("Cue points", 88);
    try_vocal_density(out, options.audio_path, fp);
    fill_vocal_bounds(out);
    compute_sections(out, samples);
    compute_mix_cues(out, samples);

    if (!save_mix_analysis_json(cache_path, out, error))
        return false;
    if (!options.out_path.empty() &&
        options.out_path != cache_path &&
        !save_mix_analysis_json(options.out_path, out, error))
        return false;
    if (progress)
        progress("Done", 100);
    return true;
}
} // namespace automix
