#include "coinbase_convert.hpp"

#include "replay_format.hpp"
#include "sha256.hpp"

#include <gtest/gtest.h>
#include <zlib.h>

#include <unistd.h>

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

constexpr std::uint64_t FIRST_SEQUENCE = 1'000;

// The bids and asks of the book most tests start from: ids 1 to 5 in the snapshot, 100.00 is the best bid
struct Resting {
    std::string price;
    std::string size;
    int id;
};

const std::vector<Resting> BIDS = {{"100.00", "1.00000000", 1}, {"99.00", "2.00000000", 2}};
const std::vector<Resting> ASKS = {{"101.00", "0.50000000", 3}, {"101.00", "0.70000000", 4}, {"102.00", "1.00000000", 5}};

std::string uuid(int number) {
    char text[40];
    std::snprintf(text, sizeof text, "00000000-0000-4000-8000-%012d", number);
    return text;
}

std::string gzip(const std::string& text) {
    z_stream stream {};
    deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);

    std::string out(deflateBound(&stream, static_cast<uLong>(text.size())) + 64, '\0');
    stream.next_in = reinterpret_cast<Bytef*>(const_cast<char*>(text.data()));
    stream.avail_in = static_cast<uInt>(text.size());
    stream.next_out = reinterpret_cast<Bytef*>(out.data());
    stream.avail_out = static_cast<uInt>(out.size());
    deflate(&stream, Z_FINISH);

    out.resize(stream.total_out);
    deflateEnd(&stream);
    return out;
}

// Builds the lines of a day: "local_timestamp {json}", sequence numbers counting up
class Stream {
    private:
        std::string text_;
        std::uint64_t sequence_ {FIRST_SEQUENCE};

        static std::string levels(const std::vector<Resting>& side) {
            std::string out = "[";
            for (std::size_t i {0}; i < side.size(); ++i)
                out += std::string(i ? "," : "") + "[\"" + side[i].price + "\",\"" + side[i].size + "\",\"" + uuid(side[i].id) + "\"]";
            return out + "]";
        }

        void add(const std::string& json) {
            text_ += "2026-11-01T00:00:00.0000000Z " + json + "\n";
        }

        std::string tail() {
            return ",\"product_id\":\"BTC-USD\",\"time\":\"2026-11-01T00:00:00.000000Z\",\"sequence\":" + std::to_string(sequence_++) + "}";
        }

    public:
        std::uint64_t next() const {return sequence_;}

        void raw(const std::string& line) {text_ += line + "\n";}

        // The snapshot is of an earlier sequence than the lines around it when asked so
        void snapshot(std::uint64_t sequence, const std::vector<Resting>& bids = BIDS, const std::vector<Resting>& asks = ASKS) {
            add("{\"type\":\"full_snapshot\",\"generated\":true,\"product_id\":\"BTC-USD\",\"bids\":" + levels(bids)
                    + ",\"asks\":" + levels(asks) + ",\"sequence\":" + std::to_string(sequence) + "}");
        }

        void received(int id, const char* side, const std::string& price, const std::string& size) {
            add("{\"order_id\":\"" + uuid(id) + "\",\"order_type\":\"limit\",\"size\":\"" + size + "\",\"price\":\"" + price
                    + "\",\"type\":\"received\",\"side\":\"" + side + "\"" + tail());
        }

        void receivedMarket(int id, const char* side, const std::string& size) {
            add("{\"order_id\":\"" + uuid(id) + "\",\"order_type\":\"market\",\"size\":\"" + size
                    + "\",\"type\":\"received\",\"side\":\"" + side + "\"" + tail());
        }

        void open(int id, const char* side, const std::string& price, const std::string& size) {
            add("{\"price\":\"" + price + "\",\"order_id\":\"" + uuid(id) + "\",\"remaining_size\":\"" + size
                    + "\",\"type\":\"open\",\"side\":\"" + side + "\"" + tail());
        }

        void canceled(int id, const char* side, const std::string& price, const std::string& size) {
            add("{\"order_id\":\"" + uuid(id) + "\",\"reason\":\"canceled\",\"price\":\"" + price + "\",\"remaining_size\":\""
                    + size + "\",\"type\":\"done\",\"side\":\"" + side + "\"" + tail());
        }

        void filled(int id, const char* side, const std::string& price = "") {
            add("{\"order_id\":\"" + uuid(id) + "\",\"reason\":\"filled\"" + (price.empty() ? "" : ",\"price\":\"" + price + "\"")
                    + ",\"remaining_size\":\"0\",\"type\":\"done\",\"side\":\"" + side + "\"" + tail());
        }

