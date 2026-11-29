#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>

namespace convert {

using Sha256Digest = std::array<std::uint8_t, 32>;

class Sha256 {
    private:
        std::array<std::uint32_t, 8> state_;
        std::array<std::uint8_t, 64> block_ {};
        std::size_t blockSize_ {0};
        std::uint64_t totalBytes_ {0};

        void compress(const std::uint8_t* block);

    public:
        Sha256();

        void update(const void* data, std::size_t size);

        // Of everything so far; the hash can keep going afterwards
        Sha256Digest digest() const;

        static std::string toHex(const Sha256Digest& digest);
};

}
