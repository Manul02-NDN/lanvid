#if !defined(_WIN32) && !defined(__APPLE__) && !defined(__ANDROID__)

#include <cstring>
#include <fcntl.h>
#include <linux/videodev2.h>
#include <memory>
#include <string>
#include <sys/ioctl.h>
#include <unistd.h>
#include <vector>

#include "codec/video_codec_common.hpp"

namespace lv {

namespace {

struct V4l2M2mProbeResult {
    bool has_h264_enc = false;
    bool has_h264_dec = false;
    bool has_hevc_enc = false;
    bool has_hevc_dec = false;
    std::string h264_enc_dev;
    std::string h264_dec_dev;
    std::string hevc_enc_dev;
    std::string hevc_dec_dev;
};

bool v4l2_queue_supports_fourcc(int fd, uint32_t buf_type, uint32_t fourcc) {
    for (uint32_t idx = 0; idx < 64; ++idx) {
        v4l2_fmtdesc desc{};
        desc.index = idx;
        desc.type = buf_type;
        if (ioctl(fd, VIDIOC_ENUM_FMT, &desc) != 0) break;
        if (desc.pixelformat == fourcc) return true;
    }
    return false;
}

V4l2M2mProbeResult probe_v4l2_m2m() {
    V4l2M2mProbeResult res{};
    constexpr uint32_t kM2mMask =
        V4L2_CAP_VIDEO_M2M | V4L2_CAP_VIDEO_M2M_MPLANE;

    for (int i = 0; i < 64; ++i) {
        const std::string path = "/dev/video" + std::to_string(i);
        const int fd = open(path.c_str(), O_RDWR | O_NONBLOCK);
        if (fd < 0) continue;

        v4l2_capability cap{};
        if (ioctl(fd, VIDIOC_QUERYCAP, &cap) == 0) {
            const uint32_t caps =
                (cap.capabilities & V4L2_CAP_DEVICE_CAPS) ? cap.device_caps : cap.capabilities;
            if ((caps & kM2mMask) != 0u) {
                const bool mplane = (caps & V4L2_CAP_VIDEO_M2M_MPLANE) != 0u;
                const uint32_t out_type =
                    mplane ? V4L2_BUF_TYPE_VIDEO_OUTPUT_MPLANE : V4L2_BUF_TYPE_VIDEO_OUTPUT;
                const uint32_t cap_type =
                    mplane ? V4L2_BUF_TYPE_VIDEO_CAPTURE_MPLANE : V4L2_BUF_TYPE_VIDEO_CAPTURE;

                const std::string label =
                    std::string("V4L2 M2M (") + reinterpret_cast<const char*>(cap.driver) + " " + path + ")";

                if (!res.has_h264_enc && v4l2_queue_supports_fourcc(fd, cap_type, V4L2_PIX_FMT_H264)) {
                    res.has_h264_enc = true;
                    res.h264_enc_dev = label;
                }
                if (!res.has_h264_dec && v4l2_queue_supports_fourcc(fd, out_type, V4L2_PIX_FMT_H264)) {
                    res.has_h264_dec = true;
                    res.h264_dec_dev = label;
                }
#ifdef V4L2_PIX_FMT_HEVC
                if (!res.has_hevc_enc && v4l2_queue_supports_fourcc(fd, cap_type, V4L2_PIX_FMT_HEVC)) {
                    res.has_hevc_enc = true;
                    res.hevc_enc_dev = label;
                }
                if (!res.has_hevc_dec && v4l2_queue_supports_fourcc(fd, out_type, V4L2_PIX_FMT_HEVC)) {
                    res.has_hevc_dec = true;
                    res.hevc_dec_dev = label;
                }
#endif
            }
        }
        close(fd);
    }
    return res;
}

}  // namespace

std::unique_ptr<IVideoEncoder> create_platform_video_encoder(VideoCodecId, const VideoEncoderConfig&) {
    // Sovereign LanVid DCT / ULLC codec is always available on Linux without third-party FFmpeg.
    return nullptr;
}

std::unique_ptr<IVideoDecoder> create_platform_video_decoder(VideoCodecId, PixelOrder) {
    return nullptr;
}

void query_platform_codecs(std::vector<CodecCapability>& out) {
    const V4l2M2mProbeResult v4l2 = probe_v4l2_m2m();

    CodecCapability h264;
    h264.codec = VideoCodecId::kH264;
    h264.name = "H264";
    h264.encoder_available = false;
    h264.encoder_hardware = v4l2.has_h264_enc;
    h264.encoder_backend =
        v4l2.has_h264_enc ? (v4l2.h264_enc_dev + " [probe ready, sovereign DCT active]")
                          : "Sovereign LanVid DCT fallback (no V4L2 M2M H.264 node)";
    h264.decoder_available = false;
    h264.decoder_hardware = v4l2.has_h264_dec;
    h264.decoder_backend =
        v4l2.has_h264_dec ? (v4l2.h264_dec_dev + " [probe ready, sovereign DCT active]")
                          : "Sovereign LanVid DCT fallback (no V4L2 M2M H.264 node)";
    out.push_back(std::move(h264));

    CodecCapability h265;
    h265.codec = VideoCodecId::kH265;
    h265.name = "H265";
    h265.encoder_available = false;
    h265.encoder_hardware = v4l2.has_hevc_enc;
    h265.encoder_backend =
        v4l2.has_hevc_enc ? (v4l2.hevc_enc_dev + " [probe ready, sovereign DCT active]")
                          : "Sovereign LanVid DCT fallback (no V4L2 M2M HEVC node)";
    h265.decoder_available = false;
    h265.decoder_hardware = v4l2.has_hevc_dec;
    h265.decoder_backend =
        v4l2.has_hevc_dec ? (v4l2.hevc_dec_dev + " [probe ready, sovereign DCT active]")
                          : "Sovereign LanVid DCT fallback (no V4L2 M2M HEVC node)";
    out.push_back(std::move(h265));
}

}  // namespace lv

#endif
