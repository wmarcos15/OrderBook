#include "replay.hpp"

#include "adapter.hpp"
#include "platform.hpp"

#ifdef ORDERBOOK_BENCH_COUNTERS
#include "orderbook/detail/bench_counters.hpp"
#endif

#include <algorithm>
#include <cstdio>
#include <exception>
#include <memory>
#include <string>
#include <vector>

namespace bench {
namespace {

constexpr std::uint64_t DEFAULT_OPS_PER_SAMPLE = 1'000'000;
constexpr std::uint32_t DEFAULT_STRIDE = 64;
constexpr std::uint64_t DEFAULT_LATENCY_MAX_OPS = 67'108'864;
constexpr std::size_t OVERHEAD_PAIRS = 1'001;

// Ends a pass with a status and a text for the driver
struct Stop {
    int status;
    std::string text;
};

Stop engineStop(const char* section, std::uint64_t index, const char* what) {
    return {BENCH_ENGINE_THREW, std::string("the engine threw at ") + section + " " + std::to_string(index) + ": " + what};
}

// What one record did. A cancel and a modify of an unknown order leave id and filled at zero.
struct Applied {
    std::uint64_t id;
    std::uint64_t filled;
    std::uint32_t trades;
    bool found;
};

// The owner is the low half of the ID, so it is distinct per order and self-trade prevention never fires
[[gnu::always_inline]] inline Applied apply(Book& book, const bench_record& rec) {
    switch (rec.op) {
        case BENCH_OP_ADD:
        case BENCH_OP_IOC: {
            AddResult result = book.add(static_cast<std::uint32_t>(rec.id), rec.op == BENCH_OP_IOC,
                    (rec.flags & BENCH_FLAG_SELL) != 0, rec.price, rec.qty);
            return {result.id, result.filled, result.trades, true};
        }
        case BENCH_OP_CANCEL:
            book.cancel(rec.id);
            return {0, 0, 0, true};
        case BENCH_OP_MODIFY: {
            AddResult result;
            bool found = book.modify(rec.id, rec.price, rec.qty, result);
            return {result.id, result.filled, result.trades, found};
        }
        default:
            return {0, 0, 0, false};
    }
}

inline std::uint8_t kindOf(const bench_record& rec) {
    switch (rec.op) {
        case BENCH_OP_ADD: return BENCH_KIND_ADD;
        case BENCH_OP_IOC: return BENCH_KIND_IOC;
        case BENCH_OP_CANCEL: return BENCH_KIND_CANCEL;
        default: return (rec.flags & BENCH_FLAG_MODIFY_MOVE) ? BENCH_KIND_MODIFY_MOVE : BENCH_KIND_MODIFY_KEEP;
    }
}

inline std::uint64_t loadCount(const std::uint64_t* count) {return count ? *count : 0;}

// -------------------------------
// The hot loops. The engine calls are in other translation units and the checksum is returned,
// so nothing here can be dropped.
// -------------------------------

// Applies recs[i, to) and keeps i where it stopped, so a throw can say which op it was
inline std::uint64_t plainRange(Book* const* books, const bench_record* recs, std::size_t& i, std::size_t to,
        std::uint64_t checksum) {
    for (; i < to; ++i) {
        Applied applied = apply(*books[recs[i].book], recs[i]);
        checksum += applied.id + applied.filled;
    }
    return checksum;
}

// Warm-up, memory pass and snapshot: no timing at all
[[gnu::noinline]] std::uint64_t timedPlain(Book* const* books, const bench_record* recs, std::size_t n,
        std::uint64_t base, const char* section, std::uint64_t checksum) {
    std::size_t i {0};
    try {
        return plainRange(books, recs, i, n, checksum);
    } catch (const std::exception& error) {
        throw engineStop(section, base + i, error.what());
    }
}

// Speed: the timer is read once per block of 1,000 ops. blockTicks gets n / 1000 entries; the ops
// after the last full block run without a reading.
[[gnu::noinline]] std::uint64_t timedBlocks(Book* const* books, const bench_record* recs, std::size_t n,
        std::uint64_t base, std::uint32_t* blockTicks, std::uint64_t checksum) {
    std::size_t i {0};
    try {
        std::uint64_t last = platform::ticks();
        while (i + BLOCK_OPS <= n) {
            checksum = plainRange(books, recs, i, i + BLOCK_OPS, checksum);

            std::uint64_t now = platform::ticks();
            *blockTicks++ = static_cast<std::uint32_t>(std::min<std::uint64_t>(now - last, UINT32_MAX));
            last = now;
        }
        return plainRange(books, recs, i, n, checksum);
    } catch (const std::exception& error) {
        throw engineStop("op", base + i, error.what());
    }
}

// Latency: the ops whose index in the timed section is r modulo stride sit between two counter
// readings. cycles, kinds and allocs point at the first op of recs.
[[gnu::noinline]] std::uint64_t timedLatency(Book* const* books, const bench_record* recs, std::size_t n,
        std::uint64_t base, std::uint32_t stride, std::uint32_t r, const std::uint64_t* newCalls,
        std::uint32_t* cycles, std::uint8_t* kinds, std::uint8_t* allocs, std::uint64_t checksum) {
    std::size_t i {0};
    try {
        std::size_t first = (r + stride - base % stride) % stride;
        checksum = plainRange(books, recs, i, std::min(first, n), checksum);

        while (i < n) {
            Book& book = *books[recs[i].book];
            std::uint64_t callsBefore = *newCalls;
            platform::SelfCounts before = platform::selfCounts();
            Applied applied = apply(book, recs[i]);
            platform::SelfCounts after = platform::selfCounts();
            std::uint64_t callsAfter = *newCalls;

            std::uint64_t spent = after.cycles > before.cycles ? after.cycles - before.cycles : 0;
            cycles[i] = static_cast<std::uint32_t>(std::min<std::uint64_t>(spent, UINT32_MAX));
            kinds[i] = kindOf(recs[i]);
            allocs[i] |= callsAfter != callsBefore;
            checksum += applied.id + applied.filled;

            std::size_t next = i + 1;
            checksum = plainRange(books, recs, next, std::min<std::size_t>(i + stride, n), checksum);
            i = next;
        }
        return checksum;
    } catch (const std::exception& error) {
        throw engineStop("op", base + i, error.what());
    }
}

// What an empty pair of readings costs
[[gnu::noinline]] void timedOverhead(std::uint64_t* spent, std::size_t n) {
    for (std::size_t i {0}; i < n; ++i) {
        platform::SelfCounts before = platform::selfCounts();
        platform::SelfCounts after = platform::selfCounts();
        spent[i] = after.cycles > before.cycles ? after.cycles - before.cycles : 0;
    }
}

#ifdef ORDERBOOK_BENCH_COUNTERS
// A page allocated, freed or moved. Libraries from before the overflow only count allocations
template<typename Counters>
bool tableChanged(const Counters& before, const Counters& after) {
    if (after.tablePages != before.tablePages) return true;
    if constexpr (requires {after.tablePagesFreed; after.tableMoves;})
        return after.tablePagesFreed != before.tablePagesFreed || after.tableMoves != before.tableMoves;
    return false;
}

// Labels: one byte per op with what the engine did, from the counters before and after
[[gnu::noinline]] std::uint64_t timedLabels(Book* const* books, const bench_record* recs, std::size_t n,
        std::uint64_t base, const std::uint64_t* newCalls, std::uint8_t* bits, std::uint64_t checksum) {
    const orderbook::detail::BenchCounters& counters = orderbook::detail::benchCounters;
    std::size_t i {0};
    try {
        for (; i < n; ++i) {
            orderbook::detail::BenchCounters before = counters;
            std::uint64_t callsBefore = *newCalls;
            Applied applied = apply(*books[recs[i].book], recs[i]);
            checksum += applied.id + applied.filled;

            std::uint8_t bit {0};
            if (*newCalls != callsBefore) bit |= labelAllocation;
            if (counters.windowMoves != before.windowMoves) bit |= labelWindowMove;
            if (counters.mapLevels != before.mapLevels) bit |= labelMapLevel;
            if (counters.poolChunks != before.poolChunks) bit |= labelPoolChunk;
            if (counters.nodeChunks != before.nodeChunks) bit |= labelNodeChunk;
            if (tableChanged(before, counters)) bit |= labelTablePage;
            if (applied.trades >= 1) bit |= labelTrade;
            if (applied.trades >= 2) bit |= labelTrades;
            bits[i] = bit;
        }
        return checksum;
    } catch (const std::exception& error) {
        throw engineStop("op", base + i, error.what());
    }
}
#endif

// -------------------------------
// Books and the host
// -------------------------------

// The books of the file with the job's window, which is 0 for the one in the file
std::vector<bench_book_config> configsOf(const bench_host& host, const bench_job& job) {
    std::vector<bench_book_config> configs(host.books, host.books + host.book_count);
    if (job.window != 0)
        for (bench_book_config& config : configs) config.window = job.window;
    return configs;
}

// Nothing is built before every book fits: a wide band on an old tag would ask for gigabytes
void requireFits(const std::vector<bench_book_config>& configs) {
    if (configs.empty()) throw Stop {BENCH_CHECK_FAILED, "the file has no books"};

    for (std::size_t i {0}; i < configs.size(); ++i) {
        std::string reason;
        if (!fits(configs[i], reason))
            throw Stop {BENCH_SKIPPED, "book " + std::to_string(i) + " does not fit: " + reason};
    }
}

class BookSet {
    private:
        std::vector<std::unique_ptr<Book>> owned_;
        std::vector<Book*> books_;

