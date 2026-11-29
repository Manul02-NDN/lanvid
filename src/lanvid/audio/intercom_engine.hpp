#pragma once
// TallyIntercomEngine — Isolated full-duplex Director <-> Camera Operator Tally & Voice Intercom.
//
// - Tally (PacketType::kTallyState = 0xB):
//     Studio -> Camera: Standby (0) / Preview (1, Green) / Program ON AIR (2, Red) + remote REC trigger,
//     sent with 3x Wi-Fi redundancy on every state change and refreshed via 250 ms heartbeat.
//     Camera -> Studio: periodic registration + battery % + device temperature telemetry.
//
// - Duplex Intercom (PacketType::kIntercomAudio = 0xC):
//     48 kHz mono Opus VOIP (default 16 kbps Wideband speech, 20 ms = 960 samples, In-Band FEC,
//     DTX silence suppression, PLC packet-loss concealment; fallback PCM16), completely isolated
//     from the main program audio bus (AUDIO2):
//       * Downlink (Studio -> Camera IFB): Direct Call, Isolated Group Mix-Minus Partyline, or
//         All Call, with automatic smooth program ducking (`ducking_gain()`) when the director speaks.
//       * Uplink (Camera -> Studio): PTT or Latch hands-free from operator headset to director output.
//
// - Isolated Groups Sync (PacketType::kIntercomGroupSync = 0xD):
//     Up to 8 isolated groups synced from Director Desk -> Beltpacks/Phones + join requests.

#include <array>
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "net/packet.hpp"
#include "common/udp_socket.hpp"

namespace lv {

constexpr int kMaxStudioCameras = 16;
constexpr uint16_t kDefaultTallyIntercomPort = 5022;
constexpr int kIntercomFrameSamples = 960;  // default 20 ms @ 48 kHz mono (supports 10 ms = 480 & 20 ms = 960)

struct StudioCameraInfo {
    uint32_t camera_id = 0;
    std::string label;
    std::string address;
    uint8_t tally_state = kTallyStandby;
    bool rec_trigger = false;
    bool talk_to_cam = false;
    bool listen_from_cam = true;
    uint8_t battery_pct = 100;
    int8_t temp_c = 30;
    bool operator_speaking = false;
    float voice_peak_dbfs = -120.0f;
    bool connected = false;
    uint64_t tally_tx_count = 0;
    uint64_t intercom_rx_pkts = 0;
    uint64_t intercom_tx_pkts = 0;
    uint8_t assigned_cam_number = 0;
    std::string assigned_cam_tag;
    bool config_synced = false;
    VideoConfigSyncPayload last_video_config{};
};

class TallyIntercomEngine {
public:
    using TallyCallback = std::function<void(const TallyStatePayload&)>;

    TallyIntercomEngine();
    ~TallyIntercomEngine();

    TallyIntercomEngine(const TallyIntercomEngine&) = delete;
    TallyIntercomEngine& operator=(const TallyIntercomEngine&) = delete;

    // ---- Lifecycle ----
    // Starts in Studio Director Server mode (listens on UDP `bind_port` for up to 8 cameras).
    bool start_studio(uint16_t bind_port = kDefaultTallyIntercomPort, const std::string& bind_ip = "0.0.0.0");

    // Starts in Mobile Camera Operator Client mode (connects to Studio IP:port).
    bool start_camera(const std::string& studio_ip, uint16_t studio_port, uint32_t camera_id,
                      const std::string& label);

    void stop();
    bool is_running() const { return running_.load(std::memory_order_acquire); }
    bool is_studio_mode() const { return studio_mode_.load(std::memory_order_relaxed); }
    uint16_t bound_port() const { return bound_port_; }

    // ---- Tally API ----
    // Studio side: sets Tally state (0=Standby, 1=Preview, 2=Program) + label + remote REC trigger.
    // Sends 3x redundant UDP packets immediately to the target camera.
    bool studio_set_camera_tally(uint32_t camera_id, uint8_t tally_state, const std::string& label,
                                 bool rec_trigger);

