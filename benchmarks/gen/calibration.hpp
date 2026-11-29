#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

// Number of counts each table has, as make_tables.py writes them
constexpr std::size_t EVENTS = 8;
constexpr std::size_t DISTANCE_BUCKETS = 92;
constexpr std::size_t LIFE_ROWS = 25;
constexpr std::size_t LIFE_COLUMNS = 48;
constexpr std::size_t SIZE_BUCKETS = 40;
constexpr std::size_t MOVE_BUCKETS = 75;
constexpr std::size_t SHARE_BUCKETS = 11;
constexpr std::size_t RATIO_BUCKETS = 17;
constexpr std::size_t LEVEL_BUCKETS = 64;
constexpr std::size_t ORDER_BUCKETS = 33;

using Counts = std::vector<std::uint64_t>;

struct Digest {
    std::array<std::uint8_t, 32> sha256 {};
    std::uint64_t size {0};
};

// The counts of one calibration table. Only the keys the generator draws from are kept.
struct Calibration {
    std::string name;       // file name without the directory
    std::string header;     // the first line
    Digest digest;

    std::vector<Counts> trans;      // [previous event][next event], event = class * 2 + buy
    std::uint64_t mixD {0};
    std::uint64_t mixX {0};
    Counts addDist;
    std::vector<Counts> life;       // [distance row][log2 of the lifetime in messages]
    Counts addSizeLog2;
    std::vector<std::pair<std::uint32_t, std::uint64_t>> addSizeTop;    // value, count
    Counts uMove;
    Counts uMatSame;
    Counts uMatChanged;
    Counts xShare;
    Counts gDepthRatio;
    Counts gLevels;                 // aggressor groups by levels touched, 63 = 63 or more
    Counts gOrders;                 // by orders touched: 0 ... 15 exact, then one bucket per power of two
};

// Throws std::runtime_error when the file is missing, a key is missing or a row has the wrong size
Calibration loadCalibration(const std::string& path);

// SHA-256 and size of the raw bytes of a file
Digest digestOf(const std::string& path);
