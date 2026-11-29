#include "calibration.hpp"
#include "generator.hpp"
#include "replay_format.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

const std::string TABLE = std::string(CALIBRATION_DIR) + "/itch-2025-12-08-top20.txt";

const Calibration& tables() {
    static const Calibration loaded = loadCalibration(TABLE);
    return loaded;
}

std::vector<char> bytesOf(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
}

RunOptions smallRun(const std::string& name, std::uint64_t seed) {
    RunOptions options;
    options.seed = seed;
    options.messages = 30'000;
    options.warmup = 10'000;
    options.out = testing::TempDir() + name;
    return options;
}

double mean(const std::vector<std::uint32_t>& values, std::size_t from, std::size_t to) {
    double sum {0};
    for (std::size_t i {from}; i < to; ++i) sum += values[i];
    return sum / static_cast<double>(to - from);
}

}

// --------------------------
// Determinism
// --------------------------

TEST(Generator, Run_SameSeed_GivesIdenticalFiles) {
    RunOptions first = smallRun("generator_same_a.rpl", 11);
    RunOptions second = smallRun("generator_same_b.rpl", 11);

    RunSummary a = generate(tables(), first);
    RunSummary b = generate(tables(), second);

    EXPECT_EQ(a.checksum, b.checksum);
    EXPECT_EQ(bytesOf(first.out), bytesOf(second.out));
    EXPECT_EQ(bytesOf(first.out + ".json"), bytesOf(second.out + ".json"));
}

TEST(Generator, Run_OtherSeed_GivesOtherFile) {
    RunOptions first = smallRun("generator_seed_a.rpl", 11);
    RunOptions second = smallRun("generator_seed_b.rpl", 12);

    generate(tables(), first);
    generate(tables(), second);

    EXPECT_NE(bytesOf(first.out), bytesOf(second.out));
}

// The twenty records were taken from this implementation's own run, as the other pinned values
// in the tests are. They change when the draw order or a table changes.
TEST(Generator, Next_Seed42_FirstTwentyRecordsPinned) {
    Generator generator(tables(), TYPICAL, 42, 0);
    generator.begin();

    struct Expected {
        std::uint8_t op;
        std::uint8_t flags;
        std::int32_t price;
        std::uint32_t qty;
        std::uint32_t aux;
        std::uint64_t id;
    };
    const Expected expected[20] = {
        {1, 2, 999937, 333, 0, 25379},
        {1, 2, 999938, 100, 0, 25380},
        {1, 2, 999939, 80, 0, 25381},
        {4, 10, 999494, 633, 0, 655},
        {1, 2, 999940, 25, 0, 25383},
        {1, 2, 999937, 40, 0, 25384},
        {3, 0, 999939, 80, 0, 25381},
        {1, 3, 1000066, 312, 0, 25385},
        {4, 10, 983849, 200, 0, 9147},
        {4, 10, 983625, 242, 0, 10887},
        {4, 10, 998982, 100, 0, 1616},
        {4, 10, 991809, 821, 0, 7614},
        {4, 10, 983628, 117, 0, 9918},
        {3, 0, 999940, 25, 0, 25383},
        {3, 0, 999937, 40, 0, 25384},
        {3, 0, 999937, 333, 0, 25379},
        {4, 11, 1010435, 30, 0, 21886},
        {4, 11, 1008190, 100, 0, 20144},
        {4, 11, 1006817, 100, 0, 17179},
        {1, 3, 1000067, 100, 0, 25394},
    };

    Event event;
    for (std::size_t i {0}; i < 20; ++i) {
        generator.next(event);

        EXPECT_EQ(event.record.op, expected[i].op) << i;
        EXPECT_EQ(event.record.flags, expected[i].flags) << i;
        EXPECT_EQ(event.record.price, expected[i].price) << i;
        EXPECT_EQ(event.record.qty, expected[i].qty) << i;
        EXPECT_EQ(event.record.aux, expected[i].aux) << i;
        EXPECT_EQ(event.record.id, expected[i].id) << i;
    }
}

