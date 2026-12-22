#include "itch_convert.hpp"

#include "flow_stats.hpp"
#include "gz_reader.hpp"
#include "orderbook/orderbook.hpp"
#include "replay_format.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <numeric>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <unordered_map>

namespace convert {

namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using i32 = std::int32_t;
using i64 = std::int64_t;

constexpr u64 SECOND = 1'000'000'000;
constexpr u64 OPEN = 34'200 * SECOND;  // 9:30
constexpr u64 CLOSE = 57'600 * SECOND; // 16:00
constexpr std::size_t LOCATES = 65'536;
constexpr std::size_t BUFFER_SIZE = 1 << 21; // well above the largest message, 65,537 bytes
constexpr u32 DOLLAR = 10'000;
constexpr u32 MAX_TICK = 100;
constexpr std::size_t SNAPSHOT_CHUNK = 1 << 16;

u16 be16(const u8* p) {return static_cast<u16>(p[0] << 8 | p[1]);}
u32 be32(const u8* p) {return u32(p[0]) << 24 | u32(p[1]) << 16 | u32(p[2]) << 8 | p[3];}
u64 be48(const u8* p) {u64 v {0}; for (int i {0}; i < 6; ++i) v = v << 8 | p[i]; return v;}
u64 be64(const u8* p) {u64 v {0}; for (int i {0}; i < 8; ++i) v = v << 8 | p[i]; return v;}

// Length of each message type, the type byte included; 0 for a type that does not exist
std::array<u16, 256> messageLengths() {
    std::array<u16, 256> lengths {};
    const std::pair<char, u16> table[] = {
        {'S', 12}, {'R', 39}, {'H', 25}, {'Y', 20}, {'L', 26}, {'V', 35}, {'W', 12}, {'K', 28}, {'J', 35},
        {'h', 21}, {'A', 36}, {'F', 40}, {'E', 31}, {'C', 36}, {'X', 23}, {'D', 19}, {'U', 35}, {'P', 44},
        {'Q', 40}, {'B', 19}, {'I', 50}, {'N', 20}, {'O', 48}
    };
    for (const auto& [type, length] : table) lengths[u8(type)] = length;
    return lengths;
}

int bookTypeIndex(char type) {
    const char* at = std::strchr(BOOK_TYPES, type);
    return (type != 0 && at) ? static_cast<int>(at - BOOK_TYPES) : -1;
}

// Calls handler(message, length) for each whole message until it returns false, the byte limit
// would be passed or the file ends. Returns the inflated bytes used. A partial message at the
// end of the file is not an error.
template<typename Handler>
u64 forEachMessage(GzReader& reader, u64 maxBytes, Handler handler) {
    std::vector<u8> buffer(BUFFER_SIZE);
    std::size_t have {0}, at {0};
    u64 used {0};

    auto refill = [&]() {
        std::memmove(buffer.data(), buffer.data() + at, have - at);
        have -= at;
        at = 0;
        have += reader.read(buffer.data() + have, buffer.size() - have);
    };

    while (true) {
        if (have - at < 2) {
            refill();
            if (have - at < 2) break;
        }

        u16 length = be16(&buffer[at]);
        if (have - at < 2u + length) {
            refill();
            if (have - at < 2u + length) break;
        }

        if (maxBytes != 0 && used + 2 + length > maxBytes) break;

        const u8* message = &buffer[at + 2];
        at += 2 + length;
        used += 2 + length;

        if (length == 0) continue;
        if (!handler(message, length)) break;
    }

    return used;
}

// --------------------------
// Pass 1: counts and ticks
// --------------------------

struct StockCount {
    std::string name;
    u64 count {0};
    u32 gcdHigh {0}; // of the prices from $1
    u32 gcdAll {0};
};

struct Pass1Output {
    std::vector<StockCount> stocks;
    u64 sourceBytes {0};
    u64 messageBytes {0};
    Sha256Digest digest;
    u64 badLength {0};
};

Pass1Output countStocks(const ItchOptions& options) {
    static const std::array<u16, 256> LENGTHS = messageLengths();

    Pass1Output output;
    output.stocks.resize(LOCATES);

    GzReader reader(options.input);
    output.messageBytes = forEachMessage(reader, options.maxBytes, [&](const u8* m, u16 length) {
        char type = static_cast<char>(m[0]);
        if (LENGTHS[u8(type)] != length) {
            ++output.badLength;
            return true;
        }

        u64 ts = be48(m + 5);
        if (ts >= CLOSE) return false;

        StockCount& stock = output.stocks[be16(m + 1)];
        if (type == 'R') {
            stock.name.assign(reinterpret_cast<const char*>(m + 11), 8);
            while (!stock.name.empty() && stock.name.back() == ' ') stock.name.pop_back();
            return true;
        }

        if (bookTypeIndex(type) < 0) return true;
        if (ts >= OPEN) ++stock.count;

        if (type == 'A' || type == 'F' || type == 'U') {
            u32 price = be32(m + (type == 'U' ? 31 : 32));
            stock.gcdAll = std::gcd(stock.gcdAll, price);
            if (price >= DOLLAR) stock.gcdHigh = std::gcd(stock.gcdHigh, price);
        }
        return true;
    });

    // The digest is of the whole file, also when the messages stop early
    reader.skipRest();
    output.sourceBytes = reader.rawBytes();
    output.digest = reader.rawDigest();
    return output;
}

// Source price units per tick: the gcd of the prices from $1, at most 100 and a divisor of it
// when it is larger; a stock that never reached $1 uses the gcd of all its prices
u32 tickOf(const StockCount& stock) {
    if (stock.gcdHigh != 0)
        return stock.gcdHigh <= MAX_TICK ? stock.gcdHigh : std::gcd(stock.gcdHigh, MAX_TICK);
    return stock.gcdAll != 0 ? stock.gcdAll : 1;
}

std::vector<ItchBookInfo> chooseBooks(const ItchOptions& options, const std::vector<StockCount>& stocks) {
    std::vector<unsigned> locates;

    if (!options.stocks.empty()) {
        for (const std::string& symbol : options.stocks) {
            unsigned found {0};
            for (unsigned locate {0}; locate < LOCATES && !found; ++locate)
                if (stocks[locate].name == symbol) found = locate + 1;
            if (!found)
                throw std::runtime_error("stock " + symbol + " not found in " + options.input);
            locates.push_back(found - 1);
        }
    } else {
        std::vector<unsigned> ranked;
        for (unsigned locate {0}; locate < LOCATES; ++locate)
            if (!stocks[locate].name.empty() && stocks[locate].count > 0) ranked.push_back(locate);
        if (ranked.empty())
            throw std::runtime_error("no stock has book messages in regular hours in " + options.input);

        if (options.median) {
            // Ascending, and the stock where the running total reaches half of all messages
            std::sort(ranked.begin(), ranked.end(), [&](unsigned a, unsigned b) {
                if (stocks[a].count != stocks[b].count) return stocks[a].count < stocks[b].count;
                return a < b;
            });
            u64 total {0};
            for (unsigned locate : ranked) total += stocks[locate].count;

            u64 running {0};
            for (unsigned locate : ranked) {
                running += stocks[locate].count;
                if (running * 2 >= total) {
                    locates.push_back(locate);
                    break;
                }
            }
        } else {
            std::sort(ranked.begin(), ranked.end(), [&](unsigned a, unsigned b) {
                if (stocks[a].count != stocks[b].count) return stocks[a].count > stocks[b].count;
                return a < b;
            });
            ranked.resize(std::min<std::size_t>(options.top, ranked.size()));
            locates = ranked;
        }
    }

    std::vector<ItchBookInfo> books;
    for (unsigned locate : locates) {
        ItchBookInfo info;
        info.symbol = stocks[locate].name;
        info.locate = locate;
        info.sourceTick = static_cast<i32>(tickOf(stocks[locate]));
        info.regularMessages = stocks[locate].count;
        books.push_back(info);
    }
    return books;
}

// --------------------------
// Pass 2: the model
// --------------------------

constexpr u8 SELL = BENCH_FLAG_SELL;
constexpr u8 NEW_ID = BENCH_FLAG_NEW_ID;
constexpr u8 FROM_EXEC = BENCH_FLAG_FROM_EXEC;
constexpr u8 MOVE = BENCH_FLAG_MODIFY_MOVE;

u8 sellFlag(bool sell) {return sell ? SELL : 0;}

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
        explicit FileSink(replay::ReplayWriter& writer) : writer_ {writer} {buffer_.reserve(SNAPSHOT_CHUNK);}

