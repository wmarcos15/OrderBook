#include "coinbase_convert.hpp"

#include "decimal.hpp"
#include "fifo_book.hpp"
#include "flow_stats.hpp"
#include "gz_reader.hpp"
#include "itch_convert.hpp"
#include "json_scan.hpp"
#include "replay_format.hpp"
#include "sha256.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>

namespace convert {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

constexpr std::size_t FIRST_BUFFER = 1 << 22;
constexpr std::size_t CHUNK = 1 << 16;
constexpr std::size_t UUID_LENGTH = 36;

constexpr u8 SELL = BENCH_FLAG_SELL;
constexpr u8 NEW_ID = BENCH_FLAG_NEW_ID;
constexpr u8 FROM_EXEC = BENCH_FLAG_FROM_EXEC;
constexpr u8 MOVE = BENCH_FLAG_MODIFY_MOVE;

u8 sellFlag(bool sell) {return sell ? SELL : 0;}

// --------------------------
// Lines
// --------------------------

// Calls handler(line) for each line of the files, one file after the other, until it returns false
// or maxLines lines have been given. The last line of a file may lack its newline.
template<typename Handler>
void forEachLine(const std::vector<std::string>& files, u64 maxLines, Handler handler) {
    std::vector<char> buffer(FIRST_BUFFER);
    u64 given {0};

    for (const std::string& path : files) {
        GzReader reader(path, false);
        std::size_t have {0}, at {0};
        bool atEnd {false};

        while (true) {
            const char* start = buffer.data() + at;
            const char* newline = static_cast<const char*>(std::memchr(start, '\n', have - at));

            if (!newline && !atEnd) {
                // Make room for more of the file: a line longer than the buffer doubles it
                std::memmove(buffer.data(), start, have - at);
                have -= at;
                at = 0;
                if (have == buffer.size()) buffer.resize(buffer.size() * 2);

                std::size_t count = reader.read(buffer.data() + have, buffer.size() - have);
                if (count == 0) atEnd = true;
                have += count;
                continue;
            }

            if (!newline && at == have) break;

            std::size_t length = newline ? static_cast<std::size_t>(newline - start) : have - at;
            at += length + (newline ? 1 : 0);
            if (length > 0 && start[length - 1] == '\r') --length;

            if (maxLines != 0 && given == maxLines) return;
            ++given;
            if (!handler(std::string_view(start, length))) return;
        }
    }
}

// --------------------------
// Fields of a message
// --------------------------

struct Fields {
    std::string_view type, side, orderID, price, size, remaining, oldSize, newSize, oldPrice, newPrice;
    std::string_view reason, makerID, takerID, product, orderType, sequence;
};

std::string_view* fieldFor(Fields& fields, std::string_view key) {
    switch (key.size()) {
    case 4:
        if (key == "type") return &fields.type;
        if (key == "side") return &fields.side;
        if (key == "size") return &fields.size;
        break;
    case 5:
        if (key == "price") return &fields.price;
        break;
    case 6:
        if (key == "reason") return &fields.reason;
        break;
    case 8:
        if (key == "order_id") return &fields.orderID;
        if (key == "old_size") return &fields.oldSize;
        if (key == "new_size") return &fields.newSize;
        if (key == "sequence") return &fields.sequence;
        break;
    case 9:
        if (key == "old_price") return &fields.oldPrice;
        if (key == "new_price") return &fields.newPrice;
        break;
    case 10:
        if (key == "product_id") return &fields.product;
        if (key == "order_type") return &fields.orderType;
        break;
    case 14:
        if (key == "remaining_size") return &fields.remaining;
        if (key == "maker_order_id") return &fields.makerID;
        if (key == "taker_order_id") return &fields.takerID;
        break;
    }
    return nullptr;
}

// The strings and numbers the converter reads; false when the object is not valid JSON. A field
// that is an array, an object or has an escape in it is left empty, which makes it invalid later.
bool scanFields(std::string_view json, Fields& fields) {
    JsonObject object(json);
    std::string_view key;
    JsonValue value;

    while (object.next(key, value)) {
        std::string_view* field = fieldFor(fields, key);
        if (!field || value.escaped) continue;
        if (value.kind == JsonKind::string || value.kind == JsonKind::number) *field = value.text;
    }
    return !object.failed();
}

bool parseSequence(std::string_view text, u64& sequence) {
    if (text.empty()) return false;
    auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), sequence);
    return error == std::errc {} && end == text.data() + text.size();
}

// --------------------------
// Order IDs
// --------------------------

struct Uuid {
    u64 high {0};
    u64 low {0};

    bool operator==(const Uuid&) const = default;
};

struct UuidHash {
    std::size_t operator()(const Uuid& id) const {
        u64 mixed = (id.high ^ (id.low * 0x9e3779b97f4a7c15ULL)) * 0xff51afd7ed558ccdULL;
        return static_cast<std::size_t>(mixed ^ (mixed >> 32));
    }
};

int hexValue(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

bool parseUuid(std::string_view text, Uuid& id) {
    if (text.size() != UUID_LENGTH) return false;

    u64 words[2] = {0, 0};
    std::size_t digits {0};
    for (std::size_t i {0}; i < text.size(); ++i) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (text[i] != '-') return false;
            continue;
        }

        int value = hexValue(text[i]);
        if (value < 0) return false;
        u64& word = words[digits / 16];
        word = word << 4 | static_cast<u64>(value);
        ++digits;
    }

    id = {words[0], words[1]};
    return true;
}

// --------------------------
// The model
// --------------------------

// Where an order is. Only a resting one is in the book.
enum class State {
    pending,   // received, not open yet
    resting,
    filled,    // all taken by matches, its done has not come
    limbo,     // cancelled after it traded, the rest of it is to come
    market,
    skipped,   // price over INT32_MAX cents
    clipped,   // outside the band
    dropped    // would have crossed, or has no size
};

