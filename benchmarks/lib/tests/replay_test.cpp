#include "adapter.hpp"
#include "replay.hpp"
#include "test_host.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace {

constexpr std::int32_t MIN_PRICE = 800;
constexpr std::int32_t MAX_PRICE = 1'200;
constexpr std::uint32_t BOOKS = 3;
constexpr std::size_t CHECKPOINT_EVERY = 500;

// A stream of three books made through the in-tree engine, so every ID, fill, checkpoint and the
// checksum are what the engine says. A small window makes the books move it.
class Stream {
    private:
        struct Live {
            std::uint64_t id;
            std::int32_t price;
            std::uint32_t qty;
            bool sell;
        };

        struct Shadow {
            std::unique_ptr<bench::Book> book;
            std::uint64_t nextID {1};
            std::vector<Live> live;
        };

        std::vector<Shadow> shadows_;
        std::mt19937_64 rng_;

        std::uint32_t below(std::uint32_t n) {return static_cast<std::uint32_t>(rng_() % n);}

        // Bids rest below 1000 and asks above, so only an IOC or a modify to the other side trades
        std::int32_t restingPrice(bool sell) {
            std::int32_t offset = static_cast<std::int32_t>(below(100));
            return sell ? 1'001 + offset : 999 - offset;
        }

        bench_record add(std::uint16_t book) {
            Shadow& shadow = shadows_[book];
            bool sell = below(2) == 0;
            bench_record rec {};
            rec.op = BENCH_OP_ADD;
            rec.flags = static_cast<std::uint8_t>(BENCH_FLAG_NEW_ID | (sell ? BENCH_FLAG_SELL : 0));
            rec.book = book;
            rec.price = restingPrice(sell);
            rec.qty = below(50) + 1;

            bench::AddResult result = shadow.book->add(static_cast<std::uint32_t>(shadow.nextID), false, sell, rec.price, rec.qty);
            rec.id = result.id;
            shadow.live.push_back({result.id, rec.price, rec.qty, sell});
            ++shadow.nextID;
            checksum_ += result.id + result.filled;
            return rec;
        }

        bench_record ioc(std::uint16_t book) {
            Shadow& shadow = shadows_[book];
            bool sell = below(2) == 0;
            bench_record rec {};
            rec.op = BENCH_OP_IOC;
            rec.flags = static_cast<std::uint8_t>(BENCH_FLAG_NEW_ID | (sell ? BENCH_FLAG_SELL : 0));
            rec.book = book;
            rec.price = sell ? 900 : 1'100;
            rec.qty = below(120) + 1;

            bench::AddResult result = shadow.book->add(static_cast<std::uint32_t>(shadow.nextID), true, sell, rec.price, rec.qty);
            rec.id = result.id;
            rec.aux = static_cast<std::uint32_t>(result.filled);
            ++shadow.nextID;
            checksum_ += result.id + result.filled;
            return rec;
        }

        bench_record cancel(std::uint16_t book) {
            Shadow& shadow = shadows_[book];
            std::size_t pick = below(static_cast<std::uint32_t>(shadow.live.size()));
            bench_record rec {};
            rec.op = BENCH_OP_CANCEL;
            rec.book = book;
            rec.id = shadow.live[pick].id;

            shadow.book->cancel(rec.id);
            shadow.live.erase(shadow.live.begin() + static_cast<std::ptrdiff_t>(pick));
            return rec;
        }

        // False when the order had been filled by an IOC: the stream gets nothing then
        bool modify(std::uint16_t book, bench_record& rec) {
            Shadow& shadow = shadows_[book];
            std::size_t pick = below(static_cast<std::uint32_t>(shadow.live.size()));
            Live live = shadow.live[pick];

            rec = {};
            rec.op = BENCH_OP_MODIFY;
            rec.book = book;
            rec.id = live.id;
            rec.price = below(2) == 0 ? live.price : restingPrice(live.sell);
            rec.qty = below(2) == 0 && live.qty > 1 ? live.qty - 1 : live.qty + below(20) + 1;

            bench::AddResult result;
            if (!shadow.book->modify(live.id, rec.price, rec.qty, result)) {
                shadow.live.erase(shadow.live.begin() + static_cast<std::ptrdiff_t>(pick));
                return false;
            }

            rec.flags = live.sell ? BENCH_FLAG_SELL : 0;
            if (result.id != live.id) {
                rec.flags |= BENCH_FLAG_NEW_ID | BENCH_FLAG_MODIFY_MOVE;
                ++shadow.nextID;
            }
            shadow.live[pick] = {result.id, rec.price, rec.qty, live.sell};
            checksum_ += result.id + result.filled;
            return true;
        }

