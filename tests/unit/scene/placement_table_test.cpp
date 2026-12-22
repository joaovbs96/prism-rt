// PlacementTable against std::map, with copies that share chunks, and the
// object space made from a placement's transform against its world's.
// SharedValues: equal values share an entry until its last user goes.
#include "core/object_space.h"
#include "scene/placement_table.h"
#include "scene/shared_values.h"

#include <cstring>
#include <iostream>
#include <map>
#include <random>
#include <string>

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

} // namespace

int main()
{
    sharedValues();
    sharing();
    againstMap();
    objectSpaces();
    if (!failures) std::cout << "placement table: ok\n";
    return failures ? 1 : 0;
}
