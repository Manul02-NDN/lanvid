#include "lanvid/ullc_lab_c_api.h"

#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <sstream>
#include <string>
#include <vector>

#include "lab/ullc_capture.hpp"
#include "lab/ullc_hw_replay.hpp"

#if defined(__APPLE__)
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMedia/CoreMedia.h>
#include <CoreVideo/CoreVideo.h>
#include "lab/ullc_hw_replay_apple.hpp"
extern "C" int lv_apple_query_thermal_state(void);
#endif

#if defined(__ANDROID__)
#include "lab/ullc_hw_replay_android.hpp"
#endif

namespace {

using namespace lanvid::lab;

char* dup_cstr(const std::string& s) {
    char* out = static_cast<char*>(std::malloc(s.size() + 1));
    if (!out) return nullptr;
    std::memcpy(out, s.c_str(), s.size() + 1);
    return out;
}

std::string json_esc(const std::string& s) {
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c >= 0x20) out.push_back(static_cast<char>(c));
                break;
        }
    }
    return out;
}

std::mutex g_status_mu;
std::string g_status_text = "idle";

void set_status(const std::string& s) {
    std::lock_guard<std::mutex> lk(g_status_mu);
    g_status_text = s;
}

// Read-only file-backed mmap Y4M reader: consumes ~0 MB dirty anonymous RAM on 4 GB iOS / 8 GB Android.
class MmapY4mClip {
public:
    MmapY4mClip() = default;
    ~MmapY4mClip() { close(); }

    MmapY4mClip(const MmapY4mClip&) = delete;
    MmapY4mClip& operator=(const MmapY4mClip&) = delete;

    bool open(const std::string& path) {
        close();
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) return false;

        struct stat st{};
        if (::fstat(fd_, &st) != 0 || st.st_size <= 32) {
            close();
            return false;
        }
        map_len_ = static_cast<size_t>(st.st_size);
        void* p = ::mmap(nullptr, map_len_, PROT_READ, MAP_PRIVATE, fd_, 0);
        if (p == MAP_FAILED || !p) {
            close();
            return false;
        }
        ::madvise(p, map_len_, MADV_SEQUENTIAL);
        map_ptr_ = static_cast<const uint8_t*>(p);

        // Parse header line
        size_t pos = 0;
        while (pos < map_len_ && map_ptr_[pos] != '\n') ++pos;
        if (pos >= map_len_ || pos < 10 || std::memcmp(map_ptr_, "YUV4MPEG2", 9) != 0) {
            close();
            return false;
        }
        std::string hdr(reinterpret_cast<const char*>(map_ptr_), pos);
        ++pos; // skip '\n'

        const char* hp = hdr.c_str() + 9;
        while (*hp) {
            while (*hp == ' ') ++hp;
            if (*hp == 'W') width_ = std::atoi(hp + 1);
            else if (*hp == 'H') height_ = std::atoi(hp + 1);
            else if (*hp == 'F') {
                int n = 0, d = 1;
                if (std::sscanf(hp + 1, "%d:%d", &n, &d) == 2 && n > 0 && d > 0) {
                    fps_num_ = n;
                    fps_den_ = d;
                }
            }
            while (*hp && *hp != ' ') ++hp;
        }
        if (width_ <= 0 || height_ <= 0 || (width_ & 1) || (height_ & 1)) {
            close();
            return false;
        }

        const size_t y_sz = static_cast<size_t>(width_) * static_cast<size_t>(height_);
        const size_t uv_sz = y_sz / 4;
        const size_t frame_bytes = y_sz + 2 * uv_sz;

        while (pos + 6 <= map_len_) {
            if (std::memcmp(map_ptr_ + pos, "FRAME", 5) != 0) break;
            while (pos < map_len_ && map_ptr_[pos] != '\n') ++pos;
            if (pos >= map_len_) break;
            ++pos; // skip '\n'
            if (pos + frame_bytes > map_len_) break;

            RawFrameView v{};
            v.y_plane   = map_ptr_ + pos;
            v.u_plane   = map_ptr_ + pos + y_sz;
            v.v_plane   = map_ptr_ + pos + y_sz + uv_sz;
            v.width     = width_;
            v.height    = height_;
            v.y_stride  = width_;
            v.uv_stride = width_ / 2;
            frames_.push_back(v);
            pos += frame_bytes;
        }

