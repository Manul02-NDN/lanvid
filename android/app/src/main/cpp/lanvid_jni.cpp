// LanVid Android JNI Bridge:
//  - Zero-copy YUV_420_888 direct ByteBuffer encoding (Camera2) -> liblanvid_core.so
//  - Zero-copy RGBA_8888 direct ByteBuffer encoding (MediaProjection) -> liblanvid_core.so
//  - Low-latency ANativeWindow video rendering thread (hardware-composed SurfaceView)
//  - Low-latency native AAudio playback stream pulling directly from lock-free AudioJitterBuffer

#include <aaudio/AAudio.h>
#include <android/hardware_buffer.h>
#include <android/hardware_buffer_jni.h>
#include <android/log.h>
#include <android/native_window.h>
#include <android/native_window_jni.h>
#include <media/NdkImage.h>
#include <media/NdkImageReader.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <jni.h>
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
#include <ullc/android_live_tx.hpp>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <thread>
#include <vector>

#include "lanvid/lanvid_sdk.h"
#include "lanvid/ullc_lab_c_api.h"

#define LV_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "LanVidJNI", __VA_ARGS__)
#define LV_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "LanVidJNI", __VA_ARGS__)

namespace {

// Separate locks for sender and receiver lifecycles (lock ordering: g_ti_mu -> g_sender_mu).
// Shared mutex allows concurrent video, urgent audio, stats, and Tally IDR calls without blocking each other!
std::shared_mutex g_sender_mu;
LvSenderHandle* g_sender = nullptr;
std::atomic<bool> g_sender_running{false};
std::atomic<uint8_t> g_pipeline_profile{LV_PROFILE_STAGE_ULL};

std::mutex g_receiver_mu;
LvReceiverHandle* g_receiver = nullptr;

// Native Window surface renderer state
std::mutex g_surf_mu;
ANativeWindow* g_window = nullptr;
uint64_t g_window_gen = 0;
std::thread g_render_thread;
std::atomic<bool> g_render_stop{false};

// Native AAudio playback state (guarded by g_receiver_mu)
AAudioStream* g_audio_stream = nullptr;
std::atomic<bool> g_audio_active{false};

std::string json_escape(const char* s, size_t max_len) {
    std::string out;
    if (!s) return out;
    out.reserve(max_len);
    for (size_t i = 0; i < max_len && s[i] != '\0'; ++i) {
        const unsigned char c = static_cast<unsigned char>(s[i]);
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char esc[8];
                    std::snprintf(esc, sizeof(esc), "\\u%04x", unsigned(c));
                    out += esc;
                } else {
                    out.push_back(static_cast<char>(c));
                }
                break;
        }
    }
    return out;
}

aaudio_data_callback_result_t aaudio_data_cb(AAudioStream*, void* user_data, void* audio_data,
                                             int32_t num_frames) {
    auto* rx = static_cast<LvReceiverHandle*>(user_data);
    auto* out = static_cast<int16_t*>(audio_data);
    if (!rx || !out || num_frames <= 0) return AAUDIO_CALLBACK_RESULT_CONTINUE;
    lv_receiver_pop_audio_pcm16(rx, out, num_frames);
    return AAUDIO_CALLBACK_RESULT_CONTINUE;
}

void aaudio_error_cb(AAudioStream*, void*, aaudio_result_t error) {
    LV_LOGE("AAudio stream disconnected/error (%d); marking inactive", int(error));
    g_audio_active.store(false, std::memory_order_release);
}

void start_aaudio_locked(LvReceiverHandle* rx) {
    if (g_audio_stream || !rx) return;
    AAudioStreamBuilder* builder = nullptr;
    if (AAudio_createStreamBuilder(&builder) != AAUDIO_OK || !builder) return;

    AAudioStreamBuilder_setDirection(builder, AAUDIO_DIRECTION_OUTPUT);
    AAudioStreamBuilder_setSampleRate(builder, 48000);
    AAudioStreamBuilder_setChannelCount(builder, 2);
    AAudioStreamBuilder_setFormat(builder, AAUDIO_FORMAT_PCM_I16);
    AAudioStreamBuilder_setSharingMode(builder, AAUDIO_SHARING_MODE_SHARED);
    AAudioStreamBuilder_setPerformanceMode(builder, AAUDIO_PERFORMANCE_MODE_LOW_LATENCY);
    AAudioStreamBuilder_setDataCallback(builder, aaudio_data_cb, rx);
    AAudioStreamBuilder_setErrorCallback(builder, aaudio_error_cb, rx);

    AAudioStream* stream = nullptr;
    if (AAudioStreamBuilder_openStream(builder, &stream) == AAUDIO_OK && stream) {
        if (AAudioStream_requestStart(stream) == AAUDIO_OK) {
            g_audio_stream = stream;
            g_audio_active.store(true, std::memory_order_release);
            LV_LOGI("AAudio low-latency playback started (48kHz stereo PCM16)");
        } else {
            AAudioStream_close(stream);
        }
    }
    AAudioStreamBuilder_delete(builder);
}

void stop_aaudio_locked() {
    g_audio_active.store(false, std::memory_order_release);
    if (g_audio_stream) {
        AAudioStream_requestStop(g_audio_stream);
        AAudioStream_close(g_audio_stream);
        g_audio_stream = nullptr;
    }
}

void stop_render_loop_locked() {
    g_render_stop.store(true, std::memory_order_release);
    if (g_render_thread.joinable()) g_render_thread.join();
}

