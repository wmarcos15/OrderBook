#include "itch_convert.hpp"

#include "itch_bytes.hpp"
#include "replay_format.hpp"
#include "sha256.hpp"

#include <gtest/gtest.h>

#include <unistd.h>

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <random>
#include <sstream>
#include <string>

namespace {

constexpr unsigned NVDA = 1;
constexpr std::uint32_t P = 10'000; // a price in ticks, $100.00

constexpr std::uint8_t SELL = BENCH_FLAG_SELL;
constexpr std::uint8_t NEW_ID = BENCH_FLAG_NEW_ID;
constexpr std::uint8_t FROM_EXEC = BENCH_FLAG_FROM_EXEC;
constexpr std::uint8_t MOVE = BENCH_FLAG_MODIFY_MOVE;

constexpr std::uint8_t ADD = BENCH_OP_ADD;
constexpr std::uint8_t IOC = BENCH_OP_IOC;
constexpr std::uint8_t CANCEL = BENCH_OP_CANCEL;
constexpr std::uint8_t MODIFY = BENCH_OP_MODIFY;

// Price in the file for a price in ticks
std::uint32_t px(std::uint32_t ticks) {return itch::cents(ticks);}

// Before the open, and the k-th microsecond of regular hours
std::uint64_t pre(std::uint64_t k) {return 14'400 * itch::SECOND + k * 1'000;}
std::uint64_t at(std::uint64_t k) {return itch::OPEN + itch::SECOND + k * 1'000;}

struct Replay {
    replay::Header header;
    std::vector<bench_book_entry> books;
    std::vector<bench_checkpoint> checkpoints;
    std::vector<bench_record> snapshot;
    std::vector<bench_record> timed;
    std::uint64_t checksum {0};
};

void expectRecord(const bench_record& record, std::uint8_t op, std::uint8_t flags, std::uint16_t book,
        std::int32_t price, std::uint32_t qty, std::uint32_t aux, std::uint64_t id) {
    EXPECT_EQ(int(record.op), int(op));
    EXPECT_EQ(int(record.flags), int(flags));
    EXPECT_EQ(int(record.book), int(book));
    EXPECT_EQ(record.price, price);
    EXPECT_EQ(record.qty, qty);
    EXPECT_EQ(record.aux, aux);
    EXPECT_EQ(record.id, id);
}

#define EXPECT_RECORD(...) do {SCOPED_TRACE("record"); expectRecord(__VA_ARGS__);} while (0)

class ItchConvert : public ::testing::Test {
    protected:
        std::filesystem::path dir_;
        itch::Stream stream_;
        convert::ItchOptions options_;
        convert::ItchResult result_;

        void SetUp() override {
            dir_ = std::filesystem::temp_directory_path() / ("itch_convert_test_" + std::to_string(::getpid()) + "_"
                    + ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::filesystem::create_directories(dir_);
            options_.input = (dir_ / "day.gz").string();
            options_.out = (dir_ / "out.rpl").string();
            options_.stocks = {"NVDA"};
            options_.verify = true;
        }

        void TearDown() override {
            std::filesystem::remove_all(dir_);
        }

        int run() {
            itch::writeFile(options_.input, itch::gzip(stream_.bytes()));
            return convert::runItch(options_, &result_);
        }

        Replay read() {
            replay::ReplayReader reader(options_.out);
            Replay replay;
            replay.header = reader.header();
            replay.books = reader.books();
            replay.checkpoints = reader.checkpoints();
            replay.checksum = reader.expectedChecksum();

            std::vector<bench_record> chunk(4'096);
            while (std::size_t count = reader.readSnapshot(chunk.data(), chunk.size()))
                replay.snapshot.insert(replay.snapshot.end(), chunk.begin(), chunk.begin() + count);
            while (std::size_t count = reader.readTimed(chunk.data(), chunk.size()))
                replay.timed.insert(replay.timed.end(), chunk.begin(), chunk.begin() + count);
            return replay;
        }

        std::string sidecar() {
            std::ifstream file(options_.out + ".json");
            std::stringstream text;
            text << file.rdbuf();
            return text.str();
        }

        // The stock directory, and a book with a bid and an ask before the open
        void startNvda() {
            stream_.directory(NVDA, "NVDA");
        }
};

}

// --------------------------
// Snapshot
// --------------------------

TEST_F(ItchConvert, Snapshot_OrdersEnteredOutOfOrder_AreWrittenByReference) {
    startNvda();
    stream_.add(NVDA, pre(1), 7, false, 70, px(P));
    stream_.add(NVDA, pre(2), 3, false, 30, px(P));
    stream_.add(NVDA, pre(3), 5, true, 50, px(P + 3));
    stream_.system(at(0), 'Q');

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.snapshot.size(), 3u);
    EXPECT_RECORD(replay.snapshot[0], ADD, NEW_ID, 0, P, 30, 0, 1);
    EXPECT_RECORD(replay.snapshot[1], ADD, NEW_ID | SELL, 0, P + 3, 50, 0, 2);
    EXPECT_RECORD(replay.snapshot[2], ADD, NEW_ID, 0, P, 70, 0, 3);
    EXPECT_EQ(replay.timed.size(), 0u);
    EXPECT_EQ(replay.header.snapshotRecords, 3u);
}

TEST_F(ItchConvert, Snapshot_MessagesBeforeTheOpen_LeaveOnlyTheLiveOrders) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.execute(NVDA, pre(2), 1, 40);
    stream_.add(NVDA, pre(3), 2, true, 50, px(P + 1));
    stream_.remove(NVDA, pre(4), 2);
    stream_.add(NVDA, pre(5), 4, false, 10, px(P - 1));
    stream_.replace(NVDA, pre(6), 4, 5, 20, px(P - 2));
    stream_.add(NVDA, pre(7), 6, false, 30, px(P - 3));
    stream_.reduce(NVDA, pre(8), 6, 30);
    stream_.system(at(0), 'Q');

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.snapshot.size(), 2u);
    EXPECT_RECORD(replay.snapshot[0], ADD, NEW_ID, 0, P, 60, 0, 1);
    EXPECT_RECORD(replay.snapshot[1], ADD, NEW_ID, 0, P - 2, 20, 0, 2);
}

