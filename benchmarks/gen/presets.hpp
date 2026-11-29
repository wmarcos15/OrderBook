#pragma once

#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>

// Prices are in ticks. The market starts at MID0 and every price stays inside the band.
constexpr std::int32_t MID0 = 1'000'000;
constexpr std::int32_t BAND_HALF = 400'000;
constexpr std::int32_t BAND_MIN = MID0 - BAND_HALF;
constexpr std::int32_t BAND_MAX = MID0 + BAND_HALF;

// The market itself stays further in, so that an order placed away from it still fits the band
constexpr std::int32_t MARKET_LIMIT = 390'000;

constexpr std::uint64_t MAX_LIFETIME = std::uint64_t {1} << 22;
constexpr std::uint64_t MAX_DISTANCE = std::uint64_t {1} << 18;
// The addDist table counts the new half of every replace, and 89% of the replaced orders are
// more than 64 ticks from the best (itch-flow-stats.md, replaces, 2025). A plain add therefore
// takes a bucket from 64 ticks out with this chance: the far share of plain adds then is about
// 8%, which with the replaces gives the table's 42%.
constexpr std::size_t FAR_BUCKET = 66;
constexpr double FAR_ACCEPT = 0.12;
// A scheduled death waits at most this many messages before an add gives way to its cancel
constexpr std::uint64_t MAX_LATENESS = 0;
// With a drift, the lag of the best behind the market that sets off IOCs to catch up, in ticks
constexpr std::int64_t CATCHUP_TICKS = 16;
constexpr std::uint32_t JUMP_MIN = 16;
constexpr std::uint32_t JUMP_MAX = 256;

// The long-lived resting orders, copied from the shape of a real book: levels per side from 64
// ticks out, by distance from the best of the side (bucket b = [2^(b-1), 2^b) ticks) and by orders
// in the level (bucket s = [2^s, 2^(s+1))), in hundredths, the mean of the day's samples
// (spikes/book-shape in the research folder). The flow itself fills the part near the best.
struct ResidentCell {
    std::uint8_t distance;
    std::uint8_t size;
    std::uint32_t levels; // per side, x100
};

// NVDA 2025-12-08, 78 samples: 76 k orders and 5.8 k levels per side
constexpr ResidentCell RESIDENT_NVDA[] = {
    {7, 0, 854}, {7, 1, 1941}, {7, 2, 1862}, {7, 3, 717}, {7, 4, 314}, {7, 5, 140}, {7, 6, 74}, {7, 7, 58},
    {7, 8, 9}, {7, 9, 9}, {7, 10, 8}, {8, 0, 1510}, {8, 1, 3273}, {8, 2, 3849}, {8, 3, 1742}, {8, 4, 726},
    {8, 5, 404}, {8, 6, 155}, {8, 7, 97}, {8, 8, 51}, {8, 9, 46}, {8, 10, 44}, {8, 11, 1}, {9, 0, 3286},
    {9, 1, 6781}, {9, 2, 7554}, {9, 3, 3305}, {9, 4, 1618}, {9, 5, 737}, {9, 6, 215}, {9, 7, 199}, {9, 8, 24},
    {9, 9, 100}, {9, 10, 71}, {9, 11, 53}, {10, 0, 9432}, {10, 1, 16790}, {10, 2, 11801}, {10, 3, 4600},
    {10, 4, 1532}, {10, 5, 554}, {10, 6, 158}, {10, 7, 228}, {10, 8, 164}, {10, 9, 212}, {10, 10, 91},
    {10, 11, 83}, {11, 0, 15867}, {11, 1, 28313}, {11, 2, 26800}, {11, 3, 14829}, {11, 4, 3877},
    {11, 5, 1679}, {11, 6, 892}, {11, 7, 131}, {11, 8, 581}, {11, 9, 517}, {11, 10, 124}, {11, 11, 215},
    {11, 12, 50}, {12, 0, 49713}, {12, 1, 56279}, {12, 2, 31728}, {12, 3, 10650}, {12, 4, 3042}, {12, 5, 965},
    {12, 6, 1271}, {12, 7, 1056}, {12, 8, 600}, {12, 9, 249}, {12, 10, 231}, {12, 11, 249}, {13, 0, 82771},
    {13, 1, 30813}, {13, 2, 6988}, {13, 3, 3158}, {13, 4, 2582}, {13, 5, 1469}, {13, 6, 378}, {13, 7, 601},
    {13, 8, 463}, {13, 9, 50}, {13, 10, 119}, {14, 0, 56609}, {14, 1, 12610}, {14, 2, 4006}, {14, 3, 2603},
    {14, 4, 2009}, {14, 5, 614}, {14, 6, 553}, {14, 7, 255}, {14, 8, 150}, {14, 9, 50}, {15, 0, 10822},
    {15, 1, 2187}, {15, 2, 1088}, {15, 3, 460}, {15, 4, 236}, {15, 7, 145}, {16, 0, 2494}, {16, 1, 453},
    {16, 2, 200}, {16, 3, 200}, {16, 4, 50}, {17, 0, 2738}, {17, 1, 553}, {17, 2, 100}, {17, 3, 50},
    {17, 6, 50}, {18, 0, 622}, {18, 1, 100}, {18, 2, 99}, {18, 3, 1},
};

