#pragma once
#include <zlib.h>

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <stdexcept>
#include <string>
#include <vector>

// Nasdaq TotalView-ITCH 5.0 messages, built by hand for the tests: each one is a two byte big
// endian length and then the message, with the layouts the converter reads.
namespace itch {

using Bytes = std::vector<std::uint8_t>;

constexpr std::uint64_t SECOND = 1'000'000'000;
constexpr std::uint64_t OPEN = 34'200 * SECOND;  // 9:30
constexpr std::uint64_t CLOSE = 57'600 * SECOND; // 16:00

// A price in book ticks as it is in the file, for a stock with a tick of 100 (a cent)
constexpr std::uint32_t cents(std::uint32_t ticks) {return ticks * 100;}

class Stream {
    private:
        Bytes bytes_;
        std::size_t messages_ {0};

        void put(const Bytes& body) {
            bytes_.push_back(static_cast<std::uint8_t>(body.size() >> 8));
            bytes_.push_back(static_cast<std::uint8_t>(body.size()));
            bytes_.insert(bytes_.end(), body.begin(), body.end());
            ++messages_;
        }

        static void number(Bytes& body, std::uint64_t value, int size) {
            for (int i {size - 1}; i >= 0; --i) body.push_back(static_cast<std::uint8_t>(value >> (8 * i)));
        }

        static void text(Bytes& body, const std::string& value, std::size_t size) {
            for (std::size_t i {0}; i < size; ++i) body.push_back(i < value.size() ? value[i] : ' ');
        }

        static Bytes header(char type, unsigned locate, std::uint64_t ts) {
            Bytes body {static_cast<std::uint8_t>(type)};
            number(body, locate, 2);
            number(body, 0, 2);
            number(body, ts, 6);
            return body;
        }

    public:
        // R: the stock directory entry, 39 bytes
        void directory(unsigned locate, const std::string& symbol, std::uint64_t ts = 0) {
            Bytes body = header('R', locate, ts);
            text(body, symbol, 8);
            while (body.size() < 39) body.push_back(0);
            put(body);
        }

        // A (36 bytes) and F (40 bytes)
        void add(unsigned locate, std::uint64_t ts, std::uint64_t ref, bool sell, std::uint32_t shares,
                std::uint32_t price, bool attributed = false) {
            Bytes body = header(attributed ? 'F' : 'A', locate, ts);
            number(body, ref, 8);
            body.push_back(sell ? 'S' : 'B');
            number(body, shares, 4);
            text(body, "STOCK", 8);
            number(body, price, 4);
            if (attributed) text(body, "MPID", 4);
            put(body);
        }

        // E: executed, 31 bytes
        void execute(unsigned locate, std::uint64_t ts, std::uint64_t ref, std::uint32_t shares) {
            Bytes body = header('E', locate, ts);
            number(body, ref, 8);
            number(body, shares, 4);
            number(body, 1, 8);
            put(body);
        }

        // C: executed with a price, 36 bytes
        void executeAtPrice(unsigned locate, std::uint64_t ts, std::uint64_t ref, std::uint32_t shares,
                bool printable, std::uint32_t price) {
            Bytes body = header('C', locate, ts);
            number(body, ref, 8);
            number(body, shares, 4);
            number(body, 1, 8);
            body.push_back(printable ? 'Y' : 'N');
            number(body, price, 4);
            put(body);
        }

        // X: cancelled shares, 23 bytes
        void reduce(unsigned locate, std::uint64_t ts, std::uint64_t ref, std::uint32_t shares) {
            Bytes body = header('X', locate, ts);
            number(body, ref, 8);
            number(body, shares, 4);
            put(body);
        }

        // D: deleted, 19 bytes
        void remove(unsigned locate, std::uint64_t ts, std::uint64_t ref) {
            Bytes body = header('D', locate, ts);
            number(body, ref, 8);
            put(body);
        }

        // U: replaced, 35 bytes
        void replace(unsigned locate, std::uint64_t ts, std::uint64_t oldRef, std::uint64_t newRef,
                std::uint32_t shares, std::uint32_t price) {
            Bytes body = header('U', locate, ts);
            number(body, oldRef, 8);
            number(body, newRef, 8);
            number(body, shares, 4);
            number(body, price, 4);
            put(body);
        }

        // P: a trade that does not touch the displayed book, 44 bytes
        void trade(unsigned locate, std::uint64_t ts, std::uint32_t shares, std::uint32_t price) {
            Bytes body = header('P', locate, ts);
            number(body, 0, 8);
            body.push_back('B');
            number(body, shares, 4);
            text(body, "STOCK", 8);
            number(body, price, 4);
            number(body, 2, 8);
            put(body);
        }

        // S: system event, 12 bytes
        void system(std::uint64_t ts, char event) {
            Bytes body = header('S', 0, ts);
            body.push_back(static_cast<std::uint8_t>(event));
            put(body);
        }

        const Bytes& bytes() const {return bytes_;}
        std::size_t messages() const {return messages_;}
};

inline void writeFile(const std::string& path, const Bytes& bytes) {
    std::FILE* file = std::fopen(path.c_str(), "wb");
    if (!file) throw std::runtime_error("cannot create " + path);
    // An empty vector may have no data pointer, and fwrite must not be given a null one
    if (!bytes.empty()) std::fwrite(bytes.data(), 1, bytes.size(), file);
    std::fclose(file);
}

// One gzip member
inline Bytes gzip(const Bytes& input) {
    z_stream stream {};
    deflateInit2(&stream, Z_DEFAULT_COMPRESSION, Z_DEFLATED, 16 + MAX_WBITS, 8, Z_DEFAULT_STRATEGY);

    Bytes output(deflateBound(&stream, static_cast<uLong>(input.size())) + 64);
    stream.next_in = const_cast<std::uint8_t*>(input.data());
    stream.avail_in = static_cast<uInt>(input.size());
    stream.next_out = output.data();
    stream.avail_out = static_cast<uInt>(output.size());
    deflate(&stream, Z_FINISH);
    output.resize(stream.total_out);
    deflateEnd(&stream);
    return output;
}

// The bytes split into members, as a file made of several gzip files put together
inline Bytes gzipMembers(const Bytes& input, std::size_t members) {
    Bytes output;
    std::size_t part = input.size() / members + 1;
    for (std::size_t start {0}; start < input.size(); start += part) {
        std::size_t end = std::min(input.size(), start + part);
        Bytes member = gzip(Bytes(input.begin() + start, input.begin() + end));
        output.insert(output.end(), member.begin(), member.end());
    }
    return output;
}

}
