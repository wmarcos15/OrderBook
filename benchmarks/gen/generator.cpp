#include "generator.hpp"

#include "itch_writer.hpp"
#include "replay_format.hpp"

#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstdio>
#include <sstream>
#include <stdexcept>
#include <unordered_set>

using orderbook::Order;
using orderbook::OrderID;
using orderbook::OrderType;
using orderbook::OwnerID;
using orderbook::Price;
using orderbook::Quantity;
using orderbook::Side;

namespace {

// Upper edges of the shares / depth buckets of gDepthRatio; the last bucket is above the last edge
constexpr double RATIO_EDGES[16] = {0.01, 0.02, 0.05, 0.1, 0.2, 0.3, 0.5, 0.7, 0.9, 0.999999, 1.000001, 1.5, 2, 3, 5, 10};
constexpr double RATIO_LAST_HIGH = 20;
constexpr std::size_t RATIO_EXACT = 10;     // the bucket around 1.0

// A sweep of many orders does not silence the next executions for longer than this many fills
constexpr std::int64_t MAX_EXECUTION_DEBT = -64;
constexpr std::uint64_t UNIT = std::uint64_t {1} << 32;
constexpr std::int64_t MAX_BIAS = static_cast<std::int64_t>(0.4 * 4294967296.0);
constexpr std::uint64_t MILLION = 1'000'000;
constexpr std::size_t DEPTH_LEVELS = 64;
constexpr std::uint64_t NO_DEATH = UINT64_MAX;
constexpr std::size_t MAX_ORDERS = 4'096;
constexpr Qty MAX_QTY = Qty {1} << 31;

std::uint32_t thresholdOf(double probability) {
    double scaled = std::min(std::max(probability, 0.0), 1.0) * 4294967296.0;
    return scaled >= 4294967295.0 ? UINT32_MAX : static_cast<std::uint32_t>(scaled);
}

std::uint64_t sumOf(const Counts& counts) {
    std::uint64_t sum {0};
    for (std::uint64_t count : counts) sum += count;
    return sum;
}

// The sizes: the most common values exactly, the rest uniform inside their log2 bucket
Counts sizeCounts(const Calibration& tables) {
    Counts counts;
    Counts buckets = tables.addSizeLog2;
    for (const auto& [value, count] : tables.addSizeTop) {
        counts.push_back(count);
        std::size_t bucket = std::min<std::size_t>(buckets.size() - 1, std::bit_width(value));
        buckets[bucket] = (buckets[bucket] > count) ? buckets[bucket] - count : 0;
    }
    for (std::uint64_t count : buckets) counts.push_back(count);
    return counts;
}

// The row of lifeMsg.cancelled for a distance: 0 improves, 1 is 0 ticks, 2 is 1 tick, 3 is 2-3, ...
std::size_t lifeRow(bool improves, std::uint64_t distance) {
    if (improves) return 0;
    return std::min<std::size_t>(22, 1 + std::bit_width(distance));
}

std::string numbersOf(std::vector<std::uint32_t> values) {
    if (values.empty()) return "{\"min\": 0, \"median\": 0, \"max\": 0}";

    std::sort(values.begin(), values.end());
    std::ostringstream text;
    text << "{\"min\": " << values.front() << ", \"median\": " << values[values.size() / 2]
            << ", \"max\": " << values.back() << "}";
    return text.str();
}

}

// --------------------------
// Event
// --------------------------

std::uint64_t Event::checksumTerm() const {
    if (record.op == BENCH_OP_CANCEL) return 0;

    std::uint64_t term = newID;
    for (const Fill& fill : fills) term += fill.qty;
    return term;
}

// --------------------------
// IdMap
// --------------------------

Generator::IdMap::IdMap()
    : keys_(std::size_t {1} << 12), values_(std::size_t {1} << 12)
{}

std::size_t Generator::IdMap::home(std::uint64_t key) const {
    std::uint64_t mixed = key * 0x9E3779B97F4A7C15ULL;
    return static_cast<std::size_t>(mixed >> 20) & (keys_.size() - 1);
}

void Generator::IdMap::grow() {
    std::vector<std::uint64_t> oldKeys(keys_.size() * 2);
    std::vector<std::uint32_t> oldValues(keys_.size() * 2);
    oldKeys.swap(keys_);
    oldValues.swap(values_);

    count_ = 0;
    for (std::size_t i {0}; i < oldKeys.size(); ++i) {
        if (oldKeys[i] != 0) set(oldKeys[i], oldValues[i]);
    }
}

bool Generator::IdMap::find(std::uint64_t key, std::uint32_t& value) const {
    for (std::size_t i {home(key)};; i = (i + 1) & (keys_.size() - 1)) {
        if (keys_[i] == 0) return false;
        if (keys_[i] == key) {
            value = values_[i];
            return true;
        }
    }
}

void Generator::IdMap::set(std::uint64_t key, std::uint32_t value) {
    if ((count_ + 1) * 2 > keys_.size()) grow();

    std::size_t i = home(key);
    while (keys_[i] != 0 && keys_[i] != key) i = (i + 1) & (keys_.size() - 1);

    if (keys_[i] == 0) ++count_;
    keys_[i] = key;
    values_[i] = value;
}

// Backward shift, so that no deleted marks pile up
void Generator::IdMap::erase(std::uint64_t key) {
    const std::size_t mask = keys_.size() - 1;
    std::size_t i = home(key);
    while (keys_[i] != key) {
        if (keys_[i] == 0) return;
        i = (i + 1) & mask;
    }

    keys_[i] = 0;
    --count_;

    for (std::size_t j {(i + 1) & mask}; keys_[j] != 0; j = (j + 1) & mask) {
        std::size_t wanted = home(keys_[j]);
        bool stays = (i <= j) ? (i < wanted && wanted <= j) : (i < wanted || wanted <= j);
        if (stays) continue;

        keys_[i] = keys_[j];
        values_[i] = values_[j];
        keys_[j] = 0;
        i = j;
    }
}