TEST_F(ItchConvert, Snapshot_LockedPair_DropsTheLaterReferenceAndItsMessages) {
    startNvda();
    stream_.add(NVDA, pre(1), 20, false, 10, px(P + 5));
    stream_.add(NVDA, pre(2), 21, true, 10, px(P + 5));
    stream_.remove(NVDA, at(1), 21);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.snapshot.size(), 1u);
    EXPECT_EQ(replay.timed.size(), 0u);
    EXPECT_EQ(result_.counts.snapshotDropped, 1u);
    EXPECT_EQ(result_.counts.droppedOrders, 1u);
    EXPECT_EQ(result_.counts.droppedMessages, 1u);
}

TEST_F(ItchConvert, Snapshot_FileEndsBeforeTheOpen_IsStillWritten) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 10, px(P));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.snapshot.size(), 1u);
    EXPECT_EQ(replay.timed.size(), 0u);
}

// --------------------------
// Replace
// --------------------------

TEST_F(ItchConvert, Replace_SamePriceNotAtTheTail_IsCancelAndAdd) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.replace(NVDA, at(1), 1, 3, 100, px(P));
    stream_.remove(NVDA, at(2), 3);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 3u);
    EXPECT_RECORD(replay.timed[0], CANCEL, 0, 0, P, 100, 0, 1);
    EXPECT_RECORD(replay.timed[1], ADD, NEW_ID, 0, P, 100, 0, 3);
    EXPECT_RECORD(replay.timed[2], CANCEL, 0, 0, P, 100, 0, 3);
    EXPECT_EQ(result_.counts.uCancelAdd, 1u);
}

TEST_F(ItchConvert, Replace_SamePriceAtTheTail_IsAModifyThatKeepsTheID) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.replace(NVDA, at(1), 2, 4, 40, px(P));
    stream_.remove(NVDA, at(2), 4);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], MODIFY, 0, 0, P, 40, 0, 2);
    EXPECT_RECORD(replay.timed[1], CANCEL, 0, 0, P, 40, 0, 2);
    EXPECT_EQ(result_.counts.uKeep, 1u);
}

TEST_F(ItchConvert, Replace_AloneAtTheSamePriceAndSize_IsAModifyThatKeepsTheID) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, true, 100, px(P + 1));
    stream_.replace(NVDA, at(1), 1, 2, 100, px(P + 1));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], MODIFY, SELL, 0, P + 1, 100, 0, 1);
}

TEST_F(ItchConvert, Replace_PriceChanged_IsAModifyWithANewIDThatTheNewReferenceUses) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.replace(NVDA, at(1), 1, 2, 100, px(P - 1));
    stream_.remove(NVDA, at(2), 2);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], MODIFY, NEW_ID | MOVE, 0, P - 1, 100, 0, 1);
    EXPECT_RECORD(replay.timed[1], CANCEL, 0, 0, P - 1, 100, 0, 2);
    EXPECT_EQ(result_.counts.uMove, 1u);
}

TEST_F(ItchConvert, Replace_SamePriceMoreShares_IsAModifyThatMoves) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.replace(NVDA, at(1), 1, 2, 150, px(P));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], MODIFY, NEW_ID | MOVE, 0, P, 150, 0, 1);
}

TEST_F(ItchConvert, Replace_NewPriceWouldCross_CancelsTheOldAndDropsTheNewReference) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 2));
    stream_.replace(NVDA, at(1), 1, 3, 100, px(P + 2));
    stream_.remove(NVDA, at(2), 3);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], CANCEL, 0, 0, P, 100, 0, 1);
    EXPECT_EQ(result_.counts.uCancelOnly, 1u);
    EXPECT_EQ(result_.counts.droppedOrders, 1u);
    EXPECT_EQ(result_.counts.droppedMessages, 1u);
}

// --------------------------
// Cancels
// --------------------------

TEST_F(ItchConvert, Cancel_PartialAndWhole_AreAModifyAndACancel) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.reduce(NVDA, at(1), 1, 30);
    stream_.reduce(NVDA, at(2), 1, 70);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], MODIFY, 0, 0, P, 70, 0, 1);
    EXPECT_RECORD(replay.timed[1], CANCEL, 0, 0, P, 70, 0, 1);
    EXPECT_EQ(result_.counts.xModify, 1u);
    EXPECT_EQ(result_.counts.xCancel, 1u);
}

// --------------------------
// Executions
// --------------------------

