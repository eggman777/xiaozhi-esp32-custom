#include "sound_direction.h"

#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>

namespace {

// 300 Hz high-pass followed by a 3 kHz low-pass (RBJ, Q = 0.707, fs = 24 kHz).
//
// The band limit is not cosmetic. On this board a clap puts most of its energy
// into a resonance near 4 kHz, one period of which is exactly 6 samples, while
// the physical time difference between the two mics peaks at about 2.8 samples.
// The two peaks of the correlation then sit a full period apart and are almost
// equally strong, so the sign of the measured delay flips at random. Cutting
// everything above 3 kHz moves the second peak outside the search range and
// leaves one unambiguous maximum. Speech is dominated by energy below 1 kHz and
// is unaffected.
struct Coef {
    float b0, b1, b2, a1, a2;
};

constexpr Coef kChain[SoundDirection::kBiquads] = {
    {0.945975f, -1.891952f, 0.945975f, -1.888996f, 0.894871f},            // HP 300 Hz
    {0.09763107f, 0.19526215f, 0.09763107f, -0.94280905f, 0.33333333f},   // LP 3 kHz
};

// +1 if a sound on the left arrives at TDM slot 0 first. Calibrated on hardware.
constexpr float kSign = -1.0f;

// Level that counts as "a sound started", in raw sample counts.
constexpr float kOnsetRms = 220.0f;
// Reads to ignore after an event, so one syllable is one event.
constexpr int kCooldownReads = 20;
// Delay, in samples, produced by a source at +-90 degrees. Measured on hardware:
// side speech lands at 0.5-0.9 samples while frontal speech stays under 0.3, so
// the useful range is about one sample, not the 2.8 that the mic spacing allows.
constexpr float kFullScaleSamples = 1.0f;
// Below this normalised direction the source counts as "in front" and nothing
// happens; the eyes should not twitch at every sound in the room.
constexpr float kDeadZone = 0.28f;
// Minimum correlation peak for the estimate to be trusted at all.
constexpr float kMinPeak = 0.55f;
// Raw rms that maps to full loudness. Ordinary speech at 25cm reads 200-400 on
// this board, so a few thousand would only ever be reached by shouting.
constexpr float kFullScaleLevel = 1500.0f;

}  // namespace

SoundDirection& SoundDirection::GetInstance()
{
    static SoundDirection instance;
    return instance;
}

void SoundDirection::SetEnabled(bool on)
{
    enabled_.store(on, std::memory_order_relaxed);
}

void SoundDirection::NotifySpeakerActive(int frames)
{
    if (frames <= 0) {
        return;
    }
    // Duration of the block just queued, plus a tail for the room to settle.
    constexpr int kSampleRate = 24000;
    constexpr int64_t kTailUs = 200000;
    const int64_t block_us = static_cast<int64_t>(frames) * 1000000 / kSampleRate;
    const int64_t until = esp_timer_get_time() + block_us + kTailUs;
    if (until > quiet_until_us_.load(std::memory_order_relaxed)) {
        quiet_until_us_.store(until, std::memory_order_relaxed);
    }
}

bool SoundDirection::Take(float& dir, float& level)
{
    if (!pending_.exchange(false, std::memory_order_acquire)) {
        return false;
    }
    dir = dir_.load(std::memory_order_relaxed);
    level = level_.load(std::memory_order_relaxed);
    return true;
}