void Generator::IdMap::clear() {
    std::fill(keys_.begin(), keys_.end(), 0);
    count_ = 0;
}

// --------------------------
// Setup
// --------------------------

Generator::Generator(const Calibration& tables, const Preset& preset, std::uint64_t seed, std::uint64_t driftPerMillion)
    : tables_ {tables}, preset_ {preset}, driftPerMillion_ {driftPerMillion}, rng_ {seed},
      addDist_ {tables.addDist}, size_ {sizeCounts(tables)}, move_ {tables.uMove}, share_ {tables.xShare},
      ratio_ {tables.gDepthRatio}, levelsTouched_ {tables.gLevels}, ordersTouched_ {tables.gOrders}
{
    for (const Counts& row : tables.trans) trans_.emplace_back(row);

    // A distance row with no lifetimes borrows the nearest row that has some
    for (std::size_t row {0}; row < tables.life.size(); ++row) {
        std::size_t source = row;
        for (std::size_t gap {1}; sumOf(tables.life[source]) == 0; ++gap) {
            if (row >= gap && sumOf(tables.life[row - gap]) > 0) source = row - gap;
            else if (row + gap < tables.life.size() && sumOf(tables.life[row + gap]) > 0) source = row + gap;
        }
        life_.emplace_back(tables.life[source]);
    }

    for (const auto& top : tables.addSizeTop) sizeRange_.emplace_back(top.first, top.first);
    for (std::size_t bucket {0}; bucket < tables.addSizeLog2.size(); ++bucket) {
        std::uint32_t low = (bucket == 0) ? 1 : static_cast<std::uint32_t>(std::min<std::uint64_t>(MAX_QTY, std::uint64_t {1} << (bucket - 1)));
        std::uint32_t high = (bucket == 0) ? 1 : (bucket >= 32 ? low : static_cast<std::uint32_t>((std::uint64_t {1} << bucket) - 1));
        sizeRange_.emplace_back(low, std::max(low, high));
    }

    walkThreshold_ = thresholdOf(preset.walkProbability);
    jumpThreshold_ = thresholdOf(preset.jumpProbability);
    pullPerTick_ = thresholdOf(preset.pullBack);

    orderbook::BookConfig config;
    config.tickSize = 1;
    config.minPrice = BAND_MIN;
    config.maxPrice = BAND_MAX;
    book_ = std::make_unique<orderbook::OrderBook>(config);
}

// --------------------------
// Resting orders
// --------------------------

void Generator::addLive(bool buy, OrderID id, std::uint64_t death) {
    std::size_t side = sideIndex(buy);
    where_.set(id, static_cast<std::uint32_t>(live_[side].size() << 1 | side));
    live_[side].push_back({id, death});
    if (death != NO_DEATH) deaths_[side].push({death, id});
}

// Long-lived orders far from the best, which no scheduled death takes. They come as whole levels in
// the shape of a real book: how far out the levels are, and how many orders each one holds.
void Generator::addResidents() {
    const std::span<const ResidentCell> shape = preset_.residentShape;

    // The table's levels are scaled so that the orders add up to residentPerSide
    double expected {0};
    for (const ResidentCell& cell : shape)
        expected += cell.levels / 100.0 * (1.5 * static_cast<double>(std::uint64_t {1} << cell.size) - 0.5);
    double scale = expected > 0 ? static_cast<double>(preset_.residentPerSide) / expected : 0;

    for (bool buy : {true, false}) {
        Price own = bestPrice(buy);
        std::int64_t from = (own != 0) ? std::int64_t {own} : (buy ? std::int64_t {market_} : std::int64_t {market_} + 1);

        std::size_t first {0};
        while (first < shape.size()) {
            // The cells of one distance bucket share its prices, which are drawn without repeats
            std::size_t last = first;
            while (last < shape.size() && shape[last].distance == shape[first].distance) ++last;

            std::vector<std::uint32_t> sizes;
            for (std::size_t i {first}; i < last; ++i) {
                double wanted = shape[i].levels / 100.0 * scale;
                auto levels = static_cast<std::uint64_t>(wanted);
                if (rng_.uniform() < wanted - static_cast<double>(levels)) ++levels;
                for (std::uint64_t j {0}; j < levels; ++j) sizes.push_back(shape[i].size);
            }

            std::uint64_t low = std::uint64_t {1} << (shape[first].distance - 1);
            std::uint64_t width = low;
            if (sizes.size() > width) sizes.resize(width);

            // Floyd's sampling: sizes.size() distinct offsets in [0, width)
            std::unordered_set<std::uint64_t> taken;
            for (std::uint64_t j {width - sizes.size()}; j < width; ++j) {
                std::uint64_t pick = rng_.below(j + 1);
                taken.insert(taken.contains(pick) ? j : pick);
            }

            // In order, so that the stream does not depend on how the set hashes
            std::vector<std::uint64_t> offsets(taken.begin(), taken.end());
            std::sort(offsets.begin(), offsets.end());

            std::size_t next {0};
            for (std::uint64_t offset : offsets) {
                std::int64_t distance = static_cast<std::int64_t>(low + offset);
                std::int64_t raw = buy ? from - distance : from + distance;
                Price price = clampPrice(buy, static_cast<Price>(std::clamp<std::int64_t>(raw, BAND_MIN, BAND_MAX)));

                std::uint64_t size = sizes[next++];
                std::uint64_t orders = (std::uint64_t {1} << size) + rng_.below(std::uint64_t {1} << size);
                for (std::uint64_t k {0}; k < orders; ++k) {
                    Qty qty = sampleSize();
                    OrderID id = nextID_;
                    orderbook::OrderResult result = book_->addOrder(nextOwner(), OrderType::GTC, sideOf(buy), price, qty);
                    checkID(result, id);
                    if (!result.trades.empty())
                        throw std::logic_error("a resident order traded");
                    ++nextID_;
                    addLive(buy, id, NO_DEATH);
                }
            }
            first = last;
        }
    }
}

