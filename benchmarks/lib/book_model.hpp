#pragma once
#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <stdexcept>
#include <unordered_map>
#include <utility>
#include <vector>

namespace bench {

// What the scenarios believe is resting in the book: per side, price -> FIFO of {id, qty}. It is built and
// changed outside the timed code, so it favours being simple over being fast, except that it finds an order
// in its level by binary search because levels hold thousands of orders. Prices are in ticks.
class BookModel {
public:
    struct Entry {
        std::uint64_t id;
        std::uint32_t qty;
    };

    using Level = std::vector<Entry>;
    using Levels = std::map<std::int32_t, Level>;

    // Where an order rests and how its level looks
    struct Placed {
        bool sell;
        std::int32_t price;
        std::uint32_t qty;
        std::size_t index;     // position in the FIFO of its level
        std::size_t levelSize;
    };

    struct LevelRef {
        std::int32_t price;
        const Level* orders;
        std::uint64_t qty;
    };

    // The part of the book that check mode compares: sizes, best prices and the top levels
    struct Signature {
        std::size_t size {0};
        std::int32_t bestBid {0};
        std::int32_t bestAsk {0};
        std::vector<std::pair<std::int32_t, std::uint64_t>> bids, asks;

        bool operator==(const Signature&) const = default;
    };

private:
    struct Location {
        bool sell;
        std::int32_t price;
        std::size_t slot;
    };

    Levels bids_, asks_;
    std::unordered_map<std::uint64_t, Location> where_;
    std::vector<std::uint64_t> live_; // every resting ID, so that a random order is one index away

    Levels& side(bool sell) {return sell ? asks_ : bids_;}
    const Levels& side(bool sell) const {return sell ? asks_ : bids_;}

    void remember(std::uint64_t id, bool sell, std::int32_t price) {
        where_[id] = {sell, price, live_.size()};
        live_.push_back(id);
    }

    void forget(std::uint64_t id) {
        auto it = where_.find(id);
        std::size_t slot = it->second.slot;

        std::uint64_t moved = live_.back();
        live_[slot] = moved;
        live_.pop_back();
        if (moved != id) where_[moved].slot = slot;

        where_.erase(id);
    }

    // IDs only grow and every order joins the tail, so a level is sorted by ID
    static std::size_t indexOf(const Level& level, std::uint64_t id) {
        auto it = std::lower_bound(level.begin(), level.end(), id,
                [](const Entry& entry, std::uint64_t key) {return entry.id < key;});
        if (it == level.end() || it->id != id) throw std::logic_error("an order is missing from its level");
        return static_cast<std::size_t>(it - level.begin());
    }

    static std::uint64_t total(const Level& level) {
        std::uint64_t sum {0};
        for (const Entry& entry : level) sum += entry.qty;
        return sum;
    }

    // Takes the entry out of its level and drops the level when it is empty
    void erase(Levels& levels, Levels::iterator it, std::size_t index) {
        it->second.erase(it->second.begin() + static_cast<std::ptrdiff_t>(index));
        if (it->second.empty()) levels.erase(it);
    }

public:
    std::size_t size() const {return live_.size();}
    std::size_t levelCount(bool sell) const {return side(sell).size();}
    bool empty() const {return live_.empty();}

    // 0 when the side is empty, like the adapter
    std::int32_t bestBid() const {return bids_.empty() ? 0 : bids_.rbegin()->first;}
    std::int32_t bestAsk() const {return asks_.empty() ? 0 : asks_.begin()->first;}

    const Level* level(bool sell, std::int32_t price) const {
        auto it = side(sell).find(price);
        return it == side(sell).end() ? nullptr : &it->second;
    }

    std::uint64_t levelQty(bool sell, std::int32_t price) const {
        const Level* found = level(sell, price);
        return found == nullptr ? 0 : total(*found);
    }

    bool find(std::uint64_t id, Placed& out) const {
        auto it = where_.find(id);
        if (it == where_.end()) return false;

        const Location& at = it->second;
        const Level& level = side(at.sell).find(at.price)->second;
        std::size_t index = indexOf(level, id);

        out = {at.sell, at.price, level[index].qty, index, level.size()};
        return true;
    }

    std::uint64_t randomID(std::uint64_t pick) const {return live_[pick % live_.size()];}

    // Levels best first; stops when the callback returns false
    template<class Visit>
    void forEachLevel(bool sell, Visit visit) const {
        if (sell) {
            for (const auto& [price, level] : asks_)
                if (!visit(price, level)) return;
        } else {
            for (auto it = bids_.rbegin(); it != bids_.rend(); ++it)
                if (!visit(it->first, it->second)) return;
        }
    }

    // The best n levels. The pointers hold until the next change to the model.
    std::vector<LevelRef> top(bool sell, std::size_t n) const {
        std::vector<LevelRef> out;
        forEachLevel(sell, [&](std::int32_t price, const Level& level) {
            if (out.size() == n) return false;
            out.push_back({price, &level, total(level)});
            return true;
        });
        return out;
    }

    void add(bool sell, std::int32_t price, std::uint32_t qty, std::uint64_t id) {
        Level& level = side(sell)[price];
        if (!level.empty() && level.back().id >= id)
            throw std::logic_error("an order joined its level with an ID below the tail's");
        level.push_back({id, qty});
        remember(id, sell, price);
    }

    // False when the order is not resting, which the dead-ID scenario relies on
    bool cancel(std::uint64_t id) {
        auto it = where_.find(id);
        if (it == where_.end()) return false;

        Location at = it->second;
        Levels& levels = side(at.sell);
        auto levelIt = levels.find(at.price);

        std::size_t index = indexOf(levelIt->second, id);

        erase(levels, levelIt, index);
        forget(id);
        return true;
    }

    // The engine's rules: the same price and a smaller or equal quantity keeps the place and the ID,
    // anything else goes to the tail of its level under newID.
    bool modify(std::uint64_t id, std::int32_t price, std::uint32_t qty, std::uint64_t newID) {
        Placed placed;
        if (!find(id, placed)) return false;

        if (price == placed.price && qty <= placed.qty) {
            side(placed.sell).find(price)->second[placed.index].qty = qty;
            return true;
        }

        cancel(id);
        add(placed.sell, price, qty, newID);
        return true;
    }

    // An incoming order takes from the best levels of the other side while the limit allows. Returns the filled quantity.
    std::uint64_t match(bool sell, std::int32_t limit, std::uint64_t qty) {
        Levels& levels = side(!sell);
        std::uint64_t filled {0};

        while (qty > 0 && !levels.empty()) {
            auto it = sell ? std::prev(levels.end()) : levels.begin();
            if (sell ? it->first < limit : it->first > limit) break;

            Level& level = it->second;
            while (qty > 0 && !level.empty()) {
                Entry& head = level.front();
                std::uint64_t taken = std::min<std::uint64_t>(head.qty, qty);

                filled += taken;
                qty -= taken;
                if (taken == head.qty) {
                    forget(head.id);
                    level.erase(level.begin());
                } else {
                    head.qty -= static_cast<std::uint32_t>(taken);
                }
            }
            if (level.empty()) levels.erase(it);
        }

        return filled;
    }

    // The top levels of both sides, as the book is asked about them
    Signature signature(std::size_t levels) const {
        Signature out;
        out.size = size();
        out.bestBid = bestBid();
        out.bestAsk = bestAsk();

        for (const LevelRef& ref : top(false, levels)) out.bids.emplace_back(ref.price, ref.qty);
        for (const LevelRef& ref : top(true, levels)) out.asks.emplace_back(ref.price, ref.qty);
        return out;
    }
};

} // namespace bench
