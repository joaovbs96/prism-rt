// OpenVDB files read by the scene's volume grid code (src/scene/volume_grid.h)
// and looked up as the integrator does (shaders/integrator/volume_grid.h):
//   - a fog volume whose inactive voxels hold nonzero values: they read as 0
//     (OpenVDB's fog volume convention) and the majorant bounds every lookup;
//   - NaN and infinite densities read as 0;
//   - a majorant below the density is counted (volumeMajorantMiss);
//   - double and half grids load as float grids with the same values, and an
//     unnamed field takes the first fog grid;
//   - a level set is rejected, by name or as the only grid;
//   - a grid in use is shared until its file changes;
//   - a file whose name has characters outside ASCII is read by its UTF-8
//     name, with the code page of the system;
//   - a file that is cut short is an error that names it, also one with
//     several grids or a damaged header, which OpenVDB must not read.
//   prism_volume_grid_load_test <directory for the files>
#include "integrator/cpp/hlsl_math.h"
#include "integrator/types.h"
#include "integrator/volume_grid.h"
#include "integrator/volumes.h"
#include "core/utf8_path.h"
#include "device/cpu/cpu_volumes.h"

#include <openvdb/io/Stream.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetSphere.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <limits>
#include <memory>
#include <random>
#include <stdexcept>
#include <string>
#include <vector>

