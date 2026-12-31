#include "remote_pfl_audio.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>

#if defined(_WIN32)
  #ifndef WIN32_LEAN_AND_MEAN
    #define WIN32_LEAN_AND_MEAN
  #endif
  #include <winsock2.h>
  #include <ws2tcpip.h>
  #include <audioclient.h>
  #include <mmdeviceapi.h>
  #include <objbase.h>
#elif defined(__APPLE__)
  #include <AudioToolbox/AudioToolbox.h>
  #include <arpa/inet.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
#else
  #include <arpa/inet.h>
  #include <sys/select.h>
  #include <sys/socket.h>
  #include <unistd.h>
#endif

namespace chrono_control {

namespace {

inline float linear_to_dbfs(float peak) noexcept {
    if (peak <= 1e-6f) return -120.0f;
    const float db = 20.0f * std::log10(peak);
    return std::clamp(db, -120.0f, 0.0f);
}

inline int32_t read_s24_le(const uint8_t* p) noexcept {
    uint32_t v = static_cast<uint32_t>(p[0]) |
                 (static_cast<uint32_t>(p[1]) << 8) |
                 (static_cast<uint32_t>(p[2]) << 16);
    if (v & 0x00800000u) v |= 0xFF000000u;
    return static_cast<int32_t>(v);
}

}  // namespace

RemotePflEngine::~RemotePflEngine() {
    stop();
}

void RemotePflEngine::set_volume_db(float db) noexcept {
    const float clamped = std::clamp(db, -60.0f, 0.0f);
    volume_db_.store(clamped, std::memory_order_relaxed);
    const float lin = (clamped <= -59.5f) ? 0.0f : std::pow(10.0f, clamped / 20.0f);
    linear_gain_.store(lin, std::memory_order_relaxed);
}

size_t RemotePflEngine::decode_packet_rt(const uint8_t* data, size_t len) noexcept {
    if (!data || len < sizeof(PflPacketHeader)) return 0;
    if (data[0] != 'C' || data[1] != 'P' || data[2] != 'F' || data[3] != 'L') return 0;

    PflPacketHeader hdr{};
    std::memcpy(&hdr, data, sizeof(hdr));
    if (hdr.channels != 2 || hdr.frames == 0 || hdr.frames > dec_l_.size()) return 0;

    const uint8_t* payload = data + sizeof(PflPacketHeader);
    const size_t   plen    = len - sizeof(PflPacketHeader);
    const size_t   frames  = hdr.frames;
    constexpr float kInv24 = 1.0f / 8388608.0f;

    if (hdr.codec_id == 0) {
        // PCM24 little-endian interleaved stereo (6 bytes/frame)
        if (plen < frames * 6) return 0;
        for (size_t i = 0; i < frames; ++i) {
            dec_l_[i] = static_cast<float>(read_s24_le(payload + i * 6 + 0)) * kInv24;
            dec_r_[i] = static_cast<float>(read_s24_le(payload + i * 6 + 3)) * kInv24;
        }
    } else if (hdr.codec_id == 1) {
        // Sovereign ULAC-256 first-order delta predictor stereo (int16 residual + int24 seed)
        // Seed: 6 bytes (L24, R24) + (frames - 1) * 4 bytes (dL16, dR16)
        if (plen < 6 + (frames - 1) * 4) return 0;
        int32_t acc_l = read_s24_le(payload + 0);
        int32_t acc_r = read_s24_le(payload + 3);
        dec_l_[0]     = static_cast<float>(acc_l) * kInv24;
        dec_r_[0]     = static_cast<float>(acc_r) * kInv24;
        const uint8_t* dp = payload + 6;
        for (size_t i = 1; i < frames; ++i) {
            const int16_t dl = static_cast<int16_t>(
                static_cast<uint16_t>(dp[(i - 1) * 4 + 0]) |
                (static_cast<uint16_t>(dp[(i - 1) * 4 + 1]) << 8));
            const int16_t dr = static_cast<int16_t>(
                static_cast<uint16_t>(dp[(i - 1) * 4 + 2]) |
                (static_cast<uint16_t>(dp[(i - 1) * 4 + 3]) << 8));
            acc_l += static_cast<int32_t>(dl) << 4;
            acc_r += static_cast<int32_t>(dr) << 4;
            dec_l_[i] = std::clamp(static_cast<float>(acc_l) * kInv24, -1.0f, 1.0f);
            dec_r_[i] = std::clamp(static_cast<float>(acc_r) * kInv24, -1.0f, 1.0f);
        }
    } else {
        return 0;
    }

    rx_packets_.fetch_add(1, std::memory_order_relaxed);
    return ring_.push_planar_rt(dec_l_.data(), dec_r_.data(), frames);
}

void RemotePflEngine::pull_audio_block_rt(float* out_l, float* out_r, size_t frames) noexcept {
    ring_.pop_planar_rt(out_l, out_r, frames);
    const float gain = linear_gain_.load(std::memory_order_relaxed);
    float pk_l       = 0.0f;
    float pk_r       = 0.0f;
    for (size_t i = 0; i < frames; ++i) {
        const float l = out_l[i] * gain;
        const float r = out_r[i] * gain;
        out_l[i]      = l;
        out_r[i]      = r;
        const float al = std::fabs(l);
        const float ar = std::fabs(r);
        if (al > pk_l) pk_l = al;
        if (ar > pk_r) pk_r = ar;
    }
    peak_l_dbfs_.store(linear_to_dbfs(pk_l), std::memory_order_relaxed);
    peak_r_dbfs_.store(linear_to_dbfs(pk_r), std::memory_order_relaxed);
}

bool RemotePflEngine::start(uint16_t udp_port) {
    if (running_.exchange(true)) return true;
    ring_.reset();
    rx_packets_.store(0, std::memory_order_relaxed);
    udp_thread_   = std::thread(&RemotePflEngine::udp_rx_loop, this, udp_port);
    audio_thread_ = std::thread(&RemotePflEngine::audio_playback_loop, this);
    return true;
}

void RemotePflEngine::stop() {
    if (!running_.exchange(false)) return;
    if (udp_thread_.joinable()) udp_thread_.join();
    if (audio_thread_.joinable()) audio_thread_.join();
    peak_l_dbfs_.store(-120.0f, std::memory_order_relaxed);
    peak_r_dbfs_.store(-120.0f, std::memory_order_relaxed);
}

void RemotePflEngine::udp_rx_loop(uint16_t port) {
#if defined(_WIN32)
    WSADATA wsa{};
    (void)::WSAStartup(MAKEWORD(2, 2), &wsa);
    SOCKET sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == INVALID_SOCKET) return;
#else
    int sock = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return;
#endif

