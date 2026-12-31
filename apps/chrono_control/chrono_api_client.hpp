#pragma once
// ChronoControl — Sovereign HTTP/1.1 Keep-Alive + CFAB2/CLNK UDP API Client
// 100% MIT C++20, Zero Third-Party Libraries, Zero Hardcoded Private LAN IPs.

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace chrono_control {

constexpr const char* kDefaultServerEndpoint = "chrono.local:8080";
constexpr uint16_t    kCfab2UdpPort          = 50218;
constexpr uint16_t    kClnkDiscPort          = 50300;
constexpr uint16_t    kRemotePflUdpPort      = 50220;

struct ServerEndpoint {
    std::string host = "chrono.local";
    uint16_t    port = 8080;

    static ServerEndpoint parse(std::string_view text);
    std::string to_string() const;
    bool operator==(const ServerEndpoint& o) const noexcept { return host == o.host && port == o.port; }
    bool operator!=(const ServerEndpoint& o) const noexcept { return !(*this == o); }
};

struct HttpResponse {
    bool        ok          = false;
    int         status_code = 0;
    std::string body;
    std::string error;
};

namespace api_json {

std::string escape_json(std::string_view s);
std::string build_auth_login(std::string_view username, std::string_view password);
std::string build_fabric_route(int src_ch, int dst_ch, bool connected, float gain_db = 0.0f);
std::string build_matrix_xp(int src_ch, int dst_ch, bool enabled, float gain_db = 0.0f);
std::string build_cspl2_preamp(int ch1, float gain_db, bool phantom_48v, bool pad_20db,
                               bool hpf_80hz, bool polarity_inv, bool muted = false);
std::string build_remote_pfl(std::string_view bus_type, int bus_index, bool active,
                             std::string_view codec, uint16_t udp_port = kRemotePflUdpPort);
std::string build_cfx_insert(int ch0, int slot, uint16_t capsule_id, std::string_view file_name);
std::string build_cfx_bypass(int ch0, int slot, bool bypassed);
std::string build_cfx_preset(int ch0, int slot, int preset_index);
std::string build_cfx_param(int ch0, int slot, int param_index, float value);
std::string build_iem_bus_dsp(int bus1, bool eq_on, bool comp_on, bool rev_on, bool lim_on,
                              int low_x10, int mid_x10, int high_x10, int rev_pct, int width_pct, int ceil_x10);
std::string build_aux_master(int bus1, int gain_db_x10);
std::string build_recorder_cmd(bool record_on, int preroll_sec = 30);
std::string build_scene_cmd(std::string_view action, int slot0_63, int morph_ms = 0);
std::string build_on_air_cmd(bool locked);

bool extract_json_bool(std::string_view json, std::string_view key, bool& out);
bool extract_json_int(std::string_view json, std::string_view key, int& out);
bool extract_json_uint64(std::string_view json, std::string_view key, uint64_t& out);
bool extract_json_float(std::string_view json, std::string_view key, float& out);
bool extract_json_string(std::string_view json, std::string_view key, std::string& out);
bool extract_json_int_array(std::string_view json, std::string_view key, std::vector<int>& out);
bool is_valid_json_object(std::string_view json);

}  // namespace api_json

class ChronoApiClient {
public:
    ChronoApiClient();
    ~ChronoApiClient();

    ChronoApiClient(const ChronoApiClient&) = delete;
    ChronoApiClient& operator=(const ChronoApiClient&) = delete;

    void set_endpoint(const ServerEndpoint& ep);
    const ServerEndpoint& endpoint() const noexcept { return endpoint_; }

    void set_bearer_token(std::string token) { bearer_token_ = std::move(token); }
    const std::string& bearer_token() const noexcept { return bearer_token_; }

    void disconnect_keepalive() noexcept;

    HttpResponse http_get(std::string_view path, int timeout_ms = 600);
    HttpResponse http_post(std::string_view path, std::string_view json_body, int timeout_ms = 800);

    HttpResponse post_auth_login(std::string_view username, std::string_view password, int timeout_ms = 1800);
    HttpResponse get_auth_me();
    HttpResponse get_telemetry();
    HttpResponse get_audio_state();
    HttpResponse get_fabric_state();
    HttpResponse get_cfx_state();
    HttpResponse get_iem_state();
    HttpResponse get_sync_ptp_ltc();
    HttpResponse pull_lvdiag();

    // Auto-discover ChronoOS Xeon server on LAN via CLNK v2 (:50300) + CFAB2 (:50218) without blocking UI
    std::string discover_server_udp(int timeout_ms = 350) const;

private:
    HttpResponse http_request_once(std::string_view method, std::string_view path,
                                   std::string_view body, int timeout_ms, bool allow_retry);
    bool ensure_connected(int timeout_ms, std::string& err_out);

    ServerEndpoint endpoint_{};
    std::string    bearer_token_;
    intptr_t       ka_sock_ = -1;
};

}  // namespace chrono_control