TEST_F(ItchConvert, Execute_GroupTheEngineWouldMatchExactly_IsOneIOC) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.add(NVDA, pre(3), 3, false, 20, px(P - 1));
    stream_.execute(NVDA, at(1), 1, 100);
    stream_.execute(NVDA, at(1), 2, 50);
    stream_.execute(NVDA, at(1), 3, 20);
    stream_.add(NVDA, at(2), 4, false, 5, px(P - 2));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC | SELL, 0, P - 1, 170, 170, 4);
    EXPECT_RECORD(replay.timed[1], ADD, NEW_ID, 0, P - 2, 5, 0, 5);
    EXPECT_EQ(result_.counts.iocGroups, 1u);
    EXPECT_EQ(result_.counts.iocGroupFills, 3u);
    EXPECT_EQ(result_.counts.iocFill, 0u);
}

TEST_F(ItchConvert, Execute_BuyerHittingAnAsk_IsABuyIOC) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, true, 100, px(P + 1));
    stream_.execute(NVDA, at(1), 1, 60);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC, 0, P + 1, 60, 60, 2);
}

TEST_F(ItchConvert, Execute_TwoExecutionsOfTheSameOrder_AreOneFill) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.execute(NVDA, at(1), 1, 30);
    stream_.execute(NVDA, at(1), 1, 20);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 50, 50, 2);
    EXPECT_EQ(result_.counts.iocGroupFills, 1u);
}

TEST_F(ItchConvert, Execute_ExecutionsAtDifferentTimes_AreDifferentGroups) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.execute(NVDA, at(1), 1, 100);
    stream_.execute(NVDA, at(2), 2, 50);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 100, 100, 3);
    EXPECT_RECORD(replay.timed[1], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 50, 50, 4);
    EXPECT_EQ(result_.counts.iocGroups, 2u);
}

TEST_F(ItchConvert, Execute_GroupWithAPrintableC_IsOneRecordPerFill) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P - 1));
    stream_.execute(NVDA, at(1), 1, 100);
    stream_.executeAtPrice(NVDA, at(1), 2, 50, true, px(P - 1));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 100, 100, 3);
    EXPECT_RECORD(replay.timed[1], CANCEL, FROM_EXEC, 0, P - 1, 50, 0, 2);
    EXPECT_EQ(result_.counts.iocGroups, 0u);
    EXPECT_EQ(result_.counts.iocFill, 1u);
    EXPECT_EQ(result_.counts.cPrint, 1u);
}

TEST_F(ItchConvert, Execute_PartialPrintableC_IsAModify) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, true, 100, px(P + 1));
    stream_.executeAtPrice(NVDA, at(1), 1, 30, true, px(P + 3));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], MODIFY, FROM_EXEC | SELL, 0, P + 1, 70, 0, 1);
}

TEST_F(ItchConvert, Execute_NonPrintableC_IsAModifyOrCancelAndNeverPartOfAGroup) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.executeAtPrice(NVDA, at(1), 1, 40, false, px(P));
    stream_.executeAtPrice(NVDA, at(1), 2, 50, false, px(P));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], MODIFY, FROM_EXEC, 0, P, 60, 0, 1);
    EXPECT_RECORD(replay.timed[1], CANCEL, FROM_EXEC, 0, P, 50, 0, 2);
    EXPECT_EQ(result_.counts.cNonprint, 2u);
}

TEST_F(ItchConvert, Execute_OrderThatIsNotTheEngineHead_IsAModifyAndTheHeadIsAnIOC) {
    // Reference 5 enters the feed after reference 10 but is older: the engine has it second
    startNvda();
    stream_.add(NVDA, at(1), 10, false, 100, px(P));
    stream_.add(NVDA, at(2), 5, false, 60, px(P));
    stream_.execute(NVDA, at(3), 5, 20);
    stream_.execute(NVDA, at(4), 10, 100);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 4u);
    EXPECT_RECORD(replay.timed[0], ADD, NEW_ID, 0, P, 100, 0, 1);
    EXPECT_RECORD(replay.timed[1], ADD, NEW_ID, 0, P, 60, 0, 2);
    EXPECT_RECORD(replay.timed[2], MODIFY, FROM_EXEC, 0, P, 40, 0, 2);
    EXPECT_RECORD(replay.timed[3], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 100, 100, 3);
    EXPECT_EQ(result_.counts.execNotEngineHead, 1u);
    EXPECT_EQ(result_.counts.execFallbackModify, 1u);
    EXPECT_EQ(result_.counts.execFallbackCancel, 0u);
}

TEST_F(ItchConvert, Execute_WholeOrderThatIsNotTheEngineHead_IsACancel) {
    startNvda();
    stream_.add(NVDA, at(1), 10, false, 100, px(P));
    stream_.add(NVDA, at(2), 5, false, 60, px(P));
    stream_.execute(NVDA, at(3), 5, 60);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 3u);
    EXPECT_RECORD(replay.timed[2], CANCEL, FROM_EXEC, 0, P, 60, 0, 2);
    EXPECT_EQ(result_.counts.execFallbackCancel, 1u);
}

TEST_F(ItchConvert, Execute_GroupTheEngineWouldMatchDifferently_IsOneRecordPerFill) {
    // The orders were hit in the order 2 then 1, which is not the order of the queue
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.execute(NVDA, at(1), 2, 50);
    stream_.execute(NVDA, at(1), 1, 100);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], CANCEL, FROM_EXEC, 0, P, 50, 0, 2);
    EXPECT_RECORD(replay.timed[1], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 100, 100, 3);
    EXPECT_EQ(result_.counts.iocGroups, 0u);
}

// --------------------------
// Dropped orders
// --------------------------