struct Entry {
    u64 id {0};     // in the book
    u64 sat {0};    // exact remaining size
    i32 price {0};
    State state {State::pending};
    bool sell {false};
};

struct Member {
    Uuid key;
    u64 id;
    u32 qty;
    i32 price;
};

struct Group {
    bool open {false};
    Uuid taker;
    bool makerSell {false};
    u32 messages {0};
    std::vector<Member> members;
};

enum class Reason {ok, skipped, clip, cross};

// Where the records go
class Sink {
    public:
        virtual ~Sink() = default;
        virtual void snapshot(const bench_record* records, std::size_t count) = 0;
        virtual void timed(const bench_record& record) = 0;
};

class FileSink : public Sink {
    private:
        replay::ReplayWriter& writer_;
        std::vector<bench_record> buffer_;

    public:
        explicit FileSink(replay::ReplayWriter& writer) : writer_ {writer} {buffer_.reserve(CHUNK);}

        void snapshot(const bench_record* records, std::size_t count) override {
            writer_.addSnapshot(records, count);
        }

        void timed(const bench_record& record) override {
            buffer_.push_back(record);
            if (buffer_.size() == CHUNK) flush();
        }

        void flush() {
            writer_.addTimed(buffer_.data(), buffer_.size());
            buffer_.clear();
        }
};

std::size_t sizeBucket(u64 satoshis) {
    std::size_t bucket {0};
    while (satoshis > 1 && bucket + 1 < SIZE_BUCKETS) {
        satoshis >>= 1;
        ++bucket;
    }
    return bucket;
}

class Converter {
    private:
        const CoinbaseOptions& options_;
        Sink* sink_;
        FlowStats* flow_;
        CoinbaseCounts counts_;

        FifoBook model_;
        std::unordered_map<Uuid, Entry, UuidHash> entries_;
        Group group_;

        bool waiting_ {false};      // a snapshot is to come, and the lines before it are kept
        bool loaded_ {false};
        u64 snapshotSequence_ {0};
        u64 lastSequence_ {0};
        bool haveSequence_ {false};
        std::vector<std::string> kept_;

        std::vector<bench_record> snapshot_;
        std::vector<bench_checkpoint> checkpoints_;
        u64 timedCount_ {0};
        u64 snapshotCount_ {0};
        u64 checksum_ {0};
        u64 peakLive_ {0};
        i32 minPrice_ {INT32_MAX};
        i32 maxPrice_ {0};
        i32 bestLow_ {INT32_MAX};
        i32 bestHigh_ {0};
        i64 clipLow_ {0};
        i64 clipHigh_ {0};

        std::vector<Fill> expected_;
        std::vector<Fill> fills_;

        void takeSnapshot(std::string_view json);
        void loadSide(std::string_view list, bool sell);
        void compareSnapshot(std::string_view json);
        void startBook();
        void process(const Fields& fields, u64 sequence);

        void received(const Fields& fields);
        void open(const Fields& fields);
        void done(const Fields& fields);
        void change(const Fields& fields);
        void match(const Fields& fields);

        Reason check(bool sell, u64 cents) const;
        void settle(Entry& entry, Reason reason);
        bool addToBook(Entry& entry, bool sell, u64 cents, u64 sat, bool timed);
        void removeResting(Entry& entry, Removal kind);
        void countDropped(State state);

        void emit(u8 op, u8 flags, i32 price, u32 qty, u32 aux, u64 id, u64 checksumTerm);
        void afterMessage();
        void notePeak() {peakLive_ = std::max<u64>(peakLive_, model_.size());}

        void flowAdd(bool sell, i32 price);
        void flowRemove(Removal kind, const OrderInfo& info, bool whole);
        void flowReplace(const OrderInfo& old, i32 newPrice);

        void applyFill(u64 id, u32 qty);
        void fallback(const Member& member);
        void flushGroup();

    public:
        Converter(const CoinbaseOptions& options, Sink* sink, FlowStats* flow, i64 clipLow, i64 clipHigh);

        // Says that the lines before the first snapshot are to be kept until it comes, when its
        // sequence is known
        void expectSnapshot(u64 sequence);

        void line(std::string_view text);
        void finish();

        const CoinbaseCounts& counts() const {return counts_;}
        const std::vector<bench_checkpoint>& checkpoints() const {return checkpoints_;}
        u64 timedCount() const {return timedCount_;}
        u64 snapshotCount() const {return snapshotCount_;}
        u64 checksum() const {return checksum_;}
        u64 peakLive() const {return peakLive_;}
        i32 minPrice() const {return minPrice_;}
        i32 maxPrice() const {return maxPrice_;}
        i32 bestLow() const {return bestLow_;}
        i32 bestHigh() const {return bestHigh_;}
};

Converter::Converter(const CoinbaseOptions& options, Sink* sink, FlowStats* flow, i64 clipLow, i64 clipHigh)
    : options_ {options}, sink_ {sink}, flow_ {flow}, clipLow_ {clipLow}, clipHigh_ {clipHigh}
{}

void Converter::expectSnapshot(u64 sequence) {
    waiting_ = true;
    snapshotSequence_ = sequence;
}

// --------------------------
// Records and statistics
// --------------------------

void Converter::emit(u8 op, u8 flags, i32 price, u32 qty, u32 aux, u64 id, u64 checksumTerm) {
    minPrice_ = std::min(minPrice_, price);
    maxPrice_ = std::max(maxPrice_, price);
    checksum_ += checksumTerm;

    if (sink_) {
        sink_->timed({op, flags, 0, price, qty, aux, id});

        // The state of the book after this record
        if ((timedCount_ + 1) % replay::CHECKPOINT_EVERY == 0) {
            BookState state = model_.state();
            bench_checkpoint checkpoint {};
            checkpoint.record = timedCount_;
            checkpoint.book = 0;
            checkpoint.best_bid = state.bestBid;
            checkpoint.best_ask = state.bestAsk;
            checkpoint.bid_qty = state.bidQty;
            checkpoint.ask_qty = state.askQty;
            checkpoint.resting = state.resting();
            checkpoints_.push_back(checkpoint);
        }
    }
    ++timedCount_;
}