    public:
        explicit BookSet(const std::vector<bench_book_config>& configs) {
            owned_.reserve(configs.size());
            books_.reserve(configs.size());

            for (std::size_t i {0}; i < configs.size(); ++i) {
                try {
                    owned_.push_back(std::make_unique<Book>(configs[i]));
                } catch (const std::exception& error) {
                    throw Stop {BENCH_ENGINE_THREW, "the engine threw creating book " + std::to_string(i) + ": " + error.what()};
                }
                books_.push_back(owned_.back().get());
            }
        }

        Book* const* data() const {return books_.data();}
        std::size_t size() const {return books_.size();}
        Book& at(std::size_t i) const {return *books_[i];}

        std::uint64_t resting() const {
            std::uint64_t total {0};
            for (const Book* book : books_) total += book->size();
            return total;
        }
};

class Replay {
    private:
        const bench_job& job_;
        const bench_host& host_;
        bench_result& result_;
        std::vector<bench_book_config> configs_;

        void note(const std::string& text) const {
            if (host_.message) host_.message(host_.ctx, text.c_str());
        }

        void requireMemory() const {
            if (host_.memory_ok && !host_.memory_ok(host_.ctx))
                throw Stop {BENCH_MEMORY_CAP, "over the memory cap"};
        }

        // A record that names a book the file does not have would index past the books
        void requireBooks(const bench_record* recs, std::size_t n, std::uint64_t base, const char* section) const {
            for (std::size_t i {0}; i < n; ++i) {
                if (recs[i].book >= configs_.size())
                    throw Stop {BENCH_CHECK_FAILED, std::string(section) + " " + std::to_string(base + i)
                            + " names book " + std::to_string(recs[i].book) + " but the file has "
                            + std::to_string(configs_.size())};
            }
        }

