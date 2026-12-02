#include "scenarios.hpp"

#include "adapter.hpp"
#include "book_model.hpp"
#include "level_picker.hpp"
#include "platform.hpp"
#include "rng.hpp"

#ifdef ORDERBOOK_BENCH_COUNTERS
#include "orderbook/detail/bench_counters.hpp"
#endif

#include <algorithm>
#include <cstddef>
#include <cstdio>
#include <memory>
#include <set>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace bench::scenarios {

namespace {

// The band every scenario book uses: 800,001 prices, which also fits v2.2.x
constexpr std::int32_t BAND_MIN  = 600'000;
constexpr std::int32_t BAND_MAX  = 1'400'000;
constexpr std::int32_t MID_PRICE = 1'000'000;

constexpr std::uint32_t OWNER_BASE = 0x80000000;
constexpr std::uint32_t ORDER_QTY  = 100;
constexpr std::size_t BATCH_OPS    = 256;
constexpr std::size_t CREATE_OPS   = 16;

// Asks shifted this far sit outside the window, in the engine's map
constexpr std::int32_t MAP_SHIFT = 131'072;

constexpr std::int32_t NEAR_TICKS = 64;
constexpr std::int32_t FAR_TICKS  = 1'024;
constexpr std::int32_t FAR_BASE   = MID_PRICE + 100'000;

constexpr std::size_t DEAD_ORDERS = 65'536;

// Check mode compares the top levels of each side, and runs this many batches per requested sample
constexpr std::size_t CHECK_LEVELS  = 64;
constexpr std::size_t CHECK_BATCHES = 20;

const char* const DEFAULT_TAG = "typical";

// R is pinned here: the batches in one sample, tuned once on main (M-series, a synthetic background of 2,000 sparse
// levels a side) so that a sample takes about 20 ms. The two fok_fail values are estimates, not tuned yet.
const std::vector<Variant> VARIANTS = {
    {"add_join",              Family::addJoin,             0,      5'300},
    {"add_new_level",         Family::addNewLevel,         0,      4'700},
    {"cancel_head",           Family::cancelHead,          0,      2'000},
    {"cancel_middle",         Family::cancelMiddle,        0,      2'300},
    {"cancel_tail",           Family::cancelTail,          0,      2'100},
    {"cancel_only",           Family::cancelOnly,          0,      2'200},
    {"cancel_miss",           Family::cancelMiss,          0,      34'000},
    {"modify_down",           Family::modifyDown,          0,      1'400},
    {"modify_price_existing", Family::modifyPriceExisting, 0,      1'100},
    {"modify_price_new",      Family::modifyPriceNew,      0,      1'200},
    {"ioc_best",              Family::iocBest,             0,      1'500},
    {"sweep_window_1",        Family::sweepWindow,         1,      175'000},
    {"sweep_window_2",        Family::sweepWindow,         2,      88'000},
    {"sweep_window_4",        Family::sweepWindow,         4,      44'000},
    {"sweep_window_16",       Family::sweepWindow,         16,     13'000},
    {"sweep_window_64",       Family::sweepWindow,         64,     3'500},
    {"sweep_map_1",           Family::sweepMap,            1,      114'000},
    {"sweep_map_2",           Family::sweepMap,            2,      62'000},
    {"sweep_map_4",           Family::sweepMap,            4,      31'000},
    {"sweep_map_16",          Family::sweepMap,            16,     8'000},
    {"sweep_map_64",          Family::sweepMap,            64,     1'900},
    {"fok_fail_1",            Family::fokFail,             1,      2'000},
    {"fok_fail_16",           Family::fokFail,             16,     250},
    {"depth_1",               Family::depth,               1,      1'600},
    {"depth_10",              Family::depth,               10,     340},
    {"depth_100",             Family::depth,               100,    65},
    {"far_add_map_0",         Family::farAdd,              0,      760},
    {"far_add_map_1k",        Family::farAdd,              1'000,  660},
    {"far_add_map_10k",       Family::farAdd,              10'000, 320},
    {"window_move_56",        Family::windowMove,          56,     3'600},
    {"window_move_1k",        Family::windowMove,          1'000,  450},
    {"window_move_32k",       Family::windowMove,          32'000, 6},
    {"create_16k",            Family::create,              16'384, 350},
    {"create_32k",            Family::create,              32'768, 170},
    {"create_64k",            Family::create,              65'536, 60}
};

// --------------------------
// Operations
// --------------------------

enum class Kind {add, cancel, modify, ioc, fok, depth};

struct Op {
    std::uint64_t id;
    std::int32_t price;
    std::uint32_t qty; // for a depth, the number of levels
    std::uint32_t owner;
    bool sell;
};

struct Result {
    std::uint64_t id {0};
    std::uint64_t filled {0}; // for a depth, the quantity in the levels
    bool ok {true};
};

// Every adapter has a FOK call now; a library built without one skips the fok_fail variants
template<class B>
concept CanFok = requires(B& book) {
    book.addFok(std::uint32_t {}, true, std::int32_t {}, std::uint32_t {});
};

template<class B>
concept CanDepth = requires(B& book) {
    book.depth(true, std::size_t {});
};

// Every hot loop is a noinline timed* function. The engine is in other translation units, and the sums
// that come out keep the results alive.

[[gnu::noinline]] std::uint64_t timedAdds(Book& book, const Op* ops, Result* out, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        AddResult result = book.add(ops[i].owner, false, ops[i].sell, ops[i].price, ops[i].qty);
        out[i] = {result.id, result.filled, true};
        sum += result.id + result.filled;
    }
    return sum;
}

[[gnu::noinline]] std::uint64_t timedIocs(Book& book, const Op* ops, Result* out, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        AddResult result = book.add(ops[i].owner, true, ops[i].sell, ops[i].price, ops[i].qty);
        out[i] = {result.id, result.filled, true};
        sum += result.id + result.filled;
    }
    return sum;
}

[[gnu::noinline]] std::uint64_t timedCancels(Book& book, const Op* ops, Result*, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        book.cancel(ops[i].id);
        sum += ops[i].id;
    }
    return sum;
}

[[gnu::noinline]] std::uint64_t timedModifies(Book& book, const Op* ops, Result* out, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        AddResult result;
        bool ok = book.modify(ops[i].id, ops[i].price, ops[i].qty, result);
        out[i] = {result.id, result.filled, ok};
        sum += result.id + result.filled;
    }
    return sum;
}

template<class B>
[[gnu::noinline]] std::uint64_t timedFoks(B& book, const Op* ops, Result* out, std::size_t n) {
    std::uint64_t sum {0};
    if constexpr (CanFok<B>) {
        for (std::size_t i {0}; i < n; ++i) {
            AddResult result = book.addFok(ops[i].owner, ops[i].sell, ops[i].price, ops[i].qty);
            out[i] = {result.id, result.filled, true};
            sum += result.id + result.filled;
        }
    } else {
        (void)book; (void)ops; (void)out; (void)n;
    }
    return sum;
}

template<class B>
[[gnu::noinline]] std::uint64_t timedDepths(B& book, const Op* ops, Result* out, std::size_t n) {
    std::uint64_t sum {0};
    if constexpr (CanDepth<B>) {
        for (std::size_t i {0}; i < n; ++i) {
            std::uint64_t qty {0};
            auto levels = book.depth(ops[i].sell, ops[i].qty);
            for (const auto& level : levels) qty += level.qty;

            out[i] = {levels.size(), qty, true};
            sum += levels.size() + qty;
        }
    } else {
        (void)book; (void)ops; (void)out; (void)n;
    }
    return sum;
}

[[gnu::noinline]] std::uint64_t timedCreate(std::unique_ptr<Book>* slots, const bench_book_config& config, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        slots[i] = std::make_unique<Book>(config);
        sum += slots[i]->size() + 1;
    }
    return sum;
}

[[gnu::noinline]] std::uint64_t timedDestroy(std::unique_ptr<Book>* slots, std::size_t n) {
    std::uint64_t sum {0};
    for (std::size_t i {0}; i < n; ++i) {
        slots[i].reset();
        sum += i + 1;
    }
    return sum;
}

// --------------------------
// Timing
// --------------------------

struct LabelCounts {
    std::uint64_t windowMoves {0};
    std::uint64_t levelsMoved {0};
    std::uint64_t mapLevels {0};
};

LabelCounts readLabels() {
#ifdef ORDERBOOK_BENCH_COUNTERS
    const auto& counters = orderbook::detail::benchCounters;
    return {counters.windowMoves, counters.levelsMoved, counters.mapLevels};
#else
    return {};
#endif
}

constexpr bool HAS_LABELS =
#ifdef ORDERBOOK_BENCH_COUNTERS
    true;
#else
    false;
#endif

// What a half (do or undo) cost, added up over the batches of a sample
struct Timing {
    std::uint64_t ticks {0}, cycles {0}, instructions {0}, newCalls {0}, newBytes {0}, ops {0};
    LabelCounts labels;

    void add(const Timing& other) {
        ticks += other.ticks;
        cycles += other.cycles;
        instructions += other.instructions;
        newCalls += other.newCalls;
        newBytes += other.newBytes;
        ops += other.ops;
        labels.windowMoves += other.labels.windowMoves;
        labels.levelsMoved += other.labels.levelsMoved;
        labels.mapLevels += other.labels.mapLevels;
    }
};

// The timer is read only around a half of a batch, with the thread counters outside it
class Meter {
private:
    const bench_host& host_;
    platform::SelfCounts counts0_;
    std::uint64_t ticks0_ {0}, calls0_ {0}, bytes0_ {0};
    LabelCounts labels0_;

    std::uint64_t calls() const {return host_.new_calls == nullptr ? 0 : *host_.new_calls;}
    std::uint64_t bytes() const {return host_.new_bytes == nullptr ? 0 : *host_.new_bytes;}

public:
    explicit Meter(const bench_host& host) : host_ {host} {}

    void begin() {
        calls0_ = calls();
        bytes0_ = bytes();
        labels0_ = readLabels();
        counts0_ = platform::selfCounts();
        ticks0_ = platform::ticks();
    }

    void end(Timing& into, std::uint64_t ops) {
        std::uint64_t ticks1 = platform::ticks();
        platform::SelfCounts counts1 = platform::selfCounts();
        LabelCounts labels1 = readLabels();

        into.ticks += ticks1 - ticks0_;
        into.cycles += counts1.cycles - counts0_.cycles;
        into.instructions += counts1.instructions - counts0_.instructions;
        into.newCalls += calls() - calls0_;
        into.newBytes += bytes() - bytes0_;
        into.ops += ops;
        into.labels.windowMoves += labels1.windowMoves - labels0_.windowMoves;
        into.labels.levelsMoved += labels1.levelsMoved - labels0_.levelsMoved;
        into.labels.mapLevels += labels1.mapLevels - labels0_.mapLevels;
    }
};

// --------------------------
// Background
// --------------------------

// The adds of the first book of the snapshot, read once
struct Background {
    std::vector<bench_record> adds;
    bool unsupported {false};

    void load(const bench_host& host) {
        if (host.next_snapshot == nullptr) return;

        const bench_record* records {nullptr};
        while (std::size_t count = host.next_snapshot(host.ctx, &records)) {
            for (std::size_t i {0}; i < count; ++i) {
                if (records[i].book != 0) continue;
                if (records[i].op == BENCH_OP_ADD) adds.push_back(records[i]);
                else unsupported = true;
            }
        }
    }
};

// --------------------------
// One scenario variant
// --------------------------

enum class UndoMode {none, fixed, cancelResults, modifyBack};

struct Totals {
    std::uint64_t ops {0};
    std::uint64_t checksum {0};
    std::uint64_t mismatches {0};
    std::uint64_t firstMismatch {0};
    std::string failure;
};

class Scenario {
private:
    const Variant& variant_;
    const bench_job& job_;
    const bench_host& host_;
    const Background& background_;
    std::string name_;
    std::uint32_t batches_;

    bench_book_config config_ {1, BAND_MIN, BAND_MAX, 0};
    std::unique_ptr<Book> book_;
    BookModel model_;
    BookModel::Signature found_;
    Rng rng_;
    Meter meter_;

    std::uint32_t owner_ {OWNER_BASE};
    std::uint64_t batchIndex_ {0};
    bool checking_ {false};
    Totals totals_;

    // The batch in flight
    Kind doKind_ {Kind::add}, undoKind_ {Kind::cancel};
    UndoMode undoMode_ {UndoMode::none};
    std::vector<Op> doOps_, undoOps_, backOps_;
    std::vector<Result> doRes_, undoRes_;

    // State of single families
    LevelPicker levelPicker_;
    std::vector<std::uint64_t> deadIDs_;
    std::vector<std::uint32_t> slots_;
    std::vector<std::unique_ptr<Book>> created_;
    std::int32_t jump_ {0};

    // Totals of the current sample
    Timing doTime_, undoTime_;

    Family family() const {return variant_.family;}
    std::uint32_t param() const {return variant_.param;}

    bool ownsBook() const {return family() == Family::windowMove || family() == Family::create;}

    bool hasUndo() const {
        return family() != Family::cancelMiss && family() != Family::fokFail && family() != Family::depth;
    }

    std::uint32_t windowSize() const {return job_.window == 0 ? DEFAULT_WINDOW : job_.window;}

    Op addOp(bool sell, std::int32_t price, std::uint32_t qty) {return {0, price, qty, owner_++, sell};}
    static Op cancelOp(std::uint64_t id) {return {id, 0, 0, 0, false};}
    static Op modifyOp(std::uint64_t id, std::int32_t price, std::uint32_t qty) {return {id, price, qty, 0, false};}

    void fail(const std::string& why) {
        if (totals_.failure.empty()) {
            totals_.failure = name_ + ": " + why;
            totals_.firstMismatch = batchIndex_;
        }
        ++totals_.mismatches;
    }

    // --------------------------
    // Setup
    // --------------------------

    // Runs untimed, like everything that touches the model
    Result addNow(bool sell, std::int32_t price, std::uint32_t qty) {
        Op op = addOp(sell, price, qty);
        Result result;
        timedAdds(*book_, &op, &result, 1);
        model_.add(sell, price, qty, result.id);
        return result;
    }

    bool loadBackground(std::string& reason) {
        bool shift = family() == Family::sweepMap;

        for (const bench_record& record : background_.adds) {
            bool sell = (record.flags & BENCH_FLAG_SELL) != 0;
            std::int64_t price = std::int64_t {record.price} + (shift && sell ? MAP_SHIFT : 0);
            if (price < BAND_MIN || price > BAND_MAX) {
                reason = "the background has a price outside the scenario band";
                return false;
            }

            Op op {0, static_cast<std::int32_t>(price), record.qty, static_cast<std::uint32_t>(record.id), sell};
            Result result;
            timedAdds(*book_, &op, &result, 1);
            if (result.filled != 0) {
                reason = "the background crosses itself";
                return false;
            }
            model_.add(sell, op.price, op.qty, result.id);
        }

        if (model_.levelCount(false) == 0 || model_.levelCount(true) == 0) {
            reason = "the background needs orders on both sides";
            return false;
        }
        return true;
    }

    // 65,536 orders across the band, all cancelled: the book is as before but the table has dead IDs
    bool makeDeadIDs(std::string& reason) {
        std::int32_t bidTop = model_.bestBid() - 1;
        std::int32_t askBottom = model_.bestAsk() + 1;
        if (bidTop < BAND_MIN || askBottom > BAND_MAX) {
            reason = "no room in the band for the dead orders";
            return false;
        }

        std::vector<Op> ops;
        for (std::size_t i {0}; i < DEAD_ORDERS; ++i) {
            bool sell = (i & 1) != 0;
            std::int32_t price = sell
                    ? askBottom + static_cast<std::int32_t>(rng_.below(static_cast<std::uint64_t>(BAND_MAX - askBottom) + 1))
                    : BAND_MIN + static_cast<std::int32_t>(rng_.below(static_cast<std::uint64_t>(bidTop - BAND_MIN) + 1));
            ops.push_back(addOp(sell, price, 1));
        }

        std::vector<Result> results(ops.size());
        timedAdds(*book_, ops.data(), results.data(), ops.size());

        std::vector<Op> cancels;
        for (const Result& result : results) {
            cancels.push_back(cancelOp(result.id));
            deadIDs_.push_back(result.id);
        }
        timedCancels(*book_, cancels.data(), nullptr, cancels.size());
        return true;
    }

    bool needsLevels(std::size_t count, bool bothSides, std::string& reason) const {
        bool enough = model_.levelCount(true) >= count && (!bothSides || model_.levelCount(false) >= count);
        if (!enough) reason = "the background has fewer than " + std::to_string(count) + " levels on a side";
        return enough;
    }

    // --------------------------
    // Planning the do half
    // --------------------------

    // Existing levels within ticks of the best of a side
    std::vector<std::int32_t> levelsNearBest(bool sell, std::int32_t ticks) const {
        std::vector<std::int32_t> prices;
        std::int32_t best = sell ? model_.bestAsk() : model_.bestBid();

        model_.forEachLevel(sell, [&](std::int32_t price, const BookModel::Level&) {
            if (std::abs(price - best) > ticks) return false;
            prices.push_back(price);
            return true;
        });
        return prices;
    }

    // Empty prices beyond the best of a side, nearest first, up to ticks away
    std::vector<std::int32_t> emptyNearBest(bool sell, std::int32_t ticks) const {
        std::vector<std::int32_t> prices;
        std::int32_t best = sell ? model_.bestAsk() : model_.bestBid();

        for (std::int32_t distance {1}; distance <= ticks; ++distance) {
            std::int32_t price = sell ? best + distance : best - distance;
            if (price < BAND_MIN || price > BAND_MAX) break;
            if (model_.level(sell, price) == nullptr) prices.push_back(price);
        }
        return prices;
    }

    void planAddJoin() {
        std::vector<std::int32_t> prices[2] = {levelsNearBest(false, NEAR_TICKS), levelsNearBest(true, NEAR_TICKS)};
        if (prices[0].empty() || prices[1].empty()) return;

        for (std::size_t i {0}; i < BATCH_OPS; ++i) {
            bool sell = (i & 1) != 0;
            const auto& candidates = prices[sell ? 1 : 0];
            doOps_.push_back(addOp(sell, candidates[rng_.below(candidates.size())], ORDER_QTY));
        }
        undoMode_ = UndoMode::cancelResults;
    }

    void planAddNewLevel() {
        for (std::size_t half {0}; half < 2; ++half) {
            bool sell = half == 1;

            std::vector<std::int32_t> candidates = emptyNearBest(sell, FAR_TICKS);
            std::size_t near = static_cast<std::size_t>(std::count_if(candidates.begin(), candidates.end(),
                    [&](std::int32_t price) {
                        return std::abs(price - (sell ? model_.bestAsk() : model_.bestBid())) <= NEAR_TICKS;
                    }));

            // The nearest empty prices, and further out only when there are not enough of them
            std::size_t want = BATCH_OPS / 2;
            std::size_t pool = std::min(candidates.size(), std::max(near, want));
            for (std::size_t i {0}; i < std::min(pool, want); ++i) {
                std::size_t pick = i + rng_.below(pool - i);
                std::swap(candidates[i], candidates[pick]);
                doOps_.push_back(addOp(sell, candidates[i], ORDER_QTY));
            }
        }

        // Bids first, then asks: the sides do not need to alternate for new levels
        undoMode_ = UndoMode::cancelResults;
    }

    // Every cancel batch leaves its levels as it found them, so the list of levels is made once
    std::vector<std::pair<bool, std::int32_t>> pickLevels(std::size_t want, std::size_t minSize, std::size_t maxSize) {
        if (!levelPicker_.matches(model_, minSize, maxSize)) levelPicker_.build(model_, minSize, maxSize);
        return levelPicker_.pick(want, rng_);
    }

    // Cancels the order at a position of its level; the undo adds it back at the tail
    void planCancel(int position) {
        std::size_t minSize = position == -1 ? 1 : 3;
        std::size_t maxSize = position == -1 ? 1 : SIZE_MAX;

        for (const auto& [sell, price] : pickLevels(BATCH_OPS, minSize, maxSize)) {
            const BookModel::Level* found = model_.level(sell, price);
            if (found == nullptr) {
                fail("a level picked for a cancel is gone");
                continue;
            }
            const BookModel::Level& level = *found;
            if (level.size() < minSize || level.size() > maxSize) {
                fail("a level picked for a cancel has the wrong size");
                continue;
            }
            std::size_t index = position == 0 ? 0 : position == 1 ? level.size() / 2 : level.size() - 1;

            doOps_.push_back(cancelOp(level[index].id));
            undoOps_.push_back(addOp(sell, price, level[index].qty));
        }

        doKind_ = Kind::cancel;
        undoKind_ = Kind::add;
        std::reverse(undoOps_.begin(), undoOps_.end());
        undoMode_ = UndoMode::fixed;
    }

    // Distinct resting orders for which test says yes
    template<class Test>
    std::vector<std::pair<std::uint64_t, BookModel::Placed>> pickOrders(std::size_t want, Test test) {
        std::vector<std::pair<std::uint64_t, BookModel::Placed>> picked;
        std::unordered_set<std::uint64_t> seen;

        for (std::size_t tries {0}; picked.size() < want && tries < want * 64; ++tries) {
            std::uint64_t id = model_.randomID(rng_.next());
            BookModel::Placed placed;
            model_.find(id, placed);
            if (!test(placed) || !seen.insert(id).second) continue;
            picked.emplace_back(id, placed);
        }
        return picked;
    }

    void planModifyDown() {
        for (const auto& [id, placed] : pickOrders(BATCH_OPS, [](const BookModel::Placed& p) {return p.qty >= 2;})) {
            doOps_.push_back(modifyOp(id, placed.price, placed.qty - 1));
            undoOps_.push_back(modifyOp(id, placed.price, placed.qty));
        }

        doKind_ = undoKind_ = Kind::modify;
        std::reverse(undoOps_.begin(), undoOps_.end());
        undoMode_ = UndoMode::fixed;
    }

    // A price on the same side at an existing level, then back where it was
    void planModifyPriceExisting() {
        for (const auto& [id, placed] : pickOrders(BATCH_OPS, [](const BookModel::Placed&) {return true;})) {
            std::int32_t target = placed.price;
            for (int tries {0}; tries < 64 && target == placed.price; ++tries) {
                BookModel::Placed other;
                model_.find(model_.randomID(rng_.next()), other);
                if (other.sell == placed.sell) target = other.price;
            }
            if (target == placed.price) continue;

            doOps_.push_back(modifyOp(id, target, placed.qty));
            backOps_.push_back(modifyOp(0, placed.price, placed.qty));
        }
        finishModifyPrice();
    }

    // A price on the same side at an empty level behind the best, so it never crosses
    void planModifyPriceNew() {
        std::set<std::pair<bool, std::int32_t>> used;

        for (const auto& [id, placed] : pickOrders(BATCH_OPS, [](const BookModel::Placed&) {return true;})) {
            std::int32_t best = placed.sell ? model_.bestAsk() : model_.bestBid();
            std::int32_t target = 0;

            for (int tries {0}; tries < 32 && target == 0; ++tries) {
                std::int32_t distance = 1 + static_cast<std::int32_t>(rng_.below(FAR_TICKS));
                std::int32_t price = placed.sell ? best + distance : best - distance;
                if (price < BAND_MIN || price > BAND_MAX || model_.level(placed.sell, price) != nullptr) continue;
                if (used.insert({placed.sell, price}).second) target = price;
            }
            if (target == 0) continue;

            doOps_.push_back(modifyOp(id, target, placed.qty));
            backOps_.push_back(modifyOp(0, placed.price, placed.qty));
        }
        finishModifyPrice();
    }

    void finishModifyPrice() {
        doKind_ = undoKind_ = Kind::modify;
        std::reverse(backOps_.begin(), backOps_.end());
        undoMode_ = UndoMode::modifyBack;
    }

    // The orders at the front of a side, in FIFO order, as {price, qty}
    std::vector<std::pair<std::int32_t, std::uint32_t>> frontOrders(bool sell, std::size_t count) const {
        std::vector<std::pair<std::int32_t, std::uint32_t>> orders;

        model_.forEachLevel(sell, [&](std::int32_t price, const BookModel::Level& level) {
            for (const BookModel::Entry& entry : level) {
                if (orders.size() == count) return false;
                orders.emplace_back(price, entry.qty);
            }
            return orders.size() < count;
        });
        return orders;
    }

    // IOCs that each take the order at the head of the best level, then the same orders added back
    void planIocBest() {
        std::vector<std::pair<std::int32_t, std::uint32_t>> front[2] = {
            frontOrders(false, BATCH_OPS / 2), frontOrders(true, BATCH_OPS / 2)
        };

        std::size_t next[2] = {0, 0};
        for (std::size_t i {0}; i < BATCH_OPS; ++i) {
            bool hitSell = (i & 1) == 0;
            std::size_t side = hitSell ? 1 : 0;
            if (next[side] == front[side].size()) break;

            auto [price, qty] = front[side][next[side]++];
            doOps_.push_back(addOp(!hitSell, price, qty));
            undoOps_.push_back(addOp(hitSell, price, qty));
        }

        doKind_ = Kind::ioc;
        undoKind_ = Kind::add;
        undoMode_ = UndoMode::fixed;
    }

    // One IOC that takes exactly k full levels, then the orders of those levels back in FIFO order
    void planSweep() {
        bool hitSell = family() == Family::sweepMap || (batchIndex_ & 1) == 0;
        std::vector<BookModel::LevelRef> levels = model_.top(hitSell, param());
        if (levels.size() < param()) return;

        std::uint64_t qty {0};
        for (const BookModel::LevelRef& level : levels) qty += level.qty;
        if (qty > UINT32_MAX) return;

        doOps_.push_back(addOp(!hitSell, levels.back().price, static_cast<std::uint32_t>(qty)));
        for (const BookModel::LevelRef& level : levels)
            for (const BookModel::Entry& entry : *level.orders)
                undoOps_.push_back(addOp(hitSell, level.price, entry.qty));

        doKind_ = Kind::ioc;
        undoKind_ = Kind::add;
        undoMode_ = UndoMode::fixed;
    }

    // A FOK for one more than the top k levels hold, limited to the k-th level: it fails and changes nothing
    void planFokFail() {
        Op ops[2];
        for (std::size_t side {0}; side < 2; ++side) {
            bool hitSell = side == 1;
            std::vector<BookModel::LevelRef> levels = model_.top(hitSell, param());
            if (levels.size() < param()) return;

            std::uint64_t qty {1};
            for (const BookModel::LevelRef& level : levels) qty += level.qty;
            if (qty > UINT32_MAX) return;

            ops[side] = addOp(!hitSell, levels.back().price, static_cast<std::uint32_t>(qty));
        }

        for (std::size_t i {0}; i < BATCH_OPS; ++i) {
            doOps_.push_back(ops[i & 1]);
            doOps_.back().owner = owner_++;
        }
        doKind_ = Kind::fok;
    }

    void planDepth() {
        for (std::size_t i {0}; i < BATCH_OPS; ++i)
            doOps_.push_back({0, 0, param(), 0, (i & 1) != 0});
        doKind_ = Kind::depth;
    }

    void planFarAdd() {
        std::size_t total = std::max<std::size_t>(param(), BATCH_OPS);
        if (slots_.empty()) {
            slots_.resize(total);
            for (std::size_t i {0}; i < total; ++i) slots_[i] = static_cast<std::uint32_t>(i);
        }

        for (std::size_t i {0}; i < BATCH_OPS; ++i) {
            std::swap(slots_[i], slots_[i + rng_.below(total - i)]);
            doOps_.push_back(addOp(true, FAR_BASE + 3 * static_cast<std::int32_t>(slots_[i]) + 1, ORDER_QTY));
        }
        undoMode_ = UndoMode::cancelResults;
    }

    void planCancelMiss() {
        for (std::size_t i {0}; i < BATCH_OPS; ++i)
            doOps_.push_back(cancelOp(deadIDs_[rng_.below(deadIDs_.size())]));
        doKind_ = Kind::cancel;
    }

    void planDo() {
        doOps_.clear();
        undoOps_.clear();
        backOps_.clear();
        doKind_ = Kind::add;
        undoKind_ = Kind::cancel;
        undoMode_ = UndoMode::none;

        switch (family()) {
            case Family::addJoin: planAddJoin(); break;
            case Family::addNewLevel: planAddNewLevel(); break;
            case Family::cancelHead: planCancel(0); break;
            case Family::cancelMiddle: planCancel(1); break;
            case Family::cancelTail: planCancel(2); break;
            case Family::cancelOnly: planCancel(-1); break;
            case Family::cancelMiss: planCancelMiss(); break;
            case Family::modifyDown: planModifyDown(); break;
            case Family::modifyPriceExisting: planModifyPriceExisting(); break;
            case Family::modifyPriceNew: planModifyPriceNew(); break;
            case Family::iocBest: planIocBest(); break;
            case Family::sweepWindow:
            case Family::sweepMap: planSweep(); break;
            case Family::fokFail: planFokFail(); break;
            case Family::depth: planDepth(); break;
            case Family::farAdd: planFarAdd(); break;
            case Family::windowMove:
            case Family::create: break;
        }

        doRes_.assign(doOps_.size(), {});
    }

    // Needs the results of the do half
    void planUndo() {
        if (undoMode_ == UndoMode::cancelResults) {
            undoOps_.clear();
            for (auto it = doRes_.rbegin(); it != doRes_.rend(); ++it) undoOps_.push_back(cancelOp(it->id));
        } else if (undoMode_ == UndoMode::modifyBack) {
            undoOps_ = backOps_;
            for (std::size_t i {0}; i < undoOps_.size(); ++i)
                undoOps_[i].id = doRes_[doRes_.size() - 1 - i].id;
        }

        undoRes_.assign(undoOps_.size(), {});
    }

    // --------------------------
    // Running a batch
    // --------------------------

    std::uint64_t run(Kind kind, const std::vector<Op>& ops, std::vector<Result>& results) {
        const Op* in = ops.data();
        Result* out = results.data();

        switch (kind) {
            case Kind::add: return timedAdds(*book_, in, out, ops.size());
            case Kind::cancel: return timedCancels(*book_, in, out, ops.size());
            case Kind::modify: return timedModifies(*book_, in, out, ops.size());
            case Kind::ioc: return timedIocs(*book_, in, out, ops.size());
            case Kind::fok: return timedFoks(*book_, in, out, ops.size());
            case Kind::depth: return timedDepths(*book_, in, out, ops.size());
        }
        return 0;
    }

    // Brings the model to where the book is now, and in check mode compares what the book answered
    void apply(Kind kind, const std::vector<Op>& ops, const std::vector<Result>& results) {
        for (std::size_t i {0}; i < ops.size(); ++i) {
            const Op& op = ops[i];
            const Result& result = results[i];

            switch (kind) {
                case Kind::add:
                    if (checking_ && result.filled != 0) fail("an add traded");
                    model_.add(op.sell, op.price, op.qty, result.id);
                    break;
                case Kind::cancel:
                    model_.cancel(op.id);
                    break;
                case Kind::modify:
                    if (!result.ok) {
                        if (checking_) fail("a modify did not find its order");
                        break;
                    }
                    model_.modify(op.id, op.price, op.qty, result.id);
                    break;
                case Kind::ioc: {
                    std::uint64_t expected = model_.match(op.sell, op.price, op.qty);
                    if (checking_ && result.filled != expected) fail("an IOC filled a different quantity");
                    break;
                }
                case Kind::fok:
                    if (checking_ && result.filled != 0) fail("a FOK that should fail traded");
                    break;
                case Kind::depth:
                    if (checking_) checkDepth(op, result);
                    break;
            }
        }
    }

    void checkDepth(const Op& op, const Result& result) {
        std::vector<BookModel::LevelRef> levels = model_.top(op.sell, op.qty);
        std::uint64_t qty {0};
        for (const BookModel::LevelRef& level : levels) qty += level.qty;

        if (result.id != levels.size() || result.filled != qty) fail("a depth differs from the model");
    }

    void checksum(std::uint64_t value) {totals_.checksum += value;}

    void runBatch() {
        if (family() == Family::windowMove) return moveBatch();
        if (family() == Family::create) return createBatch();

        planDo();
        meter_.begin();
        std::uint64_t sum = run(doKind_, doOps_, doRes_);
        meter_.end(doTime_, doOps_.size());
        checksum(sum);
        apply(doKind_, doOps_, doRes_);

        if (hasUndo()) {
            planUndo();
            meter_.begin();
            sum = run(undoKind_, undoOps_, undoRes_);
            meter_.end(undoTime_, undoOps_.size());
            checksum(sum);
            apply(undoKind_, undoOps_, undoRes_);
        }

        ++batchIndex_;
        if (checking_) verify();
    }

    // Two moves of the window and the cancels that take the orders out again. The adds are the do half and
    // the cancels the undo half, so each of the four calls is timed on its own.
    void moveBatch() {
        Op adds[2] = {addOp(false, MID_PRICE + jump_, ORDER_QTY), addOp(false, MID_PRICE + 1, ORDER_QTY)};

        for (const Op& add : adds) {
            Result added;
            meter_.begin();
            checksum(timedAdds(*book_, &add, &added, 1));
            meter_.end(doTime_, 1);
            if (checking_ && added.filled != 0) fail("an add traded");

            Op cancel = cancelOp(added.id);
            meter_.begin();
            checksum(timedCancels(*book_, &cancel, nullptr, 1));
            meter_.end(undoTime_, 1);
        }

        ++batchIndex_;
        if (checking_) verify();
    }

    void createBatch() {
        created_.resize(CREATE_OPS);

        meter_.begin();
        std::uint64_t sum = timedCreate(created_.data(), config_, CREATE_OPS);
        meter_.end(doTime_, CREATE_OPS);
        checksum(sum);

        if (checking_)
            for (const auto& created : created_)
                if (created->size() != 0) fail("a new book is not empty");

        meter_.begin();
        sum = timedDestroy(created_.data(), CREATE_OPS);
        meter_.end(undoTime_, CREATE_OPS);
        checksum(sum);

        ++batchIndex_;
    }

    // The book against the model, and both against how they were found
    void verify() {
        BookModel::Signature now = model_.signature(CHECK_LEVELS);

        if (book_->size() != now.size) fail("the size of the book differs from the model");
        if (book_->bestBid() != now.bestBid) fail("the best bid differs from the model");
        if (book_->bestAsk() != now.bestAsk) fail("the best ask differs from the model");

        for (const auto& [price, qty] : now.bids)
            if (book_->levelQty(false, price) != qty) fail("a bid level differs from the model");
        for (const auto& [price, qty] : now.asks)
            if (book_->levelQty(true, price) != qty) fail("an ask level differs from the model");

        if (!(now == found_)) fail("the book was not left as found");
    }

    // --------------------------
    // Reporting
    // --------------------------

    void say(const std::string& text) const {
        if (host_.message != nullptr) host_.message(host_.ctx, text.c_str());
    }

    void sayLabels(const char* phase, const Timing& timing) const {
        char text[200];
        std::snprintf(text, sizeof text, "labels %s %s batch=%llu windowMoves=%llu levelsMoved=%llu mapLevels=%llu",
                name_.c_str(), phase, static_cast<unsigned long long>(batchIndex_),
                static_cast<unsigned long long>(timing.labels.windowMoves),
                static_cast<unsigned long long>(timing.labels.levelsMoved),
                static_cast<unsigned long long>(timing.labels.mapLevels));
        say(text);
    }

    void emit(std::uint32_t phase, std::uint64_t index, std::uint64_t firstOp, const Timing& timing,
              const platform::Counters& process, std::uint64_t share, std::uint64_t whole,
              std::uint32_t cpu0, std::uint32_t cpu1) const {
        if (host_.sample == nullptr) return;

        // The process counters cover both halves, so each half gets its share by ticks
        auto part = [&](std::uint64_t value) {
            return whole == 0 ? value : static_cast<std::uint64_t>(static_cast<double>(value) * static_cast<double>(share) / static_cast<double>(whole));
        };

        bench_sample row {};
        row.variant = name_.c_str();
        row.phase = phase;
        row.index = index;
        row.first_op = firstOp;
        row.ops = timing.ops;
        row.ticks = timing.ticks;
        row.cycles = timing.cycles;
        row.pcycles = part(process.pcycles);
        row.instructions = timing.instructions;
        row.cpu_ns = part(process.cpuNs);
        row.new_calls = timing.newCalls;
        row.new_bytes = timing.newBytes;
        row.cpu0 = cpu0;
        row.cpu1 = cpu1;
        host_.sample(host_.ctx, &row);
    }

    // One sample: batches_ batches, then the rows of both halves
    void sample(std::uint64_t index, bool report, std::uint64_t& firstDo, std::uint64_t& firstUndo) {
        doTime_ = {};
        undoTime_ = {};

        platform::Counters before = platform::processCounters();
        std::uint32_t cpu0 = platform::cpuNumber();
        for (std::uint32_t i {0}; i < batches_; ++i) runBatch();
        std::uint32_t cpu1 = platform::cpuNumber();
        platform::Counters after = platform::processCounters();

        totals_.ops += doTime_.ops + undoTime_.ops;
        if (!report) return;

        platform::Counters process;
        process.pcycles = after.pcycles - before.pcycles;
        process.cpuNs = after.cpuNs - before.cpuNs;

        std::uint64_t whole = doTime_.ticks + undoTime_.ticks;
        emit(1, index, firstDo, doTime_, process, doTime_.ticks, whole, cpu0, cpu1);
        if (hasUndo() || family() == Family::windowMove || family() == Family::create)
            emit(2, index, firstUndo, undoTime_, process, undoTime_.ticks, whole, cpu0, cpu1);

        firstDo += doTime_.ops;
        firstUndo += undoTime_.ops;
    }

public:
    Scenario(const Variant& variant, const std::string& tag, const bench_job& job, const Background& background,
             std::uint32_t batches)
        : variant_ {variant}, job_ {job}, host_ {*job.host}, background_ {background},
          name_ {std::string {variant.name} + "@" + (variant.family == Family::windowMove || variant.family == Family::create ? "none" : tag)},
          batches_ {batches == 0 ? variant.batches : batches},
          rng_ {job.seed + 0x9E3779B97F4A7C15ULL * (variant.param + 1)},
          meter_ {*job.host}
    {}

    const std::string& name() const {return name_;}
    const Totals& totals() const {return totals_;}

    // Builds the book and picks nothing yet. False says why the variant cannot run here.
    bool setup(std::string& reason) {
        config_.window = job_.window;

        if (family() == Family::depth && !HAS_DEPTH) {
            reason = "the library has no depth call";
            return false;
        }
        if (family() == Family::fokFail && !CanFok<Book>) {
            reason = "the adapter has no FOK call";
            return false;
        }
        if (family() == Family::windowMove) {
            if ((CAPS & BENCH_CAP_WINDOW) == 0) {
                reason = "the library has no price window";
                return false;
            }
            if (param() > windowSize() / 2) {
                reason = "the levels do not fit in half the window";
                return false;
            }
            jump_ = static_cast<std::int32_t>(std::uint64_t {windowSize()} * 6 / 10);
        }
        if (family() == Family::create) {
            config_ = {1, BAND_MIN, BAND_MAX, 0};
            if (CAPS & BENCH_CAP_WINDOW) config_.window = param();
            else if (MAX_BAND_PRICES != NO_LIMIT) config_ = {1, MID_PRICE, MID_PRICE + static_cast<std::int32_t>(param()) - 1, 0};
        }
        if ((family() == Family::sweepMap || family() == Family::farAdd) && windowSize() > DEFAULT_WINDOW) {
            reason = "a window above 65,536 would hold the levels this variant puts in the map";
            return false;
        }
        if (!ownsBook() && background_.unsupported) {
            reason = "the background has records other than adds";
            return false;
        }
        if (!ownsBook() && background_.adds.empty()) {
            reason = "the background is empty";
            return false;
        }

        // Nothing is built before the job is known to fit
        if (!fits(config_, reason)) return false;
        if (family() == Family::create) return true;

        book_ = std::make_unique<Book>(config_);

        if (family() == Family::windowMove) {
            for (std::uint32_t i {0}; i < param(); ++i)
                addNow(false, MID_PRICE - static_cast<std::int32_t>(param()) + 1 + static_cast<std::int32_t>(i), ORDER_QTY);
        } else {
            if (!loadBackground(reason)) return false;
        }

        switch (family()) {
            case Family::sweepWindow: if (!needsLevels(param(), true, reason)) return false; break;
            case Family::sweepMap: if (!needsLevels(param(), true, reason)) return false; break;
            case Family::fokFail:
            case Family::depth: if (!needsLevels(param(), true, reason)) return false; break;
            case Family::cancelMiss: if (!makeDeadIDs(reason)) return false; break;
            case Family::farAdd:
                for (std::uint32_t i {0}; i < param(); ++i) addNow(true, FAR_BASE + 3 * static_cast<std::int32_t>(i), ORDER_QTY);
                break;
            default: break;
        }

        found_ = model_.signature(CHECK_LEVELS);

        // A try that touches the model only through the random numbers and the owners
        if (!ownsBook()) {
            planDo();
            if (doOps_.empty()) {
                reason = "no order in the background fits this variant";
                return false;
            }
        }
        return true;
    }

    // Runs the batches of check or labels mode, or the samples of speed mode
    void execute(std::uint32_t mode) {
        std::uint64_t firstDo {0}, firstUndo {0};

        if (mode == BENCH_MODE_SPEED) {
            checking_ = false;
            if (job_.warmup_ops > 0) sample(0, false, firstDo, firstUndo);
            totals_.ops = 0;

            for (std::uint64_t index {0}; index < job_.samples; ++index) {
                if (host_.memory_ok != nullptr && !host_.memory_ok(host_.ctx)) {
                    memoryCap_ = true;
                    return;
                }
                sample(index, true, firstDo, firstUndo);
            }
            return;
        }

        checking_ = true;
        bool labels = mode == BENCH_MODE_LABELS;
        std::uint64_t count = std::max<std::uint64_t>(job_.samples, 1) * (labels ? 1 : CHECK_BATCHES);

        for (std::uint64_t i {0}; i < count && totals_.failure.empty(); ++i) {
            doTime_ = {};
            undoTime_ = {};
            runBatch();
            totals_.ops += doTime_.ops + undoTime_.ops;

            if (labels) {
                sayLabels("do", doTime_);
                sayLabels("undo", undoTime_);
            }
        }
    }

    bool memoryCap_ {false};
};

const Variant* findVariant(const std::string& name) {
    for (const Variant& variant : VARIANTS)
        if (name == variant.name) return &variant;
    return nullptr;
}

void copyMessage(bench_result& result, const std::string& text) {
    std::snprintf(result.message, sizeof result.message, "%s", text.c_str());
}

} // namespace

const std::vector<Variant>& variants() {return VARIANTS;}

int run(const bench_job& job, bench_result& result, std::uint32_t batchesOverride) {
    result = {};

    if (job.host == nullptr) {
        copyMessage(result, "the job has no host");
        return BENCH_SKIPPED;
    }
    const bench_host& host = *job.host;

    if (job.mode != BENCH_MODE_CHECK && job.mode != BENCH_MODE_SPEED && job.mode != BENCH_MODE_LABELS) {
        copyMessage(result, "scenarios run in check, speed and labels modes only");
        return BENCH_SKIPPED;
    }
    if (job.mode == BENCH_MODE_LABELS && !HAS_LABELS) {
        copyMessage(result, "the library was built without counters");
        return BENCH_SKIPPED;
    }

    // "name", "name@tag" or "all", "all@tag"; the tag says which background the file holds
    std::string wanted = job.scenario == nullptr ? "all" : job.scenario;
    std::string tag = DEFAULT_TAG;
    std::size_t at = wanted.find('@');
    if (at != std::string::npos) {
        tag = wanted.substr(at + 1);
        wanted.resize(at);
    }

    std::vector<const Variant*> chosen;
    if (wanted == "all") {
        for (const Variant& variant : VARIANTS) chosen.push_back(&variant);
    } else if (const Variant* variant = findVariant(wanted)) {
        chosen.push_back(variant);
    } else {
        copyMessage(result, "unknown scenario " + wanted);
        return BENCH_SKIPPED;
    }

    Background background;
    background.load(host);

    std::size_t ran {0};
    std::string lastReason;
    for (const Variant* variant : chosen) {
        Scenario scenario(*variant, tag, job, background, batchesOverride);

        std::string reason;
        if (!scenario.setup(reason)) {
            lastReason = std::string {variant->name} + ": " + reason;
            if (host.message != nullptr) host.message(host.ctx, ("skipped " + lastReason).c_str());
            continue;
        }

        scenario.execute(job.mode);
        ++ran;

        const Totals& totals = scenario.totals();
        result.ops += totals.ops;
        result.checksum += totals.checksum;
        result.mismatches += totals.mismatches;

        if (!totals.failure.empty()) {
            result.first_mismatch = totals.firstMismatch;
            copyMessage(result, totals.failure);
            return BENCH_CHECK_FAILED;
        }
        if (scenario.memoryCap_) {
            copyMessage(result, "over the memory cap in " + scenario.name());
            return BENCH_MEMORY_CAP;
        }
    }

    if (ran == 0) {
        copyMessage(result, lastReason);
        return BENCH_SKIPPED;
    }
    return BENCH_OK;
}

} // namespace bench::scenarios

extern "C" __attribute__((visibility("default"))) int bench_run_scenario(const bench_job* job, bench_result* result) {
    return bench::scenarios::run(*job, *result);
}
