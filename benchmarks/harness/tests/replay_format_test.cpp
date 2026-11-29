#include "replay_format.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace {

constexpr std::size_t SNAPSHOT_COUNT = 300;
constexpr std::size_t TIMED_COUNT = 10'000;

bench_record makeRecord(std::size_t i) {
    bench_record record {};
    record.op = static_cast<std::uint8_t>(1 + i % 4);
    record.flags = static_cast<std::uint8_t>(i % 16);
    record.book = static_cast<std::uint16_t>(i % 3);
    record.price = static_cast<std::int32_t>(5'000 + i % 977);
    record.qty = static_cast<std::uint32_t>(i * 7 + 1);
    record.aux = static_cast<std::uint32_t>(i * 3);
    record.id = i * 1'000'003ULL + 17;
    return record;
}

std::vector<bench_record> makeRecords(std::size_t first, std::size_t count) {
    std::vector<bench_record> records;
    for (std::size_t i {0}; i < count; ++i) records.push_back(makeRecord(first + i));
    return records;
}

std::vector<bench_book_entry> makeBooks() {
    std::vector<bench_book_entry> books(3);
    const char* symbols[3] = {"NVDA", "AAPL", "BTC-USD"};
    for (std::size_t i {0}; i < 3; ++i) {
        std::strcpy(books[i].symbol, symbols[i]);
        books[i].source_tick = static_cast<std::int32_t>(100 * (i + 1));
        books[i].min_price = 5'000;
        books[i].max_price = 5'976;
        books[i].snapshot_records = 100;
        books[i].timed_records = 3'000 + i;
    }
    return books;
}

std::vector<bench_checkpoint> makeCheckpoints() {
    std::vector<bench_checkpoint> checkpoints;
    for (std::uint64_t record {4'095}; record < TIMED_COUNT; record += replay::CHECKPOINT_EVERY) {
        bench_checkpoint checkpoint {};
        checkpoint.record = record;
        checkpoint.book = static_cast<std::uint16_t>(record % 3);
        checkpoint.best_bid = static_cast<std::int32_t>(5'000 + record % 50);
        checkpoint.best_ask = checkpoint.best_bid + 2;
        checkpoint.bid_qty = static_cast<std::uint32_t>(record);
        checkpoint.ask_qty = static_cast<std::uint32_t>(record + 1);
        checkpoint.resting = static_cast<std::uint32_t>(record / 2);
        checkpoints.push_back(checkpoint);
    }
    return checkpoints;
}

void expectSameRecord(const bench_record& a, const bench_record& b) {
    EXPECT_EQ(a.op, b.op);
    EXPECT_EQ(a.flags, b.flags);
    EXPECT_EQ(a.book, b.book);
    EXPECT_EQ(a.price, b.price);
    EXPECT_EQ(a.qty, b.qty);
    EXPECT_EQ(a.aux, b.aux);
    EXPECT_EQ(a.id, b.id);
}

class ReplayFormat : public ::testing::Test {
    protected:
        std::filesystem::path path_;

        void SetUp() override {
            const auto* info = ::testing::UnitTest::GetInstance()->current_test_info();
            path_ = std::filesystem::temp_directory_path() / (std::string("bench_harness_") + info->name() + ".rpl");
        }

        void TearDown() override {std::filesystem::remove(path_);}

        void writeFile(replay::Header header) {
            replay::ReplayWriter writer(path_.string(), header);
            writer.addSnapshot(makeRecords(0, SNAPSHOT_COUNT).data(), SNAPSHOT_COUNT);
            auto timed = makeRecords(SNAPSHOT_COUNT, TIMED_COUNT);
            writer.addTimed(timed.data(), 5'000);
            writer.addTimed(timed.data() + 5'000, TIMED_COUNT - 5'000);
            writer.finish(makeBooks(), makeCheckpoints(), 0xDEADBEEFCAFEULL);
        }

        replay::Header sampleHeader() {
            replay::Header header = replay::makeHeader(replay::itch);
            header.seed = 12345;
            header.sourceSize = 987654321;
            for (int i {0}; i < 32; ++i) header.sourceSha256[i] = static_cast<std::uint8_t>(i * 3);
            replay::setName(header.sourceName, sizeof header.sourceName, "01302020.NASDAQ_ITCH50.gz");
            replay::setName(header.streamName, sizeof header.streamName, "NVDA");
            return header;
        }
};

}

// --------------------------
// Sizes
// --------------------------

TEST(ReplaySizes, Structs_HaveTheFormatSizes) {
    EXPECT_EQ(sizeof(bench_record), 24u);
    EXPECT_EQ(sizeof(bench_checkpoint), 32u);
    EXPECT_EQ(sizeof(bench_book_entry), 48u);
    EXPECT_EQ(sizeof(replay::Header), 256u);
    EXPECT_EQ(sizeof(replay::EndRecord), 16u);
}

TEST(ReplaySizes, MakeHeader_FillsMagicVersionAndSizes) {
    replay::Header header = replay::makeHeader(replay::generated);

    EXPECT_EQ(std::memcmp(header.magic, "OBREPLAY", 8), 0);
    EXPECT_EQ(header.version, 1u);
    EXPECT_EQ(header.headerSize, 256u);
    EXPECT_EQ(header.recordSize, 24u);
    EXPECT_EQ(header.kind, 3u);
    EXPECT_EQ(header.tick, 1);
}

TEST(ReplaySizes, SetName_TooLong_Throws) {
    char field[4];

    EXPECT_THROW(replay::setName(field, sizeof field, "ABCDE"), std::invalid_argument);
}

// --------------------------
// Round trip
// --------------------------

TEST_F(ReplayFormat, RoundTrip_File_EveryFieldIsEqual) {
    writeFile(sampleHeader());

    replay::ReplayReader reader(path_.string());
    const replay::Header& header = reader.header();
    EXPECT_EQ(header.kind, static_cast<std::uint32_t>(replay::itch));
    EXPECT_EQ(header.books, 3u);
    EXPECT_EQ(header.snapshotRecords, SNAPSHOT_COUNT);
    EXPECT_EQ(header.timedRecords, TIMED_COUNT);
    EXPECT_EQ(header.checkpointCount, makeCheckpoints().size());
    EXPECT_EQ(header.seed, 12345u);
    EXPECT_EQ(header.sourceSize, 987654321u);
    EXPECT_EQ(header.sourceSha256[31], 93);
    EXPECT_STREQ(header.sourceName, "01302020.NASDAQ_ITCH50.gz");
    EXPECT_STREQ(header.streamName, "NVDA");
    EXPECT_EQ(header.minPrice, 5'000);
    EXPECT_EQ(header.maxPrice, 5'976);
    EXPECT_EQ(reader.expectedChecksum(), 0xDEADBEEFCAFEULL);

    auto books = makeBooks();
    ASSERT_EQ(reader.books().size(), books.size());
    for (std::size_t i {0}; i < books.size(); ++i) {
        EXPECT_STREQ(reader.books()[i].symbol, books[i].symbol);
        EXPECT_EQ(reader.books()[i].source_tick, books[i].source_tick);
        EXPECT_EQ(reader.books()[i].min_price, books[i].min_price);
        EXPECT_EQ(reader.books()[i].max_price, books[i].max_price);
        EXPECT_EQ(reader.books()[i].snapshot_records, books[i].snapshot_records);
        EXPECT_EQ(reader.books()[i].timed_records, books[i].timed_records);
    }

    auto checkpoints = makeCheckpoints();
    ASSERT_EQ(reader.checkpoints().size(), checkpoints.size());
    for (std::size_t i {0}; i < checkpoints.size(); ++i) {
        const bench_checkpoint& got = reader.checkpoints()[i];
        EXPECT_EQ(got.record, checkpoints[i].record);
        EXPECT_EQ(got.book, checkpoints[i].book);
        EXPECT_EQ(got.best_bid, checkpoints[i].best_bid);
        EXPECT_EQ(got.best_ask, checkpoints[i].best_ask);
        EXPECT_EQ(got.bid_qty, checkpoints[i].bid_qty);
        EXPECT_EQ(got.ask_qty, checkpoints[i].ask_qty);
        EXPECT_EQ(got.resting, checkpoints[i].resting);
    }
}

TEST_F(ReplayFormat, Read_SnapshotAndTimedInChunksOf4096_RecordsMatchAndBoundariesHold) {
    writeFile(sampleHeader());
    replay::ReplayReader reader(path_.string());

    std::vector<bench_record> chunk(4'096);

    std::size_t got = reader.readSnapshot(chunk.data(), chunk.size());
    ASSERT_EQ(got, SNAPSHOT_COUNT);
    for (std::size_t i {0}; i < got; ++i) expectSameRecord(chunk[i], makeRecord(i));
    EXPECT_EQ(reader.readSnapshot(chunk.data(), chunk.size()), 0u);

    std::vector<std::size_t> sizes;
    std::size_t next {0};
    while ((got = reader.readTimed(chunk.data(), chunk.size())) > 0) {
        sizes.push_back(got);
        for (std::size_t i {0}; i < got; ++i) expectSameRecord(chunk[i], makeRecord(SNAPSHOT_COUNT + next++));
    }

    EXPECT_EQ(next, TIMED_COUNT);
    EXPECT_EQ(sizes, (std::vector<std::size_t> {4'096, 4'096, 1'808}));
}

TEST_F(ReplayFormat, Rewind_AfterReading_StartsAgain) {
    writeFile(sampleHeader());
    replay::ReplayReader reader(path_.string());
    std::vector<bench_record> chunk(4'096);
    while (reader.readTimed(chunk.data(), chunk.size()) > 0) {}

    reader.rewind();

    ASSERT_EQ(reader.readTimed(chunk.data(), chunk.size()), 4'096u);
    expectSameRecord(chunk[0], makeRecord(SNAPSHOT_COUNT));
}

TEST_F(ReplayFormat, RoundTrip_StreamWithKnownCounts_ReadsBackTheSame) {
    replay::Header header = sampleHeader();
    header.books = 3;
    header.snapshotRecords = SNAPSHOT_COUNT;
    header.timedRecords = TIMED_COUNT;
    header.checkpointCount = makeCheckpoints().size();
    header.minPrice = 5'000;
    header.maxPrice = 5'976;

    std::FILE* file = std::fopen(path_.c_str(), "wb");
    ASSERT_NE(file, nullptr);
    {
        replay::ReplayWriter writer(file, header);
        writer.addSnapshot(makeRecords(0, SNAPSHOT_COUNT).data(), SNAPSHOT_COUNT);
        writer.addTimed(makeRecords(SNAPSHOT_COUNT, TIMED_COUNT).data(), TIMED_COUNT);
        writer.finish(makeBooks(), makeCheckpoints(), 77);
    }
    std::fclose(file);

    replay::ReplayReader reader(path_.string());
    std::vector<bench_record> chunk(TIMED_COUNT);
    ASSERT_EQ(reader.readTimed(chunk.data(), chunk.size()), TIMED_COUNT);
    expectSameRecord(chunk[TIMED_COUNT - 1], makeRecord(SNAPSHOT_COUNT + TIMED_COUNT - 1));
    EXPECT_EQ(reader.expectedChecksum(), 77u);
}

TEST_F(ReplayFormat, Finish_StreamCountsDoNotMatchTheHeader_Throws) {
    replay::Header header = sampleHeader();
    header.timedRecords = 5;

    std::FILE* file = std::fopen(path_.c_str(), "wb");
    ASSERT_NE(file, nullptr);
    {
        replay::ReplayWriter writer(file, header);
        writer.addTimed(makeRecords(0, 4).data(), 4);
        EXPECT_THROW(writer.finish({}, {}, 0), std::logic_error);
    }
    std::fclose(file);
}

TEST_F(ReplayFormat, AddSnapshot_AfterTimed_Throws) {
    replay::ReplayWriter writer(path_.string(), sampleHeader());
    writer.addTimed(makeRecords(0, 1).data(), 1);

    EXPECT_THROW(writer.addSnapshot(makeRecords(0, 1).data(), 1), std::logic_error);
}

TEST_F(ReplayFormat, RoundTrip_Empty_HasNoRecords) {
    {
        replay::ReplayWriter writer(path_.string(), sampleHeader());
        writer.finish({}, {}, 0);
    }

    replay::ReplayReader reader(path_.string());
    bench_record record;

    EXPECT_EQ(reader.header().timedRecords, 0u);
    EXPECT_EQ(reader.readSnapshot(&record, 1), 0u);
    EXPECT_EQ(reader.readTimed(&record, 1), 0u);
}

// --------------------------
// Rejections
// --------------------------

TEST_F(ReplayFormat, Open_BadMagic_IsRejected) {
    writeFile(sampleHeader());
    std::FILE* file = std::fopen(path_.c_str(), "r+b");
    std::fputc('X', file);
    std::fclose(file);

    EXPECT_THROW(replay::ReplayReader reader(path_.string()), std::runtime_error);
}

TEST_F(ReplayFormat, Open_BadVersion_IsRejected) {
    writeFile(sampleHeader());
    std::FILE* file = std::fopen(path_.c_str(), "r+b");
    std::fseek(file, 8, SEEK_SET);
    std::uint32_t version = 2;
    std::fwrite(&version, sizeof version, 1, file);
    std::fclose(file);

    EXPECT_THROW(replay::ReplayReader reader(path_.string()), std::runtime_error);
}

TEST_F(ReplayFormat, Open_TruncatedFile_IsRejected) {
    writeFile(sampleHeader());
    std::filesystem::resize_file(path_, std::filesystem::file_size(path_) - 5);

    EXPECT_THROW(replay::ReplayReader reader(path_.string()), std::runtime_error);
}

TEST_F(ReplayFormat, Open_MissingFile_IsRejected) {
    EXPECT_THROW(replay::ReplayReader reader((path_.string() + ".missing")), std::runtime_error);
}
