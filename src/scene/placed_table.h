#pragma once

// The placements a scene revision makes, by placement id from 0 without
// gaps: which instance each places, and its conversion, materials and
// primvars. Copies share storage as PlacementTables do.

#include "scene/placement_table.h"
#include "scene/shared_values.h"

#include <cstdint>
#include <memory>
#include <tuple>
#include <utility>
#include <vector>

class Material;
struct InstancePrimvars;

namespace prism {

struct ShapeStorage;
struct SphereStorage;

class PlacedTable {
    struct Source {
        std::shared_ptr<ShapeStorage> shape;
        std::shared_ptr<SphereStorage> spheres;
        std::tuple<void const*, void const*> key() const { return {shape.get(), spheres.get()}; }
    };
    struct Materials {
        std::vector<Material*> slots;
        std::tuple<std::vector<Material*>> key() const { return {slots}; }
    };

public:
    struct Placed {
        uint32_t instance;  // its slot
        std::shared_ptr<ShapeStorage> const& shape;     // mesh placements
        std::shared_ptr<SphereStorage> const& spheres;  // sphere and curve placements
        std::vector<Material*> const& materials;        // slot 0 resolved
        std::shared_ptr<const InstancePrimvars> const& primvars;
    };

    // Valid until the table is written.
    Placed operator[](int id) const
    {
        static const std::shared_ptr<const InstancePrimvars> none;
        Record const& record = m_records.at(id);
        Source const& source = m_sources[record.source];
        auto const* primvars = m_primvars.get(id);
        return {record.instance, source.shape, source.spheres, m_materials[record.materials].slots,
                primvars ? *primvars : none};
    }
    // Adds placement `id`, or replaces it. `placed` may be another table's.
    void set(int id, Placed const& placed)
    {
        // Neighbours often have the same values: compared before a lookup.
        Record const* near = m_records.get(id - 1);
        const bool sameSource = near && m_sources[near->source].shape == placed.shape &&
            m_sources[near->source].spheres == placed.spheres;
        const bool sameMaterials = near && m_materials[near->materials].slots == placed.materials;
        const uint32_t source =
            sameSource ? m_sources.share(near->source) : m_sources.acquire({placed.shape, placed.spheres});
        const uint32_t materials =
            sameMaterials ? m_materials.share(near->materials) : m_materials.acquire({placed.materials});
        if (Record const* before = m_records.get(id)) {
            m_sources.release(before->source);
            m_materials.release(before->materials);
        }
        m_records[id] = {placed.instance, source, materials};
        if (placed.primvars) m_primvars[id] = placed.primvars;
        else m_primvars.erase(id);
    }
    int size() const { return int(m_records.size()); }
    // Whether both tables hold the same storage for `id`.
    bool shares(PlacedTable const& other, int id) const
    {
        return m_records.get(id) == other.m_records.get(id) && m_primvars.get(id) == other.m_primvars.get(id);
    }

private:
    struct Record {
        uint32_t instance = 0, source = 0, materials = 0;
    };
    PlacementTable<Record> m_records;
    SharedValues<Source> m_sources;
    SharedValues<Materials> m_materials;
    PlacementTable<std::shared_ptr<const InstancePrimvars>> m_primvars;
};

} // namespace prism
