// SSE4.1 / SSSE3 128-bit (__m128i) fixed-point color space conversion kernels:
//  - RGBA8/BGRA8 <-> planar YCbCr 4:2:0 (BT.601 / BT.709 Full)
//  - NV12 <-> BGRA8/RGBA8 (BT.709 Studio)
//  - NV12 <-> I420 (deinterleave / interleave UV)
//  - YUY2 -> NV12 / I420 (vertical 2-row chroma average)
//
// Pure 128-bit XMM instructions (zero VEX/YMM). Compiled WITHOUT /arch:AVX2 on MSVC and with
// -msse4.1 on GCC/Clang; entered only after runtime CPUID check (SSE4.1 + SSSE3).

#include <smmintrin.h>

#include <algorithm>
#include <cstring>

#include "codec/color.hpp"
#include "common/platform.hpp"

namespace lv {

namespace {

constexpr int fix16(double x) { return int(x * 65536.0 + (x < 0 ? -0.5 : 0.5)); }
constexpr int16_t q15_half(double x) { return int16_t(x * 0.5 * 32768.0 + (x < 0 ? -0.5 : 0.5)); }

struct Sse41Coeffs {
    uint16_t yr, yg, yb;
    int br, bg, bb;
    int rr, rg, rb;
    int16_t r_cr_h, g_cb_h, g_cr_h, b_cb_h;
};

constexpr Sse41Coeffs kBT601{19595, 38470, 7471,
                             fix16(-0.168736), fix16(-0.331264), fix16(0.5),
                             fix16(0.5),       fix16(-0.418688), fix16(-0.081312),
                             q15_half(1.402),  q15_half(-0.344136), q15_half(-0.714136), q15_half(1.772)};

constexpr Sse41Coeffs kBT709{13933, 46871, 4732,
                             fix16(-0.114572), fix16(-0.385428), fix16(0.5),
                             fix16(0.5),       fix16(-0.454153), fix16(-0.045847),
                             q15_half(1.5748), q15_half(-0.187324), q15_half(-0.468124), q15_half(1.8556)};

// Deinterleaves 8 32-bpp pixels (32 bytes) into three 8x uint16_t XMM vectors (R, G, B).
template <bool kBGRA>
LV_FORCE_INLINE void load_8px_rgb16(const uint8_t* p, __m128i& R, __m128i& G, __m128i& B) {
    constexpr int8_t cR = kBGRA ? 2 : 0;
    constexpr int8_t cB = kBGRA ? 0 : 2;
    const __m128i shuf = _mm_setr_epi8(
        cR, cR + 4, cR + 8, cR + 12, 1, 5, 9, 13, cB, cB + 4, cB + 8, cB + 12, -1, -1, -1, -1);

    const __m128i v0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p));
    const __m128i v1 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(p + 16));
    const __m128i s0 = _mm_shuffle_epi8(v0, shuf);
    const __m128i s1 = _mm_shuffle_epi8(v1, shuf);

    const __m128i rg = _mm_unpacklo_epi32(s0, s1);  // [R0..7 | G0..7]
    const __m128i bv = _mm_unpackhi_epi32(s0, s1);  // [B0..7 | 0..0]

    R = _mm_cvtepu8_epi16(rg);
    G = _mm_cvtepu8_epi16(_mm_srli_si128(rg, 8));
    B = _mm_cvtepu8_epi16(bv);
}

// Computes 8 uint8 luma values (in low 64 bits) from 8x uint16 R, G, B.
LV_FORCE_INLINE __m128i rgb16_to_y8(__m128i R, __m128i G, __m128i B, __m128i vyr, __m128i vyg,
                                    __m128i vyb) {
    const __m128i yr = _mm_mulhi_epu16(_mm_slli_epi16(R, 8), vyr);
    const __m128i yg = _mm_mulhi_epu16(_mm_slli_epi16(G, 8), vyg);
    const __m128i yb = _mm_mulhi_epu16(_mm_slli_epi16(B, 8), vyb);
    const __m128i sum = _mm_add_epi16(_mm_add_epi16(yr, yg), _mm_add_epi16(yb, _mm_set1_epi16(129)));
    const __m128i y16 = _mm_srli_epi16(sum, 8);
    return _mm_packus_epi16(y16, y16);
}