void SoundDirection::Feed(const int16_t* interleaved, int frames)
{
    if (interleaved == nullptr || frames <= 0) {
        return;
    }
    if (!enabled_.load(std::memory_order_relaxed)) {
        return;
    }
    if (esp_timer_get_time() < quiet_until_us_.load(std::memory_order_relaxed)) {
        // The speaker is still sounding. Drop the partial window so the first
        // real syllable after it starts from a clean attack instead of inheriting
        // the tail of the device's own voice.
        armed_ = true;
        fill_ = 0;
        prev_rms_ = 0.0f;
        return;
    }
    if (cooldown_ > 0) {
        --cooldown_;
    }

    float sum = 0.0f;
    for (int i = 0; i < frames; ++i) {
        const float v = static_cast<float>(interleaved[2 * i]);
        sum += v * v;
    }
    const float rms = std::sqrt(sum / static_cast<float>(frames));

    // Rising crossing of an absolute level rather than a frame-to-frame ratio: a
    // clap jumps, but a spoken syllable ramps up slowly and never multiplied
    // anything by six between two 10ms reads.
    if (armed_ && cooldown_ == 0 && rms > kOnsetRms && prev_rms_ < kOnsetRms) {
        armed_ = false;
        fill_ = 0;
        onset_rms_ = rms;
    }
    prev_rms_ = rms;

    const bool capturing = !armed_;
    for (int i = 0; i < frames; ++i) {
        const int dst = fill_ + i;
        for (int c = 0; c < 2; ++c) {
            float x = static_cast<float>(interleaved[2 * i + c]);
            for (int b = 0; b < SoundDirection::kBiquads; ++b) {
                const Coef& q = kChain[b];
                float& z1 = bq_[c].z1[b];
                float& z2 = bq_[c].z2[b];
                const float y = q.b0 * x + z1;
                z1 = q.b1 * x - q.a1 * y + z2;
                z2 = q.b2 * x - q.a2 * y;
                x = y;
            }
            if (capturing && dst < kWindow) {
                win_[c][dst] = x;
            }
        }
    }

    if (armed_) {
        return;
    }

    fill_ += frames;
    if (fill_ >= kWindow) {
        Analyze();
        armed_ = true;
        cooldown_ = kCooldownReads;
    }
}

void SoundDirection::Analyze()
{
    // Skip the warm-up: the filter starts from whatever state the previous sound
    // left behind, and its transient would otherwise sit on top of the attack.
    constexpr int n = kWindow - kWarmup;
    const float* a = win_[0] + kWarmup;
    const float* b = win_[1] + kWarmup;

    float ma = 0.0f, mb = 0.0f;
    for (int i = 0; i < n; ++i) {
        ma += a[i];
        mb += b[i];
    }
    ma /= n;
    mb /= n;

    float ea = 0.0f, eb = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float da = a[i] - ma;
        const float db = b[i] - mb;
        ea += da * da;
        eb += db * db;
    }
    const float den = std::sqrt(ea * eb);
    if (den < 1.0f) {
        return;
    }

    float corr[2 * kMaxLag + 1];
    int best_lag = 0;
    float best = -2.0f;
    for (int lag = -kMaxLag; lag <= kMaxLag; ++lag) {
        const int lo = lag < 0 ? -lag : 0;
        const int hi = n - (lag > 0 ? lag : 0);
        float num = 0.0f;
        for (int i = lo; i < hi; ++i) {
            num += (a[i] - ma) * (b[i + lag] - mb);
        }
        const float v = num / den;
        corr[lag + kMaxLag] = v;
        if (v > best) {
            best = v;
            best_lag = lag;
        }
    }

    float sub = static_cast<float>(best_lag);
    if (best_lag > -kMaxLag && best_lag < kMaxLag) {
        const float y0 = corr[best_lag - 1 + kMaxLag];
        const float y1 = corr[best_lag + kMaxLag];
        const float y2 = corr[best_lag + 1 + kMaxLag];
        const float d = y0 - 2.0f * y1 + y2;
        if (std::fabs(d) > 1e-6f) {
            sub = static_cast<float>(best_lag) + 0.5f * (y0 - y2) / d;
        }
    }

    if (best < kMinPeak) {
        return;
    }

    // Sign convention: a sound on the left reaches the left-hand mic first. Which
    // TDM slot that is depends on the mic wiring, hence the single sign constant.
    const float dir = kSign * (sub / kFullScaleSamples);
    if (std::fabs(dir) < kDeadZone) {
        return;
    }

    dir_.store(std::max(-1.0f, std::min(1.0f, dir)), std::memory_order_relaxed);
    level_.store(std::max(0.0f, std::min(1.0f, onset_rms_ / kFullScaleLevel)),
                 std::memory_order_relaxed);
    pending_.store(true, std::memory_order_release);

    ESP_LOGI("SoundDir", "dir=%+.2f sub=%+.2f lag=%+d peak=%.3f rms=%.0f", dir, sub, best_lag,
             best, onset_rms_);
}