// After each source message that changed the model
void Converter::afterMessage() {
    BookState state = model_.state();

    if (state.bestBid) {
        bestLow_ = std::min(bestLow_, state.bestBid);
        bestHigh_ = std::max(bestHigh_, state.bestBid);
    }
    if (state.bestAsk) {
        bestLow_ = std::min(bestLow_, state.bestAsk);
        bestHigh_ = std::max(bestHigh_, state.bestAsk);
    }
    if (flow_) flow_->message(0, state);
}

void Converter::flowAdd(bool sell, i32 price) {
    if (flow_) flow_->add(sell, price, model_.bestPrice(sell), model_.ordersAt(sell, price) > 0);
}

// The order is about to leave the book or shrink; whole says it leaves
void Converter::flowRemove(Removal kind, const OrderInfo& info, bool whole) {
    if (!flow_) return;

    bool empties = whole && model_.ordersAt(info.sell, info.price) == 1;
    flow_->remove(kind, info.sell, info.price, model_.bestPrice(info.sell), empties);
}

// A replace is a removal and an add, whichever records it becomes. Called before the model changes.
void Converter::flowReplace(const OrderInfo& old, i32 newPrice) {
    if (!flow_) return;

    bool alone = model_.ordersAt(old.sell, old.price) == 1;
    flow_->remove(Removal::modifyAway, old.sell, old.price, model_.bestPrice(old.sell), alone);

    // The add sees the book without the old order
    i32 bestAfter = alone ? model_.bestWithout(old.sell, old.price) : model_.bestPrice(old.sell);
    u32 atNew = model_.ordersAt(old.sell, newPrice) - (newPrice == old.price ? 1 : 0);
    flow_->add(old.sell, newPrice, bestAfter, atNew > 0);
}


// --------------------------
// Snapshot
// --------------------------

void Converter::startBook() {
    loaded_ = true;
    waiting_ = false;

    BookState state = model_.state();
    if (flow_) flow_->start(0, state);

    // The best prices at the start count for the range of the day
    for (i32 best : {state.bestBid, state.bestAsk}) {
        if (best == 0) continue;
        bestLow_ = std::min(bestLow_, best);
        bestHigh_ = std::max(bestHigh_, best);
    }
}

// An element of the list is [price, size, order_id]; false when it is not
bool readLevelOrder(const JsonValue& element, u64& cents, u64& sat, Uuid& id) {
    if (element.kind != JsonKind::array) return false;

    JsonArray fields(element.text);
    JsonValue value[3];
    for (JsonValue& field : value)
        if (!fields.next(field) || field.kind != JsonKind::string || field.escaped) return false;

    std::optional<u64> price = parsePriceCents(value[0].text);
    std::optional<u64> size = parseSatoshis(value[1].text);
    if (!price || !size || !parseUuid(value[2].text, id)) return false;

    cents = *price;
    sat = *size;
    return true;
}

// The orders of one side go in as they are listed
void Converter::loadSide(std::string_view list, bool sell) {
    JsonArray elements(list);
    JsonValue element;

    while (elements.next(element)) {
        u64 cents, sat;
        Uuid id;
        if (!readLevelOrder(element, cents, sat, id)) {
            ++counts_.malformed;
            continue;
        }

        auto [it, isNew] = entries_.try_emplace(id);
        if (!isNew) {
            ++counts_.duplicateOrders;
            continue;
        }

        it->second.sell = sell;
        if (cents > INT32_MAX) {
            settle(it->second, Reason::skipped);
        } else if (addToBook(it->second, sell, cents, sat, false)) {
            ++counts_.snapshotOrders;
        } else if (it->second.state == State::dropped) {
            ++counts_.snapshotDropped;
        }
    }
    if (elements.failed()) ++counts_.malformed;
}

void Converter::takeSnapshot(std::string_view json) {
    std::string_view bids, asks;
    JsonObject object(json);
    std::string_view key;
    JsonValue value;

    while (object.next(key, value)) {
        if (value.kind != JsonKind::array) continue;
        if (key == "bids") bids = value.text;
        if (key == "asks") asks = value.text;
    }

    if (!bids.empty()) loadSide(bids, false);
    if (!asks.empty()) loadSide(asks, true);

    snapshotCount_ = snapshot_.size();
    if (sink_) sink_->snapshot(snapshot_.data(), snapshot_.size());
    std::vector<bench_record>().swap(snapshot_);

    lastSequence_ = snapshotSequence_;
    haveSequence_ = true;
    startBook();

    // What arrived before the snapshot but follows it in sequence
    std::vector<std::string> kept;
    kept.swap(kept_);
    for (const std::string& text : kept) {
        Fields fields;
        u64 sequence {0};
        if (scanFields(text, fields) && parseSequence(fields.sequence, sequence)) process(fields, sequence);
    }
}

// A later snapshot is the book at an earlier sequence, so it is only compared
void Converter::compareSnapshot(std::string_view json) {
    ++counts_.laterSnapshots;

    u64 found {0};
    JsonObject object(json);
    std::string_view key;
    JsonValue value;

    while (object.next(key, value)) {
        if (value.kind != JsonKind::array || (key != "bids" && key != "asks")) continue;

        JsonArray elements(value.text);
        JsonValue element;
        while (elements.next(element)) {
            u64 cents, sat;
            Uuid id;
            if (!readLevelOrder(element, cents, sat, id)) continue;

            auto it = entries_.find(id);
            if (it == entries_.end() || it->second.state != State::resting) {
                ++counts_.laterMissingInModel;
                continue;
            }
            ++found;
            if (it->second.sat != sat) ++counts_.laterSizeDiffers;
        }
    }

    if (model_.size() > found) counts_.laterOnlyInModel += model_.size() - found;
}