template <bool kBGRA>
void rgb32_to_ycbcr420_sse41_impl(const uint8_t* rgba, size_t stride, int img_w, int img_h, int y0,
                                  int rows, int pw, ColorMatrix cm, const Planes& out) {
    const Sse41Coeffs& k = (cm == ColorMatrix::kBT709Full) ? kBT709 : kBT601;
    const __m128i vyr = _mm_set1_epi16(int16_t(k.yr));
    const __m128i vyg = _mm_set1_epi16(int16_t(k.yg));
    const __m128i vyb = _mm_set1_epi16(int16_t(k.yb));
    const __m128i vbr = _mm_set1_epi32(k.br);
    const __m128i vbg = _mm_set1_epi32(k.bg);
    const __m128i vbb = _mm_set1_epi32(k.bb);
    const __m128i vrr = _mm_set1_epi32(k.rr);
    const __m128i vrg = _mm_set1_epi32(k.rg);
    const __m128i vrb = _mm_set1_epi32(k.rb);
    const __m128i voff = _mm_set1_epi32((128 << 18) + (1 << 17));
    const __m128i ones16 = _mm_set1_epi16(1);

    constexpr int cR = kBGRA ? 2 : 0;
    constexpr int cB = kBGRA ? 0 : 2;
    const int xmax = std::min(pw, img_w);
    const int vec_w = xmax & ~7;  // multiple of 8 strictly within img_w
    const int cw = pw >> 1;
    const int ch = rows >> 1;
    auto src_row = [&](int r) { return rgba + size_t(std::min(y0 + r, img_h - 1)) * stride; };

    for (int cy = 0; cy < ch; ++cy) {
        const uint8_t* ra = src_row(cy * 2);
        const uint8_t* rb = src_row(cy * 2 + 1);
        uint8_t* LV_RESTRICT ya = out.y + size_t(cy * 2) * out.y_stride;
        uint8_t* LV_RESTRICT yb = out.y + size_t(cy * 2 + 1) * out.y_stride;
        uint8_t* LV_RESTRICT db = out.cb + size_t(cy) * out.c_stride;
        uint8_t* LV_RESTRICT dr = out.cr + size_t(cy) * out.c_stride;

        int x = 0;
        for (; x < vec_w; x += 8) {
            __m128i R0, G0, B0, R1, G1, B1;
            load_8px_rgb16<kBGRA>(ra + size_t(x) * 4, R0, G0, B0);
            load_8px_rgb16<kBGRA>(rb + size_t(x) * 4, R1, G1, B1);

            _mm_storel_epi64(reinterpret_cast<__m128i*>(ya + x), rgb16_to_y8(R0, G0, B0, vyr, vyg, vyb));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(yb + x), rgb16_to_y8(R1, G1, B1, vyr, vyg, vyb));

            // 2x2 box sum -> 4 int32 lanes in exact order [0..3]
            const __m128i Rsum = _mm_madd_epi16(_mm_add_epi16(R0, R1), ones16);
            const __m128i Gsum = _mm_madd_epi16(_mm_add_epi16(G0, G1), ones16);
            const __m128i Bsum = _mm_madd_epi16(_mm_add_epi16(B0, B1), ones16);

            const __m128i cb32 = _mm_srai_epi32(
                _mm_add_epi32(_mm_add_epi32(_mm_mullo_epi32(vbr, Rsum), _mm_mullo_epi32(vbg, Gsum)),
                              _mm_add_epi32(_mm_mullo_epi32(vbb, Bsum), voff)),
                18);
            const __m128i cr32 = _mm_srai_epi32(
                _mm_add_epi32(_mm_add_epi32(_mm_mullo_epi32(vrr, Rsum), _mm_mullo_epi32(vrg, Gsum)),
                              _mm_add_epi32(_mm_mullo_epi32(vrb, Bsum), voff)),
                18);

            // Pack 4 Cb + 4 Cr -> 8 uint8 [Cb0..3 | Cr0..3]
            const __m128i cbcr16 = _mm_packs_epi32(cb32, cr32);
            const __m128i cbcr8 = _mm_packus_epi16(cbcr16, cbcr16);
            const int cb_u32 = _mm_cvtsi128_si32(cbcr8);
            const int cr_u32 = _mm_extract_epi32(cbcr8, 1);
            std::memcpy(db + (x >> 1), &cb_u32, 4);
            std::memcpy(dr + (x >> 1), &cr_u32, 4);
        }

        for (int tx = x; tx < xmax; ++tx) {
            const uint8_t* pa = ra + tx * 4;
            const uint8_t* pb = rb + tx * 4;
            ya[tx] = clamp_u8((int(k.yr) * pa[cR] + int(k.yg) * pa[1] + int(k.yb) * pa[cB] + 32768) >> 16);
            yb[tx] = clamp_u8((int(k.yr) * pb[cR] + int(k.yg) * pb[1] + int(k.yb) * pb[cB] + 32768) >> 16);
        }
        for (int tx = xmax; tx < pw; ++tx) {
            ya[tx] = ya[xmax - 1];
            yb[tx] = yb[xmax - 1];
        }
        constexpr int kOff = (128 << 18) + (1 << 17);
        for (int cx = x >> 1; cx < cw; ++cx) {
            const int xa = std::min(cx * 2, img_w - 1) * 4;
            const int xb = std::min(cx * 2 + 1, img_w - 1) * 4;
            const int R = ra[xa + cR] + ra[xb + cR] + rb[xa + cR] + rb[xb + cR];
            const int G = ra[xa + 1] + ra[xb + 1] + rb[xa + 1] + rb[xb + 1];
            const int B = ra[xa + cB] + ra[xb + cB] + rb[xa + cB] + rb[xb + cB];
            db[cx] = clamp_u8((k.br * R + k.bg * G + k.bb * B + kOff) >> 18);
            dr[cx] = clamp_u8((k.rr * R + k.rg * G + k.rb * B + kOff) >> 18);
        }
    }
}