namespace {

int failures = 0;
std::filesystem::path directory;

void Check(bool ok, std::string const& what)
{
    if (!ok) {
        std::fprintf(stderr, "FAILED: %s\n", what.c_str());
        ++failures;
    }
}

using prism::device::CpuVolumes;

// The CPU backend's lookups; `majorantScale` lowers the majorant to test the
// counter of lookups above it.
struct TestBackend {
    std::shared_ptr<const CpuVolumes> volumes;
    float majorantScale = 1.0f;
    mutable uint64_t caps = 0, misses = 0;
    uint volumeCount() const { return volumes->volumeCount; }
    VolumeRecord volume(uint i) const { return volumes->records[i]; }
    float volumeDensity(uint i, float3 index) const
    {
        return max(0.0f, volumeGridSampleIndex(volumes->buffers[i], 0u, index));
    }
    float volumeMajorant(uint i, uint cell) const { return volumes->majorants[i][cell] * majorantScale; }
    bool volumeStepsLeft(uint steps) const { return steps <= kVolumeMaxSteps; }
    uint volumeEmissionCount() const { return uint(volumes->records.size()) - volumes->volumeCount; }
    float3 volumeTable(uint i, uint node, uint column) const
    {
        float const* entry = volumes->tables[i] + size_t(node) * 6u + size_t(column) * 3u;
        return float3(entry[0], entry[1], entry[2]);
    }
    void volumeStepCap() const { ++caps; }
    void volumeMajorantMiss() const { ++misses; }
};

std::shared_ptr<const CpuVolumes> Volumes(std::shared_ptr<const prism::volume::Grid> grid)
{
    auto set = std::make_shared<prism::volume::VolumeSet>();
    prism::volume::Placed placed;
    placed.grid = grid;
    placed.worldToIndex = prism::volume::WorldToIndex(*grid, prism::Matrix4d());
    placed.sigmaA = {0.5f, 0.5f, 0.5f};
    placed.sigmaS = {0.5f, 1.0f, 1.5f};
    set->volumes.push_back(placed);
    return CpuVolumes::Build(set);
}

std::string Write(std::string const& name, openvdb::GridPtrVec const& grids)
{
    const std::string path = (directory / name).string();
    openvdb::io::File file(path);
    file.write(grids);
    file.close();
    return path;
}

// Lookups at random points of the box above their cell's majorant.
size_t PointsAboveMajorant(TestBackend const& backend)
{
    const VolumeRecord v = backend.volume(0);
    std::mt19937 random(11);
    std::uniform_real_distribution<float> unit(0.0f, 1.0f);
    size_t over = 0;
    for (int i = 0; i < 100000; ++i) {
        const float3 p(v.boxMin.x + (v.boxMax.x - v.boxMin.x) * unit(random),
                       v.boxMin.y + (v.boxMax.y - v.boxMin.y) * unit(random),
                       v.boxMin.z + (v.boxMax.z - v.boxMin.z) * unit(random));
        const int x = std::clamp(int(std::floor((p.x - v.boxMin.x) / v.cellSize.x)), 0, int(v.cellsX) - 1);
        const int y = std::clamp(int(std::floor((p.y - v.boxMin.y) / v.cellSize.y)), 0, int(v.cellsY) - 1);
        const int z = std::clamp(int(std::floor((p.z - v.boxMin.z) / v.cellSize.z)), 0, int(v.cellsZ) - 1);
        const uint cell = (uint(z) * v.cellsY + uint(y)) * v.cellsX + uint(x);
        if (backend.volumeDensity(0, p) > backend.volumeMajorant(0, cell)) ++over;
    }
    return over;
}

// Delta tracking along rays across the box near the last active layer
// (index z in [15, 16]); returns the majorant misses.
uint64_t TrackAcross(TestBackend const& backend)
{
    for (int i = 0; i < 2000; ++i) {
        const float3 origin(-4.0f, 0.37f + 0.0071f * float(i % 97), 1.505f + 0.0009f * float(i % 100));
        volumeFlight(backend, origin, float3(1.0f, 0.03f, 0.0f), 0.0f, 40.0f, hashUint(uint(i) + 5u), float3(1.0f));
    }
    return backend.misses;
}

void InactiveValues()
{
    // 16^3 active voxels of density 1 (voxel size 0.1), and in the same
    // leaves inactive voxels of value 8 for z in [16, 23].
    auto grid = openvdb::FloatGrid::create(0.0f);
    grid->setName("density");
    grid->setTransform(openvdb::math::Transform::createLinearTransform(0.1));
    auto accessor = grid->getAccessor();
    for (int k = 0; k < 24; ++k)
        for (int j = 0; j < 16; ++j)
            for (int i = 0; i < 16; ++i) {
                if (k < 16) accessor.setValue(openvdb::Coord(i, j, k), 1.0f);
                else accessor.setValueOff(openvdb::Coord(i, j, k), 8.0f);
            }
    const std::string path = Write("inactive.vdb", {grid});
    const auto loaded = prism::volume::LoadGrid(path, "density", -1);
    const TestBackend backend{Volumes(loaded)};
    const float inside = backend.volumeDensity(0, float3(8.0f, 8.0f, 8.0f));
    const float inactive = backend.volumeDensity(0, float3(8.0f, 8.0f, 20.0f));
    std::printf("inactive values: active %.3f, inactive %.3f\n", inside, inactive);
    Check(inside == 1.0f, "an active voxel reads its value");
    Check(inactive == 0.0f, "inactive voxels read as 0 (the fog volume's background)");
    const size_t over = PointsAboveMajorant(backend);
    const uint64_t misses = TrackAcross(backend);
    std::printf("inactive values: %zu random points above the majorant, %llu misses while tracking\n", over,
                (unsigned long long)misses);
    Check(over == 0, "the majorant bounds every lookup of a grid with inactive values");
    Check(misses == 0, "no tracking lookup above the majorant");

    // The counter: the same grid with its majorant halved.
    const TestBackend low{backend.volumes, 0.5f};
    Check(TrackAcross(low) > 0, "lookups above a majorant are counted");
}

void NonFinite()
{
    auto grid = openvdb::FloatGrid::create(0.0f);
    grid->setName("density");
    auto accessor = grid->getAccessor();
    for (int k = 0; k < 8; ++k)
        for (int j = 0; j < 8; ++j)
            for (int i = 0; i < 8; ++i) accessor.setValue(openvdb::Coord(i, j, k), 2.0f);
    accessor.setValue(openvdb::Coord(3, 3, 3), std::numeric_limits<float>::quiet_NaN());
    accessor.setValue(openvdb::Coord(5, 5, 5), std::numeric_limits<float>::infinity());
    const auto loaded = prism::volume::LoadGrid(Write("nonfinite.vdb", {grid}), "density", -1);
    const TestBackend backend{Volumes(loaded)};
    const float atNan = backend.volumeDensity(0, float3(3.0f, 3.0f, 3.0f));
    const float beside = backend.volumeDensity(0, float3(3.5f, 3.0f, 3.0f));
    const float atInf = backend.volumeDensity(0, float3(5.0f, 5.0f, 5.0f));
    bool finiteMajorant = true;
    for (float m : loaded->majorant) finiteMajorant = finiteMajorant && std::isfinite(m);
    std::printf("non-finite values: %.3f %.3f %.3f, %llu reported\n", atNan, beside, atInf,
                (unsigned long long)loaded->nonFiniteValues);
    Check(atNan == 0.0f && atInf == 0.0f && beside == 1.0f, "NaN and infinite densities read as 0");
    Check(finiteMajorant, "the majorant stays finite");
    Check(loaded->nonFiniteValues == 2, "the non-finite values are counted");
}

template <typename GridType>
typename GridType::Ptr Blob(std::string const& name)
{
    using Value = typename GridType::ValueType;
    auto grid = GridType::create(Value(0.0f));
    grid->setName(name);
    grid->setGridClass(openvdb::GRID_FOG_VOLUME);
    grid->setTransform(openvdb::math::Transform::createLinearTransform(0.05));
    auto accessor = grid->getAccessor();
    for (int k = -6; k <= 6; ++k)
        for (int j = -6; j <= 6; ++j)
            for (int i = -6; i <= 6; ++i) {
                const int r2 = i * i + j * j + k * k;
                // Quarters, exact in half precision.
                if (r2 < 36) accessor.setValue(openvdb::Coord(i, j, k), Value(float(36 - r2) * 0.25f));
            }
    return grid;
}

void GridTypes()
{
    auto floatGrid = Blob<openvdb::FloatGrid>("float");
    auto doubleGrid = Blob<openvdb::DoubleGrid>("double");
    auto halfGrid = Blob<openvdb::HalfGrid>("half");
    auto level = openvdb::tools::createLevelSetSphere<openvdb::FloatGrid>(0.3f, openvdb::Vec3f(0.0f), 0.05f);
    level->setName("surface");
    const std::string path = Write("types.vdb", {level, doubleGrid, floatGrid, halfGrid});
    const TestBackend reference{Volumes(prism::volume::LoadGrid(path, "float", -1))};
    std::mt19937 random(3);
    std::uniform_real_distribution<float> coordinate(-7.0f, 7.0f);
    for (char const* name : {"double", "half", ""}) {
        std::shared_ptr<const prism::volume::Grid> grid;
        try {
            grid = prism::volume::LoadGrid(path, name, -1);
        } catch (std::exception const& e) {
            Check(false, std::string("the grid '") + name + "' loads: " + e.what());
            continue;
        }
        const TestBackend backend{Volumes(grid)};
        bool same = true;
        for (int i = 0; i < 2000 && same; ++i) {
            const float3 p(coordinate(random), coordinate(random), coordinate(random));
            same = backend.volumeDensity(0, p) == reference.volumeDensity(0, p);
        }
        Check(same, std::string("the grid '") + name + "' reads as the float grid");
        Check(grid->activeVoxels == floatGrid->activeVoxelCount(), std::string("the grid '") + name + "' keeps its voxels");
    }
    // A level set, by name and as the only grid of a file.
    const std::string only = Write("level_set.vdb", {level});
    for (auto [file, name] : {std::pair{path, std::string("surface")}, std::pair{only, std::string()}}) {
        std::string message;
        try {
            prism::volume::LoadGrid(file, name, -1);
        } catch (std::exception const& e) {
            message = e.what();
        }
        std::printf("level set: %s\n", message.c_str());
        Check(message.find("level set") != std::string::npos, "a level set grid is rejected");
    }
}

void Sharing()
{
    auto write = [](std::vector<float> const& values) {
        openvdb::GridPtrVec grids;
        for (char const* name : {"density", "other"}) {
            auto grid = openvdb::FloatGrid::create(0.0f);
            grid->setName(name);
            auto accessor = grid->getAccessor();
            for (size_t i = 0; i < values.size(); ++i)
                accessor.setValue(openvdb::Coord(int(i) * 20, 0, 0), values[i]);
            grids.push_back(grid);
        }
        return Write("shared.vdb", grids);
    };
    const std::string path = write({1.0f});
    const auto first = prism::volume::LoadGrid(path, "density", -1);
    Check(prism::volume::LoadGrid(path, "density", -1) == first, "a grid in use is shared");
    Check(prism::volume::LoadGrid(path, "other", -1) != first, "another grid of the file is its own");
    write({2.0f, 2.0f});
    const auto changed = prism::volume::LoadGrid(path, "density", -1);
    Check(changed != first && changed->activeVoxels == 2, "a file that changed is read again");
    Check(first->activeVoxels == 1, "a grid in use keeps its values");
}

void NonAsciiName()
{
    const std::string plain = Write("cloud.vdb", {Blob<openvdb::FloatGrid>("density")});
    // Characters inside and outside the Windows code page.
    const std::string name = "Wolke \xC3\xBC \xC3\xA9 \xE5\xA0\xB4\xE9\x9D\xA2.vdb";
    const std::filesystem::path path = directory / prism::Utf8Path(name);
    std::filesystem::copy_file(plain, path, std::filesystem::copy_options::overwrite_existing);
    try {
        const auto grid = prism::volume::LoadGrid(prism::Utf8(path), "density", -1);
        const auto reference = prism::volume::LoadGrid(plain, "density", -1);
        Check(grid->activeVoxels == reference->activeVoxels, "a file with another name has the same grid");
        Check(prism::volume::LoadGrid(prism::Utf8(path), "density", -1) == grid, "its grid in use is shared");
    } catch (std::exception const& e) {
        Check(false, std::string("a file with a name outside ASCII loads: ") + e.what());
    }
}

void CutShort()
{
    const std::string path = Write("cut.vdb", {Blob<openvdb::FloatGrid>("density")});
    const auto size = std::filesystem::file_size(path);
    for (int eighths = 7; eighths > 0; --eighths) {
        std::filesystem::resize_file(path, size * uintmax_t(eighths) / 8);
        std::string message;
        try {
            prism::volume::LoadGrid(path, "density", -1);
        } catch (std::exception const& e) {
            message = e.what();
        }
        std::printf("%d/8 of a file: %s\n", eighths, message.c_str());
        Check(message.find("cut.vdb") != std::string::npos, "a file that is cut short is an error that names it");
    }
}

// The error of loading a grid of a file, empty when it loads.
std::string LoadError(std::string const& path, std::string const& name)
{
    try {
        return prism::volume::LoadGrid(path, name, -1)->activeVoxels > 0 ? "" : "no active voxels";
    } catch (std::exception const& e) {
        return e.what();
    }
}

std::string WriteBytes(std::string const& name, std::string const& bytes)
{
    const std::filesystem::path path = directory / name;
    std::ofstream(path, std::ios::binary).write(bytes.data(), std::streamsize(bytes.size()));
    return path.string();
}

std::string Bytes(std::string const& path)
{
    std::ifstream file(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(file), {});
}

// Whole files with several grids load; one that is cut short or has a damaged
// header is rejected before OpenVDB reads it.
void Incomplete()
{
    auto density = Blob<openvdb::FloatGrid>("density");
    // A grid that shares its tree with the first, as OpenVDB writes instances.
    auto smoke = density->copyWithNewTree();
    smoke->setName("smoke");
    smoke->setTree(density->treePtr());
    const openvdb::GridPtrVec grids{density, Blob<openvdb::FloatGrid>("temperature"), smoke};
    const std::string path = Write("several.vdb", grids);
    const std::string bytes = Bytes(path);
    // A file without the grids' positions, for writers that cannot go back.
    const std::string streamed = (directory / "streamed.vdb").string();
    {
        std::ofstream file(streamed, std::ios::binary);
        openvdb::io::Stream(file).write(grids);
    }
    // The end of the last grid, which nothing reads, missing.
    std::string one = Bytes(Write("one.vdb", {density}));
    const uint64_t end = one.size();
    const size_t at = one.find(std::string(reinterpret_cast<char const*>(&end), sizeof(end)));
    Check(at < 200, "the end of a file's only grid is in its list");
    if (at < 200) one.replace(at, sizeof(end), std::string(sizeof(end), '\0'));
    for (char const* name : {"density", "temperature", "smoke"}) {
        Check(LoadError(path, name).empty(), "a whole file with several grids loads: " + LoadError(path, name));
        Check(LoadError(streamed, name).empty(), "a file without positions loads: " + LoadError(streamed, name));
    }
    const std::string open = WriteBytes("no-end.vdb", one);
    Check(LoadError(open, "density").empty(), "a file without its last end loads: " + LoadError(open, "density"));

    const std::string rejected = "damaged or incomplete";
    for (size_t size = 9; size < bytes.size(); size += 1 + bytes.size() / 97) {
        const std::string error = LoadError(WriteBytes("several-cut.vdb", bytes.substr(0, size)), "density");
        Check(error.find(rejected) != std::string::npos, "several grids cut short are rejected: " + error);
    }
    // The number of the file's metadata entries follows its 57-byte header.
    std::string damaged = bytes;
    damaged.replace(57, 4, "\xff\xff\xff\x7f");
    Check(LoadError(WriteBytes("damaged.vdb", damaged), "density").find(rejected) != std::string::npos,
          "a damaged header is rejected");
    Check(LoadError(WriteBytes("text.vdb", "text"), "").find("not a VDB file") != std::string::npos,
          "a file of another kind keeps OpenVDB's error");
}

} // namespace

int main(int argc, char** argv)
{
    if (argc != 2) {
        std::fprintf(stderr, "usage: prism_volume_grid_load_test <directory>\n");
        return 2;
    }
    directory = argv[1];
    std::filesystem::create_directories(directory);
    openvdb::initialize();
    InactiveValues();
    NonFinite();
    GridTypes();
    Sharing();
    NonAsciiName();
    CutShort();
    Incomplete();
    if (failures) return 1;
    std::printf("volume grid loading: ok\n");
    return 0;
}
