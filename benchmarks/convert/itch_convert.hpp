#pragma once
#include "fifo_book.hpp"

#include <array>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace convert {

struct ItchOptions {
    std::string input;
    std::string out;
    std::vector<std::string> stocks; // --stock
    unsigned top {0};                // --top
    bool median {false};             // --median
    std::uint64_t maxBytes {0};      // 0: the whole file
    bool verify {false};
    std::int64_t clipBand {0};       // 0: off
};

// The book messages of regular hours, in the order of ItchCounts::regular
constexpr char BOOK_TYPES[] = "AFECXDU";

struct ItchCounts {
    std::uint64_t add {0};                   // A and F that became an ADD
    std::uint64_t cancel {0};                // D
    std::uint64_t xModify {0};
    std::uint64_t xCancel {0};               // an X that took all the shares
    std::uint64_t uMove {0};                 // price changed or size up
    std::uint64_t uKeep {0};                 // the order is the tail, or alone
    std::uint64_t uCancelAdd {0};
    std::uint64_t uCancelOnly {0};           // the new order was dropped: only the old one is cancelled
    std::uint64_t iocGroups {0};
    std::uint64_t iocGroupFills {0};         // orders in those groups
    std::uint64_t iocFill {0};               // one IOC for one execution
    std::uint64_t execFallbackModify {0};
    std::uint64_t execFallbackCancel {0};
    std::uint64_t execNotEngineHead {0};     // an E on an order that is not the head of the best level
    std::uint64_t cPrint {0};
    std::uint64_t cNonprint {0};
    std::uint64_t droppedOrders {0};         // crossing or locking, or not valid
    std::uint64_t droppedMessages {0};       // later messages of those orders
    std::uint64_t clipDroppedOrders {0};
    std::uint64_t clipDroppedMessages {0};
    std::uint64_t offTick {0};
    std::uint64_t snapshotOrders {0};
    std::uint64_t snapshotDropped {0};
    std::uint64_t unknownRef {0};
    std::uint64_t zeroQuantity {0};          // messages that move no shares
    std::uint64_t badLength {0};
    std::map<char, std::uint64_t> skipped;   // other messages of the chosen stocks in regular hours
    std::array<std::uint64_t, 7> regular {}; // book messages of the chosen stocks in regular hours
};

struct ItchBookInfo {
    std::string symbol;
    unsigned locate {0};
    std::int32_t sourceTick {1};
    std::int32_t minPrice {0};
    std::int32_t maxPrice {0};
    std::int64_t clipLow {0};
    std::int64_t clipHigh {0};
    std::uint64_t snapshotRecords {0};
    std::uint64_t timedRecords {0};
    std::uint64_t regularMessages {0}; // pass 1: A, F, E, C, X, D and U in regular hours
    std::array<std::uint64_t, 7> regular {};
};

struct ItchResult {
    ItchCounts counts;
    std::vector<ItchBookInfo> books;
    std::uint64_t sourceBytes {0};
    std::uint64_t messageBytes {0};   // inflated bytes read
    std::string sha256;
    std::uint64_t timedRecords {0};
    std::uint64_t snapshotRecords {0};
    std::uint64_t checkpoints {0};
    std::uint64_t checksum {0};
    std::uint64_t peakLive {0};
    double seconds {0};
};

// Converts the file. Returns the exit code: 0 ok, 2 input (a message is printed), 3 verify failed.
// The usage errors (1) are the caller's.
int runItch(const ItchOptions& options, ItchResult* result = nullptr);

// Replays a written file into the engine and compares IDs, fills, checkpoints and the checksum.
// Returns true when all match; otherwise message says what first differed.
bool verifyReplay(const std::string& path, std::string& message);

}
