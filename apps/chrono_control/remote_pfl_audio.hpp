#pragma once
// ChronoControl — Hard-RT Remote PFL Audio Engine (`ulac256` / PCM24 -> WASAPI / CoreAudio)
// Guaranteed rt_alloc == 0, zero mutexes, zero syscalls on RT audio callback thread.

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <thread>

namespace chrono_control {

// Lock-free SPSC stereo ring buffer with fixed compile-time storage (ZERO heap allocations).
template <size_t kCapacityFrames = 4096>
class PflRingBuffer {
    static_assert((kCapacityFrames & (kCapacityFrames - 1)) == 0, "Capacity must be power of two");

public:
    static constexpr size_t kMask = kCapacityFrames - 1;

    void reset() noexcept {
        write_pos_.store(0, std::memory_order_relaxed);
        read_pos_.store(0, std::memory_order_relaxed);
        xruns_.store(0, std::memory_order_relaxed);
    }

    size_t available_read() const noexcept {
        const size_t w = write_pos_.load(std::memory_order_acquire);
        const size_t r = read_pos_.load(std::memory_order_relaxed);
        return w - r;
    }

    size_t available_write() const noexcept {
        return kCapacityFrames - available_read();
    }

    // Producer (UDP RX / decoder thread) — strictly lock-free, rt_alloc == 0
    size_t push_interleaved_rt(const float* lr_interleaved, size_t frames) noexcept {
        const size_t w     = write_pos_.load(std::memory_order_relaxed);
        const size_t r     = read_pos_.load(std::memory_order_acquire);
        const size_t avail = kCapacityFrames - (w - r);
        const size_t n     = (frames < avail) ? frames : avail;
        for (size_t i = 0; i < n; ++i) {
            const size_t idx = (w + i) & kMask;
            buf_l_[idx]      = lr_interleaved[i * 2 + 0];
            buf_r_[idx]      = lr_interleaved[i * 2 + 1];
        }
        write_pos_.store(w + n, std::memory_order_release);
        if (n < frames) {
            xruns_.fetch_add(1, std::memory_order_relaxed);
        }
        return n;
    }

    size_t push_planar_rt(const float* l, const float* r, size_t frames) noexcept {
        const size_t w     = write_pos_.load(std::memory_order_relaxed);
        const size_t rd    = read_pos_.load(std::memory_order_acquire);
        const size_t avail = kCapacityFrames - (w - rd);
        const size_t n     = (frames < avail) ? frames : avail;
        for (size_t i = 0; i < n; ++i) {
            const size_t idx = (w + i) & kMask;
            buf_l_[idx]      = l[i];
            buf_r_[idx]      = r[i];
        }
        write_pos_.store(w + n, std::memory_order_release);
        if (n < frames) {
            xruns_.fetch_add(1, std::memory_order_relaxed);
        }
        return n;
    }

    // Consumer (WASAPI / CoreAudio RT callback) — strictly lock-free, rt_alloc == 0
    size_t pop_planar_rt(float* out_l, float* out_r, size_t frames) noexcept {
        const size_t r     = read_pos_.load(std::memory_order_relaxed);
        const size_t w     = write_pos_.load(std::memory_order_acquire);
        const size_t avail = w - r;
        const size_t n     = (frames < avail) ? frames : avail;
        for (size_t i = 0; i < n; ++i) {
            const size_t idx = (r + i) & kMask;
            out_l[i]         = buf_l_[idx];
            out_r[i]         = buf_r_[idx];
        }
        for (size_t i = n; i < frames; ++i) {
            out_l[i] = 0.0f;
            out_r[i] = 0.0f;
        }
        read_pos_.store(r + n, std::memory_order_release);
        if (n < frames && avail > 0) {
            xruns_.fetch_add(1, std::memory_order_relaxed);
        }
        return n;
    }

    uint64_t xruns() const noexcept { return xruns_.load(std::memory_order_relaxed); }

private:
    alignas(64) std::array<float, kCapacityFrames> buf_l_{};
    alignas(64) std::array<float, kCapacityFrames> buf_r_{};
    alignas(64) std::atomic<size_t>   write_pos_{0};
    alignas(64) std::atomic<size_t>   read_pos_{0};
    alignas(64) std::atomic<uint64_t> xruns_{0};
};

// Sovereign Remote PFL UDP packet header (16 bytes, magic "CPFL")
// Codec IDs: 0 = PCM24 little-endian stereo, 1 = ULAC-256 stereo predictor
struct PflPacketHeader {
    uint8_t  magic[4];   // 'C','P','F','L'
    uint8_t  codec_id;   // 0=PCM24, 1=ULAC256
    uint8_t  channels;   // 2
    uint16_t frames;     // e.g., 48 or 96
    uint32_t seq;
    uint32_t sample_rate; // 48000
};

class RemotePflEngine {
public:
    RemotePflEngine() = default;
    ~RemotePflEngine();

    RemotePflEngine(const RemotePflEngine&) = delete;
    RemotePflEngine& operator=(const RemotePflEngine&) = delete;

    bool start(uint16_t udp_port = 50220);
    void stop();
    bool running() const noexcept { return running_.load(std::memory_order_relaxed); }

    void set_volume_db(float db) noexcept;
    float volume_db() const noexcept { return volume_db_.load(std::memory_order_relaxed); }

    float peak_l_dbfs() const noexcept { return peak_l_dbfs_.load(std::memory_order_relaxed); }
    float peak_r_dbfs() const noexcept { return peak_r_dbfs_.load(std::memory_order_relaxed); }
    uint64_t rx_packets() const noexcept { return rx_packets_.load(std::memory_order_relaxed); }
    uint64_t xruns() const noexcept { return ring_.xruns(); }
    float buffered_ms() const noexcept {
        return static_cast<float>(ring_.available_read()) * (1000.0f / 48000.0f);
    }

    // Hard-RT packet decoder & audio pull (guaranteed rt_alloc == 0; also directly unit-tested)
    size_t decode_packet_rt(const uint8_t* data, size_t len) noexcept;
    void   pull_audio_block_rt(float* out_l, float* out_r, size_t frames) noexcept;

    PflRingBuffer<4096>& ring() noexcept { return ring_; }

private:
    void udp_rx_loop(uint16_t port);
    void audio_playback_loop();

    PflRingBuffer<4096> ring_{};
    std::atomic<bool>   running_{false};
    std::atomic<float>  volume_db_{-6.0f};
    std::atomic<float>  linear_gain_{0.501187f};
    std::atomic<float>  peak_l_dbfs_{-120.0f};
    std::atomic<float>  peak_r_dbfs_{-120.0f};
    std::atomic<uint64_t> rx_packets_{0};

    std::thread udp_thread_;
    std::thread audio_thread_;

    // Pre-allocated decode scratch buffers (zero RT allocation)
    std::array<float, 512> dec_l_{};
    std::array<float, 512> dec_r_{};
};

}  // namespace chrono_control
