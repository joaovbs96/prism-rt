// The caustic pass's shared functions (shaders/integrator/caustic.h): the
// smooth-event test for mirror reflections and Snell refractions, the
// interior walk, and the light paths' emission: points on the light's
// emitting surface, cosine-distributed directions, and weights that match
// the light's radiance where a ray finds it (intersectLight) over the
// densities causticLightDensity states. Both ends of a path classify it
// alike (the smooth-event test and the interior walk, from the camera and
// from the light), and the camera end's functions invert cameraRay and give
// its pixel samples' density at a point (pinhole, thin lens, non-square
// images and pixels). Dispersive glass: the smooth-event test at one wavelength
// is the same from both ends, up to near the critical angle, and in a small
// scene of its own the path tracer alone, the light paths alone and both give
// the same light in each channel; dispersion moves the light and keeps its
// amount, and a clamp of the contributions takes its share of it.
#include "integrator/cpp/hlsl_math.h"
#include "integrator/path_tracer.h"
#include "integrator/caustic.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <random>
#include <string>
#include <vector>

namespace {

int failures = 0;

void Check(bool ok, std::string const& what)
{
    if (ok) return;
    std::printf("FAILED: %s\n", what.c_str());
    ++failures;
}

bool Near(float a, float b, float tolerance) { return std::abs(a - b) <= tolerance * std::max(1.0f, std::abs(b)); }

float3 Refract(float3 n, float3 a, float eta)
{
    const float cosA = dot(n, a);
    const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
    return normalize(n * (eta * cosA - std::sqrt(k)) - a * eta);
}

void SmoothEvents()
{
    const float3 n = normalize(float3(0.2f, 1.0f, -0.1f));
    const float3 a = normalize(float3(0.5f, 0.8f, 0.3f));
    const float3 mirror = normalize(n * (2.0f * dot(n, a)) - a);
    Check(causticSmooth(true, 0.0f, n, a, mirror, true), "mirror reflection is smooth");
    Check(causticSmooth(true, 0.0f, -n, a, mirror, true), "either side of the normal");
    Check(!causticSmooth(false, 0.0f, n, a, mirror, true), "no smooth lobes: never smooth");
    const float3 off = normalize(mirror + float3(0.01f, 0.0f, 0.0f));
    Check(!causticSmooth(true, 0.0f, n, a, off, true), "a reflection off the mirror direction is not smooth");
    // Into glass of IOR 1.5 from the front, and out of it from the back.
    const float3 into = Refract(n, a, 1.0f / 1.5f);
    Check(causticSmooth(true, 1.5f, n, a, into, true), "Snell refraction into the interior");
    Check(!causticSmooth(true, 0.0f, n, a, into, true), "no interior IOR: a transmission is not smooth");
    Check(!causticSmooth(true, 1.33f, n, a, into, true), "another IOR's refraction is not smooth");
    // The same event walked the other way: from the interior side.
    const float3 out = Refract(-n, into, 1.5f);
    Check(causticSmooth(true, 1.5f, n, into, out, false), "Snell refraction out of the interior");
    Check(Near(dot(out, a), 1.0f, 1e-5f), "the refraction out retraces the one in");
    // Total internal reflection: no transmission at a grazing angle inside.
    const float3 tangent = normalize(float3(1.0f, 0.0f, 0.0f) - n * dot(n, float3(1.0f, 0.0f, 0.0f)));
    const float3 grazing = normalize(tangent - n * 0.2f);  // inside, towards the back face
    Check(!causticSmooth(true, 1.5f, n, grazing, normalize(tangent + n * 0.5f), false),
          "no transmission under total internal reflection");
}

void Interiors()
{
    CausticInterior s = causticOutside();
    s = causticInteriorStep(s, true, 7u);
    Check(s.count == 1 && s.object == 7u, "entering an object");
    Check(causticInteriorStep(s, false, 8u).count == -1, "leaving through another object");
    Check(causticInteriorStep(s, true, 8u).count == -1, "a second interior");
    s = causticInteriorStep(s, false, 7u);
    Check(s.count == 0, "leaving the object entered");
    Check(causticInteriorStep(s, false, 7u).count == -1, "leaving an object never entered");
}

LightRecord Record(uint type, bool twoSided)
{
    LightRecord light{};
    light.info = uint4(type, twoSided ? kLightTwoSided : 0u, kLightTextureNone, 0u);
    light.radiance = float4(2.0f, 3.0f, 4.0f, 0.0f);
    light.n.w = 0.25f;
    return light;
}

// A Halton point, for deterministic well-spread samples.
float Halton(uint i, uint base)
{
    float f = 1.0f, r = 0.0f;
    while (i > 0u) {
        f /= float(base);
        r += f * float(i % base);
        i /= base;
    }
    return r;
}

// Every emission of `light`: a ray towards its point from the emitted
// direction finds the light there with its radiance, the weight is the
// radiance times pi area (both sides: 2 pi area), and the directions are
// cosine-distributed about the side's normal (mean cosine 2/3). `center`:
// the mean of the points.
void Emission(char const* name, LightRecord light, float area, float3 center)
{
    const int n = 4096;
    const float sides = causticProjectedDensity(light) < 1.0f / kPi ? 2.0f : 1.0f;
    double cosine = 0.0, flipped = 0.0;
    double mean[3] = {0.0, 0.0, 0.0};
    int bad = 0;
    for (int i = 0; i < n; ++i) {
        const uint k = uint(i) + 1u;
        const CausticEmission e = sampleCausticEmission(light, float2(Halton(k, 2u), Halton(k, 3u)),
                                                        float2(Halton(k, 5u), Halton(k, 7u)), Halton(k, 11u));
        if (!e.valid) {
            ++bad;
            continue;
        }
        cosine += dot(e.n, e.w);
        flipped += light.info.x != kLightSphere && light.info.x != kLightCylinder &&
                   dot(e.n, normalize(xyz(light.n))) < 0.0f;
        mean[0] += e.p.x;
        mean[1] += e.p.y;
        mean[2] += e.p.z;
        if (!Near(e.weight.x, 2.0f * kPi * area * sides, 1e-4f) || !Near(e.weight.z, 4.0f * kPi * area * sides, 1e-4f))
            ++bad;
        if (light.info.x == kLightTriangle) continue;  // found by the acceleration structure
        Ray ray;
        ray.origin = e.p + e.w * 0.5f;
        ray.direction = -e.w;
        ray.tnear = 0.0f;
        ray.tfar = 1.0f;
        const LightHitTextured hit = intersectLight(light, ray, 1.0f, ray.origin);
        if (!hit.hit.hit || !Near(hit.hit.t, 0.5f, 1e-3f) || !Near(hit.hit.radiance.y, 3.0f, 1e-6f)) ++bad;
    }
    Check(bad == 0, std::string(name) + ": " + std::to_string(bad) + " emissions off the light or misweighted");
    Check(Near(float(cosine / n), 2.0f / 3.0f, 0.01f), std::string(name) + ": directions are not cosine-distributed");
    if (sides == 2.0f)
        Check(std::abs(flipped / n - 0.5) < 0.02, std::string(name) + ": both sides are not emitted alike");
    const float3 m(float(mean[0] / n), float(mean[1] / n), float(mean[2] / n));
    Check(length(m - center) < 0.01f, std::string(name) + ": points are not uniform over the light");
    // The density the path tracer weighs a hit on the light with.
    const float density = causticLightDensity(light, 0.5f);
    Check(Near(density, 0.5f / area / (kPi * sides), 1e-5f), std::string(name) + ": density");
}

void Emissions()
{
    for (bool twoSided : {false, true}) {
        const std::string sided = twoSided ? " (two-sided)" : "";
        LightRecord rect = Record(kLightRect, twoSided);
        rect.p0 = float4(1.0f, 2.0f, 3.0f, 0.0f);
        rect.u = float4(0.5f, 0.0f, 0.0f, 0.0f);
        rect.v = float4(0.0f, 0.0f, 0.25f, 0.5f);
        rect.n = float4(0.0f, -1.0f, 0.0f, 0.25f);
        Emission(("rect" + sided).c_str(), rect, 0.5f, float3(1.0f, 2.0f, 3.0f));
        LightRecord disk = Record(kLightDisk, twoSided);
        disk.p0 = float4(-1.0f, 1.0f, 0.0f, 0.0f);
        disk.u = float4(0.3f, 0.0f, 0.0f, 0.0f);
        disk.v = float4(0.0f, 0.3f, 0.0f, kPi * 0.09f);
        disk.n = float4(0.0f, 0.0f, 1.0f, 0.25f);
        Emission(("disk" + sided).c_str(), disk, kPi * 0.09f, float3(-1.0f, 1.0f, 0.0f));
        LightRecord triangle = Record(kLightTriangle, twoSided);
        triangle.p0 = float4(0.0f, 0.0f, 0.0f, 0.0f);
        triangle.u = float4(1.0f, 0.0f, 0.0f, 0.0f);
        triangle.v = float4(0.0f, 1.0f, 0.0f, 0.5f);
        triangle.n = float4(0.0f, 0.0f, 1.0f, 0.25f);
        Emission(("triangle" + sided).c_str(), triangle, 0.5f, float3(1.0f / 3.0f, 1.0f / 3.0f, 0.0f));
    }
    LightRecord sphere = Record(kLightSphere, true);  // spheres emit outward only
    sphere.p0 = float4(0.0f, 1.0f, 0.0f, 0.2f);
    Emission("sphere", sphere, 4.0f * kPi * 0.04f, float3(0.0f, 1.0f, 0.0f));
    LightRecord cylinder = Record(kLightCylinder, false);
    cylinder.p0 = float4(0.0f, 0.0f, 1.0f, 0.0f);
    cylinder.u = float4(0.0f, 0.0f, 0.5f, 0.0f);
    cylinder.v = float4(0.1f, 0.0f, 0.0f, 2.0f * kPi * 0.1f);
    Emission("cylinder", cylinder, 4.0f * kPi * 0.05f, float3(0.0f, 0.0f, 1.0f));
    // Point lights: their intensity over the uniform density of directions;
    // the path tracer never reaches them (infinite density).
    LightRecord point = Record(kLightPoint, false);
    point.p0 = float4(1.0f, 1.0f, 1.0f, 0.0f);
    const CausticEmission e = sampleCausticEmission(point, float2(0.3f, 0.6f), float2(0.1f, 0.2f), 0.0f);
    Check(e.valid && e.delta && Near(length(e.w), 1.0f, 1e-5f) && Near(e.weight.y, 12.0f * kPi, 1e-5f), "point light");
    Check(std::isinf(causticLightDensity(point, 1.0f)), "point light density");
    // Eligibility: the dome, distant lights, linked and varying lights are not traced from.
    Check(causticLightEligible(sphere), "sphere eligible");
    LightRecord linked = sphere;
    linked.info.w = 4u;
    Check(!causticLightEligible(linked), "light-linked light");
    LightRecord shadowLinked = sphere;
    shadowLinked.radiance.w = 1.0f;
    Check(!causticLightEligible(shadowLinked), "shadow-linked light");
    LightRecord distant = Record(kLightDistant, false);
    distant.n.w = 0.25f;
    Check(!causticLightEligible(distant), "distant light");
    LightRecord varying = Record(kLightTriangle, false);
    varying.info.y |= kLightVaryingEmission;
    Check(!causticLightEligible(varying), "varying-emission triangle");
}

// Random smooth chains walked from both ends: a vertex's smooth test with
// (a, b) from the camera end and (b, a) from the light end, and the interior
// walk forwards and backwards (each event entering from one end leaves from
// the other), must agree: C2 membership is the same from either end. A
// refraction scales angles differently on its two sides, so directions near
// the test's tolerance (kCausticSmooth) may be classified differently; the
// smooth events here are exact to rounding, the others well off them.
void Classification()
{
    std::mt19937 generator(3);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    auto unit = [&]() {
        const float z = 1.0f - 2.0f * uniform(generator), phi = 2.0f * kPi * uniform(generator);
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        return float3(r * std::cos(phi), r * std::sin(phi), z);
    };
    int disagreements = 0, events = 0, chains = 0, members = 0, smooth = 0;
    for (int c = 0; c < 20000; ++c) {
        // A chain of up to four events at surfaces of glass (IOR 1.5) or
        // mirrors, object ids 1 and 2; a in each event points back along the
        // chain (to the camera), b on (to the light).
        struct Event {
            float3 n, a, b;
            bool aFront, entering, leaving, glass;
            uint object;
        };
        Event chain[4];
        const int length = 1 + int(uniform(generator) * 4.0f) % 4;
        for (int i = 0; i < length; ++i) {
            Event& e = chain[i];
            e.n = unit();
            e.a = unit();
            e.glass = uniform(generator) < 0.6f;
            e.object = uniform(generator) < 0.8f ? 1u : 2u;
            e.aFront = dot(e.n, e.a) > 0.0f;
            const float3 n = e.aFront ? e.n : -e.n;
            const float cosA = dot(n, e.a);
            const float3 mirror = normalize(n * (2.0f * cosA) - e.a);
            e.b = mirror;
            if (e.glass && uniform(generator) < 0.7f) {
                const float eta = e.aFront ? 1.0f / 1.5f : 1.5f;
                const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
                if (k > 0.0f) e.b = normalize(n * (eta * cosA - std::sqrt(k)) - e.a * eta);
            }
            // Events that are not smooth: a direction well off the smooth one, or any.
            const float roll = uniform(generator);
            if (roll < 0.1f) {
                e.b = unit();
            } else if (roll < 0.2f) {
                const float3 u = unit();
                e.b = normalize(e.b + normalize(u - e.b * dot(u, e.b)) * 0.2f);
            }
            // Not near grazing on either side: there a refraction magnifies
            // angles enormously, and the ends' tolerances differ.
            if (std::abs(dot(e.n, e.a)) < 0.05f || std::abs(dot(e.n, e.b)) < 0.05f) {
                --i;
                continue;
            }
            // A transmission enters the interior towards the light when a is outside.
            const bool transmitted = e.glass && e.aFront != (dot(e.n, e.b) > 0.0f);
            e.entering = transmitted && e.aFront;
            e.leaving = transmitted && !e.aFront;
        }
        ++chains;
        bool cameraSmooth = true, lightSmooth = true;
        CausticInterior fromCamera = causticOutside(), fromLight = causticOutside();
        for (int i = 0; i < length; ++i) {
            const Event& e = chain[i];
            const float ior = e.glass ? 1.5f : 0.0f;
            const bool forward = causticSmooth(true, ior, e.n, e.a, e.b, e.aFront);
            const bool backward = causticSmooth(true, ior, e.n, e.b, e.a, dot(e.n, e.b) > 0.0f);
            ++events;
            if (forward != backward) ++disagreements;
            smooth += forward;
            cameraSmooth = cameraSmooth && forward;
            if (forward && (e.entering || e.leaving)) fromCamera = causticInteriorStep(fromCamera, e.entering, e.object);
            // The light end meets the events in reverse order; an entry from
            // the camera is an exit from the light.
            const Event& r = chain[length - 1 - i];
            const bool rSmooth = causticSmooth(true, r.glass ? 1.5f : 0.0f, r.n, r.b, r.a, dot(r.n, r.b) > 0.0f);
            lightSmooth = lightSmooth && rSmooth;
            if (rSmooth && (r.entering || r.leaving)) fromLight = causticInteriorStep(fromLight, r.leaving, r.object);
        }
        const bool cameraMember = cameraSmooth && fromCamera.count == 0;
        const bool lightMember = lightSmooth && fromLight.count == 0;
        members += cameraMember;
        if (cameraMember != lightMember) {
            Check(false, "the two ends classify a chain differently");
            break;
        }
    }
    std::printf("classification: %d chains (%d in C2), %d events (%d smooth), %d disagreements\n", chains, members,
                events, smooth, disagreements);
    Check(members > 1000 && smooth < events, "too few chains in C2 or no event that is not smooth");
    Check(disagreements == 0, "the ends' smooth tests disagree");
}

// A perspective camera at `origin` looking along the rotated -z, its image
// plane at distance 1 spanning tanX by tanY (half extents) around the offset
// (offsetX, offsetY); a thin lens of `aperture` radius focused at `focus`.
CameraParams Camera(float tanX, float tanY, float offsetX, float offsetY, float aperture, float focus)
{
    CameraParams camera{};
    camera.inverseProjection[0] = float4(tanX, 0.0f, 0.0f, 0.0f);
    camera.inverseProjection[1] = float4(0.0f, tanY, 0.0f, 0.0f);
    camera.inverseProjection[2] = float4(0.0f, 0.0f, 1.0f, 0.0f);
    camera.inverseProjection[3] = float4(offsetX, offsetY, 0.0f, 1.0f);
    const float3 x = normalize(float3(0.9f, 0.0f, 0.3f));
    const float3 y = normalize(cross(float3(-0.3f, 0.2f, 0.9f), x));
    const float3 z = cross(x, y);
    camera.cameraToWorld[0] = float4(x, 0.0f);
    camera.cameraToWorld[1] = float4(y, 0.0f);
    camera.cameraToWorld[2] = float4(z, 0.0f);
    camera.cameraToWorld[3] = float4(0.3f, 1.2f, -0.5f, 1.0f);
    camera.nearClip = 0.01f;
    camera.farClip = 100.0f;
    camera.apertureRadius = aperture;
    camera.focusDistance = focus;
    camera.orthographic = false;
    return camera;
}

// The camera under a parent that scales world z by 3 and shears x along y,
// as in a rig: camera space is no longer a rotated, uniformly scaled world.
CameraParams Rigged(CameraParams camera)
{
    auto parent = [](float4 v) { return float4(v.x + 0.4f * v.y, v.y, 3.0f * v.z, v.w); };
    for (int r = 0; r < 4; ++r) camera.cameraToWorld[r] = parent(camera.cameraToWorld[r]);
    return camera;
}

// For random pixel positions and lens points: causticProject finds the
// pixel position of cameraRay's ray through a point on it, and
// causticEyeDensity is the density of the pixel samples (one per pixel) per
// unit area at that point, the Jacobian of the projection on the surface.
void CameraEnd(char const* name, CameraParams camera, uint width, uint height)
{
    std::mt19937 generator(7);
    std::uniform_real_distribution<float> uniform(0.0f, 1.0f);
    const CausticView view = causticViewOf(camera, width, height);
    Check(view.valid, std::string(name) + ": view");
    const bool lens = hasLens(camera);
    double worstPixel = 0.0, worstDensity = 0.0;
    for (int i = 0; i < 2000; ++i) {
        const float sx = uniform(generator) * float(width), sy = uniform(generator) * float(height);
        const float angle = 2.0f * kPi * uniform(generator), radius = std::sqrt(uniform(generator));
        const float2 lensSample(std::sin(angle) * radius, std::cos(angle) * radius);
        const Ray ray = cameraRay(camera, sx, sy, width, height, lens, lensSample);
        const float t = 1.0f + 4.0f * uniform(generator);
        const float3 z = ray.origin + ray.direction * t;
        const float3 lensPoint =
            lens ? float3(lensSample.x * camera.apertureRadius, lensSample.y * camera.apertureRadius, 0.0f) : float3(0.0f);
        const CausticPixel pixel = causticProject(view, camera, lensPoint, z, width, height);
        Check(pixel.valid, std::string(name) + ": projection valid");
        worstPixel = std::max(worstPixel, double(std::max(std::abs(pixel.sx - sx), std::abs(pixel.sy - sy))));
        // A surface at z facing the eye at a random angle.
        float3 ng = normalize(-ray.direction + float3(uniform(generator), uniform(generator), uniform(generator)) - 0.5f);
        if (dot(ng, ray.direction) > -0.2f) ng = -ray.direction;
        const float3 t1 = normalize(cross(ng, std::abs(ng.x) < 0.9f ? float3(1.0f, 0.0f, 0.0f) : float3(0.0f, 1.0f, 0.0f)));
        const float3 t2 = cross(ng, t1);
        const float h = 2e-3f * t;
        auto at = [&](float3 p) { return causticProject(view, camera, lensPoint, p, width, height); };
        const CausticPixel px0 = at(z - t1 * h), px1 = at(z + t1 * h), py0 = at(z - t2 * h), py1 = at(z + t2 * h);
        const double j00 = (double(px1.sx) - px0.sx) / (2.0 * h), j10 = (double(px1.sy) - px0.sy) / (2.0 * h);
        const double j01 = (double(py1.sx) - py0.sx) / (2.0 * h), j11 = (double(py1.sy) - py0.sy) / (2.0 * h);
        const double jacobian = std::abs(j00 * j11 - j01 * j10);
        const float4 eye = transformRows(float4(lensPoint, 1.0f), camera.cameraToWorld[0], camera.cameraToWorld[1],
                                         camera.cameraToWorld[2], camera.cameraToWorld[3]);
        const double density = causticEyeDensity(view, float3(eye.x, eye.y, eye.z), z, ng);
        worstDensity = std::max(worstDensity, std::abs(density / jacobian - 1.0));
    }
    std::printf("%s: largest pixel error %.2e, largest relative density error %.2e\n", name, worstPixel, worstDensity);
    Check(worstPixel <= 2e-3, std::string(name) + ": causticProject does not invert cameraRay");
    Check(worstDensity <= 2e-3, std::string(name) + ": the eye density is not the pixel samples' density");
}

void CameraEnds()
{
    CameraEnd("pinhole", Camera(0.5f, 0.5f, 0.0f, 0.0f, 0.0f, 0.0f), 64, 64);
    CameraEnd("non-square image", Camera(0.8f, 0.45f, 0.0f, 0.0f, 0.0f, 0.0f), 160, 90);
    // Pixels twice as wide as high: the plane's aspect differs from the image's.
    CameraEnd("non-square pixels", Camera(0.8f, 0.2f, 0.0f, 0.0f, 0.0f, 0.0f), 80, 40);
    CameraEnd("aperture offset", Camera(0.5f, 0.4f, 0.1f, -0.05f, 0.0f, 0.0f), 96, 72);
    CameraEnd("thin lens", Camera(0.6f, 0.4f, 0.0f, 0.0f, 0.08f, 2.5f), 120, 80);
    CameraEnd("scaled and sheared parent", Rigged(Camera(0.5f, 0.4f, 0.0f, 0.0f, 0.0f, 0.0f)), 96, 72);
    CameraEnd("scaled and sheared parent, thin lens", Rigged(Camera(0.6f, 0.4f, 0.0f, 0.0f, 0.08f, 2.5f)), 120, 80);
}

// The strength of dispersedIor for an IOR and an Abbe number.
float Strength(float ior, float abbe)
{
    return (ior - 1.0f) / (abbe * (1.0f / (0.4861f * 0.4861f) - 1.0f / (0.6563f * 0.6563f)));
}

void Dispersion()
{
    const float strength = Strength(1.5f, 20.0f);
    Check(dispersedIor(1.5f, strength, 0.0f) == 1.5f && dispersedIor(1.5f, strength, -1.0f) == 1.5f,
          "no wavelength: the material's own IOR");
    Check(Near(dispersedIor(1.5f, strength, 0.5876f), 1.5f, 1e-6f), "the d line's IOR");
    Check(Near((dispersedIor(1.5f, strength, 0.4861f) - dispersedIor(1.5f, strength, 0.6563f)) * 20.0f, 0.5f, 1e-4f),
          "the Abbe number");
    Check(dispersedIor(1.5f, 0.0f, 0.4f) == 1.5f, "no dispersion: one IOR");
    // Refractions out of the glass, at one wavelength from either end: at
    // angles up to a hair below the critical one the ends agree on the event
    // of that wavelength; the event of another is smooth for neither.
    const float3 n(0.0f, 0.0f, 1.0f);
    for (int step = 0; step <= 30; ++step) {
        const float l = 0.4f + 0.01f * float(step);
        const float ior = dispersedIor(1.5f, strength, l);
        for (const float share : {0.2f, 0.7f, 0.95f, 0.99f}) {
            const float sine = share / ior;
            const float3 inside(sine, 0.0f, -std::sqrt(1.0f - sine * sine));
            const float3 outside(-share, 0.0f, std::sqrt(1.0f - share * share));
            Check(causticSmooth(true, ior, n, inside, outside, false), "a refraction out at its wavelength");
            Check(causticSmooth(true, ior, n, outside, inside, true), "the same refraction walked the other way");
        }
        const float other = dispersedIor(1.5f, strength, l < 0.55f ? 0.7f : 0.4f);
        const float3 inside(0.6f, 0.0f, -0.8f);
        const float3 outside(-0.6f * ior, 0.0f, std::sqrt(1.0f - 0.36f * ior * ior));
        Check(!causticSmooth(true, other, n, inside, outside, false) &&
                  !causticSmooth(true, other, n, outside, inside, true),
              "a refraction at another wavelength is not smooth");
        // Beyond the critical angle: the mirror event, from both ends.
        const float3 a(0.8f, 0.0f, -0.6f), b(-0.8f, 0.0f, -0.6f);
        Check(causticSmooth(true, ior, n, a, b, false) && causticSmooth(true, ior, n, b, a, false),
              "total internal reflection");
    }
}

// A scene for the whole integrator without a renderer: a diffuse floor
// (y = 0), convex glass above it and one rect light above the glass.
struct TestHit {
    SurfaceHit surface;
    int object = -1;  // -1: the floor
};
struct TestShading {
    TestHit hit;
};
struct Glass {
    std::vector<float4> planes;  // dot(n, p) <= w inside
    float ior;
    float strength;              // dispersedIor's; 0: not dispersive
};

struct TestBackend {
    std::vector<Glass> const* glass = nullptr;
    LightRecord lamp{};
    int depth = 12;
    float albedo = 0.5f;  // the floor's
    Rng rng = {0u};
    uint blockers = 0u;
    // The wavelength as setDispersionWavelength left it, and the ones that
    // dispersive glass was shaded with since the caller cleared them.
    float wavelength = 0.0f;
    std::vector<float> shaded;
    std::vector<double>* film = nullptr;