        if (frames_.empty()) {
            close();
            return false;
        }
        return true;
    }

    void close() {
        frames_.clear();
        if (map_ptr_) {
            ::munmap(const_cast<uint8_t*>(map_ptr_), map_len_);
            map_ptr_ = nullptr;
            map_len_ = 0;
        }
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    int fps() const noexcept { return (fps_den_ > 0) ? std::max(1, (fps_num_ + fps_den_ / 2) / fps_den_) : 60; }
    const std::vector<RawFrameView>& frames() const noexcept { return frames_; }

private:
    int fd_ = -1;
    const uint8_t* map_ptr_ = nullptr;
    size_t map_len_ = 0;
    int width_ = 0;
    int height_ = 0;
    int fps_num_ = 60;
    int fps_den_ = 1;
    std::vector<RawFrameView> frames_;
};

#if defined(__APPLE__)
struct AppleCaptureGlobal {
    std::mutex mu;
    AppleAlignedRawRingWriter ring;
    std::string out_dir;
    std::string scene_tag;
    std::string raw_nv12_path;
    int width = 1920;
    int height = 1080;
    int fps = 60;
    int max_frames = 360;
    std::atomic<bool> active{false};
    uint64_t luma_sum = 0;
    uint64_t luma_samples = 0;
    std::vector<CaptureFrameMeta> frames;
    std::vector<ImuGyroSample> imu;
};

AppleCaptureGlobal g_apple_cap;
#endif

#if defined(__ANDROID__)
struct AndroidCaptureGlobal {
    std::mutex mu;
    AndroidPrefaultedRawRecorder rec;
    std::atomic<bool> active{false};
    int fps = 60;
    int imu_hz = 500;
};

AndroidCaptureGlobal g_android_cap;
#endif

} // namespace

