#ifndef LANVID_ULLC_LAB_C_API_H
#define LANVID_ULLC_LAB_C_API_H

#include <stdint.h>

#include "lanvid_export.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================================
 * ULLC Lab (Gate M1) C ABI — Raw 1080p60 Capture + Paced Hardware Replay Suite
 * Built only when LANVID_ULLC_LAB=ON (mobile lab builds & ullc_lab_tests).
 * ============================================================================ */

/* Free any heap-allocated JSON/status string returned by lv_ullc_lab_* functions. */
LV_API void lv_ullc_lab_free_string(char* str);

#if defined(__APPLE__)
/* Starts a 16 KB page-aligned F_NOCACHE raw 420f capture session on iOS/macOS.
 * Returns allocated max_frames (> 0) on success, or <= 0 on error. */
LV_API int lv_ullc_lab_apple_start_capture(const char* out_dir,
                                           const char* scene_tag,
                                           int width,
                                           int height,
                                           int fps,
                                           int max_frames);

/* Pushes one 420f CMSampleBuffer + per-frame exposure/ISO/focus/intrinsics metadata.
 * Converts PTS from session.synchronizationClock to HostTimeClock (matching CoreMotion).
 * Returns current captured frame count (1..max_frames), 0 if capture is already full/inactive,
 * or < 0 on ring overflow / I/O error. */
LV_API int lv_ullc_lab_apple_push_sample_buffer(const void* cm_sample_buffer,
                                                const void* session_sync_clock,
                                                int64_t exposure_ns,
                                                float iso,
                                                float lens_pos,
                                                float focal_mm,
                                                float fx,
                                                float fy,
                                                float cx,
                                                float cy);

/* Pushes one CoreMotion gyro sample (host_ts_ns in mach_absolute_time nanoseconds, rad/s). */
LV_API void lv_ullc_lab_apple_push_gyro(int64_t host_ts_ns,
                                        double wx,
                                        double wy,
                                        double wz);

/* Finalizes capture: flushes & ftruncates .nv12, converts to Full-Range .y4m, deletes temporary .nv12,
 * and writes .frames.csv, .imu.csv, and .cam.json. Returns JSON summary string (free with lv_ullc_lab_free_string). */
LV_API char* lv_ullc_lab_apple_finish_capture(const char* device_model,
                                              const char* os_version,
                                              int ae_locked,
                                              int ois_enabled,
                                              int64_t fixed_exposure_ns);
#endif /* defined(__APPLE__) */

#if defined(__ANDROID__)
/* Allocates xorshift64*-prefaulted RAM buffer (auto-capped to 360 frames = 6.0s on <= 8 GB RAM)
 * and starts ASensorManager GYROSCOPE_UNCALIBRATED at requested_gyro_hz (e.g. 500 Hz).
 * Returns actual max_frames (> 0) on success, or <= 0 on error. */
LV_API int lv_ullc_lab_android_start_capture(int width,
                                             int height,
                                             int max_frames,
                                             int requested_gyro_hz);

/* Pushes one Camera2 YUV_420_888 frame + TotalCaptureResult metadata.
 * Returns current captured frame count (1..max_frames), or 0 when full/inactive. */
LV_API int lv_ullc_lab_android_push_yuv420(const uint8_t* y_ptr,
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
                                           float cy);

/* Pushes one Android STATISTICS_OIS_SAMPLES shift entry (both crop-scaled output pixels & raw active-array shift). */
LV_API void lv_ullc_lab_android_push_ois(int64_t ts_ns,
                                         float x_shift,
                                         float y_shift,
                                         float raw_x_shift,
                                         float raw_y_shift);

/* Stops gyro, dumps Full-Range .y4m + .frames.csv + .imu.csv + .ois.csv + .cam.json into out_dir,
 * and releases the mmap buffer. Returns JSON summary string (free with lv_ullc_lab_free_string). */
LV_API char* lv_ullc_lab_android_finish_capture(const char* out_dir,
                                                const char* scene_tag,
                                                const char* device_model,
                                                const char* os_version,
                                                const char* ts_clock_source,
                                                const char* physical_camera_id,
                                                float crop_scale_s,
                                                int ois_enabled,
                                                int ae_locked,
                                                int64_t fixed_exposure_ns);
#endif /* defined(__ANDROID__) */

/* Runs the full Gate M1 paced hardware replay matrix (20, 30, 45, 65 Mbps x H1a_VBR & H1b_LLCBR;
 * on iOS/macOS runs both StandardRealTime and EnableLowLatencyRateControl) using zero-dirty-RAM
 * read-only mmap of y4m_path. Writes .h264/.hevc, .frames.csv, and <tag_prefix>_replay_summary.json
 * into out_dir, and returns the JSON summary string (free with lv_ullc_lab_free_string). */
LV_API char* lv_ullc_lab_run_replay_suite(const char* y4m_path,
                                          const char* out_dir,
                                          const char* tag_prefix,
                                          const char* h264_hw_component,
                                          const char* hevc_hw_component,
                                          int include_hevc);

/* Queries live progress string during lv_ullc_lab_run_replay_suite (caller frees returned string). */
LV_API char* lv_ullc_lab_get_status(void);

#ifdef __cplusplus
}
#endif

#endif /* LANVID_ULLC_LAB_C_API_H */
