// Typed loads and stores of the GPU scene records, on the resource handles of
// the device (metal/resources.hlsl or vulkan/resources.hlsl).

#pragma once

GpuFrame gpu_frame() { return frameBuffer()[0]; }
float3 gpu_position(uint v)
{
    StructuredBuffer<float> b = positionsBuffer();
    return float3(b[3u * v], b[3u * v + 1u], b[3u * v + 2u]);
}
// The attributes of vertex `v` (an index into the positions) of triangle
// prototype `proto`; zero where the prototype stores none (kAttributeAbsent).
float3 gpu_vertex_normal(GpuPrototype proto, uint v)
{
    // One normal per vertex, beside the positions (attributes.x == info.y).
    const uint i = v;
    StructuredBuffer<float> b = normalsBuffer();
    return float3(b[3u * i], b[3u * i + 1u], b[3u * i + 2u]);
}
float2 gpu_texcoord(GpuPrototype proto, uint v)
{
    if (proto.attributes.y == kAttributeAbsent) return (float2)0.0f;
    const uint i = proto.attributes.y + (v - proto.info.y);
    StructuredBuffer<float> b = texcoordsBuffer();
    return float2(b[2u * i], b[2u * i + 1u]);
}
float4 gpu_tangent(GpuPrototype proto, uint v)
{
    if (proto.attributes.z == kAttributeAbsent) return (float4)0.0f;
    const uint i = proto.attributes.z + (v - proto.info.y);
    StructuredBuffer<float> b = tangentsBuffer();
    return float4(b[4u * i], b[4u * i + 1u], b[4u * i + 2u], b[4u * i + 3u]);
}
uint gpu_index(uint i) { return indicesBuffer()[i]; }
GpuPrototype gpu_prototype(uint i) { return prototypesBuffer()[i]; }
GpuInstance gpu_instance(uint i) { return instancesBuffer()[i]; }
uint gpu_primitive_material(uint i) { return primitiveMaterialsBuffer()[i]; }
GpuMaterial gpu_material(uint i) { return materialsBuffer()[i]; }
GpuLegacyTexture gpu_legacy_texture(uint i) { return legacyTexturesBuffer()[i]; }
float4 gpu_sphere(uint i) { return spheresBuffer()[i]; }
GpuEnvironment gpu_environment(uint i) { return environmentBuffer()[i]; }
uint gpu_environment_count() { return max(1u, gpu_frame().lights.z); }
float gpu_env_texel_pdf(uint i) { return envTexelPdfBuffer()[i]; }
uint gpu_env_row_start(uint i) { return envRowStartBuffer()[i]; }
uint gpu_env_column_start(uint i) { return envColumnStartBuffer()[i]; }
LightRecord gpu_light(uint i) { return lightsBuffer()[i]; }
float4 gpu_light_alias(uint i) { return lightAliasBuffer()[i]; }
float gpu_primvar_value(uint i) { return primvarValuesBuffer()[i]; }
GpuPrimvar gpu_primvar(uint i) { return primvarDirectoryBuffer()[i]; }
uint gpu_argblock_word(uint i) { return argumentBlocksBuffer()[i]; }
uint gpu_rodata_word(uint i) { return roDataBuffer()[i]; }
GpuMdlTexture gpu_mdl_texture(uint i) { return mdlTexturesBuffer()[i]; }
uint gpu_mdl_texture_count() { return gpu_frame().counts.x; }
uint gpu_mdl_tile(uint i) { return mdlTilesBuffer()[i]; }
float gpu_bsdf_data(uint i) { return bsdfDataBuffer()[i]; }
GpuImage gpu_image(uint i) { return imagesBuffer()[i]; }
uint gpu_pixel(uint i) { return pixelsBuffer()[i]; }