        // The untimed section, applied without looking at the answers
        void loadSnapshot(BookSet& books) const {
            const bench_record* recs {nullptr};
            std::uint64_t base {0};

            for (std::size_t n; (n = host_.next_snapshot(host_.ctx, &recs)) > 0; base += n) {
                requireBooks(recs, n, base, "snapshot");
                timedPlain(books.data(), recs, n, base, "snapshot", 0);
                requireMemory();
            }
        }

        // Reads the timed section in chunks and hands body the pieces: at most limit ops, no piece
        // across a chunk or a multiple of POLL_OPS. Returns the ops done.
        template<class Body>
        std::uint64_t walk(std::uint64_t limit, Body&& body) const {
            const bench_record* recs {nullptr};
            std::uint64_t done {0};

            while (done < limit) {
                std::size_t n = host_.next_chunk(host_.ctx, &recs);
                if (n == 0) break;

                requireBooks(recs, n, done, "op");

                std::size_t pos {0};
                while (pos < n && done < limit) {
                    std::uint64_t take = std::min<std::uint64_t>({n - pos, limit - done, POLL_OPS - done % POLL_OPS});
                    body(recs + pos, static_cast<std::size_t>(take), done);

                    pos += take;
                    done += take;
                    result_.ops = done;
                    if (done % POLL_OPS == 0) requireMemory();
                }
                requireMemory();
            }
            return done;
        }