        void snapshot(const bench_record* records, std::size_t count) override {
            writer_.addSnapshot(records, count);
        }

        void timed(const bench_record& record) override {
            buffer_.push_back(record);
            if (buffer_.size() == SNAPSHOT_CHUNK) flush();
        }

        void flush() {
            writer_.addTimed(buffer_.data(), buffer_.size());
            buffer_.clear();
        }
};

enum class Reason {ok, invalid, clip, cross};

struct PreOrder {
    u32 price;
    u32 qty;
    u16 book;
    bool sell;
};

struct Live {
    u64 id;
    u16 book;
};

// An order that never reached the model: its later messages are dropped too
struct Dropped {
    u32 shares;
    u16 book;
    bool clip;
};

struct Member {
    u64 ref;
    u64 id;
    u32 qty;
    i32 price; // of the resting order
    bool isC;
};

// Executions of one stock at one time against one side: what one aggressor did
struct Group {
    bool open {false};
    u64 ts {0};
    bool restingSell {false};
    bool hasC {false};
    std::vector<Member> members;
};

struct Book {
    FifoBook model;
    Group group;
    i32 bestLow {INT32_MAX};
    i32 bestHigh {0};
};

class Replayer {
    private:
        std::vector<ItchBookInfo>& infos_;
        std::vector<Book> books_;
        std::vector<i32> bookOf_;
        Sink* sink_;
        FlowStats* flow_;
        ItchCounts counts_;

        bool snapshotDone_ {false};
        std::unordered_map<u64, PreOrder> pre_;
        std::unordered_map<u64, Live> live_;
        std::unordered_map<u64, Dropped> dropped_;
        std::vector<bench_record> snapshot_;
        std::vector<bench_checkpoint> checkpoints_;
        u64 timedCount_ {0};
        u64 checksum_ {0};
        u64 peakLive_ {0};

        std::vector<Member> merged_;
        std::vector<Fill> expected_;
        std::vector<Fill> fills_;

        static bool toTick(u32 raw, u32 tick, bool sell, i32& price, bool& offTick);
        Reason check(u16 b, bool sell, u32 raw, u32 qty, i32& price);
        void drop(u64 ref, u16 b, u32 shares, Reason reason);
        bool handleDropped(char type, const u8* m, u64 ref);

        void preOpen(const u8* m, char type, u16 b);
        void takeSnapshot();

        void emit(u16 b, u8 op, u8 flags, i32 price, u32 qty, u32 aux, u64 id, u64 checksumTerm);
        void done(u16 b);
        void notePeak() {peakLive_ = std::max<u64>(peakLive_, live_.size());}

        void flowAdd(Book& book, bool sell, i32 price, bool joins);
        void flowRemove(Book& book, Removal kind, const OrderInfo& info, bool whole);
        void flowReplace(Book& book, const OrderInfo& old, i32 newPrice);

        void onAdd(const u8* m, u16 b);
        void onDelete(const u8* m, u16 b);
        void onCancelShares(const u8* m, u16 b);
        void onReplace(const u8* m, u16 b);
        void onExecution(const u8* m, char type, u16 b);

