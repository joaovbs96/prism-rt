// Environments of the GPU backend (gpu_backend.hlsl, which includes this
// file; scene/environment.h, scene/environment_cache.h): lat-long lookups and
// the dome's sampling distribution.

#pragma once

float3 gpu_row_transform(float4 r0, float4 r1, float4 r2, float3 v)
{
    return float3(dot(gpu_xyz(r0), v), dot(gpu_xyz(r1), v), dot(gpu_xyz(r2), v));
}

float3 gpu_env_to_local(GpuEnvironment env, float3 v)
{
    return gpu_row_transform(env.toLocal[0], env.toLocal[1], env.toLocal[2], v);
}

// LatLongS (environment.h): UsdLux's lat-long horizontal coordinate,
// atan2(x, -z) / 2pi in [0, 1) (longitude 0 = +Z at the image's centre).
float gpu_latlong_s(float3 d)
{
    float s = atan2(d.x, -d.z) / (2.0f * kPi);
    return s < 0.0f ? s + 1.0f : s;
}

// EnvironmentMap::lookupRadiance's probes and level. The two levels are read whole and blended
// here: anisotropic samplers differ in their probes and in how they blend levels.
float3 gpu_latlong_filtered(uint image, float2 st, float2 dx, float2 dy)
{
    const GpuImage img = gpu_image(image);
    const float2 size = float2(float(img.info.x), float(img.info.y));
    const float px = length(dx * size);
    const float py = length(dy * size);
    const float major = max(px, py);
    float lod = 0.0f;
    float2 axis = float2(0.0f, 0.0f);
    int probes = 1;
    if (major > 1.0f && isfinite(major)) {
        const float stretch = major / max(min(px, py), major / 16.0f);
        probes = int(clamp(ceil(stretch), 2.0f, 16.0f));
        lod = max(0.0f, log2(major / float(probes)));
        if (stretch < 1.5f) probes = 1;
        else axis = px >= py ? dx : dy;
    }
#if defined(PRISM_TEXTURE_STREAMING) && PRISM_FEATURE_TEXTURE_FEEDBACK
    if (g_prism_feedback != 0u) gpu_texture_request(image, uint(lod));
#endif
    lod = max(0.0f, lod - float(img.info.w));
    const float level = floor(lod);
    float3 sum = float3(0.0f, 0.0f, 0.0f);
    for (int i = 0; i < probes; ++i) {
        const float2 at = st + ((float(i) + 0.5f) / float(probes) - 0.5f) * axis;
        float3 probe = gpu_xyz(imageTexture(image).SampleLevel(imageSampler(3u), at, level));
        if (lod > level)
            probe = lerp(probe, gpu_xyz(imageTexture(image).SampleLevel(imageSampler(3u), at, level + 1.0f)), lod - level);
        sum += probe;
    }
    return sum / float(probes);
}

// EnvironmentMap::lookupRadiance: the radiance at the map's coordinates st
// with the footprint's derivatives dx and dy.
float3 gpu_latlong_lookup(GpuEnvironment env, float2 st, float2 dx, float2 dy)
{
    float3 result;
    if (env.info.y != kImageNone) {
        result = gpu_xyz(env.multiplier) * gpu_latlong_filtered(env.info.y, st, dx, dy);
    } else {
        result = gpu_xyz(env.multiplier) * gpu_xyz(env.color0);
    }
    if (!isfinite(result.x) || result.x < 0.0f) result.x = 0.0f;
    if (!isfinite(result.y) || result.y < 0.0f) result.y = 0.0f;
    if (!isfinite(result.z) || result.z < 0.0f) result.z = 0.0f;
    return result;
}

// EnvironmentMap::radiance in the map's local frame.
float3 gpu_latlong_radiance(GpuEnvironment env, float3 direction, float angle)
{
    float3 d = normalize(direction);
    float lat = atan2(hypot(d.x, d.z), d.y);
    float s = gpu_latlong_s(d);
    float t = lat / kPi;
    float2 dx = float2(0.0f, 0.0f);
    float2 dy = float2(0.0f, 0.0f);
    if (env.info.y != kImageNone) {
        if (angle > 0.0f && isfinite(angle)) {
            float3 tangent = normalize(cross(abs(d.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f)
                                                               : float3(1.0f, 0.0f, 0.0f), d));
            float3 bitangent = cross(d, tangent);
            for (int k = 0; k < 2; ++k) {
                float3 q = normalize(d + angle * (k == 0 ? tangent : bitangent));
                float ds = gpu_latlong_s(q) - s;
                ds -= round(ds);
                float dt = atan2(hypot(q.x, q.z), q.y) / kPi - t;
                if (k == 0) dx = float2(ds, dt);
                else dy = float2(ds, dt);
            }
            if (hypot(d.x, d.z) < angle) {
                dx = float2(0.5f, 0.0f);
                dy = float2(0.0f, angle / kPi);
            }
        }
        if (!gpu_filtered()) {
            dx = float2(0.0f, 0.0f);
            dy = float2(0.0f, 0.0f);
        }
    }
    return gpu_latlong_lookup(env, float2(s, t), dx, dy);
}

