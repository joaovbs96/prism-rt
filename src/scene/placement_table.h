#pragma once

// Values by placement id in chunks that copies of the table share until one
// writes to them (operator[]). Pointers to values stay valid until their
// table writes to their chunk.

// One thread writes a table while nothing reads it; tables that share its
// chunks may be read and destroyed meanwhile.

#include <array>
#include <atomic>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

namespace prism {

template <class T>
class PlacementTable {
public:
    static constexpr size_t kChunk = 256;

    class const_iterator {
    public:
        using value_type = std::pair<int, T const&>;
        using reference = value_type;
        using difference_type = std::ptrdiff_t;
        using iterator_category = std::input_iterator_tag;
        struct pointer {
            value_type value;
            value_type const* operator->() const { return &value; }
        };
        const_iterator() = default;
        const_iterator(PlacementTable const* table, size_t id) : m_table(table), m_id(id) {}
        reference operator*() const { return {int(m_id), m_table->m_chunks[m_id / kChunk]->values[m_id % kChunk]}; }
        pointer operator->() const { return {**this}; }
        const_iterator& operator++()
        {
            m_id = m_table->next(m_id + 1);
            return *this;
        }
        const_iterator operator++(int)
        {
            const_iterator before = *this;
            ++*this;
            return before;
        }
        bool operator==(const_iterator const& other) const { return m_id == other.m_id; }

    private:
        PlacementTable const* m_table = nullptr;
        size_t m_id = ~size_t(0);
    };

    // The value of `id`, or null.
    T const* get(int id) const
    {
        const size_t i = size_t(unsigned(id)), c = i / kChunk;
        if (c >= m_chunks.size() || !m_chunks[c] || !m_chunks[c]->has(i % kChunk)) return nullptr;
        return &m_chunks[c]->values[i % kChunk];
    }
    bool contains(int id) const { return get(id) != nullptr; }
    // The value of an id known to have one.
    T const& known(int id) const { return m_chunks[size_t(id) / kChunk]->values[size_t(id) % kChunk]; }
    size_t count(int id) const { return contains(id) ? 1 : 0; }
    T const& at(int id) const
    {
        if (T const* value = get(id)) return *value;
        throw std::out_of_range("no such placement");
    }
    const_iterator find(int id) const { return contains(id) ? const_iterator(this, size_t(unsigned(id))) : end(); }
    const_iterator begin() const { return const_iterator(this, next(0)); }
    const_iterator end() const { return const_iterator(this, ~size_t(0)); }
    size_t size() const { return m_size; }
    bool empty() const { return m_size == 0; }

    // The value of `id` to write (added when it has none).
    T& operator[](int id)
    {
        const size_t i = size_t(unsigned(id)), k = i % kChunk;
        Chunk& chunk = own(i / kChunk);
        if (!chunk.has(k)) {
            chunk.used[k / 64] |= uint64_t(1) << (k % 64);
            ++chunk.count;
            ++m_size;
        }
        return chunk.values[k];
    }
    // Adds the value unless `id` has one.
    template <class V>
    void emplace(int id, V&& value)
    {
        if (!contains(id)) (*this)[id] = std::forward<V>(value);
    }
    size_t erase(int id)
    {
        if (!contains(id)) return 0;
        const size_t i = size_t(unsigned(id)), k = i % kChunk;
        std::shared_ptr<Chunk>& held = m_chunks[i / kChunk];
        --m_size;
        if (held->count == 1) {
            held.reset();
            return 1;
        }
        Chunk& chunk = own(i / kChunk);
        chunk.values[k] = T{};
        chunk.used[k / 64] &= ~(uint64_t(1) << (k % 64));
        --chunk.count;
        return 1;
    }
    void clear()
    {
        m_chunks.clear();
        m_size = 0;
    }
    // Whether both tables hold the same chunk for `id`: every value of its
    // kChunk ids is then the same.
    bool sharesChunk(PlacementTable const& other, int id) const
    {
        const size_t c = size_t(unsigned(id)) / kChunk;
        return c < m_chunks.size() && c < other.m_chunks.size() && m_chunks[c] == other.m_chunks[c];
    }
    bool operator==(PlacementTable const& other) const
    {
        if (m_size != other.m_size) return false;
        for (auto const& [id, value] : *this) {
            T const* theirs = other.get(id);
            if (!theirs || !(value == *theirs)) return false;
        }
        return true;
    }

private:
    struct Chunk {
        std::array<uint64_t, kChunk / 64> used{};
        uint32_t count = 0;
        std::array<T, kChunk> values{};
        bool has(size_t k) const { return (used[k / 64] >> (k % 64)) & 1u; }
    };
    // The first id from `id` on with a value, or ~0.
    size_t next(size_t id) const
    {
        while (id / kChunk < m_chunks.size()) {
            Chunk const* chunk = m_chunks[id / kChunk].get();
            if (!chunk) {
                id = (id / kChunk + 1) * kChunk;
                continue;
            }
            const size_t k = id % kChunk;
            if (const uint64_t rest = chunk->used[k / 64] >> (k % 64)) return id + size_t(std::countr_zero(rest));
            id += 64 - k % 64;
        }
        return ~size_t(0);
    }
    // Chunk `c`, not shared with another table.
    Chunk& own(size_t c)
    {
        if (c >= m_chunks.size()) m_chunks.resize(c + 1);
        std::shared_ptr<Chunk>& chunk = m_chunks[c];
        if (!chunk) chunk = std::make_shared<Chunk>();
        else if (chunk.use_count() > 1) chunk = std::make_shared<Chunk>(*chunk);
        else std::atomic_thread_fence(std::memory_order_acquire);  // after the reads of a table just destroyed
        return *chunk;
    }

    std::vector<std::shared_ptr<Chunk>> m_chunks;
    size_t m_size = 0;
};

} // namespace prism