template <bool kBGRA>
void ycbcr420_to_rgb32_sse41_impl(const Planes& in, int rows, int img_w, ColorMatrix cm,
                                  uint8_t* dst, size_t stride) {
    const Sse41Coeffs& k = (cm == ColorMatrix::kBT709Full) ? kBT709 : kBT601;
    const __m128i vr_cr = _mm_set1_epi16(k.r_cr_h);
    const __m128i vg_cb = _mm_set1_epi16(k.g_cb_h);
    const __m128i vg_cr = _mm_set1_epi16(k.g_cr_h);
    const __m128i vb_cb = _mm_set1_epi16(k.b_cb_h);
    const __m128i v128 = _mm_set1_epi16(128);
    const __m128i alpha = _mm_set1_epi8(-1);

    const int sr_cr = fix16(cm == ColorMatrix::kBT709Full ? 1.5748 : 1.402);
    const int sg_cb = fix16(cm == ColorMatrix::kBT709Full ? -0.187324 : -0.344136);
    const int sg_cr = fix16(cm == ColorMatrix::kBT709Full ? -0.468124 : -0.714136);
    const int sb_cb = fix16(cm == ColorMatrix::kBT709Full ? 1.8556 : 1.772);
    constexpr int cR = kBGRA ? 2 : 0;
    constexpr int cB = kBGRA ? 0 : 2;

    const int vec_w = img_w & ~7;
    for (int r = 0; r < rows; ++r) {
        const uint8_t* LV_RESTRICT yr = in.y + size_t(r) * in.y_stride;
        const uint8_t* LV_RESTRICT cbr = in.cb + size_t(r >> 1) * in.c_stride;
        const uint8_t* LV_RESTRICT crr = in.cr + size_t(r >> 1) * in.c_stride;
        uint8_t* LV_RESTRICT d = dst + size_t(r) * stride;

        int x = 0;
        for (; x < vec_w; x += 8) {
            const __m128i y8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(yr + x));
            int cb_u32 = 0, cr_u32 = 0;
            std::memcpy(&cb_u32, cbr + (x >> 1), 4);
            std::memcpy(&cr_u32, crr + (x >> 1), 4);
            const __m128i cb4 = _mm_cvtsi32_si128(cb_u32);
            const __m128i cr4 = _mm_cvtsi32_si128(cr_u32);

            const __m128i Y = _mm_cvtepu8_epi16(y8);
            const __m128i cb2 =
                _mm_slli_epi16(_mm_sub_epi16(_mm_cvtepu8_epi16(_mm_unpacklo_epi8(cb4, cb4)), v128), 1);
            const __m128i cr2 =
                _mm_slli_epi16(_mm_sub_epi16(_mm_cvtepu8_epi16(_mm_unpacklo_epi8(cr4, cr4)), v128), 1);

            const __m128i R16 = _mm_add_epi16(Y, _mm_mulhrs_epi16(cr2, vr_cr));
            const __m128i G16 = _mm_add_epi16(
                Y, _mm_add_epi16(_mm_mulhrs_epi16(cb2, vg_cb), _mm_mulhrs_epi16(cr2, vg_cr)));
            const __m128i B16 = _mm_add_epi16(Y, _mm_mulhrs_epi16(cb2, vb_cb));

            const __m128i R8 = _mm_packus_epi16(R16, R16);
            const __m128i G8 = _mm_packus_epi16(G16, G16);
            const __m128i B8 = _mm_packus_epi16(B16, B16);

            const __m128i C0 = kBGRA ? B8 : R8;
            const __m128i C2 = kBGRA ? R8 : B8;
            const __m128i lo01 = _mm_unpacklo_epi8(C0, G8);
            const __m128i lo23 = _mm_unpacklo_epi8(C2, alpha);

            uint8_t* outp = d + size_t(x) * 4;
            _mm_storeu_si128(reinterpret_cast<__m128i*>(outp + 0), _mm_unpacklo_epi16(lo01, lo23));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(outp + 16), _mm_unpackhi_epi16(lo01, lo23));
        }

        for (; x < img_w; ++x) {
            const int Y = yr[x];
            const int cb = cbr[x >> 1] - 128;
            const int cr = crr[x >> 1] - 128;
            d[x * 4 + cR] = clamp_u8(Y + ((sr_cr * cr + 32768) >> 16));
            d[x * 4 + 1] = clamp_u8(Y + ((sg_cb * cb + sg_cr * cr + 32768) >> 16));
            d[x * 4 + cB] = clamp_u8(Y + ((sb_cb * cb + 32768) >> 16));
            d[x * 4 + 3] = 255;
        }
    }
}