void Generator::removeLive(OrderID id) {
    std::uint32_t value {0};
    if (!where_.find(id, value))
        throw std::logic_error("order is not resting");

    std::size_t side = value & 1;
    std::size_t index = value >> 1;

    // The last order takes its place
    Live moved = live_[side].back();
    live_[side][index] = moved;
    live_[side].pop_back();
    where_.erase(id);
    if (moved.id != id) where_.set(moved.id, static_cast<std::uint32_t>(index << 1 | side));
}

// The order keeps its place in live_ and its death, and gets a new entry in the queue
void Generator::renameLive(OrderID oldID, OrderID newID) {
    std::uint32_t value {0};
    if (!where_.find(oldID, value))
        throw std::logic_error("order is not resting");

    std::size_t side = value & 1;
    Live& live = live_[side][value >> 1];
    live.id = newID;

    where_.erase(oldID);
    where_.set(newID, value);
    if (live.death != NO_DEATH) deaths_[side].push({live.death, newID});
}

// Entries of orders that left some other way are dropped here
const Generator::Death* Generator::earliestDeath(bool buy) {
    DeathQueue& queue = deaths_[sideIndex(buy)];
    std::uint32_t value {0};
    while (!queue.empty() && !where_.find(queue.top().id, value)) queue.pop();

    return queue.empty() ? nullptr : &queue.top();
}

// --------------------------
// Market and prices
// --------------------------

Price Generator::bestPrice(bool buy) const {
    const Order* best = buy ? book_->getBestBid() : book_->getBestAsk();
    return best ? best->getPrice() : 0;
}

// Never crosses or locks the other side and never leaves the band
Price Generator::clampPrice(bool buy, Price price) const {
    std::int64_t clamped = price;
    Price other = bestPrice(!buy);
    if (other != 0) clamped = buy ? std::min<std::int64_t>(clamped, other - 1) : std::max<std::int64_t>(clamped, other + 1);

    return static_cast<Price>(std::clamp<std::int64_t>(clamped, BAND_MIN, BAND_MAX));
}

void Generator::moveMarket() {
    std::uint64_t draw = rng_.next();
    std::uint32_t walkDraw = static_cast<std::uint32_t>(draw >> 32);
    std::uint32_t jumpDraw = static_cast<std::uint32_t>(draw);

    // The pull toward the start is off when the market is meant to drift
    std::int64_t bias {0};
    if (!drifting_) {
        std::int64_t pull = static_cast<std::int64_t>(MID0 - market_) * pullPerTick_;
        bias = std::clamp<std::int64_t>(pull, -MAX_BIAS, MAX_BIAS);
    }

    std::int64_t move {0};
    if (jumpDraw < jumpThreshold_) {
        std::int64_t size = JUMP_MIN + static_cast<std::int64_t>(rng_.below(JUMP_MAX - JUMP_MIN + 1));
        bool up = static_cast<std::int64_t>(rng_.next() >> 32) < static_cast<std::int64_t>(UNIT / 2) + bias;
        move = up ? size : -size;
    } else if (walkDraw < walkThreshold_) {
        bool up = static_cast<std::int64_t>(rng_.next() >> 32) < static_cast<std::int64_t>(UNIT / 2) + bias;
        move = up ? 1 : -1;
    }

    if (drifting_) {
        driftAccumulator_ += driftPerMillion_;
        if (driftAccumulator_ >= MILLION) {
            driftAccumulator_ -= MILLION;
            move += driftDirection_;
        }
    }

    market_ = static_cast<std::int32_t>(std::clamp<std::int64_t>(market_ + move, MID0 - MARKET_LIMIT, MID0 + MARKET_LIMIT));

    // At the end of its range the drift turns round, so it keeps its speed for any run length
    if (market_ >= MID0 + MARKET_LIMIT) driftDirection_ = -1;
    else if (market_ <= MID0 - MARKET_LIMIT) driftDirection_ = 1;
}

// --------------------------
// Draws
// --------------------------

// Ticks toward the market, negative is away from it
std::int64_t Generator::sampleMove() {
    std::int64_t move {0};
    std::size_t bucket = move_.sample(rng_);
    if (bucket >= 21 && bucket <= 53) return static_cast<std::int64_t>(bucket) - 37;

    // Beyond 16 ticks there is one bucket per power of two
    std::size_t bits = (bucket > 53) ? bucket - 49 : 25 - bucket;
    std::uint64_t low = std::max<std::uint64_t>(17, std::uint64_t {1} << (bits - 1));
    std::uint64_t high = (std::uint64_t {1} << bits) - 1;
    move = static_cast<std::int64_t>(std::min(low + rng_.below(high - low + 1), preset_.maxDistance));
    return (bucket > 53) ? move : -move;
}

Qty Generator::sampleSize() {
    const auto& [low, high] = sizeRange_[size_.sample(rng_)];
    return low + static_cast<Qty>(rng_.below(std::uint64_t {high} - low + 1));
}

// Orders touched by a group: 0 to 15 exact, then uniform inside a power of two
std::size_t Generator::sampleOrders() {
    std::size_t bucket = ordersTouched_.sample(rng_);
    if (bucket < 16) return std::max<std::size_t>(1, bucket);

    std::uint64_t low = std::uint64_t {1} << (bucket - 12);
    return static_cast<std::size_t>(std::min<std::uint64_t>(low + rng_.below(low), MAX_ORDERS));
}

std::uint64_t Generator::sampleLifetime(std::size_t row) {
    std::size_t column = life_[row].sample(rng_);
    std::uint64_t life {0};
    if (column > 0) life = (std::uint64_t {1} << (column - 1)) + rng_.below(std::uint64_t {1} << (column - 1));

    life = std::min(life, preset_.lifeCap) * preset_.lifeScale;
    return std::min(life, preset_.lifeCap);
}

