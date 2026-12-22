#pragma once

// Distinct values (by T::key()) behind 32-bit indices, each kept until its
// last user goes. Copies share storage as PlacementTables do.

#include "scene/placement_table.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <vector>

namespace prism {

template <class T>
class SharedValues {
public:
    using Key = decltype(std::declval<T const&>().key());

    // The index of `value`, with one user more.
    uint32_t acquire(T value)
    {
        const Key key = value.key();
        if (m_index)
            if (auto found = m_index->find(key); found != m_index->end()) {
                ++m_entries[int(found->second)].users;
                return found->second;
            }
        uint32_t index = uint32_t(m_entries.size());
        if (!m_free.empty()) {
            index = m_free.back();
            m_free.pop_back();
        }
        writableIndex().emplace(key, index);
        m_entries[int(index)] = {std::move(value), 1u};
        return index;
    }
    // One user more of the entry at `index`.
    uint32_t share(uint32_t index)
    {
        ++m_entries[int(index)].users;
        return index;
    }
    void release(uint32_t index)
    {
        Entry& entry = m_entries[int(index)];
        if (--entry.users != 0u) return;
        writableIndex().erase(entry.value.key());
        m_entries.erase(int(index));
        m_free.push_back(index);
    }
    T const& operator[](uint32_t index) const { return m_entries.known(int(index)).value; }
    size_t size() const { return m_entries.size(); }
    template <class F>
    void forEach(F const& visit) const
    {
        for (auto const& [index, entry] : m_entries) visit(entry.value);
    }

private:
    struct Entry {
        T value{};
        uint32_t users = 0;
    };
    struct KeyHash {
        template <class P>
        static size_t Hash(P const& part) { return std::hash<P>()(part); }
        template <class P>
        static size_t Hash(std::vector<P> const& parts)
        {
            size_t hash = parts.size();
            for (P const& part : parts) hash = hash * 1099511628211ull ^ Hash(part);
            return hash;
        }
        size_t operator()(Key const& key) const
        {
            size_t hash = 0;
            std::apply([&](auto const&... part) { ((hash = hash * 1099511628211ull ^ Hash(part)), ...); }, key);
            return hash;
        }
    };
    using Index = std::unordered_map<Key, uint32_t, KeyHash>;
    Index& writableIndex()
    {
        if (!m_index) m_index = std::make_shared<Index>();
        else if (m_index.use_count() > 1) m_index = std::make_shared<Index>(*m_index);
        else std::atomic_thread_fence(std::memory_order_acquire);  // as PlacementTable::own
        return *m_index;
    }

    PlacementTable<Entry> m_entries;
    std::shared_ptr<Index> m_index;
    std::vector<uint32_t> m_free;
};

} // namespace prism
