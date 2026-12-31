#include "chrono_api_client.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #ifndef NOMINMAX
    #define NOMINMAX
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
#else
  #include <arpa/inet.h>
  #include <fcntl.h>
  #include <netdb.h>
  #include <netinet/tcp.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
#endif

namespace chrono_control {

namespace {

#if defined(_WIN32)
using SocketHandle                    = SOCKET;
constexpr SocketHandle kInvalidSocket = INVALID_SOCKET;
void close_raw_socket(SocketHandle s) noexcept {
    if (s != INVALID_SOCKET) ::closesocket(s);
}
void ensure_wsa() noexcept {
    static const bool ok = []() {
        WSADATA wsa{};
        return ::WSAStartup(MAKEWORD(2, 2), &wsa) == 0;
    }();
    (void)ok;
}
bool set_nonblocking(SocketHandle s, bool nb) noexcept {
    u_long mode = nb ? 1UL : 0UL;
    return ::ioctlsocket(s, FIONBIO, &mode) == 0;
}
#else
using SocketHandle                    = int;
constexpr SocketHandle kInvalidSocket = -1;
void close_raw_socket(SocketHandle s) noexcept {
    if (s >= 0) ::close(s);
}
void ensure_wsa() noexcept {}
bool set_nonblocking(SocketHandle s, bool nb) noexcept {
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0) return false;
    return ::fcntl(s, F_SETFL, nb ? (flags | O_NONBLOCK) : (flags & ~O_NONBLOCK)) == 0;
}
#endif

bool wait_socket(SocketHandle s, bool for_write, int timeout_ms) noexcept {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{};
    tv.tv_sec  = std::max(0, timeout_ms) / 1000;
    tv.tv_usec = (std::max(0, timeout_ms) % 1000) * 1000;
    const int nfds =
#if defined(_WIN32)
        0;
#else
        s + 1;
#endif
    return ::select(nfds, for_write ? nullptr : &fds, for_write ? &fds : nullptr, nullptr, &tv) > 0;
}

std::string format_float(float v) {
    char buf[48]{};
    std::snprintf(buf, sizeof(buf), "%.3f", static_cast<double>(v));
    return std::string(buf);
}

bool find_json_value_start(std::string_view json, std::string_view key, size_t& out_pos) {
    const std::string needle = "\"" + std::string(key) + "\"";
    size_t pos = json.find(needle);
    while (pos != std::string_view::npos) {
        size_t i = pos + needle.size();
        while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
        if (i < json.size() && json[i] == ':') {
            ++i;
            while (i < json.size() && std::isspace(static_cast<unsigned char>(json[i]))) ++i;
            out_pos = i;
            return true;
        }
        pos = json.find(needle, pos + 1);
    }
    return false;
}

int parse_content_length_ci(std::string_view hdrs) {
    for (size_t i = 0; i < hdrs.size();) {
        size_t eol = hdrs.find("\r\n", i);
        if (eol == std::string_view::npos) eol = hdrs.size();
        std::string_view ln = hdrs.substr(i, eol - i);
        i = eol + 2;
        if (ln.size() >= 15) {
            bool match = true;
            const char* k = "content-length:";
            for (int c = 0; c < 15; ++c) {
                if (std::tolower(static_cast<unsigned char>(ln[c])) != k[c]) { match = false; break; }
            }
            if (match) {
                ln.remove_prefix(15);
                while (!ln.empty() && std::isspace(static_cast<unsigned char>(ln.front()))) ln.remove_prefix(1);
                return std::atoi(std::string(ln).c_str());
            }
        }
    }
    return -1;
}

bool header_wants_close_ci(std::string_view hdrs) {
    std::string low;
    low.reserve(hdrs.size());
    for (char c : hdrs) low.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    return low.find("connection: close") != std::string::npos;
}

}  // namespace

ServerEndpoint ServerEndpoint::parse(std::string_view text) {
    ServerEndpoint ep{};
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.remove_prefix(1);
    while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.remove_suffix(1);
    if (text.empty()) return ep;
    if (text.rfind("http://", 0) == 0) text.remove_prefix(7);
    if (text.rfind("https://", 0) == 0) text.remove_prefix(8);
    const size_t slash = text.find('/');
    if (slash != std::string_view::npos) text = text.substr(0, slash);
    const size_t colon = text.rfind(':');
    if (colon != std::string_view::npos && colon > 0 && colon + 1 < text.size()) {
        ep.host = std::string(text.substr(0, colon));
        const int p = std::atoi(std::string(text.substr(colon + 1)).c_str());
        if (p > 0 && p <= 65535) ep.port = static_cast<uint16_t>(p);
    } else if (!text.empty()) {
        ep.host = std::string(text);
    }
    return ep;
}