// --------------------------
// Adding and removing
// --------------------------

Reason Converter::check(bool sell, u64 cents) const {
    if (cents > static_cast<u64>(INT32_MAX)) return Reason::skipped;

    i32 price = static_cast<i32>(cents);
    if (clipHigh_ > 0 && (price < clipLow_ || price > clipHigh_)) return Reason::clip;
    if (model_.crosses(sell, price)) return Reason::cross;
    return Reason::ok;
}

// The order is not going to be in the book, and neither are its later messages
void Converter::settle(Entry& entry, Reason reason) {
    switch (reason) {
    case Reason::skipped:
        entry.state = State::skipped;
        ++counts_.priceSkippedOrders;
        break;
    case Reason::clip:
        entry.state = State::clipped;
        ++counts_.clipDroppedOrders;
        break;
    default:
        entry.state = State::dropped;
        ++counts_.droppedOrders;
    }
}

// A message about an order that is not in the book for one of those reasons
void Converter::countDropped(State state) {
    if (state == State::skipped) ++counts_.priceSkippedMessages;
    else if (state == State::clipped) ++counts_.clipDroppedMessages;
    else ++counts_.droppedMessages;
}

// The order rests at the tail, as a record of the timed section or of the snapshot. False when it
// does not: then its state says why.
bool Converter::addToBook(Entry& entry, bool sell, u64 cents, u64 sat, bool timed) {
    if (sat == 0) {
        entry.state = State::dropped;
        ++counts_.zeroSize;
        return false;
    }

    Reason reason = check(sell, cents);
    if (reason != Reason::ok) {
        settle(entry, reason);
        return false;
    }

    i32 price = static_cast<i32>(cents);
    u32 qty = unitsOf(sat, options_.unit);
    if (timed) flowAdd(sell, price);

    u64 id = model_.add(sell, price, qty);
    entry = {id, sat, price, State::resting, sell};
    notePeak();

    ++counts_.orderSizes[sizeBucket(sat)];
    if ((sat + options_.unit - 1) / options_.unit > MAX_UNITS) ++counts_.clippedSizes;

    u8 flags = NEW_ID | sellFlag(sell);
    if (timed) {
        emit(BENCH_OP_ADD, flags, price, qty, 0, id, id);
    } else {
        snapshot_.push_back({BENCH_OP_ADD, flags, 0, price, qty, 0, id});
        minPrice_ = std::min(minPrice_, price);
        maxPrice_ = std::max(maxPrice_, price);
    }
    return true;
}

// The order leaves the book as a CANCEL record
void Converter::removeResting(Entry& entry, Removal kind) {
    OrderInfo info;
    model_.find(entry.id, info);

    flowRemove(kind, info, true);
    model_.remove(entry.id);
    emit(BENCH_OP_CANCEL, sellFlag(info.sell), info.price, info.qty, 0, entry.id, 0);
}

// --------------------------
// Messages
// --------------------------

void Converter::line(std::string_view text) {
    ++counts_.lines;
    if (text.empty()) {
        ++counts_.blank;
        return;
    }

    std::size_t space = text.find(' ');
    if (space == std::string_view::npos) {
        ++counts_.malformed;
        return;
    }

    std::string_view json = text.substr(space + 1);
    Fields fields;
    if (!scanFields(json, fields) || fields.type.empty()) {
        ++counts_.malformed;
        return;
    }
    if (!fields.product.empty() && fields.product != options_.product) {
        ++counts_.otherProduct;
        return;
    }

    if (fields.type == "full_snapshot") {
        if (waiting_) takeSnapshot(json);
        else if (loaded_) compareSnapshot(json);
        return;
    }

    u64 sequence {0};
    if (!parseSequence(fields.sequence, sequence)) {
        ++counts_.malformed;
        return;
    }

    if (waiting_) {
        if (sequence <= snapshotSequence_) ++counts_.beforeSnapshot;
        else kept_.emplace_back(json);
        return;
    }

    // Without a snapshot the book starts empty
    if (!loaded_) startBook();
    process(fields, sequence);
}

void Converter::process(const Fields& fields, u64 sequence) {
    if (haveSequence_) {
        if (sequence <= lastSequence_) {
            ++counts_.outOfOrder;
            return;
        }
        if (sequence != lastSequence_ + 1) {
            ++counts_.sequenceGaps;
            counts_.sequenceMissing += sequence - lastSequence_ - 1;
        }
    }
    lastSequence_ = sequence;
    haveSequence_ = true;

    if (fields.type == "match") {
        match(fields);
        return;
    }

    // Anything else ends the matches that were waiting, except the done of a filled maker
    bool filledDone = fields.type == "done" && fields.reason == "filled";
    if (!filledDone) flushGroup();

    if (fields.type == "received") received(fields);
    else if (fields.type == "open") open(fields);
    else if (fields.type == "done") done(fields);
    else if (fields.type == "change") change(fields);
    else ++counts_.otherTypes[std::string(fields.type)];
}

bool sideOf(std::string_view text, bool& sell) {
    if (text == "sell") sell = true;
    else if (text == "buy") sell = false;
    else return false;
    return true;
}

void Converter::received(const Fields& fields) {
    ++counts_.received;

    Uuid id;
    bool sell {false};
    if (!parseUuid(fields.orderID, id) || !sideOf(fields.side, sell)) {
        ++counts_.malformed;
        return;
    }

    auto [it, isNew] = entries_.try_emplace(id);
    if (!isNew) {
        ++counts_.duplicateOrders;
        return;
    }
    it->second.sell = sell;

    if (fields.orderType == "market") {
        ++counts_.receivedMarket;
        it->second.state = State::market;
        return;
    }
    if (fields.orderType != "limit") ++counts_.otherTypes["received/" + std::string(fields.orderType)];

    std::optional<u64> cents = parsePriceCents(fields.price);
    if (!cents) {
        entries_.erase(it);
        ++counts_.malformed;
        return;
    }

    it->second.price = static_cast<i32>(std::min<u64>(*cents, INT32_MAX));
    if (*cents > static_cast<u64>(INT32_MAX)) settle(it->second, Reason::skipped);
}

