#include "sha256.hpp"

#include <gtest/gtest.h>

#include <string>

namespace {

std::string hashOf(const std::string& text) {
    convert::Sha256 sha;
    sha.update(text.data(), text.size());
    return convert::Sha256::toHex(sha.digest());
}

}

TEST(Sha256, Digest_EmptyInput_MatchesPublishedVector) {
    EXPECT_EQ(hashOf(""), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
}

TEST(Sha256, Digest_Abc_MatchesPublishedVector) {
    EXPECT_EQ(hashOf("abc"), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
}

TEST(Sha256, Digest_TwoBlockMessage_MatchesPublishedVector) {
    EXPECT_EQ(hashOf("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
}

TEST(Sha256, Digest_OneMillionAs_MatchesPublishedVector) {
    convert::Sha256 sha;
    std::string chunk(1'000, 'a');
    for (int i {0}; i < 1'000; ++i) sha.update(chunk.data(), chunk.size());

    EXPECT_EQ(convert::Sha256::toHex(sha.digest()), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
}

TEST(Sha256, Update_AnySplit_GivesTheSameDigest) {
    std::string text(1'000, 'x');
    for (std::size_t i {0}; i < text.size(); ++i) text[i] = static_cast<char>('a' + i % 23);

    for (std::size_t split : {1u, 55u, 56u, 63u, 64u, 65u, 500u}) {
        convert::Sha256 sha;
        sha.update(text.data(), split);
        sha.update(text.data() + split, text.size() - split);
        EXPECT_EQ(convert::Sha256::toHex(sha.digest()), hashOf(text)) << "split at " << split;
    }
}

TEST(Sha256, Digest_InTheMiddle_DoesNotDisturbTheHash) {
    convert::Sha256 sha;
    sha.update("ab", 2);
    sha.digest();
    sha.update("c", 1);

    EXPECT_EQ(convert::Sha256::toHex(sha.digest()), hashOf("abc"));
}