template <bool kBGRA>
void nv12_to_packed_rgb_sse41_impl(const uint8_t* src_y, int y_stride, const uint8_t* src_uv,
                                   int uv_stride, int width, int height, uint8_t* dst,
                                   size_t dst_stride) {
    constexpr int cR = kBGRA ? 2 : 0;
    constexpr int cB = kBGRA ? 0 : 2;
    const __m128i v16 = _mm_set1_epi16(16);
    const __m128i v128 = _mm_set1_epi16(128);
    const __m128i ky = _mm_set1_epi16(q15_half(298.0 / 256.0));
    const __m128i kr_e = _mm_set1_epi16(q15_half(459.0 / 256.0));
    const __m128i kg_d = _mm_set1_epi16(q15_half(-55.0 / 256.0));
    const __m128i kg_e = _mm_set1_epi16(q15_half(-136.0 / 256.0));
    const __m128i kb_rem = _mm_set1_epi16(q15_half(29.0 / 256.0));
    const __m128i alpha = _mm_set1_epi8(char(0xFF));
    const __m128i shuf_u = _mm_setr_epi8(0, 0, 2, 2, 4, 4, 6, 6, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i shuf_v = _mm_setr_epi8(1, 1, 3, 3, 5, 5, 7, 7, -1, -1, -1, -1, -1, -1, -1, -1);

    for (int y = 0; y < height; ++y) {
        const uint8_t* LV_RESTRICT yp = src_y + size_t(y) * size_t(y_stride);
        const uint8_t* LV_RESTRICT uvp = src_uv + size_t(y >> 1) * size_t(uv_stride);
        uint8_t* LV_RESTRICT dp = dst + size_t(y) * dst_stride;

        int x = 0;
        for (; x + 8 <= width; x += 8) {
            const __m128i y8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(yp + x));
            const __m128i uv8 = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(uvp + x));
            const __m128i y2 = _mm_slli_epi16(_mm_sub_epi16(_mm_cvtepu8_epi16(y8), v16), 1);
            const __m128i u8 = _mm_shuffle_epi8(uv8, shuf_u);
            const __m128i v8 = _mm_shuffle_epi8(uv8, shuf_v);
            const __m128i d2 = _mm_slli_epi16(_mm_sub_epi16(_mm_cvtepu8_epi16(u8), v128), 1);
            const __m128i e2 = _mm_slli_epi16(_mm_sub_epi16(_mm_cvtepu8_epi16(v8), v128), 1);

            const __m128i cy = _mm_mulhrs_epi16(y2, ky);
            const __m128i R16 = _mm_add_epi16(cy, _mm_mulhrs_epi16(e2, kr_e));
            const __m128i G16 = _mm_add_epi16(
                cy, _mm_add_epi16(_mm_mulhrs_epi16(d2, kg_d), _mm_mulhrs_epi16(e2, kg_e)));
            const __m128i B16 = _mm_add_epi16(
                cy, _mm_add_epi16(d2, _mm_mulhrs_epi16(d2, kb_rem)));

            const __m128i R8 = _mm_packus_epi16(R16, R16);
            const __m128i G8 = _mm_packus_epi16(G16, G16);
            const __m128i B8 = _mm_packus_epi16(B16, B16);

            const __m128i C0 = kBGRA ? B8 : R8;
            const __m128i C2 = kBGRA ? R8 : B8;
            const __m128i lo01 = _mm_unpacklo_epi8(C0, G8);
            const __m128i lo23 = _mm_unpacklo_epi8(C2, alpha);

            uint8_t* outp = dp + size_t(x) * 4;
            _mm_storeu_si128(reinterpret_cast<__m128i*>(outp + 0), _mm_unpacklo_epi16(lo01, lo23));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(outp + 16), _mm_unpackhi_epi16(lo01, lo23));
        }

        for (; x < width; ++x) {
            const int d = int(uvp[x & ~1]) - 128;
            const int e = int(uvp[(x & ~1) + 1]) - 128;
            const int c = 298 * (int(yp[x]) - 16);
            dp[x * 4 + cR] = clamp_u8((c + 459 * e + 128) >> 8);
            dp[x * 4 + 1] = clamp_u8((c - 55 * d - 136 * e + 128) >> 8);
            dp[x * 4 + cB] = clamp_u8((c + 541 * d + 128) >> 8);
            dp[x * 4 + 3] = 255;
        }
    }
}