// QQQ 2025-12-08, 78 samples: 13.7 k orders and 2.7 k levels per side
constexpr ResidentCell RESIDENT_QQQ[] = {
    {7, 0, 2205}, {7, 1, 1258}, {7, 2, 197}, {7, 3, 54}, {7, 4, 21}, {7, 5, 1}, {7, 6, 14}, {7, 7, 14},
    {7, 8, 1}, {8, 0, 3441}, {8, 1, 1360}, {8, 2, 259}, {8, 3, 82}, {8, 4, 44}, {8, 5, 31}, {8, 6, 32},
    {8, 7, 10}, {8, 8, 12}, {9, 0, 5971}, {9, 1, 1890}, {9, 2, 410}, {9, 3, 122}, {9, 4, 64}, {9, 5, 132},
    {9, 6, 35}, {9, 7, 10}, {9, 8, 32}, {10, 0, 10304}, {10, 1, 3274}, {10, 2, 795}, {10, 3, 94},
    {10, 4, 182}, {10, 5, 171}, {10, 6, 74}, {10, 7, 65}, {10, 8, 35}, {10, 9, 1}, {11, 0, 17324},
    {11, 1, 5041}, {11, 2, 718}, {11, 3, 353}, {11, 4, 335}, {11, 5, 176}, {11, 6, 185}, {11, 7, 169},
    {11, 8, 4}, {12, 0, 19182}, {12, 1, 4627}, {12, 2, 1499}, {12, 3, 586}, {12, 4, 438}, {12, 5, 456},
    {12, 6, 103}, {12, 7, 124}, {12, 8, 91}, {12, 9, 50}, {13, 0, 45071}, {13, 1, 17197}, {13, 2, 4222},
    {13, 3, 1628}, {13, 4, 1242}, {13, 5, 1083}, {13, 6, 737}, {13, 7, 100}, {13, 8, 113}, {13, 9, 200},
    {13, 10, 50}, {14, 0, 42109}, {14, 1, 11638}, {14, 2, 3177}, {14, 3, 2477}, {14, 4, 1458}, {14, 5, 459},
    {14, 6, 376}, {14, 7, 201}, {14, 8, 147}, {14, 9, 1}, {15, 0, 26488}, {15, 1, 6429}, {15, 2, 3226},
    {15, 3, 1378}, {15, 4, 795}, {15, 5, 179}, {15, 6, 99}, {15, 7, 53}, {16, 0, 7449}, {16, 1, 1347},
    {16, 2, 365}, {16, 3, 247}, {16, 4, 101}, {16, 5, 3}, {17, 0, 63}, {17, 2, 50}, {18, 1, 50},
};

// Resident orders per side: the real book's total minus what the flow alone leaves resting
constexpr std::uint64_t RESIDENT_TYPICAL = 12'700;
constexpr std::uint64_t RESIDENT_LARGE = 65'000;

struct Preset {
    const char* name;
    std::uint64_t lifeScale;        // measured lifetimes are multiplied by this
    std::uint64_t lifeCap;          // and cut at this many messages (at most MAX_LIFETIME)
    std::uint64_t maxDistance;      // ticks from the market an add or a move can reach (at most MAX_DISTANCE)
    double walkProbability;         // per message, the market moves one tick
    double jumpProbability;         // per message, the market jumps JUMP_MIN to JUMP_MAX ticks
    double pullBack;                // change of the up probability per tick away from MID0
    double anchorPull;              // chance per tick that an add moves the best toward the anchor
    std::uint64_t residentPerSide;  // long-lived orders per side, put in at the end of the warm-up
    std::span<const ResidentCell> residentShape;
    std::uint64_t warmup;           // messages before the snapshot
};

// Tuned on itch-2025-12-08-top20, one run at a time. Typical is shaped like QQQ (about 14 k orders
// and 2.7 k levels per side), large like NVDA (about 76 k and 5.8 k). Typical cuts the measured
// lifetimes short and keeps the market close, so its flow alone leaves about 1 k orders resting.
constexpr Preset TYPICAL {"typical", 1, 110'000, 4'095, 0.02, 2e-6, 1e-4, 0.02, RESIDENT_TYPICAL, RESIDENT_QQQ, 5'000'000};
constexpr Preset LARGE   {"large",   1, MAX_LIFETIME, MAX_DISTANCE, 0.02, 2e-6, 1e-4, 0.02, RESIDENT_LARGE, RESIDENT_NVDA, 20'000'000};
constexpr Preset LONG    {"long",    1, 110'000, 4'095, 0.02, 2e-6, 1e-4, 0.02, RESIDENT_TYPICAL, RESIDENT_QQQ, 5'000'000};

inline const Preset& findPreset(const std::string& name) {
    if (name == "typical") return TYPICAL;
    if (name == "large") return LARGE;
    if (name == "long") return LONG;
    throw std::invalid_argument("unknown preset " + name);
}
