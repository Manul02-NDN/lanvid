#include "codec/slice_codec.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

#include "codec/dct.hpp"
#include "codec/entropy.hpp"
#include "common/bitio.hpp"
#include "common/cpu_features.hpp"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define LV_SLICE_HAS_SSE2 1
#endif
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#define LV_SLICE_HAS_NEON 1
#endif

namespace lv {

#if defined(LV_HAVE_AVX2_TU)
void temporal_blend_row_avx2(uint8_t* cur, uint8_t* prev, int count, uint8_t motion_thresh);
#endif

namespace {

struct NarrowToFullLuts {
    std::array<uint8_t, 256> y{};
    std::array<uint8_t, 256> c{};
    NarrowToFullLuts() {
        for (int i = 0; i < 256; ++i) {
            const int yf = int(std::lround(double(i - 16) * (255.0 / 219.0)));
            y[size_t(i)] = uint8_t(std::clamp(yf, 0, 255));
            const int cf = int(std::lround(double(i - 128) * (255.0 / 224.0) + 128.0));
            c[size_t(i)] = uint8_t(std::clamp(cf, 0, 255));
        }
    }
};

const NarrowToFullLuts& narrow_to_full_luts() {
    static const NarrowToFullLuts s_luts;
    return s_luts;
}

void temporal_blend_row_simd(uint8_t* cur, uint8_t* prev, int count, uint8_t motion_thresh) {
#if defined(LV_HAVE_AVX2_TU)
    if (simd_use_avx2()) {
        temporal_blend_row_avx2(cur, prev, count, motion_thresh);
        return;
    }
#endif
    int x = 0;
#if defined(LV_SLICE_HAS_SSE2)
    const __m128i v_thresh = _mm_set1_epi8(static_cast<char>(motion_thresh));
    const __m128i v_zero = _mm_setzero_si128();
    for (; x + 16 <= count; x += 16) {
        const __m128i vc = _mm_loadu_si128(reinterpret_cast<const __m128i*>(cur + x));
        const __m128i vp = _mm_loadu_si128(reinterpret_cast<const __m128i*>(prev + x));
        const __m128i diff = _mm_sub_epi8(_mm_max_epu8(vc, vp), _mm_min_epu8(vc, vp));
        const __m128i is_static = _mm_cmpeq_epi8(_mm_subs_epu8(diff, v_thresh), v_zero);
        const __m128i avg1 = _mm_avg_epu8(vp, vc);
        const __m128i avg2 = _mm_avg_epu8(vp, avg1);
        const __m128i out = _mm_or_si128(_mm_and_si128(is_static, avg2), _mm_andnot_si128(is_static, vc));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(cur + x), out);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(prev + x), out);
    }
#elif defined(LV_SLICE_HAS_NEON)
    const uint8x16_t v_thresh = vdupq_n_u8(motion_thresh);
    for (; x + 16 <= count; x += 16) {
        const uint8x16_t vc = vld1q_u8(cur + x);
        const uint8x16_t vp = vld1q_u8(prev + x);
        const uint8x16_t diff = vabdq_u8(vc, vp);
        const uint8x16_t is_static = vcleq_u8(diff, v_thresh);
        const uint8x16_t avg1 = vrhaddq_u8(vp, vc);
        const uint8x16_t avg2 = vrhaddq_u8(vp, avg1);
        const uint8x16_t out = vbslq_u8(is_static, avg2, vc);
        vst1q_u8(cur + x, out);
        vst1q_u8(prev + x, out);
    }
#endif
    for (; x < count; ++x) {
        const int c = cur[x];
        const int p = prev[x];
        const int d = c > p ? (c - p) : (p - c);
        const uint8_t out = (d <= int(motion_thresh)) ? uint8_t((3 * p + c + 2) >> 2) : uint8_t(c);
        cur[x] = out;
        prev[x] = out;
    }
}