uint gpu_load_rng(uint pixel) { return rngBuffer()[pixel]; }
void gpu_store_rng(uint pixel, uint value)
{
    RWStructuredBuffer<uint> b = rngBuffer();
    b[pixel] = value;
}
#if PRISM_FEATURE_CAUSTIC_PASS
// The caustic pass's film (kModeCaustic): per pixel and colour channel an
// unsigned 64-bit sum in fixed point (2^-24), as two 32-bit words (low,
// high), in the RNG buffer from word `base` on. Metal has no 64-bit atomic
// add: the low word's add returns the value before it, and a carry out of
// it goes into the high word with the value's own high part. Integer sums
// do not depend on the order of the adds, so the film is the same from run
// to run. Values are rounded up or down at random in proportion (u), so the
// rounding adds no bias; negative or non-finite values are dropped.
void gpu_caustic_add(uint index, uint lo, uint hi)
{
    RWStructuredBuffer<uint> b = rngBuffer();
    uint before;
    InterlockedAdd(b[index], lo, before);
    const uint carry = before + lo < before ? 1u : 0u;
    if (hi + carry != 0u) InterlockedAdd(b[index + 1u], hi + carry);
}
void gpu_caustic_splat(uint base, uint pixel, float3 value, float u)
{
    const float c[3] = {value.x, value.y, value.z};
    for (uint k = 0u; k < 3u; ++k) {
        const float v = c[k] * 16777216.0f;
        if (!(v > 0.0f) || !(v < 7.0e16f)) continue;
        float q = floor(v);
        if (u < v - q) q += 1.0f;
        const float high = floor(q * (1.0f / 4294967296.0f));
        gpu_caustic_add(base + 6u * pixel + 2u * k, uint(q - high * 4294967296.0f), uint(high));
    }
}
// A film sum (low, high words; 2^-24 fixed point) as the nearest float,
// ties to even: the value the host computed through a double (exact below
// 2^53 units).
float gpu_caustic_value(uint lo, uint hi)
{
    const uint bits = hi != 0u ? 33u + firstbithigh(hi) : (lo != 0u ? 1u + firstbithigh(lo) : 0u);
    if (bits <= 24u) return float(lo) * (1.0f / 16777216.0f);
    // The top 24 bits, the remainder below them and its halfway point.
    const uint e = bits - 24u;
    uint m, remHi, remLo, halfHi, halfLo;
    if (e >= 32u) {
        m = hi >> (e - 32u);
        remHi = e == 32u ? 0u : hi & ((1u << (e - 32u)) - 1u);
        remLo = lo;
        halfHi = e == 32u ? 0u : 1u << (e - 33u);
        halfLo = e == 32u ? 0x80000000u : 0u;
    } else {
        m = (lo >> e) | (hi << (32u - e));
        remHi = 0u;
        remLo = lo & ((1u << e) - 1u);
        halfHi = 0u;
        halfLo = 1u << (e - 1u);
    }
    const bool above = remHi > halfHi || (remHi == halfHi && remLo > halfLo);
    const bool tie = remHi == halfHi && remLo == halfLo;
    if (above || (tie && (m & 1u) != 0u)) m += 1u;
    // m * 2^(e - 24), exactly (a power of two within the normal range).
    return float(m) * asfloat((127u + e - 24u) << 23);
}
// Adds listed pixel `pixel`'s film into its sums (gpu_accumulate's layout,
// the colour only) and clears it for the next round.
// The resolve adds the film of one sample index, clamped as the path
// tracer's sample is (causticClampSample), to the pixel's sums.
void gpu_caustic_resolve(uint base, uint pixel, bool even, float sampleClamp, float exposureScale)
{
    RWStructuredBuffer<uint> film = rngBuffer();
    float3 value;
    for (uint k = 0u; k < 3u; ++k) {
        const uint index = base + 6u * pixel + 2u * k;
        value[k] = gpu_caustic_value(film[index], film[index + 1u]);
        film[index] = 0u;
        film[index + 1u] = 0u;
    }
    value = causticClampSample(value, sampleClamp, exposureScale);
    RWStructuredBuffer<float4> b = accumulationBuffer();
    float4 sum = b[2u * pixel];
    sum.xyz = sum.xyz + value;
    b[2u * pixel] = sum;
    if (even) {
        float4 evenSum = b[2u * pixel + 1u];
        evenSum.xyz = evenSum.xyz + value;
        b[2u * pixel + 1u] = evenSum;
    }
}
#endif