// --------------------------
// Messages
// --------------------------

void Generator::fillRecord(Event& event, std::uint8_t op, bool sell, Price price, Qty qty,
        std::uint32_t aux, OrderID id) const {
    event.record.op = op;
    event.record.flags = sell ? BENCH_FLAG_SELL : 0;
    event.record.book = 0;
    event.record.price = price;
    event.record.qty = qty;
    event.record.aux = aux;
    event.record.id = id;
}

void Generator::checkID(const orderbook::OrderResult& result, OrderID expected) const {
    if (result.orderID != expected)
        throw std::logic_error("the engine returned an unexpected id");
}

void Generator::cancelNow(OrderID id, Event& event) {
    const Order* order = book_->getOrder(id);
    if (order == nullptr)
        throw std::logic_error("scheduled order is not in the book");

    event.oldQty = static_cast<Qty>(order->getRemainingQuantity());
    event.oldPrice = order->getPrice();
    fillRecord(event, BENCH_OP_CANCEL, order->getSide() == Side::sell, event.oldPrice, event.oldQty, 0, id);

    book_->cancelOrder(id);
    removeLive(id);
}

void Generator::add(bool buy, Event& event) {
    // A distance beyond the preset's limit is drawn again, not cut, so no level collects the tail
    std::size_t bucket {0};
    std::uint64_t distance {0};
    for (int attempt {0}; attempt < 64; ++attempt) {
        bucket = addDist_.sample(rng_);
        distance = 0;
        if (bucket >= 1 && bucket <= 65) {
            distance = bucket - 1;
        } else if (bucket > 65) {
            // One bucket per power of two from 64 ticks
            std::uint64_t low = std::uint64_t {1} << (bucket - 60);
            distance = low + rng_.below(low);
        }

        // The table counts the new halves of replaces too, and those are far; plain adds mostly are not
        bool far = bucket >= FAR_BUCKET;
        if (distance <= preset_.maxDistance && (!far || rng_.uniform() < FAR_ACCEPT)) break;
    }
    distance = std::min(distance, preset_.maxDistance);
    bool improves = (bucket == 0);

    // The distance is from the best of the side. The market only anchors it: an add that would
    // push the best further from the anchor is less likely, one that brings it back more likely.
    Price own = bestPrice(buy);
    Price other = bestPrice(!buy);
    Price price;
    if (own != 0) {
        std::int64_t anchor = buy ? std::int64_t {market_} : std::int64_t {market_} + 1;
        std::int64_t away = buy ? std::int64_t {own} - anchor : anchor - own;
        double chance = std::min(1.0, static_cast<double>(std::abs(away)) * preset_.anchorPull);
        bool pulled = rng_.uniform() < chance;
        if (away > 0 && improves && pulled) {
            improves = false;
            distance = 0;
        } else if (away < 0 && !improves && distance == 0 && pulled) {
            improves = true;
        }

        // An improving add needs room: two ticks of spread
        std::int64_t gap = (other == 0) ? 2 : (buy ? std::int64_t {other} - own : std::int64_t {own} - other);
        if (improves && gap < 2) {
            improves = false;
            distance = 0;
        }

        std::int64_t signedDistance = improves ? -1 : static_cast<std::int64_t>(distance);
        price = static_cast<Price>(std::clamp<std::int64_t>(buy ? own - signedDistance : own + signedDistance, BAND_MIN, BAND_MAX));
    } else {
        // Nothing on the side: the reference quote is m for the bid and m + 1 for the ask
        std::int64_t raw;
        if (buy) raw = improves ? std::int64_t {market_} + 1 : std::int64_t {market_} - static_cast<std::int64_t>(distance);
        else raw = improves ? std::int64_t {market_} : std::int64_t {market_} + 1 + static_cast<std::int64_t>(distance);
        price = clampPrice(buy, static_cast<Price>(std::clamp<std::int64_t>(raw, BAND_MIN, BAND_MAX)));
    }

    Qty qty = sampleSize();
    std::uint64_t life = sampleLifetime(lifeRow(improves, distance));

    OrderID id = nextID_;
    orderbook::OrderResult result = book_->addOrder(nextOwner(), OrderType::GTC, sideOf(buy), price, qty);
    checkID(result, id);
    if (!result.trades.empty())
        throw std::logic_error("a generated add traded");
    ++nextID_;

    addLive(buy, id, step_ + std::max<std::uint64_t>(life, 1));
    stats_.maxLifetime = std::max(stats_.maxLifetime, life);
    ++stats_.adds;

    fillRecord(event, BENCH_OP_ADD, !buy, price, qty, 0, id);
    event.record.flags |= BENCH_FLAG_NEW_ID;
    event.newID = id;
}

// A whole cancel takes the earliest death that is due, from the side if it has one and from the
// other side if not; a partial cancel takes a share off any order of the side
bool Generator::cancel(bool buy, Event& event) {
    std::size_t side = sideIndex(buy);
    if (live_[side].empty() && live_[1 - side].empty()) return false;

    bool partial = !live_[side].empty() && rng_.below(tables_.mixD + tables_.mixX) >= tables_.mixD;
    if (!partial) {
        const Death* death = earliestDeath(buy);
        if (death == nullptr || death->step > step_) {
            buy = !buy;
            side = 1 - side;
            death = earliestDeath(buy);
        }
        if (death == nullptr || death->step > step_) return false;

        OrderID id = death->id;
        stats_.lateness += step_ - death->step;
        deaths_[side].pop();
        cancelNow(id, event);
        ++stats_.fullCancels;
        return true;
    }

    OrderID id = live_[side][rng_.below(live_[side].size())].id;
    const Order* order = book_->getOrder(id);
    Qty remaining = static_cast<Qty>(order->getRemainingQuantity());
    if (remaining < 2) return false;

    // Decile k removes between k tenths and k + 1 tenths of what is left
    std::size_t decile = std::min<std::size_t>(9, share_.sample(rng_));
    double share = (static_cast<double>(decile) + rng_.uniform()) / 10.0;
    Qty removed = std::clamp<Qty>(static_cast<Qty>(share * remaining), 1, remaining - 1);

    Price price = order->getPrice();
    Qty newQty = remaining - removed;
    orderbook::OrderResult result = book_->modifyOrder(id, price, newQty);
    if (result.state == orderbook::OrderState::rejected || result.orderID != id)
        throw std::logic_error("a partial cancel changed the order");

    event.oldQty = remaining;
    event.oldPrice = price;
    event.newID = id;
    fillRecord(event, BENCH_OP_MODIFY, !buy, price, newQty, 0, id);
    ++stats_.partialCancels;
    return true;
}