void apply_low_light_prefilter_slice(const Planes& pl, int rows_p, int padded_w, ChromaFormat cf,
                                     SliceScratch& s, const TemporalRefSliceView* tref) {
    const int sxs = chroma_shift_x(cf);
    const int sys = chroma_shift_y(cf);
    const int cw = padded_w >> sxs;
    const int ch = rows_p >> sys;

    // 1. Causal temporal blend on Luma (0-frame buffering latency, AVX2/SSE2/NEON).
    if (tref && tref->prev_y) {
        constexpr uint8_t kLumaMotionThresh = 14u;
        if (!tref->valid) {
            for (int r = 0; r < rows_p; ++r) {
                std::memcpy(tref->prev_y + size_t(r) * size_t(tref->y_stride),
                            pl.y + size_t(r) * size_t(pl.y_stride), size_t(padded_w));
            }
        } else {
            for (int r = 0; r < rows_p; ++r) {
                temporal_blend_row_simd(pl.y + size_t(r) * size_t(pl.y_stride),
                                        tref->prev_y + size_t(r) * size_t(tref->y_stride),
                                        padded_w, kLumaMotionThresh);
            }
        }
    }

    // 2. Fast luma-guided 5-tap cross chroma bilateral filter BEFORE updating causal chroma ref
    // (no integer division in inner loop: uses exact Q15 reciprocal LUT for weights 1..5).
    if (cw >= 3 && ch >= 2) {
        static constexpr int kRecipQ15[6] = {0, 32768, 16384, 10923, 8192, 6554};
        const size_t cbytes = size_t(pl.c_stride) * size_t(ch);
        if (s.tmp_cb.size() < cbytes) s.tmp_cb.resize(cbytes);
        if (s.tmp_cr.size() < cbytes) s.tmp_cr.resize(cbytes);
        std::memcpy(s.tmp_cb.data(), pl.cb, cbytes);
        std::memcpy(s.tmp_cr.data(), pl.cr, cbytes);

        constexpr int kLumaGuideThresh = 18;
        constexpr int kChromaGuideThresh = 24;
        for (int cy = 0; cy < ch; ++cy) {
            const int cym = cy > 0 ? (cy - 1) : 0;
            const int cyp = (cy + 1 < ch) ? (cy + 1) : (ch - 1);
            const uint8_t* y_mid = pl.y + size_t(cy << sys) * size_t(pl.y_stride);
            const uint8_t* y_top = pl.y + size_t(cym << sys) * size_t(pl.y_stride);
            const uint8_t* y_bot = pl.y + size_t(cyp << sys) * size_t(pl.y_stride);

            const uint8_t* cb0 = s.tmp_cb.data() + size_t(cym) * size_t(pl.c_stride);
            const uint8_t* cb1 = s.tmp_cb.data() + size_t(cy) * size_t(pl.c_stride);
            const uint8_t* cb2 = s.tmp_cb.data() + size_t(cyp) * size_t(pl.c_stride);

            const uint8_t* cr0 = s.tmp_cr.data() + size_t(cym) * size_t(pl.c_stride);
            const uint8_t* cr1 = s.tmp_cr.data() + size_t(cy) * size_t(pl.c_stride);
            const uint8_t* cr2 = s.tmp_cr.data() + size_t(cyp) * size_t(pl.c_stride);

            uint8_t* dst_cb = pl.cb + size_t(cy) * size_t(pl.c_stride);
            uint8_t* dst_cr = pl.cr + size_t(cy) * size_t(pl.c_stride);

            for (int cx = 1; cx + 1 < cw; ++cx) {
                const int lx = cx << sxs;
                const int yc = y_mid[lx];
                const int cbc = cb1[cx];
                const int crc = cr1[cx];

                int sum_cb = cbc, sum_cr = crc;
                int w_cb = 1, w_cr = 1;

                auto accum = [&](int yn, int cbn, int crn) {
                    if (std::abs(yn - yc) <= kLumaGuideThresh) {
                        if (std::abs(cbn - cbc) <= kChromaGuideThresh) { sum_cb += cbn; ++w_cb; }
                        if (std::abs(crn - crc) <= kChromaGuideThresh) { sum_cr += crn; ++w_cr; }
                    }
                };

                accum(y_top[lx], cb0[cx], cr0[cx]);
                accum(y_mid[(cx - 1) << sxs], cb1[cx - 1], cr1[cx - 1]);
                accum(y_mid[(cx + 1) << sxs], cb1[cx + 1], cr1[cx + 1]);
                accum(y_bot[lx], cb2[cx], cr2[cx]);

                dst_cb[cx] = uint8_t((sum_cb * kRecipQ15[w_cb] + 16384) >> 15);
                dst_cr[cx] = uint8_t((sum_cr * kRecipQ15[w_cr] + 16384) >> 15);
            }
        }
    }

    // 3. Causal temporal blend on spatially-cleaned Chroma (AVX2/SSE2/NEON).
    if (tref && tref->prev_cb && tref->prev_cr) {
        constexpr uint8_t kChromaMotionThresh = 14u;
        if (!tref->valid) {
            for (int r = 0; r < ch; ++r) {
                std::memcpy(tref->prev_cb + size_t(r) * size_t(tref->c_stride),
                            pl.cb + size_t(r) * size_t(pl.c_stride), size_t(cw));
                std::memcpy(tref->prev_cr + size_t(r) * size_t(tref->c_stride),
                            pl.cr + size_t(r) * size_t(pl.c_stride), size_t(cw));
            }
        } else {
            for (int r = 0; r < ch; ++r) {
                temporal_blend_row_simd(pl.cb + size_t(r) * size_t(pl.c_stride),
                                        tref->prev_cb + size_t(r) * size_t(tref->c_stride),
                                        cw, kChromaMotionThresh);
                temporal_blend_row_simd(pl.cr + size_t(r) * size_t(pl.c_stride),
                                        tref->prev_cr + size_t(r) * size_t(tref->c_stride),
                                        cw, kChromaMotionThresh);
            }
        }
    }
}

