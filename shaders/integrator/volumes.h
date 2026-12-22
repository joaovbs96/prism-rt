#pragma once

// Heterogeneous volumes (density grids) of the shared path tracer: the
// volume records, the majorant grid's DDA, delta tracking for free flight and
// ratio tracking for transmittance. Compiled as C++ (after
// shaders/integrator/cpp/hlsl_math.h) and as HLSL.
//
// A volume is a box in its grid's index space, a density field sampled by
// the backend (trilinear, negative values read as 0) and constant
// coefficients per unit density: sigma_t(x) = density(x) (sigmaA + sigmaS).
// The ray is mapped to index space once per segment and keeps its parameter:
// a collision rate per world distance is one per unit of the parameter times
// the length of the ray's direction (VolumeSegment::scale).
//
// Every volume is tracked against a grey majorant (the cell's largest
// density times the largest channel of sigmaA + sigmaS), so null collisions
// are placed independently of the channel and 1 - sigma_t / majorant lies in
// [0, 1] for every channel. Free flight decides real or null collisions with
// one hero channel per tracker; the weight is the one-sample balance
// heuristic over the three channels (spectral MIS), which reduces to the
// product N of the null factors (1 - sigma_t,c / majorant):
//   no collision before the end     N_c / avg(N)
//   a real collision                N_c sigmaS_c / avg(N_k sigmaT_k)
// Overlapping volumes are independent trackers; the nearest real collision
// wins (superposed collision processes).
//
// The backend provides:
//   uint         volumeCount()
//   VolumeRecord volume(uint i)
//   float        volumeDensity(uint i, float3 indexPosition)  trilinear, >= 0
//   float        volumeMajorant(uint i, uint cell)            largest density a trilinear
//                                                             lookup in the cell can return
//   void         volumeMajorantMiss()                         counts a lookup above it
//   bool         volumeStepsLeft(uint steps)                  a walk may do its `steps`th collision
// and, for the path tracer's scattering events in volumes (path_tracer.h):
//   int          maxVolumeDepth()                             scattering events in volumes per path
//   void         volumeEventCap()                             counts a path ended at kMaxVolumeEvents

#include "types.h"

// An in-out parameter: a reference in C++, inout in HLSL.
#ifndef PRISM_INOUT
#ifdef __HLSL_VERSION
#define PRISM_INOUT(T) inout T
#else
#define PRISM_INOUT(T) T&
#endif
#endif

// One volume (MakeVolumeRecord in src/device/volume_record.h builds it).
struct VolumeRecord {
    // World to index space, rows of a 3x4 affine map: index = (dot(row.xyz, p) + row.w).
    float4 toIndex0;
    float4 toIndex1;
    float4 toIndex2;
    // The index-space box where the density may be nonzero.
    float3 boxMin;
    float3 boxMax;
    // Coefficients per unit density, per scene unit.
    float3 sigmaA;
    float3 sigmaS;
    float g;              // Henyey-Greenstein anisotropy
    float majorantScale;  // the largest channel of sigmaA + sigmaS
    // The majorant grid over the box: cells per axis and their size (index units).
    uint cellsX;
    uint cellsY;
    uint cellsZ;
    float3 cellSize;
};

// Free-flight and transmittance walks of the CPU stop after this many
// collisions on one segment of one volume (the GPU devices bound a path's
// lookups: gpu_volumes.hlsl). The path ends there, counted by volumeStepCap.
static const uint kVolumeMaxSteps = 1u << 20u;

// Ratio tracking plays Russian roulette once the transmittance estimate
// falls below this.
static const float kVolumeRouletteThreshold = 0.1f;

// A white-noise stream for one tracker (lowbias32 over a counter): integer
// operations only, so every device draws the same numbers from a seed.
struct VolumeRng {
    uint state;
    float next()
    {
        state += 0x9e3779b9u;
        return uintToUnit(hashUint(state));
    }
};

inline VolumeRng volumeRng(uint seed, uint volume)
{
    VolumeRng rng;
    rng.state = hashUint(hashCombine(seed, hashUint(volume + 0x632be5abu)));
    return rng;
}

// A ray in a volume's index space, and the part of [tmin, tmax] inside its box.
struct VolumeSegment {
    float3 origin;
    float3 direction;
    float scale;     // world distance per unit of the ray parameter
    float t0;
    float t1;
    bool overlaps;
};

inline float3 volumeToIndexPoint(VolumeRecord v, float3 p)
{
    return float3(dot(float3(v.toIndex0.x, v.toIndex0.y, v.toIndex0.z), p) + v.toIndex0.w,
                  dot(float3(v.toIndex1.x, v.toIndex1.y, v.toIndex1.z), p) + v.toIndex1.w,
                  dot(float3(v.toIndex2.x, v.toIndex2.y, v.toIndex2.z), p) + v.toIndex2.w);
}