        bool canRewind() const {return host_.rewind(host_.ctx) == 0;}

        // -------------------------------
        // Check
        // -------------------------------

        class Checker {
            private:
                const bench_host& host_;
                BookSet& books_;
                bench_result& result_;
                std::vector<std::uint64_t> nextID_;
                std::size_t checkpoint_ {0};

                void mismatch(std::uint64_t index, const std::string& text) {
                    if (result_.mismatches++ > 0) return;

                    result_.first_mismatch = index;
                    std::snprintf(result_.message, sizeof result_.message, "%s", text.c_str());
                }

                void compareCheckpoint(const bench_checkpoint& expected, std::uint64_t index) {
                    if (expected.book >= books_.size()) {
                        mismatch(index, "checkpoint names a book that does not exist");
                        return;
                    }

                    Book& book = books_.at(expected.book);
                    std::int32_t bid = book.bestBid();
                    std::int32_t ask = book.bestAsk();
                    std::uint64_t bidQty = bid != 0 ? book.levelQty(false, bid) : 0;
                    std::uint64_t askQty = ask != 0 ? book.levelQty(true, ask) : 0;
                    std::uint32_t resting = static_cast<std::uint32_t>(book.size());

                    if (bid != expected.best_bid || ask != expected.best_ask || bidQty != expected.bid_qty
                            || askQty != expected.ask_qty || resting != expected.resting)
                        mismatch(index, "checkpoint differs: best prices, quantities or resting orders");
                }

            public:
                Checker(const bench_host& host, BookSet& books, bench_result& result)
                    : host_ {host}, books_ {books}, result_ {result}, nextID_(books.size(), 1)
                {}

                // One record. Returns what the checksum adds.
                std::uint64_t record(const bench_record& rec, std::uint64_t index, const char* section) {
                    Applied applied = apply(books_.at(rec.book), rec);
                    std::string where = std::string(section) + " " + std::to_string(index) + ": ";
                    bool consumes = (rec.flags & BENCH_FLAG_NEW_ID) != 0;

                    if (rec.op != BENCH_OP_ADD && rec.op != BENCH_OP_IOC && rec.op != BENCH_OP_CANCEL
                            && rec.op != BENCH_OP_MODIFY) {
                        mismatch(index, where + "unknown op");
                        return 0;
                    }
                    if (rec.op == BENCH_OP_MODIFY && !applied.found) {
                        mismatch(index, where + "modify of an unknown order");
                        return 0;
                    }

                    if (rec.op == BENCH_OP_ADD || rec.op == BENCH_OP_IOC) {
                        if (applied.id != rec.id) mismatch(index, where + "wrong id");
                    } else if (rec.op == BENCH_OP_MODIFY) {
                        std::uint64_t expected = consumes ? nextID_[rec.book] : rec.id;
                        if (applied.id != expected) mismatch(index, where + "wrong id");
                    }
                    if (rec.op == BENCH_OP_IOC && applied.filled != rec.aux)
                        mismatch(index, where + "wrong fill");

                    if (consumes) ++nextID_[rec.book];
                    return applied.id + applied.filled;
                }

