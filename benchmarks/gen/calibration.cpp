#include "calibration.hpp"

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <stdexcept>

namespace {

// --------------------------
// SHA-256
// --------------------------

constexpr std::uint32_t ROUND_CONSTANTS[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
};

std::uint32_t rotateRight(std::uint32_t value, int bits) {
    return (value >> bits) | (value << (32 - bits));
}

class Sha256 {
    private:
        std::array<std::uint32_t, 8> state_ {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
        std::array<std::uint8_t, 64> block_ {};
        std::size_t filled_ {0};
        std::uint64_t total_ {0};

        void compress(const std::uint8_t* data) {
            std::uint32_t w[64];
            for (int i {0}; i < 16; ++i) {
                w[i] = static_cast<std::uint32_t>(data[4 * i]) << 24 | static_cast<std::uint32_t>(data[4 * i + 1]) << 16
                        | static_cast<std::uint32_t>(data[4 * i + 2]) << 8 | data[4 * i + 3];
            }
            for (int i {16}; i < 64; ++i) {
                std::uint32_t s0 = rotateRight(w[i - 15], 7) ^ rotateRight(w[i - 15], 18) ^ (w[i - 15] >> 3);
                std::uint32_t s1 = rotateRight(w[i - 2], 17) ^ rotateRight(w[i - 2], 19) ^ (w[i - 2] >> 10);
                w[i] = w[i - 16] + s0 + w[i - 7] + s1;
            }

            std::array<std::uint32_t, 8> v = state_;
            for (int i {0}; i < 64; ++i) {
                std::uint32_t s1 = rotateRight(v[4], 6) ^ rotateRight(v[4], 11) ^ rotateRight(v[4], 25);
                std::uint32_t choice = (v[4] & v[5]) ^ (~v[4] & v[6]);
                std::uint32_t first = v[7] + s1 + choice + ROUND_CONSTANTS[i] + w[i];
                std::uint32_t s0 = rotateRight(v[0], 2) ^ rotateRight(v[0], 13) ^ rotateRight(v[0], 22);
                std::uint32_t majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
                std::uint32_t second = s0 + majority;

                v[7] = v[6];
                v[6] = v[5];
                v[5] = v[4];
                v[4] = v[3] + first;
                v[3] = v[2];
                v[2] = v[1];
                v[1] = v[0];
                v[0] = first + second;
            }
            for (int i {0}; i < 8; ++i) state_[i] += v[i];
        }

    public:
        void update(const std::uint8_t* data, std::size_t length) {
            total_ += length;
            while (length > 0) {
                std::size_t take = std::min(length, block_.size() - filled_);
                std::memcpy(block_.data() + filled_, data, take);
                filled_ += take;
                data += take;
                length -= take;

                if (filled_ == block_.size()) {
                    compress(block_.data());
                    filled_ = 0;
                }
            }
        }

        std::array<std::uint8_t, 32> finish() {
            std::uint64_t bits = total_ * 8;
            std::uint8_t padding[72] = {0x80};
            std::size_t padLength = (filled_ < 56) ? 56 - filled_ : 120 - filled_;
            for (int i {0}; i < 8; ++i) padding[padLength + i] = static_cast<std::uint8_t>(bits >> (56 - 8 * i));
            update(padding, padLength + 8);

            std::array<std::uint8_t, 32> out {};
            for (int i {0}; i < 8; ++i) {
                for (int j {0}; j < 4; ++j) out[4 * i + j] = static_cast<std::uint8_t>(state_[i] >> (24 - 8 * j));
            }
            return out;
        }
};

// --------------------------
// Table parsing
// --------------------------

std::uint64_t parseCount(const std::string& key, const std::string& token) {
    std::uint64_t value {0};
    auto [end, error] = std::from_chars(token.data(), token.data() + token.size(), value);
    if (error != std::errc {} || end != token.data() + token.size())
        throw std::runtime_error("calibration key " + key + " has a bad count: " + token);
    return value;
}

using Rows = std::map<std::string, std::vector<std::string>>;

const std::vector<std::string>& rowOf(const Rows& rows, const std::string& key) {
    auto it = rows.find(key);
    if (it == rows.end())
        throw std::runtime_error("calibration table is missing key " + key);
    return it->second;
}

Counts countsOf(const Rows& rows, const std::string& key, std::size_t expected) {
    const std::vector<std::string>& tokens = rowOf(rows, key);
    if (tokens.size() != expected) {
        throw std::runtime_error("calibration key " + key + " has " + std::to_string(tokens.size())
                + " counts, expected " + std::to_string(expected));
    }

    Counts counts;
    std::uint64_t sum {0};
    for (const std::string& token : tokens) {
        counts.push_back(parseCount(key, token));
        sum += counts.back();
    }
    if (sum == 0 && key.rfind("lifeMsg", 0) != 0 && key.rfind("uMat", 0) != 0)
        throw std::runtime_error("calibration key " + key + " has only zero counts");
    return counts;
}

}

Digest digestOf(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file)
        throw std::runtime_error("cannot open " + path);