bool Generator::replace(bool buy, Event& event) {
    std::size_t side = sideIndex(buy);
    if (live_[side].empty()) return false;

    OrderID id = live_[side][rng_.below(live_[side].size())].id;
    const Order* order = book_->getOrder(id);
    Price oldPrice = order->getPrice();
    Qty qty = static_cast<Qty>(order->getRemainingQuantity());

    // A move to the same price would not lose the place in the queue, so draw again
    Price price = oldPrice;
    for (int attempt {0}; attempt < 8 && price == oldPrice; ++attempt) {
        std::int64_t move = sampleMove();
        price = clampPrice(buy, static_cast<Price>(std::clamp<std::int64_t>(
                std::int64_t {oldPrice} + (buy ? move : -move), BAND_MIN, BAND_MAX)));
    }
    if (price == oldPrice) return false;

    OrderID newID = nextID_;
    orderbook::OrderResult result = book_->modifyOrder(id, price, qty);
    if (result.state == orderbook::OrderState::rejected || result.orderID != newID || !result.trades.empty())
        throw std::logic_error("a replace did not give a new resting order");
    ++nextID_;

    renameLive(id, newID);
    event.oldQty = qty;
    event.oldPrice = oldPrice;
    event.newID = newID;
    fillRecord(event, BENCH_OP_MODIFY, !buy, price, qty, 0, id);
    event.record.flags |= BENCH_FLAG_NEW_ID | BENCH_FLAG_MODIFY_MOVE;
    ++stats_.replaces;
    return true;
}

// An execution on the resting side takes an IOC from the other side
bool Generator::execute(bool restingBuy, Event& event) {
    Side restingSide = sideOf(restingBuy);
    const Order* best = restingBuy ? book_->getBestBid() : book_->getBestAsk();
    if (best == nullptr) return false;

    Quantity depth = book_->getLevelQuantity(restingSide, best->getPrice());

    std::size_t bucket = ratio_.sample(rng_);
    double low = (bucket == 0) ? 0.0 : RATIO_EDGES[bucket - 1];
    double high = (bucket < 16) ? RATIO_EDGES[bucket] : RATIO_LAST_HIGH;
    double ratio = low + (high - low) * rng_.uniform();
    if (bucket == RATIO_EXACT) ratio = 1.0;
    Qty qty = static_cast<Qty>(std::clamp(ratio * depth + 0.5, 1.0, static_cast<double>(MAX_QTY)));

    // The group touches the measured number of levels and orders, and takes no more than they hold
    std::size_t reach = std::clamp<std::size_t>(levelsTouched_.sample(rng_), 1, DEPTH_LEVELS);
    std::size_t takes = sampleOrders();

    std::vector<orderbook::LevelView> levels = book_->getDepth(restingSide, reach);
    std::uint64_t reachable {0};
    std::uint64_t orders {0};
    for (const orderbook::LevelView& level : levels) {
        reachable += level.quantity;
        orders += level.count;
    }
    qty = static_cast<Qty>(std::min<std::uint64_t>(qty, reachable));

    // A single level has its first order exactly and the others at its average size; several
    // levels take their orders at the average size of them all
    takes = std::max(takes, levels.size());
    if (levels.size() == 1 && orders > takes) {
        std::uint64_t few = best->getRemainingQuantity() + (takes - 1) * (reachable / orders);
        qty = static_cast<Qty>(std::min<std::uint64_t>(qty, few));
    } else if (orders > takes) {
        qty = std::max<Qty>(1, static_cast<Qty>(std::min<std::uint64_t>(qty, reachable * takes / orders)));
    }

    // The limit is the level where the quantity runs out
    Price limit = best->getPrice();
    Quantity left = qty;
    for (const orderbook::LevelView& level : levels) {
        limit = level.price;
        if (level.quantity >= left) break;
        left -= level.quantity;
    }

    OrderID id = nextID_;
    orderbook::OrderResult result = book_->addOrder(nextOwner(), OrderType::IOC, sideOf(!restingBuy), limit, qty);
    checkID(result, id);
    ++nextID_;

    Quantity filled {0};
    for (const orderbook::Trade& trade : result.trades) {
        OrderID resting = restingBuy ? trade.bidID : trade.askID;
        event.fills.push_back({resting, trade.price, static_cast<Qty>(trade.quantity)});
        filled += trade.quantity;
        if (book_->getOrder(resting) == nullptr) removeLive(resting);
    }

    event.newID = id;
    fillRecord(event, BENCH_OP_IOC, restingBuy, limit, qty, static_cast<Qty>(filled), id);
    event.record.flags |= BENCH_FLAG_NEW_ID;
    ++stats_.iocs;
    stats_.iocFills += event.fills.size();
    return true;
}

