#pragma once

// The scene's instance descriptions (InstanceDesc) by handle, one fixed-size
// record each. Copies share storage as PlacementTables do.

#include <prism/scene.h>

#include "motion/motion.h"
#include "scene/placement_table.h"
#include "scene/shared_values.h"

#include <cstdint>
#include <cstring>
#include <memory>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

namespace prism::scene_detail {

using InstancePrototype = std::variant<MeshId, SpheresId>;

// Prototype and material list are indices into the table's shared values.
struct InstanceRecord {
    static constexpr uint32_t kLive = 1u << 31;     // the slot is in use
    static constexpr uint32_t kVisible = 1u << 30;
    static constexpr uint32_t kExtras = kVisible - 1u;  // index + 1 (0: none)
    double world[4][3] = {};  // the last column is (0, 0, 0, 1), or InstanceExtras has the matrix
    uint32_t generation = 0;
    uint32_t prototype = 0;
    uint32_t materials = 0;
    uint32_t state = 0;
    int32_t primId = -1, instanceId = -1;
    uint64_t userData = 0;
};
static_assert(sizeof(InstanceRecord) == 128 && std::is_trivially_copyable_v<InstanceRecord>);

// What few instances have.
struct InstanceExtras {
    Sampled<Matrix4d> transform;  // several samples, or a matrix the record cannot hold
    std::vector<Primvar> primvars;
    std::vector<std::string> lightLinkCategories, shadowLinkCategories;
    bool empty() const
    {
        return transform.empty() && primvars.empty() && lightLinkCategories.empty() && shadowLinkCategories.empty();
    }
};

class InstanceTable {
    struct PrototypeValue {
        InstancePrototype value;
        std::tuple<size_t, uint64_t> key() const
        {
            return {value.index(), std::visit([](auto id) { return id.v; }, value)};
        }
    };
    struct MaterialsValue {
        std::vector<MaterialId> ids;
        std::tuple<std::vector<uint64_t>> key() const
        {
            std::vector<uint64_t> handles;
            for (MaterialId id : ids) handles.push_back(id.v);
            return {std::move(handles)};
        }
    };

public:
    // An instance as the table holds it, valid until the table is written.
    class Instance {
    public:
        InstancePrototype const& prototype() const { return m_table->m_prototypes[m_record->prototype].value; }
        std::vector<MaterialId> const& materials() const { return m_table->m_materials[m_record->materials].ids; }
        bool visible() const { return (m_record->state & InstanceRecord::kVisible) != 0u; }
        int32_t primId() const { return m_record->primId; }
        int32_t instanceId() const { return m_record->instanceId; }
        uint64_t userData() const { return m_record->userData; }
        std::vector<Primvar> const& primvars() const { return extras().primvars; }
        std::vector<std::string> const& lightLinkCategories() const { return extras().lightLinkCategories; }
        std::vector<std::string> const& shadowLinkCategories() const { return extras().shadowLinkCategories; }
        // At the frame time.
        Matrix4d world() const
        {
            Sampled<Matrix4d> const& samples = extras().transform;
            if (!samples.empty()) return samples[motion::NearestIndex(samples)].value;
            Matrix4d world;
            for (int r = 0; r < 4; ++r) std::memcpy(world.m[r], m_record->world[r], sizeof(m_record->world[r]));
            return world;
        }
        // Its samples (empty: it does not move).
        Sampled<Matrix4d> motion() const
        {
            Sampled<Matrix4d> const& samples = extras().transform;
            return motion::Animated(samples) ? samples : Sampled<Matrix4d>{};
        }

    private:
        friend class InstanceTable;
        Instance(InstanceTable const* table, InstanceRecord const* record) : m_table(table), m_record(record) {}
        InstanceExtras const& extras() const
        {
            static const InstanceExtras none;
            const uint32_t index = m_record->state & InstanceRecord::kExtras;
            return index ? *m_table->m_extras.at(int(index - 1u)) : none;
        }
        InstanceTable const* m_table;
        InstanceRecord const* m_record;
    };

