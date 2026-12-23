// Heterogeneous volumes of the GPU kernels (integrator/volumes.h): the volume
// buffer (shared/gpu_volumes.h) read through PNanoVDB, its counters, and the
// step limits that bound a submission. resources.hlsl gives volumesBuffer()
// and volumeCountersBuffer(), the same buffer.

#pragma once

#include "shared/gpu_volumes.h"
#include "integrator/volume_grid.h"

// The lookups of the current path sample, and those of the thread not yet
// added to the submission's.
static uint g_volumeLookups;
static uint g_volumePending;

void gpu_volume_begin_path() { g_volumeLookups = 0u; }

uint gpu_volume_word(uint i) { return volumesBuffer()[i]; }
float gpu_volume_float(uint i) { return asfloat(volumesBuffer()[i]); }
float3 gpu_volume_float3(uint i) { return float3(gpu_volume_float(i), gpu_volume_float(i + 1u), gpu_volume_float(i + 2u)); }
float4 gpu_volume_float4(uint i) { return float4(gpu_volume_float3(i), gpu_volume_float(i + 3u)); }
uint gpu_volume_record_at(uint volume) { return kVolumeHeaderWords + volume * kVolumeRecordWords; }

VolumeRecord gpu_volume_record(uint volume)
{
    const uint i = gpu_volume_record_at(volume);
    VolumeRecord v;
    v.toIndex0 = gpu_volume_float4(i);
    v.toIndex1 = gpu_volume_float4(i + 4u);
    v.toIndex2 = gpu_volume_float4(i + 8u);
    v.boxMin = gpu_volume_float3(i + 12u);
    v.boxMax = gpu_volume_float3(i + 15u);
    v.sigmaA = gpu_volume_float3(i + 18u);
    v.sigmaS = gpu_volume_float3(i + 21u);
    v.g = gpu_volume_float(i + 24u);
    v.majorantScale = gpu_volume_float(i + 25u);
    v.cellsX = gpu_volume_word(i + 26u);
    v.cellsY = gpu_volume_word(i + 27u);
    v.cellsZ = gpu_volume_word(i + 28u);
    v.cellSize = gpu_volume_float3(i + 29u);
#if PRISM_FEATURE_VOLUME_MATERIALS
    v.tableSize = gpu_volume_word(i + kVolumeRecordTableSize);
    v.tableScale = gpu_volume_float(i + kVolumeRecordTableScale);
#else
    v.tableSize = 0u;
    v.tableScale = 0.0f;
#endif
    return v;
}

float3 gpu_volume_table(uint volume, uint node, uint column)
{
    const uint table = gpu_volume_word(gpu_volume_record_at(volume) + kVolumeRecordTable);
    return gpu_volume_float3(table + node * 6u + column * 3u);
}

float gpu_volume_density(uint volume, float3 index)
{
    ++g_volumeLookups;
    ++g_volumePending;
    const uint grid = gpu_volume_word(gpu_volume_record_at(volume) + kVolumeRecordGrid);
    return max(0.0f, volumeGridSampleIndex(volumesBuffer(), grid, index));
}

// Majorant cells count as lookups: empty ones cost time too.
float gpu_volume_majorant(uint volume, uint cell)
{
    ++g_volumeLookups;
    ++g_volumePending;
    return gpu_volume_float(gpu_volume_word(gpu_volume_record_at(volume) + kVolumeRecordMajorant) + cell);
}

void gpu_volume_count(uint word)
{
    RWStructuredBuffer<uint> b = volumeCountersBuffer();
    InterlockedAdd(b[word], 1u);
}

// Adds the thread's lookups to the submission's; returns the submission's before them.
uint gpu_volume_report()
{
    RWStructuredBuffer<uint> b = volumeCountersBuffer();
    uint before;
    InterlockedAdd(b[kVolumeWordLookups], g_volumePending, before);
    g_volumePending = 0u;
    return before;
}

// The rest of a path's lookups: most paths end before their first step.
void gpu_volume_end_path()
{
    if (g_volumePending > 0u) gpu_volume_report();
}

// Whether a walk may go on: the path sample has lookups left, and the
// submission too. The submission's limit bounds its work, whatever the volumes.
bool gpu_volume_steps_left()
{
    if (g_volumePending >= kVolumeLookupStep) {
        if (gpu_volume_report() >= gpu_volume_word(kVolumeWordSubmissionLimit)) g_volumeLookups = 0x7fffffffu;
    }
    return g_volumeLookups <= gpu_volume_word(kVolumeWordStepLimit);
}