// Preview pixel-center hits for geometric outputs, three entries per pixel
// in the accumulation buffer (unused by previews otherwise).
// Three planes of `count` entries, so each store of a SIMD group is
// contiguous: the buffer is host memory, written over the bus on discrete GPUs.
void gpu_store_primary_hit(uint pixel, uint count, SurfaceHit hit)
{
    RWStructuredBuffer<float4> b = accumulationBuffer();
    b[pixel] = float4(hit.p, hit.valid ? 1.0f : 0.0f);
    b[count + pixel] = float4(hit.n, 0.0f);
    b[2u * count + pixel] = float4(hit.u, hit.v, asfloat(hit.instance), asfloat(hit.primitive));
}

void gpu_store_output(uint index, float4 value)
{
    RWStructuredBuffer<float4> b = outputBuffer();
    b[index] = value;
}
// Two entries per pixel: the sum of all samples (with their coverage in w)
// and of the even-numbered ones (the adaptive sampling error estimate; their
// coverage only where it is noisy too: SceneManager::noisyCoverage).
void gpu_accumulate(uint pixel, float3 value, float coverage, bool even)
{
    RWStructuredBuffer<float4> b = accumulationBuffer();
    b[2u * pixel] = b[2u * pixel] + float4(value, coverage);
#if PRISM_FEATURE_SHADOW_CATCHER || PRISM_FEATURE_TRANSPARENT_BACKGROUND
    if (even) b[2u * pixel + 1u] = b[2u * pixel + 1u] + float4(value, coverage);
#else
    if (even) b[2u * pixel + 1u] = b[2u * pixel + 1u] + float4(value, 0.0f);
#endif
}
#if PRISM_FEATURE_TRANSPARENT_BACKGROUND
// What gets through to a transparent background (kFrameTransparentBackground):
// one entry per slot after all others, added up here in image mode.
void gpu_accumulate_through(uint index, float3 through)
{
    RWStructuredBuffer<float4> b = accumulationBuffer();
    b[index] = b[index] + float4(through, 0.0f);
}
#endif

#if PRISM_LIGHT_AOVS
// Light AOVs (kFrameLightAovs): four entries per slot (albedo, diffuse,
// specular, emission; the denoising normal's x, y, z in the w of the first
// three) after `base` entries, in the output buffer (one sample) or added up
// in the accumulation buffer (image mode, after its 2 * pixels colour sums).
// With `guides` (kFrameGuidesOnly, denoising without light AOV outputs): two
// planes of `count` entries, the albedo and the normal's x, then the normal's
// y and z. Planes keep each store of a SIMD group contiguous, which matters
// for host memory written over the bus (as gpu_store_primary_hit), which two
// interleaved entries per slot would split.
void gpu_store_aovs(uint base, uint slot, uint count, LightAovSample a, bool guides)
{
    RWStructuredBuffer<float4> b = outputBuffer();
    if (guides) {
        b[base + slot] = float4(a.albedo, a.normal.x);
        b[base + count + slot] = float4(a.normal.y, a.normal.z, 0.0f, 0.0f);
        return;
    }
    b[base + 4u * slot] = float4(a.albedo, a.normal.x);
    b[base + 4u * slot + 1u] = float4(a.diffuse, a.normal.y);
    b[base + 4u * slot + 2u] = float4(a.specular, a.normal.z);
    b[base + 4u * slot + 3u] = float4(a.emission, 0.0f);
}
void gpu_accumulate_aovs(uint base, uint pixel, uint count, LightAovSample a, bool guides)
{
    RWStructuredBuffer<float4> b = accumulationBuffer();
    if (guides) {
        const uint i = base + pixel;
        b[i] = b[i] + float4(a.albedo, a.normal.x);
        b[i + count] = b[i + count] + float4(a.normal.y, a.normal.z, 0.0f, 0.0f);
        return;
    }
    const uint i = base + 4u * pixel;
    b[i] = b[i] + float4(a.albedo, a.normal.x);
    b[i + 1u] = b[i + 1u] + float4(a.diffuse, a.normal.y);
    b[i + 2u] = b[i + 2u] + float4(a.specular, a.normal.z);
    b[i + 3u] = b[i + 3u] + float4(a.emission, 0.0f);
}
#endif

