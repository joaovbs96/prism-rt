#include "volume_grid.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>

#if PRISM_HAS_OPENVDB
#include <nanovdb/tools/CreateNanoGrid.h>
#include <openvdb/openvdb.h>
#include <openvdb/tools/ChangeBackground.h>
#include <openvdb/tools/ValueTransformer.h>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

#include "core/fingerprint_records.h"
#include "core/utf8_locale.h"
#include "core/utf8_path.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <system_error>
#include <tuple>
#endif

namespace prism::volume {

Matrix4d WorldToIndex(Grid const& grid, Matrix4d const& objectToWorld)
{
    return (grid.indexToObject * objectToWorld).inverse();
}

std::string NonFiniteNote(Grid const& grid, std::string const& file)
{
    return (file.empty() ? std::string("a dense volume grid") : "volume file '" + file + "'") + " has " +
           std::to_string(grid.nonFiniteValues) + " NaN or infinite densities; they read as 0";
}

Placed PlaceDefault(std::shared_ptr<const Grid> grid, Matrix4d const& objectToWorld,
                    std::array<float, 3> const& extinction, std::array<float, 3> const& albedo, float anisotropy,
                    float unit)
{
    Placed placed;
    placed.worldToIndex = WorldToIndex(*grid, objectToWorld);
    placed.grid = std::move(grid);
    for (size_t c = 0; c < 3; ++c) {
        const float sigmaT = std::max(0.0f, extinction[c]) * unit;
        const float single = std::clamp(albedo[c], 0.0f, 1.0f);
        placed.sigmaS[c] = sigmaT * single;
        placed.sigmaA[c] = sigmaT - placed.sigmaS[c];
    }
    placed.g = std::isfinite(anisotropy) ? std::clamp(anisotropy, -0.99f, 0.99f) : 0.0f;
    return placed;
}

#if PRISM_HAS_OPENVDB

bool Supported() { return true; }

namespace {

// Majorant cells span at least this many voxels, and an axis has at most
// kMaxCells of them.
constexpr double kCellVoxels = 8.0;
constexpr uint32_t kMaxCells = 64u;
// A voxel's value reaches trilinear lookups within one voxel of it; the
// cells it bounds are found with this much more room, so lookups whose
// position rounds across a cell face stay bounded.
constexpr double kSupportPad = 1.01;

void InitializeOpenVdb()
{
    static std::once_flag once;
    std::call_once(once, [] { openvdb::initialize(); });
}

// Raises the atomic float `cell` to at least `value` (values >= 0 order as their bits).
void RaiseTo(std::atomic<uint32_t>& cell, float value)
{
    uint32_t bits;
    std::memcpy(&bits, &value, sizeof(bits));
    uint32_t current = cell.load(std::memory_order_relaxed);
    while (current < bits && !cell.compare_exchange_weak(current, bits, std::memory_order_relaxed)) {
    }
}

struct MajorantBuilder {
    Grid& grid;
    std::vector<std::atomic<uint32_t>> cells;
    explicit MajorantBuilder(Grid& g) : grid(g), cells(size_t(g.cells[0]) * g.cells[1] * g.cells[2]) {}