extern "C" {

void lv_ullc_lab_free_string(char* str) {
    std::free(str);
}

char* lv_ullc_lab_get_status(void) {
    std::lock_guard<std::mutex> lk(g_status_mu);
    return dup_cstr(g_status_text);
}

#if defined(__APPLE__)
int lv_ullc_lab_apple_start_capture(const char* out_dir,
                                    const char* scene_tag,
                                    int width,
                                    int height,
                                    int fps,
                                    int max_frames) {
    if (!out_dir || !scene_tag || width <= 0 || height <= 0 || (width & 1) || (height & 1)) {
        return -1;
    }
    max_frames = std::clamp(max_frames, 30, 480);

    std::lock_guard<std::mutex> lk(g_apple_cap.mu);
    g_apple_cap.active.store(false, std::memory_order_release);
    g_apple_cap.ring.close();

    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    g_apple_cap.out_dir = out_dir;
    g_apple_cap.scene_tag = scene_tag;
    g_apple_cap.raw_nv12_path = std::string(out_dir) + "/" + scene_tag + ".nv12";
    g_apple_cap.width = width;
    g_apple_cap.height = height;
    g_apple_cap.fps = std::clamp(fps, 1, 240);
    g_apple_cap.max_frames = max_frames;
    g_apple_cap.luma_sum = 0;
    g_apple_cap.luma_samples = 0;
    g_apple_cap.frames.clear();
    g_apple_cap.frames.reserve(static_cast<size_t>(max_frames));
    g_apple_cap.imu.clear();
    g_apple_cap.imu.reserve(static_cast<size_t>(max_frames) * 4u);

    if (!g_apple_cap.ring.open(g_apple_cap.raw_nv12_path,
                               256ull * 1024ull * 1024ull,
                               4ull * 1024ull * 1024ull)) {
        return -2;
    }

    g_apple_cap.active.store(true, std::memory_order_release);
    set_status(std::string("capturing:") + scene_tag);
    return max_frames;
}

int lv_ullc_lab_apple_push_sample_buffer(const void* cm_sample_buffer,
                                         const void* session_sync_clock,
                                         int64_t exposure_ns,
                                         float iso,
                                         float lens_pos,
                                         float focal_mm,
                                         float fx,
                                         float fy,
                                         float cx,
                                         float cy) {
    if (!g_apple_cap.active.load(std::memory_order_acquire) || !cm_sample_buffer) return 0;

    auto sbuf = reinterpret_cast<CMSampleBufferRef>(const_cast<void*>(cm_sample_buffer));
    CVImageBufferRef pb = CMSampleBufferGetImageBuffer(sbuf);
    if (!pb) return -1;

    const int w = static_cast<int>(CVPixelBufferGetWidth(pb));
    const int h = static_cast<int>(CVPixelBufferGetHeight(pb));
    if (w != g_apple_cap.width || h != g_apple_cap.height) return -2;

    const CMTime raw_pts = CMSampleBufferGetPresentationTimeStamp(sbuf);
    const int64_t raw_ns = (CMTIME_IS_VALID(raw_pts) && raw_pts.timescale > 0)
        ? static_cast<int64_t>((static_cast<double>(raw_pts.value) * 1e9) / raw_pts.timescale)
        : 0;
    const int64_t host_ns = apple_convert_capture_pts_to_host_ns(cm_sample_buffer, session_sync_clock);

    std::lock_guard<std::mutex> lk(g_apple_cap.mu);
    if (!g_apple_cap.active.load(std::memory_order_relaxed)) return 0;
    if (static_cast<int>(g_apple_cap.frames.size()) >= g_apple_cap.max_frames) {
        g_apple_cap.active.store(false, std::memory_order_release);
        return 0;
    }

    CVPixelBufferLockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    const auto* y_ptr = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 0));
    const auto* uv_ptr = static_cast<const uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pb, 1));
    const int y_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(pb, 0));
    const int uv_stride = static_cast<int>(CVPixelBufferGetBytesPerRowOfPlane(pb, 1));

    // Lightweight 32x18 grid luma sampling every 15th frame (< 0.02 ms) for photometric audit (Y_bar)
    if (y_ptr && (g_apple_cap.frames.size() % 15u == 0u)) {
        const int step_x = std::max(1, w / 32);
        const int step_y = std::max(1, h / 18);
        uint64_t f_sum = 0, f_cnt = 0;
        for (int yy = step_y / 2; yy < h; yy += step_y) {
            const uint8_t* row = y_ptr + static_cast<size_t>(yy) * static_cast<size_t>(y_stride);
            for (int xx = step_x / 2; xx < w; xx += step_x) {
                f_sum += row[xx];
                ++f_cnt;
            }
        }
        g_apple_cap.luma_sum += f_sum;
        g_apple_cap.luma_samples += f_cnt;
    }

    const bool ok = g_apple_cap.ring.push_nv12_frame(y_ptr, y_stride, uv_ptr, uv_stride, w, h);
    CVPixelBufferUnlockBaseAddress(pb, kCVPixelBufferLock_ReadOnly);
    if (!ok) return -3;

    CaptureFrameMeta m{};
    m.frame_idx        = static_cast<int>(g_apple_cap.frames.size());
    m.sensor_ts_ns     = host_ns;
    m.raw_sensor_ts_ns = raw_ns;
    m.exposure_ns      = exposure_ns;
    m.iso              = iso;
    m.lens_focus       = lens_pos;
    m.focal_length_mm  = focal_mm;
    m.fx               = fx;
    m.fy               = fy;
    m.cx               = cx;
    m.cy               = cy;
    g_apple_cap.frames.push_back(m);

    const int count = static_cast<int>(g_apple_cap.frames.size());
    if (count >= g_apple_cap.max_frames) {
        g_apple_cap.active.store(false, std::memory_order_release);
    }
    return count;
}

void lv_ullc_lab_apple_push_gyro(int64_t host_ts_ns, double wx, double wy, double wz) {
    if (!g_apple_cap.active.load(std::memory_order_acquire)) return;
    std::lock_guard<std::mutex> lk(g_apple_cap.mu);
    if (!g_apple_cap.active.load(std::memory_order_relaxed)) return;
    ImuGyroSample s{};
    s.ts_ns = host_ts_ns;
    s.wx = wx;
    s.wy = wy;
    s.wz = wz;
    g_apple_cap.imu.push_back(s);
}