#ifdef PRISM_TEXTURE_STREAMING
// Texture feedback of this thread's lookups (kFrameTextureFeedback; a
// subset of pixels): each lookup adds the path's weight to the histogram
// bin of the level it asks for, so the host can leave out levels only paths
// of negligible contribution ask for. The weight is the path throughput's
// largest component, clamped to 1, in 1/256 (gpu_backend: pathWeight). The
// callables get both from their caller (kMaterialCallFeedback).
static uint g_prism_feedback = 0u;
static uint g_prism_feedback_weight = 256u;
static const uint kFeedbackLevels = 16u; // histogram bins per image

void gpu_texture_request(uint image, uint level)
{
#if PRISM_FEATURE_TEXTURE_FEEDBACK
    if (g_prism_feedback == 0u || g_prism_feedback_weight == 0u) return;
    RWStructuredBuffer<uint> b = textureFeedbackBuffer();
    InterlockedAdd(b[image * kFeedbackLevels + min(level, kFeedbackLevels - 1u)], g_prism_feedback_weight);
#endif
}

// The finest level a 16x anisotropic trilinear lookup with these gradients
// (in normalized coordinates) reads: Vulkan's LOD rule, lambda =
// log2(major / N) with N = min(ceil(major / minor), 16) and the axes in
// level-0 texels, half a level finer for implementations' approximations.
void gpu_texture_feedback(uint image, float2 dx, float2 dy)
{
    const GpuImage img = gpu_image(image);
    const float2 size = float2(float(img.info.x), float(img.info.y));
    const float a = length(dx * size);
    const float b = length(dy * size);
    const float major = max(a, b);
    const float minor = min(a, b);
    const float n = minor > 0.0f ? min(ceil(major / minor), 16.0f) : 16.0f;
    const float lambda = log2(major / n) - float(gpu_frame().streaming.y) / 16.0f; // margin, 1/16 levels
    const uint level = lambda >= 15.0f ? 15u : (lambda >= 1.0f ? uint(lambda) : 0u);
    gpu_texture_request(image, level);
}
#endif

// Top row first, in level-0 texels (read from the finest resident level).
float4 gpu_image_texel(uint image, int x, int y)
{
#ifdef PRISM_TEXTURE_STREAMING
    const uint level = gpu_image(image).info.w;
    gpu_texture_request(image, 0u);
    return imageTexture(image).Load(int3(x >> level, y >> level, 0));
#else
    return imageTexture(image).Load(int3(x, y, 0));
#endif
}

// Mipmapped anisotropic lookup; image coordinates start at the top-left.
// Samplers are indexed wrapS * 3 + wrapT (0 clamp, 1 repeat, 2 mirror).
// A streamed image holds only its resident levels, so the lookup's level
// of detail is clamped to them without a clamp operand.
float4 gpu_image_sample(uint image, float2 st, float2 dx, float2 dy, uint wrapS, uint wrapT)
{
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
    if (g_prism_feedback != 0u) gpu_texture_feedback(image, dx, dy);
#endif
    return imageTexture(image).SampleGrad(imageSampler(wrapS * 3u + wrapT), st, dx, dy);
}