void Converter::open(const Fields& fields) {
    ++counts_.open;

    Uuid id;
    bool sell {false};
    std::optional<u64> cents = parsePriceCents(fields.price);
    std::optional<u64> sat = parseSatoshis(fields.remaining);
    if (!parseUuid(fields.orderID, id) || !sideOf(fields.side, sell) || !cents || !sat) {
        ++counts_.malformed;
        return;
    }

    auto [it, isNew] = entries_.try_emplace(id);
    Entry& entry = it->second;
    if (isNew) ++counts_.openWithoutReceived;

    if (entry.state == State::skipped || entry.state == State::clipped || entry.state == State::dropped) {
        countDropped(entry.state);
        return;
    }
    if (entry.state != State::pending && entry.state != State::limbo) {
        ++counts_.duplicateOrders;
        return;
    }

    entry.sell = sell;
    if (*cents > static_cast<u64>(INT32_MAX)) {
        settle(entry, Reason::skipped);
        return;
    }

    if (addToBook(entry, sell, *cents, *sat, true)) {
        ++counts_.add;
        afterMessage();
    }
}

void Converter::done(const Fields& fields) {
    ++counts_.done;

    Uuid id;
    if (!parseUuid(fields.orderID, id)) {
        ++counts_.malformed;
        return;
    }

    bool filled = fields.reason == "filled";
    if (!filled && fields.reason != "canceled") ++counts_.otherReasons[std::string(fields.reason)];

    auto it = entries_.find(id);
    if (it == entries_.end()) {
        ++counts_.doneUnknown;
        return;
    }
    Entry& entry = it->second;

    // A taker that was resting leaves the book when the matches that wait for it are written
    if (entry.state == State::resting && filled) flushGroup();

    if (entry.state == State::resting) {
        if (filled) {
            ++counts_.doneFilledResting;
        } else {
            std::optional<u64> remaining = parseSatoshis(fields.remaining);
            if (remaining && *remaining != entry.sat) ++counts_.doneSizeMismatch;
        }

        removeResting(entry, Removal::cancel);
        ++counts_.cancel;
        afterMessage();
    } else if (entry.state == State::skipped || entry.state == State::clipped || entry.state == State::dropped) {
        countDropped(entry.state);
    }

    entries_.erase(it);
}

void Converter::change(const Fields& fields) {
    ++counts_.change;

    Uuid id;
    std::optional<u64> newSat = parseSatoshis(fields.newSize);
    std::optional<u64> newCents = parsePriceCents(fields.newPrice);
    if (!parseUuid(fields.orderID, id) || !newSat || !newCents) {
        ++counts_.malformed;
        return;
    }

    if (fields.reason != "modify_order" && fields.reason != "remainder_after_modification")
        ++counts_.otherReasons[std::string(fields.reason)];

    auto it = entries_.find(id);
    if (it == entries_.end()) {
        ++counts_.changeUnknown;
        return;
    }
    Entry& entry = it->second;

    if (entry.state == State::skipped || entry.state == State::clipped || entry.state == State::dropped) {
        countDropped(entry.state);
        return;
    }

    // What is left of a modification that traded, after the matches took what they could
    if (entry.state == State::limbo) {
        if (addToBook(entry, entry.sell, *newCents, *newSat, true)) {
            ++counts_.changeRemainder;
            afterMessage();
        }
        return;
    }
    if (entry.state != State::resting) {
        ++counts_.changeUnknown;
        return;
    }

    OrderInfo old;
    model_.find(entry.id, old);
    u64 oldID = entry.id;

    // The order cannot rest where it is going: it leaves, and its later messages are dropped
    auto leave = [&](Reason reason) {
        removeResting(entry, Removal::cancel);
        settle(entry, reason);
        afterMessage();
    };

    if (*newSat == 0) {
        ++counts_.changeZero;
        removeResting(entry, Removal::cancel);
        entry.state = State::filled;
        afterMessage();
        return;
    }
    if (*newCents > static_cast<u64>(INT32_MAX)) {
        leave(Reason::skipped);
        return;
    }

    i32 price = static_cast<i32>(*newCents);
    u32 qty = unitsOf(*newSat, options_.unit);
    bool moves = price != old.price;

    if (moves) {
        Reason reason = check(old.sell, *newCents);
        if (reason != Reason::ok) {
            if (reason == Reason::cross) ++counts_.changeCrossing;
            leave(reason);
            return;
        }
    }

    if (!moves && qty < old.qty) {
        // The engine keeps the place of an order that shrinks
        flowRemove(Removal::cancel, old, false);
        model_.reduce(oldID, qty);
        emit(BENCH_OP_MODIFY, sellFlag(old.sell), price, qty, 0, oldID, oldID);
        ++counts_.changeKeep;
    } else if (!moves && qty == old.qty) {
        emit(BENCH_OP_MODIFY, sellFlag(old.sell), price, qty, 0, oldID, oldID);
        ++counts_.changeNoop;
    } else {
        flowReplace(old, price);
        u64 newID = model_.modify(oldID, price, qty);
        emit(BENCH_OP_MODIFY, NEW_ID | MOVE | sellFlag(old.sell), price, qty, 0, oldID, newID);
        entry.id = newID;
        ++(moves ? counts_.changeMove : counts_.changeUp);
    }

    entry.price = price;
    entry.sat = *newSat;
    afterMessage();
}

// --------------------------
// Matches
// --------------------------

