#pragma once
#include "orderbook/detail/bench_counters.hpp"
#include "orderbook/detail/id_map.hpp"
#include "orderbook/detail/order_queue.hpp"
#include "orderbook/types.hpp"

#include <algorithm>
#include <bit>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// A test binary can set these to build the book with small pages
#ifndef ORDERBOOK_TABLE_PAGE_SIZE
#define ORDERBOOK_TABLE_PAGE_SIZE 4096
#endif
#ifndef ORDERBOOK_TABLE_THRESHOLD
#define ORDERBOOK_TABLE_THRESHOLD (ORDERBOOK_TABLE_PAGE_SIZE / 128)
#endif

namespace orderbook::detail {

// Finds an order by its ID without hashing: the ID says the page and the slot.
// A page that is not the newest and has Threshold orders or fewer left hands them to an overflow map
// and gives its page up.
// The directory drops its empty entries from the front, so it starts at the oldest page in use.
// The table owns the pages but not the orders, which live in the pool.
template<std::size_t PageSize = 4096, std::uint32_t Threshold = PageSize / 128>
class OrderTable {
    static_assert(std::has_single_bit(PageSize), "PageSize must be a power of two");
    static_assert(Threshold < PageSize, "Threshold must be below PageSize");

private:
    using Page = std::unique_ptr<OrderNode*[]>;

    struct Entry {
        Page page; // nullptr if no page
        std::uint32_t live {0};
    };

    static constexpr std::size_t MAX_FREE_PAGES = 4;
    static constexpr std::size_t GROUP_SIZE = std::min<std::size_t>(8, PageSize);

    // The overflow always has room for its entries plus Threshold for every page in use (the newest too,
    // though only the others can move), so that erase can move the last orders of a page without allocating.
    // Only insert makes room, before it changes anything.
    // directory_[0] is the page index base_, and the first front_ entries have no page.
    std::vector<Entry> directory_;
    std::size_t base_ {0};
    std::size_t front_ {0};
    std::vector<Page> freePages_;
    IDMap overflow_;
    std::size_t pagesInUse_ {0};

    static std::size_t indexOf(OrderID id) noexcept {
        return id / PageSize;
    }

    static std::size_t slotOf(OrderID id) noexcept {
        return id % PageSize;
    }

    // The page must be clean. It is kept as a spare while there is room, otherwise freed
    void releasePage(Entry& entry) noexcept {
        --pagesInUse_;
        if (freePages_.size() < MAX_FREE_PAGES) {
            freePages_.push_back(std::move(entry.page)); // capacity was reserved by insert
        } else {
            entry.page.reset();
            ORDERBOOK_COUNT(tablePagesFreed, 1);
        }
    }

    static bool isGroupEmpty(OrderNode* const* group) noexcept {
        std::uintptr_t bits {0};
        for (std::size_t i {0}; i < GROUP_SIZE; ++i) bits |= reinterpret_cast<std::uintptr_t>(group[i]);
        return bits == 0;
    }

    void skipEmptyFront() noexcept {
        while (front_ < directory_.size() && directory_[front_].page == nullptr) ++front_;
    }

    [[gnu::noinline]] void closePage(std::size_t index) noexcept {
        Entry& entry = directory_[index];

        if (entry.live != 0) ORDERBOOK_COUNT(tableMoves, 1);
        // Few slots are in use, so most groups are skipped whole
        for (std::size_t first {0}; entry.live > 0; first += GROUP_SIZE) {
            if (isGroupEmpty(&entry.page[first])) continue;

            for (std::size_t slot = first; slot < first + GROUP_SIZE; ++slot) {
                if (entry.page[slot] == nullptr) continue;
                overflow_.insert((base_ + index) * PageSize + slot, entry.page[slot]);
                entry.page[slot] = nullptr;
                --entry.live;
            }
        }

        releasePage(entry);
        if (index == front_) skipEmptyFront();
    }

    // Out of line, so that erase stays small enough to be inlined where orders leave the book
    [[gnu::noinline]] void eraseFromOverflow(OrderID id) noexcept {
        overflow_.erase(id);
        ORDERBOOK_COUNT(overflowHits, 1);
    }

