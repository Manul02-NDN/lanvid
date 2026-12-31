#pragma once
// ChronoControl — 100% Asynchronous State & Background Network Worker (Zero UI-Thread Blocking!)
// Sovereign MIT C++20. Zero std::sin() synthetic meters when demo_mode == false.

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "cfx_catalog.hpp"
#include "chrono_api_client.hpp"
#include "remote_pfl_audio.hpp"

namespace chrono_control {

constexpr int kMatrixSize     = 256;
constexpr int kPreampChannels = 256;
constexpr int kDspChannels    = 64;
constexpr int kDspSlots       = 4;
constexpr int kIemBuses       = 16;
constexpr int kXeonCores      = 12;
constexpr int kJitterHistory  = 64;

struct PreampChannelState {
    std::string name         = "";
    float       gain_db      = 0.0f;    // -12 .. +60 dB
    bool        phantom_48v  = false;
    bool        pad_20db     = false;
    bool        hpf_80hz     = false;
    bool        polarity_inv = false;
    bool        muted        = false;
    bool        clip_latched = false;
    float       peak_dbfs    = -120.0f; // Honest silence floor (-120.0 dBFS)
};

struct CfxSlotState {
    uint16_t             capsule_id   = 0;  // 0 = empty, 1..50 = catalog entry
    bool                 bypassed     = false;
    int                  preset_index = 0;
    std::array<float, 4> params       = {0.5f, 0.5f, 0.5f, 1.0f};
};

struct IemBusState {
    float master_db      = 0.0f;
    bool  eq_on          = true;
    bool  comp_on        = true;
    bool  reverb_on      = false;
    bool  limiter_on     = true;
    int   low_db_x10     = 0;
    int   mid_db_x10     = 0;
    int   high_db_x10    = 0;
    int   reverb_mix_pct = 15;
    int   width_pct      = 100;
    int   ceiling_db_x10 = -10;
};

struct XeonCoreInfo {
    int   core_id       = 0;
    int   plane_role    = 0;      // 0=Control(0-1), 1=NIC(2-3), 2=HardRT(4-9), 3=Storage(10-11)
    float usage_pct     = 0.0f;
    int   freq_mhz      = 0;
    float temp_c        = 0.0f;
    float jitter_min_us = 0.0f;
    float jitter_avg_us = 0.0f;
    float jitter_p99_us = 0.0f;
    float jitter_max_us = 0.0f;
    std::array<float, kJitterHistory> hist_max_us{};
    std::array<float, kJitterHistory> hist_p99_us{};
};

struct FabricNodeSummary {
    std::string node_id;
    std::string ip;
    int         device_count = 0;
    bool        is_stagebox  = false;
};

struct ServerHealthSummary {
    std::string os_version      = "—";
    std::string kernel_ver      = "—";
    std::string hostname        = "—";
    std::string cpu_model       = "Intel Xeon PREEMPT_RT";
    std::string eth0_ipv4       = "—";
    std::string active_slot     = "—";
    std::string standby_slot    = "—";
    std::string ecc_mode        = "—";
    std::string alsa_card       = "—";
    std::string rf64_filename   = "";
    std::string ptp_ltc_tc      = "01:00:00:00";
    bool        boot_ok         = false;
    bool        on_air_locked   = false;
    bool        audiod_online   = false;
    bool        eth0_up         = false;
    bool        wg_up           = false;
    bool        rf64_recording  = false;
    uint64_t    uptime_sec      = 0;
    uint64_t    ecc_ce          = 0;
    uint64_t    ecc_ue          = 0;
    uint64_t    rf64_frames     = 0;
    float       pkg_temp_c      = 0.0f;
    float       nvme_temp_c     = 0.0f;
    float       rec_free_gib    = 0.0f;
    float       rec_free_hours  = 0.0f;
    float       pa_peak_l_dbfs  = -120.0f;
    float       pa_peak_r_dbfs  = -120.0f;
    float       lufs_i          = -120.0f;
    float       true_peak_dbtp  = -120.0f;
    float       worst_p99_us    = 0.0f;
    float       worst_max_us    = 0.0f;
    uint32_t    rt_alloc_count  = 0;
    uint32_t    dsp_proc_avg_us = 0;
    uint32_t    dsp_proc_max_us = 0;
    uint32_t    active_routes   = 256;
    int         active_scene_id = 0;
};

struct QuickAirSessionEntry {
    std::string kind;       // "builtin", "session", "vault"
    std::string id;         // "builtin", session_id, or vault filename
    std::string title;
    int         channels = 64;
};

struct QuickAirState {
    bool        active       = false;
    int         source       = 1;    // 0=ALSA, 1=Builtin Ensemble, 2=Session/Vault
    int         channels     = 64;   // 8, 16, 32, 64, 128, 256 (default 64!)
    bool        loop_enabled = true;
    int         mt_state     = 0;    // 0=STOPPED, 1=PLAYING, 2=PAUSED, 3=LOADING
    uint64_t    pos_frame    = 0;
    uint64_t    total_frames = 384000;
    uint32_t    sample_rate  = 48000;
    uint32_t    subscribers  = 0;
    int         alsa_in_ch   = 2;
    std::string label        = "Очікування пуску";
    std::string alsa_card    = "ALSA MMAP";
    int         selected_entry = 0;
    std::vector<QuickAirSessionEntry> entries;
    std::array<float, 256> peaks_dbfs{};
};

struct ServerProfileEntry {
    std::string name;
    std::string endpoint;
    std::string username = "admin";
};

class ChronoControlState {
public:
    ChronoControlState();
    ~ChronoControlState();

