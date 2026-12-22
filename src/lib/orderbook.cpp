#include "orderbook/orderbook.hpp"
#include "orderbook/order.hpp"
#include "orderbook/types.hpp"

#include <cassert>
#include <iostream>
#include <iomanip>
#include <algorithm>
#include <bit>
#include <limits>
#include <stdexcept>
#include <string>
#include <utility>

namespace orderbook {

// 512 MB of window
static constexpr std::size_t MAX_WINDOW_SIZE = std::size_t {1} << 24;
static constexpr std::size_t SLOT_BYTES = sizeof(detail::Level);

static std::string nearestPowersOfTwo(std::size_t size) {
    std::size_t below = std::bit_floor(size);

    // Doubling the largest power of two would wrap around
    if (below > std::numeric_limits<std::size_t>::max() / 2)
        return "the nearest is " + std::to_string(below);
    return "the nearest are " + std::to_string(below) + " and " + std::to_string(below * 2);
}

BookConfig OrderBook::validated(BookConfig config) {
    if (config.tickSize <= 0)
        throw std::invalid_argument("tickSize must be greater than 0");

    // The defaults are the edges of the Price range, which are rarely on the tick
    if (config.maxPrice == std::numeric_limits<Price>::max())
        config.maxPrice -= config.maxPrice % config.tickSize;
    if (config.minPrice == 1)
        config.minPrice = config.tickSize;

    if (config.minPrice <= 0)
        throw std::invalid_argument("minPrice must be greater than 0");
    if (config.minPrice > config.maxPrice)
        throw std::invalid_argument("minPrice must not exceed maxPrice");
    if (config.maxPrice % config.tickSize != 0)
        throw std::invalid_argument(
            "maxPrice (" + std::to_string(config.maxPrice) +
            ") must be a multiple of tickSize (" + std::to_string(config.tickSize) +
            "); set minPrice and maxPrice to multiples of the tick");
    if (config.minPrice % config.tickSize != 0)
        throw std::invalid_argument(
            "minPrice (" + std::to_string(config.minPrice) +
            ") must be a multiple of tickSize (" + std::to_string(config.tickSize) +
            "); set minPrice and maxPrice to multiples of the tick");
    if (config.windowSize == 0)
        throw std::invalid_argument("windowSize must be greater than 0");
    if (!std::has_single_bit(config.windowSize))
        throw std::invalid_argument(
            "windowSize (" + std::to_string(config.windowSize) +
            ") must be a power of two; " + nearestPowersOfTwo(config.windowSize));
    if (config.windowSize > MAX_WINDOW_SIZE)
        throw std::invalid_argument(
            "windowSize (" + std::to_string(config.windowSize) +
            ") is above the largest, " + std::to_string(MAX_WINDOW_SIZE) +
            "; each slot takes " + std::to_string(SLOT_BYTES) + " bytes");

    return config;
}

OrderBook::OrderBook(BookConfig config)
    : config_(validated(config)),
    levels_(config_.tickSize, config_.minPrice, config_.maxPrice, config_.windowSize) {}

// Moving a vector onto itself may empty it, so it is checked here for every member
OrderBook& OrderBook::operator=(OrderBook&& other) noexcept {
    if (this != &other) {
        config_ = other.config_;
        nextID_ = other.nextID_;
        pool_ = std::move(other.pool_);
        levels_ = std::move(other.levels_);
        orders_ = std::move(other.orders_);
        policies_ = std::move(other.policies_);
        events_ = std::move(other.events_);
        sequence_ = other.sequence_;
    }
    return *this;
}

// The live slots of the pool are exactly the resting orders
std::size_t OrderBook::size() const {
    return pool_.size();
}

const Order* OrderBook::getBestBid() const {
    detail::PriceLevels::Cursor best = levels_.best<Side::buy>();
    if (best.level == nullptr) return nullptr;
    return &best.level->queue.head->order;
}

const Order* OrderBook::getBestAsk() const {
    detail::PriceLevels::Cursor best = levels_.best<Side::sell>();
    if (best.level == nullptr) return nullptr;
    return &best.level->queue.head->order;
}

bool OrderBook::empty() const {
    return pool_.size() == 0;
}

Quantity OrderBook::getLevelQuantity(Side side, Price price) const {
    const detail::Level* level = levels_.levelOf(side, price);
    if (level == nullptr) return 0;
    return level->data.qty_;
}

std::size_t OrderBook::getLevelCount(Side side, Price price) const {
    const detail::Level* level = levels_.levelOf(side, price);
    if (level == nullptr) return 0;
    return level->data.count_;
}

// O(levels returned)
std::vector<LevelView> OrderBook::getDepth(Side side, std::size_t levels) const {
    if (side == Side::buy) return depthOf<Side::buy>(levels);
    return depthOf<Side::sell>(levels);
}

BookSnapshot OrderBook::getSnapshot() const {
    return {sequence_, ordersOf<Side::buy>(), ordersOf<Side::sell>()};
}

const Order* OrderBook::getOrder(OrderID id) const {
    const detail::OrderNode* node = orders_.find(id);
    if (node == nullptr) return nullptr;
    return &node->order;
}

const BookConfig& OrderBook::getBookConfig() const {
    return config_;
}

SelfTradePolicy OrderBook::getSelfTradePolicy(OwnerID ownerID) const {
    auto it = policies_.find(ownerID);
    if (it != policies_.end()) return it->second;
    return config_.defaultSelfTradePolicy;
}

std::span<const BookEvent> OrderBook::events() const {
    return events_;
}

void OrderBook::setSelfTradePolicy(OwnerID ownerID, SelfTradePolicy policy) {
    policies_[ownerID] = policy;
}

void OrderBook::clearEvents() {
    events_.clear();
}

[[gnu::always_inline]] void OrderBook::announce(const Change& change) {
    events_.push_back({sequence_ + 1, change});
    ++sequence_;
}

[[gnu::noinline]] void OrderBook::announceAdded(const Order& order, OrderID replacedID) {
    announce(Added {order.getID(), order.getRemainingQuantity(), replacedID, order.getPrice(),
        order.getOwnerID(), order.getSide()});
}

[[gnu::noinline]] void OrderBook::announceExecuted(const Order& resting, const Order& incoming, Quantity qty) {
    announce(Executed {resting.getID(), incoming.getID(), qty, resting.getPrice(),
        resting.getOwnerID(), incoming.getOwnerID()});
}

[[gnu::noinline]] void OrderBook::announceReduced(OrderID orderID, Quantity qty) {
    announce(Reduced {orderID, qty});
}

[[gnu::noinline]] void OrderBook::announceCancelled(const Order& order, CancelReason reason) {
    announce(Cancelled {order.getID(), order.getRemainingQuantity(), reason});
}

void OrderBook::unannounce() {
    events_.pop_back();
    --sequence_;
}

RejectReason OrderBook::rejectionOf(Price price) const {
    if (price < config_.minPrice) return RejectReason::priceBelowMinimum;
    if (price > config_.maxPrice) return RejectReason::priceAboveMaximum;
    if (price % config_.tickSize != 0) return RejectReason::priceOffTick;

    // A moved-from book has no levels
    throw std::logic_error("the book has been moved from");
}

OrderResult OrderBook::rejected(RejectReason reason, OrderID orderID) {
    return {.orderID = orderID, .state = OrderState::rejected, .rejectReason = reason};
}

// In this order, so that the comparisons cannot overflow
[[gnu::always_inline]] bool OrderBook::isLegal(Price price) const {
    return config_.minPrice <= price && price <= config_.maxPrice && price % config_.tickSize == 0;
}

[[gnu::always_inline]] bool OrderBook::match(Order& incoming, Price limit, OrderResult& result) {
    if (incoming.getSide() == Side::buy) return matchAgainst<Side::sell>(incoming, limit, result);
    return matchAgainst<Side::buy>(incoming, limit, result);
}

bool OrderBook::matchTop(Order& incoming, const detail::PriceLevels::Cursor& best, OrderResult& result) {
    detail::OrderNode* resting = best.level->queue.head;

    if (resting->order.getOwnerID() == incoming.getOwnerID()) {
        if (getSelfTradePolicy(incoming.getOwnerID()) == SelfTradePolicy::cancelNewest) {
            result.cancelReason = CancelReason::selfTrade;
            return false;
        }

        result.selfTradeCancelledIDs.push_back(resting->order.getID());   // first: it can throw
        if (config_.feed) announceCancelled(resting->order, CancelReason::selfTrade);
        removeNode(resting);
        return true;
    }

    Quantity qty = std::min(incoming.getRemainingQuantity(), resting->order.getRemainingQuantity());

    bool incomingIsBuy = incoming.getSide() == Side::buy;
    OrderID bidID = incomingIsBuy ? incoming.getID() : resting->order.getID();
    OrderID askID = incomingIsBuy ? resting->order.getID() : incoming.getID();
    OwnerID bidOwner = incomingIsBuy ? incoming.getOwnerID() : resting->order.getOwnerID();
    OwnerID askOwner = incomingIsBuy ? resting->order.getOwnerID() : incoming.getOwnerID();
    result.trades.push_back({ bidID, askID, best.price, qty, bidOwner, askOwner });

    if (config_.feed) announceExecuted(resting->order, incoming, qty);

    // After the pushes, which can throw
    incoming.fill(qty);
    levels_.fill(resting, qty);

    if (resting->order.isFilled()) removeNode(resting);
    return true;
}

// O(n) so that updates can be O(1)
bool OrderBook::canFullyFill(const Order& order, Price limit, OrderResult& result) const {
    if (order.getSide() == Side::buy) return canFullyFillAgainst<Side::sell>(order, limit, result);
    return canFullyFillAgainst<Side::buy>(order, limit, result);
}

OrderResult OrderBook::addOrder(OwnerID owner, OrderType type, Side side, Price price, Quantity qty) {
    if (!isLegal(price) || !levels_.hasSlots()) return rejected(rejectionOf(price));
    if (qty == 0) return rejected(RejectReason::zeroQuantity);

    return addAt(owner, type, side, price, qty);
}

void OrderBook::finish(OrderResult& result, const Order& order) {
    result.filledQuantity = order.getStartQuantity() - order.getRemainingQuantity();
    result.restingQuantity = order.getRemainingQuantity();

    // The state is newOrder until something trades
    if (order.isFilled()) result.state = OrderState::filled;
    else if (result.filledQuantity > 0) result.state = OrderState::partiallyFilled;
}

void OrderBook::finishCancelled(OrderResult& result, const Order& order) {
    result.filledQuantity = order.getStartQuantity() - order.getRemainingQuantity();
    result.state = OrderState::cancelled;
}

OrderResult OrderBook::addAt(OwnerID owner, OrderType type, Side side, Price price, Quantity qty) {
    OrderID id = nextID_++;
    Order incoming(id, owner, type, side, price, qty);

    OrderResult result {.orderID = id};

    if (type == OrderType::FOK && !canFullyFill(incoming, price, result)) {
        finishCancelled(result, incoming);
        return result;
    }

    if (!match(incoming, price, result)) {
        finishCancelled(result, incoming);
        return result;
    }

    if (type == OrderType::IOC && !incoming.isFilled()) {
        result.cancelReason = CancelReason::unfilled;
        finishCancelled(result, incoming);
        return result;
    }

    // Only now: an order that never rests allocates nothing
    if (!incoming.isFilled()) {
        if (config_.feed) announceAdded(incoming, 0);
        try {
            rest(incoming);
        } catch (...) {
            // The order never rested, so its message goes
            if (config_.feed) unannounce();
            throw;
        }
    }

    finish(result, incoming);
    return result;
}

OrderResult OrderBook::addMarketOrder(OwnerID owner, Side side, Quantity qty) {
    if (qty == 0) return rejected(RejectReason::zeroQuantity);

    // An IOC never rests, so the band edge works as the worst price
    Price price = (side == Side::buy) ? config_.maxPrice : config_.minPrice;
    if (!isLegal(price) || !levels_.hasSlots()) return rejected(rejectionOf(price));
    return addAt(owner, OrderType::IOC, side, price, qty);
}

[[gnu::always_inline]] detail::OrderNode* OrderBook::store(const Order& order) {
    detail::OrderNode* node = pool_.allocate(order);
    try {
        orders_.insert(order.getID(), node);
    } catch (...) {
        pool_.release(node);
        throw;
    }
    return node;
}

[[gnu::always_inline]] void OrderBook::unstore(detail::OrderNode* node) {
    orders_.erase(node->order.getID());
    pool_.release(node);   // last: nothing reads the node after this
}

[[gnu::always_inline]] void OrderBook::rest(const Order& order) {
    // The window may move, so the position comes after
    std::size_t position = levels_.prepareFor(order.getSide(), order.getPrice());
    detail::OrderNode* node = store(order);

    try {
        levels_.add(node, position);
    } catch (...) {
        unstore(node);
        throw;
    }
}

[[gnu::always_inline]] void OrderBook::removeNode(detail::OrderNode* node) {
    levels_.remove(node);
    unstore(node);
}

CancelResult OrderBook::cancelOrder(OrderID orderID, CancelReason reason) {
    assert(reason != CancelReason::none);

    // A moved-from book has an empty table, so it finds nothing
    detail::OrderNode* node = orders_.find(orderID);
    if (node == nullptr)
        return {.orderID = orderID, .state = OrderState::rejected, .rejectReason = RejectReason::unknownOrder};

    const Order& order = node->order;
    Quantity filled = order.getStartQuantity() - order.getRemainingQuantity();
    CancelResult result {.orderID = orderID, .filledQuantity = filled, .cancelReason = reason};

    if (config_.feed) announceCancelled(order, reason);
    removeNode(node);
    return result;
}

OrderResult OrderBook::modifyOrder(OrderID orderID, Price newPrice, Quantity newQty) {
    detail::OrderNode* node = orders_.find(orderID);
    if (node == nullptr) return rejected(RejectReason::unknownOrder, orderID);

    OwnerID owner = node->order.getOwnerID();
    OrderType type = node->order.getType();
    Side side = node->order.getSide();
    Price oldPrice = node->order.getPrice();
    Quantity oldQty = node->order.getRemainingQuantity();

    if (!isLegal(newPrice)) return rejected(rejectionOf(newPrice), orderID);
    if (newQty == 0) return rejected(RejectReason::zeroQuantity, orderID);

    if (newPrice == oldPrice && newQty == oldQty) {
        OrderResult result {.orderID = orderID};
        finish(result, node->order);
        return result;
    }

    // Friendly
    if (newPrice == oldPrice && newQty < oldQty) {
        if (config_.feed) announceReduced(orderID, oldQty - newQty);
        levels_.reduce(node, oldQty - newQty);

        OrderResult result {.orderID = orderID};
        finish(result, node->order);
        return result;
    }

    // Unfriendly
    std::size_t restingBefore = size();
    if (config_.feed) announceCancelled(node->order, CancelReason::replaced);

    Order incoming(nextID_++, owner, type, side, newPrice, newQty);
    OrderResult result {.orderID = incoming.getID(), .replacedOrderID = orderID};
    bool stopped {false};
    bool added {false};

    // Matching only touches the other side, so the original can stay until nothing can throw
    try {
        stopped = !match(incoming, newPrice, result);
        if (!stopped && !incoming.isFilled()) {
            if (config_.feed) {
                announceAdded(incoming, orderID);
                added = true;
            }
            rest(incoming);
        }
    } catch (...) {
        // The order never rested, so its message goes
        if (added) unannounce();

        // It can only stay if the book has not changed, and then its Cancelled is the only message left
        if (incoming.getRemainingQuantity() < newQty || size() < restingBefore) removeNode(node);
        else if (config_.feed) unannounce();
        throw;
    }

    removeNode(node);
    if (stopped) finishCancelled(result, incoming);
    else finish(result, incoming);
    return result;
}

} // namespace orderbook
