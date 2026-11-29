#pragma once
#include "bench_abi.h"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__, "the replay format is little endian");

namespace replay {

constexpr char MAGIC[8] = {'O', 'B', 'R', 'E', 'P', 'L', 'A', 'Y'};
constexpr char END_MAGIC[8] = {'O', 'B', 'R', 'E', 'N', 'D', 0, 0};
constexpr std::uint32_t VERSION = 1;
constexpr std::uint32_t HEADER_SIZE = 256;
constexpr std::uint32_t RECORD_SIZE = 24;
constexpr std::size_t CHECKPOINT_EVERY = 4'096;

enum Kind : std::uint32_t {itch = 1, coinbase = 2, generated = 3, background = 4};

struct Header {
    char magic[8];
    std::uint32_t version;
    std::uint32_t headerSize;
    std::uint32_t recordSize;
    std::uint32_t kind;
    std::uint32_t books;
    std::int32_t tick;
    std::int32_t minPrice;
    std::int32_t maxPrice;
    std::uint64_t snapshotRecords;
    std::uint64_t timedRecords;
    std::uint64_t checkpointCount;
    std::uint64_t seed;
    std::uint64_t sourceSize;
    std::uint8_t sourceSha256[32];
    char sourceName[64];
    char streamName[32];
    std::uint8_t reserved[48];
};

struct EndRecord {
    char magic[8];
    std::uint64_t expectedChecksum;
};

static_assert(sizeof(Header) == 256, "Header must be 256 bytes");
static_assert(offsetof(Header, magic) == 0, "magic offset");
static_assert(offsetof(Header, version) == 8, "version offset");
static_assert(offsetof(Header, headerSize) == 12, "headerSize offset");
static_assert(offsetof(Header, recordSize) == 16, "recordSize offset");
static_assert(offsetof(Header, kind) == 20, "kind offset");
static_assert(offsetof(Header, books) == 24, "books offset");
static_assert(offsetof(Header, tick) == 28, "tick offset");
static_assert(offsetof(Header, minPrice) == 32, "minPrice offset");
static_assert(offsetof(Header, maxPrice) == 36, "maxPrice offset");
static_assert(offsetof(Header, snapshotRecords) == 40, "snapshotRecords offset");
static_assert(offsetof(Header, timedRecords) == 48, "timedRecords offset");
static_assert(offsetof(Header, checkpointCount) == 56, "checkpointCount offset");
static_assert(offsetof(Header, seed) == 64, "seed offset");
static_assert(offsetof(Header, sourceSize) == 72, "sourceSize offset");
static_assert(offsetof(Header, sourceSha256) == 80, "sourceSha256 offset");
static_assert(offsetof(Header, sourceName) == 112, "sourceName offset");
static_assert(offsetof(Header, streamName) == 176, "streamName offset");
static_assert(offsetof(Header, reserved) == 208, "reserved offset");
static_assert(sizeof(EndRecord) == 16, "EndRecord must be 16 bytes");

// A header with magic, version and sizes filled in and everything else zero
Header makeHeader(Kind kind);

// Copies text into a fixed field, zero padded; throws when it does not fit
void setName(char* field, std::size_t size, const std::string& text);

// Writes a replay in the order of the file: snapshot records, timed records, then finish().
// A file is opened by path and its header is patched at finish(); a stream (a pipe) gets the
// header up front, so every count in it must already be right and finish() checks them.
class ReplayWriter {
    private:
        std::FILE* file_ {nullptr};
        bool owned_ {false};
        bool patch_ {false};
        Header header_ {};
        std::uint64_t snapshot_ {0};
        std::uint64_t timed_ {0};
        std::int32_t minPrice_ {INT32_MAX};
        std::int32_t maxPrice_ {INT32_MIN};
        bool finished_ {false};

        void write(const void* data, std::size_t bytes);
        void track(const bench_record* records, std::size_t count);

    public:
        ReplayWriter(const std::string& path, const Header& header);
        ReplayWriter(std::FILE* stream, const Header& header);
        ReplayWriter(const ReplayWriter&) = delete;
        ReplayWriter& operator=(const ReplayWriter&) = delete;
        ~ReplayWriter();

        void addSnapshot(const bench_record* records, std::size_t count);
        void addTimed(const bench_record* records, std::size_t count);

        // Writes books, checkpoints and the end record; a file also gets its counts and price range
        void finish(const std::vector<bench_book_entry>& books,
                const std::vector<bench_checkpoint>& checkpoints, std::uint64_t expectedChecksum);
};

// Reads a replay file. The tail (books, checkpoints, end record) is loaded up front; records
// are read in chunks and each call refills the caller's buffer.
class ReplayReader {
    private:
        std::FILE* file_ {nullptr};
        Header header_ {};
        std::vector<bench_book_entry> books_;
        std::vector<bench_checkpoint> checkpoints_;
        std::uint64_t expectedChecksum_ {0};
        std::uint64_t snapshotRead_ {0};
        std::uint64_t timedRead_ {0};

        void read(void* data, std::size_t bytes);
        void seek(std::uint64_t offset);
        std::size_t readRecords(std::uint64_t& done, std::uint64_t total, std::uint64_t start,
                bench_record* out, std::size_t max);

    public:
        explicit ReplayReader(const std::string& path);
        ReplayReader(const ReplayReader&) = delete;
        ReplayReader& operator=(const ReplayReader&) = delete;
        ~ReplayReader();

        const Header& header() const {return header_;}
        const std::vector<bench_book_entry>& books() const {return books_;}
        const std::vector<bench_checkpoint>& checkpoints() const {return checkpoints_;}
        std::uint64_t expectedChecksum() const {return expectedChecksum_;}

        // Up to max records; 0 at the end of the section
        std::size_t readSnapshot(bench_record* out, std::size_t max);
        std::size_t readTimed(bench_record* out, std::size_t max);

        // Back to the first snapshot record
        void rewind();
};

}