    ChronoControlState(const ChronoControlState&) = delete;
    ChronoControlState& operator=(const ChronoControlState&) = delete;

    // Connection & Authentication (100% async — never blocks UI thread!)
    void set_endpoint_text(const std::string& ep_str);
    void set_credentials(const std::string& user, const std::string& pass);
    const std::string& endpoint_text() const noexcept { return endpoint_text_; }
    const std::string& username() const noexcept { return username_; }
    const std::string& password() const noexcept { return password_; }

    void trigger_connect();
    void trigger_discover_lan();
    void trigger_disconnect();
    void trigger_pull_lvdiag(const std::string& save_utf8_path);

    bool is_connected() const noexcept { return connected_; }
    bool is_authenticated() const noexcept { return authenticated_; }
    bool is_connecting() const noexcept { return connecting_; }
    const std::string& auth_role() const noexcept { return auth_role_; }
    const std::string& status_banner() const noexcept { return status_banner_; }

    // Drain async worker inbox onto UI thread (O(1) swap, < 50 us, 0 socket calls!)
    void pump_ui_tick();

    // Language & Demo mode (demo_mode == false by default!)
    void set_language_uk(bool uk) noexcept { lang_uk_ = uk; }
    bool language_uk() const noexcept { return lang_uk_; }
    void set_demo_mode(bool on);
    bool demo_mode() const noexcept { return demo_mode_; }

    // 0. Quick On-Air ("1. Швидкий Ефір" — 1-Click 8..256 ch Broadcast)
    const QuickAirState& quick_air() const noexcept { return quick_air_; }
    void set_quick_air_source_mode(int src0_alsa_1_mt);
    void set_quick_air_channels(int ch);
    void select_quick_air_entry(int idx);
    void toggle_quick_air_broadcast();
    void quick_air_transport(const std::string& act, uint64_t seek_frame = 0);
    void toggle_quick_air_loop();
    void upload_quick_air_folder(const std::string& folder_utf8);
    void reset_rt_jitter_peaks();

    // 1. Matrix 256x256 & Fabric
    bool get_crosspoint(int src, int dst) const noexcept;
    void set_crosspoint(int src, int dst, bool connected, bool send_net = true);
    void apply_identity_1to1_patch();
    void clear_all_crosspoints();
    const std::vector<FabricNodeSummary>& fabric_nodes() const noexcept { return fabric_nodes_; }

    // 2. CSPL2 256-ch Stage Preamps
    const PreampChannelState& preamp(int ch0) const noexcept { return preamps_[ch0 & 255]; }
    void set_preamp_gain(int ch0, float gain_db);
    void toggle_preamp_48v(int ch0);
    void toggle_preamp_pad(int ch0);
    void toggle_preamp_phase(int ch0);
    void toggle_preamp_hpf(int ch0);
    void toggle_preamp_mute(int ch0);
    void clear_clip_alerts(int ch0_or_all = 0xFFFF);

    // 3. 50-Plugin Stage CFX Rack (64 ch x 4 slots)
    const CfxSlotState& cfx_slot(int ch0, int slot0_3) const noexcept {
        return cfx_slots_[ch0 & 63][slot0_3 & 3];
    }
    void insert_cfx_capsule(int ch0, int slot0_3, uint16_t capsule_id);
    void toggle_cfx_bypass(int ch0, int slot0_3);
    void select_cfx_preset(int ch0, int slot0_3, int preset0_3);
    void set_cfx_param(int ch0, int slot0_3, int param0_3, float norm_val);

    // 4. 16-Bus ChronoIEM & Remote PFL
    const IemBusState& iem_bus(int bus0_15) const noexcept { return iem_buses_[bus0_15 & 15]; }
    void set_iem_master_db(int bus0_15, float db);
    void update_iem_bus_dsp(int bus0_15, const IemBusState& st);
    void toggle_remote_pfl(const std::string& bus_type, int bus_idx);
    bool pfl_active() const noexcept { return pfl_active_; }
    const std::string& pfl_target_label() const noexcept { return pfl_label_; }
    RemotePflEngine& pfl_engine() noexcept { return pfl_engine_; }

    // 5. RF64 260-ch Blackbox, ON AIR Lock & Scenes
    void toggle_rf64_recording();
    void toggle_on_air_lock();
    void save_server_scene_slot(int slot0_63);
    void recall_server_scene_slot(int slot0_63, int morph_ms = 0);
    bool save_local_scene_file(const std::string& utf8_path);
    bool load_local_scene_file(const std::string& utf8_path);