TEST_F(ItchConvert, Add_CrossingOrLockingTheOtherSide_IsDroppedWithItsLaterMessages) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 1));
    stream_.add(NVDA, at(1), 9, false, 10, px(P + 1)); // a buy at the ask: locks
    stream_.reduce(NVDA, at(2), 9, 4);
    stream_.remove(NVDA, at(3), 9);
    stream_.add(NVDA, at(4), 11, true, 10, px(P - 3)); // a sell below the bid: crosses
    stream_.execute(NVDA, at(5), 11, 10);
    stream_.add(NVDA, at(6), 12, true, 10, px(P + 2)); // fine

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], ADD, NEW_ID | SELL, 0, P + 2, 10, 0, 3);
    EXPECT_EQ(result_.counts.droppedOrders, 2u);
    EXPECT_EQ(result_.counts.droppedMessages, 3u);
    EXPECT_EQ(result_.counts.add, 1u);
}

TEST_F(ItchConvert, Add_DroppedOrderReplaced_KeepsTheNewReferenceDropped) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, at(1), 9, true, 10, px(P - 1)); // crosses
    stream_.replace(NVDA, at(2), 9, 10, 10, px(P + 5));
    stream_.remove(NVDA, at(3), 10);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.timed.size(), 0u);
    EXPECT_EQ(result_.counts.droppedOrders, 1u);
    EXPECT_EQ(result_.counts.droppedMessages, 2u);
}

TEST_F(ItchConvert, Messages_ForAnOrderNobodyKnows_AreCounted) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.remove(NVDA, at(1), 77);
    stream_.execute(NVDA, at(2), 78, 5);

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.unknownRef, 2u);
    EXPECT_EQ(read().timed.size(), 0u);
}

// --------------------------
// Prices
// --------------------------

TEST_F(ItchConvert, Prices_HalfCentTick_IsDetected) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, 1'000'000);
    stream_.add(NVDA, pre(2), 2, true, 100, 1'000'250);
    stream_.add(NVDA, at(1), 3, false, 10, 999'950);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.books.size(), 1u);
    EXPECT_EQ(replay.books[0].source_tick, 50);
    EXPECT_EQ(replay.snapshot[0].price, 20'000);
    EXPECT_EQ(replay.snapshot[1].price, 20'005);
    EXPECT_EQ(replay.timed[0].price, 19'999);
    EXPECT_EQ(result_.counts.offTick, 0u);
}

TEST_F(ItchConvert, Prices_GcdLargerThanTheCap_UsesTheLargestDivisorUpTo100) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, 1'000'000);
    stream_.add(NVDA, pre(2), 2, true, 100, 1'000'500);

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(read().books[0].source_tick, 100);
}

TEST_F(ItchConvert, Prices_SubDollarOffTick_RoundAwayFromTheTouchAndAtLeastOne) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, true, 100, px(P));
    stream_.add(NVDA, at(1), 2, false, 10, 5'050);  // 50.5 ticks, a buy rounds down
    stream_.add(NVDA, at(2), 3, true, 10, 5'050);   // a sell rounds up
    stream_.add(NVDA, at(3), 4, false, 10, 1);      // below a tick
    stream_.add(NVDA, at(4), 5, true, 10, 5'100);   // on the tick

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 4u);
    EXPECT_EQ(replay.timed[0].price, 50);
    EXPECT_EQ(replay.timed[1].price, 51);
    EXPECT_EQ(replay.timed[2].price, 1);
    EXPECT_EQ(replay.timed[3].price, 51);
    EXPECT_EQ(result_.counts.offTick, 3u);
    EXPECT_EQ(replay.books[0].min_price, 1);
}

TEST_F(ItchConvert, Prices_StockThatNeverReachedADollar_UsesTheGcdOfAllItsPrices) {
    stream_.directory(NVDA, "NVDA");
    stream_.directory(2, "PENNY");
    stream_.add(2, pre(1), 1, false, 100, 5'000);
    stream_.add(2, pre(2), 2, true, 100, 7'500);
    stream_.add(2, at(1), 3, false, 10, 2'500);
    options_.stocks = {"PENNY"};

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.books[0].source_tick, 2'500);
    EXPECT_EQ(replay.snapshot[0].price, 2);
    EXPECT_EQ(replay.snapshot[1].price, 3);
    EXPECT_EQ(replay.timed[0].price, 1);
}

// --------------------------
// Hours
// --------------------------

TEST_F(ItchConvert, Close_MessagesAtOrAfterSixteen_AreNotConverted) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, itch::CLOSE - 1, 2, false, 10, px(P - 1));
    stream_.execute(NVDA, itch::CLOSE - 1, 1, 100);
    stream_.add(NVDA, itch::CLOSE, 3, false, 10, px(P - 2));
    stream_.remove(NVDA, itch::CLOSE + 1, 1);

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    // The add, and the IOC that was waiting for the end of the group
    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], ADD, NEW_ID, 0, P - 1, 10, 0, 2);
    EXPECT_RECORD(replay.timed[1], IOC, NEW_ID | FROM_EXEC | SELL, 0, P, 100, 100, 3);
}

TEST_F(ItchConvert, Open_MessagesBeforeNineThirty_AreNotTimedRecords) {
    startNvda();
    stream_.add(NVDA, itch::OPEN - 1, 1, false, 100, px(P));
    stream_.add(NVDA, itch::OPEN, 2, false, 10, px(P - 1));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.snapshot.size(), 1u);
    EXPECT_EQ(replay.timed.size(), 1u);
}

