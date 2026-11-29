#include "input.hpp"
#include "test_replay.hpp"

#include <gtest/gtest.h>

#include <cstring>
#include <fstream>
#include <sys/wait.h>
#include <unistd.h>

namespace {

constexpr std::size_t SNAPSHOT = 300;
constexpr std::size_t TIMED = 10'000;
constexpr std::size_t CHUNK = 4'096;

class InputTest : public ::testing::Test {
protected:
    std::vector<bench_record> snapshot_ = testreplay::makeRecords(SNAPSHOT, 1);
    std::vector<bench_record> timed_ = testreplay::makeRecords(TIMED, 1'000);
    std::string dir_ = testreplay::scratchDir("input");

    std::string file(const std::string& name) const {return dir_ + "/" + name;}

    // Reads a section to the end in chunks and returns every record
    template <typename Read>
    std::vector<bench_record> readAll(Read read) {
        std::vector<bench_record> all;
        std::vector<bench_record> buffer(CHUNK);
        std::size_t count;
        while ((count = read(buffer.data(), buffer.size())) != 0)
            all.insert(all.end(), buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(count));
        return all;
    }
};

// Starts a child that writes a replay of the given size into a pipe, and returns the read end
std::FILE* pipeWithReplay(const std::vector<bench_record>& snapshot, const std::vector<bench_record>& timed, pid_t& child) {
    int fds[2];
    EXPECT_EQ(pipe(fds), 0);

    child = fork();
    if (child == 0) {
        close(fds[0]);
        std::FILE* out = fdopen(fds[1], "wb");
        replay::ReplayWriter writer(out, testreplay::makeHeader(snapshot.size(), timed.size()));
        testreplay::writeTo(writer, snapshot, timed);
        std::fclose(out);
        _exit(0);
    }

    close(fds[1]);
    return fdopen(fds[0], "rb");
}

// --------------------------
// File
// --------------------------

TEST_F(InputTest, File_ReadsBothSectionsInChunks) {
    testreplay::writeFile(file("a.rpl"), snapshot_, timed_);
    auto input = input::open(file("a.rpl"));

    auto snapshot = readAll([&](bench_record* out, std::size_t max) {return input->readSnapshot(out, max);});
    auto timed = readAll([&](bench_record* out, std::size_t max) {return input->readTimed(out, max);});

    ASSERT_EQ(snapshot.size(), SNAPSHOT);
    ASSERT_EQ(timed.size(), TIMED);
    EXPECT_EQ(snapshot.front().id, 1u);
    EXPECT_EQ(timed.back().id, 1'000 + TIMED - 1);
    EXPECT_EQ(std::memcmp(timed.data(), timed_.data(), TIMED * sizeof(bench_record)), 0);
}

TEST_F(InputTest, File_Rewind_ReadsFromTheStartAgain) {
    testreplay::writeFile(file("a.rpl"), snapshot_, timed_);
    auto input = input::open(file("a.rpl"));
    readAll([&](bench_record* out, std::size_t max) {return input->readTimed(out, max);});

    ASSERT_TRUE(input->rewind());
    auto timed = readAll([&](bench_record* out, std::size_t max) {return input->readTimed(out, max);});

    EXPECT_EQ(timed.size(), TIMED);
    EXPECT_FALSE(input->isStream());
}

TEST_F(InputTest, File_Tail_IsAvailableFromTheStart) {
    testreplay::writeFile(file("a.rpl"), snapshot_, timed_);
    auto input = input::open(file("a.rpl"));

    EXPECT_TRUE(input->hasExpectedChecksum());
    EXPECT_EQ(input->expectedChecksum(), testreplay::sumOfIDs(timed_));
    EXPECT_EQ(input->books().size(), 1u);
    EXPECT_EQ(input->checkpoints().size(), 1u);
}

TEST_F(InputTest, File_Missing_Throws) {
    EXPECT_THROW(input::open(file("missing.rpl")), std::runtime_error);
}

TEST_F(InputTest, File_BadMagic_ThrowsWithTheReason) {
    std::ofstream(file("bad.rpl"), std::ios::binary) << std::string(512, 'x');

    try {
        input::open(file("bad.rpl"));
        FAIL() << "expected an exception";
    } catch (const std::runtime_error& error) {
        EXPECT_NE(std::string(error.what()).find("bad magic"), std::string::npos);
    }
}

TEST_F(InputTest, File_BadVersion_Throws) {
    testreplay::writeFile(file("a.rpl"), snapshot_, timed_);
    std::fstream patch(file("a.rpl"), std::ios::in | std::ios::out | std::ios::binary);
    patch.seekp(8);
    std::uint32_t version = 7;
    patch.write(reinterpret_cast<const char*>(&version), sizeof version);
    patch.close();

    EXPECT_THROW(input::open(file("a.rpl")), std::runtime_error);
}

// --------------------------
// Stream
// --------------------------

TEST_F(InputTest, Stream_ReadsBothSectionsFromAPipe) {
    pid_t child;
    std::FILE* in = pipeWithReplay(snapshot_, timed_, child);
    auto input = input::fromStream(in);

    auto snapshot = readAll([&](bench_record* out, std::size_t max) {return input->readSnapshot(out, max);});
    auto timed = readAll([&](bench_record* out, std::size_t max) {return input->readTimed(out, max);});
    std::fclose(in);
    waitpid(child, nullptr, 0);

    ASSERT_EQ(snapshot.size(), SNAPSHOT);
    ASSERT_EQ(timed.size(), TIMED);
    EXPECT_EQ(std::memcmp(timed.data(), timed_.data(), TIMED * sizeof(bench_record)), 0);
    EXPECT_TRUE(input->isStream());
}

TEST_F(InputTest, Stream_ChecksumIsKnownOnlyAtTheEndOfTheTimedSection) {
    pid_t child;
    std::FILE* in = pipeWithReplay(snapshot_, timed_, child);
    auto input = input::fromStream(in);
    readAll([&](bench_record* out, std::size_t max) {return input->readSnapshot(out, max);});

    EXPECT_FALSE(input->hasExpectedChecksum());

    readAll([&](bench_record* out, std::size_t max) {return input->readTimed(out, max);});
    std::fclose(in);
    waitpid(child, nullptr, 0);

    ASSERT_TRUE(input->hasExpectedChecksum());
    EXPECT_EQ(input->expectedChecksum(), testreplay::sumOfIDs(timed_));
    EXPECT_EQ(input->checkpoints().size(), 1u);
}

TEST_F(InputTest, Stream_BooksComeFromTheHeader) {
    pid_t child;
    std::FILE* in = pipeWithReplay(snapshot_, timed_, child);
    auto input = input::fromStream(in);

    ASSERT_EQ(input->books().size(), 1u);
    EXPECT_EQ(input->books()[0].min_price, testreplay::MIN_PRICE);
    EXPECT_EQ(input->books()[0].max_price, testreplay::MAX_PRICE);
    EXPECT_EQ(input->books()[0].timed_records, TIMED);

    std::fclose(in);
    waitpid(child, nullptr, 0);
}

TEST_F(InputTest, Stream_Rewind_IsNotPossible) {
    pid_t child;
    std::FILE* in = pipeWithReplay(snapshot_, timed_, child);
    auto input = input::fromStream(in);

    EXPECT_FALSE(input->rewind());

    std::fclose(in);
    waitpid(child, nullptr, 0);
}

TEST_F(InputTest, Stream_BadMagic_Throws) {
    int fds[2];
    ASSERT_EQ(pipe(fds), 0);
    std::string garbage(512, 'x');
    ASSERT_EQ(write(fds[1], garbage.data(), garbage.size()), static_cast<ssize_t>(garbage.size()));
    close(fds[1]);
    std::FILE* in = fdopen(fds[0], "rb");

    EXPECT_THROW(input::fromStream(in), std::runtime_error);

    std::fclose(in);
}

TEST_F(InputTest, Stream_EmptyPipe_Throws) {
    int fds[2];
    ASSERT_EQ(pipe(fds), 0);
    close(fds[1]);
    std::FILE* in = fdopen(fds[0], "rb");

    EXPECT_THROW(input::fromStream(in), std::runtime_error);

    std::fclose(in);
}

TEST_F(InputTest, Stream_CutShort_ThrowsWhileReading) {
    int fds[2];
    ASSERT_EQ(pipe(fds), 0);
    replay::Header header = testreplay::makeHeader(SNAPSHOT, TIMED);
    ASSERT_EQ(write(fds[1], &header, sizeof header), static_cast<ssize_t>(sizeof header));
    ASSERT_EQ(write(fds[1], snapshot_.data(), 10 * sizeof(bench_record)), static_cast<ssize_t>(10 * sizeof(bench_record)));
    close(fds[1]);
    std::FILE* in = fdopen(fds[0], "rb");
    auto input = input::fromStream(in);
    std::vector<bench_record> buffer(CHUNK);

    EXPECT_THROW(input->readSnapshot(buffer.data(), buffer.size()), std::runtime_error);

    std::fclose(in);
}

}
