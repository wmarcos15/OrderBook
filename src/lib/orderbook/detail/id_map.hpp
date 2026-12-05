#pragma once
#include "orderbook/detail/order_queue.hpp"
#include "orderbook/types.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

namespace orderbook::detail {

// Maps an order ID to its node with open addressing and linear probing.
// At least half of the slots are free, so a probe always ends on an empty one.
// Only fit allocates, so that insert and erase can be called where nothing may throw.
class IDMap {
private:
    struct Slot {
        OrderID id {EMPTY};
        OrderNode* node {nullptr};
    };

    static constexpr OrderID EMPTY = 0; // IDs start at 1
    static constexpr std::uint64_t MULTIPLIER = 0x9E3779B97F4A7C15; // 2^64 divided by the golden ratio
    static constexpr std::size_t SHRINK_FACTOR = 8;
    static constexpr std::size_t MIN_SHRINK_CAPACITY = 64;

    std::unique_ptr<Slot[]> slots_;
    std::size_t capacity_ {0};
    std::size_t size_ {0};

    // The high bits of the product are the well mixed ones
    static std::size_t homeOf(OrderID id, std::size_t capacity) noexcept {
        return (id * MULTIPLIER) >> (std::countl_zero(capacity) + 1);
    }

    static std::size_t capacityFor(std::size_t needed) noexcept {
        return std::bit_ceil(std::max<std::size_t>(2 * needed, 2));
    }

    // Index of the slot holding id, or of the empty slot where its probe ends
    std::size_t probe(OrderID id) const noexcept {
        std::size_t mask = capacity_ - 1;
        std::size_t index = homeOf(id, capacity_);
        while (slots_[index].id != EMPTY && slots_[index].id != id) index = (index + 1) & mask;
        return index;
    }

    void rebuild(std::size_t newCapacity) {
        auto fresh = std::make_unique<Slot[]>(newCapacity);
        std::size_t mask = newCapacity - 1;

        for (std::size_t i = 0; i < capacity_; ++i) {
            if (slots_[i].id == EMPTY) continue;
            std::size_t index = homeOf(slots_[i].id, newCapacity);
            while (fresh[index].id != EMPTY) index = (index + 1) & mask;
            fresh[index] = slots_[i];
        }

        slots_ = std::move(fresh);
        capacity_ = newCapacity;
    }

public:
    IDMap() = default;
    IDMap(const IDMap&) = delete;
    IDMap& operator=(const IDMap&) = delete;
    IDMap(IDMap&& other) noexcept
        : slots_(std::exchange(other.slots_, nullptr)),
        capacity_(std::exchange(other.capacity_, 0)),
        size_(std::exchange(other.size_, 0)) {}
    IDMap& operator=(IDMap&& other) noexcept {
        if (this != &other) {
            slots_ = std::exchange(other.slots_, nullptr);
            capacity_ = std::exchange(other.capacity_, 0);
            size_ = std::exchange(other.size_, 0);
        }
        return *this;
    }

    OrderNode* find(OrderID id) const noexcept {
        if (size_ == 0) return nullptr;
        return slots_[probe(id)].node;
    }

    std::size_t size() const noexcept {
        return size_;
    }

    std::size_t capacity() const noexcept {
        return capacity_;
    }

    void insert(OrderID id, OrderNode* node) noexcept {
        assert(id != EMPTY);
        assert(2 * (size_ + 1) <= capacity_);
        std::size_t index = probe(id);
        assert(slots_[index].id == EMPTY);

        slots_[index] = {id, node};
        ++size_;
    }

    void erase(OrderID id) noexcept {
        assert(find(id) != nullptr);
        std::size_t mask = capacity_ - 1;
        std::size_t hole = probe(id);

        // Entries further along the run move back into the hole when it lies on their way home
        for (std::size_t index = (hole + 1) & mask; slots_[index].id != EMPTY; index = (index + 1) & mask) {
            std::size_t distanceHome = (index - homeOf(slots_[index].id, capacity_)) & mask;
            std::size_t distanceHole = (index - hole) & mask;
            if (distanceHome < distanceHole) continue;
            slots_[hole] = slots_[index];
            hole = index;
        }

        slots_[hole] = Slot {};
        --size_;
    }

    // Room for needed entries, or a smaller table if it is far too big. Nothing changes if it throws.
    void fit(std::size_t needed) {
        needed = std::max(needed, size_);
        std::size_t target = capacityFor(needed);

        bool tooSmall = needed > capacity_ / 2;
        bool farTooBig = capacity_ > MIN_SHRINK_CAPACITY && capacity_ > SHRINK_FACTOR * needed;
        if (tooSmall || farTooBig) rebuild(target);
    }
};

} // namespace orderbook::detail
