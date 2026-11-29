#pragma once
#include "book_model.hpp"
#include "rng.hpp"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace bench {

// Picks distinct levels of a model, each as likely as its share of the orders, as when a random resting order
// is picked. The list of levels is made once; the caller builds it again when matches says it no longer fits.
class LevelPicker {
public:
    using Pick = std::pair<bool, std::int32_t>; // sell, price

private:
    std::vector<Pick> levels_;
    std::vector<std::uint64_t> weights_; // order counts summed up to each level
    std::vector<char> taken_;
    std::size_t minSize_ {0}, maxSize_ {0};
    std::size_t orders_ {0}, bids_ {0}, asks_ {0}; // the shape of the model it was built on
    bool built_ {false};

public:
    // The levels of the model with minSize to maxSize orders, each weighted by its order count
    void build(const BookModel& model, std::size_t minSize, std::size_t maxSize) {
        levels_.clear();
        weights_.clear();

        std::uint64_t sum {0};
        for (bool sell : {false, true}) {
            model.forEachLevel(sell, [&](std::int32_t price, const BookModel::Level& level) {
                if (level.size() >= minSize && level.size() <= maxSize) {
                    sum += level.size();
                    levels_.emplace_back(sell, price);
                    weights_.push_back(sum);
                }
                return true;
            });
        }

        taken_.assign(levels_.size(), 0);
        minSize_ = minSize;
        maxSize_ = maxSize;
        orders_ = model.size();
        bids_ = model.levelCount(false);
        asks_ = model.levelCount(true);
        built_ = true;
    }

    // True when the list was built for these sizes on a model with the same orders and levels a side
    bool matches(const BookModel& model, std::size_t minSize, std::size_t maxSize) const {
        return built_ && minSize_ == minSize && maxSize_ == maxSize && orders_ == model.size()
                && bids_ == model.levelCount(false) && asks_ == model.levelCount(true);
    }

    std::size_t levelCount() const {return levels_.size();}
    std::uint64_t orderCount() const {return weights_.empty() ? 0 : weights_.back();}

    // Up to want distinct levels, each draw as likely as its share of the orders, at most want * 64 draws
    std::vector<Pick> pick(std::size_t want, Rng& rng) {
        std::vector<Pick> picked;
        if (levels_.empty()) return picked;

        std::vector<std::size_t> taken;
        std::size_t goal = std::min(want, levels_.size());

        for (std::size_t tries {0}; picked.size() < goal && tries < want * 64; ++tries) {
            std::uint64_t draw = rng.below(weights_.back());
            auto index = static_cast<std::size_t>(
                    std::upper_bound(weights_.begin(), weights_.end(), draw) - weights_.begin());
            if (taken_[index]) continue;

            taken_[index] = 1;
            taken.push_back(index);
            picked.push_back(levels_[index]);
        }

        for (std::size_t index : taken) taken_[index] = 0;
        return picked;
    }
};

} // namespace bench