#if PRISM_FEATURE_REFERENCE_TEXTURES
// The reference filter of material textures (prism:materials:gpuTextureFilter
// reference): the CPU texture system's lookup (OpenImageIO's anisotropic MIP
// filter, TextureService::lookup) in software, with the anisotropy limit
// both devices share.
// Derived from OpenImageIO 3.1's src/libtexture/texturesys.cpp, as
// src/texture/native_sampler.cpp:
// Copyright Contributors to the OpenImageIO project.
// SPDX-License-Identifier: Apache-2.0
// https://github.com/AcademySoftwareFoundation/OpenImageIO
static const float kTextureMaxAnisotropy = 16.0f;

// The filter ellipse of OpenImageIO's anisotropic lookup, from the
// derivatives in normalized coordinates (ellipse_axes, adjust_width and
// anisotropic_aspect with its default conservative filter): the axis
// lengths, the unit direction of the major axis and the aspect ratio. The minor eigenvalue is the squared Jacobian
// determinant over the major one, the same value without the cancellation of
// its difference form in single precision.
struct TextureEllipse {
    float major;
    float minor;
    float2 axis;
    float aspect;
};

// adjust_width's substitutes for degenerate derivatives: a tiny footprint
// for two, one orthogonal to the other for one.
void gpu_texture_derivatives(inout float2 dx, inout float2 dy)
{
    const float eps = 1.0e-8f;
    const float eps2 = eps * eps;
    const float dxlen2 = dot(dx, dx);
    const float dylen2 = dot(dy, dy);
    if (dxlen2 < eps2) {
        if (dylen2 < eps2) {
            dx = float2(eps, 0.0f);
            dy = float2(0.0f, eps);
        } else {
            dx = float2(dy.y, -dy.x) * (eps / sqrt(dylen2));
        }
    } else if (dylen2 < eps2) {
        dy = float2(-dx.y, dx.x) * (eps / sqrt(dxlen2));
    }
}

// The values behind the filter's integer choices (the probe count, the MIP
// levels) are `precise`: a fused multiply-add or an approximate division,
// which fast-math compilers may substitute, moves them by an ulp, and near a
// threshold that changes the choice and so the filtered value. The CPU's
// lookup rounds every operation separately.
TextureEllipse gpu_texture_ellipse(float2 dx, float2 dy)
{
    gpu_texture_derivatives(dx, dy);
    precise const float a = dx.y * dx.y + dy.y * dy.y;
    precise const float b = -2.0f * (dx.x * dx.y + dy.x * dy.y);
    precise const float c = dx.x * dx.x + dy.x * dy.x;
    precise const float cMajor = (a + c + sqrt((a - c) * (a - c) + b * b)) * 0.5f;
    precise const float determinant = dx.x * dy.y - dy.x * dx.y;
    precise const float aMinor = cMajor > 0.0f ? determinant * determinant / cMajor : 0.0f;
    precise float major = min(sqrt(max(cMajor, 0.0f)), 1000.0f);
    precise float minor = min(sqrt(max(aMinor, 0.0f)), 1000.0f);
    TextureEllipse e;
    // The major eigenvector of the footprint's covariance [[c, -b/2], [-b/2, a]]
    // (OpenImageIO's angle atan2(b, a - c) / 2 + pi / 2), from whichever of its
    // two expressions is better conditioned.
    const float2 v0 = float2(cMajor - a, -0.5f * b);
    const float2 v1 = float2(-0.5f * b, cMajor - c);
    const float2 v = dot(v0, v0) >= dot(v1, v1) ? v0 : v1;
    const float vlen2 = dot(v, v);
    e.axis = vlen2 > 0.0f ? v * rsqrt(vlen2) : float2(1.0f, 0.0f);
    precise float aspect = minor > 0.0f ? clamp(major / minor, 1.0f, 1.0e6f) : 1.0e6f;
    if (aspect > kTextureMaxAnisotropy) {
        aspect = kTextureMaxAnisotropy;
        major = 0.5f * (major + minor * kTextureMaxAnisotropy);
        minor = major / kTextureMaxAnisotropy;
    }
    e.major = major;
    e.minor = minor;
    e.aspect = aspect;
    return e;
}