char* lv_ullc_lab_apple_finish_capture(const char* device_model,
                                       const char* os_version,
                                       int ae_locked,
                                       int ois_enabled,
                                       int64_t fixed_exposure_ns) {
    std::lock_guard<std::mutex> lk(g_apple_cap.mu);
    g_apple_cap.active.store(false, std::memory_order_release);
    set_status("flushing_raw_ring");

    const bool ring_ok = g_apple_cap.ring.close();
    const uint32_t ring_drops = g_apple_cap.ring.frames_dropped();
    const int n_frames = static_cast<int>(g_apple_cap.frames.size());
    if (!ring_ok || n_frames <= 0) {
        set_status("error:empty_or_ring_io");
        return dup_cstr("{\"ok\":false,\"error\":\"empty_or_ring_io\"}");
    }

    const std::string base = g_apple_cap.out_dir + "/" + g_apple_cap.scene_tag;
    CaptureDumpPaths paths{};
    paths.raw_nv12_path   = g_apple_cap.raw_nv12_path;
    paths.y4m_path        = base + ".y4m";
    paths.frames_csv_path = base + ".frames.csv";
    paths.imu_csv_path    = base + ".imu.csv";
    paths.cam_json_path   = base + ".cam.json";

    set_status("converting_nv12_to_y4m");
    const bool y4m_ok = convert_raw_nv12_file_to_y4m(
        paths.raw_nv12_path, paths.y4m_path,
        g_apple_cap.width, g_apple_cap.height, n_frames, g_apple_cap.fps, 1);

    // Delete temporary .nv12 to free 1.12 GB on iPhone flash once .y4m is safely written
    if (y4m_ok) {
        std::remove(paths.raw_nv12_path.c_str());
    }

    double imu_meas_hz = 0.0;
    if (g_apple_cap.imu.size() >= 2) {
        const int64_t dt_ns = g_apple_cap.imu.back().ts_ns - g_apple_cap.imu.front().ts_ns;
        if (dt_ns > 0) {
            imu_meas_hz = (static_cast<double>(g_apple_cap.imu.size() - 1u) * 1e9) / static_cast<double>(dt_ns);
        }
    }
    const double mean_y = (g_apple_cap.luma_samples > 0u)
        ? (static_cast<double>(g_apple_cap.luma_sum) / static_cast<double>(g_apple_cap.luma_samples))
        : 0.0;

    CaptureSessionInfo info{};
    info.device_model      = device_model ? device_model : "iPhone";
    info.os_version        = os_version ? os_version : "iOS";
    info.scene_tag         = g_apple_cap.scene_tag;
    info.physical_camera_id = "builtInWideAngleCamera";
    info.color_range       = "FULL";
    info.pixel_format      = "420f_NV12_to_Y4M";
    info.ts_clock_source   = "HOST_TIME_CLOCK_MACH_CONTINUOUS";
    info.width             = g_apple_cap.width;
    info.height            = g_apple_cap.height;
    info.fps               = g_apple_cap.fps;
    info.imu_hz            = 100;
    info.imu_measured_hz   = imu_meas_hz;
    info.mean_luma_y       = mean_y;
    info.crop_scale_s      = 1.0f;
    info.eis_enabled       = false;
    info.ois_enabled       = (ois_enabled != 0);
    info.ae_locked         = (ae_locked != 0);
    info.fixed_exposure_ns = fixed_exposure_ns;
    float final_iso = 0.0f;
    if (!g_apple_cap.frames.empty()) {
        info.fx = g_apple_cap.frames.back().fx;
        info.fy = g_apple_cap.frames.back().fy;
        info.cx = g_apple_cap.frames.back().cx;
        info.cy = g_apple_cap.frames.back().cy;
        final_iso = g_apple_cap.frames.back().iso;
    }

    std::vector<OisShiftSample> empty_ois;
    const bool meta_ok = write_capture_metadata(paths, info, g_apple_cap.frames, g_apple_cap.imu, empty_ois);
    set_status("ready:" + paths.y4m_path);

    std::ostringstream oss;
    oss.setf(std::ios::fixed);
    oss.precision(2);
    oss << "{\"ok\":" << ((y4m_ok && meta_ok) ? "true" : "false")
        << ",\"frames\":" << n_frames
        << ",\"imu_samples\":" << g_apple_cap.imu.size()
        << ",\"imu_hz\":" << imu_meas_hz
        << ",\"mean_y\":" << mean_y
        << ",\"iso\":" << final_iso
        << ",\"fx\":" << info.fx
        << ",\"fy\":" << info.fy
        << ",\"cx\":" << info.cx
        << ",\"cy\":" << info.cy
        << ",\"ring_drops\":" << ring_drops
        << ",\"y4m_path\":\"" << json_esc(paths.y4m_path) << "\"}";
    return dup_cstr(oss.str());
}
#endif // defined(__APPLE__)

