#pragma once
#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace convert {

struct CoinbaseOptions {
    std::vector<std::string> inputs; // hourly files, in time order
    std::string out;
    std::string product {"BTC-USD"};
    std::uint64_t maxLines {0};      // 0: all of them
    bool verify {false};
    std::int64_t clipBand {0};       // 0: off
    std::uint64_t unit {1};          // satoshis per unit of book quantity
};

// Log2 buckets of a size in satoshis: bucket k holds 2^k to 2^(k+1)-1
constexpr std::size_t SIZE_BUCKETS = 48;

struct CoinbaseCounts {
    // Lines
    std::uint64_t lines {0};
    std::uint64_t blank {0};
    std::uint64_t malformed {0};
    std::uint64_t otherProduct {0};
    std::uint64_t beforeSnapshot {0};        // sequence not above the snapshot's
    std::uint64_t sequenceGaps {0};
    std::uint64_t sequenceMissing {0};       // messages the gaps add up to
    std::uint64_t outOfOrder {0};
    std::map<std::string, std::uint64_t> otherTypes;
    std::map<std::string, std::uint64_t> otherReasons;

    // Messages of each type after the snapshot
    std::uint64_t received {0};
    std::uint64_t receivedMarket {0};
    std::uint64_t open {0};
    std::uint64_t done {0};
    std::uint64_t change {0};
    std::uint64_t match {0};

    // Records
    std::uint64_t add {0};                   // from an open
    std::uint64_t cancel {0};                // from a done
    std::uint64_t iocGroups {0};
    std::uint64_t iocGroupFills {0};
    std::uint64_t iocFill {0};
    std::uint64_t execFallbackModify {0};
    std::uint64_t execFallbackCancel {0};
    std::uint64_t execNotEngineHead {0};
    std::uint64_t dustFills {0};             // fills that do not change the quantity
    std::uint64_t takerRestingCancelled {0}; // a resting order that trades after a change
    std::uint64_t changeKeep {0};            // same price, smaller
    std::uint64_t changeNoop {0};            // same price, same quantity
    std::uint64_t changeUp {0};              // same price, larger
    std::uint64_t changeMove {0};            // new price
    std::uint64_t changeCrossing {0};        // new price that would trade: the order is cancelled
    std::uint64_t changeRemainder {0};       // the rest of a modification that traded
    std::uint64_t changeZero {0};

    // What does not fit
    std::uint64_t priceSkippedOrders {0};    // price over INT32_MAX cents
    std::uint64_t priceSkippedMessages {0};
    std::uint64_t clipDroppedOrders {0};
    std::uint64_t clipDroppedMessages {0};
    std::uint64_t droppedOrders {0};         // would cross or lock
    std::uint64_t droppedMessages {0};
    std::uint64_t clippedSizes {0};          // orders above the replay format's 32 bits when they arrived
    std::uint64_t zeroSize {0};
    std::uint64_t duplicateOrders {0};
    std::uint64_t openWithoutReceived {0};
    std::uint64_t matchUnknownMaker {0};
    std::uint64_t matchOverSize {0};
    std::uint64_t matchPriceMismatch {0};
    std::uint64_t changeUnknown {0};
    std::uint64_t doneUnknown {0};           // a done for an order not known, market orders included
    std::uint64_t doneFilledResting {0};     // a done filled for an order the matches left resting
    std::uint64_t doneSizeMismatch {0};      // remaining_size of a cancel differs from the model

    // Snapshots
    std::uint64_t snapshotOrders {0};
    std::uint64_t snapshotDropped {0};
    std::uint64_t laterSnapshots {0};
    std::uint64_t laterMissingInModel {0};   // orders of the snapshot the model does not have
    std::uint64_t laterOnlyInModel {0};
    std::uint64_t laterSizeDiffers {0};

    std::array<std::uint64_t, SIZE_BUCKETS> orderSizes {}; // every order that went into the book
    std::array<std::uint64_t, SIZE_BUCKETS> fillSizes {};  // every match
};

struct CoinbaseResult {
    CoinbaseCounts counts;
    std::uint64_t sourceBytes {0};
    std::string sha256;
    std::uint64_t snapshotSequence {0};
    bool foundSnapshot {false};
    std::int32_t minPrice {0};
    std::int32_t maxPrice {0};
    std::int64_t clipLow {0};
    std::int64_t clipHigh {0};
    std::uint64_t timedRecords {0};
    std::uint64_t snapshotRecords {0};
    std::uint64_t checkpoints {0};
    std::uint64_t checksum {0};
    std::uint64_t peakLive {0};
    double seconds {0};
};

// Converts the files. Returns the exit code: 0 ok, 2 input (a message is printed), 3 verify failed.
// The usage errors (1) are the caller's.
int runCoinbase(const CoinbaseOptions& options, CoinbaseResult* result = nullptr);

}