std::string ServerEndpoint::to_string() const {
    return host + ":" + std::to_string(port);
}

namespace api_json {

std::string escape_json(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (static_cast<unsigned char>(c) >= 0x20u) out.push_back(c);
                break;
        }
    }
    return out;
}

std::string build_auth_login(std::string_view username, std::string_view password) {
    return "{\"username\":\"" + escape_json(username) +
           "\",\"password\":\"" + escape_json(password) + "\"}";
}

std::string build_fabric_route(int src_ch, int dst_ch, bool connected, float gain_db) {
    return "{\"src\":" + std::to_string(src_ch) +
           ",\"dst\":" + std::to_string(dst_ch) +
           ",\"connected\":" + std::string(connected ? "true" : "false") +
           ",\"gain_db\":" + format_float(gain_db) + "}";
}

std::string build_matrix_xp(int src_ch, int dst_ch, bool enabled, float gain_db) {
    const int gx10 = static_cast<int>(gain_db * 10.0f + (gain_db >= 0.0f ? 0.5f : -0.5f));
    return "{\"src\":" + std::to_string(src_ch) +
           ",\"dst\":" + std::to_string(dst_ch) +
           ",\"enable\":" + std::string(enabled ? "1" : "0") +
           ",\"gain_x10\":" + std::to_string(gx10) +
           ",\"gain_db_x10\":" + std::to_string(gx10) + "}";
}

std::string build_cspl2_preamp(int ch1, float gain_db, bool phantom_48v, bool pad_20db,
                               bool hpf_80hz, bool polarity_inv, bool muted) {
    const int gain_x10 = static_cast<int>(gain_db * 10.0f + (gain_db >= 0.0f ? 0.5f : -0.5f));
    const int ch0 = (ch1 > 0) ? (ch1 - 1) : 0;
    return "{\"channel\":" + std::to_string(ch1) +
           ",\"ch\":" + std::to_string(ch0) +
           ",\"gain_db_x10\":" + std::to_string(gain_x10) +
           ",\"gain_db\":" + format_float(gain_db) +
           ",\"phantom_48v\":" + std::string(phantom_48v ? "1" : "0") +
           ",\"pad_on\":" + std::string(pad_20db ? "1" : "0") +
           ",\"hpf_80hz\":" + std::string(hpf_80hz ? "1" : "0") +
           ",\"hpf_hz\":" + std::string(hpf_80hz ? "80" : "0") +
           ",\"phase_inv\":" + std::string(polarity_inv ? "1" : "0") +
           ",\"muted\":" + std::string(muted ? "1" : "0") + "}";
}

std::string build_remote_pfl(std::string_view bus_type, int bus_index, bool active,
                             std::string_view codec, uint16_t udp_port) {
    int src_type = 1; // STAGE_PA
    if (bus_type == "channel") src_type = 0;
    else if (bus_type == "aux") src_type = 2;
    return "{\"src_type\":" + std::to_string(src_type) +
           ",\"src_idx\":" + std::to_string(bus_index) +
           ",\"bus_type\":\"" + escape_json(bus_type) +
           "\",\"bus_index\":" + std::to_string(bus_index) +
           ",\"active\":" + std::string(active ? "true" : "false") +
           ",\"codec\":\"" + escape_json(codec) +
           "\",\"udp_port\":" + std::to_string(udp_port) + "}";
}

std::string build_cfx_insert(int ch0, int slot, uint16_t capsule_id, std::string_view file_name) {
    return "{\"ch\":" + std::to_string(ch0) +
           ",\"slot\":" + std::to_string(slot) +
           ",\"capsule_id\":" + std::to_string(capsule_id) +
           ",\"file\":\"" + escape_json(file_name) + "\"}";
}

std::string build_cfx_bypass(int ch0, int slot, bool bypassed) {
    return "{\"ch\":" + std::to_string(ch0) +
           ",\"slot\":" + std::to_string(slot) +
           ",\"bypass\":" + std::string(bypassed ? "1" : "0") + "}";
}

std::string build_cfx_preset(int ch0, int slot, int preset_index) {
    return "{\"ch\":" + std::to_string(ch0) +
           ",\"slot\":" + std::to_string(slot) +
           ",\"preset_index\":" + std::to_string(preset_index) + "}";
}

