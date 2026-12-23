// PlacementTable against std::map, with copies that share chunks, and the
// object space made from a placement's transform against its world's.
// SharedValues: equal values share an entry until its last user goes.
// InstanceTable: records hold every field of an InstanceDesc, and a move
// copies none of an instance's primvars, link categories or samples.
#include "core/object_space.h"
#include "scene/instance_table.h"
#include "scene/placement_table.h"
#include "scene/shared_values.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <map>
#include <new>
#include <random>
#include <string>

// Every allocation of the test is counted: what a copy of a vector or string takes.
static std::atomic<size_t> allocatedBytes{0};
void* operator new(size_t size)
{
    allocatedBytes += size;
    if (void* memory = std::malloc(size ? size : 1)) return memory;
    throw std::bad_alloc();
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, size_t) noexcept { std::free(memory); }

namespace {

int failures = 0;
void check(bool condition, std::string const& message)
{
    if (condition) return;
    std::cerr << "FAILED: " << message << '\n';
    ++failures;
}

using Table = prism::PlacementTable<std::shared_ptr<int>>;

bool same(Table const& table, std::map<int, std::shared_ptr<int>> const& expected)
{
    if (table.size() != expected.size() || table.empty() != expected.empty()) return false;
    auto next = expected.begin();
    for (auto const& [id, value] : table) {
        if (next == expected.end() || next->first != id || next->second != value) return false;
        ++next;
    }
    for (auto const& [id, value] : expected)
        if (!table.contains(id) || table.at(id) != value || table.find(id)->second != value) return false;
    return next == expected.end();
}

void sharing()
{
    Table a;
    for (int i = 0; i < 1000; ++i) a[i] = std::make_shared<int>(i);
    Table b = a;
    std::shared_ptr<int> const* before = a.get(600);
    check(b.get(600) == before, "a copy shares the chunks");
    b[600] = std::make_shared<int>(-1);
    check(a.get(600) == before && *a.at(600) == 600 && *b.at(600) == -1, "a write leaves the other table as it was");
    check(!a.sharesChunk(b, 600) && a.sharesChunk(b, 0) && a.get(0) == b.get(0), "only the written chunk is copied");
    std::shared_ptr<int> const* written = b.get(600);
    b[601] = std::make_shared<int>(-2);
    check(b.get(600) == written, "a chunk of one table is written in place");
    check(*a.at(601) == 601 && *b.at(255) == 255, "the other values are the same");
    b.erase(0);
    check(a.contains(0) && !b.contains(0) && a.size() == 1000 && b.size() == 999, "an erase leaves the other table");
    std::weak_ptr<int> released = b.at(600);
    b.erase(600);
    check(released.expired(), "an erased value is released");
}

void againstMap()
{
    std::mt19937 random(5);
    std::vector<std::pair<Table, std::map<int, std::shared_ptr<int>>>> banks(3);
    for (int step = 0; step < 20000; ++step) {
        auto& [table, map] = banks[random() % banks.size()];
        const int id = int(random() % 5) == 0 ? int(random() % 200000) : int(random() % 900);
        switch (random() % 8) {
        case 0: check(table.erase(id) == map.erase(id), "erase finds what the map holds"); break;
        case 1:
            if (step % 200 == 1) banks[random() % banks.size()] = std::pair(table, map);
            break;
        case 2: {
            auto value = std::make_shared<int>(step);
            table.emplace(id, value);
            map.emplace(id, value);
            break;
        }
        default: table[id] = map[id] = std::make_shared<int>(step);
        }
        if (step % 997 == 0)
            for (auto const& bank : banks) check(same(bank.first, bank.second), "the table equals the map");
    }
    for (auto const& bank : banks) check(same(bank.first, bank.second), "the table equals the map at the end");
    check(banks[0].first == Table(banks[0].first), "equal tables compare equal");
}

void objectSpaces()
{
    std::mt19937 random(9);
    std::uniform_real_distribution<double> u(-3.0, 3.0);
    for (int i = 0; i < 20000; ++i) {
        prism::Matrix4d world;
        for (int r = 0; r < 4; ++r)
            for (int c = 0; c < 3; ++c) world[size_t(r)][c] = r == 3 ? 1000.0 * u(random) : u(random);
        const prism::ObjectTransform a = prism::ObjectTransformOf(world);
        const prism::ObjectTransform b = prism::ObjectTransformOf(prism::PlacementTransformOf(world, true));
        // The first three rows: MDL implies the last.
        check(std::memcmp(a.toWorld, b.toWorld, 48) == 0 && std::memcmp(a.toObject, b.toObject, 48) == 0,
              "a placement's object space is its world's, bit for bit");
        if (failures) return;
    }
    check(!prism::PlacementTransformOf(prism::Matrix4d(), true).object, "the identity is world space");
}

struct Named {
    int name = 0;
    std::shared_ptr<int> held;
    std::tuple<int> key() const { return {name}; }
};

void sharedValues()
{
    prism::SharedValues<Named> a;
    auto held = std::make_shared<int>(1);
    const uint32_t first = a.acquire({7, held});
    const uint32_t second = a.acquire({8, nullptr});
    check(a.acquire({7, nullptr}) == first && second != first && a.size() == 2, "equal keys share an entry");
    prism::SharedValues<Named> b = a;
    b.release(first);
    check(b[first].name == 7, "an entry stays while it has a user");
    b.release(first);
    check(b.size() == 1 && a.size() == 2 && a[first].held == held, "a release leaves the other copy as it was");
    check(b.acquire({9, nullptr}) == first && a[first].name == 7 && b[first].name == 9, "a freed index is used again");
    check(b.acquire({7, nullptr}) == 2 && a.acquire({7, nullptr}) == first, "a released value is new again");
    for (int i = 0; i < 3; ++i) a.release(first);
    check(held.use_count() == 1, "the last release drops the value");
}

bool holds(prism::scene_detail::InstanceTable const& table, uint64_t handle, prism::InstanceDesc const& desc)
{
    auto const instance = table.get(handle);
    const prism::Matrix4d world = instance.world(), expected = desc.transform[prism::motion::NearestIndex(desc.transform)].value;
    return instance.prototype() == desc.prototype && instance.materials() == desc.materials &&
        std::memcmp(world.m, expected.m, sizeof(world.m)) == 0 && instance.visible() == desc.visible &&
        instance.motion().size() == (prism::motion::Animated(desc.transform) ? desc.transform.size() : 0) &&
        instance.primvars().size() == desc.primvars.size() &&
        instance.lightLinkCategories() == desc.lightLinkCategories &&
        instance.shadowLinkCategories() == desc.shadowLinkCategories && instance.primId() == desc.primId &&
        instance.instanceId() == desc.instanceId && instance.userData() == desc.userData;
}

void instanceTable()
{
    using prism::scene_detail::InstanceTable;
    prism::Matrix4d moved, projective, negativeZero;
    moved[3][0] = 0.1, moved[1][2] = -3.0;
    projective[0][3] = 0.25;
    negativeZero[1][3] = -0.0;
    prism::InstanceDesc plain;
    plain.prototype = prism::MeshId{7};
    plain.transform = prism::Constant(moved);
    plain.materials = {prism::MaterialId{1}, prism::MaterialId{}, prism::MaterialId{2}};
    plain.primId = 3, plain.instanceId = -5, plain.userData = ~0ull;
    prism::InstanceDesc full = plain;
    full.prototype = prism::SpheresId{7};
    full.transform = {{-0.5, prism::Matrix4d()}, {0.25, moved}};
    full.visible = false;
    full.primvars.resize(2);
    full.lightLinkCategories = {"a", "b"};
    full.shadowLinkCategories = {"c"};

    InstanceTable table;
    const uint64_t a = table.add(plain), b = table.add(full);
    check(holds(table, a, plain) && holds(table, b, full), "added instances");
    const InstanceTable copy = table;
    for (prism::Matrix4d const& matrix : {projective, negativeZero, moved}) {
        plain.transform = full.transform = prism::Constant(matrix);
        table.setTransform(a, plain.transform);
        table.setTransform(b, full.transform);
        check(holds(table, a, plain) && holds(table, b, full), "a set transform keeps its bits and the other fields");
    }
    plain.visible = false, plain.materials = {};
    table.setVisible(a, false);
    table.setMaterials(a, {});
    check(holds(table, a, plain) && copy.get(a).visible() && copy.get(a).materials().size() == 3 &&
              copy.get(b).motion().size() == 2, "edits do not reach a copy");
    table.set(b, plain);
    check(holds(table, b, plain), "a replaced instance");
    table.remove(b);
    check(!table.contains(b) && table.size() == 1 && copy.contains(b), "a removed instance");
    const uint64_t again = table.add(full);
    check(uint32_t(again) == uint32_t(b) && again != b && !table.contains(b) && holds(table, again, full),
          "a reused slot has another generation");
    size_t visited = 0;
    table.forEach([&](uint64_t handle, InstanceTable::Instance const&) { visited += handle == a || handle == again; });
    check(visited == 2 && !table.contains(0), "iteration visits the instances in use");
    bool threw = false;
    try { (void)table.get(b); } catch (prism::Error const& error) { threw = error.code() == prism::ErrorCode::InvalidHandle; }
    check(threw, "a stale handle throws");
}

// Moves of many instances with a primvar and link categories, by the bytes they allocate.
void movedInstances()
{
    using prism::scene_detail::InstanceTable;
    constexpr int kInstances = 100000;
    prism::InstanceDesc desc;
    desc.prototype = prism::MeshId{7};
    desc.primvars.resize(1);
    desc.primvars[0].name = "a primvar name of more than sixteen characters";
    desc.lightLinkCategories = desc.shadowLinkCategories = {"/lights/key.collection:lightLink"};
    InstanceTable table;
    std::vector<uint64_t> handles;
    for (int i = 0; i < kInstances; ++i) handles.push_back(table.add(desc));
    const InstanceTable committed = table;  // a scene revision
    auto move = [&](prism::Sampled<prism::Matrix4d> const& transform) {
        const size_t before = allocatedBytes;
        for (uint64_t handle : handles) table.setTransform(handle, transform);
        return allocatedBytes - before;
    };
    auto shared = [&] {
        for (uint64_t handle : handles)
            if (table.get(handle).primvars().data() != committed.get(handle).primvars().data()) return false;
        return true;
    };
    prism::Matrix4d a, b;
    a[3][0] = 1.0, b[3][0] = 2.0;
    const size_t records = kInstances * sizeof(prism::scene_detail::InstanceRecord);
    check(move(prism::Constant(a)) < records + records / 50 && shared(), "the first move copies the records alone");
    check(move(prism::Constant(b)) == 0, "a move of a table's own records copies nothing");
    const prism::Sampled<prism::Matrix4d> samples = {{0.0, a}, {1.0, b}};
    move(samples);
    check(move(samples) <= kInstances * (2 * sizeof(samples[0]) + 128) && shared(), "samples replace samples alone");
    check(move(prism::Constant(a)) == 0 && shared(), "a still instance drops its samples alone");
    check(table.get(handles[0]).motion().empty() && table.get(handles[0]).primvars().size() == 1 &&
              committed.get(handles[0]).world() == prism::Matrix4d(), "the moved instances and the revision");
}

} // namespace

int main()
{
    sharedValues();
    instanceTable();
    movedInstances();
    sharing();
    againstMap();
    objectSpaces();
    if (!failures) std::cout << "placement table: ok\n";
    return failures ? 1 : 0;
}