        // side is the side of the maker
        void match(int maker, int taker, const char* side, const std::string& price, const std::string& size) {
            add("{\"trade_id\":1,\"maker_order_id\":\"" + uuid(maker) + "\",\"taker_order_id\":\"" + uuid(taker) + "\",\"size\":\""
                    + size + "\",\"price\":\"" + price + "\",\"type\":\"match\",\"side\":\"" + side + "\"" + tail());
        }

        void change(int id, const char* side, const std::string& oldSize, const std::string& newSize, const std::string& oldPrice,
                const std::string& newPrice, const char* reason = "modify_order") {
            add("{\"old_size\":\"" + oldSize + "\",\"new_size\":\"" + newSize + "\",\"old_price\":\"" + oldPrice
                    + "\",\"new_price\":\"" + newPrice + "\",\"order_id\":\"" + uuid(id) + "\",\"reason\":\"" + reason
                    + "\",\"type\":\"change\",\"side\":\"" + side + "\"" + tail());
        }

        const std::string& text() const {return text_;}
};

struct Replay {
    replay::Header header;
    std::vector<bench_book_entry> books;
    std::vector<bench_record> snapshot;
    std::vector<bench_record> timed;
    std::vector<bench_checkpoint> checkpoints;
};

Replay readReplay(const std::string& path) {
    replay::ReplayReader reader(path);
    Replay replay;
    replay.header = reader.header();
    replay.books = reader.books();
    replay.checkpoints = reader.checkpoints();

    std::vector<bench_record> chunk(1 << 12);
    while (std::size_t count = reader.readSnapshot(chunk.data(), chunk.size()))
        replay.snapshot.insert(replay.snapshot.end(), chunk.begin(), chunk.begin() + count);
    while (std::size_t count = reader.readTimed(chunk.data(), chunk.size()))
        replay.timed.insert(replay.timed.end(), chunk.begin(), chunk.begin() + count);
    return replay;
}

class CoinbaseConvertTest : public ::testing::Test {
    protected:
        std::filesystem::path dir_;
        convert::CoinbaseOptions options_;
        convert::CoinbaseResult result_;
        Stream stream_;

        void SetUp() override {
            dir_ = std::filesystem::temp_directory_path() / ("coinbase_convert_test_" + std::to_string(::getpid()) + "_"
                    + ::testing::UnitTest::GetInstance()->current_test_info()->name());
            std::filesystem::create_directories(dir_);
            options_.out = (dir_ / "out.rpl").string();
            options_.verify = true;
            options_.unit = 100; // most tests are written in microbitcoins
        }

        void TearDown() override {
            std::filesystem::remove_all(dir_);
        }

        std::string writeGz(const std::string& name, const std::string& text) {
            std::string path = (dir_ / name).string();
            std::ofstream(path, std::ios::binary) << gzip(text);
            return path;
        }

        // Converts the stream, with the verification of the written file on
        int run() {
            options_.inputs = {writeGz("00.ndjson.gz", stream_.text())};
            return convert::runCoinbase(options_, &result_);
        }

        Replay replay() {return readReplay(options_.out);}

        // The snapshot, then what the test adds
        void startBook() {stream_.snapshot(FIRST_SEQUENCE - 1);}

        static bool isSell(const bench_record& record) {return (record.flags & BENCH_FLAG_SELL) != 0;}
        static bool hasFlag(const bench_record& record, unsigned flag) {return (record.flags & flag) != 0;}
};

}

// --------------------------
// Snapshot and adds
// --------------------------