void deblock_plane_8x8(uint8_t* plane, int w, int h, int stride, int thresh, int tc) {
    if (w < 16 || h < 8 || thresh <= 0 || tc <= 0) return;
    const int flat_th = std::max(2, thresh >> 1);
    // Vertical 8x8 block boundaries (x = 8, 16, ...)
    for (int y = 0; y < h; ++y) {
        uint8_t* row = plane + size_t(y) * size_t(stride);
        for (int x = 8; x + 2 <= w; x += 8) {
            const int p1 = row[x - 2];
            const int p0 = row[x - 1];
            const int q0 = row[x];
            const int q1 = row[x + 1];
            const int diff = std::abs(q0 - p0);
            if (diff > 0 && diff < thresh && std::abs(p1 - p0) < flat_th && std::abs(q1 - q0) < flat_th) {
                int delta = (3 * (q0 - p0) + (p1 - q1) + 4) >> 3;
                delta = std::clamp(delta, -tc, tc);
                row[x - 1] = uint8_t(std::clamp(p0 + delta, 0, 255));
                row[x]     = uint8_t(std::clamp(q0 - delta, 0, 255));
            }
        }
    }
    // Horizontal 8x8 block boundaries (y = 8, 16, ...)
    for (int y = 8; y + 2 <= h; y += 8) {
        uint8_t* r_p1 = plane + size_t(y - 2) * size_t(stride);
        uint8_t* r_p0 = plane + size_t(y - 1) * size_t(stride);
        uint8_t* r_q0 = plane + size_t(y) * size_t(stride);
        uint8_t* r_q1 = plane + size_t(y + 1) * size_t(stride);
        for (int x = 0; x < w; ++x) {
            const int p1 = r_p1[x];
            const int p0 = r_p0[x];
            const int q0 = r_q0[x];
            const int q1 = r_q1[x];
            const int diff = std::abs(q0 - p0);
            if (diff > 0 && diff < thresh && std::abs(p1 - p0) < flat_th && std::abs(q1 - q0) < flat_th) {
                int delta = (3 * (q0 - p0) + (p1 - q1) + 4) >> 3;
                delta = std::clamp(delta, -tc, tc);
                r_p0[x] = uint8_t(std::clamp(p0 + delta, 0, 255));
                r_q0[x] = uint8_t(std::clamp(q0 - delta, 0, 255));
            }
        }
    }
}

