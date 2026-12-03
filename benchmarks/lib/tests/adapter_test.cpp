#include "adapter.hpp"
#include "test_host.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace {

bench_book_config makeConfig(std::int32_t minPrice, std::int32_t maxPrice, std::uint32_t window = 4'096) {
    return {1, minPrice, maxPrice, window};
}

// --------------------------
// Adapter against the engine
// --------------------------

TEST(Adapter, RandomOps_MatchTheEngine_IDsFillsAndBestPrices) {
    bench_book_config config = makeConfig(900, 1'100);
    bench::Book adapter(config);

    orderbook::BookConfig engineConfig;
    engineConfig.tickSize = config.tick;
    engineConfig.minPrice = config.min_price;
    engineConfig.maxPrice = config.max_price;
    engineConfig.windowSize = config.window;
    orderbook::OrderBook engine(engineConfig);

    std::mt19937_64 rng(42);
    std::vector<std::uint64_t> ids;

    for (int i = 0; i < 1'000; ++i) {
        int choice = static_cast<int>(rng() % 10);
        std::uint32_t owner = static_cast<std::uint32_t>(rng() % 5) + 1;
        bool sell = rng() % 2 == 0;
        std::int32_t price = 900 + static_cast<std::int32_t>(rng() % 201);
        std::uint32_t qty = static_cast<std::uint32_t>(rng() % 50) + 1;

        if (choice < 6 || ids.empty()) {
            bool ioc = choice == 5;
            bench::AddResult got = adapter.add(owner, ioc, sell, price, qty);
            orderbook::OrderResult want = engine.addOrder(owner, ioc ? orderbook::OrderType::IOC : orderbook::OrderType::GTC,
                    sell ? orderbook::Side::sell : orderbook::Side::buy, price, qty);

            std::uint64_t wantFilled = 0;
            for (const auto& trade : want.trades) wantFilled += trade.quantity;

            ASSERT_EQ(got.id, want.orderID);
            ASSERT_EQ(got.trades, want.trades.size());
            ASSERT_EQ(got.filled, wantFilled);
            ids.push_back(got.id);
        } else if (choice < 8) {
            std::uint64_t id = ids[rng() % ids.size()];
            adapter.cancel(id);
            engine.cancelOrder(id);
        } else {
            std::uint64_t id = ids[rng() % ids.size()];
            bench::AddResult got;
            bool moved = adapter.modify(id, price, qty, got);
            auto want = engine.modifyOrder(id, price, qty);

#if BENCH_API >= 4
            ASSERT_EQ(moved, want.state != orderbook::OrderState::rejected);
            if (moved) {
                ASSERT_EQ(got.id, want.orderID);
                ASSERT_EQ(got.trades, want.trades.size());
#else
            ASSERT_EQ(moved, want.has_value());
            if (moved) {
                ASSERT_EQ(got.id, want->orderID);
                ASSERT_EQ(got.trades, want->trades.size());
#endif
                ids.push_back(got.id);
            }
        }

        const orderbook::Order* bid = engine.getBestBid();
        const orderbook::Order* ask = engine.getBestAsk();
        ASSERT_EQ(adapter.bestBid(), bid ? bid->getPrice() : 0);
        ASSERT_EQ(adapter.bestAsk(), ask ? ask->getPrice() : 0);
        ASSERT_EQ(adapter.size(), engine.size());
    }
}

TEST(Adapter, Levels_MatchTheEngine_QuantityAndDepth) {
    bench::Book adapter(makeConfig(1, 1'000));
    adapter.add(1, false, false, 99, 10);
    adapter.add(2, false, false, 99, 5);
    adapter.add(3, false, false, 98, 7);
    adapter.add(4, false, true, 101, 4);

    EXPECT_EQ(adapter.levelQty(false, 99), 15u);
    EXPECT_EQ(adapter.levelQty(true, 101), 4u);
    EXPECT_EQ(adapter.levelQty(true, 99), 0u);

    std::vector<bench::Level> bids = adapter.depth(false, 5);
    ASSERT_EQ(bids.size(), 2u);
    EXPECT_EQ(bids[0].price, 99);
    EXPECT_EQ(bids[0].qty, 15u);
    EXPECT_EQ(bids[0].count, 2u);
    EXPECT_EQ(bids[1].price, 98);
}

TEST(Adapter, EmptyBook_BestPricesAreZero) {
    bench::Book adapter(makeConfig(1, 1'000));

    EXPECT_EQ(adapter.bestBid(), 0);
    EXPECT_EQ(adapter.bestAsk(), 0);
    EXPECT_EQ(adapter.size(), 0u);
}

TEST(Adapter, Modify_UnknownID_ReturnsFalse) {
    bench::Book adapter(makeConfig(1, 1'000));
    bench::AddResult out;

    EXPECT_FALSE(adapter.modify(77, 10, 1, out));
}

#if BENCH_API >= 4
TEST(Adapter, Modify_PriceOutsideTheBand_Throws) {
    bench::Book adapter(makeConfig(100, 200));
    std::uint64_t id = adapter.add(1, false, false, 150, 5).id;
    bench::AddResult out;

    EXPECT_THROW(adapter.modify(id, 201, 5, out), std::invalid_argument);
    EXPECT_THROW(adapter.modify(id, 99, 5, out), std::invalid_argument);
}

TEST(Adapter, Modify_PriceOffTheTick_Throws) {
    bench::Book adapter({5, 100, 200, 4'096});
    std::uint64_t id = adapter.add(1, false, false, 150, 5).id;
    bench::AddResult out;

    EXPECT_THROW(adapter.modify(id, 151, 5, out), std::invalid_argument);
}

TEST(Adapter, Modify_ZeroQuantity_Throws) {
    bench::Book adapter(makeConfig(100, 200));
    std::uint64_t id = adapter.add(1, false, false, 150, 5).id;
    bench::AddResult out;

    EXPECT_THROW(adapter.modify(id, 150, 0, out), std::invalid_argument);
}

TEST(Adapter, Modify_Rejected_LeavesTheOrderAndUsesNoID) {
    bench::Book adapter(makeConfig(100, 200));
    std::uint64_t id = adapter.add(1, false, false, 150, 5).id;
    bench::AddResult out;

    EXPECT_THROW(adapter.modify(id, 201, 5, out), std::invalid_argument);
    EXPECT_THROW(adapter.modify(id, 150, 0, out), std::invalid_argument);

    EXPECT_EQ(adapter.size(), 1u);
    EXPECT_EQ(adapter.levelQty(false, 150), 5u);
    EXPECT_EQ(adapter.add(1, false, false, 150, 1).id, id + 1);
}

TEST(Adapter, Modify_UnknownIDWithABadPriceOrQuantity_ReturnsFalse) {
    bench::Book adapter(makeConfig(100, 200));
    bench::AddResult out;

    EXPECT_FALSE(adapter.modify(77, 201, 5, out));
    EXPECT_FALSE(adapter.modify(77, 150, 0, out));
}
#endif

TEST(Adapter, Add_PriceOutsideTheBand_Throws) {
    bench::Book adapter(makeConfig(100, 200));

    EXPECT_THROW(adapter.add(1, false, false, 201, 1), std::invalid_argument);
    EXPECT_THROW(adapter.add(1, false, false, 99, 1), std::invalid_argument);
}

TEST(Adapter, Add_PriceOffTheTick_Throws) {
    bench::Book adapter({5, 100, 200, 4'096});

    EXPECT_THROW(adapter.add(1, false, false, 101, 1), std::invalid_argument);
    EXPECT_THROW(adapter.add(1, true, true, 199, 1), std::invalid_argument);
}

TEST(Adapter, Add_ZeroQuantity_Throws) {
    bench::Book adapter(makeConfig(100, 200));

    EXPECT_THROW(adapter.add(1, false, false, 150, 0), std::invalid_argument);
}

TEST(Adapter, Add_RejectedOrder_UsesNoIDAndLeavesTheBookEmpty) {
    bench::Book adapter(makeConfig(100, 200));

    EXPECT_THROW(adapter.add(1, false, false, 201, 1), std::invalid_argument);
    EXPECT_THROW(adapter.add(1, false, false, 150, 0), std::invalid_argument);

    EXPECT_EQ(adapter.size(), 0u);
    EXPECT_EQ(adapter.add(1, false, false, 150, 1).id, 1u);
}

TEST(Adapter, Constructor_JobThatDoesNotFit_ThrowsBeforeBuilding) {
    EXPECT_THROW(bench::Book(makeConfig(1, 1'000, bench::MAX_WINDOW * 2)), std::invalid_argument);
    EXPECT_THROW(bench::Book(makeConfig(0, 1'000)), std::invalid_argument);
}

// --------------------------
// fits
// --------------------------

TEST(Fits, WindowAboveTheLimit_IsRefused) {
    std::string reason;

    EXPECT_FALSE(bench::fits(makeConfig(1, 1'000, bench::MAX_WINDOW * 2), reason));
    EXPECT_FALSE(reason.empty());
    EXPECT_FALSE(bench::fits(makeConfig(1, 1'000, 1u << 24), reason));
}

TEST(Fits, Window65536_IsAccepted) {
    std::string reason;

    EXPECT_TRUE(bench::fits(makeConfig(1, 1'000, 65'536), reason));
}

TEST(Fits, Window262144_IsAcceptedFromApi3) {
    std::string reason;

    EXPECT_EQ(bench::fits(makeConfig(1, 1'000, 262'144), reason), BENCH_API >= 3);
}

TEST(Fits, WindowNotAPowerOfTwo_IsRefused) {
    std::string reason;

    EXPECT_FALSE(bench::fits(makeConfig(1, 1'000, 1'000), reason));
}

TEST(Fits, WindowZero_MeansTheDefault) {
    std::string reason;

    EXPECT_TRUE(bench::fits(makeConfig(1, 1'000, 0), reason));
    EXPECT_EQ(bench::normalised(makeConfig(1, 1'000, 0)).window, bench::DEFAULT_WINDOW);
}

TEST(Fits, BadTickOrBand_IsRefused) {
    std::string reason;

    EXPECT_FALSE(bench::fits({0, 1, 100, 4'096}, reason));
    EXPECT_FALSE(bench::fits({1, 0, 100, 4'096}, reason));
    EXPECT_FALSE(bench::fits({1, 200, 100, 4'096}, reason));
    EXPECT_FALSE(bench::fits({100, 1, 99, 4'096}, reason));
}

TEST(Fits, WideBand_FollowsTheLimitOfTheLibrary) {
    std::string reason;

    // 2 M prices: only a library with a band limit refuses it
    bool fitsWide = bench::fits(makeConfig(1, 2'000'000), reason);
    EXPECT_EQ(fitsWide, bench::MAX_BAND_PRICES >= 2'000'000);
    if (!fitsWide) EXPECT_FALSE(reason.empty());
}

TEST(Fits, BandAtTheLimit_IsAccepted) {
    std::string reason;

    EXPECT_TRUE(bench::fits(makeConfig(1, 1'000'000), reason));
}

TEST(Normalised, MinPriceOffTheTick_RoundsUpAndMaxDown) {
    bench_book_config config = bench::normalised({10, 1, 1'005, 4'096});

    EXPECT_EQ(config.min_price, 10);
    EXPECT_EQ(config.max_price, 1'000);
}

// --------------------------
// Test host
// --------------------------

bench_record makeRecord(std::uint64_t id) {
    bench_record record {};
    record.op = BENCH_OP_ADD;
    record.id = id;
    return record;
}

TEST(TestHost, Snapshot_IsServedInChunksUntilEmpty) {
    bench::TestHost testHost;
    for (std::uint64_t i = 1; i <= 5; ++i) testHost.snapshot.push_back(makeRecord(i));
    testHost.chunkSize = 2;
    const bench_host* host = testHost.host();

    const bench_record* out = nullptr;
    EXPECT_EQ(host->next_snapshot(host->ctx, &out), 2u);
    EXPECT_EQ(out[0].id, 1u);
    EXPECT_EQ(host->next_snapshot(host->ctx, &out), 2u);
    EXPECT_EQ(host->next_snapshot(host->ctx, &out), 1u);
    EXPECT_EQ(out[0].id, 5u);
    EXPECT_EQ(host->next_snapshot(host->ctx, &out), 0u);
}

TEST(TestHost, Rewind_StartsBothSectionsAgain) {
    bench::TestHost testHost;
    testHost.snapshot.push_back(makeRecord(1));
    testHost.timed.push_back(makeRecord(2));
    const bench_host* host = testHost.host();
    const bench_record* out = nullptr;

    host->next_snapshot(host->ctx, &out);
    host->next_chunk(host->ctx, &out);
    EXPECT_EQ(host->next_chunk(host->ctx, &out), 0u);

    EXPECT_EQ(host->rewind(host->ctx), 0);
    EXPECT_EQ(host->next_snapshot(host->ctx, &out), 1u);
    EXPECT_EQ(host->next_chunk(host->ctx, &out), 1u);
    EXPECT_EQ(out[0].id, 2u);
}

TEST(TestHost, Rewind_OnAPipe_Fails) {
    bench::TestHost testHost;
    testHost.canRewind = false;
    const bench_host* host = testHost.host();

    EXPECT_NE(host->rewind(host->ctx), 0);
}

TEST(TestHost, StaticData_IsVisibleThroughTheHost) {
    bench::TestHost testHost;
    testHost.checkpoints.push_back({7, 0, 0, 100, 101, 5, 6, 3});
    testHost.books.push_back({1, 1, 100, 4'096});
    testHost.newCalls = 9;
    const bench_host* host = testHost.host();

    ASSERT_EQ(host->checkpoint_count, 1u);
    EXPECT_EQ(host->checkpoints[0].record, 7u);
    ASSERT_EQ(host->book_count, 1u);
    EXPECT_EQ(host->books[0].max_price, 100);
    EXPECT_EQ(*host->new_calls, 9u);
}

TEST(TestHost, MemoryOk_FollowsTheLimit) {
    bench::TestHost testHost;
    testHost.memoryOkLimit = 2;
    const bench_host* host = testHost.host();

    EXPECT_EQ(host->memory_ok(host->ctx), 1);
    EXPECT_EQ(host->memory_ok(host->ctx), 1);
    EXPECT_EQ(host->memory_ok(host->ctx), 0);
}

TEST(TestHost, Outputs_AreCaptured) {
    bench::TestHost testHost;
    testHost.footprintBytes = 4'096;
    const bench_host* host = testHost.host();

    bench_sample sample {};
    sample.variant = "base";
    sample.ops = 1'000;
    host->sample(host->ctx, &sample);

    std::uint32_t ticks[2] = {5, 6};
    host->blocks(host->ctx, ticks, 2);
    host->memory_row(host->ctx, 10, 20, 30, 40);

    std::uint32_t r0[2] = {1, 2};
    std::uint32_t r1[2] = {3, 4};
    std::uint8_t kinds[2] = {BENCH_KIND_ADD, BENCH_KIND_IOC};
    std::uint8_t allocs[2] = {0, 1};
    host->latency(host->ctx, r0, r1, kinds, allocs, 2, 11, 1);

    std::uint8_t bits[3] = {1, 0, 1};
    host->labels(host->ctx, bits, 3);
    host->labels(host->ctx, bits, 2);
    host->message(host->ctx, "hello");

    EXPECT_EQ(host->footprint(host->ctx), 4'096u);
    ASSERT_EQ(testHost.samples.size(), 1u);
    EXPECT_EQ(testHost.sampleVariants[0], "base");
    EXPECT_EQ(testHost.samples[0].ops, 1'000u);
    ASSERT_EQ(testHost.blocks.size(), 1u);
    EXPECT_EQ(testHost.blocks[0][1], 6u);
    ASSERT_EQ(testHost.memoryRows.size(), 1u);
    EXPECT_EQ(testHost.memoryRows[0].resting, 40u);
    ASSERT_EQ(testHost.latencies.size(), 1u);
    EXPECT_EQ(testHost.latencies[0].r1[1], 4u);
    EXPECT_EQ(testHost.latencies[0].kinds[1], BENCH_KIND_IOC);
    EXPECT_EQ(testHost.latencies[0].overhead, 11u);
    EXPECT_EQ(testHost.labelCalls, 2u);
    EXPECT_EQ(testHost.labels.size(), 5u);
    ASSERT_EQ(testHost.messages.size(), 1u);
    EXPECT_EQ(testHost.messages[0], "hello");
}

// --------------------------
// Feed
// --------------------------
#ifdef BENCH_FEED
TEST(AdapterFeed, Trade_LeavesTheBufferEmpty) {
    bench::Book adapter(makeConfig(900, 1'100));
    ASSERT_TRUE(adapter.feedOn());

    adapter.add(1, false, true, 1'000, 10);
    bench::AddResult result = adapter.add(2, false, false, 1'000, 4);

    ASSERT_EQ(result.trades, 1u);
    EXPECT_EQ(adapter.pendingEvents(), 0u);

    adapter.cancel(1);
    EXPECT_EQ(adapter.pendingEvents(), 0u);
}

TEST(AdapterFeed, Modify_LeavesTheBufferEmpty) {
    bench::Book adapter(makeConfig(900, 1'100));
    ASSERT_TRUE(adapter.feedOn());
    std::uint64_t id = adapter.add(1, false, false, 1'000, 10).id;
    bench::AddResult out;

    ASSERT_TRUE(adapter.modify(id, 1'010, 10, out));

    EXPECT_EQ(adapter.pendingEvents(), 0u);
}
#endif

// --------------------------
// Library info
// --------------------------

TEST(Info, MainLibrary_ReportsApi4WithAllCapabilities) {
    const bench_info* info = bench_lib_info();

    ASSERT_NE(info, nullptr);
    EXPECT_EQ(info->abi, static_cast<std::uint32_t>(BENCH_ABI_VERSION));
    EXPECT_EQ(std::string(info->api), "4");
    EXPECT_EQ(info->max_window, 262'144u);
    EXPECT_EQ(info->caps & (BENCH_CAP_OWNERS | BENCH_CAP_DEPTH | BENCH_CAP_WINDOW),
            static_cast<std::uint32_t>(BENCH_CAP_OWNERS | BENCH_CAP_DEPTH | BENCH_CAP_WINDOW));
}

} // namespace
