#include "fifo_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace convert {

void FifoBook::link(std::uint32_t slot) {
    Node& node = nodes_[slot];
    Level& level = sideOf(node.sell)[node.price];

    node.prev = level.tail;
    node.next = NONE;
    if (level.tail != NONE) nodes_[level.tail].next = slot;
    else level.head = slot;
    level.tail = slot;

    ++level.count;
    level.qty += node.qty;
    ++(node.sell ? restingAsk_ : restingBid_);
}

void FifoBook::unlink(std::uint32_t slot) {
    Node& node = nodes_[slot];
    auto& side = sideOf(node.sell);
    auto it = side.find(node.price);
    Level& level = it->second;

    if (node.prev != NONE) nodes_[node.prev].next = node.next;
    else level.head = node.next;
    if (node.next != NONE) nodes_[node.next].prev = node.prev;
    else level.tail = node.prev;

    level.qty -= node.qty;
    --(node.sell ? restingAsk_ : restingBid_);
    if (--level.count == 0) side.erase(it);
}

std::uint64_t FifoBook::add(bool sell, std::int32_t price, std::uint32_t qty) {
    std::uint32_t slot;
    if (!free_.empty()) {
        slot = free_.back();
        free_.pop_back();
    } else {
        slot = static_cast<std::uint32_t>(nodes_.size());
        nodes_.emplace_back();
    }

    std::uint64_t id = nextID_++;
    nodes_[slot] = {id, price, qty, NONE, NONE, sell};
    index_[id] = slot;
    link(slot);
    return id;
}

bool FifoBook::find(std::uint64_t id, OrderInfo& info) const {
    auto it = index_.find(id);
    if (it == index_.end()) return false;

    const Node& node = nodes_[it->second];
    info = {node.price, node.qty, node.sell};
    return true;
}

void FifoBook::remove(std::uint64_t id) {
    auto it = index_.find(id);
    if (it == index_.end())
        throw std::invalid_argument("order is not in the book");

    unlink(it->second);
    free_.push_back(it->second);
    index_.erase(it);
}

void FifoBook::reduce(std::uint64_t id, std::uint32_t newQty) {
    auto it = index_.find(id);
    if (it == index_.end())
        throw std::invalid_argument("order is not in the book");

    Node& node = nodes_[it->second];
    if (newQty == 0 || newQty > node.qty)
        throw std::invalid_argument("new quantity must be above 0 and not above the current one");

    sideOf(node.sell).at(node.price).qty -= node.qty - newQty;
    node.qty = newQty;
}

std::uint64_t FifoBook::modify(std::uint64_t id, std::int32_t price, std::uint32_t qty) {
    OrderInfo info;
    if (!find(id, info))
        throw std::invalid_argument("order is not in the book");

    if (price == info.price && qty == info.qty) return id;
    if (price == info.price && qty < info.qty) {
        reduce(id, qty);
        return id;
    }

    remove(id);
    return add(info.sell, price, qty);
}

bool FifoBook::crosses(bool sell, std::int32_t price) const {
    if (sell) return !bids_.empty() && price <= bids_.rbegin()->first;
    return !asks_.empty() && price >= asks_.begin()->first;
}

std::int32_t FifoBook::bestPrice(bool sell) const {
    if (sell) return asks_.empty() ? 0 : asks_.begin()->first;
    return bids_.empty() ? 0 : bids_.rbegin()->first;
}

std::int32_t FifoBook::bestWithout(bool sell, std::int32_t price) const {
    std::int32_t best = bestPrice(sell);
    if (best != price) return best;

    if (sell) {
        auto it = asks_.begin();
        return (++it == asks_.end()) ? 0 : it->first;
    }
    auto it = bids_.rbegin();
    return (++it == bids_.rend()) ? 0 : it->first;
}

std::uint32_t FifoBook::ordersAt(bool sell, std::int32_t price) const {
    auto it = sideOf(sell).find(price);
    return (it == sideOf(sell).end()) ? 0 : it->second.count;
}

bool FifoBook::isTail(std::uint64_t id) const {
    auto it = index_.find(id);
    return it != index_.end() && nodes_[it->second].next == NONE;
}

bool FifoBook::isHeadOfBest(std::uint64_t id) const {
    auto it = index_.find(id);
    if (it == index_.end()) return false;

    const Node& node = nodes_[it->second];
    return node.prev == NONE && node.price == bestPrice(node.sell);
}

template<bool aggressorSell>
std::uint32_t FifoBook::simulate(std::int32_t limit, std::uint32_t qty, std::vector<Fill>& fills) const {
    std::uint32_t remaining = qty;

    auto walk = [&](auto first, auto last) {
        for (auto it = first; it != last && remaining > 0; ++it) {
            // Buyers take asks up to the limit, sellers take bids down to it
            if (aggressorSell ? it->first < limit : it->first > limit) return;

            for (std::uint32_t slot = it->second.head; slot != NONE && remaining > 0; slot = nodes_[slot].next) {
                std::uint32_t taken = std::min(remaining, nodes_[slot].qty);
                fills.push_back({nodes_[slot].id, taken});
                remaining -= taken;
            }
        }
    };

    if constexpr (aggressorSell) walk(bids_.rbegin(), bids_.rend());
    else walk(asks_.begin(), asks_.end());

    return qty - remaining;
}

std::uint32_t FifoBook::simulateIoc(bool sell, std::int32_t limit, std::uint32_t qty, std::vector<Fill>& fills) const {
    fills.clear();
    return sell ? simulate<true>(limit, qty, fills) : simulate<false>(limit, qty, fills);
}

BookState FifoBook::state() const {
    BookState state;
    state.restingBid = restingBid_;
    state.restingAsk = restingAsk_;
    state.levelsBid = static_cast<std::uint32_t>(bids_.size());
    state.levelsAsk = static_cast<std::uint32_t>(asks_.size());

    if (!bids_.empty()) {
        state.bestBid = bids_.rbegin()->first;
        state.bidQty = static_cast<std::uint32_t>(bids_.rbegin()->second.qty);
    }
    if (!asks_.empty()) {
        state.bestAsk = asks_.begin()->first;
        state.askQty = static_cast<std::uint32_t>(asks_.begin()->second.qty);
    }
    return state;
}

}