float3 gpu_environment_radiance(GpuEnvironment env, float3 world, float angle)
{
    uint kind = env.info.x;
    if (kind == kEnvConstant) return gpu_xyz(env.color0);
    if (kind == kEnvGradient) {
        float3 d = normalize(world);
        float t = 0.5f * (d.y + 1.0f);
        return (1.0f - t) * gpu_xyz(env.color0) + t * gpu_xyz(env.color1);
    }
    if (kind == kEnvCylindrical) {
        float3 d = normalize(world);
        float lon = atan2(d.z, d.x);
        float lat = acos(d.y);
        lon = lon < 0.0f ? lon + (2.0f * kPi) : lon;
        float u = 1.0f - (lon / (2.0f * kPi));
        float v = lat / kPi;
        if (env.info.y == kImageNone) return 2.0f * gpu_xyz(env.color0);
        GpuImage img = gpu_image(env.info.y);
        float i = abs(u - trunc(u)) * float(img.info.x - 1u);
        float j = abs(v - trunc(v)) * float(img.info.y - 1u);
        return 2.0f * gpu_xyz(gpu_image_bilinear_black(env.info.y, i / float(img.info.x),
                                                       j / float(img.info.y)));
    }
    if ((env.info.w & kEnvTransformed) == 0u) return gpu_latlong_radiance(env, world, angle);
    float3 local = normalize(gpu_env_to_local(env, world));
    float transformedAngle = angle;
    if (angle > 0.0f) {
        float3 d = normalize(world);
        float3 t = normalize(cross(abs(d.y) < 0.99f ? float3(0.0f, 1.0f, 0.0f) : float3(1.0f, 0.0f, 0.0f), d));
        float3 b = cross(d, t);
        transformedAngle = max(length(normalize(gpu_env_to_local(env, d + angle * t)) - local),
                               length(normalize(gpu_env_to_local(env, d + angle * b)) - local));
    }
    return gpu_latlong_radiance(env, local, transformedAngle);
}

// EnvironmentMap::InvertStarts: the entry of a 32-bit fixed-point cumulative
// distribution (n starts from `base` in the row table, or in the column table
// with columns) for u extended by the top bits of `low`; *fraction: where the
// number lies within the entry.
uint gpu_env_start(bool columns, uint i) { return columns ? gpu_env_column_start(i) : gpu_env_row_start(i); }

uint gpu_env_invert_starts(bool columns, uint base, uint n, float u, float low, out float fraction)
{
    uint k = min(uint(u * 16777216.0f), 16777215u);
    uint kLow = min(uint(low * 16777216.0f), 16777215u);
    uint x = (k << 8u) | (kLow >> 16u);
    uint lo = 0u;
    uint hi = n;
    while (hi - lo > 1u) {
        uint mid = (lo + hi) >> 1u;
        if (gpu_env_start(columns, base + mid) <= x) lo = mid;
        else hi = mid;
    }
    uint start = gpu_env_start(columns, base + lo);
    uint mass = (lo + 1u < n ? gpu_env_start(columns, base + lo + 1u) : 0u) - start; // 2^32 wraps to 0
    float massF = mass == 0u ? 4294967296.0f : float(mass);
    fraction = min((float(x - start) + float(kLow & 0xffffu) / 65536.0f) / massF, 0.99999994f);
    return lo;
}

// EnvironmentMap::StartMass: the probability of entry i of such a distribution.
float gpu_env_start_mass(bool columns, uint base, uint n, uint i)
{
    uint start = gpu_env_start(columns, base + i);
    uint mass = (i + 1u < n ? gpu_env_start(columns, base + i + 1u) : 0u) - start; // 2^32 wraps to 0
    return (mass == 0u ? 4294967296.0f : float(mass)) / 4294967296.0f;
}