void Converter::match(const Fields& fields) {
    ++counts_.match;

    Uuid maker, taker;
    bool makerSell {false};
    std::optional<u64> sat = parseSatoshis(fields.size);
    std::optional<u64> cents = parsePriceCents(fields.price);
    if (!parseUuid(fields.makerID, maker) || !parseUuid(fields.takerID, taker) || !sideOf(fields.side, makerSell)
            || !sat || !cents) {
        ++counts_.malformed;
        return;
    }

    if (group_.open && (!(group_.taker == taker) || group_.makerSell != makerSell)) flushGroup();
    if (!group_.open) {
        group_.open = true;
        group_.taker = taker;
        group_.makerSell = makerSell;
        group_.messages = 0;
    }

    ++counts_.fillSizes[sizeBucket(*sat)];

    auto it = entries_.find(maker);
    if (it == entries_.end()) {
        ++counts_.matchUnknownMaker;
        return;
    }
    Entry& entry = it->second;

    // The executions of an order that is not in the book are dropped with it
    if (entry.state == State::skipped || entry.state == State::clipped || entry.state == State::dropped) {
        countDropped(entry.state);
        return;
    }
    if (entry.state != State::resting) {
        ++counts_.matchUnknownMaker;
        return;
    }

    u64 taken = std::min(*sat, entry.sat);
    if (*sat > entry.sat) ++counts_.matchOverSize;
    if (*cents != static_cast<u64>(entry.price)) ++counts_.matchPriceMismatch;

    // The exact size goes down by what was taken; the book sees the change of the units
    u32 before = unitsOf(entry.sat, options_.unit);
    entry.sat -= taken;
    u32 qty = before - unitsOf(entry.sat, options_.unit);
    if (entry.sat == 0) entry.state = State::filled;

    ++group_.messages;
    if (qty == 0) {
        ++counts_.dustFills;
        return;
    }

    // The matches against one maker, one after the other, are one fill
    if (!group_.members.empty() && group_.members.back().key == maker) group_.members.back().qty += qty;
    else group_.members.push_back({maker, entry.id, qty, entry.price});
}

void Converter::applyFill(u64 id, u32 qty) {
    OrderInfo info;
    model_.find(id, info);

    bool whole = qty >= info.qty;
    flowRemove(Removal::fill, info, whole);

    if (whole) model_.remove(id);
    else model_.reduce(id, info.qty - qty);
}

// An execution that cannot be an IOC: the order is cancelled or shrunk
void Converter::fallback(const Member& member) {
    OrderInfo info;
    model_.find(member.id, info);

    u32 left = info.qty - member.qty;
    applyFill(member.id, member.qty);

    if (left == 0) {
        emit(BENCH_OP_CANCEL, FROM_EXEC | sellFlag(info.sell), info.price, info.qty, 0, member.id, 0);
        ++counts_.execFallbackCancel;
    } else {
        emit(BENCH_OP_MODIFY, FROM_EXEC | sellFlag(info.sell), info.price, left, 0, member.id, member.id);
        ++counts_.execFallbackModify;
    }
}

void Converter::flushGroup() {
    if (!group_.open) return;
    group_.open = false;

    std::vector<Member> members;
    members.swap(group_.members);
    if (members.empty()) return;

    // A taker that was resting traded because of a modification: it leaves, and the rest of it
    // comes back as an order of its own
    auto taker = entries_.find(group_.taker);
    if (taker != entries_.end() && taker->second.state == State::resting) {
        removeResting(taker->second, Removal::modifyAway);
        taker->second.state = State::limbo;
        taker->second.id = 0;
        ++counts_.takerRestingCancelled;
    }

    u64 total {0};
    u32 levels {0};
    expected_.clear();
    for (std::size_t i {0}; i < members.size(); ++i) {
        expected_.push_back({members[i].id, members[i].qty});
        total += members[i].qty;
        if (i == 0 || members[i].price != members[i - 1].price) ++levels;
    }

    // One IOC when the engine, matching it, would take exactly these orders in this order
    bool grouped {false};
    bool aggressorSell = !group_.makerSell;
    if (total <= MAX_UNITS) {
        u32 want = static_cast<u32>(total);
        i32 limit = members.back().price;

        if (model_.simulateIoc(aggressorSell, limit, want, fills_) == want && fills_ == expected_) {
            for (const Member& member : members) applyFill(member.id, member.qty);
            u64 id = model_.consumeID();

            emit(BENCH_OP_IOC, NEW_ID | FROM_EXEC | sellFlag(aggressorSell), limit, want, want, id, id + want);
            ++counts_.iocGroups;
            counts_.iocGroupFills += members.size();
            grouped = true;
        }
    }

    if (!grouped) {
        for (const Member& member : members) {
            if (model_.isHeadOfBest(member.id)) {
                // The IOC of the other side, at this price, takes the head of the best level
                OrderInfo info;
                model_.find(member.id, info);
                applyFill(member.id, member.qty);
                u64 id = model_.consumeID();

                emit(BENCH_OP_IOC, NEW_ID | FROM_EXEC | sellFlag(!info.sell), info.price, member.qty, member.qty, id,
                        id + member.qty);
                ++counts_.iocFill;
            } else {
                ++counts_.execNotEngineHead;
                fallback(member);
            }
        }
    }

    for (u32 i {0}; i < group_.messages; ++i) afterMessage();
    if (flow_) flow_->group(levels, static_cast<u32>(members.size()));
}

void Converter::finish() {
    flushGroup();
    if (!loaded_ && !waiting_) startBook();
}

// --------------------------
// Passes
// --------------------------

