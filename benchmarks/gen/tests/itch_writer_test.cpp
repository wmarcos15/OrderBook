#include "calibration.hpp"
#include "generator.hpp"
#include "itch_writer.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
#include <vector>

namespace {

// What a parsed message says, whatever its type
struct Message {
    char type {0};
    std::size_t length {0};
    std::uint16_t locate {0};
    std::uint64_t ns {0};
    std::uint64_t ref {0};
    std::uint64_t newRef {0};
    std::uint32_t shares {0};
    std::uint32_t price {0};
    char side {0};
};

std::uint64_t bigEndian(const std::uint8_t* at, int bytes) {
    std::uint64_t value {0};
    for (int i {0}; i < bytes; ++i) value = value << 8 | at[i];
    return value;
}

// Lengths of the specification for the types the writer makes
std::size_t specLength(char type) {
    switch (type) {
        case 'R': return 39;
        case 'A': return 36;
        case 'E': return 31;
        case 'X': return 23;
        case 'D': return 19;
        case 'U': return 35;
        default: return 0;
    }
}

std::vector<Message> parse(const std::string& path) {
    std::FILE* file = std::fopen(path.c_str(), "rb");
    std::vector<Message> messages;
    if (!file) return messages;

    std::uint8_t prefix[2];
    while (std::fread(prefix, 1, 2, file) == 2) {
        std::size_t length = static_cast<std::size_t>(bigEndian(prefix, 2));
        std::vector<std::uint8_t> body(length);
        if (std::fread(body.data(), 1, length, file) != length) break;

        const std::uint8_t* m = body.data();
        Message message;
        message.type = static_cast<char>(m[0]);
        message.length = length;
        message.locate = static_cast<std::uint16_t>(bigEndian(m + 1, 2));
        message.ns = bigEndian(m + 5, 6);
        switch (message.type) {
            case 'A':
                message.ref = bigEndian(m + 11, 8);
                message.side = static_cast<char>(m[19]);
                message.shares = static_cast<std::uint32_t>(bigEndian(m + 20, 4));
                message.price = static_cast<std::uint32_t>(bigEndian(m + 32, 4));
                break;
            case 'E':
            case 'X':
                message.ref = bigEndian(m + 11, 8);
                message.shares = static_cast<std::uint32_t>(bigEndian(m + 19, 4));
                break;
            case 'D':
                message.ref = bigEndian(m + 11, 8);
                break;
            case 'U':
                message.ref = bigEndian(m + 11, 8);
                message.newRef = bigEndian(m + 19, 8);
                message.shares = static_cast<std::uint32_t>(bigEndian(m + 27, 4));
                message.price = static_cast<std::uint32_t>(bigEndian(m + 31, 4));
                break;
            default:
                break;
        }
        messages.push_back(message);
    }
    std::fclose(file);
    return messages;
}

const std::string TABLE = std::string(CALIBRATION_DIR) + "/itch-2025-12-08-top20.txt";

}

// --------------------------
// Messages
// --------------------------