        bench_checkpoint checkpoint(std::uint64_t index, std::uint16_t book) const {
            const bench::Book& shadow = *shadows_[book].book;
            bench_checkpoint cp {};
            cp.record = index;
            cp.book = book;
            cp.best_bid = shadow.bestBid();
            cp.best_ask = shadow.bestAsk();
            cp.bid_qty = cp.best_bid != 0 ? shadow.levelQty(false, cp.best_bid) : 0;
            cp.ask_qty = cp.best_ask != 0 ? shadow.levelQty(true, cp.best_ask) : 0;
            cp.resting = static_cast<std::uint32_t>(shadow.size());
            return cp;
        }

        std::uint64_t checksum_ {0};

    public:
        bench::TestHost host;
        std::uint64_t expected {0};
        std::vector<std::uint8_t> kinds;

        Stream(std::size_t ops, std::uint32_t window = 64, std::uint64_t seed = 7)
            : rng_(seed)
        {
            bench_book_config config {1, MIN_PRICE, MAX_PRICE, window};
            for (std::uint32_t i {0}; i < BOOKS; ++i) {
                shadows_.push_back({std::make_unique<bench::Book>(config), 1, {}});
                host.books.push_back(config);
            }

            for (std::uint16_t book {0}; book < BOOKS; ++book)
                for (int i {0}; i < 60; ++i) host.snapshot.push_back(add(book));
            checksum_ = 0;

            while (host.timed.size() < ops) {
                std::uint16_t book = static_cast<std::uint16_t>(below(BOOKS));
                std::uint32_t choice = below(100);
                bench_record rec {};

                if (choice < 40 || shadows_[book].live.empty()) rec = add(book);
                else if (choice < 55) rec = ioc(book);
                else if (choice < 75) rec = cancel(book);
                else if (!modify(book, rec)) continue;

                host.timed.push_back(rec);
                if (host.timed.size() % CHECKPOINT_EVERY == 0)
                    host.checkpoints.push_back(checkpoint(host.timed.size() - 1, book));
            }

            expected = checksum_;
            for (const bench_record& rec : host.timed) kinds.push_back(kindOf(rec));
        }

        static std::uint8_t kindOf(const bench_record& rec) {
            if (rec.op == BENCH_OP_ADD) return BENCH_KIND_ADD;
            if (rec.op == BENCH_OP_IOC) return BENCH_KIND_IOC;
            if (rec.op == BENCH_OP_CANCEL) return BENCH_KIND_CANCEL;
            return (rec.flags & BENCH_FLAG_MODIFY_MOVE) ? BENCH_KIND_MODIFY_MOVE : BENCH_KIND_MODIFY_KEEP;
        }
};

bench_job makeJob(const bench::TestHost& host, std::uint32_t mode) {
    bench_job job {};
    job.abi = BENCH_ABI_VERSION;
    job.mode = mode;
    job.variant = "test";
    job.host = const_cast<bench::TestHost&>(host).host();
    return job;
}

struct Outcome {
    int status;
    bench_result result;
};

Outcome replayOnce(bench_job& job) {
    Outcome out {};
    out.status = bench_run_replay(&job, &out.result);
    return out;
}

bool contains(const std::string& text, const std::string& part) {return text.find(part) != std::string::npos;}

std::size_t firstOp(const std::vector<bench_record>& records, std::uint8_t op, std::size_t from) {
    for (std::size_t i {from}; i < records.size(); ++i)
        if (records[i].op == op) return i;
    return records.size();
}

// --------------------------
// Check
// --------------------------