std::string baseName(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

std::string jsonString(const std::string& text) {
    std::string out {'"'};
    for (char c : text) {
        if (c == '"' || c == '\\') out.push_back('\\');
        if (static_cast<unsigned char>(c) >= 0x20) out.push_back(c);
    }
    out.push_back('"');
    return out;
}

// The raw bytes of all the files, in the order given
void hashFiles(const std::vector<std::string>& paths, Sha256Digest& digest, u64& bytes) {
    Sha256 sha;
    std::vector<u8> block(1 << 20);
    bytes = 0;

    for (const std::string& path : paths) {
        std::FILE* file = std::fopen(path.c_str(), "rb");
        if (!file)
            throw std::runtime_error("cannot open " + path);

        std::size_t count;
        while ((count = std::fread(block.data(), 1, block.size(), file)) > 0) {
            sha.update(block.data(), count);
            bytes += count;
        }
        bool failed = std::ferror(file) != 0;
        std::fclose(file);
        if (failed)
            throw std::runtime_error("cannot read " + path);
    }
    digest = sha.digest();
}

// The sequence of the first snapshot of the product, if the lines read have one
bool findSnapshot(const CoinbaseOptions& options, u64& sequence) {
    bool found {false};

    forEachLine(options.inputs, options.maxLines, [&](std::string_view text) {
        if (text.find("\"full_snapshot\"") == std::string_view::npos) return true;

        std::size_t space = text.find(' ');
        if (space == std::string_view::npos) return true;

        Fields fields;
        if (!scanFields(text.substr(space + 1), fields) || fields.type != "full_snapshot") return true;
        if (!fields.product.empty() && fields.product != options.product) return true;
        if (!parseSequence(fields.sequence, sequence)) return true;

        found = true;
        return false;
    });
    return found;
}

void feed(const CoinbaseOptions& options, Converter& converter) {
    forEachLine(options.inputs, options.maxLines, [&](std::string_view text) {
        converter.line(text);
        return true;
    });
    converter.finish();
}

std::string fitName(const std::string& text, std::size_t size) {
    return (text.size() < size) ? text : text.substr(text.size() - (size - 1));
}

void writeHistogram(std::ostringstream& out, const std::array<u64, SIZE_BUCKETS>& buckets) {
    out << '[';
    for (std::size_t i {0}; i < buckets.size(); ++i) out << (i ? "," : "") << buckets[i];
    out << ']';
}

void writeMap(std::ostringstream& out, const std::map<std::string, u64>& values) {
    out << '{';
    bool first {true};
    for (const auto& [name, count] : values) {
        out << (first ? "" : ", ") << jsonString(name) << ": " << count;
        first = false;
    }
    out << '}';
}

void writeSidecar(const std::string& path, const CoinbaseOptions& options, const CoinbaseResult& result,
        const FlowStats& flow) {
    const CoinbaseCounts& c = result.counts;
    std::ostringstream out;

    out << "{\n  \"source\": {\"files\": [";
    for (std::size_t i {0}; i < options.inputs.size(); ++i)
        out << (i ? ", " : "") << jsonString(baseName(options.inputs[i]));
    out << "], \"bytes\": " << result.sourceBytes << ", \"sha256\": \"" << result.sha256
        << "\", \"max_lines\": " << options.maxLines << ", \"product\": " << jsonString(options.product) << "},\n";
    out << "  \"unit_satoshis\": " << options.unit << ",\n";
    out << "  \"clip_band\": " << options.clipBand << ", \"clip_low\": " << result.clipLow
        << ", \"clip_high\": " << result.clipHigh << ",\n";
    out << "  \"snapshot\": {\"found\": " << (result.foundSnapshot ? "true" : "false")
        << ", \"sequence\": " << result.snapshotSequence << "},\n";
    out << "  \"records\": {\"snapshot\": " << result.snapshotRecords << ", \"timed\": " << result.timedRecords
        << ", \"checkpoints\": " << result.checkpoints << ", \"checksum\": " << result.checksum << "},\n";
    out << "  \"peak_live_orders\": " << result.peakLive << ",\n";
    out << "  \"book\": {\"symbol\": " << jsonString(options.product) << ", \"source_tick\": 1, \"min_price\": "
        << result.minPrice << ", \"max_price\": " << result.maxPrice << ", \"band\": "
        << (i64 {result.maxPrice} - result.minPrice + 1) << "},\n";

    out << "  \"counts\": {"
        << "\"lines\": " << c.lines << ", \"blank\": " << c.blank << ", \"malformed\": " << c.malformed
        << ", \"other_product\": " << c.otherProduct << ", \"before_snapshot\": " << c.beforeSnapshot
        << ", \"sequence_gaps\": " << c.sequenceGaps << ", \"sequence_missing\": " << c.sequenceMissing
        << ", \"out_of_order\": " << c.outOfOrder
        << ", \"received\": " << c.received << ", \"received_market\": " << c.receivedMarket
        << ", \"open\": " << c.open << ", \"done\": " << c.done << ", \"change\": " << c.change
        << ", \"match\": " << c.match
        << ", \"add\": " << c.add << ", \"cancel\": " << c.cancel
        << ", \"ioc_groups\": " << c.iocGroups << ", \"ioc_group_fills\": " << c.iocGroupFills
        << ", \"ioc_fill\": " << c.iocFill << ", \"exec_fallback_modify\": " << c.execFallbackModify
        << ", \"exec_fallback_cancel\": " << c.execFallbackCancel << ", \"exec_not_engine_head\": " << c.execNotEngineHead
        << ", \"dust_fills\": " << c.dustFills << ", \"taker_resting_cancelled\": " << c.takerRestingCancelled
        << ", \"change_keep\": " << c.changeKeep << ", \"change_noop\": " << c.changeNoop
        << ", \"change_up\": " << c.changeUp << ", \"change_move\": " << c.changeMove
        << ", \"change_crossing\": " << c.changeCrossing << ", \"change_remainder\": " << c.changeRemainder
        << ", \"change_zero\": " << c.changeZero
        << ", \"price_skipped_orders\": " << c.priceSkippedOrders << ", \"price_skipped_messages\": " << c.priceSkippedMessages
        << ", \"clip_dropped_orders\": " << c.clipDroppedOrders << ", \"clip_dropped_messages\": " << c.clipDroppedMessages
        << ", \"dropped_orders\": " << c.droppedOrders << ", \"dropped_messages\": " << c.droppedMessages
        << ", \"clipped_sizes\": " << c.clippedSizes << ", \"zero_size\": " << c.zeroSize
        << ", \"duplicate_orders\": " << c.duplicateOrders << ", \"open_without_received\": " << c.openWithoutReceived
        << ", \"match_unknown_maker\": " << c.matchUnknownMaker << ", \"match_over_size\": " << c.matchOverSize
        << ", \"match_price_mismatch\": " << c.matchPriceMismatch << ", \"change_unknown\": " << c.changeUnknown
        << ", \"done_unknown\": " << c.doneUnknown << ", \"done_filled_resting\": " << c.doneFilledResting
        << ", \"done_size_mismatch\": " << c.doneSizeMismatch
        << ", \"snapshot_orders\": " << c.snapshotOrders << ", \"snapshot_dropped\": " << c.snapshotDropped
        << ", \"later_snapshots\": " << c.laterSnapshots << ", \"later_missing_in_model\": " << c.laterMissingInModel
        << ", \"later_only_in_model\": " << c.laterOnlyInModel << ", \"later_size_differs\": " << c.laterSizeDiffers
        << "},\n";

    out << "  \"other_types\": ";
    writeMap(out, c.otherTypes);
    out << ",\n  \"other_reasons\": ";
    writeMap(out, c.otherReasons);
    out << ",\n  \"order_size_log2_satoshis\": ";
    writeHistogram(out, c.orderSizes);
    out << ",\n  \"fill_size_log2_satoshis\": ";
    writeHistogram(out, c.fillSizes);

    out << ",\n  \"flow\": " << flow.toJson() << ",\n";
    out << "  \"elapsed_seconds\": " << result.seconds << "\n}\n";

    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file)
        throw std::runtime_error("cannot create " + path);

    std::string text = out.str();
    std::size_t written = std::fwrite(text.data(), 1, text.size(), file);
    std::fclose(file);
    if (written != text.size())
        throw std::runtime_error("write to " + path + " failed");
}

}