// The chain says what happens next. Whole cancels carry out the scheduled deaths that are due, and
// the executions an earlier IOC already used are passed over: the chain counts them one per fill.
void Generator::nextFromChain(Event& event) {
    // A market that drifts leaves the book behind, so far behind it takes the levels in its way
    const Order* bid = book_->getBestBid();
    const Order* ask = book_->getBestAsk();
    if (drifting_ && bid != nullptr && ask != nullptr) {
        std::int64_t lag = std::int64_t {market_} - (std::int64_t {bid->getPrice()} + ask->getPrice()) / 2;
        if (std::llabs(lag) > CATCHUP_TICKS && execute(lag < 0, event)) return;
    }

    std::size_t chosen = trans_[previous_].sample(rng_);
    while ((chosen >> 1) == 3 && executionCredit_ < 0) {
        ++executionCredit_;
        previous_ = chosen;
        chosen = trans_[previous_].sample(rng_);
    }
    bool buy = (chosen & 1) != 0;

    // A side the chain cancels too little on would grow without end, so an add makes room by
    // carrying out a death that is overdue
    bool overdue {false};
    if ((chosen >> 1) == 0) {
        const Death* death = earliestDeath(buy);
        overdue = death != nullptr && step_ - death->step > MAX_LATENESS;
        if (overdue) ++stats_.overdueCancels;
    }

    bool done {false};
    switch (overdue ? 1 : chosen >> 1) {
        case 0: add(buy, event); done = true; break;
        case 1: done = cancel(buy, event); break;
        case 2: done = replace(buy, event); break;
        default:
            ++executionCredit_;
            done = execute(buy, event);
            if (done) executionCredit_ = std::max(executionCredit_ - static_cast<std::int64_t>(std::max<std::size_t>(1, event.fills.size())), MAX_EXECUTION_DEBT);
            else --executionCredit_;
            break;
    }
    if (!done) {
        add(buy, event);
        ++stats_.fallbackAdds;
        chosen = buy ? 1 : 0;
    }
    previous_ = chosen;
}

void Generator::next(Event& event) {
    event.record = {};
    event.newID = 0;
    event.oldQty = 0;
    event.oldPrice = 0;
    event.fills.clear();

    moveMarket();

    nextFromChain(event);

    stats_.minPrice = std::min(stats_.minPrice, event.record.price);
    stats_.maxPrice = std::max(stats_.maxPrice, event.record.price);

    ++step_;
    if (step_ % SAMPLE_EVERY == 0) {
        stats_.restingBids.push_back(static_cast<std::uint32_t>(live_[0].size()));
        stats_.restingAsks.push_back(static_cast<std::uint32_t>(live_[1].size()));
        stats_.levelsBids.push_back(static_cast<std::uint32_t>(book_->getDepth(Side::buy, SIZE_MAX).size()));
        stats_.levelsAsks.push_back(static_cast<std::uint32_t>(book_->getDepth(Side::sell, SIZE_MAX).size()));
    }
}

void Generator::warmUp(std::uint64_t messages) {
    Event scratch;
    for (std::uint64_t i {0}; i < messages; ++i) next(scratch);
}

std::vector<bench_record> Generator::begin() {
    addResidents();

    struct Saved {
        OrderID id;
        bool buy;
        Price price;
        Qty qty;
        std::uint64_t death;
    };

    std::vector<Saved> saved;
    for (std::size_t side {0}; side < 2; ++side) {
        for (const Live& live : live_[side]) {
            const Order* order = book_->getOrder(live.id);
            saved.push_back({live.id, side == 0, order->getPrice(), static_cast<Qty>(order->getRemainingQuantity()), live.death});
        }
    }
    std::sort(saved.begin(), saved.end(), [](const Saved& a, const Saved& b) {return a.id < b.id;});

    orderbook::BookConfig config;
    config.tickSize = 1;
    config.minPrice = BAND_MIN;
    config.maxPrice = BAND_MAX;
    book_ = std::make_unique<orderbook::OrderBook>(config);

    live_[0].clear();
    live_[1].clear();
    where_.clear();
    deaths_[0] = {};
    deaths_[1] = {};
    nextID_ = 1;
    stats_ = {};
    drifting_ = driftPerMillion_ > 0;

    std::vector<bench_record> snapshot;
    snapshot.reserve(saved.size());
    for (const Saved& order : saved) {
        OrderID id = nextID_;
        orderbook::OrderResult result = book_->addOrder(nextOwner(), OrderType::GTC, sideOf(order.buy), order.price, order.qty);
        checkID(result, id);
        if (!result.trades.empty())
            throw std::logic_error("a snapshot order traded");
        ++nextID_;

        addLive(order.buy, id, order.death);

        bench_record record {};
        record.op = BENCH_OP_ADD;
        record.flags = static_cast<std::uint8_t>((order.buy ? 0 : BENCH_FLAG_SELL) | BENCH_FLAG_NEW_ID);
        record.price = order.price;
        record.qty = order.qty;
        record.id = id;
        snapshot.push_back(record);
    }
    return snapshot;
}

bench_checkpoint checkpointOf(const orderbook::OrderBook& book, std::uint64_t record) {
    bench_checkpoint point {};
    point.record = record;

    const Order* bid = book.getBestBid();
    const Order* ask = book.getBestAsk();
    if (bid) {
        point.best_bid = bid->getPrice();
        point.bid_qty = static_cast<Qty>(book.getLevelQuantity(Side::buy, bid->getPrice()));
    }
    if (ask) {
        point.best_ask = ask->getPrice();
        point.ask_qty = static_cast<Qty>(book.getLevelQuantity(Side::sell, ask->getPrice()));
    }
    point.resting = static_cast<std::uint32_t>(book.size());
    return point;
}

bench_checkpoint Generator::checkpoint(std::uint64_t record) const {
    return checkpointOf(*book_, record);
}

// --------------------------
// Running
// --------------------------