    // The cells a value over the voxels [lo, hi] (index coordinates) reaches.
    void add(openvdb::Coord const& lo, openvdb::Coord const& hi, float value)
    {
        if (!(value > 0.0f)) return;
        // Above the value by more than the rounding of a trilinear blend of it.
        const float bound = value * (1.0f + 1e-6f);
        int first[3], last[3];
        for (int a = 0; a < 3; ++a) {
            const double size = grid.cellSize[size_t(a)];
            const double origin = grid.boxMin[size_t(a)];
            const int cells = int(grid.cells[size_t(a)]);
            first[a] = std::clamp(int(std::floor((lo[a] - kSupportPad - origin) / size)), 0, cells - 1);
            last[a] = std::clamp(int(std::floor((hi[a] + kSupportPad - origin) / size)), 0, cells - 1);
        }
        for (int z = first[2]; z <= last[2]; ++z)
            for (int y = first[1]; y <= last[1]; ++y)
                for (int x = first[0]; x <= last[0]; ++x)
                    RaiseTo(cells[(size_t(z) * grid.cells[1] + size_t(y)) * grid.cells[0] + size_t(x)], bound);
    }
};

std::shared_ptr<const Grid> FromOpenVdb(openvdb::FloatGrid::Ptr source)
{
    if (!source->transform().isLinear())
        throw std::runtime_error("the grid's transform is not linear (frustum grids are not supported)");
    // A fog volume is 0 outside its active voxels: its inactive voxels hold
    // the background, 0 (OpenVDB's convention). PNanoVDB reads a leaf's
    // values whatever their active state and the majorant and the box cover
    // only active values, so inactive values are set to 0. Non-finite
    // densities read as 0 too.
    if (source->background() != 0.0f) openvdb::tools::changeBackground(source->tree(), 0.0f);
    openvdb::tools::foreach(source->tree().beginValueOff(), [](openvdb::FloatTree::ValueOffIter const& it) {
        if (*it != 0.0f) it.setValue(0.0f);
    });
    std::atomic<uint64_t> nonFinite{0};
    openvdb::tools::foreach(source->tree().beginValueOn(), [&](openvdb::FloatTree::ValueOnIter const& it) {
        if (!std::isfinite(*it)) {
            it.setValue(0.0f);
            nonFinite.fetch_add(1, std::memory_order_relaxed);
        }
    });

    auto grid = std::make_shared<Grid>();
    const openvdb::math::Mat4d m = source->transform().baseMap()->getAffineMap()->getMat4();
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) grid->indexToObject[size_t(r)][size_t(c)] = m(r, c);
    grid->activeVoxels = source->activeVoxelCount();
    grid->nonFiniteValues = nonFinite.load();

    const openvdb::CoordBBox active = source->evalActiveVoxelBoundingBox();
    if (active.empty()) {
        grid->boxMin = grid->boxMax = {0.0f, 0.0f, 0.0f};
        grid->majorant.assign(1, 0.0f);
    } else {
        for (int a = 0; a < 3; ++a) {
            grid->boxMin[size_t(a)] = float(active.min()[a] - 1);
            grid->boxMax[size_t(a)] = float(active.max()[a] + 1);
            const double extent = double(grid->boxMax[size_t(a)]) - double(grid->boxMin[size_t(a)]);
            grid->cells[size_t(a)] = std::clamp(uint32_t(std::ceil(extent / kCellVoxels)), 1u, kMaxCells);
            grid->cellSize[size_t(a)] = float(extent / double(grid->cells[size_t(a)]));
        }
        MajorantBuilder builder(*grid);
        // Voxels, per leaf: the largest value of each leaf's voxels over the
        // cells their supports reach (a leaf spans a few cells at most).
        std::vector<openvdb::FloatTree::LeafNodeType const*> leaves;
        leaves.reserve(source->tree().leafCount());
        for (auto leaf = source->tree().cbeginLeaf(); leaf; ++leaf) leaves.push_back(leaf.getLeaf());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, leaves.size()), [&](tbb::blocked_range<size_t> const& range) {
            for (size_t i = range.begin(); i != range.end(); ++i)
                for (auto voxel = leaves[i]->cbeginValueOn(); voxel; ++voxel) {
                    const openvdb::Coord c = voxel.getCoord();
                    builder.add(c, c, *voxel);
                }
        });
        // Active tiles of the internal nodes.
        auto tile = source->tree().cbeginValueOn();
        tile.setMaxDepth(tile.getLeafDepth() - 1);
        for (; tile; ++tile) {
            openvdb::CoordBBox box;
            tile.getBoundingBox(box);
            builder.add(box.min(), box.max(), *tile);
        }
        grid->majorant.resize(builder.cells.size());
        for (size_t i = 0; i < builder.cells.size(); ++i) {
            const uint32_t bits = builder.cells[i].load(std::memory_order_relaxed);
            std::memcpy(&grid->majorant[i], &bits, sizeof(float));
        }
    }

    auto handle = nanovdb::tools::createNanoGrid(*source);
    if (!handle.grid<float>()) throw std::runtime_error("the NanoVDB conversion failed");
    grid->words.resize((handle.gridSize() + 3) / 4, 0u);
    std::memcpy(grid->words.data(), handle.data(), handle.gridSize());
    return grid;
}