inline float3 volumeToIndexVector(VolumeRecord v, float3 d)
{
    return float3(dot(float3(v.toIndex0.x, v.toIndex0.y, v.toIndex0.z), d),
                  dot(float3(v.toIndex1.x, v.toIndex1.y, v.toIndex1.z), d),
                  dot(float3(v.toIndex2.x, v.toIndex2.y, v.toIndex2.z), d));
}

// One slab of the box test: narrows [t0, t1] to where o + t d lies in [lo, hi].
inline void volumeSlab(float o, float d, float lo, float hi, PRISM_INOUT(float) t0, PRISM_INOUT(float) t1)
{
    if (d == 0.0f) {
        if (o < lo || o > hi) t1 = -1.0f;
        return;
    }
    const float a = (lo - o) / d;
    const float b = (hi - o) / d;
    t0 = max(t0, min(a, b));
    t1 = min(t1, max(a, b));
}

inline VolumeSegment volumeSegment(VolumeRecord v, float3 origin, float3 direction, float tmin, float tmax)
{
    VolumeSegment s;
    s.origin = volumeToIndexPoint(v, origin);
    s.direction = volumeToIndexVector(v, direction);
    s.scale = length(direction);
    float t0 = tmin;
    float t1 = tmax;
    volumeSlab(s.origin.x, s.direction.x, v.boxMin.x, v.boxMax.x, t0, t1);
    volumeSlab(s.origin.y, s.direction.y, v.boxMin.y, v.boxMax.y, t0, t1);
    volumeSlab(s.origin.z, s.direction.z, v.boxMin.z, v.boxMax.z, t0, t1);
    s.t0 = t0;
    s.t1 = t1;
    s.overlaps = t1 > t0;
    return s;
}

// A 3D DDA over the majorant cells a segment crosses (Amanatides and Woo;
// pbrt-v4's DDAMajorantIterator): the current cell, the ray parameter where
// the segment leaves it along each axis, and the parameter step per cell.
struct VolumeDda {
    int x;
    int y;
    int z;
    int stepX;
    int stepY;
    int stepZ;
    float nextX;
    float nextY;
    float nextZ;
    float deltaX;
    float deltaY;
    float deltaZ;
    float t;     // the start of the current cell's part of the segment
    float tEnd;
    bool done;
};

inline void volumeDdaAxis(float p, float o, float d, float lo, float size, int cells, float t,
                          PRISM_INOUT(int) cell, PRISM_INOUT(int) step, PRISM_INOUT(float) next,
                          PRISM_INOUT(float) delta)
{
    cell = max(0, min(int(floor((p - lo) / size)), cells - 1));
    if (d > 0.0f) {
        step = 1;
        next = t + (lo + float(cell + 1) * size - p) / d;
        delta = size / d;
    } else if (d < 0.0f) {
        step = -1;
        next = t + (lo + float(cell) * size - p) / d;
        delta = -size / d;
    } else {
        step = 0;
        next = infinity();
        delta = infinity();
    }
}

inline VolumeDda volumeDda(VolumeRecord v, VolumeSegment s, float tEnd)
{
    VolumeDda dda;
    dda.t = s.t0;
    dda.tEnd = min(s.t1, tEnd);
    dda.done = !(dda.tEnd > dda.t);
    const float3 p = s.origin + s.direction * s.t0;
    volumeDdaAxis(p.x, s.origin.x, s.direction.x, v.boxMin.x, v.cellSize.x, int(v.cellsX), s.t0, dda.x, dda.stepX,
                  dda.nextX, dda.deltaX);
    volumeDdaAxis(p.y, s.origin.y, s.direction.y, v.boxMin.y, v.cellSize.y, int(v.cellsY), s.t0, dda.y, dda.stepY,
                  dda.nextY, dda.deltaY);
    volumeDdaAxis(p.z, s.origin.z, s.direction.z, v.boxMin.z, v.cellSize.z, int(v.cellsZ), s.t0, dda.z, dda.stepZ,
                  dda.nextZ, dda.deltaZ);
    return dda;
}

inline uint volumeDdaCell(VolumeRecord v, VolumeDda dda)
{
    return (uint(dda.z) * v.cellsY + uint(dda.y)) * v.cellsX + uint(dda.x);
}

// The end of the current cell's part of the segment.
inline float volumeDdaCellEnd(VolumeDda dda) { return min(min(dda.nextX, min(dda.nextY, dda.nextZ)), dda.tEnd); }

