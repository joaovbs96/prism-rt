#pragma once

// The volume buffer of the GPU kernels (PRISM_FEATURE_VOLUMES), 32-bit words:
// a header, the volumes' records, then the distinct grids, each its NanoVDB
// words and its majorants. Compiled as C++ and as HLSL.

// Header words. The first ones are written by the kernels.
static const uint kVolumeWordStepCaps = 0;       // paths ended at a step limit
static const uint kVolumeWordMajorantMisses = 1; // lookups above their majorant
static const uint kVolumeWordEventCaps = 2;      // paths ended at the media's event cap
static const uint kVolumeWordLookups = 3;        // lookups of the current submission
static const uint kVolumeWordCount = 4;          // volumes
static const uint kVolumeWordMaxDepth = 5;       // scattering events in volumes per path
static const uint kVolumeWordStepLimit = 6;      // lookups per path sample
static const uint kVolumeWordSubmissionLimit = 7; // lookups per submission
static const uint kVolumeHeaderWords = 16;

// A record: VolumeRecord (integrator/volumes.h) member by member, then where
// its grid is. Word 34 is kept for a buffer index (0: this buffer).
static const uint kVolumeRecordWords = 40;
static const uint kVolumeRecordGrid = 32;     // byte offset of the grid
static const uint kVolumeRecordMajorant = 33; // word offset of the majorants

// Threads add their lookups to kVolumeWordLookups in steps of this many.
static const uint kVolumeLookupStep = 1024;