void apply_decode_deblock_and_shadow_clean(const Planes& pl, int rows, int img_w, ChromaFormat cf,
                                           int quality) {
    const int thresh = std::clamp((105 - quality) / 3, 4, 18);
    const int tc = std::max(1, thresh / 4);
    deblock_plane_8x8(pl.y, img_w, rows, pl.y_stride, thresh, tc);
    const int cw = img_w >> chroma_shift_x(cf);
    const int ch = rows >> chroma_shift_y(cf);
    deblock_plane_8x8(pl.cb, cw, ch, pl.c_stride, std::max(3, thresh - 2), tc);
    deblock_plane_8x8(pl.cr, cw, ch, pl.c_stride, std::max(3, thresh - 2), tc);

    // Gentle shadow micro-speckle filter on dark luma pixels (Y < 42)
    for (int y = 1; y + 1 < rows; ++y) {
        const uint8_t* top = pl.y + size_t(y - 1) * size_t(pl.y_stride);
        uint8_t* mid = pl.y + size_t(y) * size_t(pl.y_stride);
        const uint8_t* bot = pl.y + size_t(y + 1) * size_t(pl.y_stride);
        for (int x = 1; x + 1 < img_w; ++x) {
            const int c = mid[x];
            if (c >= 42) continue;
            const int n = top[x], s = bot[x], w = mid[x - 1], e = mid[x + 1];
            const int lo = std::min(std::min(n, s), std::min(w, e));
            const int hi = std::max(std::max(n, s), std::max(w, e));
            if (c < lo && (lo - c) <= 6) {
                mid[x] = uint8_t((c + lo) >> 1);
            } else if (c > hi && (c - hi) <= 6) {
                mid[x] = uint8_t((c + hi) >> 1);
            }
        }
    }
}