// --------------------------
// Run
// --------------------------

int runCoinbase(const CoinbaseOptions& options, CoinbaseResult* output) {
    auto started = std::chrono::steady_clock::now();
    CoinbaseResult result;

    try {
        Sha256Digest digest;
        hashFiles(options.inputs, digest, result.sourceBytes);
        result.sha256 = Sha256::toHex(digest);

        result.foundSnapshot = findSnapshot(options, result.snapshotSequence);
        std::fprintf(stderr, "pass 1: %s\n", result.foundSnapshot ? "snapshot found" : "no snapshot, the book starts empty");

        // The range of the best prices needs the model, so the band comes from a pass of its own
        if (options.clipBand > 0) {
            Converter scan(options, nullptr, nullptr, 0, 0);
            if (result.foundSnapshot) scan.expectSnapshot(result.snapshotSequence);
            feed(options, scan);

            if (scan.bestHigh() > 0) {
                i64 middle = (i64 {scan.bestLow()} + scan.bestHigh()) / 2;
                i64 low = std::max<i64>(1, middle - options.clipBand / 2);
                result.clipLow = low;
                result.clipHigh = std::min<i64>(INT32_MAX, low + options.clipBand - 1);
            }
            std::fprintf(stderr, "clip pass done\n");
        }

        replay::Header header = replay::makeHeader(replay::coinbase);
        header.books = 1;
        header.sourceSize = result.sourceBytes;
        std::memcpy(header.sourceSha256, digest.data(), digest.size());

        std::string name = baseName(options.inputs.front());
        if (options.inputs.size() > 1) name += "+" + std::to_string(options.inputs.size() - 1);
        replay::setName(header.sourceName, sizeof header.sourceName, fitName(name, sizeof header.sourceName));
        replay::setName(header.streamName, sizeof header.streamName, fitName(options.product, sizeof header.streamName));

        replay::ReplayWriter writer(options.out, header);
        FileSink sink(writer);
        FlowStats flow(1);
        Converter converter(options, &sink, &flow, result.clipLow, result.clipHigh);
        if (result.foundSnapshot) converter.expectSnapshot(result.snapshotSequence);
        feed(options, converter);
        sink.flush();

        i32 minPrice = converter.minPrice(), maxPrice = converter.maxPrice();
        if (minPrice > maxPrice) minPrice = maxPrice = 1;

        bench_book_entry entry {};
        std::strncpy(entry.symbol, options.product.c_str(), sizeof entry.symbol - 1);
        entry.source_tick = 1;
        entry.min_price = minPrice;
        entry.max_price = maxPrice;
        entry.snapshot_records = converter.snapshotCount();
        entry.timed_records = converter.timedCount();
        writer.finish({entry}, converter.checkpoints(), converter.checksum());

        result.counts = converter.counts();
        result.minPrice = minPrice;
        result.maxPrice = maxPrice;
        result.timedRecords = converter.timedCount();
        result.snapshotRecords = converter.snapshotCount();
        result.checkpoints = converter.checkpoints().size();
        result.checksum = converter.checksum();
        result.peakLive = converter.peakLive();
        result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();

        writeSidecar(options.out + ".json", options, result, flow);
        if (output) *output = result;

        std::fprintf(stderr, "wrote %llu snapshot and %llu timed records\n",
                static_cast<unsigned long long>(result.snapshotRecords), static_cast<unsigned long long>(result.timedRecords));

        if (options.verify) {
            std::string message;
            if (!verifyReplay(options.out, message)) {
                std::fprintf(stderr, "ERROR: verify failed: %s\n", message.c_str());
                return 3;
            }
            std::fprintf(stderr, "verify ok\n");
        }
        return 0;
    } catch (const std::exception& error) {
        std::fprintf(stderr, "ERROR: %s\n", error.what());
        return 2;
    }
}

}