namespace {

constexpr std::uint64_t NS_PER_MESSAGE = 1'000;
constexpr std::uint64_t SNAPSHOT_AT = 32'400ULL * 1'000'000'000;    // 9:00
constexpr std::uint64_t OPEN_AT = 34'200ULL * 1'000'000'000;        // 9:30
constexpr std::size_t BUFFER_RECORDS = 65'536;

void writeItch(ItchWriter& itch, std::uint64_t ns, const Event& event) {
    const bench_record& record = event.record;
    bool buy = (record.flags & BENCH_FLAG_SELL) == 0;

    switch (record.op) {
        case BENCH_OP_ADD:
            itch.add(ns, record.id, buy, record.qty, record.price);
            break;
        case BENCH_OP_CANCEL:
            itch.remove(ns, record.id);
            break;
        case BENCH_OP_MODIFY:
            if (event.newID == record.id) itch.cancel(ns, record.id, event.oldQty - record.qty);
            else itch.replace(ns, record.id, event.newID, record.qty, record.price);
            break;
        default:
            // The IOC has no message of its own; its fills share one timestamp
            for (const Fill& fill : event.fills) itch.execute(ns, fill.id, fill.qty);
            break;
    }
}

std::string jsonOf(const RunOptions& options, const Preset& preset, std::uint64_t warmup, const Calibration& tables,
        const RunSummary& summary, std::int32_t market) {
    const GeneratorStats& stats = summary.stats;
    std::ostringstream text;
    text << "{\n"
            << "  \"generated\": true,\n"
            << "  \"note\": \"synthetic order flow from calibration tables, not market data\",\n"
            << "  \"preset\": \"" << preset.name << "\",\n"
            << "  \"tables\": \"" << tables.name << "\",\n"
            << "  \"seed\": " << options.seed << ",\n"
            << "  \"warmup\": " << warmup << ",\n"
            << "  \"drift_per_million\": " << options.drift << ",\n"
            << "  \"snapshot_records\": " << summary.snapshotRecords << ",\n"
            << "  \"timed_records\": " << summary.timedRecords << ",\n"
            << "  \"checkpoints\": " << summary.checkpoints << ",\n"
            << "  \"checksum\": " << summary.checksum << ",\n"
            << "  \"adds\": " << stats.adds << ",\n"
            << "  \"full_cancels\": " << stats.fullCancels << ",\n"
            << "  \"lateness_total\": " << stats.lateness << ",\n"
            << "  \"overdue_cancels\": " << stats.overdueCancels << ",\n"
            << "  \"partial_cancels\": " << stats.partialCancels << ",\n"
            << "  \"replaces\": " << stats.replaces << ",\n"
            << "  \"iocs\": " << stats.iocs << ",\n"
            << "  \"ioc_fills\": " << stats.iocFills << ",\n"
            << "  \"fallback_adds\": " << stats.fallbackAdds << ",\n"
            << "  \"max_lifetime\": " << stats.maxLifetime << ",\n"
            << "  \"min_price\": " << stats.minPrice << ",\n"
            << "  \"max_price\": " << stats.maxPrice << ",\n"
            << "  \"market_at_end\": " << market << ",\n"
            << "  \"resting_bids\": " << numbersOf(stats.restingBids) << ",\n"
            << "  \"resting_asks\": " << numbersOf(stats.restingAsks) << ",\n"
            << "  \"levels_bids\": " << numbersOf(stats.levelsBids) << ",\n"
            << "  \"levels_asks\": " << numbersOf(stats.levelsAsks) << "\n"
            << "}\n";
    return text.str();
}

}

RunSummary generate(const Calibration& tables, const RunOptions& options) {
    const Preset& preset = findPreset(options.presetName);
    std::uint64_t warmup = options.warmup.value_or(preset.warmup);
    std::uint64_t messages = options.snapshotOnly ? 0 : options.messages;

    Generator generator(tables, preset, options.seed, options.drift);
    generator.warmUp(warmup);
    std::vector<bench_record> snapshot = generator.begin();

    RunSummary summary;
    summary.snapshotRecords = snapshot.size();
    summary.timedRecords = messages;
    summary.checkpoints = messages / replay::CHECKPOINT_EVERY;

    replay::Header header = replay::makeHeader(options.snapshotOnly ? replay::background : replay::generated);
    header.books = 1;
    header.minPrice = BAND_MIN;
    header.maxPrice = BAND_MAX;
    header.snapshotRecords = snapshot.size();
    header.timedRecords = messages;
    header.checkpointCount = summary.checkpoints;
    header.seed = options.seed;
    header.sourceSize = tables.digest.size;
    std::copy(tables.digest.sha256.begin(), tables.digest.sha256.end(), header.sourceSha256);
    replay::setName(header.sourceName, sizeof header.sourceName, tables.name);
    replay::setName(header.streamName, sizeof header.streamName,
            std::string(options.snapshotOnly ? "bg-" : "gen-") + preset.name);

    std::unique_ptr<replay::ReplayWriter> writer;
    if (options.out == "-") writer = std::make_unique<replay::ReplayWriter>(stdout, header);
    else if (!options.out.empty()) writer = std::make_unique<replay::ReplayWriter>(options.out, header);

    std::unique_ptr<ItchWriter> itch;
    if (!options.itchOut.empty()) {
        itch = std::make_unique<ItchWriter>(options.itchOut);
        itch->directory(SNAPSHOT_AT);
        std::uint64_t ns = SNAPSHOT_AT;
        for (const bench_record& record : snapshot) {
            ns += NS_PER_MESSAGE;
            itch->add(ns, record.id, (record.flags & BENCH_FLAG_SELL) == 0, record.qty, record.price);
        }
    }

    if (writer) {
        for (std::size_t from {0}; from < snapshot.size(); from += BUFFER_RECORDS)
            writer->addSnapshot(snapshot.data() + from, std::min(BUFFER_RECORDS, snapshot.size() - from));
    }

    std::int32_t minPrice = INT32_MAX;
    std::int32_t maxPrice = INT32_MIN;
    for (const bench_record& record : snapshot) {
        minPrice = std::min(minPrice, record.price);
        maxPrice = std::max(maxPrice, record.price);
    }

    std::vector<bench_record> buffer;
    buffer.reserve(BUFFER_RECORDS);
    std::vector<bench_checkpoint> checkpoints;
    Event event;
    for (std::uint64_t i {0}; i < messages; ++i) {
        generator.next(event);
        summary.checksum += event.checksumTerm();
        minPrice = std::min(minPrice, event.record.price);
        maxPrice = std::max(maxPrice, event.record.price);

        if (itch) writeItch(*itch, OPEN_AT + i * NS_PER_MESSAGE, event);
        if (writer) {
            buffer.push_back(event.record);
            if (buffer.size() == BUFFER_RECORDS) {
                writer->addTimed(buffer.data(), buffer.size());
                buffer.clear();
            }
        }
        if ((i + 1) % replay::CHECKPOINT_EVERY == 0) checkpoints.push_back(generator.checkpoint(i));
    }

    summary.restingAtEnd = generator.book().size();
    summary.stats = generator.stats();
    summary.stats.minPrice = minPrice;
    summary.stats.maxPrice = maxPrice;
    summary.json = jsonOf(options, preset, warmup, tables, summary, generator.market());

    if (itch) itch->finish();
    if (writer) {
        if (!buffer.empty()) writer->addTimed(buffer.data(), buffer.size());

        bench_book_entry entry {};
        std::snprintf(entry.symbol, sizeof entry.symbol, "GEN");
        entry.source_tick = 1;
        entry.min_price = minPrice;
        entry.max_price = maxPrice;
        entry.snapshot_records = snapshot.size();
        entry.timed_records = messages;
        writer->finish({entry}, checkpoints, summary.checksum);
    }

    if (!options.out.empty() && options.out != "-") {
        std::FILE* sidecar = std::fopen((options.out + ".json").c_str(), "w");
        if (!sidecar)
            throw std::runtime_error("cannot create " + options.out + ".json");
        std::fputs(summary.json.c_str(), sidecar);
        std::fclose(sidecar);
    }
    return summary;
}