    bool isDispersive(TestHit const& hit) const { return hit.object >= 0 && (*glass)[hit.object].strength != 0.0f; }

    TestHit intersect(PathRay const& ray) const
    {
        TestHit best;
        best.surface = SurfaceHit{};
        const float3 o = ray.ray.origin, d = ray.ray.direction;
        float t = ray.ray.tfar;
        float3 n(0.0f, 1.0f, 0.0f);
        bool found = false, front = true;
        uint primitive = 0u;
        if (d.y < 0.0f && -o.y / d.y > ray.ray.tnear && -o.y / d.y < t) {
            t = -o.y / d.y;
            found = true;
        }
        for (size_t g = 0; g < glass->size(); ++g) {
            float enter = -infinity(), leave = infinity();
            int in = -1, out = -1;
            std::vector<float4> const& planes = (*glass)[g].planes;
            for (size_t i = 0; i < planes.size(); ++i) {
                const float slope = dot(xyz(planes[i]), d), gap = planes[i].w - dot(xyz(planes[i]), o);
                if (slope < 0.0f && gap / slope > enter) {
                    enter = gap / slope;
                    in = int(i);
                } else if (slope > 0.0f && gap / slope < leave) {
                    leave = gap / slope;
                    out = int(i);
                }
            }
            if (in < 0 || out < 0 || !(enter < leave)) continue;
            const bool outside = enter > ray.ray.tnear;
            const float s = outside ? enter : leave;
            if (!(s > ray.ray.tnear) || !(s < t)) continue;
            t = s;
            found = true;
            front = outside;
            best.object = int(g);
            primitive = uint(outside ? in : out);
            n = xyz(planes[primitive]);
        }
        if (!found) return best;
        SurfaceHit& hit = best.surface;
        hit.valid = true;
        hit.o = o;
        hit.d = d;
        hit.p = o + d * t;
        hit.t = t;
        hit.front_face = front;
        hit.n = hit.n_g = front ? n : -n;
        hit.instance = uint(best.object + 1);
        hit.primitive = primitive;
        hit.offsetError = hitOffsetError(o, t, 0.0f);
        hit.ray_footprint = ray.footprint;
        return best;
    }

