// SSE4.1 / SSSE3 128-bit integer (__m128i) 8x8 Loeffler (LLM) 2D DCT / IDCT.
//
// Each __m128i register holds 8 int16_t values = one full row of an 8x8 block.
// Uses pure 128-bit XMM instructions (zero VEX/YMM) so it runs at full SIMD speed on
// SSE4.1/SSE4.2-only x86_64 CPUs (e.g. Intel Pentium 3556U / Celeron / Nehalem / IvyBridge)
// and produces bit-exact output matching dct_avx2.cpp.
// Compiled WITHOUT /arch:AVX2 on MSVC and with -msse4.1 on GCC/Clang; entered only after
// runtime CPUID check (SSE4.1 + SSSE3).

#include <smmintrin.h>

#include "codec/dct.hpp"
#include "codec/zigzag.hpp"
#include "common/platform.hpp"

namespace lv {

namespace {

// Q15 fixed-point constants for _mm_mulhrs_epi16 ((a * b + 16384) >> 15).
constexpr int16_t kCos1    = 32138;  // cos(1*pi/16) * 32768
constexpr int16_t kSin1    = 6393;   // sin(1*pi/16) * 32768
constexpr int16_t kCos3    = 27246;  // cos(3*pi/16) * 32768
constexpr int16_t kSin3    = 18205;  // sin(3*pi/16) * 32768
constexpr int16_t kSqrt2M1 = 13573;  // (sqrt(2) - 1) * 32768
constexpr int16_t kC2AM1   = 10045;  // (sqrt(2)*cos(pi/8) - 1) * 32768
constexpr int16_t kC2B     = 17734;  // (sqrt(2)*cos(3*pi/8)) * 32768

LV_FORCE_INLINE __m128i mul_q15(__m128i x, int16_t c) {
    return _mm_mulhrs_epi16(x, _mm_set1_epi16(c));
}

// 1D 8-point Forward Loeffler (LLM) DCT across 8 parallel int16 columns (1 full 8x8 block).
LV_FORCE_INLINE void llm_fdct8_i16(__m128i& d0, __m128i& d1, __m128i& d2, __m128i& d3,
                                   __m128i& d4, __m128i& d5, __m128i& d6, __m128i& d7) {
    // Stage 1: symmetric/antisymmetric butterflies
    const __m128i s0 = _mm_add_epi16(d0, d7);
    const __m128i s7 = _mm_sub_epi16(d0, d7);
    const __m128i s1 = _mm_add_epi16(d1, d6);
    const __m128i s6 = _mm_sub_epi16(d1, d6);
    const __m128i s2 = _mm_add_epi16(d2, d5);
    const __m128i s5 = _mm_sub_epi16(d2, d5);
    const __m128i s3 = _mm_add_epi16(d3, d4);
    const __m128i s4 = _mm_sub_epi16(d3, d4);

    // Even part -> d0, d2, d4, d6
    const __m128i t0 = _mm_add_epi16(s0, s3);
    const __m128i t3 = _mm_sub_epi16(s0, s3);
    const __m128i t1 = _mm_add_epi16(s1, s2);
    const __m128i t2 = _mm_sub_epi16(s1, s2);
    d0 = _mm_add_epi16(t0, t1);
    d4 = _mm_sub_epi16(t0, t1);
    d2 = _mm_add_epi16(_mm_add_epi16(t3, mul_q15(t3, kC2AM1)), mul_q15(t2, kC2B));
    d6 = _mm_sub_epi16(mul_q15(t3, kC2B), _mm_add_epi16(t2, mul_q15(t2, kC2AM1)));

    // Odd part -> d1, d3, d5, d7 (orthogonal rotations by 3pi/16 and pi/16)
    const __m128i z4 = _mm_add_epi16(mul_q15(s4, kCos3), mul_q15(s7, kSin3));
    const __m128i z7 = _mm_sub_epi16(mul_q15(s7, kCos3), mul_q15(s4, kSin3));
    const __m128i z5 = _mm_add_epi16(mul_q15(s5, kCos1), mul_q15(s6, kSin1));
    const __m128i z6 = _mm_sub_epi16(mul_q15(s6, kCos1), mul_q15(s5, kSin1));

    const __m128i u7 = _mm_add_epi16(z7, z5);
    const __m128i u5 = _mm_sub_epi16(z7, z5);
    const __m128i u4 = _mm_add_epi16(z4, z6);
    const __m128i u6 = _mm_sub_epi16(z4, z6);

    d1 = _mm_add_epi16(u7, u4);
    d7 = _mm_sub_epi16(u7, u4);
    d3 = _mm_add_epi16(u5, mul_q15(u5, kSqrt2M1));
    d5 = _mm_add_epi16(u6, mul_q15(u6, kSqrt2M1));
}

// 1D 8-point Inverse Loeffler (LLM) DCT (exact transpose of llm_fdct8_i16).
LV_FORCE_INLINE void llm_idct8_i16(__m128i& d0, __m128i& d1, __m128i& d2, __m128i& d3,
                                   __m128i& d4, __m128i& d5, __m128i& d6, __m128i& d7) {
    // Even part -> s0..s3
    const __m128i t0 = _mm_add_epi16(d0, d4);
    const __m128i t1 = _mm_sub_epi16(d0, d4);
    const __m128i t3 = _mm_add_epi16(_mm_add_epi16(d2, mul_q15(d2, kC2AM1)), mul_q15(d6, kC2B));
    const __m128i t2 = _mm_sub_epi16(mul_q15(d2, kC2B), _mm_add_epi16(d6, mul_q15(d6, kC2AM1)));
    const __m128i s0 = _mm_add_epi16(t0, t3);
    const __m128i s3 = _mm_sub_epi16(t0, t3);
    const __m128i s1 = _mm_add_epi16(t1, t2);
    const __m128i s2 = _mm_sub_epi16(t1, t2);

    // Odd part -> s4..s7
    const __m128i u7 = _mm_add_epi16(d1, d7);
    const __m128i u4 = _mm_sub_epi16(d1, d7);
    const __m128i u5 = _mm_add_epi16(d3, mul_q15(d3, kSqrt2M1));
    const __m128i u6 = _mm_add_epi16(d5, mul_q15(d5, kSqrt2M1));

    const __m128i z7 = _mm_add_epi16(u7, u5);
    const __m128i z5 = _mm_sub_epi16(u7, u5);
    const __m128i z4 = _mm_add_epi16(u4, u6);
    const __m128i z6 = _mm_sub_epi16(u4, u6);

    const __m128i s7 = _mm_add_epi16(mul_q15(z7, kCos3), mul_q15(z4, kSin3));
    const __m128i s4 = _mm_sub_epi16(mul_q15(z4, kCos3), mul_q15(z7, kSin3));
    const __m128i s6 = _mm_add_epi16(mul_q15(z5, kSin1), mul_q15(z6, kCos1));
    const __m128i s5 = _mm_sub_epi16(mul_q15(z5, kCos1), mul_q15(z6, kSin1));

    // Final butterflies
    d0 = _mm_add_epi16(s0, s7);
    d7 = _mm_sub_epi16(s0, s7);
    d1 = _mm_add_epi16(s1, s6);
    d6 = _mm_sub_epi16(s1, s6);
    d2 = _mm_add_epi16(s2, s5);
    d5 = _mm_sub_epi16(s2, s5);
    d3 = _mm_add_epi16(s3, s4);
    d4 = _mm_sub_epi16(s3, s4);
}

// In-register transpose of an 8x8 int16 matrix using pure 128-bit SSE2 unpacks.
LV_FORCE_INLINE void transpose8_i16(__m128i r[8]) {
    const __m128i t0 = _mm_unpacklo_epi16(r[0], r[1]);
    const __m128i t1 = _mm_unpackhi_epi16(r[0], r[1]);
    const __m128i t2 = _mm_unpacklo_epi16(r[2], r[3]);
    const __m128i t3 = _mm_unpackhi_epi16(r[2], r[3]);
    const __m128i t4 = _mm_unpacklo_epi16(r[4], r[5]);
    const __m128i t5 = _mm_unpackhi_epi16(r[4], r[5]);
    const __m128i t6 = _mm_unpacklo_epi16(r[6], r[7]);
    const __m128i t7 = _mm_unpackhi_epi16(r[6], r[7]);

    const __m128i s0 = _mm_unpacklo_epi32(t0, t2);
    const __m128i s1 = _mm_unpackhi_epi32(t0, t2);
    const __m128i s2 = _mm_unpacklo_epi32(t1, t3);
    const __m128i s3 = _mm_unpackhi_epi32(t1, t3);
    const __m128i s4 = _mm_unpacklo_epi32(t4, t6);
    const __m128i s5 = _mm_unpackhi_epi32(t4, t6);
    const __m128i s6 = _mm_unpacklo_epi32(t5, t7);
    const __m128i s7 = _mm_unpackhi_epi32(t5, t7);

    r[0] = _mm_unpacklo_epi64(s0, s4);
    r[1] = _mm_unpackhi_epi64(s0, s4);
    r[2] = _mm_unpacklo_epi64(s1, s5);
    r[3] = _mm_unpackhi_epi64(s1, s5);
    r[4] = _mm_unpacklo_epi64(s2, s6);
    r[5] = _mm_unpackhi_epi64(s2, s6);
    r[6] = _mm_unpacklo_epi64(s3, s7);
    r[7] = _mm_unpackhi_epi64(s3, s7);
}

// Computes a 64-bit non-zero mask over `zz[0..63]` using 128-bit XMM instructions.
LV_FORCE_INLINE uint64_t nz_mask64_sse41(const int16_t* zz) {
    const __m128i zero = _mm_setzero_si128();
    const __m128i c0 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 0)), zero);
    const __m128i c1 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 8)), zero);
    const __m128i c2 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 16)), zero);
    const __m128i c3 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 24)), zero);
    const __m128i c4 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 32)), zero);
    const __m128i c5 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 40)), zero);
    const __m128i c6 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 48)), zero);
    const __m128i c7 = _mm_cmpeq_epi16(_mm_loadu_si128(reinterpret_cast<const __m128i*>(zz + 56)), zero);

    const uint64_t m0 = uint16_t(~_mm_movemask_epi8(_mm_packs_epi16(c0, c1)));
    const uint64_t m1 = uint16_t(~_mm_movemask_epi8(_mm_packs_epi16(c2, c3)));
    const uint64_t m2 = uint16_t(~_mm_movemask_epi8(_mm_packs_epi16(c4, c5)));
    const uint64_t m3 = uint16_t(~_mm_movemask_epi8(_mm_packs_epi16(c6, c7)));
    return m0 | (m1 << 16) | (m2 << 32) | (m3 << 48);
}

