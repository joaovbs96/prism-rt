// Images and legacy textures of the GPU backend (gpu_backend.hlsl, which
// includes this file), and the display primvars of the fallback material.

#pragma once

// ImageTexture::sample without a footprint: the nearest texel.
float4 gpu_image_nearest(uint image, float u, float v)
{
    GpuImage img = gpu_image_loaded(image);
    int i = int(abs(u - trunc(u)) * float(img.info.x - 1u));
    int j = int(abs(v - trunc(v)) * float(img.info.y - 1u));
    return gpu_image_texel(image, i, j);
}

// OIIO bilinear lookup at (s, t) with black outside the image.
float4 gpu_image_bilinear_black(uint image, float s, float t)
{
    GpuImage img = gpu_image_loaded(image);
    float x = s * float(img.info.x) - 0.5f;
    float y = t * float(img.info.y) - 0.5f;
    float fx = floor(x);
    float fy = floor(y);
    float ax = x - fx;
    float ay = y - fy;
    int x0 = int(fx);
    int y0 = int(fy);
    float4 result = float4(0.0f, 0.0f, 0.0f, 0.0f);
    for (int k = 0; k < 4; ++k) {
        int xi = x0 + (k & 1);
        int yi = y0 + (k >> 1);
        if (xi < 0 || yi < 0 || xi >= int(img.info.x) || yi >= int(img.info.y)) continue;
        float w = ((k & 1) != 0 ? ax : 1.0f - ax) * ((k >> 1) != 0 ? ay : 1.0f - ay);
        result += w * gpu_image_texel(image, xi, yi);
    }
    return result;
}

// Texture<T>::sample(u, v, p) (useFootprint false) or
// Texture<T>::sample(u, v, p, footprint).
float4 gpu_legacy_texture_sample(uint ref, float u, float v, bool useFootprint,
                                              TextureFootprint footprint)
{
    if (ref == kTextureNone) return float4(0.0f, 0.0f, 0.0f, 0.0f);
    GpuLegacyTexture tex = gpu_legacy_texture(ref);
    if (tex.info.x == kTextureValue) return tex.value;
    float4 value;
    if (!useFootprint || !footprint.filtered)
        value = gpu_image_nearest(tex.info.y, u, v);
    else
        value = gpu_image_filtered(tex.info.y, float2(u, v), float2(footprint.dudx, footprint.dvdx),
                                   float2(footprint.dudy, footprint.dvdy), 1u, 1u);
    if (tex.info.x == kTextureImageMix) value = value * tex.value;
    return value;
}

float3 gpu_texture3(uint ref, SurfaceHit hit, bool useFootprint)
{
    return gpu_xyz(gpu_legacy_texture_sample(ref, hit.u, hit.v, useFootprint, hit.texture_footprint));
}

float gpu_texture1(uint ref, SurfaceHit hit, bool useFootprint)
{
    return gpu_legacy_texture_sample(ref, hit.u, hit.v, useFootprint, hit.texture_footprint).x;
}

// A display primvar (role kPrimvarDisplayColor or kPrimvarDisplayOpacity) of
// the hit triangle (Mesh::interpolatePrimvar); false where its prototype has
// none.
bool gpu_display_primvar(SurfaceHit hit, uint role, out float4 value)
{
    value = float4(0.0f, 0.0f, 0.0f, 0.0f);
    if (hit.prototype == 0xffffffffu) return false;
    const GpuPrototype prototype = gpu_prototype(hit.prototype);
    for (uint i = 0u; i < prototype.info2.z; ++i) {
        const GpuPrimvar primvar = gpu_primvar(prototype.info2.y + i);
        if ((primvar.info.y & kPrimvarRoles) != role) continue;
        const uint components = primvar.info.y & kPrimvarComponents;
        const float w[3] = {1.0f - hit.bary_u - hit.bary_v, hit.bary_u, hit.bary_v};
        const uint vertices[3] = {hit.vertex0, hit.vertex1, hit.vertex2};
        float result[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        for (uint k = 0u; k < 3u; ++k) {
            const uint base = prototype.info2.w + (vertices[k] - prototype.info.y) * primvar.info.w + primvar.info.z;
            for (uint c = 0u; c < 4u; ++c)
                if (c < components) result[c] += w[k] * gpu_primvar_value(base + c);
        }
        value = float4(result[0], result[1], result[2], result[3]);
        return true;
    }
    return false;
}

// FallbackMaterial: the opacity and the colour at the hit.
float gpu_fallback_opacity(SurfaceHit hit, GpuMaterial material)
{
    float4 value;
    if ((material.info.w & kMaterialPrimvarOpacity) != 0u && gpu_display_primvar(hit, kPrimvarDisplayOpacity, value))
        return isfinite(value.x) ? clamp(value.x, 0.0f, 1.0f) : 1.0f;
    return material.params.x;
}

float3 gpu_fallback_color(SurfaceHit hit, GpuMaterial material, float3 color)
{
    float4 value;
    if ((material.info.w & kMaterialPrimvarColor) == 0u || !gpu_display_primvar(hit, kPrimvarDisplayColor, value))
        return color;
    const float3 authored = gpu_xyz(value);
    if ((material.info.w & kMaterialPrimvarColorMatrix) == 0u) return authored;
    return float3(dot(gpu_xyz(material.matrix0), authored), dot(gpu_xyz(material.matrix1), authored),
                  dot(gpu_xyz(material.matrix2), authored));
}
