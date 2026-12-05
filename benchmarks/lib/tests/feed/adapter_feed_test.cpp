#include "adapter.hpp"

#include <gtest/gtest.h>

#include <cstdint>

namespace {

bench_book_config makeConfig(std::int32_t minPrice, std::int32_t maxPrice) {
    return {1, minPrice, maxPrice, 4'096};
}

TEST(AdapterFeed, Trade_LeavesTheBufferEmpty) {
    bench::Book adapter(makeConfig(900, 1'100));
    ASSERT_TRUE(adapter.feedOn());

    adapter.add(1, false, true, 1'000, 10);
    bench::AddResult result = adapter.add(2, false, false, 1'000, 4);

    ASSERT_EQ(result.trades, 1u);
    EXPECT_EQ(adapter.pendingEvents(), 0u);

    adapter.cancel(1);
    EXPECT_EQ(adapter.pendingEvents(), 0u);
}

TEST(AdapterFeed, Modify_LeavesTheBufferEmpty) {
    bench::Book adapter(makeConfig(900, 1'100));
    ASSERT_TRUE(adapter.feedOn());
    std::uint64_t id = adapter.add(1, false, false, 1'000, 10).id;
    bench::AddResult out;

    ASSERT_TRUE(adapter.modify(id, 1'010, 10, out));

    EXPECT_EQ(adapter.pendingEvents(), 0u);
}

} // namespace