    // Camera side: registers callback invoked immediately on incoming Tally state changes.
    void camera_set_tally_callback(TallyCallback cb);
    // Remote camera control (lens / focus / quality preset), Studio -> Camera.
    using CameraControlCallback = std::function<void(const CameraControlPayload&)>;
    bool studio_set_camera_control(uint32_t camera_id, const CameraControlPayload& ctl);
    void camera_set_control_callback(CameraControlCallback cb);
    CameraControlPayload camera_last_control() const;
    TallyStatePayload camera_last_tally() const;
    void camera_update_telemetry(uint8_t battery_pct, int8_t temp_c);

    // ---- Bidirectional Video Config Sync & Camera Number Assignment (kVideoConfigSync = 0xF) ----
    using VideoConfigSyncCallback = std::function<void(const VideoConfigSyncPayload&)>;
    uint32_t origin_id() const { return origin_id_; }
    bool send_video_config_sync(uint32_t camera_id, const VideoConfigSyncPayload& cfg);
    bool studio_request_keyframe(uint32_t camera_id);
    void set_video_config_sync_callback(VideoConfigSyncCallback cb);
    VideoConfigSyncPayload last_video_config_sync() const;

    // ---- Isolated Intercom Groups Sync (kIntercomGroupSync = 0xD) ----
    using GroupSyncCallback = std::function<void(const IntercomGroupSyncPayload&)>;
    bool studio_set_group_sync(uint32_t camera_id, const IntercomGroupSyncPayload& gs);
    bool client_request_group_join(uint8_t group_id);
    void set_group_sync_callback(GroupSyncCallback cb);
    IntercomGroupSyncPayload last_group_sync() const;

    // ---- Low-Bandwidth High-Intelligibility Speech Profile ----
    // Configures Opus VOIP bitrate (8000..64000 bps, default 16000), frame duration (10 or 20 ms,
    // default 20 ms), In-Band FEC (default true), and DTX silence suppression (default false).
    void set_voice_profile(int bitrate_bps, int frame_ms, bool inband_fec, bool dtx);
    int voice_bitrate_bps() const { return voice_bitrate_bps_.load(std::memory_order_relaxed); }
    int voice_frame_ms() const { return voice_frame_ms_.load(std::memory_order_relaxed); }

    // ---- Built-in Real-Time Mic Voice DSP (STFT Spectral NR + Speech Clarity + Call Chime) ----
    // Transparent bypass until configured via set_voice_dsp() so desktop clients with external DSP
    // are never double-processed.
    void set_voice_dsp(float mic_gain, bool nr_enabled, float nr_intensity,
                       bool speech_clarity, bool noise_gate_enabled, float noise_gate_db);
    void trigger_call_chime();
    bool is_chime_active() const;
    float nr_reduction_db() const;

    // ---- Duplex Intercom Voice API ----
    // Pushes 48 kHz mono float32 mic samples (Director mic in Studio, Operator mic in Camera).
    // Encodes Opus VOIP frames and transmits immediately when talk_active is true.
    void push_mic_pcm(const float* samples, int frames);

    // Studio side: encodes and sends custom 48 kHz mono float32 mix-minus PCM directly to one
    // specific camera/beltpack (e.g. isolated group partyline + optional Director voice) in one stream.
    bool studio_send_camera_pcm(uint32_t camera_id, const float* samples, int frames,
                                bool director_speaking, bool all_call);

    // Pulls 48 kHz mono float32 received intercom voice (Operator IFB or Director headphones).
    int pull_rx_pcm(float* out_samples, int frames);

    // Studio side: pulls raw 48 kHz mono float32 voice from a specific connected camera's RX FIFO
    // (before mixing), enabling independent per-camera DSP and isolated group mix-minus routing.
    int pull_camera_rx_pcm(uint32_t camera_id, float* out_samples, int frames);