template <bool kBGRA>
void packed_rgb_to_nv12_sse41_impl(const uint8_t* src, size_t src_stride, int width, int height,
                                   uint8_t* dst_y, int y_stride, uint8_t* dst_uv, int uv_stride) {
    constexpr int cR = kBGRA ? 2 : 0;
    constexpr int cB = kBGRA ? 0 : 2;
    const __m128i v47 = _mm_set1_epi16(47);
    const __m128i v157 = _mm_set1_epi16(157);
    const __m128i v16c = _mm_set1_epi16(16);
    const __m128i v128 = _mm_set1_epi16(128);
    const __m128i v_ones = _mm_set1_epi16(1);
    const __m128i v2_32 = _mm_set1_epi32(2);
    const __m128i c_ur = _mm_set1_epi16(-26);
    const __m128i c_ug = _mm_set1_epi16(-87);
    const __m128i c_ub = _mm_set1_epi16(112);
    const __m128i c_vr = _mm_set1_epi16(112);
    const __m128i c_vg = _mm_set1_epi16(-102);
    const __m128i c_vb = _mm_set1_epi16(-10);

    const int h2 = height & ~1;
    const int w2 = width & ~1;
    for (int y = 0; y < h2; y += 2) {
        const uint8_t* LV_RESTRICT r0 = src + size_t(y) * src_stride;
        const uint8_t* LV_RESTRICT r1 = src + size_t(y + 1) * src_stride;
        uint8_t* LV_RESTRICT y0 = dst_y + size_t(y) * size_t(y_stride);
        uint8_t* LV_RESTRICT y1 = dst_y + size_t(y + 1) * size_t(y_stride);
        uint8_t* LV_RESTRICT uv = dst_uv + size_t(y >> 1) * size_t(uv_stride);

        int x = 0;
        for (; x + 8 <= w2; x += 8) {
            __m128i R0, G0, B0, R1, G1, B1;
            load_8px_rgb16<kBGRA>(r0 + size_t(x) * 4, R0, G0, B0);
            load_8px_rgb16<kBGRA>(r1 + size_t(x) * 4, R1, G1, B1);

            auto calc_y = [&](__m128i R, __m128i G, __m128i B) {
                const __m128i sum = _mm_add_epi16(
                    _mm_add_epi16(_mm_mullo_epi16(R, v47), _mm_mullo_epi16(G, v157)),
                    _mm_add_epi16(_mm_mullo_epi16(B, v16c), v128));
                const __m128i yy = _mm_add_epi16(_mm_srli_epi16(sum, 8), v16c);
                return _mm_packus_epi16(yy, yy);
            };
            _mm_storel_epi64(reinterpret_cast<__m128i*>(y0 + x), calc_y(R0, G0, B0));
            _mm_storel_epi64(reinterpret_cast<__m128i*>(y1 + x), calc_y(R1, G1, B1));

            // 2x2 box average -> 4 int16 lanes in low 64 bits
            auto avg2x2 = [&](__m128i A, __m128i B) {
                const __m128i s = _mm_add_epi16(A, B);
                const __m128i p = _mm_madd_epi16(s, v_ones);
                const __m128i a = _mm_srli_epi32(_mm_add_epi32(p, v2_32), 2);
                return _mm_packs_epi32(a, a);
            };
            const __m128i Ra = avg2x2(R0, R1);
            const __m128i Ga = avg2x2(G0, G1);
            const __m128i Ba = avg2x2(B0, B1);

            const __m128i U16 = _mm_add_epi16(
                _mm_srai_epi16(
                    _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(Ra, c_ur), _mm_mullo_epi16(Ga, c_ug)),
                                  _mm_add_epi16(_mm_mullo_epi16(Ba, c_ub), v128)),
                    8),
                v128);
            const __m128i V16 = _mm_add_epi16(
                _mm_srai_epi16(
                    _mm_add_epi16(_mm_add_epi16(_mm_mullo_epi16(Ra, c_vr), _mm_mullo_epi16(Ga, c_vg)),
                                  _mm_add_epi16(_mm_mullo_epi16(Ba, c_vb), v128)),
                    8),
                v128);

            const __m128i U8 = _mm_packus_epi16(U16, U16);
            const __m128i V8 = _mm_packus_epi16(V16, V16);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(uv + x), _mm_unpacklo_epi8(U8, V8));
        }

        for (; x < w2; x += 2) {
            const uint8_t* p00 = r0 + size_t(x) * 4;
            const uint8_t* p01 = p00 + 4;
            const uint8_t* p10 = r1 + size_t(x) * 4;
            const uint8_t* p11 = p10 + 4;
            const int r00 = p00[cR], g00 = p00[1], b00 = p00[cB];
            const int r01 = p01[cR], g01 = p01[1], b01 = p01[cB];
            const int r10 = p10[cR], g10 = p10[1], b10 = p10[cB];
            const int r11 = p11[cR], g11 = p11[1], b11 = p11[cB];
            y0[x]     = uint8_t(((47 * r00 + 157 * g00 + 16 * b00 + 128) >> 8) + 16);
            y0[x + 1] = uint8_t(((47 * r01 + 157 * g01 + 16 * b01 + 128) >> 8) + 16);
            y1[x]     = uint8_t(((47 * r10 + 157 * g10 + 16 * b10 + 128) >> 8) + 16);
            y1[x + 1] = uint8_t(((47 * r11 + 157 * g11 + 16 * b11 + 128) >> 8) + 16);
            const int ra = (r00 + r01 + r10 + r11 + 2) >> 2;
            const int ga = (g00 + g01 + g10 + g11 + 2) >> 2;
            const int ba = (b00 + b01 + b10 + b11 + 2) >> 2;
            uv[x]     = uint8_t(((-26 * ra - 87 * ga + 112 * ba + 128) >> 8) + 128);
            uv[x + 1] = uint8_t(((112 * ra - 102 * ga - 10 * ba + 128) >> 8) + 128);
        }
    }
}

}  // namespace

