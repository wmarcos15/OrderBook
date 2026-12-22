#include "calibration.hpp"

#include <gtest/gtest.h>

#include <cstdio>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

namespace {

const std::string TABLE = std::string(CALIBRATION_DIR) + "/itch-2025-12-08-top20.txt";

std::vector<std::string> readLines(const std::string& path) {
    std::ifstream file(path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);) lines.push_back(line);
    return lines;
}

std::string writeTemp(const std::string& name, const std::vector<std::string>& lines) {
    std::string path = testing::TempDir() + name;
    std::ofstream file(path);
    for (const std::string& line : lines) file << line << "\n";
    return path;
}

// The real table without the line of a key, or with it replaced
std::string tableWith(const std::string& key, const std::string& replacement) {
    std::vector<std::string> lines;
    for (const std::string& line : readLines(TABLE)) {
        if (line.rfind(key + " ", 0) != 0) lines.push_back(line);
        else if (!replacement.empty()) lines.push_back(replacement);
    }
    std::string test = testing::UnitTest::GetInstance()->current_test_info()->name();
    return writeTemp("calibration_test_" + test + ".txt", lines);
}

std::string hex(const Digest& digest) {
    std::ostringstream text;
    for (std::uint8_t byte : digest.sha256) {
        char pair[3];
        std::snprintf(pair, sizeof pair, "%02x", byte);
        text << pair;
    }
    return text.str();
}

}

// --------------------------
// Loading
// --------------------------

TEST(Calibration, Load_RealTable_HasEveryKeyWithItsSize) {
    Calibration table = loadCalibration(TABLE);

    ASSERT_EQ(table.trans.size(), EVENTS);
    EXPECT_EQ(table.trans[0].size(), EVENTS);
    EXPECT_EQ(table.addDist.size(), DISTANCE_BUCKETS);
    ASSERT_EQ(table.life.size(), LIFE_ROWS);
    EXPECT_EQ(table.life[1].size(), LIFE_COLUMNS);
    EXPECT_EQ(table.addSizeLog2.size(), SIZE_BUCKETS);
    EXPECT_EQ(table.addSizeTop.size(), 10u);
    EXPECT_EQ(table.uMove.size(), MOVE_BUCKETS);
    EXPECT_EQ(table.xShare.size(), SHARE_BUCKETS);
    EXPECT_EQ(table.gDepthRatio.size(), RATIO_BUCKETS);
    EXPECT_EQ(table.gLevels.size(), LEVEL_BUCKETS);
    EXPECT_EQ(table.gOrders.size(), ORDER_BUCKETS);
}

TEST(Calibration, Load_RealTable_ReadsTheFirstValues) {
    Calibration table = loadCalibration(TABLE);

    EXPECT_EQ(table.trans[0][0], 5320473u);
    EXPECT_EQ(table.mixD, 30985576u);
    EXPECT_EQ(table.mixX, 288666u);
    EXPECT_EQ(table.addSizeTop[0].first, 100u);
    EXPECT_EQ(table.addSizeTop[0].second, 8014294u);
    EXPECT_EQ(table.name, "itch-2025-12-08-top20.txt");
    EXPECT_EQ(table.header.rfind("# source flow.txt", 0), 0u);
}

TEST(Calibration, Load_MissingFile_Throws) {
    EXPECT_THROW(loadCalibration(testing::TempDir() + "no_such_table.txt"), std::runtime_error);
}

// --------------------------
// Rejected tables
// --------------------------

TEST(Calibration, Load_MissingKey_ThrowsAndNamesTheKey) {
    for (const std::string& key : {"trans.5", "mix.X", "addDist", "lifeMsg.cancelled.12", "addSize.log2",
            "addSize.top", "uMove", "uMat.same", "uMat.changed", "xShare", "gDepthRatio", "gLevels", "gOrders"}) {
        std::string path = tableWith(key, "");

        try {
            loadCalibration(path);
            FAIL() << "a table without " << key << " was accepted";
        } catch (const std::runtime_error& error) {
            EXPECT_NE(std::string(error.what()).find(key), std::string::npos) << error.what();
        }
    }
}

TEST(Calibration, Load_WrongCountOfNumbers_Throws) {
    std::string path = tableWith("xShare", "xShare 1 2 3");

    EXPECT_THROW(loadCalibration(path), std::runtime_error);
}

TEST(Calibration, Load_BadNumber_Throws) {
    std::string path = tableWith("mix.D", "mix.D 12x");

    EXPECT_THROW(loadCalibration(path), std::runtime_error);
}

TEST(Calibration, Load_RowOfZeros_Throws) {
    std::string path = tableWith("trans.2", "trans.2 0 0 0 0 0 0 0 0");

    EXPECT_THROW(loadCalibration(path), std::runtime_error);
}

TEST(Calibration, Load_BadSizePair_Throws) {
    std::string path = tableWith("addSize.top", "addSize.top 100-5");

    EXPECT_THROW(loadCalibration(path), std::runtime_error);
}

// --------------------------
// Digest
// --------------------------

TEST(Calibration, Digest_Abc_MatchesTheKnownSha256) {
    std::string path = testing::TempDir() + "calibration_test_abc.txt";
    {
        std::ofstream file(path, std::ios::binary);
        file << "abc";
    }

    Digest digest = digestOf(path);

    EXPECT_EQ(digest.size, 3u);
    EXPECT_EQ(hex(digest), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Calibration, Digest_LongerThanABlock_MatchesTheKnownSha256) {
    std::string path = testing::TempDir() + "calibration_test_long.txt";
    {
        std::ofstream file(path, std::ios::binary);
        file << "abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq";
    }

    EXPECT_EQ(hex(digestOf(path)), "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}