    uint64_t add(InstanceDesc desc)
    {
        uint32_t slot = uint32_t(m_records.size());
        if (!m_free.empty()) {
            slot = m_free.back();
            m_free.pop_back();
        }
        InstanceRecord& record = m_records[int(slot)];
        ++record.generation;
        record.state = InstanceRecord::kLive;
        write(record, std::move(desc));
        return (uint64_t(record.generation) << 32) | slot;
    }
    void set(uint64_t handle, InstanceDesc desc)
    {
        InstanceRecord& record = writable(handle);
        const uint32_t prototype = record.prototype, materials = record.materials;
        write(record, std::move(desc));
        m_prototypes.release(prototype);
        m_materials.release(materials);
    }
    void setTransform(uint64_t handle, Sampled<Matrix4d> const& transform)
    {
        InstanceRecord& record = writable(handle);
        InstanceExtras extras = Instance(this, &record).extras();
        writeTransform(record, extras, transform);
        writeExtras(record, std::move(extras));
    }
    void setVisible(uint64_t handle, bool visible)
    {
        InstanceRecord& record = writable(handle);
        record.state = (record.state & ~InstanceRecord::kVisible) | (visible ? InstanceRecord::kVisible : 0u);
    }
    void setMaterials(uint64_t handle, std::vector<MaterialId> materials)
    {
        InstanceRecord& record = writable(handle);
        const uint32_t before = record.materials;
        record.materials = m_materials.acquire({std::move(materials)});
        m_materials.release(before);
    }
    void remove(uint64_t handle)
    {
        InstanceRecord& record = writable(handle);
        writeExtras(record, {});
        m_prototypes.release(record.prototype);
        m_materials.release(record.materials);
        record.state = 0u;
        m_free.push_back(uint32_t(handle));
    }

    bool contains(uint64_t handle) const { return find(handle) != nullptr; }
    Instance get(uint64_t handle) const
    {
        if (InstanceRecord const* record = find(handle)) return {this, record};
        throw Error(ErrorCode::InvalidHandle, "invalid instance handle");
    }
    // f(handle, instance), in slot order.
    template <class F>
    void forEach(F const& f) const
    {
        for (auto const& [slot, record] : m_records)
            if (record.state & InstanceRecord::kLive)
                f((uint64_t(record.generation) << 32) | uint32_t(slot), Instance(this, &record));
    }
    size_t size() const { return m_records.size() - m_free.size(); }

private:
    InstanceRecord const* find(uint64_t handle) const
    {
        InstanceRecord const* record = m_records.get(int(uint32_t(handle)));
        return record && (record->state & InstanceRecord::kLive) && record->generation == uint32_t(handle >> 32)
            ? record : nullptr;
    }
    InstanceRecord& writable(uint64_t handle)
    {
        (void)get(handle);
        return m_records[int(uint32_t(handle))];
    }
    // The former prototype and material list stay acquired.
    void write(InstanceRecord& record, InstanceDesc desc)
    {
        record.prototype = m_prototypes.acquire({desc.prototype});
        record.materials = m_materials.acquire({std::move(desc.materials)});
        record.primId = desc.primId;
        record.instanceId = desc.instanceId;
        record.userData = desc.userData;
        record.state = (record.state & ~InstanceRecord::kVisible) | (desc.visible ? InstanceRecord::kVisible : 0u);
        InstanceExtras extras;
        extras.primvars = std::move(desc.primvars);
        extras.lightLinkCategories = std::move(desc.lightLinkCategories);
        extras.shadowLinkCategories = std::move(desc.shadowLinkCategories);
        writeTransform(record, extras, desc.transform);
        writeExtras(record, std::move(extras));
    }
    static void writeTransform(InstanceRecord& record, InstanceExtras& extras, Sampled<Matrix4d> const& transform)
    {
        static constexpr double kLastColumn[4] = {0.0, 0.0, 0.0, 1.0};
        Matrix4d const& world = transform.front().value;
        bool fits = transform.size() == 1;
        for (int r = 0; r < 4; ++r) {
            fits = fits && std::memcmp(&world.m[r][3], &kLastColumn[r], sizeof(double)) == 0;
            std::memcpy(record.world[r], world.m[r], sizeof(record.world[r]));
        }
        extras.transform = fits ? Sampled<Matrix4d>{} : transform;
    }
    void writeExtras(InstanceRecord& record, InstanceExtras extras)
    {
        uint32_t index = record.state & InstanceRecord::kExtras;
        if (extras.empty()) {
            if (index) {
                m_extras.erase(int(index - 1u));
                m_freeExtras.push_back(index - 1u);
            }
            record.state &= ~InstanceRecord::kExtras;
            return;
        }
        if (!index) {
            if (!m_freeExtras.empty()) {
                index = m_freeExtras.back() + 1u;
                m_freeExtras.pop_back();
            } else {
                index = uint32_t(m_extras.size()) + 1u;
            }
            if (index > InstanceRecord::kExtras) throw Error(ErrorCode::InvalidArgument, "too many instances");
            record.state |= index;
        }
        m_extras[int(index - 1u)] = std::make_shared<const InstanceExtras>(std::move(extras));
    }

    PlacementTable<InstanceRecord> m_records;  // by slot; free ones keep their generation
    std::vector<uint32_t> m_free;
    SharedValues<PrototypeValue> m_prototypes;
    SharedValues<MaterialsValue> m_materials;
    PlacementTable<std::shared_ptr<const InstanceExtras>> m_extras;
    std::vector<uint32_t> m_freeExtras;
};

} // namespace prism::scene_detail