void rgba_to_ycbcr420_sse41(const uint8_t* rgba, size_t stride, int img_w, int img_h, int y0,
                            int rows, int pw, ColorMatrix cm, const Planes& out, PixelOrder order) {
    if (order == PixelOrder::kBGRA)
        rgb32_to_ycbcr420_sse41_impl<true>(rgba, stride, img_w, img_h, y0, rows, pw, cm, out);
    else
        rgb32_to_ycbcr420_sse41_impl<false>(rgba, stride, img_w, img_h, y0, rows, pw, cm, out);
}

void ycbcr420_to_rgba_sse41(const Planes& in, int rows, int img_w, ColorMatrix cm, uint8_t* dst,
                            size_t stride, PixelOrder order) {
    if (order == PixelOrder::kBGRA)
        ycbcr420_to_rgb32_sse41_impl<true>(in, rows, img_w, cm, dst, stride);
    else
        ycbcr420_to_rgb32_sse41_impl<false>(in, rows, img_w, cm, dst, stride);
}

void nv12_to_packed_rgb_sse41(const uint8_t* src_y, int y_stride, const uint8_t* src_uv,
                              int uv_stride, int width, int height, PixelOrder order, uint8_t* dst,
                              size_t dst_stride) {
    if (order == PixelOrder::kBGRA)
        nv12_to_packed_rgb_sse41_impl<true>(src_y, y_stride, src_uv, uv_stride, width, height, dst,
                                            dst_stride);
    else
        nv12_to_packed_rgb_sse41_impl<false>(src_y, y_stride, src_uv, uv_stride, width, height, dst,
                                             dst_stride);
}

void packed_rgb_to_nv12_sse41(const uint8_t* src, size_t src_stride, int width, int height,
                              PixelOrder order, uint8_t* dst_y, int y_stride, uint8_t* dst_uv,
                              int uv_stride) {
    if (order == PixelOrder::kBGRA)
        packed_rgb_to_nv12_sse41_impl<true>(src, src_stride, width, height, dst_y, y_stride, dst_uv,
                                            uv_stride);
    else
        packed_rgb_to_nv12_sse41_impl<false>(src, src_stride, width, height, dst_y, y_stride, dst_uv,
                                             uv_stride);
}