TEST_F(ItchConvert, Messages_OtherTypesOfTheStock_AreSkippedAndCounted) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.trade(NVDA, at(1), 10, px(P));
    stream_.trade(NVDA, at(2), 10, px(P));

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.skipped['P'], 2u);
    EXPECT_EQ(read().timed.size(), 0u);
}

// --------------------------
// Choosing books
// --------------------------

TEST_F(ItchConvert, Top_TwoOfThreeStocks_AreOrderedByMessagesAndHaveTheirOwnIDs) {
    stream_.directory(1, "AAAA");
    stream_.directory(2, "BBBB");
    stream_.directory(3, "CCCC");
    for (unsigned locate : {1u, 2u, 3u}) stream_.add(locate, pre(locate), 100 + locate, false, 10, px(P));
    // Messages in regular hours: AAAA 3, BBBB 9, CCCC 6
    for (int i {0}; i < 3; ++i) stream_.add(1, at(i), 200 + i, false, 10, px(P - 1 - i));
    for (int i {0}; i < 9; ++i) stream_.add(2, at(10 + i), 300 + i, false, 10, px(P - 1 - i));
    for (int i {0}; i < 6; ++i) stream_.add(3, at(20 + i), 400 + i, false, 10, px(P - 1 - i));
    options_.stocks.clear();
    options_.top = 2;

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.books.size(), 2u);
    EXPECT_STREQ(replay.books[0].symbol, "BBBB");
    EXPECT_STREQ(replay.books[1].symbol, "CCCC");
    EXPECT_EQ(replay.header.books, 2u);
    EXPECT_STREQ(replay.header.streamName, "top2");
    EXPECT_EQ(replay.books[0].timed_records, 9u);
    EXPECT_EQ(replay.books[1].timed_records, 6u);
    EXPECT_EQ(replay.snapshot.size(), 2u);
    EXPECT_RECORD(replay.snapshot[0], ADD, NEW_ID, 0, P, 10, 0, 1);
    EXPECT_RECORD(replay.snapshot[1], ADD, NEW_ID, 1, P, 10, 0, 1);
    EXPECT_RECORD(replay.timed[0], ADD, NEW_ID, 0, P - 1, 10, 0, 2);
}

TEST_F(ItchConvert, Median_MessageWeighted_PicksTheStockWhereHalfTheMessagesAreReached) {
    stream_.directory(1, "AAAA");
    stream_.directory(2, "BBBB");
    stream_.directory(3, "CCCC");
    // 5, 7 and 20 messages: the running total of 32 passes 16 at the stock with 20
    for (int i {0}; i < 5; ++i) stream_.add(1, at(i), 100 + i, false, 10, px(P - 1 - i));
    for (int i {0}; i < 7; ++i) stream_.add(2, at(10 + i), 200 + i, false, 10, px(P - 1 - i));
    for (int i {0}; i < 20; ++i) stream_.add(3, at(30 + i), 300 + i, false, 10, px(P - 1 - i));
    options_.stocks.clear();
    options_.median = true;

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.books.size(), 1u);
    EXPECT_STREQ(replay.books[0].symbol, "CCCC");
    EXPECT_STREQ(replay.header.streamName, "median");
}

TEST_F(ItchConvert, Stock_SeveralSymbols_KeepTheOrderGiven) {
    stream_.directory(1, "AAAA");
    stream_.directory(2, "BBBB");
    stream_.add(1, at(1), 1, false, 10, px(P));
    stream_.add(2, at(2), 2, false, 10, px(P));
    options_.stocks = {"BBBB", "AAAA"};

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.books.size(), 2u);
    EXPECT_STREQ(replay.books[0].symbol, "BBBB");
    EXPECT_STREQ(replay.books[1].symbol, "AAAA");
    EXPECT_STREQ(replay.header.streamName, "BBBB,AAAA");
}

TEST_F(ItchConvert, Stock_NotInTheFile_IsAnInputError) {
    startNvda();
    stream_.add(NVDA, at(1), 1, false, 10, px(P));
    options_.stocks = {"MISSING"};

    EXPECT_EQ(run(), 2);
}

TEST_F(ItchConvert, Input_MissingFile_IsAnInputError) {
    options_.input = (dir_ / "missing.gz").string();

    EXPECT_EQ(convert::runItch(options_), 2);
}

// --------------------------
// Source and slices
// --------------------------

TEST_F(ItchConvert, Header_Source_HasTheSizeAndTheHashOfTheFileOnDisk) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, at(1), 2, false, 10, px(P - 1));

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    itch::Bytes file = itch::gzip(stream_.bytes());
    convert::Sha256 sha;
    sha.update(file.data(), file.size());
    EXPECT_EQ(replay.header.sourceSize, file.size());
    EXPECT_EQ(std::memcmp(replay.header.sourceSha256, sha.digest().data(), 32), 0);
    EXPECT_EQ(result_.sha256, convert::Sha256::toHex(sha.digest()));
    EXPECT_STREQ(replay.header.sourceName, "day.gz");
    EXPECT_EQ(replay.header.kind, unsigned(replay::itch));
    EXPECT_EQ(replay.header.tick, 1);
}

TEST_F(ItchConvert, MaxBytes_Limit_StopsAtTheLastWholeMessage) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    for (int i {0}; i < 50; ++i) stream_.add(NVDA, at(i), 10 + i, false, 10, px(P - 1 - i % 5));
    // The directory is 41 bytes with its length, the first add 38, and each of the others 38
    options_.maxBytes = 41 + 38 + 10 * 38 + 17;

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_EQ(replay.timed.size(), 10u);
    EXPECT_LE(result_.messageBytes, options_.maxBytes);
}

