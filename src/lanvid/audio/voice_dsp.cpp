#include "audio/voice_dsp.hpp"

#include <algorithm>
#include <cmath>

namespace lv {

namespace {
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr int kChimeTone1Samples = 4080;  // 85 ms @ 48 kHz (880 Hz A5)
constexpr int kChimeTone2Samples = 5280;  // 110 ms @ 48 kHz (1174.66 Hz D6)
constexpr int kChimeTotalSamples = kChimeTone1Samples + kChimeTone2Samples;
constexpr int kGateHoldSamples = 9600;    // 200 ms hold

inline float db_to_linear(float db) noexcept {
    if (db <= -120.0f) return 0.0f;
    return std::pow(10.0f, db / 20.0f);
}

inline float linear_to_dbfs(float peak) noexcept {
    if (peak <= 1e-6f) return -120.0f;
    return std::max(-120.0f, 20.0f * std::log10(peak));
}
}  // namespace

VoiceDsp::VoiceDsp() noexcept {
    // 160 Hz 2nd-order Butterworth High-Pass Filter @ 48 kHz (removes rumble/wind/hum)
    {
        const float w0 = kTwoPi * 160.0f / float(kSampleRate);
        const float c = std::cos(w0);
        const float s = std::sin(w0);
        const float alpha = s / (2.0f * 0.70710678f);
        const float a0 = 1.0f + alpha;
        hpf_160_.b0 = ((1.0f + c) * 0.5f) / a0;
        hpf_160_.b1 = -(1.0f + c) / a0;
        hpf_160_.b2 = ((1.0f + c) * 0.5f) / a0;
        hpf_160_.a1 = (-2.0f * c) / a0;
        hpf_160_.a2 = (1.0f - alpha) / a0;
    }
    // 2.8 kHz Peaking Presence EQ (+3.0 dB, Q=1.2) for broadcast speech intelligibility
    {
        const float w0 = kTwoPi * 2800.0f / float(kSampleRate);
        const float c = std::cos(w0);
        const float s = std::sin(w0);
        const float A = std::pow(10.0f, 3.0f / 40.0f);
        const float alpha = s / (2.0f * 1.2f);
        const float a0 = 1.0f + alpha / A;
        presence_2k8_.b0 = (1.0f + alpha * A) / a0;
        presence_2k8_.b1 = (-2.0f * c) / a0;
        presence_2k8_.b2 = (1.0f - alpha * A) / a0;
        presence_2k8_.a1 = (-2.0f * c) / a0;
        presence_2k8_.a2 = (1.0f - alpha / A) / a0;
    }
}

void VoiceDsp::reset() noexcept {
    env_ = 0.0f;
    gate_gain_ = 1.0f;
    hold_samples_ = 0;
    chime_pos_ = 0;
    chime_phase_ = 0.0f;
    hpf_160_.reset();
    presence_2k8_.reset();
    gate_open_.store(false, std::memory_order_relaxed);
    chime_remaining_.store(0, std::memory_order_relaxed);
    mic_ns_.reset();
}

void VoiceDsp::set_speech_clarity(bool enabled) noexcept {
    speech_clarity_.store(enabled, std::memory_order_relaxed);
}

void VoiceDsp::set_mic_gain(float gain) noexcept {
    mic_gain_.store(std::clamp(gain, 0.0f, 2.0f), std::memory_order_relaxed);
}

void VoiceDsp::set_noise_gate(bool enabled, float threshold_db) noexcept {
    const float th = std::clamp(threshold_db, -70.0f, -10.0f);
    gate_open_lin_.store(db_to_linear(th), std::memory_order_relaxed);
    gate_close_lin_.store(db_to_linear(th - 6.0f), std::memory_order_relaxed);
    gate_enabled_.store(enabled, std::memory_order_relaxed);
}

void VoiceDsp::set_noise_suppressor(bool enabled, float intensity) noexcept {
    mic_ns_.set_enabled(enabled);
    mic_ns_.set_intensity(intensity);
}

void VoiceDsp::trigger_chime() noexcept {
    chime_remaining_.store(kChimeTotalSamples, std::memory_order_release);
}

bool VoiceDsp::is_chime_active() const noexcept {
    return chime_remaining_.load(std::memory_order_acquire) > 0;
}

float VoiceDsp::process_mic(float* samples, int frames, bool mic_live,
                            bool& out_gate_open, bool& out_chime_active) noexcept {
    if (!samples || frames <= 0) {
        out_gate_open = false;
        out_chime_active = false;
        return -120.0f;
    }

    const float gain = mic_gain_.load(std::memory_order_relaxed);
    const bool use_gate = gate_enabled_.load(std::memory_order_relaxed);
    const float open_th = gate_open_lin_.load(std::memory_order_relaxed);
    const float close_th = gate_close_lin_.load(std::memory_order_relaxed);

    constexpr float kEnvAttack = 0.020f;
    constexpr float kEnvRelease = 0.0008f;
    constexpr float kGainAttack = 0.025f;
    constexpr float kGainRelease = 0.0012f;

    int rem = chime_remaining_.load(std::memory_order_acquire);
    if (rem == kChimeTotalSamples) {
        chime_pos_ = 0;
        chime_phase_ = 0.0f;
    }
    const bool chime_now = (rem > 0);

    // Stage 1: Mic input gain + Speech Clarity EQ (160 Hz HPF + 2.8 kHz presence) + STFT NR
    const bool use_clarity = speech_clarity_.load(std::memory_order_relaxed);
    if (gain != 1.0f || use_clarity) {
        for (int i = 0; i < frames; ++i) {
            float v = samples[i] * gain;
            if (use_clarity) {
                v = presence_2k8_.process(hpf_160_.process(v));
            }
            samples[i] = v;
        }
    }
    mic_ns_.process(samples, frames);

    float meter_peak = 0.0f;
    bool open_state = gate_open_.load(std::memory_order_relaxed);

    for (int i = 0; i < frames; ++i) {
        float x = samples[i];
        const float ax = std::fabs(x);
        const float coeff = (ax > env_) ? kEnvAttack : kEnvRelease;
        env_ += (ax - env_) * coeff;

        if (!use_gate) {
            open_state = true;
            gate_gain_ = 1.0f;
        } else {
            if (env_ >= open_th) {
                open_state = true;
                hold_samples_ = kGateHoldSamples;
            } else if (open_state) {
                if (hold_samples_ > 0) {
                    --hold_samples_;
                } else if (env_ < close_th) {
                    open_state = false;
                }
            }
            const float target_g = open_state ? 1.0f : 0.0f;
            const float gc = (target_g > gate_gain_) ? kGainAttack : kGainRelease;
            gate_gain_ += (target_g - gate_gain_) * gc;
            if (gate_gain_ < 1e-4f && !open_state) gate_gain_ = 0.0f;
            x *= gate_gain_;
        }

        // Measure live mic VU before muting for PTT-off chime-only transmit
        meter_peak = std::max(meter_peak, std::fabs(x));
        if (!mic_live) {
            x = 0.0f;
        }

        if (rem > 0) {
            const bool first_tone = (chime_pos_ < kChimeTone1Samples);
            const float freq = first_tone ? 880.0f : 1174.66f;
            const int seg_pos = first_tone ? chime_pos_ : (chime_pos_ - kChimeTone1Samples);
            const int seg_len = first_tone ? kChimeTone1Samples : kChimeTone2Samples;
            float env_c = 1.0f;
            constexpr int kRamp = 384;
            if (seg_pos < kRamp) env_c = float(seg_pos) / float(kRamp);
            else if (seg_pos > seg_len - kRamp) env_c = float(seg_len - seg_pos) / float(kRamp);
            const float tone = std::sin(chime_phase_) * 0.28f * std::clamp(env_c, 0.0f, 1.0f);
            chime_phase_ += kTwoPi * freq / float(kSampleRate);
            if (chime_phase_ >= kTwoPi) chime_phase_ -= kTwoPi;
            x += tone;
            ++chime_pos_;
            --rem;
        }

        if (x > 0.92f) x = 0.92f + 0.08f * std::tanh((x - 0.92f) * 8.0f);
        else if (x < -0.92f) x = -0.92f + 0.08f * std::tanh((x + 0.92f) * 8.0f);

        samples[i] = std::clamp(x, -1.0f, 1.0f);
        if (chime_now) {
            meter_peak = std::max(meter_peak, std::fabs(samples[i]));
        }
    }

    if (chime_now) {
        chime_remaining_.store(std::max(0, rem), std::memory_order_release);
    }
    gate_open_.store(open_state, std::memory_order_relaxed);
    out_gate_open = open_state;
    out_chime_active = chime_now;
    return linear_to_dbfs(meter_peak);
}

bool VoiceDsp::synthesize_chime_only(float* out_samples, int frames) noexcept {
    if (!out_samples || frames <= 0) return false;
    int rem = chime_remaining_.load(std::memory_order_acquire);
    if (rem <= 0) return false;
    if (rem == kChimeTotalSamples) {
        chime_pos_ = 0;
        chime_phase_ = 0.0f;
    }

    for (int i = 0; i < frames; ++i) {
        if (rem > 0) {
            const bool first_tone = (chime_pos_ < kChimeTone1Samples);
            const float freq = first_tone ? 880.0f : 1174.66f;
            const int seg_pos = first_tone ? chime_pos_ : (chime_pos_ - kChimeTone1Samples);
            const int seg_len = first_tone ? kChimeTone1Samples : kChimeTone2Samples;
            float env_c = 1.0f;
            constexpr int kRamp = 384;
            if (seg_pos < kRamp) env_c = float(seg_pos) / float(kRamp);
            else if (seg_pos > seg_len - kRamp) env_c = float(seg_len - seg_pos) / float(kRamp);
            out_samples[i] = std::sin(chime_phase_) * 0.28f * std::clamp(env_c, 0.0f, 1.0f);
            chime_phase_ += kTwoPi * freq / float(kSampleRate);
            if (chime_phase_ >= kTwoPi) chime_phase_ -= kTwoPi;
            ++chime_pos_;
            --rem;
        } else {
            out_samples[i] = 0.0f;
        }
    }
    chime_remaining_.store(std::max(0, rem), std::memory_order_release);
    return true;
}

}  // namespace lv