    // 6. Live Xeon 12-Core Telemetry & Server Profiles
    const ServerHealthSummary& health() const noexcept { return health_; }
    const XeonCoreInfo& core(int idx0_11) const noexcept { return cores_[idx0_11 % kXeonCores]; }
    const std::vector<ServerProfileEntry>& profiles() const noexcept { return profiles_; }
    void save_current_as_profile(const std::string& profile_name);
    void select_profile(size_t idx);
    void load_profiles_from_disk();
    void save_profiles_to_disk() const;

    // Parsers exposed for deterministic unit testing
    void apply_telemetry_json(std::string_view js);
    void apply_audio_state_json(std::string_view js);
    void apply_cfx_state_json(std::string_view js);
    void apply_iem_state_json(std::string_view js);
    void apply_fabric_state_json(std::string_view js);
    void apply_ptp_ltc_json(std::string_view js);
    void apply_quick_air_json(std::string_view js);

    uint64_t coalesced_sent_count() const noexcept { return net_sent_cmds_.load(std::memory_order_relaxed); }

private:
    struct PreampNetCmd {
        int   ch0 = 0;
        float gain_db = 0.0f;
        bool  p48 = false, pad = false, hpf = false, phase = false, muted = false;
    };
    struct CfxParamNetCmd {
        int   ch0 = 0, slot = 0, pidx = 0;
        float val = 0.5f;
    };
    struct MatrixNetCmd {
        int  src = 0, dst = 0;
        bool connected = false;
    };
    struct IemNetCmd {
        int         bus0 = 0;
        IemBusState st{};
    };
    struct WorkerInbox {
        bool        has_auth_event = false;
        bool        connected      = false;
        bool        authenticated  = false;
        bool        connecting     = false;
        std::string auth_role;
        std::string banner;
        bool        has_discovered = false;
        std::string discovered_ep;
        bool        has_telemetry  = false;
        std::string telemetry_js;
        bool        has_audio      = false;
        std::string audio_js;
        bool        has_cfx        = false;
        std::string cfx_js;
        bool        has_iem        = false;
        std::string iem_js;
        bool        has_fabric     = false;
        std::string fabric_js;
        bool        has_ptp        = false;
        std::string ptp_js;
        bool        has_quick_air  = false;
        std::string quick_air_js;
    };

    void start_worker();
    void stop_worker();
    void worker_loop();
    void enqueue_job(std::function<void(ChronoApiClient&)> fn);

    std::string endpoint_text_ = kDefaultServerEndpoint;
    std::string username_      = "admin";
    std::string password_      = "admin";
    bool        lang_uk_       = true;
    bool        demo_mode_     = false;
    bool        connected_     = false;
    bool        authenticated_ = false;
    bool        connecting_    = false;
    std::string auth_role_;
    std::string status_banner_ = "Очікування підключення до сервера ChronoOS";

    // Matrix 256x256 bitset (4 x uint64_t per source channel)
    std::array<std::array<uint64_t, 4>, kMatrixSize> matrix_bits_{};
    std::array<PreampChannelState, kPreampChannels>  preamps_{};
    std::array<std::array<CfxSlotState, kDspSlots>, kDspChannels> cfx_slots_{};
    std::array<IemBusState, kIemBuses>               iem_buses_{};
    std::array<XeonCoreInfo, kXeonCores>             cores_{};
    ServerHealthSummary                              health_{};
    QuickAirState                                    quick_air_{};
    std::vector<FabricNodeSummary>                   fabric_nodes_;
    std::vector<ServerProfileEntry>                  profiles_;

    bool            pfl_active_ = false;
    std::string     pfl_label_  = "Вимкнено";
    RemotePflEngine pfl_engine_{};

    // Async ChronoNetWorker & Coalescing Queues
    std::mutex                                         mtx_;
    std::condition_variable                            cv_;
    bool                                               stop_worker_  = false;
    bool                                               poll_enabled_ = false;
    bool                                               want_login_   = false;
    ServerEndpoint                                     worker_ep_{};
    std::string                                        worker_user_{"admin"};
    std::string                                        worker_pass_{"admin"};
    std::deque<std::function<void(ChronoApiClient&)>>  jobs_;
    std::unordered_map<int, PreampNetCmd>              coalesced_preamps_;
    std::unordered_map<int, CfxParamNetCmd>            coalesced_cfx_params_;
    std::unordered_map<int, MatrixNetCmd>              coalesced_matrix_;
    std::unordered_map<int, IemNetCmd>                 coalesced_iem_;
    std::unordered_map<int, int>                       coalesced_aux_master_;
    WorkerInbox                                        inbox_{};
    std::thread                                        worker_th_;
    std::atomic<uint64_t>                              net_sent_cmds_{0};
};

}  // namespace chrono_control