size_t encode_planes_slice(const Planes& pl, int y0, int rows, int rows_p, const CodecParams& p,
                           const Geometry& g, const QuantTables& qt, uint8_t* out, size_t cap) {
    const int ys = pl.y_stride;
    const int cs = pl.c_stride;
    const DctKernels& k = dct_kernels_best();
    const StdHuffman& H = std_huffman();
    BitWriter bw(out + kSliceHeaderSize, cap - kSliceHeaderSize);
    alignas(32) int16_t zz0[64];
    alignas(32) int16_t zz1[64];
    uint64_t m0 = 0, m1 = 0;
    int pred[3] = {0, 0, 0};  // DC predictors reset per slice -> slice independence

    const int mcus_y = rows_p / g.mcu_h;
    if (p.chroma == ChromaFormat::k420) {
        // Dual-block SIMD fast path: 3 x2 DCT calls per 16x16 MCU (Y0+Y1, Y2+Y3, Cb+Cr).
        for (int my = 0; my < mcus_y; ++my) {
            const uint8_t* yrow0 = pl.y + size_t(my) * 16 * ys;
            const uint8_t* yrow1 = yrow0 + size_t(8) * ys;
            const uint8_t* cbrow = pl.cb + size_t(my) * 8 * cs;
            const uint8_t* crrow = pl.cr + size_t(my) * 8 * cs;
            for (int mx = 0; mx < g.mcus_x; ++mx) {
                const int xo = mx * 16;
                k.fdct_quant_zz_x2(yrow0 + xo, yrow0 + xo + 8, ys, qt, 0, zz0, zz1, m0, m1);
                encode_block_zz(bw, zz0, m0, pred[0], H.enc_dc[0], H.enc_ac[0]);
                encode_block_zz(bw, zz1, m1, pred[0], H.enc_dc[0], H.enc_ac[0]);

                k.fdct_quant_zz_x2(yrow1 + xo, yrow1 + xo + 8, ys, qt, 0, zz0, zz1, m0, m1);
                encode_block_zz(bw, zz0, m0, pred[0], H.enc_dc[0], H.enc_ac[0]);
                encode_block_zz(bw, zz1, m1, pred[0], H.enc_dc[0], H.enc_ac[0]);

                k.fdct_quant_zz_x2(cbrow + mx * 8, crrow + mx * 8, cs, qt, 1, zz0, zz1, m0, m1);
                encode_block_zz(bw, zz0, m0, pred[1], H.enc_dc[1], H.enc_ac[1]);
                encode_block_zz(bw, zz1, m1, pred[2], H.enc_dc[1], H.enc_ac[1]);
            }
        }
    } else {
        for (int my = 0; my < mcus_y; ++my) {
            const uint8_t* yrow = pl.y + size_t(my) * g.mcu_h * ys;
            const uint8_t* cbrow = pl.cb + size_t(my) * 8 * cs;
            const uint8_t* crrow = pl.cr + size_t(my) * 8 * cs;
            for (int mx = 0; mx < g.mcus_x; ++mx) {
                for (int by = 0; by < g.vy; ++by) {
                    if (g.hy == 2) {
                        const uint8_t* p0 = yrow + size_t(by) * 8 * ys + mx * g.mcu_w;
                        k.fdct_quant_zz_x2(p0, p0 + 8, ys, qt, 0, zz0, zz1, m0, m1);
                        encode_block_zz(bw, zz0, m0, pred[0], H.enc_dc[0], H.enc_ac[0]);
                        encode_block_zz(bw, zz1, m1, pred[0], H.enc_dc[0], H.enc_ac[0]);
                    } else {
                        m0 = k.fdct_quant_zz(yrow + size_t(by) * 8 * ys + mx * g.mcu_w, ys, qt, 0, zz0);
                        encode_block_zz(bw, zz0, m0, pred[0], H.enc_dc[0], H.enc_ac[0]);
                    }
                }
                k.fdct_quant_zz_x2(cbrow + mx * 8, crrow + mx * 8, cs, qt, 1, zz0, zz1, m0, m1);
                encode_block_zz(bw, zz0, m0, pred[1], H.enc_dc[1], H.enc_ac[1]);
                encode_block_zz(bw, zz1, m1, pred[2], H.enc_dc[1], H.enc_ac[1]);
            }
        }
    }
    bw.flush();

    SliceHeader h;
    h.width = uint16_t(p.width);
    h.height = uint16_t(p.height);
    h.slice_y0 = uint16_t(y0);
    h.slice_h = uint16_t(rows);
    h.chroma = uint8_t(p.chroma);
    h.quality = uint8_t(qt.quality);
    h.color_matrix = uint8_t(p.matrix);
    h.entropy_mode = p.low_light_prefilter
                         ? uint8_t(kSliceFlagShadowProtect | kSliceFlagDeblock)
                         : 0u;
    h.bitstream_bytes = uint32_t(bw.size());
    write_slice_header(out, h);
    return kSliceHeaderSize + bw.size();
}

}  // namespace

const char* to_string(DecodeStatus s) {
    switch (s) {
        case DecodeStatus::kOk: return "ok";
        case DecodeStatus::kBadHeader: return "bad_header";
        case DecodeStatus::kSizeMismatch: return "size_mismatch";
        case DecodeStatus::kTruncated: return "truncated";
        case DecodeStatus::kCorrupt: return "corrupt";
    }
    return "?";
}

