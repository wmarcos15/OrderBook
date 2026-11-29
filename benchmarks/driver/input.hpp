#pragma once
#include "bench_abi.h"
#include "replay_format.hpp"

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace input {

// A replay as the driver reads it: a file, or a stream (a pipe) that is read once, front to back.
// Everything that throws, throws std::runtime_error with a message for the user.
class Input {
    public:
        virtual ~Input() = default;

        virtual const replay::Header& header() const = 0;

        // From the tail of the file. A stream has only the books the header implies (the price
        // range of the whole replay for each) and no checkpoints.
        virtual const std::vector<bench_book_entry>& books() const = 0;
        virtual const std::vector<bench_checkpoint>& checkpoints() const = 0;

        // A stream knows it only after its timed section was read to the end
        virtual bool hasExpectedChecksum() const = 0;
        virtual std::uint64_t expectedChecksum() const = 0;

        // Up to max records; 0 at the end of the section
        virtual std::size_t readSnapshot(bench_record* out, std::size_t max) = 0;
        virtual std::size_t readTimed(bench_record* out, std::size_t max) = 0;

        // False when it is not possible (a stream)
        virtual bool rewind() = 0;
        virtual bool isStream() const = 0;
};

// "-" is standard input
std::unique_ptr<Input> open(const std::string& path);

// The stream must be at the start of a replay; it is not closed
std::unique_ptr<Input> fromStream(std::FILE* stream);

}