// EnvironmentMap::SampleLinear
float gpu_sample_linear(float u, float p0, float p1)
{
    if (p0 == p1) return u;
    float x = u * (p0 + p1) / (p0 + sqrt(p0 * p0 + u * (p1 * p1 - p0 * p0)));
    return min(max(x, 0.0f), 0.99999994f);
}

// EnvironmentMap::DomeCell: a dual cell of the map's sampling distribution,
// between the centres of two neighbouring rows and columns of texels.
struct GpuDomeCell {
    float q00, q01, q10, q11; // the densities at its corners: [row][column]
    float theta0, theta1;     // its polar extent
    float scale;              // its probability over its solid angle and its corners' mean density
};

GpuDomeCell gpu_dome_cell(GpuEnvironment env, uint row, uint column)
{
    uint width = env.info.z;
    uint height = env.info2.x;
    uint r0 = env.info3.x + (row == 0u ? 0u : row - 1u) * width;
    uint r1 = env.info3.x + min(row, height - 1u) * width;
    uint c1 = column + 1u == width ? 0u : column + 1u;
    GpuDomeCell cell;
    cell.q00 = gpu_env_texel_pdf(r0 + column);
    cell.q01 = gpu_env_texel_pdf(r0 + c1);
    cell.q10 = gpu_env_texel_pdf(r1 + column);
    cell.q11 = gpu_env_texel_pdf(r1 + c1);
    cell.theta0 = kPi * max(float(row) - 0.5f, 0.0f) / float(height);
    cell.theta1 = kPi * min(float(row) + 0.5f, float(height)) / float(height);
    float mass = gpu_env_start_mass(false, env.info3.y, height + 1u, row) *
        gpu_env_start_mass(true, env.info3.x + row * width, width, column);
    // cos(theta0) - cos(theta1), accurate near the poles.
    float solidAngle = (2.0f * kPi / float(width)) * 2.0f * sin(0.5f * (cell.theta0 + cell.theta1)) *
        sin(0.5f * (cell.theta1 - cell.theta0));
    float mean = 0.25f * (cell.q00 + cell.q01 + cell.q10 + cell.q11);
    cell.scale = mass / (solidAngle * mean);
    return cell;
}

float gpu_dome_cell_density(GpuDomeCell cell, float a, float b)
{
    return cell.scale * lerp(lerp(cell.q00, cell.q01, a), lerp(cell.q10, cell.q11, a), b);
}

// EnvironmentMap::sampleLocalDirection; st: the sample's map coordinates
// (s, t), or -1 without a distribution (uniform sampling).
EnvironmentLightSample gpu_latlong_sample_local(GpuEnvironment env, float4 u, out float2 st)
{
    EnvironmentLightSample s;
    s.radiance = (float3)0.0f;
    st = float2(-1.0f, -1.0f);
    uint width = env.info.z;
    uint height = env.info2.x;
    if (width == 0u) {
        float y = 1.0f - 2.0f * u.x;
        float phi = 2.0f * kPi * u.y;
        float r = sqrt(max(0.0f, 1.0f - y * y));
        s.wi = float3(r * cos(phi), y, r * sin(phi));
        s.pdf = 1.0f / (4.0f * kPi);
        return s;
    }
    // The row of cells from u.x, the cell within it from u.y (u.z and u.w:
    // their low bits); the position within the cell, by the bilinear
    // interpolation of its corners' densities, from what is left of each.
    float rowFraction;
    float columnFraction;
    uint row = gpu_env_invert_starts(false, env.info3.y, height + 1u, u.x, u.z, rowFraction);
    uint column = gpu_env_invert_starts(true, env.info3.x + row * width, width, u.y, u.w, columnFraction);
    GpuDomeCell cell = gpu_dome_cell(env, row, column);
    float b = gpu_sample_linear(rowFraction, cell.q00 + cell.q01, cell.q10 + cell.q11);
    float a = gpu_sample_linear(columnFraction, lerp(cell.q00, cell.q10, b), lerp(cell.q01, cell.q11, b));
    // LatLongDirection (environment.h).
    float sampledS = (float(column) + 0.5f + a) / float(width);
    if (sampledS >= 1.0f) sampledS -= 1.0f;
    float phi = 2.0f * kPi * sampledS;
    // cos(theta) between the cell's bounds, kept accurate near both poles.
    float s0 = sin(0.5f * cell.theta0);
    float s1 = sin(0.5f * cell.theta1);
    float c0 = cos(0.5f * cell.theta0);
    float c1 = cos(0.5f * cell.theta1);
    float oneMinusCos = lerp(2.0f * s0 * s0, 2.0f * s1 * s1, b);
    float onePlusCos = lerp(2.0f * c0 * c0, 2.0f * c1 * c1, b);
    float cosTheta = 0.5f * (onePlusCos - oneMinusCos);
    float sinTheta = sqrt(max(0.0f, oneMinusCos * onePlusCos));
    s.wi = float3(sinTheta * sin(phi), cosTheta, -sinTheta * cos(phi));
    s.pdf = gpu_dome_cell_density(cell, a, b);
    // The polar angle from the half angle's sine and cosine (accurate near
    // both poles): t = theta / pi.
    st = float2(sampledS, 2.0f * atan2(sqrt(oneMinusCos), sqrt(onePlusCos)) / kPi);
    return s;
}