uint gpu_image_level_size(uint size, uint level) { return max(1u, size >> level); }

// The two MIP levels OpenImageIO blends and the weight of the coarser one
// (compute_miplevels): the first level m whose smaller side s_m makes the
// minor axis at most one texel wide, blended with m - 1 by 2 * minor * s_m - 1;
// a footprint finer than level 0 reads level 0 alone, which may re-clamp the
// aspect ratio. OpenImageIO searches the levels in turn; with S the smaller
// side of level 0, s_m = max(1, S >> m) <= 1 / minor first holds at the
// smallest m with 2^m > S / (floor(1 / minor) + 1) (integer division), so the
// level is found from the highest bit of that quotient.
void gpu_texture_levels(GpuImage img, inout TextureEllipse e, out uint level0, out uint level1, out float blend)
{
    const uint side = max(min(img.info.x, img.info.y), 1u);
    const uint levels = firstbithigh(max(max(img.info.x, img.info.y), 1u)) + 1u;
    level0 = levels - 1u;
    level1 = levels - 1u;
    blend = 0.0f;
    if (e.minor * float(side) <= 1.0f) {
        level0 = 0u;
        level1 = 0u;
        const float r = float(max(img.info.x, img.info.y));
        if (e.minor * r < 0.5f) e.aspect = clamp(e.major * r * 2.0f, 1.0f, kTextureMaxAnisotropy);
        return;
    }
    if (!(e.minor <= 1.0f)) return; // wider than a texel at every level: the coarsest
    precise const float inverseMinor = 1.0f / e.minor;
    const uint m = firstbithigh(side / (uint(inverseMinor) + 1u)) + 1u;
    if (m >= levels) return;
    level0 = m - 1u;
    level1 = m;
    precise const float coarse = 2.0f * e.minor * float(gpu_image_level_size(side, m)) - 1.0f;
    blend = clamp(coarse, 0.0f, 1.0f);
}

// OpenImageIO's texel wrap of an integer coordinate: clamp, periodic or
// mirror (the samplers' wrap index 0, 1, 2).
int gpu_texel_wrap(int x, int size, uint mode)
{
    if (mode == 1u) {
        x %= size;
        return x < 0 ? x + size : x;
    }
    if (mode == 2u) {
        x = x < 0 ? -x - 1 : x;
        const int cell = x / size;
        x -= cell * size;
        return (cell & 1) != 0 ? size - 1 - x : x;
    }
    return clamp(x, 0, size - 1);
}

// A bilinear probe of `level` (absolute), as OpenImageIO's sample_bilinear
// reads it: texel centres at (i + 0.5) / size.
float4 gpu_image_bilinear(uint image, GpuImage img, uint level, float2 st, uint wrapS, uint wrapT)
{
    const int w = int(gpu_image_level_size(img.info.x, level));
    const int h = int(gpu_image_level_size(img.info.y, level));
    const float x = st.x * float(w) - 0.5f;
    const float y = st.y * float(h) - 0.5f;
    const float fx = floor(x);
    const float fy = floor(y);
    const float sfrac = x - fx;
    const float tfrac = y - fy;
    const int x0 = gpu_texel_wrap(int(fx), w, wrapS);
    const int x1 = gpu_texel_wrap(int(fx) + 1, w, wrapS);
    const int y0 = gpu_texel_wrap(int(fy), h, wrapT);
    const int y1 = gpu_texel_wrap(int(fy) + 1, h, wrapT);
    const int mip = int(level) - int(img.info.w);
    const float4 t00 = imageTexture(image).Load(int3(x0, y0, mip));
    const float4 t01 = imageTexture(image).Load(int3(x1, y0, mip));
    const float4 t10 = imageTexture(image).Load(int3(x0, y1, mip));
    const float4 t11 = imageTexture(image).Load(int3(x1, y1, mip));
    return lerp(lerp(t00, t01, sfrac), lerp(t10, t11, sfrac), tfrac);
}