// Moves to the next cell along the segment (done past its end or the grid).
inline void volumeDdaAdvance(VolumeRecord v, PRISM_INOUT(VolumeDda) dda)
{
    const float next = min(dda.nextX, min(dda.nextY, dda.nextZ));
    if (!(next < dda.tEnd)) {
        dda.done = true;
        return;
    }
    dda.t = next;
    if (dda.nextX == next) {
        dda.x += dda.stepX;
        dda.nextX += dda.deltaX;
        if (dda.x < 0 || dda.x >= int(v.cellsX)) dda.done = true;
    } else if (dda.nextY == next) {
        dda.y += dda.stepY;
        dda.nextY += dda.deltaY;
        if (dda.y < 0 || dda.y >= int(v.cellsY)) dda.done = true;
    } else {
        dda.z += dda.stepZ;
        dda.nextZ += dda.deltaZ;
        if (dda.z < 0 || dda.z >= int(v.cellsZ)) dda.done = true;
    }
}

inline float3 volumeExtinction(VolumeRecord v) { return v.sigmaA + v.sigmaS; }

inline float volumeChannel(float3 c, uint i) { return i == 0u ? c.x : (i == 1u ? c.y : c.z); }

inline float3 volumePositive(float3 c) { return float3(max(c.x, 0.0f), max(c.y, 0.0f), max(c.z, 0.0f)); }

inline float volumeAverage(float3 c) { return (c.x + c.y + c.z) * (1.0f / 3.0f); }

// Rescales a product of null factors whose largest channel became small:
// every weight is a ratio of such products, so the scale is free.
inline float3 volumeRenormalized(float3 n)
{
    const float peak = maxComponent(n);
    return peak > 0.0f && peak < 1e-10f ? n * (1.0f / peak) : n;
}

// Delta tracking through one volume over [s.t0, min(s.t1, tEnd)]: the first
// real collision (collided, t) and the product of the null factors before it.
struct VolumeTrack {
    float t;
    float3 nulls;
    bool collided;
    bool capped;   // no steps left (volumeStepsLeft)
};

template <typename Backend>
VolumeTrack volumeDeltaTrack(PRISM_IN(Backend) backend, uint index, VolumeRecord v, VolumeSegment s, float tEnd,
                             uint seed)
{
    VolumeTrack track;
    track.t = tEnd;
    track.nulls = (float3)1.0f;
    track.collided = false;
    track.capped = false;
    VolumeRng rng = volumeRng(seed, index);
    const uint hero = min(uint(rng.next() * 3.0f), 2u);
    const float3 extinction = volumeExtinction(v);
    const float heroExtinction = volumeChannel(extinction, hero);
    VolumeDda dda = volumeDda(v, s, tEnd);
    uint steps = 0u;
    while (!dda.done) {
        const float majorant = backend.volumeMajorant(index, volumeDdaCell(v, dda)) * v.majorantScale;
        const float cellEnd = volumeDdaCellEnd(dda);
        if (majorant > 0.0f) {
            float t = dda.t;
            for (;;) {
                t -= log(rng.next()) / (majorant * s.scale);
                if (!(t < cellEnd)) break;
                if (!backend.volumeStepsLeft(++steps)) {
                    track.capped = true;
                    return track;
                }
                const float density = backend.volumeDensity(index, s.origin + s.direction * t);
                if (density * v.majorantScale > majorant) backend.volumeMajorantMiss();
                const float3 sigmaT = extinction * density;
                if (rng.next() * majorant < heroExtinction * density) {
                    track.t = t;
                    track.collided = true;
                    return track;
                }
                track.nulls = volumeRenormalized(track.nulls * volumePositive((float3)1.0f - sigmaT / majorant));
            }
        }
        volumeDdaAdvance(v, dda);
    }
    return track;
}

// Ratio tracking through one volume over [s.t0, min(s.t1, tEnd)]: an
// unbiased estimate of the transmittance per channel, `scale` the estimate
// before this volume (Russian roulette when the product gets small).
template <typename Backend>
float3 volumeRatioTrack(PRISM_IN(Backend) backend, uint index, VolumeRecord v, VolumeSegment s, float tEnd, uint seed,
                        float3 scale, PRISM_INOUT(bool) capped)
{
    float3 transmittance = scale;
    VolumeRng rng = volumeRng(seed, index);
    const float3 extinction = volumeExtinction(v);
    VolumeDda dda = volumeDda(v, s, tEnd);
    uint steps = 0u;
    while (!dda.done) {
        const float majorant = backend.volumeMajorant(index, volumeDdaCell(v, dda)) * v.majorantScale;
        const float cellEnd = volumeDdaCellEnd(dda);
        if (majorant > 0.0f) {
            float t = dda.t;
            for (;;) {
                t -= log(rng.next()) / (majorant * s.scale);
                if (!(t < cellEnd)) break;
                if (!backend.volumeStepsLeft(++steps)) {
                    capped = true;
                    return (float3)0.0f;
                }
                const float density = backend.volumeDensity(index, s.origin + s.direction * t);
                if (density * v.majorantScale > majorant) backend.volumeMajorantMiss();
                transmittance *= volumePositive((float3)1.0f - extinction * (density / majorant));
                const float peak = maxComponent(transmittance);
                if (peak < kVolumeRouletteThreshold) {
                    const float survival = peak / kVolumeRouletteThreshold;
                    if (!(rng.next() < survival)) return (float3)0.0f;
                    transmittance *= 1.0f / survival;
                }
            }
        }
        volumeDdaAdvance(v, dda);
    }
    return transmittance;
}