// A density grid of a file as a float grid: float grids as they are, double
// and half grids converted (values, transform and metadata); null for other
// value types.
openvdb::FloatGrid::Ptr AsFloatGrid(openvdb::GridBase::Ptr const& base)
{
    if (auto grid = openvdb::gridPtrCast<openvdb::FloatGrid>(base)) return grid;
    auto convert = [](auto const& source) {
        openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(std::make_shared<openvdb::FloatTree>(source.tree()));
        grid->setTransform(source.transform().copy());
        grid->insertMeta(source);
        return grid;
    };
    if (auto grid = openvdb::gridConstPtrCast<openvdb::DoubleGrid>(base)) return convert(*grid);
    if (auto grid = openvdb::gridConstPtrCast<openvdb::HalfGrid>(base)) return convert(*grid);
    return nullptr;
}

// A grid that can be a density: a float, double or half grid that is not a
// level set (a signed distance, whose narrow band is no density).
bool DensityCandidate(openvdb::GridBase const& grid)
{
    return (grid.isType<openvdb::FloatGrid>() || grid.isType<openvdb::DoubleGrid>() ||
            grid.isType<openvdb::HalfGrid>()) &&
           grid.getGridClass() != openvdb::GRID_LEVEL_SET;
}

// Throws when a length or a position in the file's header or in a grid's
// description lies past the end. OpenVDB reads on after a failed read, so a file
// that is cut short gives it random lengths and gigabytes of memory to fill.
void RejectIncomplete(std::filesystem::path const& path)
{
    std::error_code error;
    const uint64_t size = std::filesystem::file_size(path, error);
    std::ifstream file(path, std::ios::binary);
    if (error || !file) return;   // File::open says why
    uint64_t position = 0;
    auto check = [](bool inside) {
        if (!inside) throw std::runtime_error("the file is damaged or incomplete");
    };
    auto moveTo = [&](uint64_t next) {
        check(next >= position && next <= size);
        // A short way stays in the stream's buffer.
        if (next - position < 4096) file.ignore(std::streamsize(next - position));
        else file.seekg(std::streamoff(next));
        position = next;
    };
    auto read = [&](auto value) {
        check(sizeof(value) <= size - position);
        file.read(reinterpret_cast<char*>(&value), sizeof(value));
        position += sizeof(value);
        return value;
    };
    auto skipText = [&] {
        const uint32_t length = read(uint32_t(0));
        moveTo(position + length);
    };
    auto skipMetadata = [&] {
        const uint64_t entries = read(uint32_t(0));
        check(entries * 12 <= size - position);
        for (uint64_t i = 0; i < 3 * entries; ++i) skipText();   // name, type and value
    };

    if (size < 8 || read(int64_t(0)) != openvdb::OPENVDB_MAGIC) return;   // File::open rejects it
    const uint32_t version = read(uint32_t(0));
    if (version < 221 || version > 225) return;   // older ones are rejected, newer ones may differ
    // The compression: a byte in the header of version 221, then 4 bytes in each grid's description.
    const bool oneCompression = version == 221;
    moveTo(position + 2 * sizeof(uint32_t));   // the library's version
    const bool hasPositions = read(char(0)) != 0;
    moveTo(position + (oneCompression ? 1 : 0) + 36);   // the file's identifier
    skipMetadata();
    for (int32_t grids = read(int32_t(0)); grids > 0; --grids) {
        skipText();   // name
        skipText();   // type
        skipText();   // the grid whose tree it shares
        const uint64_t begin = read(uint64_t(0));
        read(uint64_t(0));   // the position of its voxels: 0 with a shared tree
        const uint64_t end = read(uint64_t(0));
        const uint64_t next = position;
        if (hasPositions) moveTo(begin);
        if (!oneCompression) moveTo(position + sizeof(uint32_t));
        skipMetadata();
        skipText();   // the type of its transform
        // Without positions, voxels of unknown size follow. Nothing reads the last grid's end: it may be 0.
        if (!hasPositions || (grids == 1 && end == 0)) return;
        position = next;
        file.seekg(std::streamoff(next));
        moveTo(end);
    }
}

