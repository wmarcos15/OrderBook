#pragma once

#include <cstdint>
#include <cstdio>
#include <string>

// Writes Nasdaq TotalView-ITCH 5.0 messages for one stock, each behind its two byte length,
// as research itch_flow reads them. Prices come in ticks and go out in ITCH units.
class ItchWriter {
    public:
        // ITCH prices have four decimals, so 100 units is one cent
        static constexpr std::uint32_t UNITS_PER_TICK = 100;
        static constexpr std::uint16_t LOCATE = 1;

    private:
        std::FILE* file_ {nullptr};
        std::uint64_t nextMatch_ {1};

        void put(const std::uint8_t* message, std::size_t length);

    public:
        explicit ItchWriter(const std::string& path);
        ItchWriter(const ItchWriter&) = delete;
        ItchWriter& operator=(const ItchWriter&) = delete;
        ~ItchWriter();

        // Stock directory (R)
        void directory(std::uint64_t ns);

        // Add order (A)
        void add(std::uint64_t ns, std::uint64_t ref, bool buy, std::uint32_t shares, std::int32_t priceTicks);

        // Order executed (E)
        void execute(std::uint64_t ns, std::uint64_t ref, std::uint32_t shares);

        // Order cancel (X): takes shares off an order
        void cancel(std::uint64_t ns, std::uint64_t ref, std::uint32_t shares);

        // Order delete (D)
        void remove(std::uint64_t ns, std::uint64_t ref);

        // Order replace (U)
        void replace(std::uint64_t ns, std::uint64_t oldRef, std::uint64_t newRef, std::uint32_t shares,
                std::int32_t priceTicks);

        void finish();
};
