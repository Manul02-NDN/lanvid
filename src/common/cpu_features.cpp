#include "common/cpu_features.hpp"

#include <atomic>
#include <cstdlib>
#include <cstring>

#if defined(_M_X64) || defined(__x86_64__) || defined(_M_IX86) || defined(__i386__)
#define NET_X86 1
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <cpuid.h>
#endif
#endif

#ifndef NET_SIMD_ENV_VAR
#define NET_SIMD_ENV_VAR "LV_SIMD"
#endif

namespace NET_COMMON_NS {

namespace {

#if NET_X86
void cpuid(int leaf, int sub, int out[4]) {
#if defined(_MSC_VER)
    __cpuidex(out, leaf, sub);
#else
    unsigned a, b, c, d;
    __cpuid_count(leaf, sub, a, b, c, d);
    out[0] = int(a); out[1] = int(b); out[2] = int(c); out[3] = int(d);
#endif
}

unsigned long long xgetbv0() {
#if defined(_MSC_VER)
    return _xgetbv(0);
#else
    unsigned eax, edx;
    __asm__ volatile("xgetbv" : "=a"(eax), "=d"(edx) : "c"(0));
    return (static_cast<unsigned long long>(edx) << 32) | eax;
#endif
}

bool detect_sse41() {
    int r[4];
    cpuid(0, 0, r);
    if (r[0] < 1) return false;
    cpuid(1, 0, r);
    const bool ssse3 = (r[2] & (1 << 9)) != 0;
    const bool sse41 = (r[2] & (1 << 19)) != 0;
    return ssse3 && sse41;
}

bool detect_sse42() {
    int r[4];
    cpuid(0, 0, r);
    if (r[0] < 1) return false;
    cpuid(1, 0, r);
    return (r[2] & (1 << 20)) != 0;
}

bool detect_avx2() {
    int r[4];
    cpuid(0, 0, r);
    if (r[0] < 7) return false;
    cpuid(1, 0, r);
    const bool osxsave = (r[2] & (1 << 27)) != 0;
    const bool avx = (r[2] & (1 << 28)) != 0;
    if (!osxsave || !avx) return false;
    if ((xgetbv0() & 0x6) != 0x6) return false;
    cpuid(7, 0, r);
    return (r[1] & (1 << 5)) != 0;
}
#else
bool detect_sse41() { return false; }
bool detect_sse42() { return false; }
bool detect_avx2() { return false; }
#endif

SimdTierOverride env_simd_override() {
    const char* v = std::getenv(NET_SIMD_ENV_VAR);
    if (!v) return SimdTierOverride::kAuto;
    if (std::strcmp(v, "scalar") == 0) return SimdTierOverride::kScalar;
    if (std::strcmp(v, "sse41") == 0 || std::strcmp(v, "sse4.1") == 0) return SimdTierOverride::kSse41;
    if (std::strcmp(v, "avx2") == 0) return SimdTierOverride::kAvx2;
    return SimdTierOverride::kAuto;
}

std::atomic<bool> g_disabled{false};
std::atomic<int> g_tier_override{static_cast<int>(SimdTierOverride::kAuto)};

}  // namespace

bool cpu_has_sse41() {
    static const bool has = detect_sse41();
    return has;
}

bool cpu_has_sse42() {
    static const bool has = detect_sse42();
    return has;
}

bool cpu_has_avx2() {
    static const bool has = detect_avx2();
    return has;
}

bool cpu_has_neon() {
#if defined(__aarch64__) || defined(_M_ARM64)
    return true;
#else
    return false;
#endif
}

void set_simd_disabled(bool d) { g_disabled.store(d, std::memory_order_relaxed); }

void set_simd_tier_override(SimdTierOverride tier) {
    g_tier_override.store(static_cast<int>(tier), std::memory_order_relaxed);
}

SimdTierOverride simd_tier_override() {
    const auto explicit_tier = static_cast<SimdTierOverride>(g_tier_override.load(std::memory_order_relaxed));
    if (explicit_tier != SimdTierOverride::kAuto) return explicit_tier;
    static const SimdTierOverride env_tier = env_simd_override();
    return env_tier;
}

bool simd_enabled() {
    if (g_disabled.load(std::memory_order_relaxed)) return false;
    return simd_tier_override() != SimdTierOverride::kScalar;
}

bool simd_use_avx2() {
    if (!simd_enabled() || !cpu_has_avx2()) return false;
    const auto tier = simd_tier_override();
    return tier == SimdTierOverride::kAuto || tier == SimdTierOverride::kAvx2;
}

bool simd_use_sse41() {
    if (!simd_enabled() || !cpu_has_sse41()) return false;
    const auto tier = simd_tier_override();
    return tier == SimdTierOverride::kAuto || tier == SimdTierOverride::kSse41;
}

}  // namespace NET_COMMON_NS