                // A piece of the timed section, with the checkpoints that fall in it
                std::uint64_t timed(const bench_record* recs, std::size_t n, std::uint64_t base) {
                    std::uint64_t checksum {0};
                    std::size_t i {0};
                    try {
                        for (; i < n; ++i) {
                            checksum += record(recs[i], base + i, "op");

                            while (checkpoint_ < host_.checkpoint_count && host_.checkpoints[checkpoint_].record < base + i)
                                ++checkpoint_;
                            if (checkpoint_ < host_.checkpoint_count && host_.checkpoints[checkpoint_].record == base + i)
                                compareCheckpoint(host_.checkpoints[checkpoint_++], base + i);
                        }
                    } catch (const std::exception& error) {
                        throw engineStop("op", base + i, error.what());
                    }
                    return checksum;
                }

                std::uint64_t snapshot(const bench_record* recs, std::size_t n, std::uint64_t base) {
                    std::size_t i {0};
                    try {
                        for (; i < n; ++i) record(recs[i], base + i, "snapshot");
                    } catch (const std::exception& error) {
                        throw engineStop("snapshot", base + i, error.what());
                    }
                    return 0;
                }
        };

        int check() {
            BookSet books(configs_);
            Checker checker(host_, books, result_);

            const bench_record* recs {nullptr};
            std::uint64_t base {0};
            for (std::size_t n; (n = host_.next_snapshot(host_.ctx, &recs)) > 0; base += n) {
                requireBooks(recs, n, base, "snapshot");
                checker.snapshot(recs, n, base);
                requireMemory();
            }

            std::uint64_t checksum {0};
            walk(UINT64_MAX, [&](const bench_record* piece, std::size_t n, std::uint64_t at) {
                checksum += checker.timed(piece, n, at);
            });

            result_.checksum = checksum;
            return result_.mismatches > 0 ? BENCH_CHECK_FAILED : BENCH_OK;
        }

        // -------------------------------
        // Speed
        // -------------------------------

        // The snapshot and the first ops on a book that is thrown away, so the code, the allocator
        // and the pages are warm. The timed run then builds a fresh book.
        void warmUp() const {
            if (job_.warmup_ops == 0 || !canRewind()) return;

            {
                BookSet books(configs_);
                loadSnapshot(books);

                std::uint64_t checksum {0};
                walk(job_.warmup_ops, [&](const bench_record* piece, std::size_t n, std::uint64_t at) {
                    checksum = timedPlain(books.data(), piece, n, at, "warm-up op", checksum);
                });
                result_.ops = 0;
            }

            if (host_.rewind(host_.ctx) != 0) throw Stop {BENCH_SKIPPED, "the input could not be rewound after the warm-up"};
        }

        std::uint64_t opsPerSample() const {
            std::uint64_t asked = job_.ops_per_sample != 0 ? job_.ops_per_sample : DEFAULT_OPS_PER_SAMPLE;
            std::uint64_t rounded = std::max(asked / BLOCK_OPS * BLOCK_OPS, BLOCK_OPS);
            if (rounded != asked)
                note("ops per sample is " + std::to_string(asked) + ", not a multiple of 1000: using " + std::to_string(rounded));
            return rounded;
        }