TEST(ReplayCheck, ValidStream_PassesWithTheExpectedChecksum) {
    Stream stream(3'000);
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_OK) << out.result.message;
    EXPECT_EQ(out.result.mismatches, 0u);
    EXPECT_EQ(out.result.ops, 3'000u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplayCheck, SmallWindowOverride_GivesTheSameChecksum) {
    Stream stream(3'000, 1'024);
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);
    job.window = 64;

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_OK) << out.result.message;
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplayCheck, CorruptedID_FailsAtThatIndex) {
    Stream stream(3'000);
    std::size_t index = firstOp(stream.host.timed, BENCH_OP_ADD, 700);
    stream.host.timed[index].id += 1;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_EQ(out.result.mismatches, 1u);
    EXPECT_EQ(out.result.first_mismatch, index);
    EXPECT_TRUE(contains(out.result.message, "wrong id")) << out.result.message;
}

TEST(ReplayCheck, CorruptedModifyID_FailsAtThatIndex) {
    Stream stream(3'000);
    std::size_t index = firstOp(stream.host.timed, BENCH_OP_MODIFY, 500);
    ASSERT_LT(index, stream.host.timed.size());
    stream.host.timed[index].flags ^= BENCH_FLAG_NEW_ID;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_LE(out.result.first_mismatch, index + 1);
}

TEST(ReplayCheck, CorruptedAux_FailsAtThatIndex) {
    Stream stream(3'000);
    std::size_t index = firstOp(stream.host.timed, BENCH_OP_IOC, 900);
    stream.host.timed[index].aux += 1;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_EQ(out.result.first_mismatch, index);
    EXPECT_TRUE(contains(out.result.message, "wrong fill")) << out.result.message;
}

TEST(ReplayCheck, CorruptedCheckpoint_FailsAtThatRecord) {
    Stream stream(3'000);
    ASSERT_GT(stream.host.checkpoints.size(), 3u);
    stream.host.checkpoints[3].resting += 1;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_EQ(out.result.first_mismatch, stream.host.checkpoints[3].record);
    EXPECT_TRUE(contains(out.result.message, "checkpoint")) << out.result.message;
}

TEST(ReplayCheck, CorruptedSnapshotID_FailsInTheSnapshot) {
    Stream stream(1'000);
    stream.host.snapshot[5].id += 1;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_EQ(out.result.first_mismatch, 5u);
    EXPECT_TRUE(contains(out.result.message, "snapshot")) << out.result.message;
}

TEST(ReplayCheck, ModifyOfAnUnknownOrder_Fails) {
    Stream stream(1'000);
    bench_record& rec = stream.host.timed[100];
    rec = {};
    rec.op = BENCH_OP_MODIFY;
    rec.id = 999'999;
    rec.price = 1'000;
    rec.qty = 5;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_EQ(out.result.first_mismatch, 100u);
    EXPECT_TRUE(contains(out.result.message, "unknown order")) << out.result.message;
}

TEST(ReplayCheck, UnknownBook_FailsBeforeApplyingIt) {
    Stream stream(1'000);
    stream.host.timed[10].book = 9;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_CHECK_FAILED);
    EXPECT_TRUE(contains(out.result.message, "book 9")) << out.result.message;
}

TEST(ReplayCheck, PriceOutsideTheBand_ReturnsEngineThrewWithTheIndex) {
    Stream stream(1'000);
    stream.host.timed[7].op = BENCH_OP_ADD;
    stream.host.timed[7].price = 5;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_ENGINE_THREW);
    EXPECT_TRUE(contains(out.result.message, "op 7")) << out.result.message;
}

TEST(ReplayCheck, BookThatDoesNotFit_IsSkippedBeforeAnythingIsBuilt) {
    Stream stream(100);
    stream.host.books[1].min_price = 0;
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_SKIPPED);
    EXPECT_TRUE(contains(out.result.message, "book 1")) << out.result.message;
}

TEST(ReplayCheck, WindowAboveTheLimit_IsSkipped) {
    Stream stream(100);
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);
    job.window = bench::MAX_WINDOW * 2;

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_SKIPPED);
}

TEST(ReplayCheck, WrongABI_IsSkipped) {
    Stream stream(100);
    bench_job job = makeJob(stream.host, BENCH_MODE_CHECK);
    job.abi = BENCH_ABI_VERSION + 1;

    EXPECT_EQ(replayOnce(job).status, BENCH_SKIPPED);
}

// --------------------------
// Speed
// --------------------------

TEST(ReplaySpeed, Samples_AreCutAtTheSizeAndTheTail) {
    Stream stream(9'500);
    stream.host.chunkSize = 4'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 2'000;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(stream.host.samples.size(), 5u);

    std::uint64_t first {0};
    for (std::size_t i {0}; i < 5; ++i) {
        const bench_sample& sample = stream.host.samples[i];
        EXPECT_EQ(sample.index, i);
        EXPECT_EQ(sample.first_op, first);
        EXPECT_EQ(sample.phase, 0u);
        EXPECT_EQ(stream.host.sampleVariants[i], "test");
        if (i < 4) EXPECT_EQ(sample.ops, 2'000u);
        first += sample.ops;
    }
    EXPECT_EQ(stream.host.samples[4].ops, 1'500u);
    EXPECT_EQ(out.result.ops, 9'500u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplaySpeed, Blocks_AreOnePerThousandOps) {
    Stream stream(9'500);
    stream.host.chunkSize = 4'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 2'000;

    replayOnce(job);

    std::size_t total {0};
    for (const auto& ticks : stream.host.blocks) total += ticks.size();
    EXPECT_EQ(total, 9u);
    EXPECT_EQ(stream.host.blocks.size(), 5u);
}

TEST(ReplaySpeed, OpsPerSampleThatIsNotAMultipleOfAThousand_IsRoundedDownWithAMessage) {
    Stream stream(4'000);
    stream.host.chunkSize = 4'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 1'500;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK);
    EXPECT_EQ(stream.host.samples.size(), 4u);
    ASSERT_EQ(stream.host.messages.size(), 1u);
    EXPECT_TRUE(contains(stream.host.messages[0], "1000"));
}

TEST(ReplaySpeed, SamplesLimit_StopsTheRun) {
    Stream stream(9'000);
    stream.host.chunkSize = 3'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 1'000;
    job.samples = 2;

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_OK);
    EXPECT_EQ(stream.host.samples.size(), 2u);
    EXPECT_EQ(out.result.ops, 2'000u);
}

TEST(ReplaySpeed, Warmup_RewindsAndGivesTheSameResult) {
    Stream stream(4'000);
    stream.host.chunkSize = 2'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 2'000;
    job.warmup_ops = 1'500;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    EXPECT_GE(stream.host.rewindCalls, 2u);
    EXPECT_EQ(stream.host.samples.size(), 2u);
    EXPECT_EQ(stream.host.samples[0].first_op, 0u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplaySpeed, RewindRefused_SkipsTheWarmupAndStillRuns) {
    Stream stream(4'000);
    stream.host.canRewind = false;
    stream.host.chunkSize = 2'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 2'000;
    job.warmup_ops = 1'500;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    EXPECT_EQ(stream.host.rewindCalls, 1u);
    EXPECT_EQ(out.result.ops, 4'000u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplaySpeed, NewCallsOfTheHost_AreReportedPerSample) {
    Stream stream(2'000);
    stream.host.chunkSize = 2'000;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 1'000;

    // The counter does not move in a test, so the deltas are zero
    replayOnce(job);

    ASSERT_EQ(stream.host.samples.size(), 2u);
    EXPECT_EQ(stream.host.samples[0].new_calls, 0u);
}

TEST(ReplaySpeed, PriceOutsideTheBand_ReturnsEngineThrewWithTheIndex) {
    Stream stream(3'000);
    stream.host.timed[2'100].op = BENCH_OP_ADD;
    stream.host.timed[2'100].price = 5;
    bench_job job = makeJob(stream.host, BENCH_MODE_SPEED);
    job.ops_per_sample = 1'000;

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_ENGINE_THREW);
    EXPECT_TRUE(contains(out.result.message, "op 2100")) << out.result.message;
}

// --------------------------
// Latency
// --------------------------

TEST(ReplayLatency, EveryOpGetsOneValuePerRepeat_AndItsKind) {
    Stream stream(1'000);
    bench_job job = makeJob(stream.host, BENCH_MODE_LATENCY);
    job.latency_stride = 4;
    job.latency_repeats = 2;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(stream.host.latencies.size(), 1u);
    const auto& call = stream.host.latencies[0];
    ASSERT_EQ(call.r0.size(), 1'000u);
    ASSERT_EQ(call.r1.size(), 1'000u);
    EXPECT_EQ(call.kinds, stream.kinds);
    EXPECT_EQ(std::count(call.r0.begin(), call.r0.end(), 0u), 0);
    EXPECT_EQ(std::count(call.r1.begin(), call.r1.end(), 0u), 0);
    EXPECT_EQ(out.result.ops, 1'000u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplayLatency, StrideLargerThanTheStream_StillBracketsEveryRunThatHasAnOp) {
    Stream stream(50);
    bench_job job = makeJob(stream.host, BENCH_MODE_LATENCY);
    job.latency_stride = 64;
    job.latency_repeats = 1;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(stream.host.latencies.size(), 1u);
    const auto& call = stream.host.latencies[0];
    EXPECT_EQ(std::count(call.r0.begin(), call.r0.end(), 0u), 0);
    EXPECT_EQ(call.r0, call.r1);
}

TEST(ReplayLatency, Cap_StopsTheArraysAndSaysSo) {
    Stream stream(1'000);
    bench_job job = makeJob(stream.host, BENCH_MODE_LATENCY);
    job.latency_stride = 4;
    job.latency_repeats = 1;
    job.latency_max_ops = 300;

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    EXPECT_EQ(stream.host.latencies[0].r0.size(), 300u);
    EXPECT_EQ(out.result.ops, 300u);
    ASSERT_EQ(stream.host.messages.size(), 1u);
    EXPECT_TRUE(contains(stream.host.messages[0], "truncated"));
}

TEST(ReplayLatency, RewindRefused_IsSkipped) {
    Stream stream(500);
    stream.host.canRewind = false;
    bench_job job = makeJob(stream.host, BENCH_MODE_LATENCY);
    job.latency_stride = 4;

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_SKIPPED);
    EXPECT_TRUE(stream.host.latencies.empty());
}

// --------------------------
// Memory
// --------------------------

TEST(ReplayMemory, Rows_AreEveryHundredThousandOps) {
    Stream stream(250'000);
    stream.host.chunkSize = 65'536;
    stream.host.footprintBytes = 12'345;
    bench_job job = makeJob(stream.host, BENCH_MODE_MEMORY);

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(stream.host.memoryRows.size(), 5u);
    EXPECT_EQ(stream.host.memoryRows[0].op, 0u);
    EXPECT_EQ(stream.host.memoryRows[0].resting, 0u);
    EXPECT_EQ(stream.host.memoryRows[2].op, 0u);
    EXPECT_GT(stream.host.memoryRows[2].resting, 0u);
    EXPECT_EQ(stream.host.memoryRows[3].op, 100'000u);
    EXPECT_EQ(stream.host.memoryRows[4].op, 200'000u);
    EXPECT_EQ(stream.host.memoryRows[4].footprint, 12'345u);
    EXPECT_EQ(out.result.checksum, stream.expected);
}

TEST(ReplayMemory, MemoryOkRefusing_ReturnsTheCap) {
    Stream stream(3'000);
    stream.host.memoryOk = false;

    for (std::uint32_t mode : {BENCH_MODE_CHECK, BENCH_MODE_SPEED, BENCH_MODE_MEMORY}) {
        stream.host.restart();
        bench_job job = makeJob(stream.host, mode);
        job.ops_per_sample = 1'000;
        EXPECT_EQ(replayOnce(job).status, BENCH_MEMORY_CAP) << "mode " << mode;
    }
}

TEST(ReplayMemory, MemoryOkRefusingLate_StopsInTheMiddle) {
    Stream stream(250'000);
    stream.host.chunkSize = 250'000;
    stream.host.memoryOkLimit = 2;
    bench_job job = makeJob(stream.host, BENCH_MODE_MEMORY);

    Outcome out = replayOnce(job);

    EXPECT_EQ(out.status, BENCH_MEMORY_CAP);
    EXPECT_LT(out.result.ops, 250'000u);
}

// --------------------------
// Labels
// --------------------------

#ifdef ORDERBOOK_BENCH_COUNTERS

bench_record makeAdd(std::uint64_t id, bool sell, std::int32_t price, std::uint32_t qty) {
    bench_record rec {};
    rec.op = BENCH_OP_ADD;
    rec.flags = static_cast<std::uint8_t>(BENCH_FLAG_NEW_ID | (sell ? BENCH_FLAG_SELL : 0));
    rec.price = price;
    rec.qty = qty;
    rec.id = id;
    return rec;
}

TEST(ReplayLabels, OneByteAndPerOp_TradesSetTheirBits) {
    Stream stream(2'000);
    stream.host.chunkSize = 700;
    bench_job job = makeJob(stream.host, BENCH_MODE_LABELS);

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(stream.host.labels.size(), 2'000u);
    EXPECT_EQ(stream.host.labelCalls, 3u);
    EXPECT_EQ(out.result.checksum, stream.expected);

    std::size_t withTrade {0};
    for (std::size_t i {0}; i < stream.host.timed.size(); ++i) {
        const bench_record& rec = stream.host.timed[i];
        std::uint8_t bits = stream.host.labels[i];
        if (rec.op == BENCH_OP_IOC && rec.aux > 0) {
            EXPECT_TRUE(bits & bench::labelTrade) << "op " << i;
            ++withTrade;
        }
        if (rec.op == BENCH_OP_CANCEL) EXPECT_EQ(bits & (bench::labelTrade | bench::labelTrades), 0) << "op " << i;
    }
    EXPECT_GT(withTrade, 0u);
}

TEST(ReplayLabels, FarAdd_SetsTheMapLevelBit) {
    bench::TestHost host;
    host.books.push_back({1, 1, 100'000, 64});
    host.snapshot.push_back(makeAdd(1, false, 50'000, 10));
    host.timed.push_back(makeAdd(2, false, 50'001, 10));
    host.timed.push_back(makeAdd(3, false, 10'000, 10));
    bench_job job = makeJob(host, BENCH_MODE_LABELS);

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(host.labels.size(), 2u);
    EXPECT_EQ(host.labels[0] & bench::labelMapLevel, 0);
    EXPECT_NE(host.labels[1] & bench::labelMapLevel, 0);
}

TEST(ReplayLabels, BigJump_SetsTheWindowMoveBit) {
    bench::TestHost host;
    host.books.push_back({1, 1, 100'000, 64});
    host.snapshot.push_back(makeAdd(1, false, 50'000, 10));
    host.timed.push_back(makeAdd(2, false, 50'001, 10));
    host.timed.push_back(makeAdd(3, false, 70'000, 10));
    bench_job job = makeJob(host, BENCH_MODE_LABELS);

    Outcome out = replayOnce(job);

    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(host.labels.size(), 2u);
    EXPECT_EQ(host.labels[0] & bench::labelWindowMove, 0);
    EXPECT_NE(host.labels[1] & bench::labelWindowMove, 0);
}

TEST(ReplayLabels, PageThinningToTheThreshold_SetsTheTablePageBit) {
    bench::TestHost host;
    host.books.push_back({1, 1, 100'000, 64});
    // IDs 1 to 4'095 fill the first page, and 4'096 opens the next
    for (std::uint64_t id {1}; id <= 4'096; ++id) host.snapshot.push_back(makeAdd(id, false, 50'000, 10));
    for (std::uint64_t id {1}; id <= 4'063; ++id) {
        bench_record cancel {};
        cancel.op = BENCH_OP_CANCEL;
        cancel.id = id;
        host.timed.push_back(cancel);
    }
    bench_job job = makeJob(host, BENCH_MODE_LABELS);

    Outcome out = replayOnce(job);

    // The 4'063rd cancel leaves 32 orders in the first page, which is the threshold
    ASSERT_EQ(out.status, BENCH_OK) << out.result.message;
    ASSERT_EQ(host.labels.size(), 4'063u);
    EXPECT_EQ(host.labels[4'061] & bench::labelTablePage, 0);
    EXPECT_NE(host.labels[4'062] & bench::labelTablePage, 0);
}

#else

TEST(ReplayLabels, WithoutCounters_IsSkipped) {
    Stream stream(100);
    bench_job job = makeJob(stream.host, BENCH_MODE_LABELS);

    EXPECT_EQ(replayOnce(job).status, BENCH_SKIPPED);
}

#endif

}
