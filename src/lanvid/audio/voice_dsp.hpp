#pragma once
// Real-time 48 kHz mono float32 broadcast intercom voice DSP:
// - Mic input gain (0.0 .. 2.0)
// - Broadcast Speech Clarity Boost (160 Hz 2nd-order Butterworth HPF + 2.8 kHz +3 dB Presence EQ)
// - STFT Spectral Noise Suppressor (512-pt FFT, 5.33 ms hop, 0..100% intensity, live dB telemetry)
// - Hysteresis Noise Gate (-70..-10 dBFS, 6 dB hysteresis, 200 ms hold)
// - Broadcast 2-tone Call Alert Chime (880 Hz A5 85 ms -> 1174.66 Hz D6 110 ms)
// - Gentle soft limiter above 0.92
// Zero heap allocations (RT-safe).

#include <atomic>
#include <cstdint>

#include "audio/noise_suppressor.hpp"

namespace lv {

class VoiceDsp {
public:
    static constexpr int kSampleRate = 48000;

    VoiceDsp() noexcept;

    void reset() noexcept;

    void set_mic_gain(float gain) noexcept;
    void set_noise_gate(bool enabled, float threshold_db) noexcept;
    void set_noise_suppressor(bool enabled, float intensity) noexcept;
    void set_speech_clarity(bool enabled) noexcept;

    bool speech_clarity_enabled() const noexcept {
        return speech_clarity_.load(std::memory_order_relaxed);
    }
    bool noise_suppressor_enabled() const noexcept { return mic_ns_.enabled(); }
    float noise_suppressor_intensity() const noexcept { return mic_ns_.intensity(); }
    float nr_reduction_db() const noexcept { return mic_ns_.reduction_db(); }

    void trigger_chime() noexcept;
    bool is_chime_active() const noexcept;
    bool is_gate_open() const noexcept { return gate_open_.load(std::memory_order_relaxed); }

    // Processes mono 48 kHz float32 mic samples in-place.
    // When `mic_live` is false, the STFT noise floor still adapts and live mic peak dBFS is
    // measured, but voice is silenced before mixing any active Call Chime (zero hot-mic bleed).
    float process_mic(float* samples, int frames, bool mic_live,
                      bool& out_gate_open, bool& out_chime_active) noexcept;

    bool synthesize_chime_only(float* out_samples, int frames) noexcept;

private:
    // Next sample of the 2-tone call chime (advances chime_pos_ / chime_phase_).
    float next_chime_sample() noexcept;
    // Publishes the remaining chime length unless trigger_chime() re-armed it meanwhile.
    void commit_chime_remaining(int loaded, int remaining) noexcept;

    struct Biquad {
        float b0 = 1.0f, b1 = 0.0f, b2 = 0.0f;
        float a1 = 0.0f, a2 = 0.0f;
        float z1 = 0.0f, z2 = 0.0f;
        float process(float x) noexcept {
            const float y = b0 * x + z1;
            z1 = b1 * x - a1 * y + z2;
            z2 = b2 * x - a2 * y;
            return y;
        }
        void reset() noexcept { z1 = z2 = 0.0f; }
    };

    std::atomic<float> mic_gain_{1.0f};
    std::atomic<bool> gate_enabled_{false};
    std::atomic<bool> speech_clarity_{false};
    std::atomic<float> gate_open_lin_{0.00631f};   // -44 dBFS
    std::atomic<float> gate_close_lin_{0.00316f};  // -50 dBFS
    std::atomic<bool> gate_open_{false};
    std::atomic<int> chime_remaining_{0};

    float env_ = 0.0f;
    float gate_gain_ = 1.0f;
    int hold_samples_ = 0;
    int chime_pos_ = 0;
    float chime_phase_ = 0.0f;
    Biquad hpf_160_;
    Biquad presence_2k8_;
    SpectralNoiseSuppressor mic_ns_;
};

}  // namespace lv