size_t encode_slice(const uint8_t* rgba, size_t stride, const CodecParams& p, const Geometry& g,
                    const QuantTables& qt, int slice_id, SliceScratch& s, uint8_t* out, size_t cap,
                    PixelOrder order, const TemporalRefSliceView* tref) {
    const int y0 = slice_id * g.slice_height;
    const int rows = slice_rows(p, g, slice_id);
    const int rows_p = (rows + g.mcu_h - 1) / g.mcu_h * g.mcu_h;
    const int ys = g.padded_w, cs = g.padded_w >> g.sxs;
    s.ensure(size_t(ys) * rows_p, size_t(cs) * (rows_p >> g.sys));
    const Planes pl{s.y.data(), s.cb.data(), s.cr.data(), ys, cs};

    rgba_to_ycbcr(rgba, stride, p.width, p.height, y0, rows_p, g.padded_w, p.chroma, p.matrix, pl, order);
    if (p.low_light_prefilter) {
        apply_low_light_prefilter_slice(pl, rows_p, g.padded_w, p.chroma, s, tref);
    }
    return encode_planes_slice(pl, y0, rows, rows_p, p, g, qt, out, cap);
}

size_t encode_slice_yuv420(const Yuv420View& yuv, const CodecParams& p, const Geometry& g,
                           const QuantTables& qt, int slice_id, SliceScratch& s, uint8_t* out,
                           size_t cap, const TemporalRefSliceView* tref) {
    const int y0 = slice_id * g.slice_height;
    const int rows = slice_rows(p, g, slice_id);
    const int rows_p = (rows + g.mcu_h - 1) / g.mcu_h * g.mcu_h;
    const int ys = g.padded_w;
    const int cs = g.padded_w >> 1;
    const int crows_p = rows_p >> 1;
    s.ensure(size_t(ys) * rows_p, size_t(cs) * crows_p);

    const auto& luts = narrow_to_full_luts();

    // Copy & edge-pad luma strip directly from YUV420 source (zero RGB conversion).
    const int copy_w = std::min(p.width, ys);
    for (int r = 0; r < rows_p; ++r) {
        const int sy = std::min(y0 + r, p.height - 1);
        const uint8_t* src_row = yuv.y + size_t(sy) * size_t(yuv.y_stride);
        uint8_t* dst_row = s.y.data() + size_t(r) * size_t(ys);
        if (p.is_narrow_range) {
            for (int x = 0; x < copy_w; ++x) dst_row[x] = luts.y[src_row[x]];
        } else {
            std::memcpy(dst_row, src_row, size_t(copy_w));
        }
        if (copy_w < ys) std::memset(dst_row + copy_w, dst_row[copy_w - 1], size_t(ys - copy_w));
    }

    // Copy & edge-pad chroma strips (supports planar pixel_stride=1 and semi-planar pixel_stride=2).
    const int src_cw = (p.width + 1) >> 1;
    const int src_ch = (p.height + 1) >> 1;
    const int copy_cw = std::min(src_cw, cs);
    const int cy0 = y0 >> 1;
    const int pstep = std::max(1, yuv.uv_pixel_stride);

    for (int cr = 0; cr < crows_p; ++cr) {
        const int scy = std::min(cy0 + cr, src_ch - 1);
        const uint8_t* su = yuv.u + size_t(scy) * size_t(yuv.u_stride);
        const uint8_t* sv = yuv.v + size_t(scy) * size_t(yuv.v_stride);
        uint8_t* du = s.cb.data() + size_t(cr) * size_t(cs);
        uint8_t* dv = s.cr.data() + size_t(cr) * size_t(cs);
        if (p.is_narrow_range) {
            for (int cx = 0; cx < copy_cw; ++cx) {
                du[cx] = luts.c[su[cx * pstep]];
                dv[cx] = luts.c[sv[cx * pstep]];
            }
        } else if (pstep == 1) {
            std::memcpy(du, su, size_t(copy_cw));
            std::memcpy(dv, sv, size_t(copy_cw));
        } else {
            for (int cx = 0; cx < copy_cw; ++cx) {
                du[cx] = su[cx * pstep];
                dv[cx] = sv[cx * pstep];
            }
        }
        if (copy_cw < cs) {
            std::memset(du + copy_cw, du[copy_cw - 1], size_t(cs - copy_cw));
            std::memset(dv + copy_cw, dv[copy_cw - 1], size_t(cs - copy_cw));
        }
    }

    const Planes pl{s.y.data(), s.cb.data(), s.cr.data(), ys, cs};
    if (p.low_light_prefilter) {
        apply_low_light_prefilter_slice(pl, rows_p, g.padded_w, ChromaFormat::k420, s, tref);
    }
    return encode_planes_slice(pl, y0, rows, rows_p, p, g, qt, out, cap);
}