    [[gnu::noinline]] void insertWithoutPage(OrderID id, OrderNode* node) {
        if (directory_.empty()) base_ = indexOf(id);
        std::size_t index = indexOf(id) - base_;
        std::size_t oldSize = directory_.size();

        // An ID below the directory, or a closed entry below the newest page, never gets a page back
        if (indexOf(id) < base_ || index + 1 < oldSize) {
            overflow_.fit(overflow_.size() + 1 + Threshold * pagesInUse_);
            overflow_.insert(id, node);
            return;
        }

        overflow_.fit(overflow_.size() + Threshold * (pagesInUse_ + 1));
        freePages_.reserve(MAX_FREE_PAGES);
        Page page;
        if (freePages_.empty()) page = std::make_unique<OrderNode*[]>(PageSize);

        // Every entry of the front is empty, so nothing is lost when it is dropped
        std::size_t dropped = (index >= oldSize && front_ >= oldSize / 2) ? front_ : 0;
        std::size_t needed = index + 1 - dropped;
        // Doubles as resize would, so that the directory is not copied at every page
        if (needed > directory_.capacity()) directory_.reserve(std::max(needed, 2 * directory_.capacity()));

        // Nothing throws from here
        if (index >= oldSize) {
            directory_.erase(directory_.begin(), directory_.begin() + dropped);
            base_ += dropped;
            index -= dropped;
            oldSize -= dropped;
            front_ -= dropped;
            directory_.resize(index + 1);
        }

        if (page == nullptr) {
            page = std::move(freePages_.back());
            freePages_.pop_back();
        } else {
            ORDERBOOK_COUNT(tablePages, 1);
        }

        // The old newest page is not the newest any more
        if (index >= oldSize && oldSize > 0) {
            const Entry& previous = directory_[oldSize - 1];
            if (previous.page != nullptr && previous.live <= Threshold) closePage(oldSize - 1);
        }

        Entry& entry = directory_[index];
        entry.page = std::move(page);
        if (oldSize == 0 || index < front_) front_ = index;
        ++pagesInUse_;
        entry.page[slotOf(id)] = node;
        ++entry.live;
    }

public:
    OrderTable() = default;
    OrderTable(const OrderTable&) = delete;
    OrderTable& operator=(const OrderTable&) = delete;
    OrderTable(OrderTable&& other) noexcept
        : directory_(std::exchange(other.directory_, {})),
        base_(std::exchange(other.base_, 0)),
        front_(std::exchange(other.front_, 0)),
        freePages_(std::exchange(other.freePages_, {})),
        overflow_(std::exchange(other.overflow_, {})),
        pagesInUse_(std::exchange(other.pagesInUse_, 0)) {}
    OrderTable& operator=(OrderTable&& other) noexcept {
        if (this != &other) {
            directory_ = std::exchange(other.directory_, {});
            base_ = std::exchange(other.base_, 0);
            front_ = std::exchange(other.front_, 0);
            freePages_ = std::exchange(other.freePages_, {});
            overflow_ = std::exchange(other.overflow_, {});
            pagesInUse_ = std::exchange(other.pagesInUse_, 0);
        }
        return *this;
    }

    OrderNode* find(OrderID id) const noexcept {
        std::size_t index = indexOf(id) - base_; // wraps for an ID below the directory
        if (index < directory_.size()) {
            const Page& page = directory_[index].page;
            if (page != nullptr) return page[slotOf(id)];
        }
        return overflow_.find(id);
    }

    [[gnu::always_inline]] void insert(OrderID id, OrderNode* node) {
        assert(node != nullptr);
        assert(node->order.getID() == id);

        std::size_t index = indexOf(id) - base_;
        if (index >= directory_.size() || directory_[index].page == nullptr) {
            insertWithoutPage(id, node);
            return;
        }

        Entry& entry = directory_[index];
        assert(entry.page[slotOf(id)] == nullptr);
        entry.page[slotOf(id)] = node;
        ++entry.live;
    }

    void erase(OrderID id) noexcept {
        assert(find(id) != nullptr);

        std::size_t index = indexOf(id) - base_;
        if (index >= directory_.size() || directory_[index].page == nullptr) {
            eraseFromOverflow(id);
            return;
        }

        Entry& entry = directory_[index];
        entry.page[slotOf(id)] = nullptr;
        --entry.live;

        if (entry.live > Threshold) return;
        // The newest page keeps its last orders: it can still get more
        if (entry.live == 0 || index + 1 != directory_.size()) closePage(index);
    }

    // Pages in use plus spare ones.
    std::size_t pageCount() const noexcept {
        return pagesInUse_ + freePages_.size();
    }

    std::size_t overflowSize() const noexcept {
        return overflow_.size();
    }

    // Memory held by the table, not counting the orders
    std::size_t bytes() const noexcept {
        return pageCount() * PageSize * sizeof(OrderNode*)
            + overflow_.capacity() * (sizeof(OrderID) + sizeof(OrderNode*))
            + directory_.capacity() * sizeof(Entry)
            + freePages_.capacity() * sizeof(Page);
    }
};

} // namespace orderbook::detail
