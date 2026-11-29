#include "gz_reader.hpp"

#include <stdexcept>

namespace convert {

namespace {

constexpr std::size_t INPUT_SIZE = 1 << 16;
constexpr int GZIP_WINDOW_BITS = 16 + MAX_WBITS;

}

GzReader::GzReader(const std::string& path, bool hash)
    : input_(INPUT_SIZE), path_ {path}, hash_ {hash}
{
    file_ = std::fopen(path.c_str(), "rb");
    if (!file_)
        throw std::runtime_error("cannot open " + path);

    if (inflateInit2(&stream_, GZIP_WINDOW_BITS) != Z_OK) {
        std::fclose(file_);
        throw std::runtime_error("cannot start zlib");
    }
}

GzReader::~GzReader() {
    inflateEnd(&stream_);
    if (file_) std::fclose(file_);
}

// Loads the next piece of the file into the stream; false at the end of the file
bool GzReader::fill() {
    if (fileDone_) return false;

    std::size_t count = std::fread(input_.data(), 1, input_.size(), file_);
    if (count == 0) {
        if (std::ferror(file_))
            throw std::runtime_error("cannot read " + path_);
        fileDone_ = true;
        return false;
    }

    if (hash_) sha_.update(input_.data(), count);
    rawBytes_ += count;
    stream_.next_in = input_.data();
    stream_.avail_in = static_cast<uInt>(count);
    return true;
}

std::size_t GzReader::read(void* out, std::size_t max) {
    auto* bytes = static_cast<std::uint8_t*>(out);
    std::size_t total {0};

    while (total < max) {
        if (stream_.avail_in == 0 && !fill()) {
            // A clean end is between members
            if (atMemberStart_) break;
            if (total > 0) break;
            throw std::runtime_error("truncated gzip input in " + path_);
        }

        std::size_t room = max - total;
        stream_.next_out = bytes + total;
        stream_.avail_out = static_cast<uInt>(std::min<std::size_t>(room, 1u << 30));
        std::size_t before = stream_.avail_out;

        atMemberStart_ = false;
        int status = inflate(&stream_, Z_NO_FLUSH);
        total += before - stream_.avail_out;

        if (status == Z_STREAM_END) {
            // The next member, if there is one, starts right after
            inflateReset(&stream_);
            atMemberStart_ = true;
        } else if (status != Z_OK && status != Z_BUF_ERROR) {
            if (total > 0) break;
            throw std::runtime_error("corrupt gzip input in " + path_);
        }
    }

    return total;
}

void GzReader::skipRest() {
    while (fill()) stream_.avail_in = 0;
}

}
