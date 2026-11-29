#include "replay_format.hpp"

#include <algorithm>
#include <cstring>
#include <stdexcept>

namespace replay {

Header makeHeader(Kind kind) {
    Header header {};
    std::memcpy(header.magic, MAGIC, sizeof header.magic);
    header.version = VERSION;
    header.headerSize = HEADER_SIZE;
    header.recordSize = RECORD_SIZE;
    header.kind = kind;
    header.tick = 1;
    return header;
}

void setName(char* field, std::size_t size, const std::string& text) {
    if (text.size() > size)
        throw std::invalid_argument("name does not fit in the header field");

    std::memset(field, 0, size);
    std::memcpy(field, text.data(), text.size());
}

// --------------------------
// Writer
// --------------------------

ReplayWriter::ReplayWriter(const std::string& path, const Header& header)
    : owned_ {true}, patch_ {true}, header_ {header}
{
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_)
        throw std::runtime_error("cannot create " + path);

    // The counts and the price range are patched in finish()
    write(&header_, sizeof header_);
}

ReplayWriter::ReplayWriter(std::FILE* stream, const Header& header)
    : file_ {stream}, header_ {header}
{
    if (!file_)
        throw std::invalid_argument("stream is null");

    write(&header_, sizeof header_);
}

ReplayWriter::~ReplayWriter() {
    if (!file_) return;

    if (owned_) std::fclose(file_);
    else std::fflush(file_);
}

void ReplayWriter::write(const void* data, std::size_t bytes) {
    if (bytes == 0) return;
    if (std::fwrite(data, 1, bytes, file_) != bytes)
        throw std::runtime_error("write to the replay failed");
}

void ReplayWriter::track(const bench_record* records, std::size_t count) {
    for (std::size_t i {0}; i < count; ++i) {
        minPrice_ = std::min(minPrice_, records[i].price);
        maxPrice_ = std::max(maxPrice_, records[i].price);
    }
}

void ReplayWriter::addSnapshot(const bench_record* records, std::size_t count) {
    if (timed_ != 0)
        throw std::logic_error("snapshot records must come before timed records");

    track(records, count);
    write(records, count * sizeof(bench_record));
    snapshot_ += count;
}

void ReplayWriter::addTimed(const bench_record* records, std::size_t count) {
    track(records, count);
    write(records, count * sizeof(bench_record));
    timed_ += count;
}

void ReplayWriter::finish(const std::vector<bench_book_entry>& books,
        const std::vector<bench_checkpoint>& checkpoints, std::uint64_t expectedChecksum) {
    if (finished_)
        throw std::logic_error("replay already finished");

    if (!patch_ && (header_.snapshotRecords != snapshot_ || header_.timedRecords != timed_
            || header_.books != books.size() || header_.checkpointCount != checkpoints.size()))
        throw std::logic_error("counts written do not match the header of the stream");

    write(books.data(), books.size() * sizeof(bench_book_entry));
    write(checkpoints.data(), checkpoints.size() * sizeof(bench_checkpoint));

    EndRecord end {};
    std::memcpy(end.magic, END_MAGIC, sizeof end.magic);
    end.expectedChecksum = expectedChecksum;
    write(&end, sizeof end);
    finished_ = true;

    if (!patch_) {
        std::fflush(file_);
        return;
    }

    header_.snapshotRecords = snapshot_;
    header_.timedRecords = timed_;
    header_.books = static_cast<std::uint32_t>(books.size());
    header_.checkpointCount = checkpoints.size();
    if (snapshot_ + timed_ > 0) {
        header_.minPrice = minPrice_;
        header_.maxPrice = maxPrice_;
    }

    if (std::fseek(file_, 0, SEEK_SET) != 0)
        throw std::runtime_error("cannot seek to patch the header");
    write(&header_, sizeof header_);
    if (std::fflush(file_) != 0)
        throw std::runtime_error("flush of the replay failed");
}

// --------------------------
// Reader
// --------------------------

ReplayReader::ReplayReader(const std::string& path) {
    file_ = std::fopen(path.c_str(), "rb");
    if (!file_)
        throw std::runtime_error("cannot open " + path);

    try {
        read(&header_, sizeof header_);
        if (std::memcmp(header_.magic, MAGIC, sizeof MAGIC) != 0)
            throw std::runtime_error("not a replay file: bad magic");
        if (header_.version != VERSION)
            throw std::runtime_error("unsupported replay version " + std::to_string(header_.version));
        if (header_.headerSize != HEADER_SIZE || header_.recordSize != RECORD_SIZE)
            throw std::runtime_error("unexpected header or record size");

        if (std::fseek(file_, 0, SEEK_END) != 0)
            throw std::runtime_error("cannot seek in the replay");
        std::uint64_t fileSize = static_cast<std::uint64_t>(std::ftell(file_));

        std::uint64_t booksAt = HEADER_SIZE + (header_.snapshotRecords + header_.timedRecords) * RECORD_SIZE;
        std::uint64_t checkpointsAt = booksAt + header_.books * sizeof(bench_book_entry);
        std::uint64_t endAt = checkpointsAt + header_.checkpointCount * sizeof(bench_checkpoint);
        if (fileSize != endAt + sizeof(EndRecord))
            throw std::runtime_error("replay file size does not match its header");

        books_.resize(header_.books);
        seek(booksAt);
        read(books_.data(), books_.size() * sizeof(bench_book_entry));

        checkpoints_.resize(header_.checkpointCount);
        read(checkpoints_.data(), checkpoints_.size() * sizeof(bench_checkpoint));

        EndRecord end;
        read(&end, sizeof end);
        if (std::memcmp(end.magic, END_MAGIC, sizeof END_MAGIC) != 0)
            throw std::runtime_error("replay has no end record");
        expectedChecksum_ = end.expectedChecksum;

        rewind();
    } catch (...) {
        std::fclose(file_);
        throw;
    }
}

ReplayReader::~ReplayReader() {
    if (file_) std::fclose(file_);
}

void ReplayReader::read(void* data, std::size_t bytes) {
    if (bytes == 0) return;
    if (std::fread(data, 1, bytes, file_) != bytes)
        throw std::runtime_error("replay file is truncated");
}

void ReplayReader::seek(std::uint64_t offset) {
    if (fseeko(file_, static_cast<off_t>(offset), SEEK_SET) != 0)
        throw std::runtime_error("cannot seek in the replay");
}

std::size_t ReplayReader::readRecords(std::uint64_t& done, std::uint64_t total, std::uint64_t start,
        bench_record* out, std::size_t max) {
    std::size_t count = static_cast<std::size_t>(std::min<std::uint64_t>(max, total - done));
    if (count == 0) return 0;

    seek(start + done * RECORD_SIZE);
    read(out, count * RECORD_SIZE);
    done += count;
    return count;
}

std::size_t ReplayReader::readSnapshot(bench_record* out, std::size_t max) {
    return readRecords(snapshotRead_, header_.snapshotRecords, HEADER_SIZE, out, max);
}

std::size_t ReplayReader::readTimed(bench_record* out, std::size_t max) {
    return readRecords(timedRead_, header_.timedRecords, HEADER_SIZE + header_.snapshotRecords * RECORD_SIZE, out, max);
}

void ReplayReader::rewind() {
    snapshotRead_ = 0;
    timedRead_ = 0;
}

}
