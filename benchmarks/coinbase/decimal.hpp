#pragma once
#include <cstdint>
#include <optional>
#include <string_view>

namespace convert {

constexpr unsigned PRICE_DECIMALS = 2;   // dollars to cents
constexpr unsigned SIZE_DECIMALS = 8;    // BTC to satoshis
constexpr std::uint32_t MAX_UNITS = UINT32_MAX;

// "77374.15" with 2 decimals is 7737415. Plain digits with an optional fraction. More digits than
// decimals is an error unless the extra ones are zeros (the value is still exact). Nothing for
// anything else: a sign, an exponent, a missing digit, a number that does not fit.
inline std::optional<std::uint64_t> parseDecimal(std::string_view text, unsigned decimals) {
    constexpr std::size_t MAX_DIGITS = 18;

    std::size_t dot = text.find('.');
    std::string_view whole = text.substr(0, dot);
    std::string_view fraction = (dot == std::string_view::npos) ? std::string_view {} : text.substr(dot + 1);

    if (whole.empty() || (dot != std::string_view::npos && fraction.empty())) return std::nullopt;
    if (whole.size() + decimals > MAX_DIGITS) return std::nullopt;

    std::uint64_t value {0};
    for (char c : whole) {
        if (c < '0' || c > '9') return std::nullopt;
        value = value * 10 + static_cast<std::uint64_t>(c - '0');
    }

    for (std::size_t i {0}; i < fraction.size(); ++i) {
        char c = fraction[i];
        if (c < '0' || c > '9') return std::nullopt;
        if (i >= decimals) {
            if (c != '0') return std::nullopt;
            continue;
        }
        value = value * 10 + static_cast<std::uint64_t>(c - '0');
    }

    // A short fraction is padded with zeros
    for (std::size_t i {fraction.size()}; i < decimals; ++i) value *= 10;
    return value;
}

inline std::optional<std::uint64_t> parsePriceCents(std::string_view text) {
    return parseDecimal(text, PRICE_DECIMALS);
}

inline std::optional<std::uint64_t> parseSatoshis(std::string_view text) {
    return parseDecimal(text, SIZE_DECIMALS);
}

// The book quantity of an order with this many satoshis, in units of unit satoshis: rounded up so
// that a live order is never 0, clipped to what the replay format and the older releases can hold
inline std::uint32_t unitsOf(std::uint64_t satoshis, std::uint64_t unit) {
    std::uint64_t units = (satoshis + unit - 1) / unit;
    return units > MAX_UNITS ? MAX_UNITS : static_cast<std::uint32_t>(units);
}

}