    TestShading prepare(TestHit const& hit)
    {
        if (isDispersive(hit)) shaded.push_back(wavelength);
        return {hit};
    }

    BsdfEvaluation evaluate(TestHit const& hit, float3 wi) const
    {
        BsdfEvaluation e = {float3(0.0f), 0.0f, true, float3(0.0f)};
        const float cosine = dot(hit.surface.n, normalize(wi));
        if (hit.object >= 0 || !(cosine > 0.0f)) return e;
        e.value = e.diffuse = float3(albedo * cosine / kPi);
        e.pdf = cosine / kPi;
        return e;
    }

    MaterialResult shade(TestShading const& shading, MaterialQuery const& query)
    {
        TestHit const& hit = shading.hit;
        MaterialResult r;
        r.sample = noBsdfSample();
        r.light = invalidBsdfEvaluation();
        r.medium = noMedium();
        r.interior = false;
        r.ior = 1.0f;
        r.sampleDiffuse = float3(0.0f);
        if (query.evaluateLight) r.light = evaluate(hit, query.lightWi);
        if (query.evaluateOnly) return r;
        BsdfSample& s = r.sample;
        s.scattered = true;
        const float3 n = hit.surface.n;
        const float3 a = -normalize(hit.surface.d);
        if (hit.object < 0) {
            s.wi = causticCosineDirection(n, float2(query.xi.x, query.xi.y));
            s.pdf = dot(n, s.wi) / kPi;
            s.color = float3(albedo);
            s.scattered = s.pdf > 0.0f;
            r.sampleDiffuse = float3(1.0f);
            return r;
        }
        Glass const& g = (*glass)[hit.object];
        const float ior = dispersedIor(g.ior, g.strength, wavelength);
        const float eta = hit.surface.front_face ? 1.0f / ior : ior;
        const float cosA = dot(n, a);
        const float k = 1.0f - eta * eta * (1.0f - cosA * cosA);
        float reflectance = 1.0f;
        if (k > 0.0f) {
            const float cosT = std::sqrt(k);
            const float rs = (eta * cosA - cosT) / (eta * cosA + cosT), rp = (cosA - eta * cosT) / (cosA + eta * cosT);
            reflectance = 0.5f * (rs * rs + rp * rp);
        }
        s.delta = true;
        s.color = float3(1.0f);
        s.transmitted = query.xi.z >= reflectance;
        s.pdf = s.transmitted ? 1.0f - reflectance : reflectance;
        s.wi = normalize(s.transmitted ? n * (eta * cosA - std::sqrt(k)) - a * eta : n * (2.0f * cosA) - a);
        if (entersMedium(s, hit.surface.front_face)) {
            r.interior = true;
            r.ior = ior;
        }
        return r;
    }