TEST(ItchWriter, RoundTrip_EveryType_ComesBackWithItsFields) {
    std::string path = testing::TempDir() + "itch_writer_test.itch";
    {
        ItchWriter writer(path);
        writer.directory(100);
        writer.add(200, 7, true, 300, 123'456);
        writer.add(201, 8, false, 50, 123'457);
        writer.execute(202, 7, 120);
        writer.cancel(203, 7, 30);
        writer.replace(204, 8, 9, 60, 123'460);
        writer.remove(205, 9);
        writer.finish();
    }

    std::vector<Message> messages = parse(path);

    ASSERT_EQ(messages.size(), 7u);
    EXPECT_EQ(messages[0].type, 'R');
    EXPECT_EQ(messages[1].type, 'A');
    EXPECT_EQ(messages[1].ref, 7u);
    EXPECT_EQ(messages[1].side, 'B');
    EXPECT_EQ(messages[1].shares, 300u);
    EXPECT_EQ(messages[1].price, 123'456u * 100);
    EXPECT_EQ(messages[2].side, 'S');
    EXPECT_EQ(messages[3].type, 'E');
    EXPECT_EQ(messages[3].ref, 7u);
    EXPECT_EQ(messages[3].shares, 120u);
    EXPECT_EQ(messages[4].type, 'X');
    EXPECT_EQ(messages[4].shares, 30u);
    EXPECT_EQ(messages[5].type, 'U');
    EXPECT_EQ(messages[5].ref, 8u);
    EXPECT_EQ(messages[5].newRef, 9u);
    EXPECT_EQ(messages[5].shares, 60u);
    EXPECT_EQ(messages[5].price, 123'460u * 100);
    EXPECT_EQ(messages[6].type, 'D');
    EXPECT_EQ(messages[6].ref, 9u);
}

TEST(ItchWriter, RoundTrip_EveryType_HasTheLengthOfTheSpecification) {
    std::string path = testing::TempDir() + "itch_writer_lengths.itch";
    {
        ItchWriter writer(path);
        writer.directory(1);
        writer.add(2, 1, true, 1, 1);
        writer.execute(3, 1, 1);
        writer.cancel(4, 1, 1);
        writer.replace(5, 1, 2, 1, 1);
        writer.remove(6, 2);
        writer.finish();
    }

    for (const Message& message : parse(path)) {
        EXPECT_EQ(message.length, specLength(message.type)) << message.type;
        EXPECT_EQ(message.locate, ItchWriter::LOCATE);
    }
}

TEST(ItchWriter, Timestamp_FortyEightBits_KeepsLargeValues) {
    std::string path = testing::TempDir() + "itch_writer_time.itch";
    {
        ItchWriter writer(path);
        writer.remove(57'600ULL * 1'000'000'000, 5);
        writer.finish();
    }

    std::vector<Message> messages = parse(path);

    ASSERT_EQ(messages.size(), 1u);
    EXPECT_EQ(messages[0].ns, 57'600ULL * 1'000'000'000);
}

TEST(ItchWriter, Create_UnwritablePath_Throws) {
    EXPECT_THROW(ItchWriter(testing::TempDir() + "no_such_directory/x.itch"), std::runtime_error);
}

// --------------------------
// A generated stream
// --------------------------

// Replays the ITCH file into a map of orders and checks every message against it
TEST(ItchWriter, Generated_Stream_IsConsistentAndEndsWithTheShadowBook) {
    Calibration tables = loadCalibration(TABLE);
    std::string path = testing::TempDir() + "itch_writer_generated.itch";

    RunOptions options;
    options.seed = 5;
    options.messages = 30'000;
    options.warmup = 20'000;
    options.itchOut = path;
    RunSummary summary = generate(tables, options);

    std::map<std::uint64_t, std::uint32_t> shares;
    std::uint64_t lastNs {0};
    std::size_t problems {0};
    for (const Message& message : parse(path)) {
        if (message.ns < lastNs) ++problems;
        lastNs = message.ns;

        switch (message.type) {
            case 'A':
                if (!shares.emplace(message.ref, message.shares).second) ++problems;
                break;
            case 'D':
                if (shares.erase(message.ref) != 1) ++problems;
                break;
            case 'X': {
                auto it = shares.find(message.ref);
                if (it == shares.end() || it->second <= message.shares) ++problems;
                else it->second -= message.shares;
                break;
            }
            case 'E': {
                auto it = shares.find(message.ref);
                if (it == shares.end() || it->second < message.shares) ++problems;
                else if ((it->second -= message.shares) == 0) shares.erase(it);
                break;
            }
            case 'U': {
                auto it = shares.find(message.ref);
                if (it == shares.end()) {
                    ++problems;
                    break;
                }
                shares.erase(it);
                if (!shares.emplace(message.newRef, message.shares).second) ++problems;
                break;
            }
            default:
                break;
        }
    }

    EXPECT_EQ(problems, 0u);
    EXPECT_GT(summary.stats.iocFills, 0u);
    EXPECT_GT(summary.stats.replaces, 0u);
    EXPECT_GT(summary.stats.partialCancels, 0u);
    EXPECT_EQ(shares.size(), summary.restingAtEnd);
}