        void applyFill(Book& book, u64 ref, u64 id, u32 qty);
        void fallback(u16 b, const Member& member, bool fromE);
        void flushGroup(u16 b);

    public:
        Replayer(std::vector<ItchBookInfo>& infos, Sink* sink, FlowStats* flow);

        // False when the message is at or after 16:00: nothing after it is wanted
        bool message(const u8* m);
        void finish();

        const ItchCounts& counts() const {return counts_;}
        const std::vector<bench_checkpoint>& checkpoints() const {return checkpoints_;}
        u64 timedCount() const {return timedCount_;}
        u64 checksum() const {return checksum_;}
        u64 peakLive() const {return peakLive_;}
        i32 bestLow(std::size_t b) const {return books_[b].bestLow;}
        i32 bestHigh(std::size_t b) const {return books_[b].bestHigh;}
};

Replayer::Replayer(std::vector<ItchBookInfo>& infos, Sink* sink, FlowStats* flow)
    : infos_ {infos}, books_(infos.size()), bookOf_(LOCATES, -1), sink_ {sink}, flow_ {flow}
{
    if (infos.size() > UINT16_MAX)
        throw std::runtime_error("too many books for the replay format");

    for (std::size_t b {0}; b < infos.size(); ++b) {
        bookOf_[infos[b].locate] = static_cast<i32>(b);
        infos[b].minPrice = INT32_MAX;
        infos[b].maxPrice = 0;
        infos[b].snapshotRecords = 0;
        infos[b].timedRecords = 0;
        infos[b].regular = {};
    }
}

// Reference ticks to book ticks: off-tick prices go away from the touch (a buy down, a sell up)
bool Replayer::toTick(u32 raw, u32 tick, bool sell, i32& price, bool& offTick) {
    u64 ticks = raw / tick;
    offTick = raw % tick != 0;
    if (offTick && sell) ++ticks;
    if (ticks < 1) ticks = 1;
    if (ticks > static_cast<u64>(INT32_MAX)) return false;

    price = static_cast<i32>(ticks);
    return true;
}

Reason Replayer::check(u16 b, bool sell, u32 raw, u32 qty, i32& price) {
    const ItchBookInfo& info = infos_[b];
    bool offTick {false};

    if (qty == 0 || !toTick(raw, static_cast<u32>(info.sourceTick), sell, price, offTick)) return Reason::invalid;
    if (offTick) ++counts_.offTick;

    if (info.clipHigh > 0 && (price < info.clipLow || price > info.clipHigh)) return Reason::clip;
    if (books_[b].model.crosses(sell, price)) return Reason::cross;
    return Reason::ok;
}

void Replayer::drop(u64 ref, u16 b, u32 shares, Reason reason) {
    bool clip = reason == Reason::clip;
    ++(clip ? counts_.clipDroppedOrders : counts_.droppedOrders);
    if (shares > 0) dropped_[ref] = {shares, b, clip};
}

// A message about an order that was dropped: it is dropped too, and the order is followed to its end
bool Replayer::handleDropped(char type, const u8* m, u64 ref) {
    auto it = dropped_.find(ref);
    if (it == dropped_.end()) return false;

    Dropped& entry = it->second;
    ++(entry.clip ? counts_.clipDroppedMessages : counts_.droppedMessages);

    if (type == 'D') {
        dropped_.erase(it);
    } else if (type == 'U') {
        Dropped next {be32(m + 27), entry.book, entry.clip};
        dropped_.erase(it);
        if (next.shares > 0) dropped_[be64(m + 19)] = next;
    } else {
        u32 taken = be32(m + 19);
        if (taken >= entry.shares) dropped_.erase(it);
        else entry.shares -= taken;
    }
    return true;
}

// --------------------------
// Before the open
// --------------------------

// Only the live orders are kept: their queue order is rebuilt from the references at 9:30
void Replayer::preOpen(const u8* m, char type, u16 b) {
    switch (type) {
    case 'A': case 'F':
        pre_[be64(m + 11)] = {be32(m + 32), be32(m + 20), b, m[19] == 'S'};
        break;
    case 'D':
        if (pre_.erase(be64(m + 11)) == 0) ++counts_.unknownRef;
        break;
    case 'X': case 'E': case 'C': {
        auto it = pre_.find(be64(m + 11));
        if (it == pre_.end()) {
            ++counts_.unknownRef;
            break;
        }
        u32 taken = be32(m + 19);
        if (taken >= it->second.qty) pre_.erase(it);
        else it->second.qty -= taken;
        break;
    }
    case 'U': {
        auto it = pre_.find(be64(m + 11));
        if (it == pre_.end()) {
            ++counts_.unknownRef;
            break;
        }
        PreOrder next {be32(m + 31), be32(m + 27), b, it->second.sell};
        pre_.erase(it);
        pre_[be64(m + 19)] = next;
        break;
    }
    default:
        break;
    }
}