    uint mediumObject(TestHit const& hit) const { return hit.surface.instance; }
    bool supportsNee(TestShading const&) const { return true; }
    bool provenOpaque(TestHit const&) const { return true; }
    bool reflectionOnly(TestShading const&) const { return false; }
    float cutoutOpacity(TestHit const&) const { return 1.0f; }
    bool thinTransmissive(TestHit const&) const { return false; }
    BsdfSample thinSample(TestHit const&, float4) const { return noBsdfSample(); }
    bool occludedByOpaque(PathRay const& ray) const { return intersect(ray).surface.valid; }
    bool mayHaveCutouts() const { return false; }
    TestHit intersectNonOpaque(PathRay const& ray) const { return intersect(ray); }
    float3 environmentRadiance(float3, float) const { return float3(0.0f); }
    EnvironmentLightSample sampleEnvironment(float4, float) const { return {float3(0.0f, 1.0f, 0.0f), float3(0.0f), 0.0f}; }
    float environmentPdf(float3) const { return 0.0f; }
    EnvironmentLobes environmentLobes(float3, float) const { return {float3(0.0f), float3(0.0f)}; }
    bool lightLobes() const { return false; }
    bool environmentMis() const { return true; }
    int maxDepth() const { return depth; }
    int rouletteDepth() const { return 64; }
    uint lightCount() const { return 1u; }
    uint analyticLightCount() const { return 1u; }
    LightRecord light(uint) const { return lamp; }
    // The lamp, then the (black) dome, which is never chosen.
    float4 lightAlias(uint i) const { return i == 0u ? float4(1.0f, asfloat(0u), 1.0f, 0.0f) : float4(0.0f, asfloat(0u), 0.0f, 0.0f); }
    float3 lightTexture(uint, float2) const { return float3(1.0f); }
    uint lightLinkMask(TestHit const&) const { return ~0u; }
    uint shadowLinkMask(TestHit const&) const { return ~0u; }
    bool neutralBackdrop(TestHit const&) const { return false; }
    bool shadowCatcher(TestHit const&) const { return false; }
    bool onCurve(TestHit const&) const { return false; }
    float emitterPdfArea(TestHit const&) const { return 0.0f; }
    uint emitterSphere(TestHit const&) const { return kNoEmitterSphere; }
    bool varyingEmitters() const { return false; }
    float3 emitterRadiance(LightRecord const&, float2, PathRay const&, float) const { return float3(0.0f); }
    void pathWeight(float3) const {}

