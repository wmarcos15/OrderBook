#include "gz_reader.hpp"
#include "itch_bytes.hpp"

#include <gtest/gtest.h>

#include <filesystem>
#include <string>

namespace {

class GzReaderTest : public ::testing::Test {
    protected:
        std::filesystem::path dir_;

        void SetUp() override {
            dir_ = std::filesystem::temp_directory_path() / ("gz_reader_test_" + std::to_string(::getpid()));
            std::filesystem::create_directories(dir_);
        }

        void TearDown() override {
            std::filesystem::remove_all(dir_);
        }

        std::string write(const std::string& name, const itch::Bytes& bytes) {
            std::string path = (dir_ / name).string();
            itch::writeFile(path, bytes);
            return path;
        }

        static itch::Bytes textBytes(const std::string& text) {
            return itch::Bytes(text.begin(), text.end());
        }

        // Bytes that deflate badly, so that cutting the file loses data
        static itch::Bytes noise(std::size_t size) {
            itch::Bytes bytes(size);
            std::uint32_t state = 12345;
            for (auto& byte : bytes) {
                state = state * 1664525u + 1013904223u;
                byte = static_cast<std::uint8_t>(state >> 24);
            }
            return bytes;
        }

        static std::string readAll(convert::GzReader& reader, std::size_t piece) {
            std::string text;
            std::string buffer(piece, '\0');
            while (std::size_t count = reader.read(buffer.data(), buffer.size()))
                text.append(buffer.data(), count);
            return text;
        }
};

}

TEST_F(GzReaderTest, Read_TwoConcatenatedMembers_ReturnsBothInOrder) {
    itch::Bytes file = itch::gzip(textBytes("hello "));
    itch::Bytes second = itch::gzip(textBytes("world"));
    file.insert(file.end(), second.begin(), second.end());

    convert::GzReader reader(write("two.gz", file));

    EXPECT_EQ(readAll(reader, 4096), "hello world");
}

TEST_F(GzReaderTest, Read_OneByteAtATime_ReturnsTheSameBytes) {
    itch::Bytes file = itch::gzipMembers(textBytes("a longer text that is cut in three members"), 3);

    convert::GzReader reader(write("three.gz", file));

    EXPECT_EQ(readAll(reader, 1), "a longer text that is cut in three members");
}

TEST_F(GzReaderTest, Read_EmptyFile_ReturnsNothing) {
    convert::GzReader reader(write("empty.gz", {}));

    char byte;
    EXPECT_EQ(reader.read(&byte, 1), 0u);
}

TEST_F(GzReaderTest, Read_TruncatedStream_ReturnsWhatWasDecodedThenThrows) {
    itch::Bytes data = noise(200'000);
    itch::Bytes file = itch::gzip(data);
    file.resize(file.size() / 2);

    convert::GzReader reader(write("cut.gz", file));

    std::string buffer(10'000, '\0');
    std::size_t total {0};
    EXPECT_THROW({
        while (std::size_t count = reader.read(buffer.data(), buffer.size())) total += count;
    }, std::runtime_error);
    EXPECT_GT(total, 50'000u);
    EXPECT_LT(total, data.size());
}

TEST_F(GzReaderTest, Read_TruncatedStreamButOnlyTheStart_DoesNotThrow) {
    itch::Bytes data = noise(200'000);
    itch::Bytes file = itch::gzip(data);
    file.resize(file.size() / 2);

    convert::GzReader reader(write("cut.gz", file));

    std::string buffer(20'000, '\0');
    EXPECT_EQ(reader.read(buffer.data(), buffer.size()), buffer.size());
}

TEST_F(GzReaderTest, Read_CorruptData_Throws) {
    itch::Bytes file = itch::gzip(noise(10'000));
    for (std::size_t i {20}; i < 40; ++i) file[i] ^= 0x5a;

    convert::GzReader reader(write("bad.gz", file));

    std::string buffer(20'000, '\0');
    EXPECT_THROW(while (reader.read(buffer.data(), buffer.size())) {}, std::runtime_error);
}

TEST_F(GzReaderTest, Read_NotAGzipFile_Throws) {
    convert::GzReader reader(write("text.gz", textBytes("this is not a gzip file at all")));

    char buffer[64];
    EXPECT_THROW(reader.read(buffer, sizeof buffer), std::runtime_error);
}

TEST_F(GzReaderTest, Constructor_MissingFile_Throws) {
    EXPECT_THROW(convert::GzReader((dir_ / "missing.gz").string()), std::runtime_error);
}

TEST_F(GzReaderTest, RawDigest_AfterReadingAndSkipping_IsTheHashOfTheFile) {
    itch::Bytes file = itch::gzipMembers(noise(300'000), 2);
    convert::GzReader reader(write("whole.gz", file));

    std::string buffer(1'000, '\0');
    reader.read(buffer.data(), buffer.size());
    reader.skipRest();

    convert::Sha256 expected;
    expected.update(file.data(), file.size());
    EXPECT_EQ(reader.rawBytes(), file.size());
    EXPECT_EQ(reader.rawDigest(), expected.digest());
}

TEST_F(GzReaderTest, SkipRest_ThenRead_ReturnsNothing) {
    convert::GzReader reader(write("skip.gz", itch::gzip(textBytes("some text"))));

    reader.skipRest();

    char byte;
    EXPECT_EQ(reader.read(&byte, 1), 0u);
}
