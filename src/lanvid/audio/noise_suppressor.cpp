#include "audio/noise_suppressor.hpp"

#include <algorithm>
#include <cmath>

namespace lv {

namespace {
constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kEps = 1e-12f;
}  // namespace

SpectralNoiseSuppressor::SpectralNoiseSuppressor() {
    for (int n = 0; n < kFftSize; ++n) {
        const float hann = 0.5f * (1.0f - std::cos(kTwoPi * float(n) / float(kFftSize)));
        window_[size_t(n)] = std::sqrt(std::max(0.0f, hann));
    }

    constexpr int kLog2N = 9;  // 2^9 = 512
    for (int i = 0; i < kFftSize; ++i) {
        int r = 0;
        int x = i;
        for (int b = 0; b < kLog2N; ++b) {
            r = (r << 1) | (x & 1);
            x >>= 1;
        }
        bitrev_[size_t(i)] = r;
    }
    for (int k = 0; k < kFftSize / 2; ++k) {
        const float ang = -kTwoPi * float(k) / float(kFftSize);
        cos_lut_[size_t(k)] = std::cos(ang);
        sin_lut_[size_t(k)] = std::sin(ang);
    }

    const float fc = 85.0f;
    const float w0 = kTwoPi * fc / float(kSampleRate);
    const float cos_w0 = std::cos(w0);
    const float alpha = std::sin(w0) / std::sqrt(2.0f);
    const float a0 = 1.0f + alpha;
    hpf_b0_ = ((1.0f + cos_w0) * 0.5f) / a0;
    hpf_b1_ = -(1.0f + cos_w0) / a0;
    hpf_b2_ = ((1.0f + cos_w0) * 0.5f) / a0;
    hpf_a1_ = (-2.0f * cos_w0) / a0;
    hpf_a2_ = (1.0f - alpha) / a0;

    reset();
}

void SpectralNoiseSuppressor::reset() noexcept {
    in_frame_.fill(0.0f);
    hop_in_.fill(0.0f);
    ola_buf_.fill(0.0f);
    out_ready_.fill(0.0f);
    hop_pos_ = 0;

    smooth_power_.fill(0.0f);
    noise_psd_.fill(1e-7f);
    min_psd_cur_.fill(1e9f);
    min_psd_prev_.fill(1e9f);
    prev_power_.fill(0.0f);
    prev_gain_.fill(1.0f);
    cur_gain_.fill(1.0f);
    smooth_gain_.fill(1.0f);

    init_hops_ = 0;
    min_window_hops_ = 0;
    speech_prob_smooth_ = 0.0f;
    reduction_smooth_ = 0.0f;
    wet_mix_smooth_ = 0.0f;
    hpf_z1_ = 0.0f;
    hpf_z2_ = 0.0f;
    reduction_db_.store(0.0f, std::memory_order_relaxed);
}

void SpectralNoiseSuppressor::request_reset() noexcept {
    reset_requested_.store(true, std::memory_order_release);
}

void SpectralNoiseSuppressor::set_enabled(bool enabled) noexcept {
    enabled_.store(enabled, std::memory_order_relaxed);
}

void SpectralNoiseSuppressor::set_intensity(float intensity_01) noexcept {
    intensity_.store(std::clamp(intensity_01, 0.0f, 1.0f), std::memory_order_relaxed);
}

float SpectralNoiseSuppressor::run_hpf(float x) noexcept {
    const float y = hpf_b0_ * x + hpf_z1_;
    hpf_z1_ = hpf_b1_ * x - hpf_a1_ * y + hpf_z2_;
    hpf_z2_ = hpf_b2_ * x - hpf_a2_ * y;
    return y;
}

void SpectralNoiseSuppressor::fft_inplace(std::array<float, kFftSize>& re,
                                          std::array<float, kFftSize>& im,
                                          bool inverse) const noexcept {
    for (int i = 0; i < kFftSize; ++i) {
        const int j = bitrev_[size_t(i)];
        if (i < j) {
            std::swap(re[size_t(i)], re[size_t(j)]);
            std::swap(im[size_t(i)], im[size_t(j)]);
        }
    }

    const float sign = inverse ? -1.0f : 1.0f;
    for (int len = 2; len <= kFftSize; len <<= 1) {
        const int half = len >> 1;
        const int step = kFftSize / len;
        for (int i = 0; i < kFftSize; i += len) {
            int lut_idx = 0;
            for (int k = 0; k < half; ++k) {
                const float wr = cos_lut_[size_t(lut_idx)];
                const float wi = sign * sin_lut_[size_t(lut_idx)];
                lut_idx += step;

                const int idx1 = i + k;
                const int idx2 = idx1 + half;
                const float tr = wr * re[size_t(idx2)] - wi * im[size_t(idx2)];
                const float ti = wr * im[size_t(idx2)] + wi * re[size_t(idx2)];

                re[size_t(idx2)] = re[size_t(idx1)] - tr;
                im[size_t(idx2)] = im[size_t(idx1)] - ti;
                re[size_t(idx1)] += tr;
                im[size_t(idx1)] += ti;
            }
        }
    }

    if (inverse) {
        constexpr float inv_n = 1.0f / float(kFftSize);
        for (int i = 0; i < kFftSize; ++i) {
            re[size_t(i)] *= inv_n;
            im[size_t(i)] *= inv_n;
        }
    }
}

void SpectralNoiseSuppressor::process_hop() noexcept {
    std::copy(in_frame_.begin() + kHopSize, in_frame_.end(), in_frame_.begin());
    std::copy(hop_in_.begin(), hop_in_.end(), in_frame_.begin() + kHopSize);

    const bool active = enabled_.load(std::memory_order_relaxed);
    const float inten = active ? intensity_.load(std::memory_order_relaxed) : 0.0f;

    const float target_wet = (inten > 0.002f) ? 1.0f : 0.0f;
    wet_mix_smooth_ += (target_wet - wet_mix_smooth_) * 0.25f;
    if (target_wet == 0.0f && wet_mix_smooth_ < 0.005f) wet_mix_smooth_ = 0.0f;

    for (int n = 0; n < kFftSize; ++n) {
        fft_re_[size_t(n)] = in_frame_[size_t(n)] * window_[size_t(n)];
        fft_im_[size_t(n)] = 0.0f;
    }
    fft_inplace(fft_re_, fft_im_, false);

    constexpr int kVoiceBinLo = 2;
    constexpr int kVoiceBinHi = 48;
    float voice_snr_sum = 0.0f;
    int voice_snr_cnt = 0;

    std::array<float, kBins> power{};
    for (int k = 0; k < kBins; ++k) {
        const float re = fft_re_[size_t(k)];
        const float im = fft_im_[size_t(k)];
        const float p = std::max(re * re + im * im, kEps);
        power[size_t(k)] = p;
        smooth_power_[size_t(k)] =
            (init_hops_ == 0) ? p : (0.78f * smooth_power_[size_t(k)] + 0.22f * p);
    }

    std::array<float, kBins> local_floor{};
    for (int k = 0; k < kBins; ++k) {
        const int lo = std::max(0, k - 5);
        const int hi = std::min(kBins - 1, k + 5);
        float win[11];
        int cnt = 0;
        for (int j = lo; j <= hi; ++j) {
            win[cnt++] = smooth_power_[size_t(j)];
        }
        const int mid = cnt / 2;
        std::nth_element(win, win + mid, win + cnt);
        local_floor[size_t(k)] = win[mid];
    }

    ++min_window_hops_;
    constexpr int kMinWindowLen = 112;
    const bool roll_min = (min_window_hops_ >= kMinWindowLen);
    if (roll_min) min_window_hops_ = 0;

    if (init_hops_ < 12) {
        const float a = 1.0f / float(init_hops_ + 1);
        for (int k = 0; k < kBins; ++k) {
            const float p = std::min(power[size_t(k)], local_floor[size_t(k)] * 4.0f);
            noise_psd_[size_t(k)] = (init_hops_ == 0) ? p : ((1.0f - a) * noise_psd_[size_t(k)] + a * p);
            min_psd_cur_[size_t(k)] = std::min(min_psd_cur_[size_t(k)], smooth_power_[size_t(k)]);
            min_psd_prev_[size_t(k)] = min_psd_cur_[size_t(k)];
        }
        ++init_hops_;
    }

    float log_sum = 0.0f;
    float lin_sum = 0.0f;
    constexpr int kSfmLo = 4;
    constexpr int kSfmHi = 28;
    constexpr int kSfmCnt = kSfmHi - kSfmLo + 1;
    for (int k = kSfmLo; k <= kSfmHi; ++k) {
        const float sp = std::max(smooth_power_[size_t(k)], kEps);
        log_sum += std::log(sp);
        lin_sum += sp;
    }
    const float geo_mean = std::exp(log_sum / float(kSfmCnt));
    const float ari_mean = lin_sum / float(kSfmCnt);
    const float voice_band_sfm = (ari_mean > 1e-10f) ? std::clamp(geo_mean / ari_mean, 0.0f, 1.0f) : 0.0f;
    const float flat_noise_prob = std::clamp((voice_band_sfm - 0.36f) / 0.24f, 0.0f, 1.0f);

    for (int k = kVoiceBinLo; k <= kVoiceBinHi; ++k) {
        const float snr = smooth_power_[size_t(k)] / (noise_psd_[size_t(k)] + kEps);
        voice_snr_sum += std::min(snr, 20.0f);
        ++voice_snr_cnt;
    }
    const float avg_voice_snr = voice_snr_sum / float(std::max(1, voice_snr_cnt));
    const float raw_speech_prob = std::clamp((avg_voice_snr - 1.75f) / 2.2f, 0.0f, 1.0f);
    const float inst_speech_prob = raw_speech_prob * (1.0f - 0.88f * flat_noise_prob);
    const float sp_coeff = (inst_speech_prob > speech_prob_smooth_) ? 0.35f : 0.14f;
    speech_prob_smooth_ += (inst_speech_prob - speech_prob_smooth_) * sp_coeff;

    for (int k = 0; k < kBins; ++k) {
        const float sp = smooth_power_[size_t(k)];
        const float sp_non_tonal = std::min(sp, local_floor[size_t(k)] * 3.8f);
        float& npsd = noise_psd_[size_t(k)];

        if (roll_min) {
            min_psd_prev_[size_t(k)] = min_psd_cur_[size_t(k)];
            min_psd_cur_[size_t(k)] = sp_non_tonal;
        } else {
            min_psd_cur_[size_t(k)] = std::min(min_psd_cur_[size_t(k)], sp_non_tonal);
        }
        const float min_floor = std::min(min_psd_cur_[size_t(k)], min_psd_prev_[size_t(k)]) * 1.55f;

        const float bin_snr = sp / (npsd + kEps);
        const float bin_spp =
            std::clamp((bin_snr - 2.0f) / 3.0f, 0.0f, 1.0f) * (1.0f - 0.85f * flat_noise_prob);
        const float combined_spp = std::max(bin_spp * 0.75f, speech_prob_smooth_ * 0.90f);

        if (sp < npsd) {
            npsd = 0.95f * npsd + 0.05f * sp;
        } else {
            float alpha_up = 0.05f * (1.0f - combined_spp) * (1.0f - combined_spp);
            if (flat_noise_prob > 0.50f) {
                alpha_up = std::max(alpha_up, 0.18f * flat_noise_prob);
            }
            npsd = (1.0f - alpha_up) * npsd + alpha_up * sp_non_tonal;
            if (min_floor > npsd && min_floor < 1e8f) {
                npsd = 0.94f * npsd + 0.06f * min_floor;
            }
        }
        npsd = std::max(npsd, kEps);
    }

    const float max_atten_db = 3.0f + 35.0f * inten;
    const float g_min = std::pow(10.0f, -max_atten_db / 20.0f);
    const float over_sub_base = 1.15f + 2.65f * inten;
    constexpr float kAlphaDD = 0.94f;

    for (int k = 0; k < kBins; ++k) {
        const float p = power[size_t(k)];
        const float npsd = noise_psd_[size_t(k)] + kEps;
        const float gamma = p / npsd;

        const bool in_voice = (k >= kVoiceBinLo && k <= kVoiceBinHi);
        const float over_sub =
            (in_voice && speech_prob_smooth_ > 0.35f) ? (over_sub_base * 0.82f) : over_sub_base;

        const float prev_clean = prev_gain_[size_t(k)] * prev_gain_[size_t(k)] * prev_power_[size_t(k)];
        const float xi =
            kAlphaDD * (prev_clean / npsd) + (1.0f - kAlphaDD) * std::max(gamma - over_sub, 0.0f);

        float g = xi / (xi + 1.0f);
        if (k <= 1) g *= (1.0f - 0.85f * inten);
        else if (k > 90 && speech_prob_smooth_ < 0.25f) g *= (1.0f - 0.45f * inten);

        if (inten > 0.65f && speech_prob_smooth_ < 0.18f) {
            const float extra = (inten - 0.65f) / 0.35f;
            g *= (1.0f - 0.55f * extra * (1.0f - speech_prob_smooth_ / 0.18f));
        }

        cur_gain_[size_t(k)] = std::clamp(g, g_min, 1.0f);
    }

    float voice_gain_sum = 0.0f;
    int voice_gain_cnt = 0;
    for (int k = 0; k < kBins; ++k) {
        const float gl = cur_gain_[size_t(std::max(0, k - 1))];
        const float gc = cur_gain_[size_t(k)];
        const float gr = cur_gain_[size_t(std::min(kBins - 1, k + 1))];
        const float fg = 0.20f * gl + 0.60f * gc + 0.20f * gr;

        const float prev_s = smooth_gain_[size_t(k)];
        const float tc = (fg > prev_s) ? 0.55f : 0.20f;
        const float sg = prev_s + (fg - prev_s) * tc;
        smooth_gain_[size_t(k)] = sg;
        prev_gain_[size_t(k)] = sg;
        prev_power_[size_t(k)] = power[size_t(k)];

        const float final_g = 1.0f + (sg - 1.0f) * wet_mix_smooth_;
        if (k >= kVoiceBinLo && k <= 64) {
            voice_gain_sum += final_g;
            ++voice_gain_cnt;
        }

        fft_re_[size_t(k)] *= final_g;
        fft_im_[size_t(k)] *= final_g;
        if (k > 0 && k < kFftSize / 2) {
            const int mirror = kFftSize - k;
            fft_re_[size_t(mirror)] *= final_g;
            fft_im_[size_t(mirror)] *= final_g;
        }
    }

    const float avg_g = std::clamp(voice_gain_sum / float(std::max(1, voice_gain_cnt)), 0.005f, 1.0f);
    const float inst_red_db = (wet_mix_smooth_ > 0.01f) ? std::max(0.0f, -20.0f * std::log10(avg_g)) : 0.0f;
    reduction_smooth_ += (inst_red_db - reduction_smooth_) * 0.22f;
    reduction_db_.store(reduction_smooth_, std::memory_order_relaxed);

    fft_inplace(fft_re_, fft_im_, true);
    for (int n = 0; n < kFftSize; ++n) {
        ola_buf_[size_t(n)] += fft_re_[size_t(n)] * window_[size_t(n)];
    }

    std::copy(ola_buf_.begin(), ola_buf_.begin() + kHopSize, out_ready_.begin());
    std::copy(ola_buf_.begin() + kHopSize, ola_buf_.end(), ola_buf_.begin());
    std::fill(ola_buf_.begin() + kHopSize, ola_buf_.end(), 0.0f);
}

void SpectralNoiseSuppressor::process(float* samples, int frames) noexcept {
    if (!samples || frames <= 0) return;

    if (reset_requested_.exchange(false, std::memory_order_acq_rel)) {
        reset();
    }

    const bool active = enabled_.load(std::memory_order_relaxed);
    const float inten = active ? intensity_.load(std::memory_order_relaxed) : 0.0f;

    if (inten <= 0.002f && wet_mix_smooth_ <= 0.005f) {
        reduction_smooth_ = 0.0f;
        reduction_db_.store(0.0f, std::memory_order_relaxed);
        bypassed_ = true;
        return;
    }
    if (bypassed_) {
        // Leaving bypass: drop STFT/OLA/HPF state from the previous active period so the first hop
        // never replays stale audio (up to 5.3 ms of old speech) or an outdated noise estimate.
        reset();
        bypassed_ = false;
    }

    const float hpf_mix = std::clamp(inten * 1.4f, 0.0f, 1.0f);
    for (int i = 0; i < frames; ++i) {
        const float dry = samples[i];
        const float hp = run_hpf(dry);
        const float pre = dry + (hp - dry) * hpf_mix;

        hop_in_[size_t(hop_pos_)] = pre;
        samples[i] = std::clamp(out_ready_[size_t(hop_pos_)], -1.0f, 1.0f);
        ++hop_pos_;

        if (hop_pos_ >= kHopSize) {
            process_hop();
            hop_pos_ = 0;
        }
    }
}

}  // namespace lv
