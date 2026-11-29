#include "input.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace input {

// --------------------------
// File
// --------------------------

namespace {

class FileInput : public Input {
    private:
        replay::ReplayReader reader_;

    public:
        explicit FileInput(const std::string& path) : reader_ {path} {}

        const replay::Header& header() const override {return reader_.header();}
        const std::vector<bench_book_entry>& books() const override {return reader_.books();}
        const std::vector<bench_checkpoint>& checkpoints() const override {return reader_.checkpoints();}
        bool hasExpectedChecksum() const override {return true;}
        std::uint64_t expectedChecksum() const override {return reader_.expectedChecksum();}

        std::size_t readSnapshot(bench_record* out, std::size_t max) override {return reader_.readSnapshot(out, max);}
        std::size_t readTimed(bench_record* out, std::size_t max) override {return reader_.readTimed(out, max);}

        bool rewind() override {
            reader_.rewind();
            return true;
        }

        bool isStream() const override {return false;}
};

// --------------------------
// Stream
// --------------------------

class StreamInput : public Input {
    private:
        std::FILE* stream_;
        replay::Header header_ {};
        std::vector<bench_book_entry> books_;
        std::vector<bench_checkpoint> checkpoints_;
        std::uint64_t expectedChecksum_ {0};
        std::uint64_t snapshotLeft_ {0};
        std::uint64_t timedLeft_ {0};
        bool tailRead_ {false};

        void read(void* data, std::size_t bytes) {
            if (bytes == 0) return;
            if (std::fread(data, 1, bytes, stream_) != bytes)
                throw std::runtime_error("replay stream is truncated");
        }

        std::size_t readRecords(std::uint64_t& left, bench_record* out, std::size_t max) {
            std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(max, left));
            read(out, count * replay::RECORD_SIZE);
            left -= count;
            return count;
        }

        // Books, checkpoints and the end record follow the last record
        void readTail() {
            std::vector<bench_book_entry> books(header_.books);
            read(books.data(), books.size() * sizeof(bench_book_entry));

            std::vector<bench_checkpoint> checkpoints(header_.checkpointCount);
            read(checkpoints.data(), checkpoints.size() * sizeof(bench_checkpoint));

            replay::EndRecord end;
            read(&end, sizeof end);
            if (std::memcmp(end.magic, replay::END_MAGIC, sizeof replay::END_MAGIC) != 0)
                throw std::runtime_error("replay has no end record");

            books_ = books;
            checkpoints_ = checkpoints;
            expectedChecksum_ = end.expectedChecksum;
            tailRead_ = true;
        }

    public:
        explicit StreamInput(std::FILE* stream) : stream_ {stream} {
            read(&header_, sizeof header_);
            if (std::memcmp(header_.magic, replay::MAGIC, sizeof replay::MAGIC) != 0)
                throw std::runtime_error("not a replay file: bad magic");
            if (header_.version != replay::VERSION)
                throw std::runtime_error("unsupported replay version " + std::to_string(header_.version));
            if (header_.headerSize != replay::HEADER_SIZE || header_.recordSize != replay::RECORD_SIZE)
                throw std::runtime_error("unexpected header or record size");

            snapshotLeft_ = header_.snapshotRecords;
            timedLeft_ = header_.timedRecords;

            bench_book_entry entry {};
            entry.source_tick = header_.tick;
            entry.min_price = header_.minPrice;
            entry.max_price = header_.maxPrice;
            if (header_.books == 1) {
                entry.snapshot_records = header_.snapshotRecords;
                entry.timed_records = header_.timedRecords;
            }
            books_.assign(header_.books, entry);
        }

        const replay::Header& header() const override {return header_;}
        const std::vector<bench_book_entry>& books() const override {return books_;}
        const std::vector<bench_checkpoint>& checkpoints() const override {return checkpoints_;}
        bool hasExpectedChecksum() const override {return tailRead_;}
        std::uint64_t expectedChecksum() const override {return expectedChecksum_;}

        std::size_t readSnapshot(bench_record* out, std::size_t max) override {
            return readRecords(snapshotLeft_, out, max);
        }

        std::size_t readTimed(bench_record* out, std::size_t max) override {
            if (snapshotLeft_ != 0)
                throw std::logic_error("the snapshot must be read before the timed section");

            std::size_t count = readRecords(timedLeft_, out, max);
            if (count == 0 && !tailRead_) readTail();
            return count;
        }

        bool rewind() override {return false;}
        bool isStream() const override {return true;}
};

}

std::unique_ptr<Input> open(const std::string& path) {
    if (path == "-") return fromStream(stdin);
    return std::make_unique<FileInput>(path);
}

std::unique_ptr<Input> fromStream(std::FILE* stream) {
    return std::make_unique<StreamInput>(stream);
}

}