// EnvironmentMap::directionPdf
float gpu_latlong_pdf_local(GpuEnvironment env, float3 direction)
{
    uint width = env.info.z;
    uint height = env.info2.x;
    if (width == 0u) return 1.0f / (4.0f * kPi);
    float3 d = normalize(direction);
    float x = gpu_latlong_s(d) * float(width) - 0.5f;
    float columnFloor = floor(x);
    uint column = columnFloor < 0.0f ? width - 1u : min(uint(columnFloor), width - 1u);
    float theta = atan2(hypot(d.x, d.z), d.y);
    uint row = min(uint(theta * float(height) / kPi + 0.5f), height);
    GpuDomeCell cell = gpu_dome_cell(env, row, column);
    // The cosines' differences as products (accurate near the poles):
    // cos(p) - cos(q) = 2 sin((p + q) / 2) sin((q - p) / 2).
    float extent = sin(0.5f * (cell.theta0 + cell.theta1)) * sin(0.5f * (cell.theta1 - cell.theta0));
    float b = extent > 0.0f ? sin(0.5f * (cell.theta0 + theta)) * sin(0.5f * (theta - cell.theta0)) / extent : 0.0f;
    return gpu_dome_cell_density(cell, saturate(x - columnFloor), saturate(b));
}

float gpu_env_jacobian(GpuEnvironment env, float3 world)
{
    float len = length(gpu_env_to_local(env, world));
    return len > 0.0f ? abs(env.multiplier.w) / (len * len * len) : 0.0f;
}

// Environment::sampleDirection and its overrides. Without a footprint (light
// samples), a lat-long map's radiance is looked up at the sampled
// coordinates (EnvironmentMap::sampledRadiance), not by direction.
EnvironmentLightSample gpu_environment_sample(GpuEnvironment env, float4 u, float angularRadius)
{
    EnvironmentLightSample s;
    float2 st = float2(-1.0f, -1.0f);
    if (env.info.x != kEnvLatlong) {
        // Environment::sampleDirection: uniform sphere.
        float y = 1.0f - 2.0f * u.x;
        float phi = 2.0f * kPi * u.y;
        float r = sqrt(max(0.0f, 1.0f - y * y));
        s.wi = float3(r * cos(phi), y, r * sin(phi));
        s.pdf = 1.0f / (4.0f * kPi);
    } else {
        s = gpu_latlong_sample_local(env, u, st);
        if ((env.info.w & kEnvTransformed) != 0u) {
            s.wi = normalize(gpu_row_transform(env.toWorld[0], env.toWorld[1], env.toWorld[2], s.wi));
            s.pdf *= gpu_env_jacobian(env, s.wi);
        }
    }
    if (st.x >= 0.0f && !(angularRadius > 0.0f))
        s.radiance = gpu_latlong_lookup(env, st, float2(0.0f, 0.0f), float2(0.0f, 0.0f));
    else
        s.radiance = gpu_environment_radiance(env, s.wi, angularRadius);
    return s;
}

float gpu_environment_pdf(GpuEnvironment env, float3 direction)
{
    if (env.info.x != kEnvLatlong) return 1.0f / (4.0f * kPi);
    if ((env.info.w & kEnvTransformed) == 0u) return gpu_latlong_pdf_local(env, direction);
    float3 transformed = gpu_env_to_local(env, direction);
    if (isZero(transformed)) return 0.0f;
    return gpu_latlong_pdf_local(env, normalize(transformed)) * gpu_env_jacobian(env, normalize(direction));
}
