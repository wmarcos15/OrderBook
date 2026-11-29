#include "platform.hpp"

#include <gtest/gtest.h>

#include <vector>

TEST(Platform, Ticks_OneMillionReads_NeverGoBackwards) {
    std::uint64_t previous = platform::ticks();

    for (int i {0}; i < 1'000'000; ++i) {
        std::uint64_t now = platform::ticks();
        ASSERT_GE(now, previous);
        previous = now;
    }
}

TEST(Platform, TickHz_IsPositive) {
    EXPECT_GT(platform::tickHz(), 0.0);
}

TEST(Platform, Ticks_AfterABusyLoop_AdvanceByAPlausibleTime) {
    std::uint64_t start = platform::ticks();
    volatile std::uint64_t sink {0};
    for (int i {0}; i < 5'000'000; ++i) sink = sink + i;
    double seconds = static_cast<double>(platform::ticks() - start) / platform::tickHz();

    EXPECT_GT(seconds, 0.0);
    EXPECT_LT(seconds, 5.0);
}

TEST(Platform, FootprintBytes_IsPositive) {
    EXPECT_GT(platform::footprintBytes(), 0u);
}

TEST(Platform, FootprintBytes_GrowsWhenMemoryIsTouched) {
    std::uint64_t before = platform::footprintBytes();
    std::vector<char> block(64u << 20);
    volatile char* bytes = block.data();
    for (std::size_t i {0}; i < block.size(); i += 4096) bytes[i] = 1;

    EXPECT_GT(platform::footprintBytes(), before + (32u << 20));
}

TEST(Platform, ProcessCounters_CpuTimeGrowsWithWork) {
    platform::Counters before = platform::processCounters();
    volatile std::uint64_t sink {0};
    for (int i {0}; i < 20'000'000; ++i) sink = sink + i;
    platform::Counters after = platform::processCounters();

    EXPECT_GT(after.cpuNs, before.cpuNs);
#ifdef __APPLE__
    // A virtual machine, like the CI runners, reports no instructions at all
    if (after.instructions != 0) EXPECT_GT(after.instructions, before.instructions);
#endif
}

TEST(Platform, SelfCounts_CountsTheWorkBetweenTwoCalls) {
    platform::SelfCounts before = platform::selfCounts();
    volatile std::uint64_t sink {0};
    for (int i {0}; i < 1'000'000; ++i) sink = sink + i;
    platform::SelfCounts after = platform::selfCounts();

    EXPECT_GT(after.cycles, before.cycles);
    if (after.inCycles) EXPECT_GT(after.instructions, before.instructions);
}

TEST(Platform, CpuNumber_IsASmallNumber) {
    EXPECT_LT(platform::cpuNumber(), 4096u);
}

TEST(Platform, SetHighQoS_DoesNotThrow) {
    EXPECT_NO_THROW(platform::setHighQoS());
}