// Free flight through every volume on a ray segment [tmin, tmax].
struct VolumeFlight {
    bool overlaps;   // some volume box overlaps the segment
    bool collided;   // a real collision before tmax
    bool capped;     // a walk had no steps left (the path ends)
    float t;
    uint volume;
    float3 weight;   // the path's weight factor (see the top of this file)
};

// Whether a ray segment overlaps some volume's box (no random numbers).
template <typename Backend>
bool volumesOverlap(PRISM_IN(Backend) backend, float3 origin, float3 direction, float tmin, float tmax)
{
    const uint count = backend.volumeCount();
    for (uint i = 0u; i < count; ++i)
        if (volumeSegment(backend.volume(i), origin, direction, tmin, tmax).overlaps) return true;
    return false;
}

// Delta tracking of every volume the segment overlaps, each with its own
// stream from `seed`. A tracker that collides first becomes the winner and
// the later ones track only up to it; the trackers before it ran past it, so
// they are replayed (the same stream, the same decisions) up to the winner's
// collision for their null factors there.
template <typename Backend>
VolumeFlight volumeFlight(PRISM_IN(Backend) backend, float3 origin, float3 direction, float tmin, float tmax, uint seed)
{
    VolumeFlight flight;
    flight.overlaps = false;
    flight.collided = false;
    flight.capped = false;
    flight.t = tmax;
    flight.volume = 0u;
    flight.weight = (float3)1.0f;
    float3 survived = (float3)1.0f;  // the survival weights since the winner (or all)
    float3 winnerNulls = (float3)1.0f;
    const uint count = backend.volumeCount();
    for (uint i = 0u; i < count; ++i) {
        const VolumeRecord v = backend.volume(i);
        const VolumeSegment s = volumeSegment(v, origin, direction, tmin, flight.t);
        if (!s.overlaps) continue;
        flight.overlaps = true;
        const VolumeTrack track = volumeDeltaTrack(backend, i, v, s, flight.t, seed);
        if (track.capped) {
            flight.capped = true;
            return flight;
        }
        if (track.collided) {
            flight.collided = true;
            flight.t = track.t;
            flight.volume = i;
            winnerNulls = track.nulls;
            survived = (float3)1.0f;
        } else {
            survived *= track.nulls / volumeAverage(track.nulls);
        }
    }
    if (!flight.collided) {
        flight.weight = survived;
        return flight;
    }
    for (uint j = 0u; j < flight.volume; ++j) {
        const VolumeRecord v = backend.volume(j);
        const VolumeSegment s = volumeSegment(v, origin, direction, tmin, flight.t);
        if (!s.overlaps) continue;
        const VolumeTrack track = volumeDeltaTrack(backend, j, v, s, flight.t, seed);
        if (track.capped) {
            flight.capped = true;
            return flight;
        }
        survived *= track.nulls / volumeAverage(track.nulls);
    }
    const VolumeRecord winner = backend.volume(flight.volume);
    flight.weight = survived * winnerNulls * winner.sigmaS / volumeAverage(winnerNulls * volumeExtinction(winner));
    return flight;
}

// The transmittance through every volume on a ray segment [tmin, tmax]
// (ratio tracking), each volume with its own stream from `seed`.
template <typename Backend>
float3 volumeTransmittance(PRISM_IN(Backend) backend, float3 origin, float3 direction, float tmin, float tmax,
                           uint seed, PRISM_INOUT(bool) capped)
{
    float3 transmittance = (float3)1.0f;
    const uint count = backend.volumeCount();
    for (uint i = 0u; i < count; ++i) {
        const VolumeRecord v = backend.volume(i);
        const VolumeSegment s = volumeSegment(v, origin, direction, tmin, tmax);
        if (!s.overlaps) continue;
        transmittance = volumeRatioTrack(backend, i, v, s, tmax, seed, transmittance, capped);
        if (!(maxComponent(transmittance) > 0.0f)) return (float3)0.0f;
    }
    return transmittance;
}