// The orders alive at the open go in as ADDs in the order of their references, which is the order
// of their queues. A crossing one is dropped like any other.
void Replayer::takeSnapshot() {
    snapshotDone_ = true;

    std::vector<std::pair<u64, PreOrder>> orders(pre_.begin(), pre_.end());
    std::unordered_map<u64, PreOrder>().swap(pre_);
    std::sort(orders.begin(), orders.end(), [](const auto& a, const auto& b) {return a.first < b.first;});

    for (const auto& [ref, order] : orders) {
        i32 price;
        Reason reason = check(order.book, order.sell, order.price, order.qty, price);
        if (reason != Reason::ok) {
            if (reason == Reason::cross) ++counts_.snapshotDropped;
            drop(ref, order.book, order.qty, reason);
            continue;
        }

        u64 id = books_[order.book].model.add(order.sell, price, order.qty);
        live_[ref] = {id, order.book};
        notePeak();

        snapshot_.push_back({BENCH_OP_ADD, static_cast<u8>(NEW_ID | sellFlag(order.sell)), order.book, price, order.qty, 0, id});
        ItchBookInfo& info = infos_[order.book];
        ++info.snapshotRecords;
        info.minPrice = std::min(info.minPrice, price);
        info.maxPrice = std::max(info.maxPrice, price);
    }
    counts_.snapshotOrders = snapshot_.size();

    if (sink_) sink_->snapshot(snapshot_.data(), snapshot_.size());
    std::vector<bench_record>().swap(snapshot_);

    // The best prices at the open count for the range of the day
    for (std::size_t b {0}; b < books_.size(); ++b) {
        BookState state = books_[b].model.state();
        if (flow_) flow_->start(b, state);
        if (state.bestBid) {
            books_[b].bestLow = std::min(books_[b].bestLow, state.bestBid);
            books_[b].bestHigh = std::max(books_[b].bestHigh, state.bestBid);
        }
        if (state.bestAsk) {
            books_[b].bestLow = std::min(books_[b].bestLow, state.bestAsk);
            books_[b].bestHigh = std::max(books_[b].bestHigh, state.bestAsk);
        }
    }
}

// --------------------------
// Records and statistics
// --------------------------