#if defined(__ANDROID__)
int lv_ullc_lab_android_start_capture(int width,
                                      int height,
                                      int max_frames,
                                      int requested_gyro_hz) {
    std::lock_guard<std::mutex> lk(g_android_cap.mu);
    g_android_cap.active.store(false, std::memory_order_release);
    g_android_cap.imu_hz = std::clamp(requested_gyro_hz, 100, 1000);

    if (!g_android_cap.rec.allocate_and_prefault(width, height, max_frames)) {
        set_status("error:mmap_prefault_failed");
        return -1;
    }
    g_android_cap.rec.start_gyro(g_android_cap.imu_hz);
    g_android_cap.active.store(true, std::memory_order_release);
    set_status("capturing_android_raw");
    return g_android_cap.rec.max_frames();
}

int lv_ullc_lab_android_push_yuv420(const uint8_t* y_ptr,
                                    int y_stride,
                                    const uint8_t* u_ptr,
                                    const uint8_t* v_ptr,
                                    int uv_row_stride,
                                    int uv_pixel_stride,
                                    int64_t sensor_ts_ns,
                                    int64_t raw_sensor_ts_ns,
                                    int64_t exposure_ns,
                                    float iso,
                                    float lens_focus,
                                    float focal_mm,
                                    float fx,
                                    float fy,
                                    float cx,
                                    float cy) {
    if (!g_android_cap.active.load(std::memory_order_acquire)) return 0;

    CaptureFrameMeta m{};
    m.sensor_ts_ns     = sensor_ts_ns;
    m.raw_sensor_ts_ns = raw_sensor_ts_ns;
    m.exposure_ns      = exposure_ns;
    m.iso              = iso;
    m.lens_focus       = lens_focus;
    m.focal_length_mm  = focal_mm;
    m.fx               = fx;
    m.fy               = fy;
    m.cx               = cx;
    m.cy               = cy;

    if (!g_android_cap.rec.push_yuv420_frame(
            y_ptr, y_stride, u_ptr, v_ptr, uv_row_stride, uv_pixel_stride, m)) {
        g_android_cap.active.store(false, std::memory_order_release);
        return 0;
    }

    const int cnt = g_android_cap.rec.captured_frames();
    if (cnt >= g_android_cap.rec.max_frames()) {
        g_android_cap.active.store(false, std::memory_order_release);
    }
    return cnt;
}

void lv_ullc_lab_android_push_ois(int64_t ts_ns,
                                  float x_shift,
                                  float y_shift,
                                  float raw_x_shift,
                                  float raw_y_shift) {
    if (!g_android_cap.active.load(std::memory_order_acquire)) return;
    OisShiftSample s{ts_ns, x_shift, y_shift, raw_x_shift, raw_y_shift};
    g_android_cap.rec.push_ois_sample(s);
}

char* lv_ullc_lab_android_finish_capture(const char* out_dir,
                                         const char* scene_tag,
                                         const char* device_model,
                                         const char* os_version,
                                         const char* ts_clock_source,
                                         const char* physical_camera_id,
                                         float crop_scale_s,
                                         int ois_enabled,
                                         int ae_locked,
                                         int64_t fixed_exposure_ns) {
    std::lock_guard<std::mutex> lk(g_android_cap.mu);
    g_android_cap.active.store(false, std::memory_order_release);
    set_status("flushing_android_y4m");

    if (!out_dir || !scene_tag) {
        g_android_cap.rec.release();
        return dup_cstr("{\"ok\":false,\"error\":\"invalid_args\"}");
    }

    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    const std::string base = std::string(out_dir) + "/" + scene_tag;
    CaptureDumpPaths paths{};
    paths.y4m_path        = base + ".y4m";
    paths.frames_csv_path = base + ".frames.csv";
    paths.imu_csv_path    = base + ".imu.csv";
    paths.ois_csv_path    = base + ".ois.csv";
    paths.cam_json_path   = base + ".cam.json";

    CaptureSessionInfo info{};
    info.device_model       = device_model ? device_model : "Android";
    info.os_version         = os_version ? os_version : "Android";
    info.scene_tag          = scene_tag;
    info.physical_camera_id = physical_camera_id ? physical_camera_id : "";
    info.crop_scale_s       = (crop_scale_s > 0.0f) ? crop_scale_s : 1.0f;
    info.color_range        = "FULL";
    info.pixel_format       = "YUV_420_888_to_Y4M";
    info.ts_clock_source    = ts_clock_source ? ts_clock_source : "UNKNOWN";
    info.fps                = 60;
    info.imu_hz             = g_android_cap.imu_hz;
    info.eis_enabled        = false;
    info.ois_enabled        = (ois_enabled != 0);
    info.ae_locked          = (ae_locked != 0);
    info.fixed_exposure_ns  = fixed_exposure_ns;

    const int n_frames = g_android_cap.rec.captured_frames();
    const bool ok = g_android_cap.rec.flush_to_disk(paths, info);
    g_android_cap.rec.release();

    set_status(ok ? ("ready:" + paths.y4m_path) : "error:flush_failed");
    char num_buf[128] = {};
    std::snprintf(num_buf, sizeof(num_buf),
                  ",\"mean_y\":%.1f,\"imu_hz\":%.1f",
                  info.mean_luma_y, info.imu_measured_hz);
    std::ostringstream oss;
    oss << "{\"ok\":" << (ok ? "true" : "false")
        << ",\"frames\":" << n_frames
        << num_buf
        << ",\"y4m_path\":\"" << json_esc(paths.y4m_path) << "\"}";
    return dup_cstr(oss.str());
}
#endif // defined(__ANDROID__)