LV_FORCE_INLINE void fdct_quant_core_sse41(const uint8_t* src, int stride, const QuantTables& qt,
                                           int tbl, __m128i r[8]) {
    const __m128i bias = _mm_set1_epi16(128);
    for (int i = 0; i < 8; ++i) {
        const __m128i p = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(src + i * stride));
        const __m128i w = _mm_cvtepu8_epi16(p);  // SSE4.1 PMOVZXBW
        // Level shift (-128) and preshift << 2 for 2 fractional bits during vertical pass.
        r[i] = _mm_slli_epi16(_mm_sub_epi16(w, bias), 2);
    }

    llm_fdct8_i16(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);  // vertical pass
    const __m128i ones = _mm_set1_epi16(1);
    for (int i = 0; i < 8; ++i) r[i] = _mm_srai_epi16(_mm_add_epi16(r[i], ones), 1);

    transpose8_i16(r);
    llm_fdct8_i16(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);  // horizontal pass
    transpose8_i16(r);

    // Fused 2-step mulhrs quantization (exact 15-bit mantissa across Q=1..100) + clamp [-1023, 1023].
    const __m128i lim = _mm_set1_epi16(kMaxCoef);
    const __m128i nlim = _mm_set1_epi16(-kMaxCoef);
    const int16_t* recip = qt.llm_recip[tbl];
    const int16_t* shift = qt.llm_shift[tbl];
    for (int i = 0; i < 8; ++i) {
        const __m128i vr = _mm_load_si128(reinterpret_cast<const __m128i*>(recip + i * 8));
        const __m128i vs = _mm_load_si128(reinterpret_cast<const __m128i*>(shift + i * 8));
        const __m128i q = _mm_mulhrs_epi16(_mm_mulhrs_epi16(r[i], vr), vs);
        r[i] = _mm_max_epi16(_mm_min_epi16(q, lim), nlim);
    }
}

