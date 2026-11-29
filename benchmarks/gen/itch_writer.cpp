#include "itch_writer.hpp"

#include <cstring>
#include <stdexcept>

namespace {

// Message lengths of the ITCH 5.0 specification, without the length field
constexpr std::size_t DIRECTORY_LENGTH = 39;
constexpr std::size_t ADD_LENGTH = 36;
constexpr std::size_t EXECUTE_LENGTH = 31;
constexpr std::size_t CANCEL_LENGTH = 23;
constexpr std::size_t DELETE_LENGTH = 19;
constexpr std::size_t REPLACE_LENGTH = 35;

constexpr std::size_t MAX_LENGTH = 64;

// Big endian, as ITCH has it
void putBytes(std::uint8_t* at, std::uint64_t value, int bytes) {
    for (int i {0}; i < bytes; ++i) at[i] = static_cast<std::uint8_t>(value >> (8 * (bytes - 1 - i)));
}

// The first 11 bytes every message has: type, stock locate, tracking number, timestamp
void putHeader(std::uint8_t* message, char type, std::uint64_t ns) {
    message[0] = static_cast<std::uint8_t>(type);
    putBytes(message + 1, ItchWriter::LOCATE, 2);
    putBytes(message + 3, 0, 2);
    putBytes(message + 5, ns, 6);
}

std::uint32_t unitsOf(std::int32_t priceTicks) {
    return static_cast<std::uint32_t>(priceTicks) * ItchWriter::UNITS_PER_TICK;
}

}

ItchWriter::ItchWriter(const std::string& path) {
    file_ = std::fopen(path.c_str(), "wb");
    if (!file_)
        throw std::runtime_error("cannot create " + path);

    std::setvbuf(file_, nullptr, _IOFBF, 1 << 20);
}

ItchWriter::~ItchWriter() {
    if (file_) std::fclose(file_);
}

void ItchWriter::put(const std::uint8_t* message, std::size_t length) {
    std::uint8_t prefix[2];
    putBytes(prefix, length, 2);
    if (std::fwrite(prefix, 1, 2, file_) != 2 || std::fwrite(message, 1, length, file_) != length)
        throw std::runtime_error("write to the ITCH file failed");
}

void ItchWriter::finish() {
    if (std::fflush(file_) != 0)
        throw std::runtime_error("flush of the ITCH file failed");
}

void ItchWriter::directory(std::uint64_t ns) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'R', ns);
    std::memcpy(message + 11, "GEN     ", 8);
    message[19] = 'Q';          // market category
    message[20] = 'N';          // financial status: normal
    putBytes(message + 21, 100, 4);   // round lot size
    message[25] = 'N';          // round lots only
    message[26] = 'C';          // issue classification: common stock
    std::memcpy(message + 27, "Z ", 2);
    message[29] = 'P';          // authenticity: live
    message[30] = 'N';          // short sale threshold
    message[31] = ' ';          // IPO flag
    message[32] = '1';          // LULD tier
    message[33] = 'N';          // ETP flag
    putBytes(message + 34, 0, 4);
    message[38] = 'N';          // inverse
    put(message, DIRECTORY_LENGTH);
}

void ItchWriter::add(std::uint64_t ns, std::uint64_t ref, bool buy, std::uint32_t shares, std::int32_t priceTicks) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'A', ns);
    putBytes(message + 11, ref, 8);
    message[19] = buy ? 'B' : 'S';
    putBytes(message + 20, shares, 4);
    std::memcpy(message + 24, "GEN     ", 8);
    putBytes(message + 32, unitsOf(priceTicks), 4);
    put(message, ADD_LENGTH);
}

void ItchWriter::execute(std::uint64_t ns, std::uint64_t ref, std::uint32_t shares) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'E', ns);
    putBytes(message + 11, ref, 8);
    putBytes(message + 19, shares, 4);
    putBytes(message + 23, nextMatch_++, 8);
    put(message, EXECUTE_LENGTH);
}

void ItchWriter::cancel(std::uint64_t ns, std::uint64_t ref, std::uint32_t shares) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'X', ns);
    putBytes(message + 11, ref, 8);
    putBytes(message + 19, shares, 4);
    put(message, CANCEL_LENGTH);
}

void ItchWriter::remove(std::uint64_t ns, std::uint64_t ref) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'D', ns);
    putBytes(message + 11, ref, 8);
    put(message, DELETE_LENGTH);
}

void ItchWriter::replace(std::uint64_t ns, std::uint64_t oldRef, std::uint64_t newRef, std::uint32_t shares,
        std::int32_t priceTicks) {
    std::uint8_t message[MAX_LENGTH] {};
    putHeader(message, 'U', ns);
    putBytes(message + 11, oldRef, 8);
    putBytes(message + 19, newRef, 8);
    putBytes(message + 27, shares, 4);
    putBytes(message + 31, unitsOf(priceTicks), 4);
    put(message, REPLACE_LENGTH);
}