DecodeStatus decode_slice(const uint8_t* data, size_t size, SliceScratch& s, uint8_t* rgba, size_t stride,
                          int img_w, int img_h, SliceHeader* hdr_out, PixelOrder order) {
    SliceHeader h;
    if (!parse_slice_header(data, size, h)) return DecodeStatus::kBadHeader;
    if (hdr_out) *hdr_out = h;
    if (h.width != img_w || h.height != img_h) return DecodeStatus::kSizeMismatch;
    if (size_t(h.bitstream_bytes) > size - kSliceHeaderSize) return DecodeStatus::kTruncated;

    CodecParams p;
    p.width = h.width;
    p.height = h.height;
    p.chroma = ChromaFormat(h.chroma);
    p.matrix = ColorMatrix(h.color_matrix);
    p.quality = h.quality;
    const int mcu_h = 8 << chroma_shift_y(p.chroma);
    p.slice_height = (h.slice_h + mcu_h - 1) / mcu_h * mcu_h;
    Geometry g;
    if (!compute_geometry(p, g)) return DecodeStatus::kBadHeader;

    const bool want_shadow_q = (h.entropy_mode & kSliceFlagShadowProtect) != 0u;
    if (!s.qt_valid || s.qt.quality != h.quality || s.qt_shadow != want_shadow_q) {
        if (want_shadow_q) build_quant_tables_shadow(h.quality, s.qt);
        else build_quant_tables(h.quality, s.qt);
        s.qt_valid = true;
        s.qt_shadow = want_shadow_q;
    }

    const int rows_p = p.slice_height;
    const int ys = g.padded_w, cs = g.padded_w >> g.sxs;
    s.ensure(size_t(ys) * rows_p, size_t(cs) * (rows_p >> g.sys));
    const Planes pl{s.y.data(), s.cb.data(), s.cr.data(), ys, cs};

    const DctKernels& k = dct_kernels_best();
    const StdHuffman& H = std_huffman();
    BitReader br(data + kSliceHeaderSize, h.bitstream_bytes);
    alignas(32) int16_t c0[64];
    alignas(32) int16_t c1[64];
    int pred[3] = {0, 0, 0};

    const int mcus_y = rows_p / g.mcu_h;
    if (p.chroma == ChromaFormat::k420) {
        for (int my = 0; my < mcus_y; ++my) {
            uint8_t* yrow0 = pl.y + size_t(my) * 16 * ys;
            uint8_t* yrow1 = yrow0 + size_t(8) * ys;
            uint8_t* cbrow = pl.cb + size_t(my) * 8 * cs;
            uint8_t* crrow = pl.cr + size_t(my) * 8 * cs;
            for (int mx = 0; mx < g.mcus_x; ++mx) {
                const int xo = mx * 16;

                std::memset(c0, 0, sizeof(c0));
                std::memset(c1, 0, sizeof(c1));
                if (!decode_block(br, c0, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                if (!decode_block(br, c1, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                k.dequant_idct_x2(c0, c1, s.qt, 0, yrow0 + xo, yrow0 + xo + 8, ys);

                std::memset(c0, 0, sizeof(c0));
                std::memset(c1, 0, sizeof(c1));
                if (!decode_block(br, c0, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                if (!decode_block(br, c1, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                k.dequant_idct_x2(c0, c1, s.qt, 0, yrow1 + xo, yrow1 + xo + 8, ys);

                std::memset(c0, 0, sizeof(c0));
                std::memset(c1, 0, sizeof(c1));
                if (!decode_block(br, c0, pred[1], H.dec_dc[1], H.dec_ac[1])) return DecodeStatus::kCorrupt;
                if (!decode_block(br, c1, pred[2], H.dec_dc[1], H.dec_ac[1])) return DecodeStatus::kCorrupt;
                k.dequant_idct_x2(c0, c1, s.qt, 1, cbrow + mx * 8, crrow + mx * 8, cs);
            }
            if (br.overrun()) return DecodeStatus::kCorrupt;
        }
    } else {
        for (int my = 0; my < mcus_y; ++my) {
            uint8_t* yrow = pl.y + size_t(my) * g.mcu_h * ys;
            uint8_t* cbrow = pl.cb + size_t(my) * 8 * cs;
            uint8_t* crrow = pl.cr + size_t(my) * 8 * cs;
            for (int mx = 0; mx < g.mcus_x; ++mx) {
                for (int by = 0; by < g.vy; ++by) {
                    if (g.hy == 2) {
                        uint8_t* p0 = yrow + size_t(by) * 8 * ys + mx * g.mcu_w;
                        std::memset(c0, 0, sizeof(c0));
                        std::memset(c1, 0, sizeof(c1));
                        if (!decode_block(br, c0, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                        if (!decode_block(br, c1, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                        k.dequant_idct_x2(c0, c1, s.qt, 0, p0, p0 + 8, ys);
                    } else {
                        std::memset(c0, 0, sizeof(c0));
                        if (!decode_block(br, c0, pred[0], H.dec_dc[0], H.dec_ac[0])) return DecodeStatus::kCorrupt;
                        k.dequant_idct(c0, s.qt, 0, yrow + size_t(by) * 8 * ys + mx * g.mcu_w, ys);
                    }
                }
                std::memset(c0, 0, sizeof(c0));
                std::memset(c1, 0, sizeof(c1));
                if (!decode_block(br, c0, pred[1], H.dec_dc[1], H.dec_ac[1])) return DecodeStatus::kCorrupt;
                if (!decode_block(br, c1, pred[2], H.dec_dc[1], H.dec_ac[1])) return DecodeStatus::kCorrupt;
                k.dequant_idct_x2(c0, c1, s.qt, 1, cbrow + mx * 8, crrow + mx * 8, cs);
            }
            if (br.overrun()) return DecodeStatus::kCorrupt;
        }
    }
    if (br.overrun()) return DecodeStatus::kCorrupt;

    if ((h.entropy_mode & kSliceFlagNarrowRange) != 0u) {
        const auto& luts = narrow_to_full_luts();
        for (int r = 0; r < h.slice_h; ++r) {
            uint8_t* yr = pl.y + size_t(r) * size_t(ys);
            for (int x = 0; x < img_w; ++x) yr[x] = luts.y[yr[x]];
        }
        const int cw = img_w >> g.sxs;
        const int ch = (h.slice_h + g.sys) >> g.sys;
        for (int r = 0; r < ch; ++r) {
            uint8_t* cbr = pl.cb + size_t(r) * size_t(cs);
            uint8_t* crr = pl.cr + size_t(r) * size_t(cs);
            for (int x = 0; x < cw; ++x) {
                cbr[x] = luts.c[cbr[x]];
                crr[x] = luts.c[crr[x]];
            }
        }
    }

    if ((h.entropy_mode & kSliceFlagDeblock) != 0u) {
        apply_decode_deblock_and_shadow_clean(pl, h.slice_h, img_w, p.chroma, h.quality);
    }

    ycbcr_to_rgba(pl, h.slice_h, img_w, p.chroma, p.matrix, rgba + size_t(h.slice_y0) * stride, stride, order);
    return DecodeStatus::kOk;
}

}  // namespace lv