    bool mneeEnabled() const { return false; }
    bool mneeMayMeetGlass(PathRay const&) const { return false; }
    float smoothGlassIor(TestHit const&) const { return 0.0f; }
    bool emitterTwoSided(TestHit const&) const { return false; }
    bool emitterMnee(TestHit const&) const { return false; }
    MneeFrame surfaceFrame(TestHit const&) const { return invalidMneeFrame(); }

    bool dispersive(TestHit const& hit) const { return isDispersive(hit); }
    void setDispersionWavelength(float micrometres) { wavelength = micrometres; }
    bool causticSmoothLobes(TestHit const& hit) const { return hit.object >= 0; }
    float causticIor(TestHit const& hit) const { return causticIorAt(hit, 0.0f); }
    float causticIorAt(TestHit const& hit, float l) const
    {
        return hit.object >= 0 ? dispersedIor((*glass)[hit.object].ior, (*glass)[hit.object].strength, l) : 0.0f;
    }
    bool causticNoCutout(TestHit const&) const { return true; }
    bool emitterCaustic(TestHit const&) const { return false; }
    uint causticLightCount() const { return 1u; }
    float4 causticAlias(uint) const { return float4(1.0f, asfloat(0u), 1.0f, asfloat(0u)); }
    bool causticTraced(uint) const { return true; }
    void causticSplat(uint, float3 value)
    {
        (*film)[0] += value.x;
        (*film)[1] += value.y;
        (*film)[2] += value.z;
    }
};

using TestTracer = PathTracer<TestBackend, TestHit, TestShading>;

// A box, or with `apex` a prism of triangular section along z.
Glass Solid(float3 low, float3 high, bool apex, float ior, float strength)
{
    Glass g;
    g.ior = ior;
    g.strength = strength;
    g.planes = {float4(0.0f, -1.0f, 0.0f, -low.y), float4(0.0f, 0.0f, 1.0f, high.z), float4(0.0f, 0.0f, -1.0f, -low.z)};
    if (!apex) {
        g.planes.push_back(float4(0.0f, 1.0f, 0.0f, high.y));
        g.planes.push_back(float4(1.0f, 0.0f, 0.0f, high.x));
        g.planes.push_back(float4(-1.0f, 0.0f, 0.0f, -low.x));
        return g;
    }
    const float3 top(0.5f * (low.x + high.x), high.y, 0.0f);
    const float3 right = normalize(float3(high.y - low.y, high.x - top.x, 0.0f));
    const float3 left(-right.x, right.y, 0.0f);
    g.planes.push_back(float4(right, dot(right, top)));
    g.planes.push_back(float4(left, dot(left, top)));
    return g;
}

SampleSettings Settings(uint paths, uint debug, uint contributions)
{
    SampleSettings s{};
    s.exposureScale = 1.0f;
    s.contributions = contributions;
    s.luminance = float3(0.27f, 0.67f, 0.06f);
    s.metersPerUnit = 1.0f;
    s.pixelFilter = 0u;
    s.sobolGroups = kSobolGroups;
    s.causticPaths = paths;
    s.causticMass = 1.0f;
    s.causticDebug = debug;
    return s;
}

// The light of an image per channel (the sum of its pixels, the mean over
// `rounds` samples of each pixel and of the light paths), its standard error,
// and the light paths' share.
struct Light {
    double mean[3] = {0.0, 0.0, 0.0};
    double error[3] = {0.0, 0.0, 0.0};
    double splats[3] = {0.0, 0.0, 0.0};
};

constexpr uint kSize = 8u;

Light Render(std::vector<Glass> const& glass, LightRecord const& lamp, CameraParams const& camera, uint paths,
             uint debug, uint rounds, uint seed, int depth, uint contributions = kContributionAll, float albedo = 0.5f,
             float clamp = 0.0f)
{
    SampleSettings settings = Settings(paths, debug, contributions);
    settings.indirectClamp = clamp;
    Light light;
    double squares[3] = {0.0, 0.0, 0.0};
    // Independent batches: the samples of one pixel are a low-discrepancy sequence.
    constexpr uint kBatches = 32u;
    int bad = 0, repeated = 0, drawn = 0, coloured = 0;
    for (uint batch = 0u; batch < kBatches; ++batch) {
        std::vector<double> sum(3, 0.0), splats(3, 0.0);
        const uint base = tea64(seed, batch);
        TestTracer tracer;
        tracer.backend.glass = &glass;
        tracer.backend.lamp = lamp;
        tracer.backend.depth = depth;
        tracer.backend.albedo = albedo;
        tracer.backend.film = &splats;
        for (uint sample = 0u; sample < rounds / kBatches; ++sample) {
            for (uint pixel = 0u; pixel < kSize * kSize; ++pixel) {
                tracer.path.sampler = {sample, tea64(pixel, base), 0u, kSobolGroups};
                tracer.backend.rng.state = tea64(pixel ^ base, sample);
                const float3 c = tracer.renderSample(camera, pixel % kSize, pixel / kSize, kSize, kSize, settings).color;
                sum[0] += c.x;
                sum[1] += c.y;
                sum[2] += c.z;
            }
            float former = 0.0f;
            for (uint t = 0u; t < paths; ++t) {
                const uint pathSeed = causticPathSeed(t, base);
                tracer.path.sampler = {sample, pathSeed, 0u, kSobolGroups};
                tracer.backend.rng.state = causticPathRng(pathSeed, sample);
                tracer.backend.shaded.clear();
                const std::vector<double> before = splats;
                tracer.traceCausticPath(camera, kSize, kSize, settings);
                // One wavelength per light path, drawn before the first
                // dispersive glass is shaded and its own (two in a row are
                // equal only by the numbers' rounding); the
                // light it leaves has that wavelength's channel weights (the
                // lamp and the floor are grey), or is grey without one.
                std::vector<float> const& shaded = tracer.backend.shaded;
                float3 w(1.0f);
                if (shaded.empty()) {
                    bad += tracer.backend.wavelength != 0.0f;
                } else {
                    bad += !(shaded[0] > 0.0f);
                    repeated += shaded[0] == former;
                    ++drawn;
                    for (float l : shaded) bad += l != shaded[0];
                    former = shaded[0];
                    w = dispersionWeights(0u, shaded[0]);
                }
                const double left[3] = {splats[0] - before[0], splats[1] - before[1], splats[2] - before[2]};
                const double total = left[0] + left[1] + left[2], weights = w.x + w.y + w.z;
                const double share[3] = {w.x / weights, w.y / weights, w.z / weights};
                for (int c = 0; c < 3; ++c) coloured += std::abs(left[c] - share[c] * total) > 1e-5 * total + 1e-9;
            }
        }
        for (int c = 0; c < 3; ++c) {
            const double value = (sum[c] + splats[c]) / double(rounds / kBatches);
            light.mean[c] += value / kBatches;
            squares[c] += value * value / kBatches;
            light.splats[c] += splats[c] / double(rounds / kBatches) / kBatches;
        }
    }
    for (int c = 0; c < 3; ++c)
        light.error[c] = std::sqrt(std::max(0.0, squares[c] - light.mean[c] * light.mean[c]) / (kBatches - 1u));
    Check(bad == 0, std::to_string(bad) + " light paths with another wavelength than their own");
    Check(repeated <= 1 + drawn / 100000, std::to_string(repeated) + " light paths with the wavelength of the one before");
    Check(coloured == 0, std::to_string(coloured) + " channels of light paths without their wavelength's weight");
    return light;
}

// Below the glass, looking down at the floor, of which it sees `reach` half
// units to each side. Every pixel covers the same area of the floor, so the
// image's sum is the light on the part it sees.
CameraParams Below(float reach)
{
    CameraParams camera{};
    camera.inverseProjection[0] = float4(reach, 0.0f, 0.0f, 0.0f);
    camera.inverseProjection[1] = float4(0.0f, reach, 0.0f, 0.0f);
    camera.inverseProjection[2] = float4(0.0f, 0.0f, 1.0f, 0.0f);
    camera.inverseProjection[3] = float4(0.0f, 0.0f, 0.0f, 1.0f);
    camera.cameraToWorld[0] = float4(1.0f, 0.0f, 0.0f, 0.0f);
    camera.cameraToWorld[1] = float4(0.0f, 0.0f, -1.0f, 0.0f);
    camera.cameraToWorld[2] = float4(0.0f, 1.0f, 0.0f, 0.0f);
    camera.cameraToWorld[3] = float4(0.0f, 0.5f, 0.0f, 1.0f);
    camera.nearClip = 0.001f;
    camera.farClip = 100.0f;
    return camera;
}

// The path tracer without the pass, both strategies, and either alone
// (causticDebug) agree per channel; the light paths have between a fifth and
// four fifths of the weight.
void Estimators(char const* name, std::vector<Glass> const& glass, int depth, uint rounds, LightRecord const& lamp)
{
    const CameraParams camera = Below(1.6f);
    const uint paths = 4u;
    const Light off = Render(glass, lamp, camera, 0u, 0u, rounds, 1u, depth);
    const Light both = Render(glass, lamp, camera, paths, 0u, rounds, 2u, depth);
    const Light camera1 = Render(glass, lamp, camera, paths, kCausticDebugPathTracer, rounds, 3u, depth);
    const Light light1 = Render(glass, lamp, camera, paths, kCausticDebugLightTracer, rounds, 4u, depth);
    const double share = both.splats[1] / light1.splats[1];
    std::printf("%s: light paths weigh %.2f\n", name, share);
    for (int c = 0; c < 3; ++c) {
        std::printf("  channel %d: off %.4f (%.4f), both %.4f (%.4f), camera paths %.4f (%.4f), light paths %.4f (%.4f; %.4f of it theirs)\n",
                    c, off.mean[c], off.error[c], both.mean[c], both.error[c], camera1.mean[c], camera1.error[c],
                    light1.mean[c], light1.error[c], light1.splats[c]);
        Check(light1.splats[c] > 0.1 * off.mean[c], std::string(name) + ": the caustic is too weak to tell");
        for (Light const* test : {&both, &camera1, &light1}) {
            const double bound = 4.0 * std::sqrt(off.error[c] * off.error[c] + test->error[c] * test->error[c]);
            Check(std::abs(test->mean[c] - off.mean[c]) <= bound, std::string(name) + ": the strategies differ");
        }
    }
    Check(share > 0.2 && share < 0.8, std::string(name) + ": one strategy has nearly all of the weight");
}

void DispersiveScenes(uint rounds)
{
    LightRecord lamp = Record(kLightRect, false);
    lamp.p0 = float4(-0.3f, 1.6f, 0.0f, 0.0f);
    lamp.u = float4(0.23f, 0.0f, 0.0f, 0.0f);
    lamp.v = float4(0.0f, 0.0f, 0.23f, 0.2116f);
    lamp.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    lamp.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    lamp.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    const float strength = Strength(1.5f, 10.0f);
    const Glass prism = Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, strength);
    const Glass plain = Solid(float3(-0.7f, 1.25f, -0.4f), float3(0.1f, 1.35f, 0.4f), false, 1.6f, 0.0f);
    const Glass slab = Solid(float3(-0.7f, 1.25f, -0.4f), float3(0.1f, 1.35f, 0.4f), false, 1.4f, Strength(1.4f, 15.0f));
    Estimators("ordinary prism", {Solid(float3(-0.4f, 0.6f, -0.4f), float3(0.4f, 1.1f, 0.4f), true, 1.5f, 0.0f)}, 12, rounds, lamp);
    Estimators("dispersive prism", {prism}, 12, rounds, lamp);
    Estimators("ordinary slab over a dispersive prism", {plain, prism}, 12, rounds, lamp);
    Estimators("two dispersive solids", {slab, prism}, 12, rounds, lamp);
    Estimators("dispersive prism, few bounces", {prism}, 4, rounds, lamp);
    // A lamp beside a prism whose sloping side reflects its light totally, down
    // through the bottom.
    Glass reflector;
    reflector.ior = 1.5f;
    reflector.strength = strength;
    const float3 slope(0.5f, std::sqrt(0.75f), 0.0f);
    reflector.planes = {float4(0.0f, -1.0f, 0.0f, -0.6f), float4(-1.0f, 0.0f, 0.0f, 0.4f),
                        float4(slope, dot(slope, float3(-0.4f, 1.1f, 0.0f))), float4(0.0f, 0.0f, 1.0f, 0.4f),
                        float4(0.0f, 0.0f, -1.0f, 0.4f)};
    lamp.p0 = float4(-1.0f, 0.85f, 0.0f, 0.0f);
    lamp.u = float4(0.0f, 0.15f, 0.0f, 0.0f);
    lamp.v = float4(0.0f, 0.0f, 0.15f, 0.09f);
    lamp.n = float4(1.0f, 0.0f, 0.0f, 1.0f);
    Estimators("total reflection in a dispersive prism", {reflector}, 12, rounds, lamp);
}