// LoadGrid's reading and conversion; its errors don't name the file.
std::shared_ptr<const Grid> ReadGrid(std::string const& path, std::string const& name, int index)
{
    RejectIncomplete(Utf8Path(path));
    openvdb::GridBase::Ptr base;
    openvdb::io::File file(path);
    {
        const ScopedUtf8Locale fileNames;
        file.open();
    }
    if (!name.empty()) {
        if (!file.hasGrid(name)) throw std::runtime_error("no such grid");
        base = file.readGrid(name);
    } else {
        int position = 0;
        for (auto it = file.beginName(); it != file.endName(); ++it, ++position) {
            openvdb::GridBase::Ptr candidate = file.readGrid(it.gridName());
            if (index >= 0 ? position == index : DensityCandidate(*candidate)) {
                base = candidate;
                break;
            }
        }
        if (!base)
            throw std::runtime_error(index >= 0 ? "no grid at that index"
                                                : "no density grid (float, double or half, not a level set)");
    }
    file.close();
    if (base->getGridClass() == openvdb::GRID_LEVEL_SET)
        throw std::runtime_error("the grid is a level set (a signed distance), not a density");
    openvdb::FloatGrid::Ptr grid = AsFloatGrid(base);
    if (!grid) throw std::runtime_error("the grid is of type " + base->valueType() + ", not float, double or half");
    return FromOpenVdb(grid);
}

} // namespace

std::shared_ptr<const Grid> LoadGrid(std::string const& path, std::string const& name, int index)
{
    InitializeOpenVdb();
    try {
        // The grids in use, by file, grid and the file's stamp.
        using Key = std::tuple<std::string, std::string, int, std::string>;
        static std::mutex mutex;
        static std::map<Key, std::weak_ptr<const Grid>> grids;
        const Key key{path, name, index, fingerprint_records::FileStamp(Utf8Path(path))};
        {
            std::lock_guard lock(mutex);
            std::erase_if(grids, [](auto const& entry) { return entry.second.expired(); });
            if (auto const found = grids.find(key); found != grids.end())
                if (auto grid = found->second.lock()) return grid;
        }
        std::shared_ptr<const Grid> grid = ReadGrid(path, name, index);
        if (!std::get<3>(key).empty()) {
            std::lock_guard lock(mutex);
            grids[key] = grid;
        }
        return grid;
    } catch (std::exception const& e) {
        throw std::runtime_error("volume file '" + path + "'" + (name.empty() ? "" : ", grid '" + name + "'") + ": " +
                                 e.what());
    }
}

std::shared_ptr<const Grid> DenseGrid(std::array<int, 3> const& dims, float const* values,
                                      Matrix4d const& indexToObject)
{
    InitializeOpenVdb();
    if (dims[0] <= 0 || dims[1] <= 0 || dims[2] <= 0 || !values)
        throw std::runtime_error("a dense volume grid needs positive dimensions and values");
    openvdb::FloatGrid::Ptr grid = openvdb::FloatGrid::create(0.0f);
    openvdb::math::Mat4d m;
    for (int r = 0; r < 4; ++r)
        for (int c = 0; c < 4; ++c) m(r, c) = indexToObject[size_t(r)][size_t(c)];
    grid->setTransform(openvdb::math::Transform::createLinearTransform(m));
    auto accessor = grid->getAccessor();
    size_t i = 0;
    for (int z = 0; z < dims[2]; ++z)
        for (int y = 0; y < dims[1]; ++y)
            for (int x = 0; x < dims[0]; ++x, ++i)
                if (values[i] != 0.0f) accessor.setValue(openvdb::Coord(x, y, z), values[i]);
    return FromOpenVdb(grid);
}

#else

bool Supported() { return false; }

std::shared_ptr<const Grid> LoadGrid(std::string const& path, std::string const&, int)
{
    throw std::runtime_error("volume file '" + path + "': this build reads no volume grids (PRISM_ENABLE_OPENVDB)");
}

std::shared_ptr<const Grid> DenseGrid(std::array<int, 3> const&, float const*, Matrix4d const&)
{
    throw std::runtime_error("this build has no volume grids (PRISM_ENABLE_OPENVDB)");
}

#endif

} // namespace prism::volume
