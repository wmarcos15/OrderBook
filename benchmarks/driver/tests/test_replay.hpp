#pragma once
#include "replay_format.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>
#include <vector>

#include <unistd.h>

namespace testreplay {

constexpr std::int32_t MIN_PRICE = 100;
constexpr std::int32_t MAX_PRICE = 900;

// ADD records with increasing IDs starting at firstID
inline std::vector<bench_record> makeRecords(std::size_t count, std::uint64_t firstID) {
    std::vector<bench_record> records(count);
    for (std::size_t i {0}; i < count; ++i) {
        records[i] = {};
        records[i].op = BENCH_OP_ADD;
        records[i].flags = BENCH_FLAG_NEW_ID;
        records[i].price = MIN_PRICE + static_cast<std::int32_t>(i % 800);
        records[i].qty = 10;
        records[i].id = firstID + i;
    }
    return records;
}

inline std::uint64_t sumOfIDs(const std::vector<bench_record>& records) {
    std::uint64_t sum {0};
    for (const bench_record& record : records) sum += record.id;
    return sum;
}

inline replay::Header makeHeader(std::size_t snapshot, std::size_t timed) {
    replay::Header header = replay::makeHeader(replay::generated);
    header.books = 1;
    header.minPrice = MIN_PRICE;
    header.maxPrice = MAX_PRICE;
    header.snapshotRecords = snapshot;
    header.timedRecords = timed;
    header.checkpointCount = 1;
    return header;
}

inline std::vector<bench_book_entry> makeBooks(std::size_t snapshot, std::size_t timed) {
    bench_book_entry entry {};
    entry.source_tick = 1;
    entry.min_price = MIN_PRICE;
    entry.max_price = MAX_PRICE;
    entry.snapshot_records = snapshot;
    entry.timed_records = timed;
    return {entry};
}

inline std::vector<bench_checkpoint> makeCheckpoints() {
    bench_checkpoint checkpoint {};
    checkpoint.record = 1;
    checkpoint.best_bid = 500;
    return {checkpoint};
}

// The checksum in the end record is the sum of the IDs of the timed records
inline void writeTo(replay::ReplayWriter& writer, const std::vector<bench_record>& snapshot,
        const std::vector<bench_record>& timed) {
    writer.addSnapshot(snapshot.data(), snapshot.size());
    writer.addTimed(timed.data(), timed.size());
    writer.finish(makeBooks(snapshot.size(), timed.size()), makeCheckpoints(), sumOfIDs(timed));
}

inline void writeFile(const std::string& path, const std::vector<bench_record>& snapshot,
        const std::vector<bench_record>& timed) {
    replay::ReplayWriter writer(path, makeHeader(snapshot.size(), timed.size()));
    writeTo(writer, snapshot, timed);
}

// A scratch folder that is empty at the start of every test
inline std::string scratchDir(const std::string& name) {
    std::string dir = testing::TempDir() + "orderbook_driver_" + std::to_string(getpid()) + "_" + name;
    std::string command = "rm -rf '" + dir + "' && mkdir -p '" + dir + "'";
    if (std::system(command.c_str()) != 0) throw std::runtime_error("cannot create " + dir);
    return dir;
}

}