// The light a wedge of glass sends to the floor, all of it in the image: a
// dispersion spreads its colours and leaves each channel's amount as it was,
// but for the few thousandths by which the surfaces' reflectance differs
// between the mean IOR of a channel's band and that of the d line.
Glass Wedge(float strength)
{
    // Its top faces up and to +x at 15 degrees; wide and thin, so that hardly
    // any light meets its sides.
    const float3 up(std::sin(kPi / 12.0f), std::cos(kPi / 12.0f), 0.0f);
    Glass wedge;
    wedge.ior = 1.5f;
    wedge.planes = {float4(0.0f, -1.0f, 0.0f, -0.6f), float4(up, dot(up, float3(0.0f, 0.75f, 0.0f))),
                    float4(-1.0f, 0.0f, 0.0f, 0.5f), float4(0.0f, 0.0f, 1.0f, 0.5f), float4(0.0f, 0.0f, -1.0f, 0.5f)};
    wedge.strength = strength;
    return wedge;
}

void White(char const* name, LightRecord const& lamp, uint paths, uint rounds)
{
    Light light[2];
    for (int dispersive = 0; dispersive < 2; ++dispersive) {
        const Glass wedge = Wedge(dispersive ? Strength(1.5f, 60.0f) : 0.0f);
        // Not the light that reaches the floor beside the glass; a dark
        // floor, so that hardly any goes from it to the glass and back, which
        // the camera paths alone find, with much noise.
        light[dispersive] = Render({wedge}, lamp, Below(4.0f), paths, 0u, rounds, 5u + uint(dispersive), 12,
                                   kContributionIndirect, 0.01f);
    }
    for (int c = 0; c < 3; ++c) {
        const double mean = light[0].mean[c], ratio = light[1].mean[c] / mean;
        const double error = std::hypot(light[0].error[c], light[1].error[c]) / mean;
        std::printf("%s, channel %d: dispersion keeps %.4f (%.4f) of the light, %.2f of it from light paths\n", name, c,
                    ratio, error, light[1].splats[c] / light[1].mean[c]);
        Check(std::abs(ratio - 1.0) <= 0.01, std::string(name) + ": dispersion changes the amount of light");
        Check(error <= 0.0025, std::string(name) + ": too noisy to tell");
    }
}