void nv12_to_i420_sse41(const uint8_t* src_y, int y_stride, const uint8_t* src_uv, int uv_stride,
                        int width, int height, uint8_t* dst_y, int dy_stride, uint8_t* dst_u,
                        int du_stride, uint8_t* dst_v, int dv_stride) {
    for (int y = 0; y < height; ++y) {
        std::memcpy(dst_y + size_t(y) * size_t(dy_stride), src_y + size_t(y) * size_t(y_stride),
                    size_t(width));
    }
    const int cw = width >> 1;
    const int ch = height >> 1;
    const __m128i shuf_uv =
        _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, 1, 3, 5, 7, 9, 11, 13, 15);
    for (int y = 0; y < ch; ++y) {
        const uint8_t* LV_RESTRICT suv = src_uv + size_t(y) * size_t(uv_stride);
        uint8_t* LV_RESTRICT du = dst_u + size_t(y) * size_t(du_stride);
        uint8_t* LV_RESTRICT dv = dst_v + size_t(y) * size_t(dv_stride);
        int x = 0;
        for (; x + 8 <= cw; x += 8) {
            const __m128i uv = _mm_loadu_si128(reinterpret_cast<const __m128i*>(suv + x * 2));
            const __m128i split = _mm_shuffle_epi8(uv, shuf_uv);
            _mm_storel_epi64(reinterpret_cast<__m128i*>(du + x), split);
            _mm_storeh_pi(reinterpret_cast<__m64*>(dv + x), _mm_castsi128_ps(split));
        }
        for (; x < cw; ++x) {
            du[x] = suv[x * 2 + 0];
            dv[x] = suv[x * 2 + 1];
        }
    }
}

void i420_to_nv12_uv_row_sse41(const uint8_t* su, const uint8_t* sv, uint8_t* duv, int cw) {
    int x = 0;
    for (; x + 16 <= cw; x += 16) {
        const __m128i u = _mm_loadu_si128(reinterpret_cast<const __m128i*>(su + x));
        const __m128i v = _mm_loadu_si128(reinterpret_cast<const __m128i*>(sv + x));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(duv + x * 2 + 0), _mm_unpacklo_epi8(u, v));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(duv + x * 2 + 16), _mm_unpackhi_epi8(u, v));
    }
    for (; x + 8 <= cw; x += 8) {
        const __m128i u = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(su + x));
        const __m128i v = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(sv + x));
        _mm_storeu_si128(reinterpret_cast<__m128i*>(duv + x * 2), _mm_unpacklo_epi8(u, v));
    }
    for (; x < cw; ++x) {
        duv[x * 2 + 0] = su[x];
        duv[x * 2 + 1] = sv[x];
    }
}

void yuy2_to_nv12_sse41(const uint8_t* src_yuy2, int yuy2_stride, int width, int height,
                        uint8_t* dst_y, int y_stride, uint8_t* dst_uv, int uv_stride) {
    const int w2 = width & ~1;
    const int h2 = height & ~1;
    const __m128i shuf_y =
        _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i shuf_uv =
        _mm_setr_epi8(1, 3, 5, 7, 9, 11, 13, 15, -1, -1, -1, -1, -1, -1, -1, -1);

    for (int y = 0; y < h2; y += 2) {
        const uint8_t* LV_RESTRICT s0 = src_yuy2 + size_t(y) * size_t(yuy2_stride);
        const uint8_t* LV_RESTRICT s1 = src_yuy2 + size_t(y + 1) * size_t(yuy2_stride);
        uint8_t* LV_RESTRICT y0 = dst_y + size_t(y) * size_t(y_stride);
        uint8_t* LV_RESTRICT y1 = dst_y + size_t(y + 1) * size_t(y_stride);
        uint8_t* LV_RESTRICT uv = dst_uv + size_t(y >> 1) * size_t(uv_stride);

        int x = 0;
        for (; x + 16 <= w2; x += 16) {
            const __m128i r0a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s0 + x * 2 + 0));
            const __m128i r0b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s0 + x * 2 + 16));
            const __m128i r1a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s1 + x * 2 + 0));
            const __m128i r1b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s1 + x * 2 + 16));

            const __m128i y0_vec = _mm_unpacklo_epi64(_mm_shuffle_epi8(r0a, shuf_y),
                                                      _mm_shuffle_epi8(r0b, shuf_y));
            const __m128i y1_vec = _mm_unpacklo_epi64(_mm_shuffle_epi8(r1a, shuf_y),
                                                      _mm_shuffle_epi8(r1b, shuf_y));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(y0 + x), y0_vec);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(y1 + x), y1_vec);

            const __m128i uv0 = _mm_unpacklo_epi64(_mm_shuffle_epi8(r0a, shuf_uv),
                                                   _mm_shuffle_epi8(r0b, shuf_uv));
            const __m128i uv1 = _mm_unpacklo_epi64(_mm_shuffle_epi8(r1a, shuf_uv),
                                                   _mm_shuffle_epi8(r1b, shuf_uv));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(uv + x), _mm_avg_epu8(uv0, uv1));
        }
        for (; x < w2; x += 2) {
            const uint8_t* p0 = s0 + x * 2;
            const uint8_t* p1 = s1 + x * 2;
            y0[x]     = p0[0];
            y0[x + 1] = p0[2];
            y1[x]     = p1[0];
            y1[x + 1] = p1[2];
            uv[x]     = uint8_t((int(p0[1]) + int(p1[1]) + 1) >> 1);
            uv[x + 1] = uint8_t((int(p0[3]) + int(p1[3]) + 1) >> 1);
        }
    }
}