TEST_F(CoinbaseConvertTest, Snapshot_ListedOrders_LoadInListOrderWithDenseIDs) {
    startBook();

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.snapshot.size(), 5u);
    for (std::size_t i {0}; i < 5; ++i) {
        EXPECT_EQ(r.snapshot[i].op, BENCH_OP_ADD);
        EXPECT_EQ(r.snapshot[i].id, i + 1);
        EXPECT_TRUE(hasFlag(r.snapshot[i], BENCH_FLAG_NEW_ID));
    }
    EXPECT_EQ(r.snapshot[0].price, 10'000);
    EXPECT_EQ(r.snapshot[0].qty, 1'000'000u);
    EXPECT_FALSE(isSell(r.snapshot[1]));
    EXPECT_TRUE(isSell(r.snapshot[2]));
    EXPECT_EQ(r.snapshot[3].price, 10'100);
    EXPECT_EQ(r.snapshot[3].qty, 700'000u);
    EXPECT_TRUE(r.timed.empty());
    EXPECT_EQ(r.header.kind, replay::coinbase);
    EXPECT_EQ(r.header.books, 1u);
    EXPECT_EQ(r.header.minPrice, 9'900);
    EXPECT_EQ(r.header.maxPrice, 10'200);
}

TEST_F(CoinbaseConvertTest, Open_AfterReceived_BecomesAnAddAtTheTail) {
    startBook();
    stream_.received(10, "buy", "100.00", "0.25000000");
    stream_.open(10, "buy", "100.00", "0.25000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_ADD);
    EXPECT_EQ(r.timed[0].id, 6u);
    EXPECT_EQ(r.timed[0].price, 10'000);
    EXPECT_EQ(r.timed[0].qty, 250'000u);
    EXPECT_FALSE(isSell(r.timed[0]));
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_EQ(result_.counts.add, 1u);
    EXPECT_EQ(result_.counts.received, 1u);
}

TEST_F(CoinbaseConvertTest, Open_CrossingTheBook_IsDroppedWithItsLaterMessages) {
    startBook();
    stream_.received(10, "buy", "101.00", "0.25000000");
    stream_.open(10, "buy", "101.00", "0.25000000");
    stream_.canceled(10, "buy", "101.00", "0.25000000");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.droppedOrders, 1u);
    EXPECT_EQ(result_.counts.droppedMessages, 1u);
}

TEST_F(CoinbaseConvertTest, Done_Canceled_BecomesACancelWithTheModelsValues) {
    startBook();
    stream_.canceled(2, "buy", "99.00", "2.00000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_CANCEL);
    EXPECT_EQ(r.timed[0].id, 2u);
    EXPECT_EQ(r.timed[0].price, 9'900);
    EXPECT_EQ(r.timed[0].qty, 2'000'000u);
    EXPECT_FALSE(isSell(r.timed[0]));
    EXPECT_EQ(result_.counts.cancel, 1u);
}

TEST_F(CoinbaseConvertTest, Done_ForAnOrderNeverOpened_OnlyErasesIt) {
    startBook();
    stream_.received(10, "buy", "100.00", "0.25000000");
    stream_.canceled(10, "buy", "100.00", "0.25000000");
    stream_.receivedMarket(11, "sell", "0.10000000");
    stream_.filled(11, "sell");
    stream_.canceled(77, "buy", "100.00", "1.00000000");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.doneUnknown, 1u);
    EXPECT_EQ(result_.counts.receivedMarket, 1u);
}

// --------------------------
// Matches
// --------------------------

TEST_F(CoinbaseConvertTest, Match_ExactGroup_IsOneIOC) {
    startBook();
    stream_.receivedMarket(10, "sell", "1.50000000");
    stream_.match(1, 10, "buy", "100.00", "1.00000000");
    stream_.filled(1, "buy", "100.00");
    stream_.match(2, 10, "buy", "99.00", "0.50000000");
    stream_.filled(10, "sell");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    const bench_record& ioc = r.timed[0];
    EXPECT_EQ(ioc.op, BENCH_OP_IOC);
    EXPECT_TRUE(isSell(ioc));
    EXPECT_TRUE(hasFlag(ioc, BENCH_FLAG_NEW_ID));
    EXPECT_TRUE(hasFlag(ioc, BENCH_FLAG_FROM_EXEC));
    EXPECT_EQ(ioc.price, 9'900);
    EXPECT_EQ(ioc.qty, 1'500'000u);
    EXPECT_EQ(ioc.aux, 1'500'000u);
    EXPECT_EQ(ioc.id, 6u);
    EXPECT_EQ(result_.counts.iocGroups, 1u);
    EXPECT_EQ(result_.counts.iocGroupFills, 2u);
    EXPECT_EQ(result_.counts.iocFill, 0u);
}

TEST_F(CoinbaseConvertTest, Match_AgainstTheNextOrderInTheQueue_IsOneIOCOfTheHead) {
    startBook();

    // Order 3 is the head of the best ask and takes the whole match
    stream_.match(3, 10, "sell", "101.00", "0.20000000");
    stream_.filled(10, "buy");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_IOC);
    EXPECT_FALSE(isSell(r.timed[0]));
    EXPECT_EQ(r.timed[0].qty, 200'000u);
    EXPECT_EQ(result_.counts.iocGroups, 1u);
}

TEST_F(CoinbaseConvertTest, Match_SkippingTheHeadOfALevel_IsOneFallbackModifyPerFill) {
    startBook();

    // The engine would take order 3 first, so the group is not exact
    stream_.match(4, 10, "sell", "101.00", "0.20000000");
    stream_.filled(10, "buy");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_MODIFY);
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_FROM_EXEC));
    EXPECT_FALSE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_EQ(r.timed[0].id, 4u);
    EXPECT_EQ(r.timed[0].qty, 500'000u);
    EXPECT_EQ(result_.counts.iocGroups, 0u);
    EXPECT_EQ(result_.counts.execNotEngineHead, 1u);
    EXPECT_EQ(result_.counts.execFallbackModify, 1u);
}

TEST_F(CoinbaseConvertTest, Match_GroupThatIsNotExact_HeadFillsAreIOCsAndTheRestFallBack) {
    startBook();

    // Order 3 is the head of the best level; order 5 is behind order 4
    stream_.match(3, 10, "sell", "101.00", "0.10000000");
    stream_.match(5, 10, "sell", "102.00", "1.00000000");
    stream_.filled(5, "sell", "102.00");
    stream_.filled(10, "buy");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 2u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_IOC);
    EXPECT_EQ(r.timed[0].price, 10'100);
    EXPECT_EQ(r.timed[0].qty, 100'000u);
    EXPECT_EQ(r.timed[1].op, BENCH_OP_CANCEL);
    EXPECT_TRUE(hasFlag(r.timed[1], BENCH_FLAG_FROM_EXEC));
    EXPECT_EQ(r.timed[1].id, 5u);
    EXPECT_EQ(result_.counts.iocFill, 1u);
    EXPECT_EQ(result_.counts.execFallbackCancel, 1u);
    EXPECT_EQ(result_.counts.iocGroups, 0u);
}

TEST_F(CoinbaseConvertTest, Match_TwoMatchesAgainstOneMaker_AreOneFill) {
    startBook();
    stream_.match(3, 10, "sell", "101.00", "0.10000000");
    stream_.match(3, 10, "sell", "101.00", "0.15000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_IOC);
    EXPECT_EQ(r.timed[0].qty, 250'000u);
    EXPECT_EQ(result_.counts.iocGroupFills, 1u);
}

TEST_F(CoinbaseConvertTest, Match_TwoTakers_AreTwoGroups) {
    startBook();
    stream_.match(3, 10, "sell", "101.00", "0.10000000");
    stream_.match(3, 11, "sell", "101.00", "0.10000000");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(replay().timed.size(), 2u);
    EXPECT_EQ(result_.counts.iocGroups, 2u);
}

TEST_F(CoinbaseConvertTest, Match_DustFill_GivesNoRecordAndIsCounted) {
    startBook();

    // 50 satoshis of an order of 1 BTC does not change its quantity in units
    stream_.match(1, 10, "buy", "100.00", "0.00000050");
    stream_.filled(10, "sell");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.dustFills, 1u);
}

TEST_F(CoinbaseConvertTest, Match_DustThenALargerFill_TheDecrementsKeepTheExactSize) {
    startBook();

    // 1 BTC is 1,000,000 units. Two dust fills leave 99,999,950 satoshis (still 1,000,000 units),
    // and the next 0.5 BTC leaves 49,999,950 satoshis: 500,000 units, so it takes 500,000.
    stream_.match(1, 10, "buy", "100.00", "0.00000030");
    stream_.match(1, 10, "buy", "100.00", "0.00000020");
    stream_.match(1, 10, "buy", "100.00", "0.50000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].qty, 500'000u);
    EXPECT_EQ(result_.counts.dustFills, 2u);
}

TEST_F(CoinbaseConvertTest, Match_UnknownMaker_IsCountedAndNothingIsWritten) {
    startBook();
    stream_.match(99, 10, "buy", "100.00", "0.10000000");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.matchUnknownMaker, 1u);
}

TEST_F(CoinbaseConvertTest, Match_FilledMakerThenItsDone_LeavesNothingResting) {
    startBook();
    stream_.receivedMarket(10, "sell", "1.00000000");
    stream_.match(1, 10, "buy", "100.00", "1.00000000");
    stream_.filled(1, "buy", "100.00");
    stream_.filled(10, "sell");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.doneFilledResting, 0u);
    EXPECT_EQ(result_.counts.doneUnknown, 0u);
    EXPECT_EQ(replay().checkpoints.size(), 0u);
}

// --------------------------
// Changes
// --------------------------

TEST_F(CoinbaseConvertTest, Change_SamePriceSmaller_ModifiesKeepingTheID) {
    startBook();
    stream_.change(1, "buy", "1.00000000", "0.60000000", "100.00", "100.00");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_MODIFY);
    EXPECT_EQ(r.timed[0].id, 1u);
    EXPECT_EQ(r.timed[0].qty, 600'000u);
    EXPECT_EQ(r.timed[0].price, 10'000);
    EXPECT_FALSE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_FALSE(hasFlag(r.timed[0], BENCH_FLAG_MODIFY_MOVE));
    EXPECT_EQ(result_.counts.changeKeep, 1u);
}

TEST_F(CoinbaseConvertTest, Change_SamePriceSameUnits_IsANoopModify) {
    startBook();
    stream_.change(1, "buy", "1.00000000", "0.99999990", "100.00", "100.00");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_MODIFY);
    EXPECT_EQ(r.timed[0].qty, 1'000'000u);
    EXPECT_FALSE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_EQ(result_.counts.changeNoop, 1u);
}

TEST_F(CoinbaseConvertTest, Change_SamePriceLarger_GetsANewIDAndLosesItsPlace) {
    startBook();
    stream_.change(1, "buy", "1.00000000", "1.20000000", "100.00", "100.00");
    stream_.canceled(1, "buy", "100.00", "1.20000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 2u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_MODIFY);
    EXPECT_EQ(r.timed[0].id, 1u);
    EXPECT_EQ(r.timed[0].qty, 1'200'000u);
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_MODIFY_MOVE));

    // The cancel finds the order under its new ID
    EXPECT_EQ(r.timed[1].op, BENCH_OP_CANCEL);
    EXPECT_EQ(r.timed[1].id, 6u);
    EXPECT_EQ(result_.counts.changeUp, 1u);
    EXPECT_EQ(result_.counts.doneSizeMismatch, 0u);
}

TEST_F(CoinbaseConvertTest, Change_NewPrice_MovesWithANewID) {
    startBook();
    stream_.change(1, "buy", "1.00000000", "1.00000000", "100.00", "98.50");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_MODIFY);
    EXPECT_EQ(r.timed[0].price, 9'850);
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_NEW_ID));
    EXPECT_TRUE(hasFlag(r.timed[0], BENCH_FLAG_MODIFY_MOVE));
    EXPECT_EQ(result_.counts.changeMove, 1u);
}

TEST_F(CoinbaseConvertTest, Change_NewPriceThatCrosses_CancelsTheOrderAndDropsTheRest) {
    startBook();
    stream_.change(1, "buy", "1.00000000", "1.00000000", "100.00", "101.50");
    stream_.canceled(1, "buy", "101.50", "1.00000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_CANCEL);
    EXPECT_EQ(r.timed[0].id, 1u);
    EXPECT_EQ(r.timed[0].price, 10'000);
    EXPECT_EQ(result_.counts.changeCrossing, 1u);
    EXPECT_EQ(result_.counts.droppedOrders, 1u);
    EXPECT_EQ(result_.counts.droppedMessages, 1u);
}

TEST_F(CoinbaseConvertTest, Change_ForAnUnknownOrder_IsCounted) {
    startBook();
    stream_.change(77, "buy", "1.00000000", "0.50000000", "100.00", "100.00");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.changeUnknown, 1u);
}

TEST_F(CoinbaseConvertTest, Change_ModifiedOrderThatTradesFirst_IsCancelledTradedAndRestsAgain) {
    startBook();

    // Order 5, an ask at 102.00, is modified down to 99.50 and crosses both bids: it takes 1.00 at
    // 100.00 and 0.50 at 99.00, and the remaining 0.25 rests at 99.50
    stream_.match(1, 5, "buy", "100.00", "1.00000000");
    stream_.filled(1, "buy", "100.00");
    stream_.match(2, 5, "buy", "99.00", "0.50000000");
    stream_.change(5, "sell", "1.00000000", "0.25000000", "102.00", "99.50", "remainder_after_modification");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 3u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_CANCEL);
    EXPECT_EQ(r.timed[0].id, 5u);
    EXPECT_EQ(r.timed[0].price, 10'200);
    EXPECT_EQ(r.timed[1].op, BENCH_OP_IOC);
    EXPECT_TRUE(isSell(r.timed[1]));
    EXPECT_EQ(r.timed[1].qty, 1'500'000u);
    EXPECT_EQ(r.timed[1].price, 9'900);
    EXPECT_EQ(r.timed[2].op, BENCH_OP_ADD);
    EXPECT_TRUE(isSell(r.timed[2]));
    EXPECT_EQ(r.timed[2].price, 9'950);
    EXPECT_EQ(r.timed[2].qty, 250'000u);
    EXPECT_EQ(result_.counts.takerRestingCancelled, 1u);
    EXPECT_EQ(result_.counts.changeRemainder, 1u);
}

// --------------------------
// Prices and sizes that do not fit
// --------------------------

TEST_F(CoinbaseConvertTest, Received_PriceOverInt32Cents_IsSkippedWithItsLaterMessages) {
    startBook();

    // 30,000,000.00 dollars is 3e9 cents
    stream_.received(10, "sell", "30000000.00", "0.10000000");
    stream_.open(10, "sell", "30000000.00", "0.10000000");
    stream_.change(10, "sell", "0.10000000", "0.05000000", "30000000.00", "30000000.00");
    stream_.match(10, 11, "sell", "30000000.00", "0.01000000");
    stream_.canceled(10, "sell", "30000000.00", "0.05000000");

    ASSERT_EQ(run(), 0);

    EXPECT_TRUE(replay().timed.empty());
    EXPECT_EQ(result_.counts.priceSkippedOrders, 1u);
    EXPECT_EQ(result_.counts.priceSkippedMessages, 4u);
}

TEST_F(CoinbaseConvertTest, Received_PriceOverOneMillionDollars_IsKept) {
    startBook();
    stream_.received(10, "sell", "1500000.00", "0.10000000");
    stream_.open(10, "sell", "1500000.00", "0.10000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].price, 150'000'000);
    EXPECT_EQ(result_.counts.priceSkippedOrders, 0u);
}

TEST_F(CoinbaseConvertTest, Open_HugeOrder_IsClippedToTheLargestQuantityAndFillsStayExact) {
    startBook();

    // 4,947 BTC is 4.947e9 units; a fill of 1 BTC leaves it above the clip, so nothing changes
    stream_.open(10, "buy", "98.00", "4947.00000000");
    stream_.match(10, 11, "buy", "98.00", "1.00000000");
    stream_.canceled(10, "buy", "98.00", "4946.00000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 2u);
    EXPECT_EQ(r.timed[0].qty, UINT32_MAX);
    EXPECT_EQ(r.timed[1].op, BENCH_OP_CANCEL);
    EXPECT_EQ(r.timed[1].qty, UINT32_MAX);
    EXPECT_EQ(result_.counts.clippedSizes, 1u);
    EXPECT_EQ(result_.counts.dustFills, 1u);
}

// --------------------------
// Lines
// --------------------------

TEST_F(CoinbaseConvertTest, Line_WithNoSpace_IsMalformed) {
    startBook();
    stream_.raw("garbage-without-a-space");
    stream_.raw("2026-11-01T00:00:00Z {\"type\":\"open\"");
    stream_.raw("2026-11-01T00:00:00Z not json");
    stream_.raw("");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.malformed, 3u);
    EXPECT_EQ(result_.counts.blank, 1u);
    EXPECT_TRUE(replay().timed.empty());
}

TEST_F(CoinbaseConvertTest, Line_WithABadPrice_IsMalformed) {
    startBook();
    stream_.open(10, "buy", "98.005", "1.00000000");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.malformed, 1u);
    EXPECT_TRUE(replay().timed.empty());
}

TEST_F(CoinbaseConvertTest, Line_OtherProductAndUnknownType_AreCounted) {
    startBook();
    stream_.raw("2026-11-01T00:00:00Z {\"type\":\"open\",\"product_id\":\"ETH-USD\",\"sequence\":5}");
    stream_.raw("2026-11-01T00:00:00Z {\"type\":\"activate\",\"product_id\":\"BTC-USD\",\"sequence\":" + std::to_string(stream_.next()) + "}");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.otherProduct, 1u);
    EXPECT_EQ(result_.counts.otherTypes.at("activate"), 1u);
}

// --------------------------
// Sequence and snapshots
// --------------------------

TEST_F(CoinbaseConvertTest, Snapshot_LinesBeforeItWithALaterSequence_AreAppliedAfterIt) {
    // Two messages come before the snapshot line: one older than the snapshot, one newer
    stream_.canceled(1, "buy", "100.00", "1.00000000");
    stream_.open(10, "buy", "98.00", "0.30000000");
    stream_.snapshot(FIRST_SEQUENCE);

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.snapshot.size(), 5u);
    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_ADD);
    EXPECT_EQ(r.timed[0].price, 9'800);
    EXPECT_EQ(result_.counts.beforeSnapshot, 1u);
    EXPECT_TRUE(result_.foundSnapshot);
    EXPECT_EQ(result_.snapshotSequence, FIRST_SEQUENCE);
}

TEST_F(CoinbaseConvertTest, Sequence_MissingNumbers_AreReportedAsGaps) {
    startBook();
    stream_.open(10, "buy", "98.00", "0.30000000");
    stream_.raw("2026-11-01T00:00:00Z {\"order_id\":\"" + uuid(11) + "\",\"price\":\"97.00\",\"remaining_size\":\"0.1\",\"type\":\"open\","
            "\"side\":\"buy\",\"product_id\":\"BTC-USD\",\"sequence\":" + std::to_string(stream_.next() + 5) + "}");

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.sequenceGaps, 1u);
    EXPECT_EQ(result_.counts.sequenceMissing, 5u);
}

TEST_F(CoinbaseConvertTest, Snapshot_LaterOne_IsOnlyComparedWithTheModel) {
    startBook();
    stream_.canceled(2, "buy", "99.00", "2.00000000");

    // The same book as the first snapshot, plus an order the model does not have, with a size that differs
    std::vector<Resting> bids = BIDS;
    bids[0].size = "0.90000000";
    bids.push_back({"98.00", "1.00000000", 40});
    stream_.snapshot(FIRST_SEQUENCE - 1, bids, ASKS);

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(replay().timed.size(), 1u);
    EXPECT_EQ(result_.counts.laterSnapshots, 1u);
    EXPECT_EQ(result_.counts.laterSizeDiffers, 1u);
    EXPECT_EQ(result_.counts.laterMissingInModel, 2u); // order 40, and order 2 which the model has cancelled
    EXPECT_EQ(result_.counts.laterOnlyInModel, 0u);
}

TEST_F(CoinbaseConvertTest, Snapshot_NoneInTheInput_StartsWithAnEmptyBook) {
    stream_.open(10, "buy", "98.00", "0.30000000");
    stream_.open(11, "sell", "99.00", "0.30000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    EXPECT_FALSE(result_.foundSnapshot);
    EXPECT_TRUE(r.snapshot.empty());
    ASSERT_EQ(r.timed.size(), 2u);
    EXPECT_EQ(r.timed[0].id, 1u);
    EXPECT_EQ(r.timed[1].id, 2u);
}

// --------------------------
// Files
// --------------------------

TEST_F(CoinbaseConvertTest, Files_SeveralInOrder_AreHashedAsOneAndRead) {
    startBook();
    stream_.open(10, "buy", "98.00", "0.30000000");

    // The second hour continues the sequence
    std::string path1 = writeGz("00.ndjson.gz", stream_.text());
    std::string line = "2026-11-01T01:00:00Z {\"order_id\":\"" + uuid(11) + "\",\"price\":\"97.00\",\"remaining_size\":\"0.1\",\"type\":\"open\","
            "\"side\":\"buy\",\"product_id\":\"BTC-USD\",\"sequence\":" + std::to_string(stream_.next()) + "}\n";
    std::string path2 = writeGz("01.ndjson.gz", line);

    options_.inputs = {path1, path2};
    ASSERT_EQ(convert::runCoinbase(options_, &result_), 0);

    std::string raw;
    for (const std::string& path : options_.inputs) {
        std::ifstream file(path, std::ios::binary);
        std::stringstream text;
        text << file.rdbuf();
        raw += text.str();
    }
    convert::Sha256 sha;
    sha.update(raw.data(), raw.size());

    EXPECT_EQ(result_.sha256, convert::Sha256::toHex(sha.digest()));
    EXPECT_EQ(result_.sourceBytes, raw.size());
    EXPECT_EQ(replay().timed.size(), 2u);
    EXPECT_EQ(result_.counts.sequenceGaps, 0u);
}

TEST_F(CoinbaseConvertTest, MaxLines_Limit_StopsReading) {
    startBook();
    stream_.open(10, "buy", "98.00", "0.30000000");
    stream_.open(11, "buy", "97.00", "0.30000000");
    stream_.open(12, "buy", "96.00", "0.30000000");
    options_.maxLines = 3;

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(replay().timed.size(), 2u);
    EXPECT_EQ(result_.counts.lines, 3u);
}

TEST_F(CoinbaseConvertTest, Input_MissingFile_ExitsWithTwo) {
    options_.inputs = {(dir_ / "missing.gz").string()};

    EXPECT_EQ(convert::runCoinbase(options_, &result_), 2);
}

// --------------------------
// Clipping
// --------------------------

TEST_F(CoinbaseConvertTest, ClipBand_OrderOutsideTheBand_IsDroppedWithItsLaterMessages) {
    startBook();

    // The best prices span 100.00 to 101.00, so a band of 600 cents is centred on 100.50
    stream_.open(10, "buy", "98.00", "0.30000000");
    stream_.open(11, "buy", "90.00", "0.30000000");
    stream_.canceled(11, "buy", "90.00", "0.30000000");
    options_.clipBand = 600;

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    EXPECT_EQ(result_.clipLow, 10'050 - 300);
    EXPECT_EQ(result_.clipHigh, 10'050 - 300 + 599);
    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].price, 9'800);
    EXPECT_EQ(r.snapshot.size(), 5u);
    EXPECT_EQ(result_.counts.clipDroppedOrders, 1u);
    EXPECT_EQ(result_.counts.clipDroppedMessages, 1u);
}

TEST_F(CoinbaseConvertTest, ClipBand_ExecutionOfAnOrderOutside_IsLeftOutOfTheIOC) {
    startBook();
    options_.clipBand = 150;

    // The best bid falls to 99.00 once order 1 is taken, so the best prices span 99.00 to 101.00 and
    // the band is 99.25 to 100.74: only order 1 stays in the book, and the match with order 2 is dropped
    stream_.receivedMarket(10, "sell", "1.50000000");
    stream_.match(1, 10, "buy", "100.00", "1.00000000");
    stream_.match(2, 10, "buy", "99.00", "0.50000000");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_IOC);
    EXPECT_EQ(r.timed[0].qty, 1'000'000u);
    EXPECT_EQ(result_.counts.clipDroppedMessages, 1u);
    EXPECT_EQ(result_.counts.clipDroppedOrders, 4u);
}

// --------------------------
// Statistics
// --------------------------

TEST_F(CoinbaseConvertTest, Sidecar_Written_HasTheCountsAndTheFlowStatistics) {
    startBook();
    stream_.open(10, "buy", "100.00", "0.25000000");
    stream_.canceled(10, "buy", "100.00", "0.25000000");

    ASSERT_EQ(run(), 0);

    // Of the sizes in the book, 1.00 BTC (orders 1 and 5) and 0.70 BTC (order 4) are in the bucket of 2^26 satoshis
    std::ifstream file(options_.out + ".json");
    std::stringstream text;
    text << file.rdbuf();
    std::string json = text.str();

    EXPECT_NE(json.find("\"unit_satoshis\": 100"), std::string::npos);
    EXPECT_NE(json.find("\"flow\": {"), std::string::npos);
    EXPECT_NE(json.find("\"add_distance\""), std::string::npos);
    EXPECT_NE(json.find("\"order_size_log2_satoshis\""), std::string::npos);
    EXPECT_NE(json.find("\"add\": 1"), std::string::npos);
    EXPECT_NE(json.find("\"malformed\": 0"), std::string::npos);
    EXPECT_EQ(result_.timedRecords, 2u);
    EXPECT_EQ(result_.counts.orderSizes[26], 3u);
}

TEST_F(CoinbaseConvertTest, Checkpoints_EveryFourThousandNinetySixRecords_MatchTheEngine) {
    startBook();

    // 4,100 adds and cancels at one level, so one checkpoint falls in the stream and verify checks it
    for (int i {0}; i < 2'050; ++i) {
        stream_.open(100 + i, "buy", "98.00", "0.01000000");
        stream_.canceled(100 + i, "buy", "98.00", "0.01000000");
    }

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.timedRecords, 4'100u);
    EXPECT_EQ(replay().checkpoints.size(), 1u);
}

// --------------------------
// Unit
// --------------------------

TEST_F(CoinbaseConvertTest, Unit_OneSatoshi_SmallFillsAreNotDust) {
    startBook();
    options_.unit = 1;

    // 50 satoshis of an order of 1 BTC
    stream_.match(1, 10, "buy", "100.00", "0.00000050");
    stream_.filled(10, "sell");

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.snapshot.size(), 5u);
    EXPECT_EQ(r.snapshot[0].qty, 100'000'000u);
    ASSERT_EQ(r.timed.size(), 1u);
    EXPECT_EQ(r.timed[0].op, BENCH_OP_IOC);
    EXPECT_EQ(r.timed[0].qty, 50u);
    EXPECT_EQ(result_.counts.dustFills, 0u);
}

TEST_F(CoinbaseConvertTest, Unit_OneSatoshi_OrderAboveTheClipIsCountedAndClipped) {
    startBook();
    options_.unit = 1;
    stream_.open(10, "buy", "98.00", "42.94967296"); // 2^32 satoshis

    ASSERT_EQ(run(), 0);

    EXPECT_EQ(result_.counts.clippedSizes, 1u);
    EXPECT_EQ(replay().timed[0].qty, UINT32_MAX);
}

TEST_F(CoinbaseConvertTest, Unit_LevelTotalAboveTwoToThe32_WrapsLikeTheEngineAndVerifies) {
    startBook();
    options_.unit = 1;

    // 30 BTC is 3e9 satoshis: two of them at the best bid (with the 1 BTC there) are 6.1e9 units
    stream_.open(10, "buy", "100.00", "30.00000000");
    stream_.open(11, "buy", "100.00", "30.00000000");
    for (int i {0}; i < 2'050; ++i) {
        stream_.open(100 + i, "buy", "98.00", "0.01000000");
        stream_.canceled(100 + i, "buy", "98.00", "0.01000000");
    }

    ASSERT_EQ(run(), 0);
    Replay r = replay();

    ASSERT_EQ(r.checkpoints.size(), 1u);
    EXPECT_EQ(r.checkpoints[0].bid_qty, static_cast<std::uint32_t>(6'100'000'000ULL));
    EXPECT_LT(r.checkpoints[0].bid_qty, 6'100'000'000ULL);
}
