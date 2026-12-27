#pragma once

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "lanvid/lanvid_sdk.h"

namespace lv {

uint16_t fnv1a_16_nonzero_uuid(const char* camera_uuid) noexcept;

class UllcCamServer {
public:
    UllcCamServer(const char* uuid, const char* name, const char* codecs_csv, uint16_t preferred_port);
    ~UllcCamServer();

    UllcCamServer(const UllcCamServer&) = delete;
    UllcCamServer& operator=(const UllcCamServer&) = delete;

    bool is_running() const noexcept { return running_.load(std::memory_order_acquire); }
    uint16_t bound_port() const noexcept { return bound_port_.load(std::memory_order_acquire); }

    void set_callbacks(LV_UllcOnStartCallback on_start,
                       LV_UllcOnReconfigCallback on_reconfig,
                       LV_UllcOnStopCallback on_stop,
                       void* user_data);
    void set_camera_ctrl_callback(LV_UllcOnCameraCtrlCallback on_cam_ctrl, void* user_data);
    void set_color_ctrl_callback(LV_UllcOnCameraColorCtrlCallback on_color_ctrl, void* user_data);
    void set_tally_update_callback(LV_UllcOnTallyUpdateCallback on_tally, void* user_data);

    void update_state(uint8_t tally_state, const LV_UllcEpochInfo* latest_epoch);
    int update_phys_color_state(const LV_UllcPhysColorTelemetry& state, bool broadcast_now);
    int broadcast_epoch_info(const LV_UllcEpochInfo& info);
    int format_discovery_response(const char* token, char* out_buf, size_t out_cap);

private:
    void tcp_accept_loop();
    void handle_client_socket(intptr_t raw_sock);
    int broadcast_phys_color_snapshot(const LV_UllcPhysColorTelemetry& st);

    std::string uuid_;
    std::string name_;
    std::string codecs_;
    std::string os_;
    uint16_t    stream_id_ = 1u;

    std::atomic<bool>     running_{false};
    std::atomic<uint16_t> bound_port_{0u};
    intptr_t              listen_sock_ = -1;
    void*                 dnssd_ref_   = nullptr;
    std::thread           accept_thread_;

    std::mutex                       cb_mu_;
    LV_UllcOnStartCallback           on_start_           = nullptr;
    LV_UllcOnReconfigCallback        on_reconfig_        = nullptr;
    LV_UllcOnStopCallback            on_stop_            = nullptr;
    void*                            cb_user_            = nullptr;
    LV_UllcOnCameraCtrlCallback      on_cam_ctrl_        = nullptr;
    void*                            cam_ctrl_cb_user_   = nullptr;
    LV_UllcOnCameraColorCtrlCallback on_color_ctrl_      = nullptr;
    void*                            color_ctrl_cb_user_ = nullptr;
    LV_UllcOnTallyUpdateCallback     on_tally_           = nullptr;
    void*                            tally_cb_user_      = nullptr;

    std::mutex                state_mu_;
    uint8_t                   tally_state_       = 0u;
    uint32_t                  tally_lease_epoch_ = 0u;
    LV_UllcEpochInfo          latest_epoch_{};
    bool                      has_epoch_      = false;
    LV_UllcPhysColorTelemetry latest_phys_color_{};
    bool                      has_phys_color_ = false;

    std::mutex              clients_mu_;
    std::condition_variable clients_cv_;
    std::vector<intptr_t>   active_clients_;
    int                     active_client_handlers_ = 0;
};

class UllcPcClient {
public:
    UllcPcClient();
    ~UllcPcClient();

    UllcPcClient(const UllcPcClient&) = delete;
    UllcPcClient& operator=(const UllcPcClient&) = delete;

    int connect_and_get_routed_ip(const char* camera_ip,
                                  uint16_t lvsp_port,
                                  char* out_routed_local_ip,
                                  size_t cap,
                                  int timeout_ms);

    int send_start(const LV_UllcStartCmd& cmd, LV_UllcStartAck& out_ack, int timeout_ms);
    int send_reconfig(const LV_UllcReconfigCmd& cmd);
    int send_camera_ctrl(const LV_UllcCameraCtrlCmd& cmd);
    int send_color_ctrl(const LV_UllcCameraColorCtrlCmd& cmd);
    int send_tally_update(const LV_UllcTallyUpdateCmd& cmd);
    int poll_epoch_info(LV_UllcEpochInfo& out_info);
    int poll_phys_color_state(LV_UllcPhysColorTelemetry& out_state);
    bool is_connected() const noexcept;
    void disconnect();

    static int send_stop_direct(const char* camera_ip,
                                uint16_t lvsp_port,
                                const LV_UllcStopCmd& cmd,
                                int timeout_ms);
    static int send_camera_ctrl_direct(const char* camera_ip,
                                       uint16_t lvsp_port,
                                       const LV_UllcCameraCtrlCmd& cmd,
                                       int timeout_ms);
    static int send_color_ctrl_direct(const char* camera_ip,
                                      uint16_t lvsp_port,
                                      const LV_UllcCameraColorCtrlCmd& cmd,
                                      LV_UllcPhysColorTelemetry* out_ack_state,
                                      int timeout_ms);
    static int query_phys_color_direct(const char* camera_ip,
                                       uint16_t lvsp_port,
                                       LV_UllcPhysColorTelemetry* out_state,
                                       int timeout_ms);
    static int send_tally_update_direct(const char* camera_ip,
                                        uint16_t lvsp_port,
                                        const LV_UllcTallyUpdateCmd& cmd,
                                        int timeout_ms);
    static int diag_pull_peer_snapshot(const char* host,
                                       uint16_t port,
                                       std::string& out_json,
                                       int timeout_ms);

private:
    void drain_incoming_locked();

    mutable std::mutex                     mu_;
    intptr_t                               sock_ = -1;
    std::string                            routed_local_ip_;
    std::string                            camera_ip_;
    uint16_t                               camera_port_ = 0u;
    std::vector<uint8_t>                   rx_accum_;
    std::deque<LV_UllcEpochInfo>           epoch_queue_;
    std::deque<LV_UllcPhysColorTelemetry>  phys_color_queue_;
};

int discover_lanvid_cameras(int timeout_ms, LV_DiscoveredCamera* out_cams, int max_cams);
int query_lanvid_camera_ip(const char* camera_ip, uint16_t lvsp_port,
                           LV_DiscoveredCamera* out_cam, int timeout_ms);

// Exposed for deterministic unit testing of RFC 6762/6763 _lanvid._tcp.local. mDNS packet parser
bool parse_mdns_lanvid_response(const uint8_t* pkt, size_t len, const char* fallback_src_ip,
                                LV_DiscoveredCamera& out_cam);

} // namespace lv