// --------------------------
// A long run
// --------------------------

TEST(Generator, Run_OneMillionMessages_VerifiesAndStaysInBounds) {
    RunOptions options;
    options.seed = 3;
    options.messages = 1'000'000;
    options.warmup = 1'000'000;
    options.out = testing::TempDir() + "generator_million.rpl";

    RunSummary summary = generate(tables(), options);

    std::string problem;
    EXPECT_TRUE(verifyReplay(options.out, problem)) << problem;

    EXPECT_GE(summary.stats.minPrice, BAND_MIN);
    EXPECT_LE(summary.stats.maxPrice, BAND_MAX);
    EXPECT_LE(summary.stats.maxLifetime, MAX_LIFETIME);
    EXPECT_EQ(summary.checkpoints, 1'000'000u / replay::CHECKPOINT_EVERY);
    EXPECT_GT(summary.stats.iocs, 0u);
    EXPECT_GT(summary.stats.replaces, 0u);
}

TEST(Generator, Run_OneMillionMessages_RestingOrdersAreStationary) {
    Generator generator(tables(), TYPICAL, 3, 0);
    generator.warmUp(1'000'000);
    generator.begin();

    Event event;
    for (std::uint64_t i {0}; i < 1'000'000; ++i) generator.next(event);

    const GeneratorStats& stats = generator.stats();
    std::size_t half = stats.restingBids.size() / 2;
    ASSERT_GE(half, 4u);

    for (const auto* side : {&stats.restingBids, &stats.restingAsks}) {
        double first = mean(*side, 0, half);
        double second = mean(*side, half, side->size());

        EXPECT_GT(first, 0.0);
        EXPECT_NEAR(second / first, 1.0, 0.10) << first << " then " << second;
    }
}