// A rect light above the wedge, `half` to each side.
LightRecord Panel(float half)
{
    LightRecord rect = Record(kLightRect, false);
    rect.p0 = float4(-0.1f, 1.1f, 0.0f, 0.0f);
    rect.u = float4(half, 0.0f, 0.0f, 0.0f);
    rect.v = float4(0.0f, 0.0f, half, 4.0f * half * half);
    rect.n = float4(0.0f, -1.0f, 0.0f, 1.0f);
    rect.radiance = float4(10.0f, 10.0f, 10.0f, 0.0f);
    rect.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    return rect;
}

void WhiteLight()
{
    LightRecord point = Record(kLightPoint, false);
    point.p0 = float4(-0.1f, 1.1f, 0.0f, 0.0f);
    point.n.w = 1.0f;
    point.radiance = float4(1.0f, 1.0f, 1.0f, 0.0f);
    point.lobes = float4(1.0f, 1.0f, 1.0f, 1.0f);
    White("point light", point, 512u, 4096u);
    White("rect light", Panel(0.05f), 512u, 4096u);
}

// A clamp of the indirect light (indirectClamp) keeps a contribution's hue, and
// a path through dispersive glass contributes in its wavelength's channels, the
// brightest up to three times ordinary glass's. So where every contribution is
// clamped, as the path tracer's of a small lamp are, dispersive glass keeps the
// share E[w_k / max w] of what ordinary glass keeps in channel k: less than
// half, and least in blue. The light paths bring the same light in many small
// contributions below the limit: with the pass both images stay as they are.
void ClampedLight()
{
    const float limit = 0.01f;
    const float strength = Strength(1.5f, 60.0f);
    double kept[3] = {0.0, 0.0, 0.0};
    constexpr uint kSteps = 30000u;
    for (uint channel = 0u; channel < 3u; ++channel) {
        for (uint i = 0u; i < kSteps; ++i) {
            const float3 w = dispersionWeights(channel, dispersionWavelength(channel, (float(i) + 0.5f) / float(kSteps)));
            const double peak = 3.0 * kSteps * maxComponent(w);
            kept[0] += w.x / peak;
            kept[1] += w.y / peak;
            kept[2] += w.z / peak;
        }
    }
    const auto image = [&](float glass, float half, uint paths, uint rounds, float clamp) {
        return Render({Wedge(glass)}, Panel(half), Below(4.0f), paths, 0u, rounds, 7u, 12, kContributionIndirect, 0.01f,
                      clamp);
    };
    const Light plain = image(0.0f, 0.15f, 0u, 65536u, limit), dispersive = image(strength, 0.15f, 0u, 65536u, limit);
    for (int c = 0; c < 3; ++c) {
        const double ratio = dispersive.mean[c] / plain.mean[c];
        const double error = std::hypot(dispersive.error[c], ratio * plain.error[c]) / plain.mean[c];
        std::printf("clamped, channel %d: dispersive glass keeps %.4f (%.4f) of ordinary glass's light, expected %.4f\n", c,
                    ratio, error, kept[c]);
        Check(std::abs(ratio - kept[c]) <= 4.0 * error, "a clamp takes another share of the dispersed light");
        Check(error <= 0.01, "the clamped light is too noisy to tell");
    }
    for (const float glass : {0.0f, strength}) {
        // One seed: the same paths, clamped or not.
        const Light open = image(glass, 0.05f, 64u, 4096u, 0.0f), clamped = image(glass, 0.05f, 64u, 4096u, limit);
        for (int c = 0; c < 3; ++c) {
            const double ratio = clamped.mean[c] / open.mean[c];
            std::printf("clamped, %s glass, channel %d: the pass keeps %.4f of the light\n",
                        glass != 0.0f ? "dispersive" : "ordinary", c, ratio);
            Check(std::abs(ratio - 1.0) <= 0.01, "a clamp takes light from the light paths");
        }
    }
}

} // namespace

int main()
{
    SmoothEvents();
    Interiors();
    Emissions();
    Classification();
    CameraEnds();
    Dispersion();
    DispersiveScenes(4096u);
    WhiteLight();
    ClampedLight();
    if (failures) return 1;
    std::printf("caustic ok\n");
    return 0;
}