void fdct_quant_sse41(const uint8_t* src, int stride, const QuantTables& qt, int tbl, int16_t* out_nat) {
    __m128i r[8];
    fdct_quant_core_sse41(src, stride, qt, tbl, r);
    for (int i = 0; i < 8; ++i) {
        _mm_storeu_si128(reinterpret_cast<__m128i*>(out_nat + i * 8), r[i]);
    }
}

uint64_t fdct_quant_zz_sse41(const uint8_t* src, int stride, const QuantTables& qt, int tbl,
                             int16_t* out_zz) {
    alignas(16) int16_t nat[64];
    __m128i r[8];
    fdct_quant_core_sse41(src, stride, qt, tbl, r);
    for (int i = 0; i < 8; ++i) {
        _mm_store_si128(reinterpret_cast<__m128i*>(nat + i * 8), r[i]);
    }
    for (int k = 0; k < 64; ++k) out_zz[k] = nat[kZigzag[k]];
    return nz_mask64_sse41(out_zz);
}

void fdct_quant_zz_x2_sse41(const uint8_t* src0, const uint8_t* src1, int stride,
                            const QuantTables& qt, int tbl, int16_t* out_zz0, int16_t* out_zz1,
                            uint64_t& mask0, uint64_t& mask1) {
    mask0 = fdct_quant_zz_sse41(src0, stride, qt, tbl, out_zz0);
    mask1 = fdct_quant_zz_sse41(src1, stride, qt, tbl, out_zz1);
}