        int speed() {
            std::uint64_t perSample = opsPerSample();
            warmUp();

            BookSet books(configs_);
            loadSnapshot(books);

            std::vector<std::uint32_t> blockTicks(perSample / BLOCK_OPS);
            std::uint64_t checksum {0};
            std::uint64_t sampleIndex {0};
            std::uint64_t opsDone {0};
            const bench_record* recs {nullptr};

            while (job_.samples == 0 || sampleIndex < job_.samples) {
                std::size_t n = host_.next_chunk(host_.ctx, &recs);
                if (n == 0) break;

                requireBooks(recs, n, opsDone, "op");

                // A sample never straddles a chunk: the last one of a chunk can be short
                for (std::size_t pos {0}; pos < n && (job_.samples == 0 || sampleIndex < job_.samples);) {
                    std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(perSample, n - pos));

                    bench_sample sample {};
                    sample.variant = job_.variant;
                    sample.phase = 0;
                    sample.index = sampleIndex;
                    sample.first_op = opsDone;
                    sample.ops = take;

                    std::uint64_t callsBefore = loadCount(host_.new_calls);
                    std::uint64_t bytesBefore = loadCount(host_.new_bytes);
                    platform::Counters before = platform::processCounters();
                    sample.cpu0 = platform::cpuNumber();
                    std::uint64_t start = platform::ticks();

                    checksum = timedBlocks(books.data(), recs + pos, take, opsDone, blockTicks.data(), checksum);

                    std::uint64_t stop = platform::ticks();
                    sample.cpu1 = platform::cpuNumber();
                    platform::Counters after = platform::processCounters();

                    sample.ticks = stop - start;
                    sample.cycles = after.cycles - before.cycles;
                    sample.pcycles = after.pcycles - before.pcycles;
                    sample.instructions = after.instructions - before.instructions;
                    sample.cpu_ns = after.cpuNs - before.cpuNs;
                    sample.new_calls = loadCount(host_.new_calls) - callsBefore;
                    sample.new_bytes = loadCount(host_.new_bytes) - bytesBefore;

                    if (take >= BLOCK_OPS) host_.blocks(host_.ctx, blockTicks.data(), take / BLOCK_OPS);
                    host_.sample(host_.ctx, &sample);

                    pos += take;
                    opsDone += take;
                    ++sampleIndex;
                    result_.ops = opsDone;
                    result_.checksum = checksum;
                    requireMemory();
                }
            }

            result_.checksum = checksum;
            return BENCH_OK;
        }

        // -------------------------------
        // Latency
        // -------------------------------

        std::uint64_t measureOverhead() const {
            std::vector<std::uint64_t> spent(OVERHEAD_PAIRS);
            timedOverhead(spent.data(), spent.size());
            timedOverhead(spent.data(), spent.size());

            std::nth_element(spent.begin(), spent.begin() + spent.size() / 2, spent.end());
            return spent[spent.size() / 2];
        }

        int latency() {
            if (!canRewind()) throw Stop {BENCH_SKIPPED, "latency needs an input that can be rewound"};

            std::uint32_t stride = job_.latency_stride != 0 ? job_.latency_stride : DEFAULT_STRIDE;
            std::uint32_t repeats = std::clamp<std::uint32_t>(job_.latency_repeats, 1, 2);
            if (job_.latency_repeats > 2) note("the host takes two repeats: using 2");
            std::uint64_t cap = job_.latency_max_ops != 0 ? job_.latency_max_ops : DEFAULT_LATENCY_MAX_OPS;

            std::uint64_t overhead = measureOverhead();
            bool inCycles = platform::selfCounts().inCycles;

            std::vector<std::uint32_t> cycles[2];
            std::vector<std::uint8_t> kinds, allocs;
            std::uint64_t total {0};
            std::uint64_t checksum {0};
            std::uint64_t spare {0};
            const std::uint64_t* newCalls = host_.new_calls ? host_.new_calls : &spare;

            for (std::uint32_t repeat {0}; repeat < repeats; ++repeat) {
                for (std::uint32_t r {0}; r < stride; ++r) {
                    // Once the length is known, a run that brackets nothing is skipped
                    if (total != 0 && r >= total) break;
                    if (host_.rewind(host_.ctx) != 0) throw Stop {BENCH_SKIPPED, "the input could not be rewound"};

                    bool first = total == 0;
                    BookSet books(configs_);
                    loadSnapshot(books);

                    std::uint64_t runChecksum {0};
                    std::uint64_t ops = walk(first ? cap : total, [&](const bench_record* piece, std::size_t n, std::uint64_t at) {
                        if (first) {
                            cycles[0].resize(at + n);
                            cycles[1].resize(at + n);
                            kinds.resize(at + n);
                            allocs.resize(at + n);
                        }
                        runChecksum = timedLatency(books.data(), piece, n, at, stride, r, newCalls,
                                cycles[repeat].data() + at, kinds.data() + at, allocs.data() + at, runChecksum);
                    });

                    if (first) {
                        total = ops;
                        checksum = runChecksum;
                        if (ops == cap) note("latency stopped at the cap of " + std::to_string(cap) + " ops: truncated");
                    }
                }
            }

            if (repeats == 1) cycles[1] = cycles[0];
            result_.ops = total;
            result_.checksum = checksum;
            host_.latency(host_.ctx, cycles[0].data(), cycles[1].data(), kinds.data(), allocs.data(), total, overhead,
                    inCycles ? 1 : 0);
            return BENCH_OK;
        }