    int reuse = 1;
    ::setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char*>(&reuse), sizeof(reuse));

    sockaddr_in addr{};
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons(port);
    addr.sin_addr.s_addr = INADDR_ANY;
    if (::bind(sock, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) != 0) {
#if defined(_WIN32)
        ::closesocket(sock);
#else
        ::close(sock);
#endif
        return;
    }

    std::array<uint8_t, 2048> pkt{};
    while (running_.load(std::memory_order_relaxed)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(sock, &rfds);
        timeval tv{0, 20000};
#if defined(_WIN32)
        const int r = ::select(0, &rfds, nullptr, nullptr, &tv);
#else
        const int r = ::select(sock + 1, &rfds, nullptr, nullptr, &tv);
#endif
        if (r > 0) {
            const int n = ::recv(sock, reinterpret_cast<char*>(pkt.data()),
                                 static_cast<int>(pkt.size()), 0);
            if (n > 0) {
                (void)decode_packet_rt(pkt.data(), static_cast<size_t>(n));
            }
        }
    }

#if defined(_WIN32)
    ::closesocket(sock);
#else
    ::close(sock);
#endif
}

void RemotePflEngine::audio_playback_loop() {
#if defined(_WIN32)
    const HRESULT com_hr = ::CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice*           device     = nullptr;
    IAudioClient*        client     = nullptr;
    IAudioRenderClient*  render     = nullptr;
    WAVEFORMATEX*        mix_fmt    = nullptr;

    bool wasapi_ready = false;
    UINT32 buf_frames = 0;

    if (SUCCEEDED(::CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                                     __uuidof(IMMDeviceEnumerator),
                                     reinterpret_cast<void**>(&enumerator))) && enumerator) {
        if (SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) && device) {
            if (SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr,
                                           reinterpret_cast<void**>(&client))) && client) {
                if (SUCCEEDED(client->GetMixFormat(&mix_fmt)) && mix_fmt) {
                    const REFERENCE_TIME hns_buf = 200000;  // 20 ms shared-mode low-latency
                    if (SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hns_buf, 0, mix_fmt, nullptr)) &&
                        SUCCEEDED(client->GetBufferSize(&buf_frames)) &&
                        SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient),
                                                     reinterpret_cast<void**>(&render))) && render) {
                        if (SUCCEEDED(client->Start())) {
                            wasapi_ready = true;
                        }
                    }
                }
            }
        }
    }

    std::array<float, 512> block_l{};
    std::array<float, 512> block_r{};

    while (running_.load(std::memory_order_relaxed)) {
        if (wasapi_ready && render && mix_fmt && buf_frames > 0) {
            UINT32 padding = 0;
            if (SUCCEEDED(client->GetCurrentPadding(&padding)) && padding < buf_frames) {
                const UINT32 avail = std::min<UINT32>(buf_frames - padding, 256u);
                if (avail > 0) {
                    BYTE* dst = nullptr;
                    if (SUCCEEDED(render->GetBuffer(avail, &dst)) && dst) {
                        pull_audio_block_rt(block_l.data(), block_r.data(), avail);
                        const WORD chs = std::max<WORD>(1, mix_fmt->nChannels);
                        float* fdst    = reinterpret_cast<float*>(dst);
                        if (mix_fmt->wBitsPerSample == 32) {
                            for (UINT32 i = 0; i < avail; ++i) {
                                fdst[i * chs + 0] = block_l[i];
                                if (chs >= 2) fdst[i * chs + 1] = block_r[i];
                                for (WORD c = 2; c < chs; ++c) fdst[i * chs + c] = 0.0f;
                            }
                        } else {
                            std::memset(dst, 0, static_cast<size_t>(avail) * mix_fmt->nBlockAlign);
                        }
                        (void)render->ReleaseBuffer(avail, 0);
                    }
                }
            }
        } else {
            pull_audio_block_rt(block_l.data(), block_r.data(), 240);
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
    }

    if (wasapi_ready && client) (void)client->Stop();
    if (mix_fmt) ::CoTaskMemFree(mix_fmt);
    if (render) render->Release();
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    if (SUCCEEDED(com_hr)) ::CoUninitialize();
#else
    std::array<float, 256> block_l{};
    std::array<float, 256> block_r{};
    while (running_.load(std::memory_order_relaxed)) {
        pull_audio_block_rt(block_l.data(), block_r.data(), 240);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
#endif
}

}  // namespace chrono_control