void dequant_idct_sse41(const int16_t* coef, const QuantTables& qt, int tbl, uint8_t* dst, int stride) {
    const int16_t* deq = qt.llm_deq[tbl];
    __m128i r[8];
    for (int i = 0; i < 8; ++i) {
        const __m128i c = _mm_loadu_si128(reinterpret_cast<const __m128i*>(coef + i * 8));
        const __m128i vd = _mm_load_si128(reinterpret_cast<const __m128i*>(deq + i * 8));
        r[i] = _mm_mullo_epi16(c, vd);
    }

    llm_idct8_i16(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);  // vertical pass
    transpose8_i16(r);
    llm_idct8_i16(r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7]);  // horizontal pass (16 * delta)
    transpose8_i16(r);

    // Round (/16), add +128 level shift ((r + 8 + 128*16) >> 4 = (r + 2056) >> 4), pack u8.
    const __m128i bias = _mm_set1_epi16(2056);
    for (int i = 0; i < 8; ++i) {
        const __m128i v = _mm_srai_epi16(_mm_add_epi16(r[i], bias), 4);
        const __m128i packed = _mm_packus_epi16(v, v);
        _mm_storel_epi64(reinterpret_cast<__m128i*>(dst + i * stride), packed);
    }
}

void dequant_idct_x2_sse41(const int16_t* coef0, const int16_t* coef1, const QuantTables& qt, int tbl,
                           uint8_t* dst0, uint8_t* dst1, int stride) {
    dequant_idct_sse41(coef0, qt, tbl, dst0, stride);
    dequant_idct_sse41(coef1, qt, tbl, dst1, stride);
}

const DctKernels kSse41{fdct_quant_sse41,      dequant_idct_sse41,  fdct_quant_zz_sse41,
                        fdct_quant_zz_x2_sse41, dequant_idct_x2_sse41, "sse41"};

}  // namespace

const DctKernels* dct_kernels_sse41_impl() { return &kSse41; }

}  // namespace lv