// OpenImageIO's probes of one level along the major axis (texture_lookup,
// compute_ellipse_sampling): 2 * aspect - 1 of them, Gaussian weights.
float4 gpu_image_probes(uint image, GpuImage img, uint level, float2 st, TextureEllipse e, uint wrapS,
                        uint wrapT)
{
    const int n = max(1, int(2.0f * e.aspect - 1.0f));
    if (n == 1) return gpu_image_bilinear(image, img, level, st, wrapS, wrapT);
    const float span = 2.0f * (e.major - e.minor);
    const float2 step = e.axis * (0.5f * span);
    if (n == 2)
        return 0.5f * gpu_image_bilinear(image, img, level, st - 0.5f * step, wrapS, wrapT) +
               0.5f * gpu_image_bilinear(image, img, level, st + 0.5f * step, wrapS, wrapT);
    const float inverse = 1.0f / float(n);
    const float scale = e.major / span;
    float sum = 0.0f;
    for (int i = 0; i < n; ++i) {
        const float x = (2.0f * (float(i) + 0.5f) * inverse - 1.0f) * scale;
        sum += exp(-2.0f * x * x);
    }
    float4 result = (float4)0.0f;
    for (int j = 0; j < n; ++j) {
        const float p = 2.0f * (float(j) + 0.5f) * inverse - 1.0f;
        const float x = p * scale;
        result += (exp(-2.0f * x * x) / sum) * gpu_image_bilinear(image, img, level, st + p * step, wrapS, wrapT);
    }
    return result;
}

// The reference filter (kFrameReferenceTextures): OpenImageIO's anisotropic
// lookup in software, on the same MIP levels. A streamed image's levels
// finer than its resident ones read the finest resident level.
float4 gpu_image_reference(uint image, float2 st, float2 dx, float2 dy, uint wrapS, uint wrapT)
{
    const GpuImage img = gpu_image(image);
    TextureEllipse e = gpu_texture_ellipse(dx, dy);
    uint level0;
    uint level1;
    float blend;
    gpu_texture_levels(img, e, level0, level1, blend);
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
    if (g_prism_feedback != 0u) gpu_texture_request(image, blend < 1.0f ? level0 : level1);
#endif
    level0 = max(level0, img.info.w);
    level1 = max(level1, img.info.w);
    float4 result = (float4)0.0f;
    if (blend < 1.0f) result += (1.0f - blend) * gpu_image_probes(image, img, level0, st, e, wrapS, wrapT);
    if (blend > 0.0f) result += blend * gpu_image_probes(image, img, level1, st, e, wrapS, wrapT);
    return result;
}

#endif // PRISM_FEATURE_REFERENCE_TEXTURES

// Filtered lookup of a material texture: the hardware sampler, or with
// kFrameReferenceTextures the CPU's filter in software. Kernels without the
// reference filter (PRISM_FEATURE_REFERENCE_TEXTURES 0: every scene that the
// sampler filters) call the sampler directly, the same code as before the
// reference filter existed.
#if PRISM_FEATURE_REFERENCE_TEXTURES
float4 gpu_image_filtered(uint image, float2 st, float2 dx, float2 dy, uint wrapS, uint wrapT)
{
    if ((gpu_frame().settings.z & kFrameReferenceTextures) != 0u)
        return gpu_image_reference(image, st, dx, dy, wrapS, wrapT);
    return gpu_image_sample(image, st, dx, dy, wrapS, wrapT);
}
#else
#define gpu_image_filtered gpu_image_sample
#endif

float hypot(float x, float y) { return sqrt(x * x + y * y); }
