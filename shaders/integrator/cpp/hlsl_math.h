#pragma once

// The HLSL vector types and intrinsics used by code shared between C++ and
// HLSL (shaders/integrator), with HLSL semantics. C++ only.

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

using uint = uint32_t;

// shaders/integrator/types.h: sobol4 from byte tables (the same points).
#define PRISM_SOBOL_BYTE_TABLES 1

// shaders/integrator: functions the compiler must expand in place (HLSL: inline).
#if defined(_MSC_VER)
#define PRISM_FORCEINLINE __forceinline
#else
#define PRISM_FORCEINLINE inline __attribute__((always_inline))
#endif
// shaders/integrator: a loop the compiler must not unroll (HLSL: [loop]).
#define PRISM_LOOP

struct float2 {
    float x = 0, y = 0;
    float2() = default;
    float2(float v) : x(v), y(v) {}
    float2(float x_, float y_) : x(x_), y(y_) {}
};

struct float3 {
    float x = 0, y = 0, z = 0;
    float3() = default;
    float3(float v) : x(v), y(v), z(v) {}
    float3(float x_, float y_, float z_) : x(x_), y(y_), z(z_) {}
};

struct float4 {
    float x = 0, y = 0, z = 0, w = 0;
    float4() = default;
    float4(float v) : x(v), y(v), z(v), w(v) {}
    float4(float x_, float y_, float z_, float w_) : x(x_), y(y_), z(z_), w(w_) {}
    float4(float3 v, float w_) : x(v.x), y(v.y), z(v.z), w(w_) {}
};

struct uint4 {
    uint x = 0, y = 0, z = 0, w = 0;
};

inline float2 operator+(float2 a, float2 b) { return {a.x + b.x, a.y + b.y}; }
inline float2 operator-(float2 a, float2 b) { return {a.x - b.x, a.y - b.y}; }
inline float2 operator*(float2 a, float2 b) { return {a.x * b.x, a.y * b.y}; }

inline float3 operator+(float3 a, float3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline float3 operator-(float3 a, float3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline float3 operator*(float3 a, float3 b) { return {a.x * b.x, a.y * b.y, a.z * b.z}; }
inline float3 operator/(float3 a, float3 b) { return {a.x / b.x, a.y / b.y, a.z / b.z}; }
inline float3 operator-(float3 a) { return {-a.x, -a.y, -a.z}; }
inline float3& operator+=(float3& a, float3 b) { return a = a + b; }
inline float3& operator-=(float3& a, float3 b) { return a = a - b; }
inline float3& operator*=(float3& a, float3 b) { return a = a * b; }
inline float3& operator/=(float3& a, float3 b) { return a = a / b; }

inline float4 operator+(float4 a, float4 b) { return {a.x + b.x, a.y + b.y, a.z + b.z, a.w + b.w}; }
inline float4 operator-(float4 a, float4 b) { return {a.x - b.x, a.y - b.y, a.z - b.z, a.w - b.w}; }
inline float4 operator*(float4 a, float4 b) { return {a.x * b.x, a.y * b.y, a.z * b.z, a.w * b.w}; }
inline float4 operator/(float4 a, float4 b) { return {a.x / b.x, a.y / b.y, a.z / b.z, a.w / b.w}; }

inline float dot(float2 a, float2 b) { return a.x * b.x + a.y * b.y; }
inline float dot(float3 a, float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float3 cross(float3 a, float3 b)
{
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float length(float3 a) { return std::sqrt(dot(a, a)); }
inline float3 normalize(float3 a) { return a / float3(length(a)); }

using std::abs;
// isfinite: the global one from <cmath> has HLSL semantics. MSVC's is a call
// into the C runtime, so the shared code gets an inline overload there.
// libstdc++'s <cmath> declares it only in std, so bring that one in.
#if defined(_MSC_VER) && !defined(__clang__)
inline bool isfinite(float v) { return (std::bit_cast<uint32_t>(v) & 0x7f800000u) != 0x7f800000u; }
#elif defined(__GLIBCXX__)
using std::isfinite;
#endif
using std::acos;
using std::atan2;
using std::cos;
using std::exp;
using std::exp2;
using std::log;
using std::log2;
using std::floor;
using std::pow;
using std::round;
using std::sin;
using std::sqrt;
using std::tan;
using std::trunc;

// fmin and fmax (the operand that is a number when the other is not), inline:
// the C runtime's are calls, a measurable share of the CPU device's time.
inline float min(float a, float b) { return (a < b || b != b) ? a : b; }
inline float max(float a, float b) { return (a > b || b != b) ? a : b; }
inline int min(int a, int b) { return std::min(a, b); }
inline int max(int a, int b) { return std::max(a, b); }
inline uint min(uint a, uint b) { return std::min(a, b); }
inline uint max(uint a, uint b) { return std::max(a, b); }
inline float3 min(float3 a, float3 b) { return {min(a.x, b.x), min(a.y, b.y), min(a.z, b.z)}; }
inline float clamp(float v, float lo, float hi) { return std::min(std::max(v, lo), hi); }
inline float saturate(float v) { return clamp(v, 0.0f, 1.0f); }
// Not lerp: libstdc++'s <math.h> exports std::lerp globally, which rounds differently.
inline float lerpScalar(float a, float b, float t) { return a + (b - a) * t; }
inline float3 exp(float3 v) { return {std::exp(v.x), std::exp(v.y), std::exp(v.z)}; }
inline float frac(float v) { return v - std::floor(v); }
inline float asfloat(uint v) { return std::bit_cast<float>(v); }
inline uint asuint(float v) { return std::bit_cast<uint>(v); }
