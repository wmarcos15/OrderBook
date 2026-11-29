#include "json_scan.hpp"

#include <gtest/gtest.h>

#include <string>
#include <utility>
#include <vector>

using convert::JsonArray;
using convert::JsonKind;
using convert::JsonObject;
using convert::JsonValue;

namespace {

std::vector<std::pair<std::string, std::string>> members(const std::string& text, bool* failed = nullptr) {
    std::vector<std::pair<std::string, std::string>> result;
    JsonObject object(text);
    std::string_view key;
    JsonValue value;

    while (object.next(key, value)) result.emplace_back(std::string(key), std::string(value.text));
    if (failed) *failed = object.failed();
    return result;
}

}

TEST(JsonScan, Object_FlatMessage_GivesEveryMember) {
    auto result = members(R"({"price":"77374.15","sequence":138610498426,"ok":true,"none":null,"time":"2026-11-01T00:00:00Z"})");

    ASSERT_EQ(result.size(), 5u);
    EXPECT_EQ(result[0], std::make_pair(std::string("price"), std::string("77374.15")));
    EXPECT_EQ(result[1], std::make_pair(std::string("sequence"), std::string("138610498426")));
    EXPECT_EQ(result[2], std::make_pair(std::string("ok"), std::string("true")));
    EXPECT_EQ(result[3], std::make_pair(std::string("none"), std::string("null")));
}

TEST(JsonScan, Object_Kinds_AreTold) {
    JsonObject object(R"({"a":"x","b":12,"c":false,"d":[1,2],"e":{"f":"}"}})");
    std::string_view key;
    JsonValue value;
    std::vector<JsonKind> kinds;

    while (object.next(key, value)) kinds.push_back(value.kind);

    EXPECT_FALSE(object.failed());
    EXPECT_EQ(kinds, (std::vector<JsonKind> {JsonKind::string, JsonKind::number, JsonKind::literal, JsonKind::array,
            JsonKind::object}));
}

TEST(JsonScan, Object_Spaces_AreSkipped) {
    auto result = members(" { \"a\" : \"1\" , \"b\" : 2 } ");
    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[1].second, "2");
}

TEST(JsonScan, Object_Empty_HasNoMembers) {
    bool failed {true};
    EXPECT_TRUE(members("{}", &failed).empty());
    EXPECT_FALSE(failed);
}

TEST(JsonScan, Object_EscapedString_IsFlagged) {
    JsonObject object(R"({"a":"x\"y"})");
    std::string_view key;
    JsonValue value;

    ASSERT_TRUE(object.next(key, value));
    EXPECT_TRUE(value.escaped);
    EXPECT_EQ(value.text, R"(x\"y)");
}

TEST(JsonScan, Object_NestedArraysAndStringsWithBrackets_AreSkippedWhole) {
    auto result = members(R"({"bids":[["1.00","2","id"],["]","3","}"]],"after":"yes"})");

    ASSERT_EQ(result.size(), 2u);
    EXPECT_EQ(result[0].second, R"([["1.00","2","id"],["]","3","}"]])");
    EXPECT_EQ(result[1].second, "yes");
}

TEST(JsonScan, Object_BadText_Fails) {
    for (const char* text : {"", "[1]", "{", "{\"a\"", "{\"a\":", "{\"a\":\"x", "{\"a\":1,", "{\"a\":1 \"b\":2}",
            "{a:1}", "{\"a\":[1,2}", "{\"a\":-}", "{\"a\":tru}"}) {
        bool failed {false};
        members(text, &failed);
        EXPECT_TRUE(failed) << text;
    }
}

TEST(JsonScan, Array_Elements_AreWalkedInOrder) {
    JsonArray array(R"(["a", 2, ["x","y"], {"k":1}])");
    JsonValue value;
    std::vector<std::string> texts;

    while (array.next(value)) texts.emplace_back(value.text);

    EXPECT_FALSE(array.failed());
    EXPECT_EQ(texts, (std::vector<std::string> {"a", "2", R"(["x","y"])", R"({"k":1})"}));
}

TEST(JsonScan, Array_BadText_Fails) {
    JsonArray array("[1,");
    JsonValue value;

    EXPECT_TRUE(array.next(value));
    EXPECT_FALSE(array.next(value));
    EXPECT_TRUE(array.failed());
}