TEST_F(ItchConvert, MaxBytes_TruncatedGzipBeyondTheLimit_IsFineAndWithoutItAnInputError) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    std::mt19937_64 rng(5);
    for (int i {0}; i < 20'000; ++i)
        stream_.add(NVDA, at(i), 10 + i, rng() % 2, static_cast<std::uint32_t>(1 + rng() % 1'000'000),
                px(P - 1 - static_cast<std::uint32_t>(rng() % 5'000)));

    itch::Bytes file = itch::gzip(stream_.bytes());
    file.resize(file.size() * 6 / 10);
    itch::writeFile(options_.input, file);
    options_.verify = false;

    options_.maxBytes = 100'000;
    EXPECT_EQ(convert::runItch(options_, &result_), 0);
    EXPECT_LE(result_.messageBytes, 100'000u);

    // The hash is of the whole file on disk, cut or not
    convert::Sha256 sha;
    sha.update(file.data(), file.size());
    EXPECT_EQ(result_.sha256, convert::Sha256::toHex(sha.digest()));

    options_.maxBytes = 0;
    EXPECT_EQ(convert::runItch(options_, &result_), 2);
}

TEST_F(ItchConvert, Input_TwoGzipMembers_AreReadAsOne) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, at(1), 2, false, 10, px(P - 1));
    stream_.add(NVDA, at(2), 3, true, 10, px(P + 1));
    itch::writeFile(options_.input, itch::gzipMembers(stream_.bytes(), 2));

    ASSERT_EQ(convert::runItch(options_, &result_), 0);

    EXPECT_EQ(read().timed.size(), 2u);
}

// --------------------------
// Clipped band
// --------------------------

TEST_F(ItchConvert, ClipBand_OrdersFarFromTheDaysBest_AreDroppedWithTheirMessages) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 1));
    stream_.add(NVDA, pre(3), 3, true, 100, px(P + 5'000));
    stream_.add(NVDA, pre(4), 4, false, 100, px(P - 5'000));
    stream_.add(NVDA, pre(5), 6, true, 100, px(P + 2));
    stream_.execute(NVDA, at(1), 2, 100);
    stream_.execute(NVDA, at(1), 3, 100);
    stream_.remove(NVDA, at(2), 4);
    stream_.add(NVDA, at(3), 5, true, 10, px(P + 4'000));
    stream_.add(NVDA, at(4), 7, true, 10, px(P + 3));
    options_.clipBand = 100;

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    // The best prices stay in P to P + 2, so the band is centred on P + 1: P - 49 to P + 50
    EXPECT_EQ(result_.books[0].clipLow, std::int64_t {P} - 49);
    EXPECT_EQ(result_.books[0].clipHigh, std::int64_t {P} + 50);
    EXPECT_EQ(replay.snapshot.size(), 3u);
    ASSERT_EQ(replay.timed.size(), 2u);
    EXPECT_RECORD(replay.timed[0], IOC, NEW_ID | FROM_EXEC, 0, P + 1, 100, 100, 4);
    EXPECT_RECORD(replay.timed[1], ADD, NEW_ID | SELL, 0, P + 3, 10, 0, 5);
    EXPECT_EQ(result_.counts.clipDroppedOrders, 3u);
    EXPECT_EQ(result_.counts.clipDroppedMessages, 2u);
    EXPECT_EQ(result_.counts.droppedOrders, 0u);
    EXPECT_EQ(replay.books[0].max_price, std::int32_t {P} + 3);
    EXPECT_EQ(replay.books[0].min_price, std::int32_t {P});
}

TEST_F(ItchConvert, ClipBand_Off_KeepsEveryOrder) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 5'000));
    stream_.add(NVDA, at(1), 3, true, 10, px(P + 1));

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.clipDroppedOrders, 0u);
    EXPECT_EQ(read().snapshot.size(), 2u);
}

TEST_F(ItchConvert, ClipBand_ReplaceToAFarPrice_CancelsTheOldAndDropsTheNew) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 1));
    stream_.add(NVDA, pre(3), 3, false, 100, px(P - 1));
    stream_.replace(NVDA, at(1), 1, 4, 100, px(P - 5'000));
    stream_.remove(NVDA, at(2), 4);
    options_.clipBand = 100;

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    ASSERT_EQ(replay.timed.size(), 1u);
    EXPECT_RECORD(replay.timed[0], CANCEL, 0, 0, P, 100, 0, 1);
    EXPECT_EQ(result_.counts.clipDroppedOrders, 1u);
    EXPECT_EQ(result_.counts.clipDroppedMessages, 1u);
}

// --------------------------
// Flow statistics
// --------------------------

// Hand counts for a stream of seven messages after the open: a bid at P and an ask at P + 2 rest
TEST_F(ItchConvert, Flow_SyntheticStream_EveryCounterEqualsTheHandCount) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, true, 100, px(P + 2));
    stream_.add(NVDA, at(1), 3, false, 50, px(P - 1));  // 1: creates a level, one tick from the best
    stream_.add(NVDA, at(2), 4, false, 20, px(P));      // 2: joins the best level
    stream_.add(NVDA, at(3), 5, true, 30, px(P + 1));   // 3: improves the ask, a new best
    stream_.remove(NVDA, at(4), 3);                     // 4: cancels the only order of a level
    stream_.reduce(NVDA, at(5), 4, 5);                  // 5: partial cancel at the best
    stream_.execute(NVDA, at(6), 5, 30);                // 6: takes the best ask, an aggressor group
    stream_.replace(NVDA, at(7), 1, 6, 100, px(P));     // 7: replace in place, not at the tail

    ASSERT_EQ(run(), 0);
    Replay replay = read();
    std::string json = sidecar();

    ASSERT_EQ(replay.timed.size(), 8u);
    EXPECT_RECORD(replay.timed[5], IOC, NEW_ID | FROM_EXEC, 0, P + 1, 30, 30, 6);
    EXPECT_RECORD(replay.timed[6], CANCEL, 0, 0, P, 100, 0, 1);
    EXPECT_RECORD(replay.timed[7], ADD, NEW_ID, 0, P, 100, 0, 7);

    // Adds 1, 2, 3 and the add of the replace: two create a level, two join; one improves
    EXPECT_NE(json.find("\"adds_create_level\":2,\"adds_join_level\":2"), std::string::npos) << json;
    EXPECT_NE(json.find("\"add_improves\":1,\"add_no_best\":0"), std::string::npos);
    // Distances of the adds: 1, 0 and the replace's 0
    EXPECT_NE(json.find("\"add_distance\":[2,1,0,"), std::string::npos);
    // Distances of the cancels: message 4 at one tick, message 5 at 0, the replace at 0
    EXPECT_NE(json.find("\"cancel_distance\":[2,1,0,"), std::string::npos);
    // Removals: the cancel of the level, the partial cancel, the fill that empties, the replace
    EXPECT_NE(json.find("\"cancel\":{\"keeps_level\":1,\"empties_level\":1}"), std::string::npos);
    EXPECT_NE(json.find("\"fill\":{\"keeps_level\":0,\"empties_level\":1}"), std::string::npos);
    EXPECT_NE(json.find("\"modify_away\":{\"keeps_level\":1,\"empties_level\":0}"), std::string::npos);
    // One group of one order at one level
    EXPECT_NE(json.find("\"group_levels\":[1,0,0,0,0]"), std::string::npos);
    EXPECT_NE(json.find("\"group_orders\":[1,0,0,0,0]"), std::string::npos);
    // The ask moved twice, by one tick
    EXPECT_NE(json.find("\"best_change\":[0,2,0,"), std::string::npos);
    // Spread after each message: 2, 2, 1, 1, 1, 2 and 2
    EXPECT_NE(json.find("\"spread\":[3,4,0,0,0,0]"), std::string::npos);
    // Fewer than 1,000 messages and 100,000: no windows and no samples
    EXPECT_NE(json.find("\"1000\":{\"windows\":0"), std::string::npos);
    EXPECT_NE(json.find("\"resting_bid\":{\"samples\":0"), std::string::npos);
}