TEST(Generator, Run_WithDrift_PricesStayInTheBand) {
    RunOptions options = smallRun("generator_drift.rpl", 4);
    options.messages = 200'000;
    options.drift = 900'000;

    RunSummary summary = generate(tables(), options);

    EXPECT_GE(summary.stats.minPrice, BAND_MIN);
    EXPECT_LE(summary.stats.maxPrice, BAND_MAX);
    EXPECT_GT(summary.stats.maxPrice, MID0 + 20'000);
}

TEST(Generator, Run_WithDrift_WarmUpStaysAtTheStart) {
    Generator generator(tables(), TYPICAL, 4, 900'000);
    generator.warmUp(100'000);

    EXPECT_LT(std::abs(generator.market() - MID0), 2'000);
}

TEST(Generator, Run_ToPipeStyleHeader_CountsAreRightUpFront) {
    RunOptions options = smallRun("generator_header.rpl", 6);
    RunSummary summary = generate(tables(), options);

    replay::ReplayReader reader(options.out);
    const replay::Header& header = reader.header();

    EXPECT_EQ(header.kind, replay::generated);
    EXPECT_EQ(header.seed, 6u);
    EXPECT_EQ(header.timedRecords, 30'000u);
    EXPECT_EQ(header.snapshotRecords, summary.snapshotRecords);
    EXPECT_EQ(header.checkpointCount, 30'000u / replay::CHECKPOINT_EVERY);
    EXPECT_EQ(std::string(header.streamName), "gen-typical");
    EXPECT_EQ(reader.books().size(), 1u);
    EXPECT_EQ(reader.expectedChecksum(), summary.checksum);
}

TEST(Generator, Verify_CorruptedFile_Fails) {
    RunOptions options = smallRun("generator_corrupt.rpl", 8);
    generate(tables(), options);

    std::vector<char> bytes = bytesOf(options.out);
    // The id of the 100th timed record
    std::size_t snapshot = replay::ReplayReader(options.out).header().snapshotRecords;
    std::size_t at = replay::HEADER_SIZE + (snapshot + 100) * replay::RECORD_SIZE + 16;
    bytes[at] = static_cast<char>(bytes[at] + 1);
    std::string damaged = testing::TempDir() + "generator_corrupt_copy.rpl";
    std::ofstream(damaged, std::ios::binary).write(bytes.data(), static_cast<std::streamsize>(bytes.size()));

    std::string problem;

    EXPECT_FALSE(verifyReplay(damaged, problem));
    EXPECT_FALSE(problem.empty());
}

// --------------------------
// Snapshot only
// --------------------------

TEST(Generator, SnapshotOnly_Reloaded_HasTheBestPricesAndLevelsOfTheBook) {
    Generator generator(tables(), TYPICAL, 9, 0);
    generator.warmUp(300'000);
    std::vector<bench_record> snapshot = generator.begin();
    ASSERT_GT(snapshot.size(), 100u);

    orderbook::BookConfig config;
    config.minPrice = BAND_MIN;
    config.maxPrice = BAND_MAX;
    orderbook::OrderBook reloaded(config);
    for (const bench_record& record : snapshot) {
        auto side = (record.flags & BENCH_FLAG_SELL) ? orderbook::Side::sell : orderbook::Side::buy;
        auto result = reloaded.addOrder(static_cast<orderbook::OwnerID>(record.id), orderbook::OrderType::GTC, side,
                record.price, record.qty);
        ASSERT_EQ(result.orderID, record.id);
    }

    const orderbook::OrderBook& book = generator.book();
    ASSERT_NE(book.getBestBid(), nullptr);
    ASSERT_NE(book.getBestAsk(), nullptr);
    EXPECT_EQ(reloaded.getBestBid()->getPrice(), book.getBestBid()->getPrice());
    EXPECT_EQ(reloaded.getBestAsk()->getPrice(), book.getBestAsk()->getPrice());
    EXPECT_EQ(reloaded.size(), book.size());

    for (orderbook::Side side : {orderbook::Side::buy, orderbook::Side::sell}) {
        auto expected = book.getDepth(side, SIZE_MAX);
        auto actual = reloaded.getDepth(side, SIZE_MAX);

        ASSERT_EQ(actual.size(), expected.size());
        for (std::size_t i {0}; i < expected.size(); ++i) {
            EXPECT_EQ(actual[i].price, expected[i].price);
            EXPECT_EQ(actual[i].quantity, expected[i].quantity);
            EXPECT_EQ(actual[i].count, expected[i].count);
        }
    }
}

TEST(Generator, SnapshotOnly_File_IsABackgroundWithNoTimedRecords) {
    RunOptions options = smallRun("generator_background.rpl", 10);
    options.snapshotOnly = true;
    options.messages = 12'345;

    RunSummary summary = generate(tables(), options);

    replay::ReplayReader reader(options.out);
    EXPECT_EQ(reader.header().kind, replay::background);
    EXPECT_EQ(reader.header().timedRecords, 0u);
    EXPECT_EQ(reader.header().snapshotRecords, summary.snapshotRecords);
    EXPECT_EQ(std::string(reader.header().streamName), "bg-typical");
    EXPECT_GT(summary.snapshotRecords, 0u);

    std::string problem;
    EXPECT_TRUE(verifyReplay(options.out, problem)) << problem;
}

TEST(Generator, Begin_Snapshot_IsSortedByIdFromOne) {
    Generator generator(tables(), TYPICAL, 2, 0);
    generator.warmUp(50'000);

    std::vector<bench_record> snapshot = generator.begin();

    for (std::size_t i {0}; i < snapshot.size(); ++i) {
        EXPECT_EQ(snapshot[i].id, i + 1);
        EXPECT_EQ(snapshot[i].op, BENCH_OP_ADD);
    }
}

TEST(Generator, Run_UnknownPreset_Throws) {
    RunOptions options;
    options.presetName = "huge";

    EXPECT_THROW(generate(tables(), options), std::invalid_argument);
}