std::string build_cfx_param(int ch0, int slot, int param_index, float value) {
    const int vx1000 = static_cast<int>(std::clamp(value, 0.0f, 1.5f) * 1000.0f + 0.5f);
    return "{\"ch\":" + std::to_string(ch0) +
           ",\"slot\":" + std::to_string(slot) +
           ",\"param_index\":" + std::to_string(param_index) +
           ",\"value_x1000\":" + std::to_string(vx1000) +
           ",\"value\":" + format_float(value) + "}";
}

std::string build_iem_bus_dsp(int bus1, bool eq_on, bool comp_on, bool rev_on, bool lim_on,
                              int low_x10, int mid_x10, int high_x10, int rev_pct, int width_pct, int ceil_x10) {
    return "{\"bus\":" + std::to_string(bus1) +
           ",\"eq_on\":" + std::string(eq_on ? "1" : "0") +
           ",\"comp_on\":" + std::string(comp_on ? "1" : "0") +
           ",\"reverb_on\":" + std::string(rev_on ? "1" : "0") +
           ",\"limiter_on\":" + std::string(lim_on ? "1" : "0") +
           ",\"low_db_x10\":" + std::to_string(low_x10) +
           ",\"mid_db_x10\":" + std::to_string(mid_x10) +
           ",\"high_db_x10\":" + std::to_string(high_x10) +
           ",\"reverb_mix_pct\":" + std::to_string(rev_pct) +
           ",\"width_pct\":" + std::to_string(width_pct) +
           ",\"ceiling_db_x10\":" + std::to_string(ceil_x10) + "}";
}

std::string build_aux_master(int bus1, int gain_db_x10) {
    return "{\"aux_bus_id\":" + std::to_string(bus1) +
           ",\"bus\":" + std::to_string(bus1) +
           ",\"master_gain_x10\":" + std::to_string(gain_db_x10) + "}";
}

std::string build_recorder_cmd(bool record_on, int preroll_sec) {
    return "{\"action\":\"" + std::string(record_on ? "start" : "stop") +
           "\",\"state\":" + std::string(record_on ? "2" : "1") +
           ",\"preroll_sec\":" + std::to_string(preroll_sec) + "}";
}

std::string build_scene_cmd(std::string_view action, int slot0_63, int morph_ms) {
    return "{\"action\":\"" + escape_json(action) +
           "\",\"slot\":" + std::to_string(slot0_63) +
           ",\"morph_ms\":" + std::to_string(morph_ms) + "}";
}

std::string build_on_air_cmd(bool locked) {
    return "{\"locked\":" + std::string(locked ? "1" : "0") + "}";
}

bool extract_json_bool(std::string_view json, std::string_view key, bool& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    if (json.substr(pos, 4) == "true")  { out = true; return true; }
    if (json.substr(pos, 5) == "false") { out = false; return true; }
    if (pos < json.size() && (json[pos] == '1' || json[pos] == '0')) {
        out = (json[pos] == '1');
        return true;
    }
    return false;
}

bool extract_json_int(std::string_view json, std::string_view key, int& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    std::string tmp(json.substr(pos, 32));
    char* endp = nullptr;
    const long v = std::strtol(tmp.c_str(), &endp, 10);
    if (endp == tmp.c_str()) return false;
    out = static_cast<int>(v);
    return true;
}

bool extract_json_uint64(std::string_view json, std::string_view key, uint64_t& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] == '-') return false;
    std::string tmp(json.substr(pos, 32));
    char* endp = nullptr;
    const unsigned long long v = std::strtoull(tmp.c_str(), &endp, 10);
    if (endp == tmp.c_str()) return false;
    out = static_cast<uint64_t>(v);
    return true;
}

bool extract_json_float(std::string_view json, std::string_view key, float& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    if (json.substr(pos, 4) == "null") return false;
    std::string tmp(json.substr(pos, 48));
    char* endp = nullptr;
    const float v = std::strtof(tmp.c_str(), &endp);
    if (endp == tmp.c_str()) return false;
    out = v;
    return true;
}

bool extract_json_string(std::string_view json, std::string_view key, std::string& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '"') return false;
    ++pos;
    std::string res;
    while (pos < json.size()) {
        const char c = json[pos++];
        if (c == '\\' && pos < json.size()) {
            res.push_back(json[pos++]);
            continue;
        }
        if (c == '"') {
            out = std::move(res);
            return true;
        }
        res.push_back(c);
    }
    return false;
}