char* lv_ullc_lab_run_replay_suite(const char* y4m_path,
                                   const char* out_dir,
                                   const char* tag_prefix,
                                   const char* h264_hw_component,
                                   const char* hevc_hw_component,
                                   int include_hevc) {
    if (!y4m_path || !out_dir || !tag_prefix) {
        return dup_cstr("{\"ok\":false,\"error\":\"invalid_args\"}");
    }

    set_status("opening_y4m_mmap");
    MmapY4mClip clip;
    if (!clip.open(y4m_path)) {
        set_status("error:open_y4m_failed");
        return dup_cstr("{\"ok\":false,\"error\":\"open_y4m_failed\"}");
    }

    std::error_code ec;
    std::filesystem::create_directories(out_dir, ec);

    struct RunSpec {
        ReplayCodec codec;
        ReplayMode  mode;
        uint32_t    kbps;
        bool        apple_llrc;
        std::string group_key;
        std::string suffix;
    };

    // Counterbalanced bitrate order (20M -> 65M -> 30M -> 45M) breaks collinearity between
    // cumulative package heating tau_pkg and target bitrate!
    const uint32_t bitrates[4] = {20000, 65000, 30000, 45000};
    std::vector<RunSpec> specs;

    auto append_codec_runs = [&](ReplayCodec codec, const char* cname) {
        for (uint32_t kbps : bitrates) {
            const std::string mtag = std::to_string(kbps / 1000) + "M";
#if defined(__APPLE__)
            specs.push_back({codec, ReplayMode::H1a_VBR_Core,  kbps, false, std::string(cname) + "_H1a_RT",   std::string(cname) + "_H1a_RT_" + mtag});
            specs.push_back({codec, ReplayMode::H1b_LLCBR_Sys, kbps, false, std::string(cname) + "_H1b_RT",   std::string(cname) + "_H1b_RT_" + mtag});
            specs.push_back({codec, ReplayMode::H1b_LLCBR_Sys, kbps, true,  std::string(cname) + "_H1b_LLRC", std::string(cname) + "_H1b_LLRC_" + mtag});
#else
            specs.push_back({codec, ReplayMode::H1a_VBR_Core,  kbps, false, std::string(cname) + "_H1a_VBR",  std::string(cname) + "_H1a_VBR_" + mtag});
            specs.push_back({codec, ReplayMode::H1b_LLCBR_Sys, kbps, false, std::string(cname) + "_H1b_CBR",  std::string(cname) + "_H1b_CBR_" + mtag});
#endif
        }
    };

    append_codec_runs(ReplayCodec::H264, "h264");
    if (include_hevc != 0) {
        append_codec_runs(ReplayCodec::HEVC, "hevc");
    }

    // Short 90-frame (1.5 s) H.264 30M thermal canary run at start & end of suite to detect hidden DVFS throttling
    auto run_thermal_canary_30m = [&](const char* label) -> int64_t {
        if (clip.frames().size() < 45) return -1;
        set_status(std::string("canary:") + label);
        ReplayEncoderConfig ccfg{};
        ccfg.width = clip.width();
        ccfg.height = clip.height();
        ccfg.fps = clip.fps();
        ccfg.bitrate_kbps = 30000;
        ccfg.codec = ReplayCodec::H264;
        ccfg.mode = ReplayMode::H1b_LLCBR_Sys;
        if (h264_hw_component) ccfg.android_component_name = h264_hw_component;

        std::unique_ptr<IHwReplayEncoder> cenc;
#if defined(__APPLE__)
        cenc = create_apple_vt_replay_encoder(ccfg);
#elif defined(__ANDROID__)
        cenc = create_android_mc_replay_encoder(ccfg);
#endif
        if (!cenc) return -1;
        const size_t n_can = std::min<size_t>(clip.frames().size(), 90u);
        std::span<const RawFrameView> can_span(clip.frames().data(), n_can);
        const std::string cbs = std::string(out_dir) + "/_canary_tmp.h264";
        const std::string ccsv = std::string(out_dir) + "/_canary_tmp.csv";
        const ReplaySummary csum = run_paced_hw_replay(*cenc, can_span, ccfg.mode, cbs, ccsv, clip.fps());
        std::remove(cbs.c_str());
        std::remove(ccsv.c_str());
        return csum.median_enc_us;
    };

    const int64_t canary_start_us = run_thermal_canary_30m("cold_start");

    struct GroupPoint {
        double bits;
        double enc_us;
    };
    std::vector<std::string> group_order;
    std::unordered_map<std::string, std::vector<GroupPoint>> group_points;

    std::ostringstream runs_json;
    for (size_t idx = 0; idx < specs.size(); ++idx) {
        std::this_thread::sleep_for(std::chrono::milliseconds(1200));
        const auto& sp = specs[idx];
        set_status("replay[" + std::to_string(idx + 1) + "/" + std::to_string(specs.size()) + "]:" + sp.suffix);

        ReplayEncoderConfig cfg{};
        cfg.width                = clip.width();
        cfg.height               = clip.height();
        cfg.fps                  = clip.fps();
        cfg.bitrate_kbps         = sp.kbps;
        cfg.codec                = sp.codec;
        cfg.mode                 = sp.mode;
        cfg.apple_low_latency_rc = sp.apple_llrc;
        if (sp.codec == ReplayCodec::H264 && h264_hw_component) {
            cfg.android_component_name = h264_hw_component;
        } else if (sp.codec == ReplayCodec::HEVC && hevc_hw_component) {
            cfg.android_component_name = hevc_hw_component;
        }

        std::unique_ptr<IHwReplayEncoder> enc;
#if defined(__APPLE__)
        enc = create_apple_vt_replay_encoder(cfg);
#elif defined(__ANDROID__)
        enc = create_android_mc_replay_encoder(cfg);
#endif
        const std::string ext = (sp.codec == ReplayCodec::HEVC) ? ".hevc" : ".h264";
        const std::string stem = std::string(out_dir) + "/" + tag_prefix + "_" + sp.suffix;
        ReplaySummary sum{};
        if (enc) {
            sum = run_paced_hw_replay(*enc, clip.frames(), sp.mode, stem + ext, stem + ".frames.csv", clip.fps());
        }
        int thermal_state = -1;
#if defined(__APPLE__)
        thermal_state = lv_apple_query_thermal_state();
#endif

        if (sum.ok && sum.median_payload_bits > 0 && sum.median_enc_us > 0) {
            if (group_points.find(sp.group_key) == group_points.end()) {
                group_order.push_back(sp.group_key);
            }
            group_points[sp.group_key].push_back({
                static_cast<double>(sum.median_payload_bits),
                static_cast<double>(sum.median_enc_us)
            });
        }

        runs_json << "    {"
                  << "\"run\":\"" << json_esc(sp.suffix) << "\","
                  << "\"kbps\":" << sp.kbps << ","
                  << "\"ok\":" << (sum.ok ? "true" : "false") << ","
                  << "\"component\":\"" << json_esc(sum.component_name) << "\","
                  << "\"thermal_state\":" << thermal_state << ","
                  << "\"rt_thread\":" << (sum.rt_thread_active ? "true" : "false") << ","
                  << "\"pacing_jitter_ok\":" << (sum.pacing_jitter_ok ? "true" : "false") << ","
                  << "\"p99_jitter_us\":" << sum.p99_pacing_jitter_us << ","
                  << "\"f15_enc_us\":" << sum.frame15_enc_us << ","
                  << "\"f15_gap_us\":" << sum.frame15_actual_gap_us << ","
                  << "\"zero_latch\":" << (sum.zero_frame_latch_pass ? "true" : "false") << ","
                  << "\"median_payload_bits\":" << sum.median_payload_bits << ","
                  << "\"median_enc_us\":" << sum.median_enc_us << ","
                  << "\"p95_enc_us\":" << sum.p95_enc_us << ","
                  << "\"within_run_drift_pct\":" << sum.enc_drift_pct << ","
                  << "\"drops\":" << sum.dropped_frames << ","
                  << "\"bytes\":" << sum.total_bytes << ","
                  << "\"filler_bytes\":" << sum.total_filler_bytes
                  << "}" << ((idx + 1 < specs.size()) ? "," : "") << "\n";
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    const int64_t canary_end_us = run_thermal_canary_30m("hot_end");
    const double canary_drift_pct = (canary_start_us > 0 && canary_end_us > 0)
        ? ((static_cast<double>(canary_end_us - canary_start_us) / static_cast<double>(canary_start_us)) * 100.0)
        : 0.0;

    // Cross-bitrate Theil-Sen estimator over non-IDR pure-payload medians (20, 30, 45, 65 Mbps)
    std::ostringstream ts_json;
    for (size_t gi = 0; gi < group_order.size(); ++gi) {
        const std::string& gkey = group_order[gi];
        const auto& pts = group_points[gkey];
        std::vector<double> slopes;
        for (size_t i = 0; i < pts.size(); ++i) {
            for (size_t j = i + 1; j < pts.size(); ++j) {
                const double dx = pts[j].bits - pts[i].bits;
                if (std::abs(dx) > 1000.0) {
                    slopes.push_back((pts[j].enc_us - pts[i].enc_us) / dx);
                }
            }
        }
        double t_pipe_us = -1.0;
        double cabac_mbps = -1.0;
        if (!slopes.empty()) {
            std::sort(slopes.begin(), slopes.end());
            const size_t mid = slopes.size() / 2;
            const double slope = (slopes.size() & 1u)
                ? slopes[mid]
                : 0.5 * (slopes[mid - 1] + slopes[mid]);
            std::vector<double> intercepts;
            for (const auto& pt : pts) {
                intercepts.push_back(pt.enc_us - slope * pt.bits);
            }
            std::sort(intercepts.begin(), intercepts.end());
            const size_t imid = intercepts.size() / 2;
            t_pipe_us = (intercepts.size() & 1u)
                ? intercepts[imid]
                : 0.5 * (intercepts[imid - 1] + intercepts[imid]);
            if (slope > 1e-6) {
                cabac_mbps = 1.0 / slope; // bits/us == Mbit/s
            }
        }
        ts_json << "    {"
                << "\"group\":\"" << json_esc(gkey) << "\","
                << "\"points\":" << pts.size() << ","
                << "\"theil_sen_t_pipe_us\":" << t_pipe_us << ","
                << "\"theil_sen_cabac_mbps\":" << cabac_mbps
                << "}" << ((gi + 1 < group_order.size()) ? "," : "") << "\n";
    }

    std::ostringstream json;
    json << "{\n"
         << "  \"ok\": true,\n"
         << "  \"y4m_path\": \"" << json_esc(y4m_path) << "\",\n"
         << "  \"width\": " << clip.width() << ",\n"
         << "  \"height\": " << clip.height() << ",\n"
         << "  \"fps\": " << clip.fps() << ",\n"
         << "  \"clip_frames\": " << clip.frames().size() << ",\n"
         << "  \"canary_30m_start_us\": " << canary_start_us << ",\n"
         << "  \"canary_30m_end_us\": " << canary_end_us << ",\n"
         << "  \"canary_thermal_drift_pct\": " << canary_drift_pct << ",\n"
         << "  \"chip_theil_sen\": [\n" << ts_json.str() << "  ],\n"
         << "  \"runs\": [\n" << runs_json.str() << "  ]\n}\n";
    const std::string summary_str = json.str();

    const std::string sum_path = std::string(out_dir) + "/" + tag_prefix + "_replay_summary.json";
    if (FILE* fp = std::fopen(sum_path.c_str(), "w")) {
        std::fwrite(summary_str.data(), 1, summary_str.size(), fp);
        std::fclose(fp);
    }

    set_status("done:" + sum_path);
    return dup_cstr(summary_str);
}

} // extern "C"
