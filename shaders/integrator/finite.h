#pragma once

// isfinite, isinf and isnan on the bits of a value, for SPIR-V. Without the
// execution mode SignedZeroInfNanPreserve a Vulkan driver may assume that no
// float operation sees a NaN or an infinity, and so drop the float tests;
// integer operations stay. The answers are the same for every bit pattern.
// C++ and DXIL keep their own functions. A shader that asks for the
// execution mode (preview_filter.hlsl) does not need this file.
#if defined(__HLSL_VERSION) && defined(__spirv__)
#define PRISM_FINITE_BITS(T, B)                                               \
    B prism_isfinite(T v) { return (asuint(v) & 0x7fffffffu) < 0x7f800000u; } \
    B prism_isinf(T v) { return (asuint(v) & 0x7fffffffu) == 0x7f800000u; }   \
    B prism_isnan(T v) { return (asuint(v) & 0x7fffffffu) > 0x7f800000u; }
PRISM_FINITE_BITS(float, bool)
PRISM_FINITE_BITS(float2, bool2)
PRISM_FINITE_BITS(float3, bool3)
PRISM_FINITE_BITS(float4, bool4)
#undef PRISM_FINITE_BITS
#define isfinite prism_isfinite
#define isinf prism_isinf
#define isnan prism_isnan
#endif
