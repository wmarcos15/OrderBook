#pragma once

#include <cstdint>
#include <random>

// mt19937_64 with the two draws every part needs
class Rng {
    private:
        std::mt19937_64 engine_;

    public:
        explicit Rng(std::uint64_t seed = std::mt19937_64::default_seed)
            : engine_ {seed}
        {}

        std::uint64_t next() {return engine_();}

        // Uniform in [0, n) without bias and without a division in the common case (Lemire)
        std::uint64_t below(std::uint64_t n) {
            if (n == 0) return 0;

            unsigned __int128 product = static_cast<unsigned __int128>(engine_()) * n;
            std::uint64_t low = static_cast<std::uint64_t>(product);
            if (low < n) {
                std::uint64_t threshold = (0 - n) % n;
                while (low < threshold) {
                    product = static_cast<unsigned __int128>(engine_()) * n;
                    low = static_cast<std::uint64_t>(product);
                }
            }

            return static_cast<std::uint64_t>(product >> 64);
        }

        // Uniform in [0, 1) with 53 random bits
        double uniform() {return static_cast<double>(engine_() >> 11) * 0x1.0p-53;}
};
