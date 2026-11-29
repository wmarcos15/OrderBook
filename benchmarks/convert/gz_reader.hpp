#pragma once
#include "sha256.hpp"

#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace convert {

// Inflates a gzip file with any number of members, one after the other. The compressed bytes
// are hashed as they are read, so the digest is that of the file on disk.
class GzReader {
    private:
        std::FILE* file_ {nullptr};
        z_stream stream_ {};
        std::vector<std::uint8_t> input_;
        std::string path_;
        Sha256 sha_;
        std::uint64_t rawBytes_ {0};
        bool atMemberStart_ {true};
        bool fileDone_ {false};
        bool hash_ {true};

        bool fill();

    public:
        // hash = false skips the digest, for a second reading of a file
        explicit GzReader(const std::string& path, bool hash = true);
        GzReader(const GzReader&) = delete;
        GzReader& operator=(const GzReader&) = delete;
        ~GzReader();

        // Up to max inflated bytes; 0 at the end of the file. Throws std::runtime_error on a corrupt
        // or truncated file, once the bytes before the damage have been returned.
        std::size_t read(void* out, std::size_t max);

        // Reads and hashes what is left of the file without inflating it
        void skipRest();

        std::uint64_t rawBytes() const {return rawBytes_;}
        Sha256Digest rawDigest() const {return sha_.digest();}
};

}
