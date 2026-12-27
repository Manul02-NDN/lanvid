#pragma once
// Runtime CPU feature detection for SIMD (x86 AVX2 / SSE4.2 / SSE4.1+SSSE3, ARM64 NEON) dispatch.

#include "common/common_ns.hpp"

namespace NET_COMMON_NS {

enum class SimdTierOverride : int {
    kAuto   = 0,  // Default: best supported by hardware (AVX2 -> SSE4.1 -> NEON -> scalar)
    kScalar = 1,  // Force pure scalar kernels
    kSse41  = 2,  // Force 128-bit SSE4.1/SSSE3 tier (disables AVX2 dispatch)
    kAvx2   = 3,  // Prefer AVX2 tier (if hardware supports AVX2)
};

bool cpu_has_sse41();            // x86 SSE4.1 (ECX bit 19) + SSSE3 (ECX bit 9)
bool cpu_has_sse42();            // x86 hardware CRC32C instructions
bool cpu_has_avx2();             // x86 CPU + OS support for AVX2 (YMM state enabled)
bool cpu_has_neon();             // ARM64 AdvSIMD / NEON (always true on aarch64)
void set_simd_disabled(bool d);  // force scalar kernels (benchmarks / --no-simd)
bool simd_enabled();             // !disabled && not overridden to scalar

void set_simd_tier_override(SimdTierOverride tier);
SimdTierOverride simd_tier_override();
bool simd_use_avx2();            // simd_enabled() && cpu_has_avx2() && override allows AVX2
bool simd_use_sse41();           // simd_enabled() && cpu_has_sse41() && override allows SSE4.1

}  // namespace NET_COMMON_NS