        // -------------------------------
        // Memory
        // -------------------------------

        std::uint64_t footprint() const {
            return host_.footprint ? host_.footprint(host_.ctx) : platform::footprintBytes();
        }

        void row(std::uint64_t op, std::uint64_t resting) const {
            host_.memory_row(host_.ctx, op, platform::ticks(), footprint(), resting);
        }

        // Rows before the books exist, after they are built, after the snapshot, then every POLL_OPS ops
        int memory() {
            row(0, 0);
            BookSet books(configs_);
            row(0, 0);
            loadSnapshot(books);
            row(0, books.resting());

            std::uint64_t checksum {0};
            walk(UINT64_MAX, [&](const bench_record* piece, std::size_t n, std::uint64_t at) {
                checksum = timedPlain(books.data(), piece, n, at, "op", checksum);
                if ((at + n) % POLL_OPS == 0) row(at + n, books.resting());
            });

            result_.checksum = checksum;
            return BENCH_OK;
        }

        // -------------------------------
        // Labels
        // -------------------------------

        int labels() {
#ifdef ORDERBOOK_BENCH_COUNTERS
            BookSet books(configs_);
            loadSnapshot(books);

            std::uint64_t checksum {0};
            std::uint64_t spare {0};
            const std::uint64_t* newCalls = host_.new_calls ? host_.new_calls : &spare;
            std::vector<std::uint8_t> bits;

            walk(UINT64_MAX, [&](const bench_record* piece, std::size_t n, std::uint64_t at) {
                bits.resize(n);
                checksum = timedLabels(books.data(), piece, n, at, newCalls, bits.data(), checksum);
                host_.labels(host_.ctx, bits.data(), n);
            });

            result_.checksum = checksum;
            return BENCH_OK;
#else
            throw Stop {BENCH_SKIPPED, "this library is built without the engine counters"};
#endif
        }

    public:
        Replay(const bench_job& job, bench_result& result)
            : job_ {job}, host_ {*job.host}, result_ {result}, configs_ {configsOf(*job.host, job)}
        {}

        int run() {
            requireFits(configs_);

            switch (job_.mode) {
                case BENCH_MODE_CHECK: return check();
                case BENCH_MODE_SPEED: return speed();
                case BENCH_MODE_LATENCY: return latency();
                case BENCH_MODE_MEMORY: return memory();
                case BENCH_MODE_LABELS: return labels();
                default: throw Stop {BENCH_SKIPPED, "unknown mode " + std::to_string(job_.mode)};
            }
        }
};

} // namespace
} // namespace bench

extern "C" __attribute__((visibility("default"))) int bench_run_replay(const bench_job* job, bench_result* result) {
    result->ops = 0;
    result->checksum = 0;
    result->expected = 0;
    result->mismatches = 0;
    result->first_mismatch = 0;
    result->message[0] = '\0';

    auto fail = [&](int status, const std::string& text) {
        std::snprintf(result->message, sizeof result->message, "%s", text.c_str());
        return status;
    };

    if (job == nullptr || job->host == nullptr) return fail(BENCH_SKIPPED, "no job or no host");
    if (job->abi != BENCH_ABI_VERSION) return fail(BENCH_SKIPPED, "the job is for another ABI version");

    try {
        bench::Replay replay(*job, *result);
        return replay.run();
    } catch (const bench::Stop& stop) {
        return fail(stop.status, stop.text);
    } catch (const std::exception& error) {
        return fail(BENCH_ENGINE_THREW, error.what());
    }
}