    // Pulls pending local sidetone samples (48 kHz mono float32) separately when doing external mixing.
    int pull_sidetone_pcm(float* out_samples, int frames);

    // Local talkback state (PTT/Latch, listen mute, RX volume, sidetone gain).
    void set_intercom_state(bool talk_active, bool listen_muted, float rx_gain, float sidetone_gain);

    // Studio side: per-camera talkback routing (Direct Call / Listen / All Call Partyline).
    void studio_set_camera_intercom(uint32_t camera_id, bool talk_to_cam, bool listen_from_cam, bool all_call);
    bool studio_all_call() const { return all_call_.load(std::memory_order_relaxed); }

    // Camera side: true while Director IFB audio is actively arriving; `ducking_gain()` smoothly
    // attenuates program monitoring to 0.25 (-12 dB) during director speech and releases to 1.0.
    bool is_director_speaking() const;
    float ducking_gain() const { return ducking_gain_.load(std::memory_order_relaxed); }
    float rx_peak_dbfs() const { return rx_peak_dbfs_.load(std::memory_order_relaxed); }
    float tx_peak_dbfs() const { return tx_peak_dbfs_.load(std::memory_order_relaxed); }

    // Polls incoming UDP kTallyState / kIntercomAudio packets and runs 250 ms Tally heartbeats.
    void poll();

    // Studio telemetry list of connected cameras (for LanVid Studio UI).
    std::vector<StudioCameraInfo> studio_cameras() const;

    uint64_t intercom_tx_packets() const { return tx_pkts_.load(std::memory_order_relaxed); }
    uint64_t intercom_rx_packets() const { return rx_pkts_.load(std::memory_order_relaxed); }
    uint64_t intercom_duplicates_dropped() const { return dup_drops_.load(std::memory_order_relaxed); }
    uint64_t intercom_tx_bytes() const { return tx_bytes_.load(std::memory_order_relaxed); }
    uint64_t intercom_rx_bytes() const { return rx_bytes_.load(std::memory_order_relaxed); }
    uint64_t intercom_fec_recovered() const { return fec_recovered_.load(std::memory_order_relaxed); }
    uint64_t intercom_plc_concealed() const { return plc_concealed_.load(std::memory_order_relaxed); }

    // Wi-Fi Redundant Flow (1+1 Duplicate): queues an identical +1.5 ms staggered backup datagram
    // for every kTallyState and kIntercomAudio packet; receiver deduplicates instantly by `seq`.
    void set_wifi_redundancy(bool enabled, uint32_t stagger_us = 1500);
    bool wifi_redundancy() const { return wifi_redundancy_.load(std::memory_order_acquire); }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;

    std::atomic<bool> running_{false};
    std::atomic<bool> studio_mode_{false};
    uint16_t bound_port_ = 0;
    std::atomic<bool> all_call_{false};
    std::atomic<float> ducking_gain_{1.0f};
    std::atomic<float> rx_peak_dbfs_{-120.0f};
    std::atomic<float> tx_peak_dbfs_{-120.0f};
    std::atomic<uint64_t> tx_pkts_{0};
    std::atomic<uint64_t> rx_pkts_{0};
    std::atomic<uint64_t> dup_drops_{0};
    std::atomic<uint64_t> tx_bytes_{0};
    std::atomic<uint64_t> rx_bytes_{0};
    std::atomic<uint64_t> fec_recovered_{0};
    std::atomic<uint64_t> plc_concealed_{0};
    std::atomic<int> voice_bitrate_bps_{16000};
    std::atomic<int> voice_frame_ms_{20};
    std::atomic<bool> voice_dsp_enabled_{false};
    std::atomic<bool> wifi_redundancy_{false};
    std::atomic<uint32_t> dup_stagger_us_{1500};
    uint32_t origin_id_ = 1;
};

}  // namespace lv