bool extract_json_int_array(std::string_view json, std::string_view key, std::vector<int>& out) {
    size_t pos = 0;
    if (!find_json_value_start(json, key, pos)) return false;
    if (pos >= json.size() || json[pos] != '[') return false;
    const size_t end_b = json.find(']', pos + 1);
    if (end_b == std::string_view::npos) return false;
    out.clear();
    std::string_view arr = json.substr(pos + 1, end_b - pos - 1);
    size_t i = 0;
    while (i < arr.size()) {
        while (i < arr.size() && (std::isspace(static_cast<unsigned char>(arr[i])) || arr[i] == ',')) ++i;
        if (i >= arr.size()) break;
        size_t j = i;
        if (arr[j] == '-') ++j;
        while (j < arr.size() && std::isdigit(static_cast<unsigned char>(arr[j]))) ++j;
        if (j > i) {
            out.push_back(std::atoi(std::string(arr.substr(i, j - i)).c_str()));
            i = j;
        } else {
            ++i;
        }
    }
    return true;
}

bool is_valid_json_object(std::string_view json) {
    while (!json.empty() && std::isspace(static_cast<unsigned char>(json.front()))) json.remove_prefix(1);
    while (!json.empty() && std::isspace(static_cast<unsigned char>(json.back()))) json.remove_suffix(1);
    if (json.size() < 2 || json.front() != '{' || json.back() != '}') return false;
    int depth = 0;
    bool in_str = false, esc = false;
    for (char c : json) {
        if (in_str) {
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') in_str = false;
            continue;
        }
        if (c == '"') in_str = true;
        else if (c == '{' || c == '[') ++depth;
        else if (c == '}' || c == ']') { if (--depth < 0) return false; }
    }
    return !in_str && depth == 0;
}

}  // namespace api_json

ChronoApiClient::ChronoApiClient() {
    ensure_wsa();
    endpoint_ = ServerEndpoint::parse(kDefaultServerEndpoint);
}

ChronoApiClient::~ChronoApiClient() {
    disconnect_keepalive();
}

void ChronoApiClient::set_endpoint(const ServerEndpoint& ep) {
    if (ep != endpoint_) {
        disconnect_keepalive();
        endpoint_ = ep;
    }
}

void ChronoApiClient::disconnect_keepalive() noexcept {
    if (ka_sock_ != -1) {
        close_raw_socket(static_cast<SocketHandle>(ka_sock_));
        ka_sock_ = -1;
    }
}

bool ChronoApiClient::ensure_connected(int timeout_ms, std::string& err_out) {
    if (ka_sock_ != -1) return true;
    if (endpoint_.host.empty() || endpoint_.port == 0) {
        err_out = "Невірна адреса сервера";
        return false;
    }

    addrinfo hints{};
    hints.ai_family   = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* res     = nullptr;
    const std::string port_str = std::to_string(endpoint_.port);
    if (::getaddrinfo(endpoint_.host.c_str(), port_str.c_str(), &hints, &res) != 0 || !res) {
        err_out = "Не вдалося знайти хост DNS/mDNS";
        return false;
    }

    SocketHandle sock = ::socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (sock == kInvalidSocket) {
        ::freeaddrinfo(res);
        err_out = "Помилка створення TCP-сокета";
        return false;
    }

    int one = 1;
    (void)::setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&one), sizeof(one));
    set_nonblocking(sock, true);
    const int cres = ::connect(sock, res->ai_addr, static_cast<int>(res->ai_addrlen));
    ::freeaddrinfo(res);
    if (cres != 0) {
        if (!wait_socket(sock, true, timeout_ms)) {
            close_raw_socket(sock);
            err_out = "Таймаут підключення";
            return false;
        }
        int so_err = 0;
        socklen_t len = sizeof(so_err);
        if (::getsockopt(sock, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&so_err), &len) != 0 || so_err != 0) {
            close_raw_socket(sock);
            err_out = "З'єднання відхилено";
            return false;
        }
    }
    ka_sock_ = static_cast<intptr_t>(sock);
    return true;
}