void start_render_loop_locked(LvReceiverHandle* rx) {
    stop_render_loop_locked();
    g_render_stop.store(false, std::memory_order_release);
    g_render_thread = std::thread([rx]() {
        std::vector<uint8_t> rgba;
        uint32_t last_seq = 0;
        int cur_w = 0, cur_h = 0;
        uint64_t seen_win_gen = 0;

        while (!g_render_stop.load(std::memory_order_relaxed)) {
            int w = 0, h = 0;
            int rc = lv_receiver_get_latest_frame(rx, rgba.data(), rgba.size(), &w, &h, &last_seq, 1);
            if (rc == -1 && w > 0 && h > 0 && w <= 7680 && h <= 4320) {
                rgba.resize(size_t(w) * size_t(h) * 4);
                rc = lv_receiver_get_latest_frame(rx, rgba.data(), rgba.size(), &w, &h, &last_seq, 1);
            }
            if (rc == 1 && w > 0 && h > 0) {
                std::lock_guard<std::mutex> slk(g_surf_mu);
                if (g_window) {
                    if (g_window_gen != seen_win_gen || w != cur_w || h != cur_h) {
                        ANativeWindow_setBuffersGeometry(g_window, w, h, WINDOW_FORMAT_RGBA_8888);
                        cur_w = w;
                        cur_h = h;
                        seen_win_gen = g_window_gen;
                    }
                    ANativeWindow_Buffer wb{};
                    if (ANativeWindow_lock(g_window, &wb, nullptr) == 0 && wb.bits) {
                        const int copy_w = std::min(w, wb.width);
                        const int copy_h = std::min(h, wb.height);
                        const size_t row_bytes = size_t(copy_w) * 4;
                        auto* dst = static_cast<uint8_t*>(wb.bits);
                        for (int y = 0; y < copy_h; ++y) {
                            std::memcpy(dst + size_t(y) * size_t(wb.stride) * 4,
                                        rgba.data() + size_t(y) * size_t(w) * 4, row_bytes);
                        }
                        ANativeWindow_unlockAndPost(g_window);
                    }
                }
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
    });
}

std::string jstr_to_std(JNIEnv* env, jstring js) {
    if (!js) return {};
    const char* c = env->GetStringUTFChars(js, nullptr);
    std::string out(c ? c : "");
    if (c) env->ReleaseStringUTFChars(js, c);
    return out;
}

}  // namespace

extern "C" {

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeInit(JNIEnv*, jclass) {
    return lv_init();
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeGetVersion(JNIEnv* env, jclass) {
    return env->NewStringUTF(lv_get_version_string());
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeGetSimdInfo(JNIEnv* env, jclass) {
    return env->NewStringUTF(lv_get_cpu_simd_info());
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeEnumerateDevices(JNIEnv* env, jclass) {
    char* j = lv_enumerate_devices();
    jstring out = env->NewStringUTF(j ? j : "{}");
    lv_free_string(j);
    return out;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeScanLan(JNIEnv* env, jclass,
                                                                         jint timeout_ms) {
    char* j = lv_discovery_scan(timeout_ms);
    jstring out = env->NewStringUTF(j ? j : "[]");
    lv_free_string(j);
    return out;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeScanLanPort(JNIEnv* env, jclass,
                                                                             jint timeout_ms,
                                                                             jint discovery_port) {
    const uint16_t dp = uint16_t(std::clamp(int(discovery_port), 0, 65535));
    char* j = lv_discovery_scan_port(timeout_ms, dp);
    jstring out = env->NewStringUTF(j ? j : "[]");
    lv_free_string(j);
    return out;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeSenderAddDestination(
    JNIEnv* env, jclass, jstring ip, jint port) {
    std::unique_lock<std::shared_mutex> lk(g_sender_mu);
    if (!g_sender) g_sender = lv_sender_create();
    if (!g_sender) return JNI_FALSE;
    const std::string dst = jstr_to_std(env, ip);
    if (dst.empty() || port <= 0 || port > 65535) return JNI_FALSE;
    return lv_sender_add_destination(g_sender, dst.c_str(), uint16_t(port)) == LV_OK ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeSenderRemoveDestination(
    JNIEnv* env, jclass, jstring ip, jint port) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (!g_sender) return JNI_FALSE;
    const std::string dst = jstr_to_std(env, ip);
    if (dst.empty() || port <= 0 || port > 65535) return JNI_FALSE;
    return lv_sender_remove_destination(g_sender, dst.c_str(), uint16_t(port)) == LV_OK ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSenderClearExtraDestinations(
    JNIEnv*, jclass) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender) lv_sender_clear_extra_destinations(g_sender);
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeStartSender(
    JNIEnv* env, jclass, jstring dest_ip, jint dest_port, jint width, jint height, jint fps,
    jint quality, jint fec_group, jboolean adaptive, jint codec, jint bitrate_kbps) {
    std::unique_lock<std::shared_mutex> lk(g_sender_mu);
    g_sender_running.store(false, std::memory_order_release);
    if (!g_sender) g_sender = lv_sender_create();
    else lv_sender_stop(g_sender);
    if (!g_sender) return JNI_FALSE;
    LV_SenderConfig sc{};
    lv_sdk_sender_config_default(&sc);
    const std::string ip = jstr_to_std(env, dest_ip);
    std::snprintf(sc.dest_ip, sizeof(sc.dest_ip), "%s", ip.c_str());
    sc.dest_port = uint16_t(std::clamp(int(dest_port), 1024, 65535));
    sc.width = width;
    sc.height = height;
    sc.fps = double(fps > 0 ? fps : 60);
    sc.quality = std::clamp(int(quality), 10, 98);
    sc.fec_group_size = std::max(0, int(fec_group));
    sc.adaptive_quality = adaptive ? 1 : 0;
    sc.codec = std::clamp(int(codec), 0, 2);
    sc.bitrate_kbps = uint32_t(std::clamp(int(bitrate_kbps), 250, 150000));
    sc.keyframe_interval = uint32_t(std::max(48, int(sc.fps * 2.0 + 0.5)));
    sc.q_min = 35;
    sc.q_max = 85;
    sc.threads = 0;
    // Apply pipeline profile BEFORE lv_sdk_sender_start so UdpSender and its HW encoder initialize
    // with Broadcast HQ (proportional HEVC bitrate + continuous TX pacing + Micro-ARQ ring) from frame 0.
    lv_sender_set_pipeline_profile(g_sender, g_pipeline_profile.load(std::memory_order_acquire));
    const bool ok = lv_sdk_sender_start(g_sender, &sc) == LV_OK;
    g_sender_running.store(ok, std::memory_order_release);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetAudioLatencyMs(JNIEnv*, jclass,
                                                                                jint latency_ms) {
    std::lock_guard<std::mutex> lk(g_receiver_mu);
    if (g_receiver) {
        lv_receiver_set_audio_target_ms(g_receiver, double(std::clamp(int(latency_ms), 5, 250)));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeStopSender(JNIEnv*, jclass) {
    g_sender_running.store(false, std::memory_order_release);
    std::unique_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender) lv_sender_stop(g_sender);
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativePushYuv420(
    JNIEnv* env, jclass, jobject y_buf, jobject u_buf, jobject v_buf, jint width, jint height,
    jint y_stride, jint u_stride, jint v_stride, jint uv_pixel_stride, jint rotation_deg,
    jboolean mirror_h, jlong timestamp_us) {
    thread_local bool tx_prio_elevated = false;
    if (!tx_prio_elevated) {
        (void)setpriority(PRIO_PROCESS, 0, -10);
        tx_prio_elevated = true;
    }
    if (!g_sender_running.load(std::memory_order_acquire) || !y_buf || !u_buf || !v_buf ||
        width <= 0 || height <= 0 || y_stride < width || u_stride <= 0 || v_stride <= 0)
        return JNI_FALSE;
    const jlong y_cap = env->GetDirectBufferCapacity(y_buf);
    const jlong u_cap = env->GetDirectBufferCapacity(u_buf);
    const jlong v_cap = env->GetDirectBufferCapacity(v_buf);
    const int uv_pix = uv_pixel_stride > 0 ? uv_pixel_stride : 1;
    const jlong y_need = jlong(height - 1) * jlong(y_stride) + jlong(width);
    const jlong uv_h = jlong((height + 1) / 2);
    const jlong uv_w = jlong((width + 1) / 2);
    const jlong u_need = (uv_h - 1) * jlong(u_stride) + (uv_w - 1) * jlong(uv_pix) + 1;
    const jlong v_need = (uv_h - 1) * jlong(v_stride) + (uv_w - 1) * jlong(uv_pix) + 1;
    if (y_cap < y_need || u_cap < u_need || v_cap < v_need) return JNI_FALSE;

    LV_YuvPlanes yp{};
    yp.plane_y = static_cast<const uint8_t*>(env->GetDirectBufferAddress(y_buf));
    yp.plane_u = static_cast<const uint8_t*>(env->GetDirectBufferAddress(u_buf));
    yp.plane_v = static_cast<const uint8_t*>(env->GetDirectBufferAddress(v_buf));
    if (!yp.plane_y || !yp.plane_u || !yp.plane_v) return JNI_FALSE;
    yp.y_stride = y_stride;
    yp.u_stride = u_stride;
    yp.v_stride = v_stride;
    yp.uv_pixel_stride = uv_pix;
    yp.pixel_format = (yp.uv_pixel_stride == 2) ? LV_PIXEL_FORMAT_NV12 : LV_PIXEL_FORMAT_I420;

    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (!g_sender || !g_sender_running.load(std::memory_order_acquire)) return JNI_FALSE;
    const uint32_t pts_us = (timestamp_us > 0) ? uint32_t(uint64_t(timestamp_us) & 0xFFFFFFFFull) : 0u;
    return lv_sender_push_yuv_planes_ex(g_sender, &yp, width, height, rotation_deg,
                                        mirror_h ? 1 : 0, pts_us) == LV_OK
               ? JNI_TRUE
               : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativePushRgba(
    JNIEnv* env, jclass, jobject rgba_buf, jint width, jint height, jint stride) {
    if (!g_sender_running.load(std::memory_order_acquire) || !rgba_buf ||
        width <= 0 || height <= 0 || stride < width * 4)
        return JNI_FALSE;
    const jlong cap = env->GetDirectBufferCapacity(rgba_buf);
    const jlong need = jlong(height - 1) * jlong(stride) + jlong(width) * 4;
    if (cap < need) return JNI_FALSE;
    const auto* ptr = static_cast<const uint8_t*>(env->GetDirectBufferAddress(rgba_buf));
    if (!ptr) return JNI_FALSE;

    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (!g_sender || !g_sender_running.load(std::memory_order_acquire)) return JNI_FALSE;
    return lv_sender_push_packed_frame(g_sender, ptr, width, height, stride,
                                       LV_PIXEL_FORMAT_RGBA8888, 0) == LV_OK
               ? JNI_TRUE
               : JNI_FALSE;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativePushAudioPcm16(
    JNIEnv* env, jclass, jshortArray pcm, jint num_frames, jint sample_rate, jint channels,
    jlong timestamp_us) {
    if (!g_sender_running.load(std::memory_order_acquire) || !pcm || num_frames <= 0 || channels <= 0)
        return JNI_FALSE;
    const jlong need = jlong(num_frames) * jlong(channels);
    if (need > env->GetArrayLength(pcm)) return JNI_FALSE;
    jshort* data = env->GetShortArrayElements(pcm, nullptr);
    if (!data) return JNI_FALSE;
    const uint32_t pts_us = (timestamp_us > 0) ? uint32_t(uint64_t(timestamp_us) & 0xFFFFFFFFull) : 0u;
    int ok = 0;
    {
        std::shared_lock<std::shared_mutex> lk(g_sender_mu);
        if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
            ok = lv_sender_push_audio_chunk(g_sender, data, num_frames, sample_rate, channels,
                                            LV_AUDIO_FORMAT_PCM16, pts_us) == LV_OK
                     ? 1
                     : 0;
        }
    }
    env->ReleaseShortArrayElements(pcm, data, JNI_ABORT);
    return ok ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeGetSenderStatsJson(JNIEnv* env, jclass) {
    LV_StreamStats st{};
    {
        std::shared_lock<std::shared_mutex> lk(g_sender_mu);
        if (g_sender) lv_sender_get_stream_stats(g_sender, &st);
    }
    char buf[512];
    const int running = (st.state == LV_STATE_RUNNING || st.state == LV_STATE_CONNECTED) ? 1 : 0;
    std::snprintf(buf, sizeof(buf),
                  "{\"running\":%d,\"width\":%d,\"height\":%d,\"fps\":%.1f,\"mbps\":%.2f,"
                  "\"enc_ms\":%.2f,\"q\":%d,\"loss\":%.2f,\"audio_kbps\":%.0f,\"frames\":%llu}",
                  running, st.width, st.height, st.fps, st.bitrate_mbps, st.encode_ms,
                  st.active_quality, st.packet_loss_pct, st.audio_kbps,
                  static_cast<unsigned long long>(st.frames_total));
    return env->NewStringUTF(buf);
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeStartReceiver(
    JNIEnv* env, jclass, jint port, jdouble audio_target_ms, jstring device_name) {
    std::lock_guard<std::mutex> lk(g_receiver_mu);
    stop_render_loop_locked();
    stop_aaudio_locked();
    if (!g_receiver) g_receiver = lv_receiver_create();
    else lv_receiver_stop(g_receiver);
    if (!g_receiver) return JNI_FALSE;

    LV_ReceiverConfig rc{};
    lv_sdk_receiver_config_default(&rc);
    rc.bind_port = uint16_t(std::clamp(int(port), 1024, 65535));
    rc.audio_target_ms = audio_target_ms > 0.0 ? audio_target_ms : 12.0;
    rc.enable_os_audio = 0;  // AAudio pulls directly via lv_receiver_pop_audio_pcm16
    rc.enable_discovery = 1;
    const std::string dn = jstr_to_std(env, device_name);
    if (!dn.empty()) std::snprintf(rc.device_name, sizeof(rc.device_name), "%s", dn.c_str());

    if (lv_sdk_receiver_start(g_receiver, &rc) != LV_OK) return JNI_FALSE;
    start_aaudio_locked(g_receiver);
    start_render_loop_locked(g_receiver);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeStopReceiver(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(g_receiver_mu);
    stop_render_loop_locked();
    stop_aaudio_locked();
    if (g_receiver) lv_receiver_stop(g_receiver);
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetReceiverSurface(JNIEnv* env, jclass,
                                                                                 jobject surface) {
    std::lock_guard<std::mutex> slk(g_surf_mu);
    if (g_window) {
        ANativeWindow_release(g_window);
        g_window = nullptr;
    }
    if (surface) {
        g_window = ANativeWindow_fromSurface(env, surface);
    }
    ++g_window_gen;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetVolume(JNIEnv*, jclass, jfloat vol) {
    std::lock_guard<std::mutex> lk(g_receiver_mu);
    if (g_receiver) lv_receiver_set_volume(g_receiver, vol);
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeGetReceiverStatsJson(JNIEnv* env, jclass) {
    LV_StreamStats st{};
    {
        std::lock_guard<std::mutex> lk(g_receiver_mu);
        if (g_receiver) lv_receiver_get_stream_stats(g_receiver, &st);
    }
    char buf[512];
    const int running = (st.state == LV_STATE_RUNNING || st.state == LV_STATE_CONNECTED) ? 1 : 0;
    std::snprintf(buf, sizeof(buf),
                  "{\"running\":%d,\"width\":%d,\"height\":%d,\"fps\":%.1f,\"mbps\":%.2f,"
                  "\"lat_p50\":%.2f,\"lat_p99\":%.2f,\"loss\":%.2f,\"fec\":%llu,"
                  "\"audio_kbps\":%.0f,\"audio_buf\":%.1f}",
                  running, st.width, st.height, st.fps, st.bitrate_mbps, st.latency_p50_ms,
                  st.latency_p99_ms, st.packet_loss_pct, static_cast<unsigned long long>(st.fec_recovered),
                  st.audio_kbps, st.audio_buffer_ms);
    return env->NewStringUTF(buf);
}

// ---- Tally & Duplex Intercom JNI (Director <-> Camera Operator) ----
// g_ti handles Video Studio Tally + Camera Control + VideoConfigSync (e.g., OBS :5022).
// g_intercom (optional) handles a dedicated Intercom receiver (e.g., LanVid Intercom :5024);
// when g_intercom == nullptr, Intercom voice seamlessly shares g_ti.
namespace {
std::recursive_mutex g_ti_mu;  // recursive: lv_tally_intercom_poll synchronously invokes on_android_tally
LvTallyIntercomHandle* g_ti = nullptr;
LvTallyIntercomHandle* g_intercom = nullptr;
struct TallySourceReg {
    LV_TallyState state{};
    uint64_t last_rx_us = 0;
};
constexpr uint64_t kMobileTallyStaleUs = 3'000'000ull;  // 3000 ms watchdog
TallySourceReg g_tally_src_ullc{};
TallySourceReg g_tally_src_studio_5022{};
TallySourceReg g_tally_src_intercom_5024{};
LV_TallyState g_last_tally{};

static uint64_t jni_mono_us() {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1'000'000ull + uint64_t(ts.tv_nsec) / 1000ull;
}

static LV_TallyState resolve_android_tally_locked(uint64_t now_us) {
    auto is_fresh = [&](const TallySourceReg& r) {
        return r.last_rx_us != 0 && now_us >= r.last_rx_us &&
               (now_us - r.last_rx_us) <= kMobileTallyStaleUs;
    };
    const bool f_ullc = is_fresh(g_tally_src_ullc);
    const bool f_st   = is_fresh(g_tally_src_studio_5022);
    const bool f_ic   = is_fresh(g_tally_src_intercom_5024);

    LV_TallyState out{};
    // Preserve latest label / flags metadata from freshest source
    if (f_st) out = g_tally_src_studio_5022.state;
    else if (f_ullc) out = g_tally_src_ullc.state;
    else if (f_ic) out = g_tally_src_intercom_5024.state;

    // Deterministic PGM(2) > PVW(1) > STBY(0) arbitration:
    // Studio video (:5022 / ULLC) takes supremacy over :5024 Intercom (which caps at PVW when studio is fresh).
    const uint8_t ullc_v = f_ullc ? std::min<uint8_t>(g_tally_src_ullc.state.tally_state, 2u) : 0u;
    const uint8_t st_v   = f_st   ? std::min<uint8_t>(g_tally_src_studio_5022.state.tally_state, 2u) : 0u;
    const uint8_t ic_v   = f_ic   ? std::min<uint8_t>(g_tally_src_intercom_5024.state.tally_state, 2u) : 0u;

    if (f_st || f_ullc) {
        const uint8_t studio_max = std::max(st_v, ullc_v);
        const uint8_t ic_capped = std::min<uint8_t>(ic_v, 1u);
        out.tally_state = std::max(studio_max, ic_capped);
    } else if (f_ic) {
        out.tally_state = ic_v;
    } else {
        out.tally_state = 0u;
    }
    g_last_tally = out;
    return out;
}
LV_VideoConfigSync g_last_vcfg{};
bool g_has_vcfg = false;
uint64_t g_vcfg_tx_rev = 0;

LV_IntercomGroupSync g_last_group_sync{};
bool g_has_group_sync = false;
bool g_intercom_desk_confirmed = false;

// Persisted Intercom V2 Voice DSP & Low-Bandwidth Speech Profile (applied to g_ti & g_intercom)
float g_ic_mic_gain = 1.0f;
bool g_ic_nr_enabled = true;
float g_ic_nr_intensity = 0.35f;
bool g_ic_speech_clarity = true;
int g_ic_bitrate_kbps = 16;
int g_ic_frame_ms = 20;
bool g_ic_inband_fec = true;
bool g_ic_dtx = false;
bool g_ic_wifi_red = true;

void apply_intercom_config_locked(LvTallyIntercomHandle* h) {
    if (!h) return;
    lv_intercom_set_voice_profile(h, std::clamp(g_ic_bitrate_kbps, 8, 64) * 1000,
                                  g_ic_frame_ms <= 10 ? 10 : 20,
                                  g_ic_inband_fec ? 1 : 0,
                                  g_ic_dtx ? 1 : 0);
    lv_tally_intercom_set_wifi_redundancy(h, g_ic_wifi_red ? 1 : 0, 1500);
    lv_intercom_set_voice_dsp(h, g_ic_mic_gain, g_ic_nr_enabled ? 1 : 0,
                              g_ic_nr_intensity, g_ic_speech_clarity ? 1 : 0,
                              0, -48.0f);
}
}  // namespace

static void on_android_tally(const LV_TallyState* st, void* user_data) {
    if (!st) return;
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    const uint64_t now = jni_mono_us();
    const bool from_intercom = (user_data != nullptr);
    if (from_intercom) {
        g_tally_src_intercom_5024.state = *st;
        g_tally_src_intercom_5024.last_rx_us = now;
        g_intercom_desk_confirmed = true;
    } else {
        g_tally_src_studio_5022.state = *st;
        g_tally_src_studio_5022.last_rx_us = now;
        if (g_intercom == nullptr) {
            g_intercom_desk_confirmed = true;
        }
    }
    (void)resolve_android_tally_locked(now);
}

static void on_android_video_config_sync(const LV_VideoConfigSync* cfg, void* user_data) {
    if (!cfg) return;
    if ((cfg->flags & 0x01u) != 0) {
        std::shared_lock<std::shared_mutex> slk(g_sender_mu);
        if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
            lv_sender_force_keyframe(g_sender);
        }
        // Pure IDR keyframe request: never overwrite local camera/encoder config!
        return;
    }
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    const bool from_intercom = (user_data != nullptr);
    if (from_intercom) {
        g_intercom_desk_confirmed = true;
        // Standalone Intercom Desk sends badge/label sync (target_fps=0, bitrate_kbps=0):
        // update badge fields without wiping OBS's full video config sync!
        if (cfg->target_fps < 15 || cfg->bitrate_kbps < 1000) {
            if (cfg->assigned_cam_number > 0) g_last_vcfg.assigned_cam_number = cfg->assigned_cam_number;
            if (cfg->assigned_cam_tag[0] != '\0') {
                std::snprintf(g_last_vcfg.assigned_cam_tag, sizeof(g_last_vcfg.assigned_cam_tag),
                              "%s", cfg->assigned_cam_tag);
            }
            return;
        }
    }
    g_last_vcfg = *cfg;
    g_has_vcfg = true;
}

static void on_android_group_sync(const LV_IntercomGroupSync* gs, void* /*user_data*/) {
    if (!gs) return;
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    g_last_group_sync = *gs;
    g_has_group_sync = true;
    g_intercom_desk_confirmed = true;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeTallyConnect(
    JNIEnv* env, jclass, jstring studio_ip, jint studio_port, jint camera_id, jstring label) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (g_ti) {
        lv_camera_set_tally_callback(g_ti, nullptr, nullptr);
        lv_tally_intercom_set_video_config_sync_callback(g_ti, nullptr, nullptr);
        lv_intercom_set_group_sync_callback(g_ti, nullptr, nullptr);
        lv_tally_intercom_destroy(g_ti);
        g_ti = nullptr;
    }
    if (!g_intercom) {
        g_last_tally = {};
        g_last_group_sync = {};
        g_has_group_sync = false;
        g_intercom_desk_confirmed = false;
    }
    g_last_vcfg = {};
    g_has_vcfg = false;
    const std::string ip = jstr_to_std(env, studio_ip);
    const std::string lbl = jstr_to_std(env, label);
    g_ti = lv_tally_intercom_create_camera(ip.c_str(), uint16_t(std::clamp(int(studio_port), 1, 65535)),
                                           uint32_t(camera_id > 0 ? camera_id : 1),
                                           lbl.empty() ? "CAM 1" : lbl.c_str());
    if (!g_ti) return JNI_FALSE;
    apply_intercom_config_locked(g_ti);
    lv_camera_set_tally_callback(g_ti, on_android_tally, nullptr);
    lv_tally_intercom_set_video_config_sync_callback(g_ti, on_android_video_config_sync, nullptr);
    lv_intercom_set_group_sync_callback(g_ti, on_android_group_sync, nullptr);
    // If dedicated Split Intercom is already active, keep Video Studio Tally voice muted!
    if (g_intercom) lv_intercom_set_state(g_ti, 0, 1, 0.0f, 0.0f);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeTallyDisconnect(JNIEnv*, jclass) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (g_ti) {
        lv_camera_set_tally_callback(g_ti, nullptr, nullptr);
        lv_tally_intercom_set_video_config_sync_callback(g_ti, nullptr, nullptr);
        lv_intercom_set_group_sync_callback(g_ti, nullptr, nullptr);
        lv_tally_intercom_destroy(g_ti);
        g_ti = nullptr;
    }
    if (!g_intercom) {
        g_last_tally = {};
        g_last_group_sync = {};
        g_has_group_sync = false;
        g_intercom_desk_confirmed = false;
    }
    g_last_vcfg = {};
    g_has_vcfg = false;
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomConnect(
    JNIEnv* env, jclass, jstring intercom_ip, jint intercom_port, jint camera_id, jstring label) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (g_intercom) {
        lv_camera_set_tally_callback(g_intercom, nullptr, nullptr);
        lv_tally_intercom_set_video_config_sync_callback(g_intercom, nullptr, nullptr);
        lv_intercom_set_group_sync_callback(g_intercom, nullptr, nullptr);
        lv_tally_intercom_destroy(g_intercom);
        g_intercom = nullptr;
    }
    g_last_group_sync = {};
    g_has_group_sync = false;
    g_intercom_desk_confirmed = false;
    const std::string ip = jstr_to_std(env, intercom_ip);
    if (ip.empty()) return JNI_FALSE;
    const std::string lbl = jstr_to_std(env, label);
    g_intercom = lv_tally_intercom_create_camera(ip.c_str(),
                                                 uint16_t(std::clamp(int(intercom_port), 1, 65535)),
                                                 uint32_t(camera_id > 0 ? camera_id : 1),
                                                 lbl.empty() ? "CAM 1" : lbl.c_str());
    if (!g_intercom) return JNI_FALSE;
    apply_intercom_config_locked(g_intercom);
    lv_camera_set_tally_callback(g_intercom, on_android_tally, reinterpret_cast<void*>(1));
    lv_tally_intercom_set_video_config_sync_callback(g_intercom, on_android_video_config_sync,
                                                     reinterpret_cast<void*>(1));
    lv_intercom_set_group_sync_callback(g_intercom, on_android_group_sync, reinterpret_cast<void*>(1));
    // Keep Video Studio Tally socket silent for voice while dedicated Intercom is connected
    if (g_ti) lv_intercom_set_state(g_ti, 0, 1, 0.0f, 0.0f);
    return JNI_TRUE;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomDisconnect(JNIEnv*, jclass) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (g_intercom) {
        lv_camera_set_tally_callback(g_intercom, nullptr, nullptr);
        lv_tally_intercom_set_video_config_sync_callback(g_intercom, nullptr, nullptr);
        lv_intercom_set_group_sync_callback(g_intercom, nullptr, nullptr);
        lv_tally_intercom_destroy(g_intercom);
        g_intercom = nullptr;
    }
    g_last_group_sync = {};
    g_has_group_sync = false;
    g_intercom_desk_confirmed = false;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeForceKeyframe(JNIEnv*, jclass) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_force_keyframe(g_sender);
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetSenderBitrateKbps(JNIEnv*, jclass,
                                                                                   jint bitrate_kbps) {
    if (bitrate_kbps <= 0) return;
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_set_bitrate(g_sender, uint32_t(std::clamp(int(bitrate_kbps), 250, 150000)));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetSenderCodec(JNIEnv*, jclass, jint codec) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_set_codec(g_sender, std::clamp(int(codec), 0, 2));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetSenderFps(JNIEnv*, jclass, jint fps) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_set_fps(g_sender, double(std::clamp(int(fps), 15, 120)));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetPipelineProfile(JNIEnv*, jclass,
                                                                                 jint profile) {
    const uint8_t p = (profile != 0) ? LV_PROFILE_BROADCAST_HQ : LV_PROFILE_STAGE_ULL;
    g_pipeline_profile.store(p, std::memory_order_release);
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender) {
        lv_sender_set_pipeline_profile(g_sender, p);
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetCaptureTelemetry(
    JNIEnv*, jclass, jint image_profile, jint color_range, jint sensor_iso, jdouble actual_fps) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender) {
        lv_sender_set_capture_telemetry(g_sender,
                                        uint8_t(std::clamp(int(image_profile), 0, 2)),
                                        uint8_t(std::clamp(int(color_range), 0, 1)),
                                        uint32_t(std::max(0, int(sensor_iso))),
                                        double(actual_fps));
    }
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeGetSenderTallyState(JNIEnv*, jclass) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (!g_sender || !g_sender_running.load(std::memory_order_acquire)) return -1;
    uint8_t state = 0u;
    uint64_t age_ms = 0u;
    if (lv_sender_get_tally_state(g_sender, &state, &age_ms) == 1 && age_ms < 3000ull) {
        return jint(state);
    }
    return -1;
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetSenderFecGroup(JNIEnv*, jclass, jint fec_group) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_set_fec_group(g_sender, std::max(0, int(fec_group)));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeSetSenderAdaptive(JNIEnv*, jclass, jboolean enabled) {
    std::shared_lock<std::shared_mutex> lk(g_sender_mu);
    if (g_sender && g_sender_running.load(std::memory_order_acquire)) {
        lv_sender_set_adaptive_quality(g_sender, enabled ? 1 : 0, 35, 85);
    }
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeSendVideoConfigSync(
    JNIEnv* env, jclass, jint cam_num, jstring cam_tag, jint res_preset, jint fps, jint codec,
    jint bitrate_kbps, jint delay_ms, jboolean fixed_delay, jint lens) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (!g_ti) return JNI_FALSE;
    LV_VideoConfigSync cfg{};
    cfg.config_revision = ++g_vcfg_tx_rev;
    cfg.assigned_cam_number = uint8_t(std::clamp(int(cam_num), 0, 16));
    cfg.resolution_preset = uint8_t(std::clamp(int(res_preset), 0, 3));
    cfg.target_fps = uint8_t(std::clamp(int(fps), 15, 120));
    cfg.codec = uint8_t(std::clamp(int(codec), 0, 2));
    cfg.bitrate_kbps = uint32_t(std::clamp(int(bitrate_kbps), 250, 150000));
    cfg.video_delay_ms = uint16_t(std::clamp(int(delay_ms), 5, 500));
    cfg.fixed_delay_mode = fixed_delay ? 1 : 0;
    cfg.camera_lens = uint8_t(std::clamp(int(lens), 0, 3));
    cfg.flags = 0x02u;  // kVideoConfigFlagFromCamera
    const std::string tag = jstr_to_std(env, cam_tag);
    std::snprintf(cfg.assigned_cam_tag, sizeof(cfg.assigned_cam_tag), "%s", tag.c_str());
    return lv_tally_intercom_send_video_config_sync(g_ti, &cfg) == LV_OK ? JNI_TRUE : JNI_FALSE;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeTallyPollJson(
    JNIEnv* env, jclass, jint battery_pct, jint temp_c) {
    LV_TallyState st{};
    LV_VideoConfigSync vc{};
    LV_IntercomGroupSync gs{};
    LV_IntercomStats ic_stats{};
    LV_IntercomVoiceMetrics ic_vm{};
    bool has_vc = false;
    bool desk_confirmed = false;
    int dir_speaking = 0;
    float duck = 1.0f;
    float nr_db = 0.0f;
    int chime_active = 0;
    const uint8_t bat_clamped = uint8_t(std::clamp(int(battery_pct), 0, 100));
    const int8_t temp_clamped = int8_t(std::clamp(int(temp_c), -40, 125));
    {
        std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
        if (g_ti) {
            lv_tally_intercom_update_camera_telemetry(g_ti, bat_clamped, temp_clamped);
            lv_tally_intercom_poll(g_ti);
        }
        if (g_intercom) {
            lv_tally_intercom_update_camera_telemetry(g_intercom, bat_clamped, temp_clamped);
            lv_tally_intercom_poll(g_intercom);
        }
        if (g_ti || g_intercom) {
            st = resolve_android_tally_locked(jni_mono_us());
            vc = g_last_vcfg;
            has_vc = g_has_vcfg;
            gs = g_last_group_sync;
            desk_confirmed = g_intercom_desk_confirmed;
        }
        LvTallyIntercomHandle* voice = g_intercom ? g_intercom : g_ti;
        if (voice) {
            dir_speaking = lv_tally_intercom_is_director_speaking(voice);
            duck = lv_tally_intercom_ducking_gain(voice);
            lv_tally_intercom_get_stats(voice, &ic_stats);
            lv_intercom_get_voice_metrics(voice, &ic_vm);
            nr_db = lv_intercom_get_nr_reduction_db(voice);
            chime_active = lv_intercom_is_chime_active(voice);
        }
    }
    const std::string label_esc = json_escape(st.camera_label[0] ? st.camera_label : "CAM 1",
                                              sizeof(st.camera_label));
    const std::string tag_esc = json_escape(vc.assigned_cam_tag, sizeof(vc.assigned_cam_tag));
    const int rec = (st.flags & 1u) ? 1 : 0;
    const uint32_t rgba = (uint32_t(vc.badge_accent_rgba[0]) << 24) | (uint32_t(vc.badge_accent_rgba[1]) << 16) |
                          (uint32_t(vc.badge_accent_rgba[2]) << 8) | uint32_t(vc.badge_accent_rgba[3]);

    std::string out;
    out.reserve(1536);
    char hdr[1200];
    std::snprintf(
        hdr, sizeof(hdr),
        "{\"tally\":%u,\"state\":%u,\"remoteRec\":%s,\"rec\":%d,"
        "\"directorSpeaking\":%s,\"ducking\":%.2f,\"label\":\"%s\","
        "\"configSynced\":%s,\"assignedCamNumber\":%u,\"assignedCamTag\":\"%s\","
        "\"badgeAccentRgba\":%u,\"syncRev\":%llu,\"syncRes\":%u,\"syncFps\":%u,"
        "\"syncCodec\":%u,\"syncBitrateKbps\":%u,\"syncDelayMs\":%u,\"syncFixedDelay\":%s,\"syncLens\":%u,"
        "\"deskConfirmed\":%s,\"chimeActive\":%s,\"nrReductionDb\":%.1f,"
        "\"txPeakDbfs\":%.1f,\"rxPeakDbfs\":%.1f,"
        "\"icTxBytes\":%llu,\"icRxBytes\":%llu,\"icFecRecovered\":%llu,\"icPlcConcealed\":%llu,"
        "\"icDupDropped\":%llu,\"icBitrateKbps\":%d,\"icFrameMs\":%d,"
        "\"assignedGroupId\":%u,\"allowGroupSwitch\":%s,\"groupPartyline\":%s,\"groups\":[",
        unsigned(st.tally_state), unsigned(st.tally_state), rec ? "true" : "false", rec,
        dir_speaking ? "true" : "false", duck, label_esc.c_str(),
        has_vc ? "true" : "false", unsigned(vc.assigned_cam_number), tag_esc.c_str(),
        unsigned(rgba), static_cast<unsigned long long>(vc.config_revision),
        unsigned(vc.resolution_preset), unsigned(vc.target_fps), unsigned(vc.codec),
        unsigned(vc.bitrate_kbps), unsigned(vc.video_delay_ms),
        vc.fixed_delay_mode ? "true" : "false", unsigned(vc.camera_lens),
        desk_confirmed ? "true" : "false", chime_active ? "true" : "false", nr_db,
        ic_stats.tx_peak_dbfs, ic_stats.rx_peak_dbfs,
        static_cast<unsigned long long>(ic_vm.tx_bytes),
        static_cast<unsigned long long>(ic_vm.rx_bytes),
        static_cast<unsigned long long>(ic_vm.fec_recovered),
        static_cast<unsigned long long>(ic_vm.plc_concealed),
        static_cast<unsigned long long>(ic_stats.duplicates_dropped),
        int(ic_vm.bitrate_bps / 1000), int(ic_vm.frame_ms),
        unsigned(gs.assigned_group_id),
        (gs.flags & LV_GROUP_SYNC_FLAG_ALLOW_SWITCH) ? "true" : "false",
        (gs.flags & LV_GROUP_SYNC_FLAG_PARTYLINE) ? "true" : "false");
    out.append(hdr);

    const int gc = std::min<int>(int(gs.group_count), LV_MAX_INTERCOM_GROUPS);
    bool first_g = true;
    for (int i = 0; i < gc; ++i) {
        const auto& e = gs.groups[i];
        if (e.id == 0) continue;
        if (!first_g) out.push_back(',');
        first_g = false;
        const std::string gname = json_escape(e.name, sizeof(e.name));
        char gbuf[128];
        std::snprintf(gbuf, sizeof(gbuf),
                      "{\"id\":%u,\"colorIdx\":%u,\"members\":%u,\"speaking\":%u,\"name\":\"%s\"}",
                      unsigned(e.id), unsigned(e.color_idx), unsigned(e.member_count),
                      unsigned(e.speaking_count), gname.c_str());
        out.append(gbuf);
    }
    out.append("]}");
    return env->NewStringUTF(out.c_str());
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomSetVoiceConfig(
    JNIEnv*, jclass, jfloat mic_gain, jboolean nr_enabled, jfloat nr_intensity,
    jboolean speech_clarity, jint bitrate_kbps, jint frame_ms, jboolean inband_fec,
    jboolean dtx, jboolean wifi_redundancy) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    g_ic_mic_gain = std::clamp(float(mic_gain), 0.0f, 2.0f);
    g_ic_nr_enabled = (nr_enabled != JNI_FALSE);
    g_ic_nr_intensity = std::clamp(float(nr_intensity), 0.0f, 1.0f);
    g_ic_speech_clarity = (speech_clarity != JNI_FALSE);
    g_ic_bitrate_kbps = std::clamp(int(bitrate_kbps), 8, 64);
    g_ic_frame_ms = (frame_ms <= 10) ? 10 : 20;
    g_ic_inband_fec = (inband_fec != JNI_FALSE);
    g_ic_dtx = (dtx != JNI_FALSE);
    g_ic_wifi_red = (wifi_redundancy != JNI_FALSE);
    apply_intercom_config_locked(g_ti);
    apply_intercom_config_locked(g_intercom);
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomRequestGroupJoin(
    JNIEnv*, jclass, jint group_id) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    LvTallyIntercomHandle* voice = g_intercom ? g_intercom : g_ti;
    if (voice) {
        lv_intercom_request_group_join(voice, uint8_t(std::clamp(int(group_id), 0, LV_MAX_INTERCOM_GROUPS)));
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomTriggerCallChime(
    JNIEnv*, jclass) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    LvTallyIntercomHandle* voice = g_intercom ? g_intercom : g_ti;
    if (voice) {
        lv_intercom_trigger_call_chime(voice);
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomSetState(
    JNIEnv*, jclass, jboolean talk, jboolean listen_muted, jfloat rx_gain, jfloat sidetone) {
    std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
    if (g_intercom) {
        lv_intercom_set_state(g_intercom, talk ? 1 : 0, listen_muted ? 1 : 0, rx_gain, sidetone);
        if (g_ti) lv_intercom_set_state(g_ti, 0, 1, 0.0f, 0.0f);
    } else if (g_ti) {
        lv_intercom_set_state(g_ti, talk ? 1 : 0, listen_muted ? 1 : 0, rx_gain, sidetone);
    }
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomPushMic(
    JNIEnv* env, jclass, jfloatArray samples, jint frames) {
    if (!samples || frames <= 0) return;
    if (frames > env->GetArrayLength(samples)) return;
    jfloat* ptr = env->GetFloatArrayElements(samples, nullptr);
    if (!ptr) return;
    {
        std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
        LvTallyIntercomHandle* voice = g_intercom ? g_intercom : g_ti;
        if (voice) lv_intercom_push_mic_pcm(voice, ptr, frames);
    }
    env->ReleaseFloatArrayElements(samples, ptr, JNI_ABORT);
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeIntercomPullRx(
    JNIEnv* env, jclass, jfloatArray out_samples, jint frames) {
    if (!out_samples || frames <= 0) return 0;
    if (frames > env->GetArrayLength(out_samples)) return 0;
    jfloat* ptr = env->GetFloatArrayElements(out_samples, nullptr);
    if (!ptr) return 0;
    int got = 0;
    {
        std::lock_guard<std::recursive_mutex> lk(g_ti_mu);
        LvTallyIntercomHandle* voice = g_intercom ? g_intercom : g_ti;
        if (voice) got = lv_intercom_pull_rx_pcm(voice, ptr, frames);
    }
    env->ReleaseFloatArrayElements(out_samples, ptr, 0);
    return got;
}

// ============================================================================
// ULLC Lab (Gate M1) JNI Bridge
// ============================================================================

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabStartCapture(
    JNIEnv*, jclass, jint width, jint height, jint max_frames, jint gyro_hz) {
    return lv_ullc_lab_android_start_capture(width, height, max_frames, gyro_hz);
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabPushYuv420(
    JNIEnv* env, jclass,
    jobject y_buf, jobject u_buf, jobject v_buf,
    jint y_stride, jint uv_row_stride, jint uv_pixel_stride,
    jlong sensor_ts_ns, jlong raw_sensor_ts_ns, jlong exposure_ns,
    jfloat iso, jfloat lens_focus, jfloat focal_mm,
    jfloat fx, jfloat fy, jfloat cx, jfloat cy) {
    if (!y_buf || !u_buf || !v_buf) return 0;
    const auto* yp = static_cast<const uint8_t*>(env->GetDirectBufferAddress(y_buf));
    const auto* up = static_cast<const uint8_t*>(env->GetDirectBufferAddress(u_buf));
    const auto* vp = static_cast<const uint8_t*>(env->GetDirectBufferAddress(v_buf));
    if (!yp || !up || !vp) return 0;
    return lv_ullc_lab_android_push_yuv420(
        yp, y_stride, up, vp, uv_row_stride, uv_pixel_stride,
        int64_t(sensor_ts_ns), int64_t(raw_sensor_ts_ns), int64_t(exposure_ns),
        iso, lens_focus, focal_mm, fx, fy, cx, cy);
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabPushOis(
    JNIEnv*, jclass, jlong ts_ns, jfloat x_shift, jfloat y_shift,
    jfloat raw_x_shift, jfloat raw_y_shift) {
    lv_ullc_lab_android_push_ois(int64_t(ts_ns), x_shift, y_shift, raw_x_shift, raw_y_shift);
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabFinishCapture(
    JNIEnv* env, jclass,
    jstring out_dir, jstring scene_tag, jstring device_model, jstring os_version,
    jstring ts_clock_source, jstring physical_camera_id, jfloat crop_scale_s,
    jboolean ois_enabled, jboolean ae_locked, jlong fixed_exposure_ns) {
    const char* c_dir  = out_dir ? env->GetStringUTFChars(out_dir, nullptr) : "";
    const char* c_tag  = scene_tag ? env->GetStringUTFChars(scene_tag, nullptr) : "take";
    const char* c_dev  = device_model ? env->GetStringUTFChars(device_model, nullptr) : "Android";
    const char* c_os   = os_version ? env->GetStringUTFChars(os_version, nullptr) : "Android";
    const char* c_clk  = ts_clock_source ? env->GetStringUTFChars(ts_clock_source, nullptr) : "UNKNOWN";
    const char* c_phys = physical_camera_id ? env->GetStringUTFChars(physical_camera_id, nullptr) : "";

    char* json = lv_ullc_lab_android_finish_capture(
        c_dir, c_tag, c_dev, c_os, c_clk, c_phys, crop_scale_s,
        ois_enabled ? 1 : 0, ae_locked ? 1 : 0, int64_t(fixed_exposure_ns));

    if (out_dir) env->ReleaseStringUTFChars(out_dir, c_dir);
    if (scene_tag) env->ReleaseStringUTFChars(scene_tag, c_tag);
    if (device_model) env->ReleaseStringUTFChars(device_model, c_dev);
    if (os_version) env->ReleaseStringUTFChars(os_version, c_os);
    if (ts_clock_source) env->ReleaseStringUTFChars(ts_clock_source, c_clk);
    if (physical_camera_id) env->ReleaseStringUTFChars(physical_camera_id, c_phys);

    jstring res = env->NewStringUTF(json ? json : "{\"ok\":false}");
    lv_ullc_lab_free_string(json);
    return res;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabRunReplaySuite(
    JNIEnv* env, jclass,
    jstring y4m_path, jstring out_dir, jstring tag_prefix,
    jstring h264_hw_name, jstring hevc_hw_name, jboolean include_hevc) {
    const char* c_y4m  = y4m_path ? env->GetStringUTFChars(y4m_path, nullptr) : "";
    const char* c_dir  = out_dir ? env->GetStringUTFChars(out_dir, nullptr) : "";
    const char* c_pref = tag_prefix ? env->GetStringUTFChars(tag_prefix, nullptr) : "run";
    const char* c_h264 = h264_hw_name ? env->GetStringUTFChars(h264_hw_name, nullptr) : "";
    const char* c_hevc = hevc_hw_name ? env->GetStringUTFChars(hevc_hw_name, nullptr) : "";

    char* json = lv_ullc_lab_run_replay_suite(
        c_y4m, c_dir, c_pref, c_h264, c_hevc, include_hevc ? 1 : 0);

    if (y4m_path) env->ReleaseStringUTFChars(y4m_path, c_y4m);
    if (out_dir) env->ReleaseStringUTFChars(out_dir, c_dir);
    if (tag_prefix) env->ReleaseStringUTFChars(tag_prefix, c_pref);
    if (h264_hw_name) env->ReleaseStringUTFChars(h264_hw_name, c_h264);
    if (hevc_hw_name) env->ReleaseStringUTFChars(hevc_hw_name, c_hevc);

    jstring res = env->NewStringUTF(json ? json : "{\"ok\":false}");
    lv_ullc_lab_free_string(json);
    return res;
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcLabGetStatus(
    JNIEnv* env, jclass) {
    char* s = lv_ullc_lab_get_status();
    jstring res = env->NewStringUTF(s ? s : "idle");
    lv_ullc_lab_free_string(s);
    return res;
}

#if defined(LANVID_HAS_ULLC_ANDROID_TX)
static std::shared_mutex g_ullc_tx_mu;
static std::unique_ptr<ullc::UllcAndroidLiveTransmitter> g_ullc_tx;
static std::atomic<int> g_ullc_thermal_status{0};  // last PowerManager status, kept for a transmitter created later
static std::atomic<uint16_t> g_ullc_battery_packed{0u};  // Gate M9: lv_ullc_pack_battery(pct, charging)
static std::atomic<uint32_t> g_ullc_local_fps{60u};      // Local operator FPS selection (24 / 25 / 30 / 50 / 60)

static void ensure_ullc_tx_locked() {
    if (g_ullc_tx) return;
    g_ullc_tx = std::make_unique<ullc::UllcAndroidLiveTransmitter>();
    g_ullc_tx->set_thermal_status(g_ullc_thermal_status.load(std::memory_order_acquire));
}
#endif

static std::mutex g_ullc_srv_mu;
static LvUllcCamServerHandle* g_ullc_cam_srv = nullptr;
static uint16_t g_ullc_cam_stream_id = 1u;

struct RemoteUllcSessionState {
    bool     active            = false;
    bool     remote_controlled = false;
    uint64_t session_rev       = 0ull;
    char     rx_ip[48]         = {};
    uint16_t rx_udp_port       = 51220u;
    uint16_t rx_audio_port     = 5006u;
    uint16_t rx_intercom_port  = 5022u;
    uint32_t width             = 1920u;
    uint32_t height            = 1080u;
    uint32_t fps               = 60u;
    uint32_t on_air_kbps       = 35000u;
    uint32_t preview_kbps      = 12000u;
    bool     auto_tally        = true;
    float    last_fx_px        = 1400.0f;
    float    last_fy_px        = 1400.0f;
    uint64_t cam_ctrl_rev      = 0ull;
    uint8_t  rem_lens          = LV_ULLC_CAM_LENS_UNCHANGED;
    uint8_t  rem_af_mode       = LV_ULLC_CAM_AF_UNCHANGED;
    uint8_t  rem_ae_lock       = LV_ULLC_CAM_AE_UNCHANGED;
    uint8_t  rem_ctrl_flags    = 0u;
    uint16_t rem_zoom_x100     = 0u;
    uint16_t rem_focus_permil  = 500u;
    int16_t  rem_ev_x10        = LV_ULLC_CAM_EV_UNCHANGED;
    uint64_t color_ctrl_rev       = 0ull;
    uint8_t  rem_match_role       = LV_STUDIO_MATCH_ROLE_OFF;
    uint8_t  rem_color_ae_lock    = LV_ULLC_CAM_AE_UNCHANGED;
    uint8_t  rem_color_wb_mode    = LV_ULLC_WB_UNCHANGED;
    uint8_t  rem_color_flags      = LV_ULLC_COLOR_FLAG_ANTIBANDING_50HZ;
    int16_t  rem_color_ev_x100    = LV_ULLC_COLOR_EV_UNCHANGED;
    uint16_t rem_color_wb_kelvin  = 0u;
    int16_t  rem_color_wb_tint    = LV_ULLC_COLOR_TINT_UNCHANGED;
    uint32_t rem_color_ctrl_seq   = 0u;
};
static std::mutex g_remote_ullc_mu;
static RemoteUllcSessionState g_remote_ullc{};

#if defined(LANVID_HAS_ULLC_ANDROID_TX)
static void broadcast_live_epoch_locked(uint8_t override_epoch = 0u) {
    LvUllcCamServerHandle* srv = nullptr;
    {
        std::lock_guard<std::mutex> slk(g_ullc_srv_mu);
        srv = g_ullc_cam_srv;
    }
    if (!srv || !g_ullc_tx || !g_ullc_tx->is_running()) return;

    const auto st = g_ullc_tx->stats();
    float fx = 1400.0f, fy = 1400.0f;
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        fx = g_remote_ullc.last_fx_px;
        fy = g_remote_ullc.last_fy_px;
    }
    LV_UllcEpochInfo ep{};
    ep.stream_id      = g_ullc_cam_stream_id;
    ep.epoch_id       = (override_epoch != 0u) ? override_epoch : st.active_epoch_id;
    ep.thermal_level  = st.thermal_status;
    ep.width          = st.active_width;
    ep.height         = st.active_height;
    ep.fx_q4          = static_cast<uint32_t>(std::max(100.0f, fx) * 16.0f);
    ep.fy_q4          = static_cast<uint32_t>(std::max(100.0f, fy) * 16.0f);
    ep.sensor_fps_x10 = static_cast<uint16_t>((st.sensor_fps > 1.0 ? st.sensor_fps : 60.0) * 10.0 + 0.5);
    ep.reserved       = g_ullc_battery_packed.load(std::memory_order_relaxed);
    ep.t_hal_p50_us   = static_cast<uint32_t>((st.t_hal_p50_ms > 1.0 ? st.t_hal_p50_ms : 42.8) * 1000.0 + 0.5);
    ep.tx_frames_sent = st.frames_encoded;
    lv_ullc_cam_server_update_state(srv, st.last_tally_on_air ? 2u : 1u, &ep);
    (void)lv_ullc_cam_server_broadcast_epoch_info(srv, &ep);
}
#endif

static int on_lvsp_ullc_start_cb(const LV_UllcStartCmd* cmd, LV_UllcStartAck* out_ack, void*) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    if (!cmd || !out_ack || !cmd->rx_ipv4[0] || cmd->rx_udp_port == 0u) return -1;
    const uint32_t remote_fps = (cmd->fps >= 15u && cmd->fps <= 60u) ? cmd->fps : 0u;
    const uint32_t req_fps    = (remote_fps > 0u)
                                    ? remote_fps
                                    : g_ullc_local_fps.load(std::memory_order_relaxed);
    ullc::AndroidLiveTxConfig cfg{};
    cfg.dst_ipv4             = cmd->rx_ipv4;
    cfg.dst_port             = cmd->rx_udp_port;
    cfg.stream_id            = (cmd->stream_id > 0u) ? cmd->stream_id : g_ullc_cam_stream_id;
    cfg.width                = (cmd->width > 0u && cmd->width <= 1280u) ? 1280u : 1920u;
    cfg.height               = (cfg.width == 1280u || (cmd->height > 0u && cmd->height <= 720u)) ? 720u : 1080u;
    cfg.target_fps           = req_fps;
    cfg.on_air_kbps          = (cmd->on_air_kbps >= 3000u) ? cmd->on_air_kbps : 35000u;
    cfg.preview_kbps         = (cmd->preview_kbps >= 2000u) ? cmd->preview_kbps : 12000u;
    cfg.auto_tally_bitrate   = (cmd->auto_tally_bitrate != 0u);
    cfg.initial_tally_on_air = (cmd->initial_tally == 2u) ? 1u : 0u;
    cfg.initial_epoch_id     = 1u;
    cfg.enable_warm_standby  = true;

    bool same_live_target = false;
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        same_live_target = g_remote_ullc.active &&
                           g_remote_ullc.rx_udp_port == cfg.dst_port &&
                           std::strcmp(g_remote_ullc.rx_ip, cfg.dst_ipv4.c_str()) == 0;
    }

    bool ok = false;
    uint16_t ctrl_port = 0u;
    uint8_t cur_ep = 1u;
    {
        std::unique_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        ensure_ullc_tx_locked();
        if (same_live_target && g_ullc_tx->is_running()) {
            // Idempotent LVSP_ULLC_START: keep live Vulkan/UDP session running without teardown!
            cur_ep = g_ullc_tx->reconfigure(cfg.on_air_kbps, cfg.preview_kbps,
                                            cfg.auto_tally_bitrate, cfg.width, cfg.height, cfg.target_fps);
            g_ullc_tx->notify_lvsp_keepalive();
            ctrl_port = g_ullc_tx->canonical_ctrl_port();
            ok = true;
        } else {
            ok = g_ullc_tx->start(cfg);
            if (ok) ctrl_port = g_ullc_tx->canonical_ctrl_port();
        }
    }
    if (!ok) return -2;

    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.active            = true;
        g_remote_ullc.remote_controlled = true;
        ++g_remote_ullc.session_rev;
        std::snprintf(g_remote_ullc.rx_ip, sizeof(g_remote_ullc.rx_ip), "%s", cmd->rx_ipv4);
        g_remote_ullc.rx_udp_port       = cmd->rx_udp_port;
        g_remote_ullc.rx_audio_port     = (cmd->rx_audio_port > 0u) ? cmd->rx_audio_port : 5006u;
        g_remote_ullc.rx_intercom_port  = (cmd->rx_intercom_port > 0u) ? cmd->rx_intercom_port : 5022u;
        g_remote_ullc.width             = cfg.width;
        g_remote_ullc.height            = cfg.height;
        g_remote_ullc.fps               = remote_fps;
        g_remote_ullc.on_air_kbps       = cfg.on_air_kbps;
        g_remote_ullc.preview_kbps      = cfg.preview_kbps;
        g_remote_ullc.auto_tally        = cfg.auto_tally_bitrate;
    }

    out_ack->stream_id           = cfg.stream_id;
    out_ack->canonical_ctrl_port = ctrl_port;
    out_ack->epoch_id            = cur_ep;
    out_ack->sensor_fps_x10      = static_cast<uint16_t>(req_fps * 10u);
    out_ack->t_hal_p50_us        = 42800u;
    LV_LOGI("LVSP_ULLC_START -> %s:%u (sid=%u %ux%u on_air=%uk pvw=%uk ctrl=%u)",
            cmd->rx_ipv4, unsigned(cmd->rx_udp_port), unsigned(cfg.stream_id),
            unsigned(cfg.width), unsigned(cfg.height), unsigned(cfg.on_air_kbps),
            unsigned(cfg.preview_kbps), unsigned(ctrl_port));
    return 0;
#else
    (void)cmd; (void)out_ack;
    return -7;
#endif
}

static void on_lvsp_ullc_reconfig_cb(const LV_UllcReconfigCmd* cmd, void*) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    if (!cmd) return;
    const uint32_t remote_fps = (cmd->fps >= 15u && cmd->fps <= 60u) ? cmd->fps : 0u;
    const uint32_t eff_fps    = (remote_fps > 0u)
                                    ? remote_fps
                                    : g_ullc_local_fps.load(std::memory_order_relaxed);
    uint8_t ep = 1u;
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx && g_ullc_tx->is_running()) {
            ep = g_ullc_tx->reconfigure(cmd->on_air_kbps, cmd->preview_kbps,
                                        cmd->auto_tally_bitrate != 0u, cmd->width, cmd->height, eff_fps);
        }
    }
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        if (cmd->on_air_kbps >= 3000u) g_remote_ullc.on_air_kbps = cmd->on_air_kbps;
        if (cmd->preview_kbps >= 2000u) g_remote_ullc.preview_kbps = cmd->preview_kbps;
        g_remote_ullc.auto_tally = (cmd->auto_tally_bitrate != 0u);
        if (cmd->width > 0u) g_remote_ullc.width = (cmd->width <= 1280u) ? 1280u : 1920u;
        if (cmd->height > 0u) g_remote_ullc.height = (g_remote_ullc.width == 1280u) ? 720u : 1080u;
        g_remote_ullc.fps = remote_fps;
        ++g_remote_ullc.session_rev;
    }
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        broadcast_live_epoch_locked(ep);
    }
#else
    (void)cmd;
#endif
}

static void on_lvsp_ullc_stop_cb(const LV_UllcStopCmd* cmd, void*) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    (void)cmd;
    {
        std::unique_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx) g_ullc_tx->stop();
    }
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.active            = false;
        g_remote_ullc.remote_controlled = false;
        ++g_remote_ullc.session_rev;
    }
    {
        std::lock_guard<std::mutex> slk(g_ullc_srv_mu);
        if (g_ullc_cam_srv) lv_ullc_cam_server_update_state(g_ullc_cam_srv, 0u, nullptr);
    }
    LV_LOGI("LVSP_ULLC_STOP -> returned to Standby");
#else
    (void)cmd;
#endif
}

static void on_lvsp_ullc_cam_ctrl_cb(const LV_UllcCameraCtrlCmd* cmd, void*) {
    if (!cmd) return;
    std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
    g_remote_ullc.rem_lens         = cmd->lens;
    g_remote_ullc.rem_af_mode      = cmd->af_mode;
    g_remote_ullc.rem_ae_lock      = cmd->ae_lock;
    g_remote_ullc.rem_ctrl_flags   = cmd->flags;
    g_remote_ullc.rem_zoom_x100    = cmd->zoom_x100;
    g_remote_ullc.rem_focus_permil = cmd->focus_permil;
    g_remote_ullc.rem_ev_x10       = cmd->ev_x10;
    ++g_remote_ullc.cam_ctrl_rev;
    LV_LOGI("LVSP_ULLC_CAM_CTRL rev=%llu lens=%u zoom=%u af=%u ae=%u ev_x10=%d flags=0x%x",
            static_cast<unsigned long long>(g_remote_ullc.cam_ctrl_rev),
            unsigned(cmd->lens), unsigned(cmd->zoom_x100), unsigned(cmd->af_mode),
            unsigned(cmd->ae_lock), int(cmd->ev_x10), unsigned(cmd->flags));
}

static void on_lvsp_ullc_color_ctrl_cb(const LV_UllcCameraColorCtrlCmd* cmd, void*) {
    if (!cmd) return;
    std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
    if (cmd->studio_match_role <= LV_STUDIO_MATCH_ROLE_SLAVE) {
        g_remote_ullc.rem_match_role = cmd->studio_match_role;
    } else if ((cmd->flags & LV_ULLC_COLOR_FLAG_RESET_AUTO) != 0u) {
        g_remote_ullc.rem_match_role = LV_STUDIO_MATCH_ROLE_OFF;
    }
    g_remote_ullc.rem_color_ae_lock   = cmd->ae_lock;
    g_remote_ullc.rem_color_wb_mode   = cmd->wb_mode;
    g_remote_ullc.rem_color_flags     = cmd->flags;
    g_remote_ullc.rem_color_ev_x100   = cmd->ev_x100;
    g_remote_ullc.rem_color_wb_kelvin = cmd->wb_kelvin;
    g_remote_ullc.rem_color_wb_tint   = cmd->wb_tint;
    g_remote_ullc.rem_color_ctrl_seq  = cmd->ctrl_seq;
    ++g_remote_ullc.color_ctrl_rev;
    LV_LOGI("LVSP_ULLC_COLOR_CTRL rev=%llu seq=%u role=%u ae=%u wbMode=%u evX100=%d wbK=%u tint=%d flags=0x%x",
            static_cast<unsigned long long>(g_remote_ullc.color_ctrl_rev),
            unsigned(cmd->ctrl_seq), unsigned(g_remote_ullc.rem_match_role),
            unsigned(cmd->ae_lock), unsigned(cmd->wb_mode),
            int(cmd->ev_x100), unsigned(cmd->wb_kelvin), int(cmd->wb_tint), unsigned(cmd->flags));
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcStreamIdFromUuid(
    JNIEnv* env, jclass, jstring uuid) {
    const char* c_u = uuid ? env->GetStringUTFChars(uuid, nullptr) : "";
    const uint16_t sid = lv_ullc_stream_id_from_uuid(c_u ? c_u : "");
    if (uuid) env->ReleaseStringUTFChars(uuid, c_u);
    return static_cast<jint>(sid);
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcCamServerStart(
    JNIEnv* env, jclass, jstring uuid, jstring name, jstring codecs, jint preferred_port) {
    const char* c_u = uuid ? env->GetStringUTFChars(uuid, nullptr) : "";
    const char* c_n = name ? env->GetStringUTFChars(name, nullptr) : "LanVid Camera";
    const char* c_c = codecs ? env->GetStringUTFChars(codecs, nullptr) : "ullc12.2,hevc,h264";

    uint16_t port = 0u;
    {
        std::lock_guard<std::mutex> lk(g_ullc_srv_mu);
        if (g_ullc_cam_srv) {
            lv_ullc_cam_server_destroy(g_ullc_cam_srv);
            g_ullc_cam_srv = nullptr;
        }
        g_ullc_cam_stream_id = lv_ullc_stream_id_from_uuid(c_u);
        g_ullc_cam_srv = lv_ullc_cam_server_create(
            c_u, c_n, c_c, static_cast<uint16_t>(preferred_port > 0 ? preferred_port : LV_DEFAULT_LVSP_CTRL_PORT));
        if (g_ullc_cam_srv) {
            lv_ullc_cam_server_set_callbacks(
                g_ullc_cam_srv, on_lvsp_ullc_start_cb, on_lvsp_ullc_reconfig_cb, on_lvsp_ullc_stop_cb, nullptr);
            lv_ullc_cam_server_set_camera_ctrl_callback(
                g_ullc_cam_srv, on_lvsp_ullc_cam_ctrl_cb, nullptr);
            lv_ullc_cam_server_set_color_ctrl_callback(
                g_ullc_cam_srv, on_lvsp_ullc_color_ctrl_cb, nullptr);
            port = lv_ullc_cam_server_port(g_ullc_cam_srv);
        }
    }

    if (uuid) env->ReleaseStringUTFChars(uuid, c_u);
    if (name) env->ReleaseStringUTFChars(name, c_n);
    if (codecs) env->ReleaseStringUTFChars(codecs, c_c);
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    {
        std::unique_lock<std::shared_mutex> tlk(g_ullc_tx_mu);
        ensure_ullc_tx_locked();
        g_ullc_tx->prewarm_vulkan_async();
    }
#endif
    return static_cast<jint>(port);
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcCamServerStop(JNIEnv*, jclass) {
    std::lock_guard<std::mutex> lk(g_ullc_srv_mu);
    if (g_ullc_cam_srv) {
        lv_ullc_cam_server_destroy(g_ullc_cam_srv);
        g_ullc_cam_srv = nullptr;
    }
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxStart(
    JNIEnv* env, jclass,
    jstring dst_ip, jint dst_port, jint stream_id, jint target_mbps,
    jint loss_inject_pct, jboolean audit_hash) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    const char* c_ip = dst_ip ? env->GetStringUTFChars(dst_ip, nullptr) : "127.0.0.1";
    ullc::AndroidLiveTxConfig cfg{};
    cfg.dst_ipv4        = c_ip ? c_ip : "127.0.0.1";
    cfg.dst_port        = static_cast<uint16_t>(dst_port);
    cfg.stream_id       = static_cast<uint16_t>(stream_id > 0 ? stream_id : 1);
    cfg.target_mbps     = static_cast<uint32_t>(target_mbps > 0 ? target_mbps : 35);
    cfg.on_air_kbps     = cfg.target_mbps * 1000u;
    cfg.loss_inject_pct = static_cast<uint32_t>(loss_inject_pct > 0 ? loss_inject_pct : 0);
    cfg.audit_slot_hash = (audit_hash != JNI_FALSE);
    if (dst_ip) env->ReleaseStringUTFChars(dst_ip, c_ip);

    std::unique_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    ensure_ullc_tx_locked();
    return g_ullc_tx->start(cfg) ? JNI_TRUE : JNI_FALSE;
#else
    (void)env; (void)dst_ip; (void)dst_port; (void)stream_id; (void)target_mbps; (void)loss_inject_pct; (void)audit_hash;
    return JNI_FALSE;
#endif
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxStartEx(
    JNIEnv* env, jclass,
    jstring dst_ip, jint dst_port, jint stream_id, jint width, jint height,
    jint on_air_kbps, jint preview_kbps, jboolean auto_tally_bitrate,
    jboolean initial_tally_on_air, jboolean enable_warm_standby) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    const char* c_ip = dst_ip ? env->GetStringUTFChars(dst_ip, nullptr) : "127.0.0.1";
    ullc::AndroidLiveTxConfig cfg{};
    cfg.dst_ipv4             = c_ip ? c_ip : "127.0.0.1";
    cfg.dst_port             = static_cast<uint16_t>(dst_port > 0 ? dst_port : 51220);
    cfg.stream_id            = static_cast<uint16_t>(stream_id > 0 ? stream_id : g_ullc_cam_stream_id);
    cfg.width                = static_cast<uint32_t>((width > 0 && width <= 1280) ? 1280 : 1920);
    cfg.height               = static_cast<uint32_t>((cfg.width == 1280u || (height > 0 && height <= 720)) ? 720 : 1080);
    cfg.target_fps           = g_ullc_local_fps.load(std::memory_order_relaxed);
    cfg.on_air_kbps          = static_cast<uint32_t>(on_air_kbps >= 3000 ? on_air_kbps : 35000);
    cfg.preview_kbps         = static_cast<uint32_t>(preview_kbps >= 2000 ? preview_kbps : 12000);
    cfg.auto_tally_bitrate   = (auto_tally_bitrate != JNI_FALSE);
    cfg.initial_tally_on_air = (initial_tally_on_air != JNI_FALSE) ? 1u : 0u;
    cfg.enable_warm_standby  = (enable_warm_standby != JNI_FALSE);
    if (dst_ip) env->ReleaseStringUTFChars(dst_ip, c_ip);

    bool ok = false;
    {
        std::unique_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        ensure_ullc_tx_locked();
        ok = g_ullc_tx->start(cfg);
    }
    if (ok) {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.active            = true;
        g_remote_ullc.remote_controlled = false;
        ++g_remote_ullc.session_rev;
        std::snprintf(g_remote_ullc.rx_ip, sizeof(g_remote_ullc.rx_ip), "%s", cfg.dst_ipv4.c_str());
        g_remote_ullc.rx_udp_port = cfg.dst_port;
        g_remote_ullc.width       = cfg.width;
        g_remote_ullc.height      = cfg.height;
        g_remote_ullc.fps         = cfg.target_fps;
        g_remote_ullc.on_air_kbps = cfg.on_air_kbps;
        g_remote_ullc.preview_kbps= cfg.preview_kbps;
        g_remote_ullc.auto_tally  = cfg.auto_tally_bitrate;
    }
    return ok ? JNI_TRUE : JNI_FALSE;
#else
    (void)env; (void)dst_ip; (void)dst_port; (void)stream_id; (void)width; (void)height;
    (void)on_air_kbps; (void)preview_kbps; (void)auto_tally_bitrate;
    (void)initial_tally_on_air; (void)enable_warm_standby;
    return JNI_FALSE;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxStop(JNIEnv*, jclass) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    {
        std::unique_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx) g_ullc_tx->stop();
    }
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.active            = false;
        g_remote_ullc.remote_controlled = false;
        ++g_remote_ullc.session_rev;
    }
    {
        std::lock_guard<std::mutex> slk(g_ullc_srv_mu);
        if (g_ullc_cam_srv) lv_ullc_cam_server_update_state(g_ullc_cam_srv, 0u, nullptr);
    }
#endif
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxReconfigure(
    JNIEnv*, jclass, jint on_air_kbps, jint preview_kbps, jboolean auto_tally, jint width, jint height) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    const uint32_t loc_fps = g_ullc_local_fps.load(std::memory_order_relaxed);
    uint8_t ep = 1u;
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (!g_ullc_tx || !g_ullc_tx->is_running()) return 0;
        ep = g_ullc_tx->reconfigure(static_cast<uint32_t>(std::max(3000, int(on_air_kbps))),
                                    static_cast<uint32_t>(std::max(2000, int(preview_kbps))),
                                    auto_tally != JNI_FALSE,
                                    static_cast<uint32_t>(width),
                                    static_cast<uint32_t>(height),
                                    loc_fps);
        broadcast_live_epoch_locked(ep);
    }
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.on_air_kbps  = static_cast<uint32_t>(std::max(3000, int(on_air_kbps)));
        g_remote_ullc.preview_kbps = static_cast<uint32_t>(std::max(2000, int(preview_kbps)));
        g_remote_ullc.auto_tally   = (auto_tally != JNI_FALSE);
        if (width > 0)  g_remote_ullc.width  = (width <= 1280) ? 1280u : 1920u;
        if (height > 0) g_remote_ullc.height = (g_remote_ullc.width == 1280u) ? 720u : 1080u;
        g_remote_ullc.fps          = loc_fps;
    }
    return static_cast<jint>(ep);
#else
    (void)on_air_kbps; (void)preview_kbps; (void)auto_tally; (void)width; (void)height;
    return 0;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxSetTargetFps(
    JNIEnv*, jclass, jint target_fps) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    const uint32_t clamped = static_cast<uint32_t>(std::clamp(int(target_fps), 15, 60));
    g_ullc_local_fps.store(clamped, std::memory_order_relaxed);
    bool auto_t = true;
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.fps = clamped;
        auto_t = g_remote_ullc.auto_tally;
    }
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    if (g_ullc_tx && g_ullc_tx->is_running()) {
        const uint8_t ep = g_ullc_tx->reconfigure(0u, 0u, auto_t, 0u, 0u, clamped);
        broadcast_live_epoch_locked(ep);
    }
#else
    (void)target_fps;
#endif
}

JNIEXPORT jint JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxBumpEpoch(
    JNIEnv*, jclass, jfloat fx_px, jfloat fy_px) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    if (fx_px > 100.0f && fy_px > 100.0f) {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        g_remote_ullc.last_fx_px = fx_px;
        g_remote_ullc.last_fy_px = fy_px;
    }
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    if (!g_ullc_tx || !g_ullc_tx->is_running()) return 0;
    const uint8_t ep = g_ullc_tx->bump_epoch_for_lens_switch(fx_px, fy_px);
    broadcast_live_epoch_locked(ep);
    return static_cast<jint>(ep);
#else
    (void)fx_px; (void)fy_px;
    return 0;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxSetThermalStatus(
    JNIEnv*, jclass, jint thermal_status) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    g_ullc_thermal_status.store(int(thermal_status), std::memory_order_release);
    if (g_ullc_tx) g_ullc_tx->set_thermal_status(int(thermal_status));
#else
    (void)thermal_status;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxSetBatteryStatus(
    JNIEnv*, jclass, jint battery_pct, jboolean charging) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    g_ullc_battery_packed.store(
        lv_ullc_pack_battery(int(battery_pct), charging ? 1 : 0),
        std::memory_order_relaxed);
#else
    (void)battery_pct;
    (void)charging;
#endif
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxPushYuv420(
    JNIEnv* env, jclass,
    jobject y_buf, jobject u_buf, jobject v_buf,
    jint y_stride, jint uv_row_stride, jint uv_pixel_stride,
    jint width, jint height, jlong ts_ns, jlong exp_ns,
    jlong t_hal_ns, jlong on_avail_mono_ns) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    auto* y = static_cast<const uint8_t*>(env->GetDirectBufferAddress(y_buf));
    auto* u = static_cast<const uint8_t*>(env->GetDirectBufferAddress(u_buf));
    auto* v = static_cast<const uint8_t*>(env->GetDirectBufferAddress(v_buf));
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    if (!g_ullc_tx) return JNI_FALSE;
    return g_ullc_tx->push_camera_yuv420(y, y_stride, u, v, uv_row_stride, uv_pixel_stride,
                                         width, height, ts_ns, exp_ns, t_hal_ns, on_avail_mono_ns)
               ? JNI_TRUE
               : JNI_FALSE;
#else
    (void)env; (void)y_buf; (void)u_buf; (void)v_buf; (void)y_stride; (void)uv_row_stride;
    (void)uv_pixel_stride; (void)width; (void)height; (void)ts_ns; (void)exp_ns;
    (void)t_hal_ns; (void)on_avail_mono_ns;
    return JNI_FALSE;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxPushOis(
    JNIEnv*, jclass, jlong ts_ns, jfloat dx_px, jfloat dy_px) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    if (g_ullc_tx) g_ullc_tx->push_ois_shift(ts_ns, dx_px, dy_px);
#else
    (void)ts_ns; (void)dx_px; (void)dy_px;
#endif
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxGetSummary(
    JNIEnv* env, jclass) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    const std::string s = g_ullc_tx ? g_ullc_tx->format_summary() : "idle";
    return env->NewStringUTF(s.c_str());
#else
    return env->NewStringUTF("disabled");
#endif
}

JNIEXPORT jstring JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcTxGetLiveJson(
    JNIEnv* env, jclass) {
    RemoteUllcSessionState rem{};
    {
        std::lock_guard<std::mutex> rlk(g_remote_ullc_mu);
        rem = g_remote_ullc;
    }
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    ullc::AndroidLiveTxStats st{};
    bool running = false;
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx && g_ullc_tx->is_running()) {
            running = true;
            st = g_ullc_tx->stats();
            static std::atomic<int64_t> s_last_ep_bcast_ms{0};
            const int64_t now_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                                       std::chrono::steady_clock::now().time_since_epoch())
                                       .count();
            int64_t prev_ms = s_last_ep_bcast_ms.load(std::memory_order_relaxed);
            if (now_ms - prev_ms >= 500 &&
                s_last_ep_bcast_ms.compare_exchange_strong(prev_ms, now_ms, std::memory_order_relaxed)) {
                broadcast_live_epoch_locked(0u);
            }
        }
    }
    const std::string gpu_esc = json_escape(st.gpu_name.c_str(), st.gpu_name.size());
    const std::string ip_esc  = json_escape(rem.rx_ip, sizeof(rem.rx_ip));
    char buf[2048];
    std::snprintf(
        buf, sizeof(buf),
        "{\"running\":%s,\"remote\":%s,\"rev\":%llu,"
        "\"rxIp\":\"%s\",\"rxPort\":%u,\"audioPort\":%u,\"icPort\":%u,"
        "\"width\":%u,\"height\":%u,\"fps\":%u,\"onAirKbps\":%u,\"previewKbps\":%u,\"autoTally\":%s,"
        "\"tallyOnAir\":%u,\"instMbps\":%.2f,\"avgMbps\":%.2f,\"targetKbps\":%u,"
        "\"encMs\":%.2f,\"gpuMs\":%.2f,\"ransMs\":%.2f,\"rttMs\":%.2f,"
        "\"tHalP50Ms\":%.2f,\"tHalP95Ms\":%.2f,\"sensorFps\":%.2f,"
        "\"gpuName\":\"%s\",\"gpuFreqMhz\":%.0f,\"cleanSlots\":%u,\"epochId\":%u,"
        "\"thermalStatus\":%u,\"warmStandby\":%s,\"framesEncoded\":%llu,"
        "\"camCtrlRev\":%llu,\"remLens\":%u,\"remAfMode\":%u,\"remAeLock\":%u,"
        "\"remCtrlFlags\":%u,\"remZoomX100\":%u,\"remFocusPermil\":%u,\"remEvX10\":%d,"
        "\"colorCtrlRev\":%llu,\"remMatchRole\":%u,\"remColorAeLock\":%u,\"remColorWbMode\":%u,"
        "\"remColorFlags\":%u,\"remColorEvX100\":%d,\"remColorWbKelvin\":%u,\"remColorWbTint\":%d,"
        "\"remColorCtrlSeq\":%u}",
        running ? "true" : "false",
        rem.remote_controlled ? "true" : "false",
        static_cast<unsigned long long>(rem.session_rev),
        ip_esc.c_str(), unsigned(rem.rx_udp_port), unsigned(rem.rx_audio_port), unsigned(rem.rx_intercom_port),
        unsigned(running ? st.active_width : rem.width),
        unsigned(running ? st.active_height : rem.height),
        unsigned(rem.fps ? rem.fps : g_ullc_local_fps.load(std::memory_order_relaxed)),
        unsigned(rem.on_air_kbps), unsigned(rem.preview_kbps),
        rem.auto_tally ? "true" : "false",
        unsigned(st.last_tally_on_air), st.inst_bitrate_mbps, st.avg_bitrate_mbps, unsigned(st.target_kbps),
        st.avg_total_enc_ms, st.avg_gpu_ms, st.avg_rans_ms, st.rtt_p50_ms,
        st.t_hal_p50_ms, st.t_hal_p95_ms, st.sensor_fps,
        gpu_esc.c_str(), st.gpu_freq_mhz, unsigned(st.clean_slot_count), unsigned(st.active_epoch_id),
        unsigned(st.thermal_status), st.warm_standby ? "true" : "false",
        static_cast<unsigned long long>(st.frames_encoded),
        static_cast<unsigned long long>(rem.cam_ctrl_rev),
        unsigned(rem.rem_lens), unsigned(rem.rem_af_mode), unsigned(rem.rem_ae_lock),
        unsigned(rem.rem_ctrl_flags), unsigned(rem.rem_zoom_x100), unsigned(rem.rem_focus_permil),
        int(rem.rem_ev_x10),
        static_cast<unsigned long long>(rem.color_ctrl_rev),
        unsigned(rem.rem_match_role), unsigned(rem.rem_color_ae_lock), unsigned(rem.rem_color_wb_mode),
        unsigned(rem.rem_color_flags), int(rem.rem_color_ev_x100), unsigned(rem.rem_color_wb_kelvin),
        int(rem.rem_color_wb_tint), unsigned(rem.rem_color_ctrl_seq));
    return env->NewStringUTF(buf);
#else
    (void)rem;
    return env->NewStringUTF("{\"running\":false}");
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcReportPhysColorState(
    JNIEnv*, jclass,
    jint phys_caps, jint limit_flags, jint applied_ev_x100,
    jint applied_wb_kelvin, jint applied_wb_tint,
    jint min_ev_x100, jint max_ev_x100,
    jint match_role, jboolean antibanding_50hz,
    jlong applied_ctrl_seq, jboolean broadcast_now) {
    LV_UllcPhysColorTelemetry st{};
    lv_ullc_phys_color_telemetry_init(&st);
    st.stream_id         = g_ullc_cam_stream_id;
    st.phys_caps_mask    = static_cast<uint8_t>(phys_caps & 0xFF);
    st.limit_flags       = static_cast<uint8_t>(limit_flags & 0xFF);
    st.applied_ev_x100   = static_cast<int16_t>(std::clamp<int>(applied_ev_x100, -1200, 1200));
    st.applied_wb_kelvin = static_cast<uint16_t>(std::clamp<int>(applied_wb_kelvin, 0, 20000));
    st.applied_wb_tint   = static_cast<int16_t>(std::clamp<int>(applied_wb_tint, -300, 300));
    st.min_ev_x100       = static_cast<int16_t>(std::clamp<int>(min_ev_x100, -1200, 0));
    st.max_ev_x100       = static_cast<int16_t>(std::clamp<int>(max_ev_x100, 0, 1200));
    st.studio_match_role = static_cast<uint8_t>(std::clamp<int>(match_role, 0, 2));
    st.antibanding_50hz  = (antibanding_50hz != JNI_FALSE) ? 1u : 0u;
    st.applied_ctrl_seq  = static_cast<uint32_t>(applied_ctrl_seq & 0xFFFFFFFFLL);
    std::lock_guard<std::mutex> lk(g_ullc_srv_mu);
    if (g_ullc_cam_srv) {
        (void)lv_ullc_cam_server_update_phys_color_state(
            g_ullc_cam_srv, &st, (broadcast_now != JNI_FALSE) ? 1 : 0);
    }
}

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeBindHardwareBufferOes(
    JNIEnv* env, jclass, jobject hb_obj, jint oes_tex_id) {
    static auto pGetClientBuf = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
        eglGetProcAddress("eglGetNativeClientBufferANDROID"));
    static auto pCreateImg = reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(
        eglGetProcAddress("eglCreateImageKHR"));
    static auto pDestroyImg = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
        eglGetProcAddress("eglDestroyImageKHR"));
    static auto pImgTargetTex = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
        eglGetProcAddress("glEGLImageTargetTexture2DOES"));
    if (!pGetClientBuf || !pCreateImg || !pDestroyImg || !pImgTargetTex) return JNI_FALSE;

    EGLDisplay dpy = eglGetCurrentDisplay();
    if (dpy == EGL_NO_DISPLAY) return JNI_FALSE;

    thread_local EGLImageKHR tl_prev_img = EGL_NO_IMAGE_KHR;
    if (!hb_obj) {
        if (tl_prev_img != EGL_NO_IMAGE_KHR) {
            pDestroyImg(dpy, tl_prev_img);
            tl_prev_img = EGL_NO_IMAGE_KHR;
        }
        return JNI_TRUE;
    }
    if (oes_tex_id <= 0) return JNI_FALSE;
    AHardwareBuffer* ahb = AHardwareBuffer_fromHardwareBuffer(env, hb_obj);
    if (!ahb) return JNI_FALSE;
    EGLClientBuffer cbuf = pGetClientBuf(ahb);
    if (!cbuf) return JNI_FALSE;

    const EGLint attrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE };
    EGLImageKHR img = pCreateImg(dpy, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID, cbuf, attrs);
    if (img == EGL_NO_IMAGE_KHR) return JNI_FALSE;

    glBindTexture(GL_TEXTURE_EXTERNAL_OES, static_cast<GLuint>(oes_tex_id));
    pImgTargetTex(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(img));
    if (tl_prev_img != EGL_NO_IMAGE_KHR) {
        pDestroyImg(dpy, tl_prev_img);
    }
    tl_prev_img = img;
    return JNI_TRUE;
}

#if defined(LANVID_HAS_ULLC_ANDROID_TX)
namespace {

std::mutex              g_ahb_reader_mu;
std::mutex              g_ahb_cb_mu;
std::mutex              g_ahb_drain_mu;
std::condition_variable g_ahb_drain_cv;
std::atomic<uint32_t>   g_ahb_inflight_images{0u};
AImageReader*           g_ahb_reader = nullptr;
std::atomic<bool>       g_ahb_active{false};
std::atomic<int>        g_ahb_decimate_step{1};
std::atomic<uint64_t>   g_ahb_rx_counter{0ull};
std::atomic<int64_t>    g_ahb_last_exp_ns{6'670'000LL};
std::atomic<bool>       g_ahb_ts_is_realtime{true};
std::atomic<int>        g_ahb_width{1920};
std::atomic<int>        g_ahb_height{1080};

struct AhbImageLease {
    AImage*          img = nullptr;
    AHardwareBuffer* ahb = nullptr;
};

int64_t clock_now_ns(clockid_t clk) noexcept {
    struct timespec ts{};
    clock_gettime(clk, &ts);
    return int64_t(ts.tv_sec) * 1'000'000'000LL + int64_t(ts.tv_nsec);
}

void release_aimage_cb(void* ctx) noexcept {
    if (!ctx) return;
    auto* lease = static_cast<AhbImageLease*>(ctx);
    if (lease->img) AImage_delete(lease->img);
    if (lease->ahb) AHardwareBuffer_release(lease->ahb);
    delete lease;
    std::lock_guard<std::mutex> dlk(g_ahb_drain_mu);
    if (g_ahb_inflight_images.fetch_sub(1u, std::memory_order_acq_rel) == 1u) {
        g_ahb_drain_cv.notify_all();
    }
}

void on_ahb_image_available(void*, AImageReader* reader) {
    thread_local bool ahb_prio_elevated = false;
    if (!ahb_prio_elevated) {
        (void)setpriority(PRIO_PROCESS, 0, -10);
        ahb_prio_elevated = true;
    }
    std::unique_lock<std::mutex> cb_lk(g_ahb_cb_mu);
    if (!g_ahb_active.load(std::memory_order_acquire) || !reader || reader != g_ahb_reader) {
        return;
    }
    AImage* image = nullptr;
    int acquire_fence_fd = -1;
    const media_status_t st = AImageReader_acquireLatestImageAsync(reader, &image, &acquire_fence_fd);
    if (st != AMEDIA_OK || !image) {
        if (acquire_fence_fd >= 0) ::close(acquire_fence_fd);
        return;
    }

    // Zero-GPU-cost decimation (e.g. 120 -> 60 fps on Galaxy S21 ConstrainedHighSpeed):
    // immediately close fence and delete every odd AImage before touching Vulkan!
    const uint64_t idx = g_ahb_rx_counter.fetch_add(1ull, std::memory_order_relaxed);
    const int step = g_ahb_decimate_step.load(std::memory_order_relaxed);
    if (step > 1 && (idx % uint64_t(step)) != 0ull) {
        if (acquire_fence_fd >= 0) ::close(acquire_fence_fd);
        AImage_delete(image);
        return;
    }

    AHardwareBuffer* ahb = nullptr;
    if (AImage_getHardwareBuffer(image, &ahb) != AMEDIA_OK || !ahb) {
        if (acquire_fence_fd >= 0) ::close(acquire_fence_fd);
        AImage_delete(image);
        return;
    }

    int64_t raw_ts = 0;
    (void)AImage_getTimestamp(image, &raw_ts);
    int32_t w = g_ahb_width.load(std::memory_order_relaxed);
    int32_t h = g_ahb_height.load(std::memory_order_relaxed);
    (void)AImage_getWidth(image, &w);
    (void)AImage_getHeight(image, &h);

    const int64_t now_mono = clock_now_ns(CLOCK_MONOTONIC);
    const int64_t now_boot = clock_now_ns(CLOCK_BOOTTIME);
    const int64_t exp_ns   = g_ahb_last_exp_ns.load(std::memory_order_relaxed);
    const bool is_rt = g_ahb_ts_is_realtime.load(std::memory_order_relaxed);
    const int64_t diff_boot = (now_boot >= raw_ts) ? (now_boot - raw_ts) : (raw_ts - now_boot);
    const int64_t diff_mono = (now_mono >= raw_ts) ? (now_mono - raw_ts) : (raw_ts - now_mono);
    const int64_t sensor_now = (is_rt && diff_boot <= diff_mono) ? now_boot : ((diff_mono < diff_boot) ? now_mono : now_boot);
    const int64_t t_hal_ns = std::max<int64_t>(0LL, sensor_now - (raw_ts + exp_ns));

    if (idx == 0ull) {
        LV_LOGI("M8-B AHB zero-copy first PRIVATE AImage arrived: %dx%d step=1/%d fence=%d",
                w, h, step, acquire_fence_fd);
    }

    // Retain an explicit kernel GraphicBuffer reference on `ahb` AND track the live `AImage*`
    // so `AImageReader_delete` strictly waits until every acquired AImage is deleted!
    AHardwareBuffer_acquire(ahb);
    g_ahb_inflight_images.fetch_add(1u, std::memory_order_acq_rel);
    auto* lease = new AhbImageLease{image, ahb};
    cb_lk.unlock();

    std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
    if (g_ullc_tx && g_ullc_tx->is_running()) {
        // push_camera_ahb takes ownership of acquire_fence_fd and calls release_aimage_cb(lease) after k0 finishes.
        (void)g_ullc_tx->push_camera_ahb(ahb, acquire_fence_fd, w, h, raw_ts, exp_ns, t_hal_ns, now_mono,
                                         release_aimage_cb, lease);
    } else {
        if (acquire_fence_fd >= 0) ::close(acquire_fence_fd);
        release_aimage_cb(lease);
    }
}

void destroy_ahb_reader_locked() {
    AImageReader* old_reader = nullptr;
    {
        std::lock_guard<std::mutex> cb_lk(g_ahb_cb_mu);
        g_ahb_active.store(false, std::memory_order_release);
        if (g_ahb_reader) {
            AImageReader_setImageListener(g_ahb_reader, nullptr);
            old_reader = g_ahb_reader;
            g_ahb_reader = nullptr;
        }
    }
    // Synchronously drain queued & GPU-in-flight AHB frames and clear Vulkan AHB cache BEFORE AImageReader_delete!
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx) g_ullc_tx->flush_and_clear_ahb();
    }
    {
        std::unique_lock<std::mutex> dlk(g_ahb_drain_mu);
        g_ahb_drain_cv.wait_for(dlk, std::chrono::milliseconds(1000), []() {
            return g_ahb_inflight_images.load(std::memory_order_acquire) == 0u;
        });
    }
    if (old_reader) {
        AImageReader_delete(old_reader);
    }
}

}  // namespace
#endif

JNIEXPORT jboolean JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcAhbSupported(JNIEnv*, jclass) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    {
        std::shared_lock<std::shared_mutex> lk(g_ullc_tx_mu);
        if (g_ullc_tx && g_ullc_tx->is_running()) {
            // If encoder is already running and initialized Vulkan, check live status; otherwise static probe.
            if (g_ullc_tx->ahb_zero_copy_supported()) return JNI_TRUE;
        }
    }
    return ullc::UllcAndroidLiveTransmitter::probe_ahb_zero_copy_supported() ? JNI_TRUE : JNI_FALSE;
#else
    return JNI_FALSE;
#endif
}

JNIEXPORT jobject JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcAhbCreateReader(
    JNIEnv* env, jclass, jint width, jint height, jint max_images,
    jboolean high_speed_video, jint decimate_step, jboolean ts_is_realtime) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    std::lock_guard<std::mutex> lk(g_ahb_reader_mu);
    destroy_ahb_reader_locked();

    const int32_t w = std::max<int32_t>(320, int32_t(width));
    const int32_t h = std::max<int32_t>(240, int32_t(height));
    const int32_t m = std::clamp<int32_t>(int32_t(max_images), 3, 12);
    // Samsung Exynos ConstrainedHighSpeed requires pure AHARDWAREBUFFER_USAGE_VIDEO_ENCODE (0x10000)
    // to switch the sensor into high-speed binned 2016x1134 mode; Mali-G78 Vulkan imports it directly via AHB.
    const uint64_t usage = (high_speed_video != JNI_FALSE)
                               ? AHARDWAREBUFFER_USAGE_VIDEO_ENCODE
                               : AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE;
    const int eff_dec = std::max<int>(1, int(decimate_step));

    AImageReader* reader = nullptr;
    const media_status_t st = AImageReader_newWithUsage(w, h, AIMAGE_FORMAT_PRIVATE, usage, m, &reader);
    if (st != AMEDIA_OK || !reader) {
        LV_LOGE("AImageReader_newWithUsage(%dx%d PRIVATE usage=0x%llx max=%d) failed: %d",
                w, h, static_cast<unsigned long long>(usage), m, int(st));
        return nullptr;
    }

    g_ahb_width.store(w, std::memory_order_relaxed);
    g_ahb_height.store(h, std::memory_order_relaxed);
    g_ahb_decimate_step.store(eff_dec, std::memory_order_relaxed);
    g_ahb_ts_is_realtime.store(ts_is_realtime != JNI_FALSE, std::memory_order_relaxed);
    g_ahb_rx_counter.store(0ull, std::memory_order_relaxed);
    g_ahb_active.store(true, std::memory_order_release);

    AImageReader_ImageListener listener{};
    listener.context = nullptr;
    listener.onImageAvailable = on_ahb_image_available;
    if (AImageReader_setImageListener(reader, &listener) != AMEDIA_OK) {
        AImageReader_delete(reader);
        g_ahb_active.store(false, std::memory_order_release);
        return nullptr;
    }

    ANativeWindow* win = nullptr;
    if (AImageReader_getWindow(reader, &win) != AMEDIA_OK || !win) {
        AImageReader_setImageListener(reader, nullptr);
        AImageReader_delete(reader);
        g_ahb_active.store(false, std::memory_order_release);
        return nullptr;
    }

    jobject surface = ANativeWindow_toSurface(env, win);
    if (!surface) {
        AImageReader_setImageListener(reader, nullptr);
        AImageReader_delete(reader);
        g_ahb_active.store(false, std::memory_order_release);
        return nullptr;
    }

    g_ahb_reader = reader;
    LV_LOGI("Created native AImageReader PRIVATE AHB %dx%d max=%d hs=%d decimate=1/%d",
            w, h, m, (high_speed_video != JNI_FALSE) ? 1 : 0, std::max<int>(1, int(decimate_step)));
    return surface;
#else
    (void)env; (void)width; (void)height; (void)max_images; (void)high_speed_video; (void)decimate_step; (void)ts_is_realtime;
    return nullptr;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcAhbUpdateExposureNs(
    JNIEnv*, jclass, jlong exp_ns) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    if (exp_ns > 0) g_ahb_last_exp_ns.store(int64_t(exp_ns), std::memory_order_relaxed);
#else
    (void)exp_ns;
#endif
}

JNIEXPORT void JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcAhbDestroyReader(JNIEnv*, jclass) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    std::lock_guard<std::mutex> lk(g_ahb_reader_mu);
    destroy_ahb_reader_locked();
#endif
}

JNIEXPORT jlong JNICALL Java_com_lanvid_app_LanVidNative_nativeUllcAhbRxCount(JNIEnv*, jclass) {
#if defined(LANVID_HAS_ULLC_ANDROID_TX)
    return static_cast<jlong>(g_ahb_rx_counter.load(std::memory_order_relaxed));
#else
    return 0;
#endif
}

}  // extern "C"
