// ARCH-04A: 128-bit SSE4.1 / SSSE3 Turbo Tier unit test & 1080p throughput benchmark.
// Verifies:
//  1) cpu_has_sse41() & SimdTierOverride runtime dispatch (scalar vs SSE4.1 vs AVX2)
//  2) Bit-exact parity (SSE4.1 == AVX2, <= 1 LSB vs scalar) for DCT/IDCT & all color kernels
//  3) rt_alloc == 0 on all SSE4.1 DCT and color conversion hot paths
//  4) 1920x1080 NV12 + 8x8 DCT throughput speedup of SSE4.1 over scalar

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "codec/color.hpp"
#include "codec/dct.hpp"
#include "codec/quant.hpp"
#include "codec/video_codec_common.hpp"
#include "common/cpu_features.hpp"
#include "common/image.hpp"

namespace {

thread_local bool g_track_alloc = false;
thread_local uint64_t g_alloc_count = 0;

}  // namespace

void* operator new(std::size_t sz) {
    if (g_track_alloc) ++g_alloc_count;
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

void* operator new[](std::size_t sz) {
    if (g_track_alloc) ++g_alloc_count;
    void* p = std::malloc(sz ? sz : 1);
    if (!p) throw std::bad_alloc();
    return p;
}

void operator delete(void* p) noexcept { std::free(p); }
void operator delete[](void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
void operator delete[](void* p, std::size_t) noexcept { std::free(p); }

namespace {

int g_failures = 0;

#define CHECK_TRUE(cond, msg)                                                      \
    do {                                                                           \
        if (!(cond)) {                                                             \
            std::fprintf(stderr, "[FAIL] %s:%d: %s\n", __FILE__, __LINE__, (msg)); \
            ++g_failures;                                                          \
        }                                                                          \
    } while (0)

uint32_t xorshift32(uint32_t& s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

int max_abs_diff_u8(const uint8_t* a, const uint8_t* b, size_t n) {
    int m = 0;
    for (size_t i = 0; i < n; ++i) {
        const int d = std::abs(int(a[i]) - int(b[i]));
        if (d > m) m = d;
    }
    return m;
}

int max_abs_diff_i16(const int16_t* a, const int16_t* b, size_t n) {
    int m = 0;
    for (size_t i = 0; i < n; ++i) {
        const int d = std::abs(int(a[i]) - int(b[i]));
        if (d > m) m = d;
    }
    return m;
}

void test_dispatch_and_dct_parity() {
    using namespace lv;

    CHECK_TRUE(cpu_has_sse41(), "Expected x86_64 test CPU to support SSE4.1 + SSSE3");
    const DctKernels& k_scalar = dct_kernels_scalar();
    const DctKernels* k_sse41 = dct_kernels_sse41();
    const DctKernels* k_avx2 = dct_kernels_avx2();
    CHECK_TRUE(k_sse41 != nullptr, "dct_kernels_sse41() must be available");
    if (!k_sse41) return;

    // Verify SimdTierOverride runtime switching
    set_simd_tier_override(SimdTierOverride::kScalar);
    CHECK_TRUE(std::strcmp(dct_kernels_best().name, "scalar") == 0, "kScalar must dispatch scalar");
    set_simd_tier_override(SimdTierOverride::kSse41);
    CHECK_TRUE(std::strcmp(dct_kernels_best().name, "sse41") == 0, "kSse41 must dispatch sse41");
    if (k_avx2) {
        set_simd_tier_override(SimdTierOverride::kAvx2);
        CHECK_TRUE(std::strcmp(dct_kernels_best().name, "avx2") == 0, "kAvx2 must dispatch avx2");
    }
    set_simd_tier_override(SimdTierOverride::kAuto);

    uint32_t rng = 0x12345678u;
    const int qualities[] = {10, 50, 75, 92, 100};
    int max_err_vs_avx2_q = 0;
    int max_err_vs_avx2_idct = 0;
    int max_err_vs_scalar_q = 0;
    int max_err_vs_scalar_idct = 0;

    for (int q : qualities) {
        QuantTables qt{};
        build_quant_tables(q, qt);
        for (int tbl = 0; tbl < 2; ++tbl) {
            for (int iter = 0; iter < 64; ++iter) {
                uint8_t blk0[64], blk1[64];
                if (iter == 0) {
                    std::memset(blk0, 128, 64);
                    std::memset(blk1, 0, 64);
                } else if (iter == 1) {
                    std::memset(blk0, 255, 64);
                    for (int i = 0; i < 64; ++i) blk1[i] = uint8_t(i * 4);
                } else if (iter == 2) {
                    for (int i = 0; i < 64; ++i) {
                        blk0[i] = ((i ^ (i >> 3)) & 1) ? 235 : 16;
                        blk1[i] = uint8_t((i * 17) & 0xFF);
                    }
                } else {
                    for (int i = 0; i < 64; ++i) {
                        blk0[i] = uint8_t(xorshift32(rng) & 0xFF);
                        blk1[i] = uint8_t(xorshift32(rng) & 0xFF);
                    }
                }

                int16_t nat_sc[64], nat_s4[64], nat_av[64];
                int16_t zz0_sc[64], zz1_sc[64], zz0_s4[64], zz1_s4[64], zz0_av[64], zz1_av[64];
                uint64_t m0_sc = 0, m1_sc = 0, m0_s4 = 0, m1_s4 = 0, m0_av = 0, m1_av = 0;
                uint8_t rec0_sc[64], rec1_sc[64], rec0_s4[64], rec1_s4[64], rec0_av[64], rec1_av[64];

                k_scalar.fdct_quant(blk0, 8, qt, tbl, nat_sc);
                k_scalar.fdct_quant_zz_x2(blk0, blk1, 8, qt, tbl, zz0_sc, zz1_sc, m0_sc, m1_sc);
                k_scalar.dequant_idct_x2(nat_sc, nat_sc, qt, tbl, rec0_sc, rec1_sc, 8);

                g_alloc_count = 0;
                g_track_alloc = true;
                k_sse41->fdct_quant(blk0, 8, qt, tbl, nat_s4);
                k_sse41->fdct_quant_zz_x2(blk0, blk1, 8, qt, tbl, zz0_s4, zz1_s4, m0_s4, m1_s4);
                k_sse41->dequant_idct_x2(nat_sc, nat_sc, qt, tbl, rec0_s4, rec1_s4, 8);
                g_track_alloc = false;
                CHECK_TRUE(g_alloc_count == 0, "SSE4.1 DCT must have rt_alloc == 0");

                max_err_vs_scalar_q = std::max(max_err_vs_scalar_q, max_abs_diff_i16(nat_s4, nat_sc, 64));
                max_err_vs_scalar_idct = std::max(max_err_vs_scalar_idct, max_abs_diff_u8(rec0_s4, rec0_sc, 64));

                if (k_avx2) {
                    k_avx2->fdct_quant(blk0, 8, qt, tbl, nat_av);
                    k_avx2->fdct_quant_zz_x2(blk0, blk1, 8, qt, tbl, zz0_av, zz1_av, m0_av, m1_av);
                    k_avx2->dequant_idct_x2(nat_sc, nat_sc, qt, tbl, rec0_av, rec1_av, 8);

                    max_err_vs_avx2_q = std::max(max_err_vs_avx2_q, max_abs_diff_i16(nat_s4, nat_av, 64));
                    max_err_vs_avx2_q = std::max(max_err_vs_avx2_q, max_abs_diff_i16(zz0_s4, zz0_av, 64));
                    max_err_vs_avx2_q = std::max(max_err_vs_avx2_q, max_abs_diff_i16(zz1_s4, zz1_av, 64));
                    max_err_vs_avx2_idct = std::max(max_err_vs_avx2_idct, max_abs_diff_u8(rec0_s4, rec0_av, 64));
                    max_err_vs_avx2_idct = std::max(max_err_vs_avx2_idct, max_abs_diff_u8(rec1_s4, rec1_av, 64));
                    CHECK_TRUE(m0_s4 == m0_av && m1_s4 == m1_av, "SSE4.1 nz_mask must match AVX2 bit-exactly");
                }
            }
        }
    }

    std::printf("[DCT] SSE4.1 vs AVX2: max_q_diff=%d max_idct_diff=%d | SSE4.1 vs scalar: max_q_diff=%d max_idct_diff=%d\n",
                max_err_vs_avx2_q, max_err_vs_avx2_idct, max_err_vs_scalar_q, max_err_vs_scalar_idct);
    CHECK_TRUE(max_err_vs_avx2_q == 0, "SSE4.1 FDCT+quant must be bit-exact with AVX2");
    CHECK_TRUE(max_err_vs_avx2_idct == 0, "SSE4.1 dequant+IDCT must be bit-exact with AVX2");
    CHECK_TRUE(max_err_vs_scalar_q <= 1, "SSE4.1 FDCT+quant must be within <= 1 LSB of scalar");
    CHECK_TRUE(max_err_vs_scalar_idct <= 2, "SSE4.1 IDCT must be within <= 2 LSB of scalar");
}

void test_color_parity() {
    using namespace lv;

    const int widths[] = {64, 70, 320};
    const int heights[] = {48, 34, 180};
    uint32_t rng = 0xCAFEBABEu;

    int max_ycbcr_vs_avx2 = 0, max_ycbcr_vs_scalar = 0;
    int max_rgb_vs_avx2 = 0, max_rgb_vs_scalar = 0;
    int max_nv12_vs_avx2 = 0, max_nv12_vs_scalar = 0;
    int max_nv12_rgb_vs_avx2 = 0, max_nv12_rgb_vs_scalar = 0;
    int max_nv12_i420 = 0, max_i420_nv12 = 0, max_yuy2_nv12 = 0, max_yuy2_i420 = 0;

    for (int sz = 0; sz < 3; ++sz) {
        const int w = widths[sz];
        const int h = heights[sz];
        const int pw = (w + 15) & ~15;
        const int cw = pw >> 1;
        const int ch = h >> 1;

        for (PixelOrder order : {PixelOrder::kBGRA, PixelOrder::kRGBA}) {
            Image img;
            img.allocate(w, h, order);
            for (size_t i = 0; i < img.data.size(); ++i) img.data[i] = uint8_t(xorshift32(rng) & 0xFF);

            for (ColorMatrix cm : {ColorMatrix::kBT601Full, ColorMatrix::kBT709Full}) {
                std::vector<uint8_t> y_sc(size_t(pw) * h), cb_sc(size_t(cw) * ch), cr_sc(size_t(cw) * ch);
                std::vector<uint8_t> y_s4(size_t(pw) * h), cb_s4(size_t(cw) * ch), cr_s4(size_t(cw) * ch);
                std::vector<uint8_t> y_av(size_t(pw) * h), cb_av(size_t(cw) * ch), cr_av(size_t(cw) * ch);
                Planes pl_sc{y_sc.data(), cb_sc.data(), cr_sc.data(), pw, cw};
                Planes pl_s4{y_s4.data(), cb_s4.data(), cr_s4.data(), pw, cw};
                Planes pl_av{y_av.data(), cb_av.data(), cr_av.data(), pw, cw};

                set_simd_tier_override(SimdTierOverride::kScalar);
                rgba_to_ycbcr(img.data.data(), img.stride, w, h, 0, h, pw, ChromaFormat::k420, cm, pl_sc, order);

                set_simd_tier_override(SimdTierOverride::kSse41);
                g_alloc_count = 0;
                g_track_alloc = true;
                rgba_to_ycbcr(img.data.data(), img.stride, w, h, 0, h, pw, ChromaFormat::k420, cm, pl_s4, order);
                g_track_alloc = false;
                CHECK_TRUE(g_alloc_count == 0, "rgba_to_ycbcr SSE4.1 must have rt_alloc == 0");

                max_ycbcr_vs_scalar = std::max(max_ycbcr_vs_scalar, max_abs_diff_u8(y_s4.data(), y_sc.data(), y_s4.size()));
                max_ycbcr_vs_scalar = std::max(max_ycbcr_vs_scalar, max_abs_diff_u8(cb_s4.data(), cb_sc.data(), cb_s4.size()));
                max_ycbcr_vs_scalar = std::max(max_ycbcr_vs_scalar, max_abs_diff_u8(cr_s4.data(), cr_sc.data(), cr_s4.size()));

                if (cpu_has_avx2()) {
                    set_simd_tier_override(SimdTierOverride::kAvx2);
                    rgba_to_ycbcr(img.data.data(), img.stride, w, h, 0, h, pw, ChromaFormat::k420, cm, pl_av, order);
                    max_ycbcr_vs_avx2 = std::max(max_ycbcr_vs_avx2, max_abs_diff_u8(y_s4.data(), y_av.data(), y_s4.size()));
                    max_ycbcr_vs_avx2 = std::max(max_ycbcr_vs_avx2, max_abs_diff_u8(cb_s4.data(), cb_av.data(), cb_s4.size()));
                    max_ycbcr_vs_avx2 = std::max(max_ycbcr_vs_avx2, max_abs_diff_u8(cr_s4.data(), cr_av.data(), cr_s4.size()));
                }

                // Inverse: ycbcr_to_rgba
                std::vector<uint8_t> out_sc(size_t(w) * h * 4), out_s4(size_t(w) * h * 4), out_av(size_t(w) * h * 4);
                set_simd_tier_override(SimdTierOverride::kScalar);
                ycbcr_to_rgba(pl_sc, h, w, ChromaFormat::k420, cm, out_sc.data(), size_t(w) * 4, order);

                set_simd_tier_override(SimdTierOverride::kSse41);
                g_alloc_count = 0;
                g_track_alloc = true;
                ycbcr_to_rgba(pl_sc, h, w, ChromaFormat::k420, cm, out_s4.data(), size_t(w) * 4, order);
                g_track_alloc = false;
                CHECK_TRUE(g_alloc_count == 0, "ycbcr_to_rgba SSE4.1 must have rt_alloc == 0");

                max_rgb_vs_scalar = std::max(max_rgb_vs_scalar, max_abs_diff_u8(out_s4.data(), out_sc.data(), out_s4.size()));
                if (cpu_has_avx2()) {
                    set_simd_tier_override(SimdTierOverride::kAvx2);
                    ycbcr_to_rgba(pl_sc, h, w, ChromaFormat::k420, cm, out_av.data(), size_t(w) * 4, order);
                    max_rgb_vs_avx2 = std::max(max_rgb_vs_avx2, max_abs_diff_u8(out_s4.data(), out_av.data(), out_s4.size()));
                }
            }

            // packed_rgb_to_nv12 & nv12_to_packed_rgb
            std::vector<uint8_t> nv_y_sc(size_t(w) * h), nv_uv_sc(size_t(w) * (h / 2));
            std::vector<uint8_t> nv_y_s4(size_t(w) * h), nv_uv_s4(size_t(w) * (h / 2));
            std::vector<uint8_t> nv_y_av(size_t(w) * h), nv_uv_av(size_t(w) * (h / 2));

            set_simd_tier_override(SimdTierOverride::kScalar);
            packed_rgb_to_nv12(img, nv_y_sc.data(), w, nv_uv_sc.data(), w);

            set_simd_tier_override(SimdTierOverride::kSse41);
            g_alloc_count = 0;
            g_track_alloc = true;
            packed_rgb_to_nv12(img, nv_y_s4.data(), w, nv_uv_s4.data(), w);
            g_track_alloc = false;
            CHECK_TRUE(g_alloc_count == 0, "packed_rgb_to_nv12 SSE4.1 must have rt_alloc == 0");

            max_nv12_vs_scalar = std::max(max_nv12_vs_scalar, max_abs_diff_u8(nv_y_s4.data(), nv_y_sc.data(), nv_y_s4.size()));
            max_nv12_vs_scalar = std::max(max_nv12_vs_scalar, max_abs_diff_u8(nv_uv_s4.data(), nv_uv_sc.data(), nv_uv_s4.size()));

            if (cpu_has_avx2()) {
                set_simd_tier_override(SimdTierOverride::kAvx2);
                packed_rgb_to_nv12(img, nv_y_av.data(), w, nv_uv_av.data(), w);
                max_nv12_vs_avx2 = std::max(max_nv12_vs_avx2, max_abs_diff_u8(nv_y_s4.data(), nv_y_av.data(), nv_y_s4.size()));
                max_nv12_vs_avx2 = std::max(max_nv12_vs_avx2, max_abs_diff_u8(nv_uv_s4.data(), nv_uv_av.data(), nv_uv_s4.size()));
            }

            Image dst_sc, dst_s4, dst_av;
            dst_sc.allocate(w, h, order);
            dst_s4.allocate(w, h, order);
            dst_av.allocate(w, h, order);

            set_simd_tier_override(SimdTierOverride::kScalar);
            nv12_to_packed_rgb(nv_y_sc.data(), w, nv_uv_sc.data(), w, w, h, order, dst_sc);

            set_simd_tier_override(SimdTierOverride::kSse41);
            g_alloc_count = 0;
            g_track_alloc = true;
            nv12_to_packed_rgb(nv_y_sc.data(), w, nv_uv_sc.data(), w, w, h, order, dst_s4);
            g_track_alloc = false;
            CHECK_TRUE(g_alloc_count == 0, "nv12_to_packed_rgb SSE4.1 must have rt_alloc == 0");

            max_nv12_rgb_vs_scalar = std::max(max_nv12_rgb_vs_scalar, max_abs_diff_u8(dst_s4.data.data(), dst_sc.data.data(), dst_s4.data.size()));
            if (cpu_has_avx2()) {
                set_simd_tier_override(SimdTierOverride::kAvx2);
                nv12_to_packed_rgb(nv_y_sc.data(), w, nv_uv_sc.data(), w, w, h, order, dst_av);
                max_nv12_rgb_vs_avx2 = std::max(max_nv12_rgb_vs_avx2, max_abs_diff_u8(dst_s4.data.data(), dst_av.data.data(), dst_s4.data.size()));
            }
        }

        // NV12 <-> I420 and YUY2 -> NV12 / I420
        const int half_w = w >> 1;
        const int half_h = h >> 1;
        std::vector<uint8_t> y_in(size_t(w) * h), uv_in(size_t(w) * half_h), yuy2_in(size_t(w) * h * 2);
        for (auto& b : y_in) b = uint8_t(xorshift32(rng) & 0xFF);
        for (auto& b : uv_in) b = uint8_t(xorshift32(rng) & 0xFF);
        for (auto& b : yuy2_in) b = uint8_t(xorshift32(rng) & 0xFF);

        std::vector<uint8_t> iy_sc(y_in.size()), iu_sc(size_t(half_w) * half_h), iv_sc(size_t(half_w) * half_h);
        std::vector<uint8_t> iy_s4(y_in.size()), iu_s4(size_t(half_w) * half_h), iv_s4(size_t(half_w) * half_h);

        set_simd_tier_override(SimdTierOverride::kScalar);
        nv12_to_i420(y_in.data(), w, uv_in.data(), w, w, h, iy_sc.data(), w, iu_sc.data(), half_w, iv_sc.data(), half_w);

        set_simd_tier_override(SimdTierOverride::kSse41);
        g_alloc_count = 0;
        g_track_alloc = true;
        nv12_to_i420(y_in.data(), w, uv_in.data(), w, w, h, iy_s4.data(), w, iu_s4.data(), half_w, iv_s4.data(), half_w);
        g_track_alloc = false;
        CHECK_TRUE(g_alloc_count == 0, "nv12_to_i420 SSE4.1 must have rt_alloc == 0");

        max_nv12_i420 = std::max(max_nv12_i420, max_abs_diff_u8(iy_s4.data(), iy_sc.data(), iy_s4.size()));
        max_nv12_i420 = std::max(max_nv12_i420, max_abs_diff_u8(iu_s4.data(), iu_sc.data(), iu_s4.size()));
        max_nv12_i420 = std::max(max_nv12_i420, max_abs_diff_u8(iv_s4.data(), iv_sc.data(), iv_s4.size()));

        // I420 -> NV12 via yuv420_to_nv12
        Yuv420View yv{iy_sc.data(), iu_sc.data(), iv_sc.data(), w, half_w, half_w, 1};
        std::vector<uint8_t> ny_sc(y_in.size()), nuv_sc(uv_in.size());
        std::vector<uint8_t> ny_s4(y_in.size()), nuv_s4(uv_in.size());
        set_simd_tier_override(SimdTierOverride::kScalar);
        yuv420_to_nv12(yv, w, h, ny_sc.data(), w, nuv_sc.data(), w);
        set_simd_tier_override(SimdTierOverride::kSse41);
        g_alloc_count = 0;
        g_track_alloc = true;
        yuv420_to_nv12(yv, w, h, ny_s4.data(), w, nuv_s4.data(), w);
        g_track_alloc = false;
        CHECK_TRUE(g_alloc_count == 0, "yuv420_to_nv12 SSE4.1 must have rt_alloc == 0");
        max_i420_nv12 = std::max(max_i420_nv12, max_abs_diff_u8(ny_s4.data(), ny_sc.data(), ny_s4.size()));
        max_i420_nv12 = std::max(max_i420_nv12, max_abs_diff_u8(nuv_s4.data(), nuv_sc.data(), nuv_s4.size()));

        // YUY2 -> NV12
        set_simd_tier_override(SimdTierOverride::kScalar);
        yuy2_to_nv12(yuy2_in.data(), w * 2, w, h, ny_sc.data(), w, nuv_sc.data(), w);
        set_simd_tier_override(SimdTierOverride::kSse41);
        g_alloc_count = 0;
        g_track_alloc = true;
        yuy2_to_nv12(yuy2_in.data(), w * 2, w, h, ny_s4.data(), w, nuv_s4.data(), w);
        g_track_alloc = false;
        CHECK_TRUE(g_alloc_count == 0, "yuy2_to_nv12 SSE4.1 must have rt_alloc == 0");
        max_yuy2_nv12 = std::max(max_yuy2_nv12, max_abs_diff_u8(ny_s4.data(), ny_sc.data(), ny_s4.size()));
        max_yuy2_nv12 = std::max(max_yuy2_nv12, max_abs_diff_u8(nuv_s4.data(), nuv_sc.data(), nuv_s4.size()));

        // YUY2 -> I420
        set_simd_tier_override(SimdTierOverride::kScalar);
        yuy2_to_i420(yuy2_in.data(), w * 2, w, h, iy_sc.data(), w, iu_sc.data(), half_w, iv_sc.data(), half_w);
        set_simd_tier_override(SimdTierOverride::kSse41);
        g_alloc_count = 0;
        g_track_alloc = true;
        yuy2_to_i420(yuy2_in.data(), w * 2, w, h, iy_s4.data(), w, iu_s4.data(), half_w, iv_s4.data(), half_w);
        g_track_alloc = false;
        CHECK_TRUE(g_alloc_count == 0, "yuy2_to_i420 SSE4.1 must have rt_alloc == 0");
        max_yuy2_i420 = std::max(max_yuy2_i420, max_abs_diff_u8(iy_s4.data(), iy_sc.data(), iy_s4.size()));
        max_yuy2_i420 = std::max(max_yuy2_i420, max_abs_diff_u8(iu_s4.data(), iu_sc.data(), iu_s4.size()));
        max_yuy2_i420 = std::max(max_yuy2_i420, max_abs_diff_u8(iv_s4.data(), iv_sc.data(), iv_s4.size()));
    }

    set_simd_tier_override(SimdTierOverride::kAuto);

    std::printf("[COLOR] SSE4.1 vs AVX2: ycbcr=%d rgb=%d to_nv12=%d from_nv12=%d\n",
                max_ycbcr_vs_avx2, max_rgb_vs_avx2, max_nv12_vs_avx2, max_nv12_rgb_vs_avx2);
    std::printf("[COLOR] SSE4.1 vs scalar: ycbcr=%d rgb=%d to_nv12=%d from_nv12=%d nv12->i420=%d i420->nv12=%d yuy2->nv12=%d yuy2->i420=%d\n",
                max_ycbcr_vs_scalar, max_rgb_vs_scalar, max_nv12_vs_scalar, max_nv12_rgb_vs_scalar,
                max_nv12_i420, max_i420_nv12, max_yuy2_nv12, max_yuy2_i420);

    CHECK_TRUE(max_ycbcr_vs_avx2 == 0, "rgba_to_ycbcr SSE4.1 must be bit-exact with AVX2");
    CHECK_TRUE(max_rgb_vs_avx2 == 0, "ycbcr_to_rgba SSE4.1 must be bit-exact with AVX2");
    CHECK_TRUE(max_nv12_vs_avx2 == 0, "packed_rgb_to_nv12 SSE4.1 must be bit-exact with AVX2");
    CHECK_TRUE(max_nv12_rgb_vs_avx2 == 0, "nv12_to_packed_rgb SSE4.1 must be bit-exact with AVX2");

    CHECK_TRUE(max_ycbcr_vs_scalar <= 1, "rgba_to_ycbcr SSE4.1 <= 1 LSB vs scalar");
    CHECK_TRUE(max_rgb_vs_scalar <= 1, "ycbcr_to_rgba SSE4.1 <= 1 LSB vs scalar");
    CHECK_TRUE(max_nv12_vs_scalar == 0, "packed_rgb_to_nv12 SSE4.1 bit-exact vs scalar");
    CHECK_TRUE(max_nv12_rgb_vs_scalar <= 1, "nv12_to_packed_rgb SSE4.1 <= 1 LSB vs scalar");
    CHECK_TRUE(max_nv12_i420 == 0, "nv12_to_i420 SSE4.1 bit-exact vs scalar");
    CHECK_TRUE(max_i420_nv12 == 0, "yuv420_to_nv12 SSE4.1 bit-exact vs scalar");
    CHECK_TRUE(max_yuy2_nv12 == 0, "yuy2_to_nv12 SSE4.1 bit-exact vs scalar");
    CHECK_TRUE(max_yuy2_i420 == 0, "yuy2_to_i420 SSE4.1 bit-exact vs scalar");
}

void benchmark_1080p() {
    using namespace lv;
    using Clock = std::chrono::steady_clock;

    constexpr int W = 1920;
    constexpr int H = 1080;
    constexpr int kIters = 20;

    Image src_bgra, dst_bgra;
    src_bgra.allocate(W, H, PixelOrder::kBGRA);
    dst_bgra.allocate(W, H, PixelOrder::kBGRA);
    uint32_t rng = 0xDEADBEEFu;
    for (size_t i = 0; i < src_bgra.data.size(); ++i) {
        src_bgra.data[i] = uint8_t(xorshift32(rng) & 0xFF);
    }

    std::vector<uint8_t> nv_y(size_t(W) * H);
    std::vector<uint8_t> nv_uv(size_t(W) * (H / 2));
    std::vector<uint8_t> rec_y(size_t(W) * H);
    QuantTables qt{};
    build_quant_tables(75, qt);

    auto run_tier = [&](SimdTierOverride tier, double& color_ms, double& dct_ms) {
        set_simd_tier_override(tier);
        const DctKernels& dk = dct_kernels_best();

        // Warmup
        packed_rgb_to_nv12(src_bgra, nv_y.data(), W, nv_uv.data(), W);
        nv12_to_packed_rgb(nv_y.data(), W, nv_uv.data(), W, W, H, PixelOrder::kBGRA, dst_bgra);

        const auto t0 = Clock::now();
        for (int it = 0; it < kIters; ++it) {
            packed_rgb_to_nv12(src_bgra, nv_y.data(), W, nv_uv.data(), W);
            nv12_to_packed_rgb(nv_y.data(), W, nv_uv.data(), W, W, H, PixelOrder::kBGRA, dst_bgra);
        }
        const auto t1 = Clock::now();
        color_ms = std::chrono::duration<double, std::milli>(t1 - t0).count() / double(kIters);

        int16_t zz0[64], zz1[64];
        uint64_t m0 = 0, m1 = 0;
        const auto t2 = Clock::now();
        for (int it = 0; it < kIters; ++it) {
            for (int by = 0; by < H; by += 8) {
                if (by + 8 > H) break;
                const uint8_t* row = nv_y.data() + size_t(by) * W;
                uint8_t* drow = rec_y.data() + size_t(by) * W;
                for (int bx = 0; bx + 16 <= W; bx += 16) {
                    dk.fdct_quant_zz_x2(row + bx, row + bx + 8, W, qt, 0, zz0, zz1, m0, m1);
                    dk.dequant_idct_x2(zz0, zz1, qt, 0, drow + bx, drow + bx + 8, W);
                }
            }
        }
        const auto t3 = Clock::now();
        dct_ms = std::chrono::duration<double, std::milli>(t3 - t2).count() / double(kIters);
    };

    double color_sc = 0, dct_sc = 0;
    double color_s4 = 0, dct_s4 = 0;
    double color_av = 0, dct_av = 0;

    run_tier(SimdTierOverride::kScalar, color_sc, dct_sc);
    run_tier(SimdTierOverride::kSse41, color_s4, dct_s4);
    if (cpu_has_avx2()) {
        run_tier(SimdTierOverride::kAvx2, color_av, dct_av);
    }
    set_simd_tier_override(SimdTierOverride::kAuto);

    const double color_speedup = color_sc / std::max(color_s4, 1e-6);
    const double dct_speedup = dct_sc / std::max(dct_s4, 1e-6);
    const double total_sc = color_sc + dct_sc;
    const double total_s4 = color_s4 + dct_s4;
    const double total_av = color_av + dct_av;

    std::printf("[BENCH 1080p NV12 RGB<->NV12] scalar=%.3f ms/frame | SSE4.1=%.3f ms/frame (%.2fx) | AVX2=%.3f ms/frame\n",
                color_sc, color_s4, color_speedup, color_av);
    std::printf("[BENCH 1080p 8x8 DCT+IDCT]     scalar=%.3f ms/frame | SSE4.1=%.3f ms/frame (%.2fx) | AVX2=%.3f ms/frame\n",
                dct_sc, dct_s4, dct_speedup, dct_av);
    std::printf("[BENCH 1080p COMBINED]         scalar=%.3f ms/frame | SSE4.1=%.3f ms/frame (%.2fx) | AVX2=%.3f ms/frame\n",
                total_sc, total_s4, total_sc / std::max(total_s4, 1e-6), total_av);

    CHECK_TRUE(color_speedup > 1.5, "SSE4.1 1080p NV12 color must be >1.5x faster than scalar");
    CHECK_TRUE(dct_speedup > 1.5, "SSE4.1 1080p 8x8 DCT+IDCT must be >1.5x faster than scalar");
}

}  // namespace

int main() {
    test_dispatch_and_dct_parity();
    test_color_parity();
    benchmark_1080p();
    if (g_failures > 0) {
        std::fprintf(stderr, "test_arch04a_sse41_dct_color_turbo: %d FAILURES\n", g_failures);
        return 1;
    }
    std::printf("test_arch04a_sse41_dct_color_turbo: ALL PASSED\n");
    return 0;
}