HttpResponse ChronoApiClient::http_request_once(std::string_view method, std::string_view path,
                                                std::string_view body, int timeout_ms, bool allow_retry) {
    HttpResponse resp{};
    const bool had_existing_sock = (ka_sock_ != -1);
    if (!ensure_connected(timeout_ms, resp.error)) {
        return resp;
    }
    SocketHandle sock = static_cast<SocketHandle>(ka_sock_);

    std::string req;
    req.reserve(256 + body.size());
    req += std::string(method) + " " + std::string(path) + " HTTP/1.1\r\n";
    req += "Host: " + endpoint_.to_string() + "\r\n";
    req += "User-Agent: ChronoControl/2.4.0\r\n";
    req += "Connection: keep-alive\r\n";
    if (!bearer_token_.empty()) {
        req += "Authorization: Bearer " + bearer_token_ + "\r\n";
    }
    if (!body.empty()) {
        req += "Content-Type: application/json\r\n";
        req += "Content-Length: " + std::to_string(body.size()) + "\r\n";
    }
    req += "\r\n";
    req += body;

    size_t sent_total = 0;
    while (sent_total < req.size()) {
        if (!wait_socket(sock, true, timeout_ms)) {
            disconnect_keepalive();
            if (had_existing_sock && allow_retry) {
                return http_request_once(method, path, body, timeout_ms, false);
            }
            resp.error = "Таймаут відправки";
            return resp;
        }
        const int n = ::send(sock, req.data() + sent_total, static_cast<int>(req.size() - sent_total), 0);
        if (n <= 0) {
            disconnect_keepalive();
            if (had_existing_sock && allow_retry) {
                return http_request_once(method, path, body, timeout_ms, false);
            }
            resp.error = "Помилка відправки";
            return resp;
        }
        sent_total += static_cast<size_t>(n);
    }

    std::string raw;
    raw.reserve(8192);
    char buf[8192];
    size_t hdr_end = std::string::npos;
    int content_len = -1;

    while (true) {
        if (!wait_socket(sock, false, timeout_ms)) {
            disconnect_keepalive();
            if (raw.empty() && had_existing_sock && allow_retry) {
                return http_request_once(method, path, body, timeout_ms, false);
            }
            resp.error = "Таймаут відповіді";
            return resp;
        }
        const int n = ::recv(sock, buf, sizeof(buf), 0);
        if (n <= 0) {
            disconnect_keepalive();
            if (raw.empty() && had_existing_sock && allow_retry) {
                return http_request_once(method, path, body, timeout_ms, false);
            }
            break;
        }
        raw.append(buf, static_cast<size_t>(n));
        if (hdr_end == std::string::npos) {
            hdr_end = raw.find("\r\n\r\n");
            if (hdr_end != std::string::npos) {
                content_len = parse_content_length_ci(std::string_view(raw).substr(0, hdr_end));
            }
        }
        if (hdr_end != std::string::npos && content_len >= 0) {
            if (raw.size() >= hdr_end + 4 + static_cast<size_t>(content_len)) {
                break;
            }
        }
        if (raw.size() > 4 * 1024 * 1024) {
            disconnect_keepalive();
            break;
        }
    }

    if (hdr_end == std::string::npos) {
        disconnect_keepalive();
        resp.error = "Неповна HTTP-відповідь";
        return resp;
    }

    std::string_view hdr_view(raw.data(), hdr_end);
    if (header_wants_close_ci(hdr_view) || content_len < 0) {
        disconnect_keepalive();
    }

    const size_t sp1 = hdr_view.find(' ');
    if (sp1 != std::string_view::npos) {
        resp.status_code = std::atoi(std::string(hdr_view.substr(sp1 + 1, 3)).c_str());
    }
    const size_t body_off = hdr_end + 4;
    const size_t body_len = (content_len >= 0 && body_off + static_cast<size_t>(content_len) <= raw.size())
                                ? static_cast<size_t>(content_len)
                                : (raw.size() - body_off);
    resp.body = raw.substr(body_off, body_len);
    resp.ok   = (resp.status_code >= 200 && resp.status_code < 300);
    if (!resp.ok && resp.error.empty()) {
        resp.error = "HTTP " + std::to_string(resp.status_code);
    }
    return resp;
}

HttpResponse ChronoApiClient::http_get(std::string_view path, int timeout_ms) {
    return http_request_once("GET", path, {}, timeout_ms, true);
}

HttpResponse ChronoApiClient::http_post(std::string_view path, std::string_view json_body, int timeout_ms) {
    return http_request_once("POST", path, json_body, timeout_ms, true);
}

HttpResponse ChronoApiClient::post_auth_login(std::string_view username, std::string_view password, int timeout_ms) {
    return http_post("/api/v1/auth/login", api_json::build_auth_login(username, password), timeout_ms);
}