    Sha256 hash;
    Digest digest;
    std::vector<char> buffer(1 << 16);
    while (file) {
        file.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        std::size_t got = static_cast<std::size_t>(file.gcount());
        hash.update(reinterpret_cast<const std::uint8_t*>(buffer.data()), got);
        digest.size += got;
    }
    digest.sha256 = hash.finish();
    return digest;
}

Calibration loadCalibration(const std::string& path) {
    std::ifstream file(path);
    if (!file)
        throw std::runtime_error("cannot open " + path);

    Calibration table;
    Rows rows;
    std::string line;
    while (std::getline(file, line)) {
        if (line.empty()) continue;

        if (line[0] == '#') {
            if (table.header.empty()) table.header = line;
            continue;
        }

        std::istringstream words(line);
        std::string key, word;
        words >> key;
        while (words >> word) rows[key].push_back(word);
    }

    for (std::size_t row {0}; row < EVENTS; ++row)
        table.trans.push_back(countsOf(rows, "trans." + std::to_string(row), EVENTS));

    table.mixD = countsOf(rows, "mix.D", 1)[0];
    table.mixX = countsOf(rows, "mix.X", 1)[0];
    if (table.mixD + table.mixX == 0)
        throw std::runtime_error("calibration keys mix.D and mix.X are both zero");

    table.addDist = countsOf(rows, "addDist", DISTANCE_BUCKETS);

    std::uint64_t lifeSum {0};
    for (std::size_t row {0}; row < LIFE_ROWS; ++row) {
        table.life.push_back(countsOf(rows, "lifeMsg.cancelled." + std::to_string(row), LIFE_COLUMNS));
        for (std::uint64_t count : table.life.back()) lifeSum += count;
    }
    if (lifeSum == 0)
        throw std::runtime_error("calibration lifetimes have only zero counts");

    table.addSizeLog2 = countsOf(rows, "addSize.log2", SIZE_BUCKETS);
    for (const std::string& token : rowOf(rows, "addSize.top")) {
        std::size_t colon = token.find(':');
        if (colon == std::string::npos)
            throw std::runtime_error("calibration key addSize.top has a bad pair: " + token);
        std::uint64_t value = parseCount("addSize.top", token.substr(0, colon));
        std::uint64_t count = parseCount("addSize.top", token.substr(colon + 1));
        if (value == 0 || value > UINT32_MAX)
            throw std::runtime_error("calibration key addSize.top has a bad size: " + token);
        table.addSizeTop.emplace_back(static_cast<std::uint32_t>(value), count);
    }

    table.uMove = countsOf(rows, "uMove", MOVE_BUCKETS);
    table.uMatSame = countsOf(rows, "uMat.same", 3);
    table.uMatChanged = countsOf(rows, "uMat.changed", 3);
    table.xShare = countsOf(rows, "xShare", SHARE_BUCKETS);
    table.gDepthRatio = countsOf(rows, "gDepthRatio", RATIO_BUCKETS);
    table.gLevels = countsOf(rows, "gLevels", LEVEL_BUCKETS);
    table.gOrders = countsOf(rows, "gOrders", ORDER_BUCKETS);

    table.digest = digestOf(path);
    std::size_t slash = path.find_last_of('/');
    table.name = (slash == std::string::npos) ? path : path.substr(slash + 1);
    return table;
}