void yuy2_to_i420_sse41(const uint8_t* src_yuy2, int yuy2_stride, int width, int height,
                        uint8_t* dst_y, int y_stride, uint8_t* dst_u, int u_stride,
                        uint8_t* dst_v, int v_stride) {
    const int w2 = width & ~1;
    const int h2 = height & ~1;
    const __m128i shuf_y =
        _mm_setr_epi8(0, 2, 4, 6, 8, 10, 12, 14, -1, -1, -1, -1, -1, -1, -1, -1);
    const __m128i shuf_uv =
        _mm_setr_epi8(1, 5, 9, 13, 3, 7, 11, 15, -1, -1, -1, -1, -1, -1, -1, -1);

    for (int y = 0; y < h2; y += 2) {
        const uint8_t* LV_RESTRICT s0 = src_yuy2 + size_t(y) * size_t(yuy2_stride);
        const uint8_t* LV_RESTRICT s1 = src_yuy2 + size_t(y + 1) * size_t(yuy2_stride);
        uint8_t* LV_RESTRICT y0 = dst_y + size_t(y) * size_t(y_stride);
        uint8_t* LV_RESTRICT y1 = dst_y + size_t(y + 1) * size_t(y_stride);
        uint8_t* LV_RESTRICT du = dst_u + size_t(y >> 1) * size_t(u_stride);
        uint8_t* LV_RESTRICT dv = dst_v + size_t(y >> 1) * size_t(v_stride);

        int x = 0;
        for (; x + 16 <= w2; x += 16) {
            const __m128i r0a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s0 + x * 2 + 0));
            const __m128i r0b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s0 + x * 2 + 16));
            const __m128i r1a = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s1 + x * 2 + 0));
            const __m128i r1b = _mm_loadu_si128(reinterpret_cast<const __m128i*>(s1 + x * 2 + 16));

            const __m128i y0_vec = _mm_unpacklo_epi64(_mm_shuffle_epi8(r0a, shuf_y),
                                                      _mm_shuffle_epi8(r0b, shuf_y));
            const __m128i y1_vec = _mm_unpacklo_epi64(_mm_shuffle_epi8(r1a, shuf_y),
                                                      _mm_shuffle_epi8(r1b, shuf_y));
            _mm_storeu_si128(reinterpret_cast<__m128i*>(y0 + x), y0_vec);
            _mm_storeu_si128(reinterpret_cast<__m128i*>(y1 + x), y1_vec);

            // [U0..3 | V0..3] and [U4..7 | V4..7]
            const __m128i u0v0a = _mm_shuffle_epi8(r0a, shuf_uv);
            const __m128i u0v0b = _mm_shuffle_epi8(r0b, shuf_uv);
            const __m128i u1v1a = _mm_shuffle_epi8(r1a, shuf_uv);
            const __m128i u1v1b = _mm_shuffle_epi8(r1b, shuf_uv);

            // Interleave 32-bit lanes -> [U0..7 | V0..7]
            const __m128i uv0 = _mm_unpacklo_epi32(u0v0a, u0v0b);
            const __m128i uv1 = _mm_unpacklo_epi32(u1v1a, u1v1b);
            const __m128i avg = _mm_avg_epu8(uv0, uv1);

            _mm_storel_epi64(reinterpret_cast<__m128i*>(du + (x >> 1)), avg);
            _mm_storeh_pi(reinterpret_cast<__m64*>(dv + (x >> 1)), _mm_castsi128_ps(avg));
        }
        for (; x < w2; x += 2) {
            const uint8_t* p0 = s0 + x * 2;
            const uint8_t* p1 = s1 + x * 2;
            y0[x]     = p0[0];
            y0[x + 1] = p0[2];
            y1[x]     = p1[0];
            y1[x + 1] = p1[2];
            du[x >> 1] = uint8_t((int(p0[1]) + int(p1[1]) + 1) >> 1);
            dv[x >> 1] = uint8_t((int(p0[3]) + int(p1[3]) + 1) >> 1);
        }
    }
}

}  // namespace lv