HttpResponse ChronoApiClient::get_auth_me()        { return http_get("/api/v1/auth/me", 800); }
HttpResponse ChronoApiClient::get_telemetry()      { return http_get("/api/v1/telemetry", 600); }
HttpResponse ChronoApiClient::get_audio_state()    { return http_get("/api/v1/audio/state", 700); }
HttpResponse ChronoApiClient::get_fabric_state()   { return http_get("/api/v1/fabric/state", 700); }
HttpResponse ChronoApiClient::get_cfx_state()      { return http_get("/api/v1/dsp/cfx/state", 700); }
HttpResponse ChronoApiClient::get_iem_state()      { return http_get("/api/v1/iem/state", 700); }
HttpResponse ChronoApiClient::get_sync_ptp_ltc()   { return http_get("/api/v1/sync/ptp_ltc", 600); }
HttpResponse ChronoApiClient::pull_lvdiag()        { return http_get("/api/v1/diagnostics/lvdiag", 1500); }

std::string ChronoApiClient::discover_server_udp(int timeout_ms) const {
    ensure_wsa();
    SocketHandle s = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == kInvalidSocket) return {};
    int one = 1;
    (void)::setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&one), sizeof(one));
    (void)::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&one), sizeof(one));

    // Send an active CLNK v2 discovery probe on :50300 -> Xeon replies immediately (< 5 ms) by unicast!
    uint8_t probe[47]{};
    probe[0] = 'C'; probe[1] = 'L'; probe[2] = 'N'; probe[3] = 'K';
    probe[4] = 5;   probe[5] = 2;
    const char* nm = "ChronoControl";
    std::memcpy(probe + 6, nm, std::strlen(nm));
    probe[38] = 0xCA; probe[39] = 0xC3; // 50122
    probe[40] = 1;
    probe[41] = 64; probe[42] = 0;

    sockaddr_in bcast{};
    bcast.sin_family      = AF_INET;
    bcast.sin_port        = htons(kClnkDiscPort);
    bcast.sin_addr.s_addr = htonl(INADDR_BROADCAST);
    (void)::sendto(s, reinterpret_cast<const char*>(probe), 47, 0,
                   reinterpret_cast<const sockaddr*>(&bcast), sizeof(bcast));

    // Also probe directed /24 subnet broadcast if local route exists
    {
        SocketHandle rs = ::socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        if (rs != kInvalidSocket) {
            sockaddr_in md{};
            md.sin_family = AF_INET;
            md.sin_port   = htons(kCfab2UdpPort);
            ::inet_pton(AF_INET, "239.255.50.200", &md.sin_addr);
            if (::connect(rs, reinterpret_cast<const sockaddr*>(&md), sizeof(md)) == 0) {
                sockaddr_in loc{};
                socklen_t llen = sizeof(loc);
                if (::getsockname(rs, reinterpret_cast<sockaddr*>(&loc), &llen) == 0) {
                    uint32_t hip = ntohl(loc.sin_addr.s_addr);
                    if ((hip >> 24) != 127 && hip != 0) {
                        sockaddr_in sb = bcast;
                        sb.sin_addr.s_addr = htonl((hip & 0xFFFFFF00u) | 0xFFu);
                        (void)::sendto(s, reinterpret_cast<const char*>(probe), 47, 0,
                                       reinterpret_cast<const sockaddr*>(&sb), sizeof(sb));
                    }
                }
            }
            close_raw_socket(rs);
        }
    }

    std::string found;
    if (wait_socket(s, false, timeout_ms)) {
        uint8_t rbuf[512]{};
        sockaddr_in src{};
        socklen_t slen = sizeof(src);
        const int n = ::recvfrom(s, reinterpret_cast<char*>(rbuf), sizeof(rbuf), 0,
                                 reinterpret_cast<sockaddr*>(&src), &slen);
        if (n >= 16 && rbuf[0] == 'C' && rbuf[1] == 'L' && rbuf[2] == 'N' && rbuf[3] == 'K') {
            char ipstr[INET_ADDRSTRLEN]{};
            if (::inet_ntop(AF_INET, &src.sin_addr, ipstr, sizeof(ipstr)) != nullptr && ipstr[0] != '\0') {
                found = std::string(ipstr) + ":8080";
            }
        }
    }
    close_raw_socket(s);
    return found;
}

}  // namespace chrono_control
