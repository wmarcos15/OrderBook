#pragma once

#include "rng.hpp"

#include <cstddef>
#include <cstdint>
#include <stdexcept>
#include <vector>

// Vose alias table on integers. Bucket i holds total_ units; drawing (i, r) with r in [0, total_)
// gives i when r < threshold_[i] and alias_[i] otherwise, so over all (i, r) pairs an outcome k
// appears exactly size() * counts[k] times.
class AliasTable {
    private:
        std::vector<std::uint64_t> threshold_;
        std::vector<std::uint32_t> alias_;
        std::uint64_t total_ {0};

    public:
        explicit AliasTable(const std::vector<std::uint64_t>& counts) {
            const std::size_t n = counts.size();
            if (n == 0)
                throw std::invalid_argument("alias table needs at least one count");

            unsigned __int128 sum = 0;
            for (std::uint64_t count : counts) sum += count;
            if (sum == 0)
                throw std::invalid_argument("alias table needs a nonzero count");
            if (sum * n > UINT64_MAX)
                throw std::invalid_argument("alias table counts too large");
            total_ = static_cast<std::uint64_t>(sum);

            // Every weight is scaled by n so that a bucket holds exactly total_
            std::vector<std::uint64_t> scaled(n);
            std::vector<std::uint32_t> small, large;
            for (std::size_t i {0}; i < n; ++i) {
                scaled[i] = counts[i] * n;
                (scaled[i] < total_ ? small : large).push_back(static_cast<std::uint32_t>(i));
            }

            threshold_.assign(n, total_);
            alias_.resize(n);
            for (std::size_t i {0}; i < n; ++i) alias_[i] = static_cast<std::uint32_t>(i);

            while (!small.empty() && !large.empty()) {
                std::uint32_t s = small.back();
                small.pop_back();
                std::uint32_t l = large.back();

                threshold_[s] = scaled[s];
                alias_[s] = l;
                scaled[l] -= total_ - scaled[s];

                if (scaled[l] < total_) {
                    large.pop_back();
                    small.push_back(l);
                }
            }
            // Whatever is left holds exactly total_ and keeps its default
        }

        std::size_t size() const {return threshold_.size();}
        std::uint64_t total() const {return total_;}

        std::size_t pick(std::size_t bucket, std::uint64_t r) const {
            return r < threshold_[bucket] ? bucket : alias_[bucket];
        }

        std::size_t sample(Rng& rng) const {
            std::size_t bucket = static_cast<std::size_t>(rng.below(threshold_.size()));
            return pick(bucket, rng.below(total_));
        }
};