void Replayer::emit(u16 b, u8 op, u8 flags, i32 price, u32 qty, u32 aux, u64 id, u64 checksumTerm) {
    ItchBookInfo& info = infos_[b];
    ++info.timedRecords;
    info.minPrice = std::min(info.minPrice, price);
    info.maxPrice = std::max(info.maxPrice, price);
    checksum_ += checksumTerm;

    if (sink_) {
        sink_->timed({op, flags, b, price, qty, aux, id});

        // The state of the book of this record, after it
        if ((timedCount_ + 1) % replay::CHECKPOINT_EVERY == 0) {
            BookState state = books_[b].model.state();
            bench_checkpoint checkpoint {};
            checkpoint.record = timedCount_;
            checkpoint.book = b;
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

// After each source message that reached the model
void Replayer::done(u16 b) {
    Book& book = books_[b];
    BookState state = book.model.state();

    if (state.bestBid) {
        book.bestLow = std::min(book.bestLow, state.bestBid);
        book.bestHigh = std::max(book.bestHigh, state.bestBid);
    }
    if (state.bestAsk) {
        book.bestLow = std::min(book.bestLow, state.bestAsk);
        book.bestHigh = std::max(book.bestHigh, state.bestAsk);
    }
    if (flow_) flow_->message(b, state);
}

void Replayer::flowAdd(Book& book, bool sell, i32 price, bool joins) {
    if (flow_) flow_->add(sell, price, book.model.bestPrice(sell), joins);
}

// The order is about to leave the book or shrink; whole says it leaves
void Replayer::flowRemove(Book& book, Removal kind, const OrderInfo& info, bool whole) {
    if (!flow_) return;

    bool empties = whole && book.model.ordersAt(info.sell, info.price) == 1;
    flow_->remove(kind, info.sell, info.price, book.model.bestPrice(info.sell), empties);
}

// A replace is a removal and an add, whichever records it becomes. Called before the model changes.
void Replayer::flowReplace(Book& book, const OrderInfo& old, i32 newPrice) {
    if (!flow_) return;

    bool alone = book.model.ordersAt(old.sell, old.price) == 1;
    flow_->remove(Removal::modifyAway, old.sell, old.price, book.model.bestPrice(old.sell), alone);

    // The add sees the book without the old order
    i32 bestAfter = alone ? book.model.bestWithout(old.sell, old.price) : book.model.bestPrice(old.sell);
    u32 atNew = book.model.ordersAt(old.sell, newPrice) - (newPrice == old.price ? 1 : 0);
    flow_->add(old.sell, newPrice, bestAfter, atNew > 0);
}

// --------------------------
// Messages
// --------------------------

bool Replayer::message(const u8* m) {
    char type = static_cast<char>(m[0]);
    u64 ts = be48(m + 5);
    if (ts >= CLOSE) return false;

    if (!snapshotDone_ && ts >= OPEN) takeSnapshot();

    i32 b = bookOf_[be16(m + 1)];
    if (b < 0) return true;

    if (!snapshotDone_) {
        preOpen(m, type, static_cast<u16>(b));
        return true;
    }

    int kind = bookTypeIndex(type);
    if (kind < 0) {
        ++counts_.skipped[type];
        return true;
    }
    ++infos_[b].regular[kind];

    u16 book = static_cast<u16>(b);
    if (type == 'E' || type == 'C') {
        onExecution(m, type, book);
        return true;
    }

    // Anything else ends the executions that were waiting
    flushGroup(book);
    switch (type) {
    case 'A': case 'F': onAdd(m, book); break;
    case 'D': onDelete(m, book); break;
    case 'X': onCancelShares(m, book); break;
    case 'U': onReplace(m, book); break;
    }
    return true;
}

void Replayer::onAdd(const u8* m, u16 b) {
    u64 ref = be64(m + 11);
    bool sell = m[19] == 'S';
    u32 shares = be32(m + 20);
    Book& book = books_[b];

    i32 price;
    Reason reason = check(b, sell, be32(m + 32), shares, price);
    if (reason != Reason::ok) {
        drop(ref, b, shares, reason);
        return;
    }

    flowAdd(book, sell, price, book.model.ordersAt(sell, price) > 0);
    u64 id = book.model.add(sell, price, shares);
    live_[ref] = {id, b};
    notePeak();

    emit(b, BENCH_OP_ADD, NEW_ID | sellFlag(sell), price, shares, 0, id, id);
    ++counts_.add;
    done(b);
}

void Replayer::onDelete(const u8* m, u16 b) {
    u64 ref = be64(m + 11);
    auto it = live_.find(ref);
    if (it == live_.end()) {
        if (!handleDropped('D', m, ref)) ++counts_.unknownRef;
        return;
    }

    Book& book = books_[b];
    u64 id = it->second.id;
    OrderInfo info;
    book.model.find(id, info);

    flowRemove(book, Removal::cancel, info, true);
    book.model.remove(id);
    live_.erase(it);

    emit(b, BENCH_OP_CANCEL, sellFlag(info.sell), info.price, info.qty, 0, id, 0);
    ++counts_.cancel;
    done(b);
}

void Replayer::onCancelShares(const u8* m, u16 b) {
    u64 ref = be64(m + 11);
    auto it = live_.find(ref);
    if (it == live_.end()) {
        if (!handleDropped('X', m, ref)) ++counts_.unknownRef;
        return;
    }

    Book& book = books_[b];
    u64 id = it->second.id;
    OrderInfo info;
    book.model.find(id, info);

    u32 taken = be32(m + 19);
    if (taken >= info.qty) {
        flowRemove(book, Removal::cancel, info, true);
        book.model.remove(id);
        live_.erase(it);

        emit(b, BENCH_OP_CANCEL, sellFlag(info.sell), info.price, info.qty, 0, id, 0);
        ++counts_.xCancel;
    } else {
        u32 left = info.qty - taken;
        flowRemove(book, Removal::cancel, info, false);
        book.model.reduce(id, left);

        emit(b, BENCH_OP_MODIFY, sellFlag(info.sell), info.price, left, 0, id, id);
        ++counts_.xModify;
    }
    done(b);
}

void Replayer::onReplace(const u8* m, u16 b) {
    u64 oldRef = be64(m + 11);
    u64 newRef = be64(m + 19);
    u32 shares = be32(m + 27);
    u32 raw = be32(m + 31);

    auto it = live_.find(oldRef);
    if (it == live_.end()) {
        if (!handleDropped('U', m, oldRef)) ++counts_.unknownRef;
        return;
    }

    Book& book = books_[b];
    u64 oldID = it->second.id;
    OrderInfo old;
    book.model.find(oldID, old);

    i32 price;
    Reason reason = check(b, old.sell, raw, shares, price);

    // The new order cannot rest: the old one goes and the new reference is dropped
    if (reason != Reason::ok) {
        flowRemove(book, Removal::cancel, old, true);
        book.model.remove(oldID);
        live_.erase(it);

        emit(b, BENCH_OP_CANCEL, sellFlag(old.sell), old.price, old.qty, 0, oldID, 0);
        drop(newRef, b, shares, reason);
        ++counts_.uCancelOnly;
        done(b);
        return;
    }

    u64 newID;
    bool moves = price != old.price || shares > old.qty;
    flowReplace(book, old, price);

    if (moves) {
        newID = book.model.modify(oldID, price, shares);
        emit(b, BENCH_OP_MODIFY, NEW_ID | MOVE | sellFlag(old.sell), price, shares, 0, oldID, newID);
        ++counts_.uMove;
    } else if (book.model.isTail(oldID)) {
        // Same price and not more shares: the order keeps its place, which is the last
        newID = book.model.modify(oldID, price, shares);
        emit(b, BENCH_OP_MODIFY, sellFlag(old.sell), price, shares, 0, oldID, newID);
        ++counts_.uKeep;
    } else {
        // The engine would keep the place, Nasdaq does not
        book.model.remove(oldID);
        emit(b, BENCH_OP_CANCEL, sellFlag(old.sell), old.price, old.qty, 0, oldID, 0);

        newID = book.model.add(old.sell, price, shares);
        emit(b, BENCH_OP_ADD, NEW_ID | sellFlag(old.sell), price, shares, 0, newID, newID);
        ++counts_.uCancelAdd;
    }

    live_.erase(it);
    live_[newRef] = {newID, b};
    done(b);
}

// --------------------------
// Executions
// --------------------------

void Replayer::onExecution(const u8* m, char type, u16 b) {
    u64 ref = be64(m + 11);
    u32 shares = be32(m + 19);
    bool isC = type == 'C';
    bool printable = isC && m[31] == 'Y';
    u64 ts = be48(m + 5);
    Book& book = books_[b];

    auto it = live_.find(ref);
    if (it == live_.end()) {
        if (!handleDropped(type, m, ref)) ++counts_.unknownRef;
        return;
    }

    OrderInfo info;
    book.model.find(it->second.id, info);

    // The group in the making goes first when this execution is not part of it
    Group& group = book.group;
    bool continues = printable || !isC;
    continues = continues && group.open && group.ts == ts && group.restingSell == info.sell;
    if (!continues) {
        flushGroup(b);

        // The group may have taken the order whole
        it = live_.find(ref);
        if (it == live_.end()) {
            ++counts_.unknownRef;
            return;
        }
        book.model.find(it->second.id, info);
    }

    u64 id = it->second.id;

    if (isC && !printable) {
        Member member {ref, id, std::min(shares, info.qty), info.price, true};
        if (member.qty == 0) {
            ++counts_.zeroQuantity;
            return;
        }
        ++counts_.cNonprint;
        fallback(b, member, false);
        done(b);
        return;
    }

    if (!continues) {
        group.open = true;
        group.ts = ts;
        group.restingSell = info.sell;
        group.hasC = false;
    }

    // Earlier members of the group may already have taken some of this order
    u32 available = info.qty;
    for (const Member& earlier : group.members)
        if (earlier.id == id) available -= earlier.qty;

    u32 qty = std::min(shares, available);
    if (qty == 0) {
        ++counts_.zeroQuantity;
        return;
    }

    group.members.push_back({ref, id, qty, info.price, isC});
    if (isC) group.hasC = true;
}

// Takes qty off the order in the model; the order leaves when it is all taken
void Replayer::applyFill(Book& book, u64 ref, u64 id, u32 qty) {
    OrderInfo info;
    book.model.find(id, info);

    bool whole = qty >= info.qty;
    flowRemove(book, Removal::fill, info, whole);

    if (whole) {
        book.model.remove(id);
        live_.erase(ref);
    } else {
        book.model.reduce(id, info.qty - qty);
    }
}

// An execution that cannot be an IOC: the order is cancelled or shrunk
void Replayer::fallback(u16 b, const Member& member, bool fromE) {
    Book& book = books_[b];
    OrderInfo info;
    book.model.find(member.id, info);

    u32 left = info.qty - member.qty;
    applyFill(book, member.ref, member.id, member.qty);

    if (left == 0) {
        emit(b, BENCH_OP_CANCEL, FROM_EXEC | sellFlag(info.sell), info.price, info.qty, 0, member.id, 0);
        if (fromE) ++counts_.execFallbackCancel;
    } else {
        emit(b, BENCH_OP_MODIFY, FROM_EXEC | sellFlag(info.sell), info.price, left, 0, member.id, member.id);
        if (fromE) ++counts_.execFallbackModify;
    }
}

void Replayer::flushGroup(u16 b) {
    Book& book = books_[b];
    Group& group = book.group;
    if (!group.open) return;
    group.open = false;

    // The members that hit the same order one after the other are one fill
    merged_.clear();
    for (const Member& member : group.members) {
        if (!merged_.empty() && merged_.back().id == member.id) merged_.back().qty += member.qty;
        else merged_.push_back(member);
    }

    u32 levels {0}, orders = static_cast<u32>(merged_.size());
    for (std::size_t i {0}; i < merged_.size(); ++i)
        if (i == 0 || merged_[i].price != merged_[i - 1].price) ++levels;

    // One IOC when the engine, matching it, would take exactly these orders in this order
    bool grouped {false};
    if (!group.hasC) {
        bool aggressorSell = !group.restingSell;
        u32 total {0};
        expected_.clear();
        for (const Member& fill : merged_) {
            expected_.push_back({fill.id, fill.qty});
            total += fill.qty;
        }
        i32 limit = merged_.back().price;

        if (book.model.simulateIoc(aggressorSell, limit, total, fills_) == total && fills_ == expected_) {
            for (const Member& fill : merged_) applyFill(book, fill.ref, fill.id, fill.qty);
            u64 id = book.model.consumeID();

            emit(b, BENCH_OP_IOC, NEW_ID | FROM_EXEC | sellFlag(aggressorSell), limit, total, total, id, id + total);
            ++counts_.iocGroups;
            counts_.iocGroupFills += orders;
            for (std::size_t i {0}; i < group.members.size(); ++i) done(b);
            grouped = true;
        }
    }

    if (!grouped) {
        for (const Member& member : group.members) {
            OrderInfo info;
            book.model.find(member.id, info);

            if (member.isC) {
                ++counts_.cPrint;
                fallback(b, member, false);
            } else if (book.model.isHeadOfBest(member.id)) {
                // The IOC of the other side, at this price, takes the head of the best level
                bool aggressorSell = !info.sell;
                applyFill(book, member.ref, member.id, member.qty);
                u64 id = book.model.consumeID();
                emit(b, BENCH_OP_IOC, NEW_ID | FROM_EXEC | sellFlag(aggressorSell), info.price, member.qty, member.qty, id, id + member.qty);
                ++counts_.iocFill;
            } else {
                ++counts_.execNotEngineHead;
                fallback(b, member, true);
            }
            done(b);
        }
    }

    if (flow_) flow_->group(levels, orders);
    group.members.clear();
}

void Replayer::finish() {
    for (std::size_t b {0}; b < books_.size() && snapshotDone_; ++b)
        flushGroup(static_cast<u16>(b));

    // A file that ends before the open still has its snapshot
    if (!snapshotDone_) takeSnapshot();
}

// --------------------------
// Running the passes
// --------------------------

// Feeds the file to the replayer; returns the inflated bytes used
u64 replayFile(const ItchOptions& options, Replayer& replayer) {
    static const std::array<u16, 256> LENGTHS = messageLengths();

    GzReader reader(options.input, false);
    u64 used = forEachMessage(reader, options.maxBytes, [&](const u8* m, u16 length) {
        if (LENGTHS[m[0]] != length) return true;
        return replayer.message(m);
    });
    replayer.finish();
    return used;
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

std::string baseName(const std::string& path) {
    std::size_t slash = path.find_last_of('/');
    return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

// The file name, or its end when it does not fit the header
std::string fitName(const std::string& text, std::size_t size) {
    return (text.size() < size) ? text : text.substr(text.size() - (size - 1));
}

std::string streamName(const ItchOptions& options, const std::vector<ItchBookInfo>& books) {
    if (options.median) return "median";
    if (options.top > 0) return "top" + std::to_string(options.top);

    std::string name;
    for (const ItchBookInfo& book : books) name += (name.empty() ? "" : ",") + book.symbol;
    return name.substr(0, 31);
}

void writeSidecar(const std::string& path, const ItchOptions& options, const ItchResult& result,
        const FlowStats& flow) {
    const ItchCounts& c = result.counts;
    std::ostringstream out;

    out << "{\n  \"source\": {\"name\": " << jsonString(baseName(options.input)) << ", \"bytes\": " << result.sourceBytes
        << ", \"sha256\": \"" << result.sha256 << "\", \"inflated_bytes_read\": " << result.messageBytes
        << ", \"max_bytes\": " << options.maxBytes << "},\n";
    out << "  \"clip_band\": " << options.clipBand << ",\n";
    out << "  \"records\": {\"snapshot\": " << result.snapshotRecords << ", \"timed\": " << result.timedRecords
        << ", \"checkpoints\": " << result.checkpoints << ", \"checksum\": " << result.checksum << "},\n";
    out << "  \"peak_live_orders\": " << result.peakLive << ",\n";

    out << "  \"books\": [";
    for (std::size_t i {0}; i < result.books.size(); ++i) {
        const ItchBookInfo& book = result.books[i];
        out << (i ? ",\n    " : "\n    ") << "{\"symbol\": " << jsonString(book.symbol) << ", \"locate\": " << book.locate
            << ", \"source_tick\": " << book.sourceTick << ", \"min_price\": " << book.minPrice
            << ", \"max_price\": " << book.maxPrice << ", \"band\": " << (std::int64_t {book.maxPrice} - book.minPrice + 1)
            << ", \"clip_low\": " << book.clipLow << ", \"clip_high\": " << book.clipHigh
            << ", \"snapshot_records\": " << book.snapshotRecords << ", \"timed_records\": " << book.timedRecords
            << ", \"regular_messages\": {";
        for (std::size_t k {0}; k < 7; ++k)
            out << (k ? ", " : "") << '"' << BOOK_TYPES[k] << "\": " << book.regular[k];
        out << "}}";
    }
    out << "\n  ],\n";

    out << "  \"regular_messages\": {";
    for (std::size_t k {0}; k < 7; ++k)
        out << (k ? ", " : "") << '"' << BOOK_TYPES[k] << "\": " << c.regular[k];
    out << "},\n";

    out << "  \"skipped\": {";
    bool first {true};
    for (const auto& [type, count] : c.skipped) {
        out << (first ? "" : ", ") << '"' << type << "\": " << count;
        first = false;
    }
    out << "},\n";

    out << "  \"counts\": {"
        << "\"add\": " << c.add << ", \"cancel\": " << c.cancel << ", \"x_modify\": " << c.xModify
        << ", \"x_cancel\": " << c.xCancel << ", \"u_move\": " << c.uMove << ", \"u_keep\": " << c.uKeep
        << ", \"u_cancel_add\": " << c.uCancelAdd << ", \"u_cancel_only\": " << c.uCancelOnly
        << ", \"ioc_groups\": " << c.iocGroups << ", \"ioc_group_fills\": " << c.iocGroupFills
        << ", \"ioc_fill\": " << c.iocFill << ", \"exec_fallback_modify\": " << c.execFallbackModify
        << ", \"exec_fallback_cancel\": " << c.execFallbackCancel << ", \"exec_not_engine_head\": " << c.execNotEngineHead
        << ", \"c_print\": " << c.cPrint << ", \"c_nonprint\": " << c.cNonprint
        << ", \"dropped_orders\": " << c.droppedOrders << ", \"dropped_messages\": " << c.droppedMessages
        << ", \"clip_dropped_orders\": " << c.clipDroppedOrders << ", \"clip_dropped_messages\": " << c.clipDroppedMessages
        << ", \"off_tick\": " << c.offTick << ", \"snapshot_orders\": " << c.snapshotOrders
        << ", \"snapshot_dropped\": " << c.snapshotDropped << ", \"unknown_ref\": " << c.unknownRef
        << ", \"zero_quantity\": " << c.zeroQuantity << ", \"bad_length\": " << c.badLength << "},\n";

    out << "  \"flow\": " << flow.toJson() << ",\n";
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

// The band of N prices, centred on the middle of the day's range of the best prices
void setBands(const ItchOptions& options, const Replayer& scan, std::vector<ItchBookInfo>& books) {
    for (std::size_t b {0}; b < books.size(); ++b) {
        i64 low = scan.bestLow(b), high = scan.bestHigh(b);
        if (high == 0) continue;

        i64 middle = (low + high) / 2;
        i64 bandLow = std::max<i64>(1, middle - options.clipBand / 2);
        books[b].clipLow = bandLow;
        books[b].clipHigh = std::min<i64>(INT32_MAX, bandLow + options.clipBand - 1);
    }
}

}

// --------------------------
// Verify
// --------------------------

bool verifyReplay(const std::string& path, std::string& message) {
    try {
        replay::ReplayReader reader(path);
        const auto& entries = reader.books();

        std::vector<orderbook::OrderBook> books;
        books.reserve(entries.size());
        for (const bench_book_entry& entry : entries) {
            orderbook::BookConfig config;
            config.tickSize = 1;
            config.minPrice = entry.min_price;
            config.maxPrice = entry.max_price;
            books.emplace_back(config);
        }

        std::vector<u64> nextID(entries.size(), 1);
        std::vector<bench_record> chunk(SNAPSHOT_CHUNK);
        u64 checksum {0};
        u64 index {0};
        std::size_t nextCheckpoint {0};
        bool timed {false};
        const auto& checkpoints = reader.checkpoints();

        auto fail = [&](const std::string& text) {
            message = (timed ? "timed record " : "snapshot record ") + std::to_string(index) + ": " + text;
            return false;
        };

        auto apply = [&](const bench_record& record) {
            if (record.book >= books.size()) return fail("book out of range");
            orderbook::OrderBook& book = books[record.book];
            orderbook::OwnerID owner = static_cast<orderbook::OwnerID>(record.id);
            orderbook::Side side = (record.flags & BENCH_FLAG_SELL) ? orderbook::Side::sell : orderbook::Side::buy;

            u64 term {0};
            if (record.op == BENCH_OP_ADD || record.op == BENCH_OP_IOC) {
                auto type = (record.op == BENCH_OP_ADD) ? orderbook::OrderType::GTC : orderbook::OrderType::IOC;
                orderbook::OrderResult result = book.addOrder(owner, type, side, record.price, record.qty);

                u64 filled {0};
                for (const orderbook::Trade& trade : result.trades) filled += trade.quantity;

                if (result.orderID != record.id || record.id != nextID[record.book]++)
                    return fail("the ID is " + std::to_string(result.orderID) + ", the record says " + std::to_string(record.id));
                if (filled != record.aux)
                    return fail("filled " + std::to_string(filled) + ", the record says " + std::to_string(record.aux));
                term = result.orderID + filled;
            } else if (record.op == BENCH_OP_CANCEL) {
                if (book.getOrder(record.id) == nullptr) return fail("cancel of an order that is not there");
                book.cancelOrder(record.id);
            } else if (record.op == BENCH_OP_MODIFY) {
                orderbook::OrderResult result = book.modifyOrder(record.id, record.price, record.qty);
                if (result.rejectReason == orderbook::RejectReason::unknownOrder)
                    return fail("modify of an order that is not there");
                if (result.state == orderbook::OrderState::rejected) return fail("modify rejected");

                u64 expected = (record.flags & BENCH_FLAG_NEW_ID) ? nextID[record.book]++ : record.id;
                u64 filled {0};
                for (const orderbook::Trade& trade : result.trades) filled += trade.quantity;

                if (result.orderID != expected)
                    return fail("the ID is " + std::to_string(result.orderID) + ", expected " + std::to_string(expected));
                if (filled != 0) return fail("a modify traded");
                term = result.orderID;
            } else {
                return fail("unknown op");
            }

            if (timed) checksum += term;
            return true;
        };

        std::size_t count;
        while ((count = reader.readSnapshot(chunk.data(), chunk.size())) > 0) {
            for (std::size_t i {0}; i < count; ++i, ++index)
                if (!apply(chunk[i])) return false;
        }

        timed = true;
        index = 0;
        while ((count = reader.readTimed(chunk.data(), chunk.size())) > 0) {
            for (std::size_t i {0}; i < count; ++i, ++index) {
                if (!apply(chunk[i])) return false;

                if (nextCheckpoint < checkpoints.size() && checkpoints[nextCheckpoint].record == index) {
                    const bench_checkpoint& checkpoint = checkpoints[nextCheckpoint++];
                    const orderbook::OrderBook& book = books[chunk[i].book];

                    const orderbook::Order* bid = book.getBestBid();
                    const orderbook::Order* ask = book.getBestAsk();
                    i32 bestBid = bid ? bid->getPrice() : 0;
                    i32 bestAsk = ask ? ask->getPrice() : 0;
                    u32 bidQty = bid ? book.getLevelQuantity(orderbook::Side::buy, bestBid) : 0;
                    u32 askQty = ask ? book.getLevelQuantity(orderbook::Side::sell, bestAsk) : 0;

                    if (checkpoint.book != chunk[i].book || checkpoint.best_bid != bestBid || checkpoint.best_ask != bestAsk
                            || checkpoint.bid_qty != bidQty || checkpoint.ask_qty != askQty
                            || checkpoint.resting != book.size())
                        return fail("checkpoint " + std::to_string(nextCheckpoint - 1) + " differs from the engine");
                }
            }
        }

        if (nextCheckpoint != checkpoints.size()) {
            message = "checkpoints after the last record";
            return false;
        }
        if (checksum != reader.expectedChecksum()) {
            message = "checksum " + std::to_string(checksum) + ", the file says " + std::to_string(reader.expectedChecksum());
            return false;
        }
        return true;
    } catch (const std::exception& error) {
        message = error.what();
        return false;
    }
}

// --------------------------
// Run
// --------------------------

int runItch(const ItchOptions& options, ItchResult* output) {
    auto started = std::chrono::steady_clock::now();
    ItchResult result;

    try {
        Pass1Output counted = countStocks(options);
        result.books = chooseBooks(options, counted.stocks);
        result.sourceBytes = counted.sourceBytes;
        result.messageBytes = counted.messageBytes;
        result.sha256 = Sha256::toHex(counted.digest);
        result.counts.badLength = counted.badLength;

        std::fprintf(stderr, "pass 1: %zu books, %llu bytes read\n", result.books.size(),
                static_cast<unsigned long long>(counted.messageBytes));

        // The range of the best prices needs the model, so the band comes from a pass of its own
        if (options.clipBand > 0) {
            std::vector<ItchBookInfo> scratch = result.books;
            Replayer scan(scratch, nullptr, nullptr);
            replayFile(options, scan);
            setBands(options, scan, result.books);
            std::fprintf(stderr, "clip pass done\n");
        }

        replay::Header header = replay::makeHeader(replay::itch);
        header.books = static_cast<u32>(result.books.size());
        header.sourceSize = result.sourceBytes;
        std::memcpy(header.sourceSha256, counted.digest.data(), counted.digest.size());
        replay::setName(header.sourceName, sizeof header.sourceName, fitName(baseName(options.input), sizeof header.sourceName));
        replay::setName(header.streamName, sizeof header.streamName, streamName(options, result.books));

        replay::ReplayWriter writer(options.out, header);
        FileSink sink(writer);
        FlowStats flow(result.books.size());
        Replayer replayer(result.books, &sink, &flow);
        replayFile(options, replayer);
        sink.flush();

        std::vector<bench_book_entry> entries(result.books.size());
        for (std::size_t b {0}; b < result.books.size(); ++b) {
            ItchBookInfo& info = result.books[b];
            if (info.minPrice > info.maxPrice) info.minPrice = info.maxPrice = 1;

            bench_book_entry& entry = entries[b];
            std::strncpy(entry.symbol, info.symbol.c_str(), sizeof entry.symbol - 1);
            entry.source_tick = info.sourceTick;
            entry.min_price = info.minPrice;
            entry.max_price = info.maxPrice;
            entry.snapshot_records = info.snapshotRecords;
            entry.timed_records = info.timedRecords;
        }
        writer.finish(entries, replayer.checkpoints(), replayer.checksum());

        ItchCounts counts = replayer.counts();
        counts.badLength = result.counts.badLength;
        for (const ItchBookInfo& info : result.books)
            for (std::size_t k {0}; k < 7; ++k) counts.regular[k] += info.regular[k];
        result.counts = counts;
        result.timedRecords = replayer.timedCount();
        result.snapshotRecords = counts.snapshotOrders;
        result.checkpoints = replayer.checkpoints().size();
        result.checksum = replayer.checksum();
        result.peakLive = replayer.peakLive();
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