// --------------------------
// Verify
// --------------------------

namespace {

// The first thing that went wrong is the one reported
class Mismatch {
    private:
        std::string text_;

    public:
        bool any() const {return !text_.empty();}
        const std::string& text() const {return text_;}

        void note(const std::string& what, std::uint64_t index) {
            if (text_.empty()) text_ = what + " at record " + std::to_string(index);
        }
};

}

bool verifyReplay(const std::string& path, std::string& problem) {
    replay::ReplayReader reader(path);
    const replay::Header& header = reader.header();

    orderbook::BookConfig config;
    config.tickSize = 1;
    config.minPrice = std::max<Price>(1, header.minPrice);
    config.maxPrice = std::max(config.minPrice, header.maxPrice);
    orderbook::OrderBook book(config);

    Mismatch mismatch;
    OrderID nextID {1};
    std::uint64_t checksum {0};
    std::vector<bench_record> records(BUFFER_RECORDS);

    // One record: apply it and return the ID and the shares filled
    auto apply = [&](const bench_record& record, std::uint64_t index, bool timed) {
        bool sell = (record.flags & BENCH_FLAG_SELL) != 0;
        Side side = sell ? Side::sell : Side::buy;
        orderbook::OrderResult result {.orderID = 0};
        Quantity filled {0};

        switch (record.op) {
            case BENCH_OP_ADD:
            case BENCH_OP_IOC:
                result = book.addOrder(static_cast<OwnerID>(nextID),
                        record.op == BENCH_OP_ADD ? OrderType::GTC : OrderType::IOC, side, record.price, record.qty);
                if (result.orderID != record.id) mismatch.note("wrong id", index);
                break;
            case BENCH_OP_CANCEL:
                if (book.getOrder(record.id) == nullptr) mismatch.note("cancel of an unknown order", index);
                else book.cancelOrder(record.id);
                return;
            case BENCH_OP_MODIFY: {
                result = book.modifyOrder(record.id, record.price, record.qty);
                if (result.state == orderbook::OrderState::rejected) {
                    mismatch.note(result.rejectReason == orderbook::RejectReason::unknownOrder
                        ? "modify of an unknown order" : "modify rejected", index);
                    return;
                }
                OrderID expected = (record.flags & BENCH_FLAG_NEW_ID) ? nextID : record.id;
                if (result.orderID != expected) mismatch.note("wrong id", index);
                break;
            }
            default:
                mismatch.note("unknown op", index);
                return;
        }

        for (const orderbook::Trade& trade : result.trades) filled += trade.quantity;
        if (record.op == BENCH_OP_IOC && filled != record.aux) mismatch.note("wrong fill", index);
        if (record.flags & BENCH_FLAG_NEW_ID) ++nextID;
        if (timed) checksum += result.orderID + filled;
    };

    std::uint64_t index {0};
    for (std::size_t got; (got = reader.readSnapshot(records.data(), records.size())) > 0;) {
        for (std::size_t i {0}; i < got; ++i) apply(records[i], index++, false);
    }

    const std::vector<bench_checkpoint>& checkpoints = reader.checkpoints();
    std::size_t nextCheckpoint {0};
    index = 0;
    for (std::size_t got; (got = reader.readTimed(records.data(), records.size())) > 0;) {
        for (std::size_t i {0}; i < got; ++i, ++index) {
            apply(records[i], index, true);

            if (nextCheckpoint < checkpoints.size() && checkpoints[nextCheckpoint].record == index) {
                bench_checkpoint now = checkpointOf(book, index);
                const bench_checkpoint& expected = checkpoints[nextCheckpoint++];
                if (now.best_bid != expected.best_bid || now.best_ask != expected.best_ask
                        || now.bid_qty != expected.bid_qty || now.ask_qty != expected.ask_qty
                        || now.resting != expected.resting)
                    mismatch.note("wrong checkpoint", index);
            }
            if (mismatch.any()) break;
        }
        if (mismatch.any()) break;
    }

    if (!mismatch.any() && nextCheckpoint != checkpoints.size()) mismatch.note("missing checkpoints", index);
    if (!mismatch.any() && checksum != reader.expectedChecksum()) mismatch.note("wrong checksum", index);

    problem = mismatch.text();
    return !mismatch.any();
}