TEST_F(ItchConvert, Flow_Sidecar_HasTheCountsOfEveryPath) {
    startNvda();
    stream_.add(NVDA, pre(1), 1, false, 100, px(P));
    stream_.add(NVDA, pre(2), 2, false, 50, px(P));
    stream_.add(NVDA, at(1), 3, false, 10, px(P - 1));
    stream_.replace(NVDA, at(2), 1, 4, 100, px(P));

    ASSERT_EQ(run(), 0);
    std::string json = sidecar();

    EXPECT_NE(json.find("\"add\": 1"), std::string::npos);
    EXPECT_NE(json.find("\"u_cancel_add\": 1"), std::string::npos);
    EXPECT_NE(json.find("\"snapshot_orders\": 2"), std::string::npos);
    EXPECT_NE(json.find("\"symbol\": \"NVDA\""), std::string::npos);
    EXPECT_NE(json.find("\"sha256\": \""), std::string::npos);
    EXPECT_NE(json.find("\"regular_messages\": {\"A\": 1, \"F\": 0, \"E\": 0, \"C\": 0, \"X\": 0, \"D\": 0, \"U\": 1}"),
            std::string::npos);
}

// --------------------------
// Random day, checkpoints and verify
// --------------------------

namespace {

struct Resting {
    std::uint64_t ref;
    bool sell;
    std::uint32_t price;
    std::uint32_t qty;
};

// Plausible traffic for two stocks: adds around P (some crossing), cancels, partial cancels,
// replaces, and runs of executions at one time
void makeRandomDay(itch::Stream& stream, std::uint32_t steps, std::uint64_t seed) {
    std::mt19937_64 rng(seed);
    std::map<unsigned, std::vector<Resting>> live;
    std::uint64_t nextRef {1};
    stream.directory(1, "AAAA");
    stream.directory(2, "BBBB");

    auto add = [&](unsigned locate, std::uint64_t ts, bool crossing) {
        bool sell = rng() % 2;
        std::uint32_t offset = static_cast<std::uint32_t>(rng() % 20);
        std::uint32_t price = sell ? P + 1 + offset : P - offset;
        if (crossing) price = sell ? P - 3 : P + 4;
        std::uint32_t qty = static_cast<std::uint32_t>(1 + rng() % 500);

        stream.add(locate, ts, nextRef, sell, qty, px(price));
        live[locate].push_back({nextRef, sell, price, qty});
        ++nextRef;
    };

    for (unsigned locate : {1u, 2u})
        for (int i {0}; i < 300; ++i) add(locate, pre(static_cast<std::uint64_t>(locate * 1'000 + i)), false);

    for (std::uint32_t step {0}; step < steps; ++step) {
        std::uint64_t ts = at(step * 3ull);
        unsigned locate = 1 + rng() % 2;
        auto& orders = live[locate];
        std::uint64_t dice = rng() % 100;

        if (dice < 30 || orders.size() < 10) {
            add(locate, ts, rng() % 15 == 0);
            continue;
        }

        std::size_t pick = rng() % orders.size();
        Resting order = orders[pick];

        if (dice < 50) {
            stream.remove(locate, ts, order.ref);
            orders.erase(orders.begin() + static_cast<std::ptrdiff_t>(pick));
        } else if (dice < 58 && order.qty > 1) {
            std::uint32_t taken = 1 + static_cast<std::uint32_t>(rng() % (order.qty - 1));
            stream.reduce(locate, ts, order.ref, taken);
            orders[pick].qty -= taken;
        } else if (dice < 78) {
            // Same price or a new one, fewer or more shares
            std::uint32_t price = order.price;
            if (rng() % 2) price = order.sell ? P + 1 + static_cast<std::uint32_t>(rng() % 20) : P - static_cast<std::uint32_t>(rng() % 20);
            std::uint32_t qty = static_cast<std::uint32_t>(1 + rng() % 500);

            stream.replace(locate, ts, order.ref, nextRef, qty, px(price));
            orders[pick] = {nextRef++, order.sell, price, qty};
        } else {
            // A run of executions at one time against one side
            std::uint32_t count = 1 + static_cast<std::uint32_t>(rng() % 3);
            for (std::uint32_t k {0}; k < count && !orders.empty(); ++k) {
                std::size_t at = rng() % orders.size();
                std::uint32_t shares = (rng() % 2) ? orders[at].qty : 1 + static_cast<std::uint32_t>(rng() % orders[at].qty);
                bool printable = rng() % 10 == 0;

                if (printable) stream.executeAtPrice(locate, ts, orders[at].ref, shares, true, px(orders[at].price));
                else stream.execute(locate, ts, orders[at].ref, shares);

                orders[at].qty -= shares;
                if (orders[at].qty == 0) orders.erase(orders.begin() + static_cast<std::ptrdiff_t>(at));
            }
        }
    }
}

}

TEST_F(ItchConvert, RandomDay_TwoBooks_ReplaysIntoTheEngineWithTheSameIDsFillsAndCheckpoints) {
    makeRandomDay(stream_, 30'000, 99);
    options_.stocks = {"AAAA", "BBBB"};

    ASSERT_EQ(run(), 0);
    Replay replay = read();

    EXPECT_GT(replay.timed.size(), 8'192u);
    ASSERT_EQ(replay.checkpoints.size(), replay.timed.size() / replay::CHECKPOINT_EVERY);
    for (std::size_t i {0}; i < replay.checkpoints.size(); ++i) {
        EXPECT_EQ(replay.checkpoints[i].record, 4'095 + i * replay::CHECKPOINT_EVERY);
        EXPECT_EQ(replay.checkpoints[i].book, replay.timed[replay.checkpoints[i].record].book);
    }

    // The paths all happen in a day like this
    EXPECT_GT(result_.counts.uCancelAdd, 0u);
    EXPECT_GT(result_.counts.uKeep + result_.counts.uMove, 0u);
    EXPECT_GT(result_.counts.iocGroups, 0u);
    EXPECT_GT(result_.counts.droppedOrders, 0u);
    EXPECT_GT(result_.counts.cPrint, 0u);
    EXPECT_EQ(result_.timedRecords, replay.timed.size());
    EXPECT_EQ(result_.checkpoints, replay.checkpoints.size());
    EXPECT_EQ(replay.books[0].timed_records + replay.books[1].timed_records, replay.timed.size());
}

TEST_F(ItchConvert, RandomDay_ClippedToANarrowBand_StillReplaysExactly) {
    makeRandomDay(stream_, 20'000, 7);
    options_.stocks = {"AAAA", "BBBB"};
    options_.clipBand = 30;

    ASSERT_EQ(run(), 0);

    EXPECT_GT(result_.counts.clipDroppedOrders, 0u);
    EXPECT_GT(result_.counts.clipDroppedMessages, 0u);
    for (const convert::ItchBookInfo& book : result_.books) {
        EXPECT_GE(book.minPrice, book.clipLow);
        EXPECT_LE(book.maxPrice, book.clipHigh);
    }
}

TEST_F(ItchConvert, Verify_RecordWithAWrongID_Fails) {
    makeRandomDay(stream_, 2'000, 3);
    options_.stocks = {"AAAA"};

    ASSERT_EQ(run(), 0);
    std::string message;
    EXPECT_TRUE(convert::verifyReplay(options_.out, message)) << message;

    // The ID of the first timed record, in the file
    Replay replay = read();
    std::uint64_t offset = replay::HEADER_SIZE + replay.snapshot.size() * sizeof(bench_record) + 16;
    std::fstream file(options_.out, std::ios::in | std::ios::out | std::ios::binary);
    file.seekp(static_cast<std::streamoff>(offset));
    std::uint64_t wrong = replay.timed[0].id + 1'000;
    file.write(reinterpret_cast<const char*>(&wrong), sizeof wrong);
    file.close();

    EXPECT_FALSE(convert::verifyReplay(options_.out, message));
    EXPECT_FALSE(message.empty());
}
