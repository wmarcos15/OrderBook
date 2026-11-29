#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <vector>

namespace convert {

// What a checkpoint and the flow statistics read from a book
struct BookState {
    std::int32_t bestBid {0};      // 0 when the side is empty
    std::int32_t bestAsk {0};
    std::uint32_t bidQty {0};      // at the best price
    std::uint32_t askQty {0};
    std::uint32_t restingBid {0};  // orders
    std::uint32_t restingAsk {0};
    std::uint32_t levelsBid {0};
    std::uint32_t levelsAsk {0};

    std::uint32_t resting() const {return restingBid + restingAsk;}
};

struct OrderInfo {
    std::int32_t price;
    std::uint32_t qty;
    bool sell;
};

struct Fill {
    std::uint64_t id;
    std::uint32_t qty;

    bool operator==(const Fill&) const = default;
};

// The state of one book of the engine, in the order the engine keeps it (arrival order inside
// a level), and the IDs the engine will hand out. It does not match: the caller decides what
// trades, asks simulateIoc what an IOC would do, and applies the result with remove and reduce.
class FifoBook {
    private:
        static constexpr std::uint32_t NONE = ~std::uint32_t {0};

        struct Node {
            std::uint64_t id;
            std::int32_t price;
            std::uint32_t qty;
            std::uint32_t prev;
            std::uint32_t next;
            bool sell;
        };

        struct Level {
            std::uint32_t head {NONE};
            std::uint32_t tail {NONE};
            std::uint32_t count {0};
            std::uint64_t qty {0};
        };

        std::vector<Node> nodes_;
        std::vector<std::uint32_t> free_;
        std::unordered_map<std::uint64_t, std::uint32_t> index_;
        std::map<std::int32_t, Level> bids_; // best bid is the last
        std::map<std::int32_t, Level> asks_; // best ask is the first
        std::uint64_t nextID_ {1};
        std::uint32_t restingBid_ {0};
        std::uint32_t restingAsk_ {0};

        std::map<std::int32_t, Level>& sideOf(bool sell) {return sell ? asks_ : bids_;}
        const std::map<std::int32_t, Level>& sideOf(bool sell) const {return sell ? asks_ : bids_;}

        void link(std::uint32_t slot);
        void unlink(std::uint32_t slot);

        template<bool aggressorSell>
        std::uint32_t simulate(std::int32_t limit, std::uint32_t qty, std::vector<Fill>& fills) const;

    public:
        std::uint64_t nextID() const {return nextID_;}
        std::size_t size() const {return index_.size();}
        bool contains(std::uint64_t id) const {return index_.count(id) > 0;}

        // Takes an ID without resting anything: what an IOC does
        std::uint64_t consumeID() {return nextID_++;}

        // At the tail of its level, with the next ID, which it returns
        std::uint64_t add(bool sell, std::int32_t price, std::uint32_t qty);

        // True and the order's data when the ID rests here
        bool find(std::uint64_t id, OrderInfo& info) const;

        void remove(std::uint64_t id);

        // Keeps the place; the new quantity is above 0 and below the current one
        void reduce(std::uint64_t id, std::uint32_t newQty);

        // As the engine's modifyOrder when nothing crosses: nothing for the same price and quantity,
        // a reduction in place for the same price and less, else a new order at the tail with a new
        // ID. Returns the ID the order has afterwards. The ID must rest here.
        std::uint64_t modify(std::uint64_t id, std::int32_t price, std::uint32_t qty);

        // An order on this side at this price would trade now
        bool crosses(bool sell, std::int32_t price) const;

        // 0 when the side is empty
        std::int32_t bestPrice(bool sell) const;

        // The best price once the level at price loses its last order, which is what the caller
        // knows about; 0 when nothing is left
        std::int32_t bestWithout(bool sell, std::int32_t price) const;

        std::uint32_t ordersAt(bool sell, std::int32_t price) const;
        bool isTail(std::uint64_t id) const;
        bool isHeadOfBest(std::uint64_t id) const;

        // What an IOC from this side with this limit would take, level by level, in queue order.
        // Returns the quantity filled, which is below qty when the book runs out of orders in range.
        std::uint32_t simulateIoc(bool sell, std::int32_t limit, std::uint32_t qty, std::vector<Fill>& fills) const;

        BookState state() const;
};

}
