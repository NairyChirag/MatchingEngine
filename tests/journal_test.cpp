#include <gtest/gtest.h>

#include <sys/resource.h>

#include <csignal>
#include <cstring>
#include <filesystem>
#include <fstream>

#include "runtime/crc32c.h"
#include "runtime/journal.h"
#include "support/temp_dir.h"

namespace me {
namespace {

const EngineConfig kConfig{{{1, 0, 100}, {2, -5, 5}}, 64, 0};

std::vector<JournalRecord> records(std::uint64_t first, std::uint64_t count) {
    std::vector<JournalRecord> out;
    for (std::uint64_t i = 0; i < count; ++i) {
        Command c;
        c.sequence = first + i;
        c.clientOrderId = static_cast<std::uint32_t>(first + i);
        c.symbolId = 1;
        c.price = 50;
        c.quantity = 1;
        out.push_back(makeRecord(c));
    }
    return out;
}

struct JournalTest : ::testing::Test {
    TempDir dir;
    std::string path = dir.file("test.journal");

    void write(std::uint64_t count) {
        JournalWriter w(path, kConfig, {});
        ASSERT_TRUE(w.append(records(w.lastSequence() + 1, count)));
        ASSERT_TRUE(w.sync());
    }
    // Flips one bit, counting from the end of the file.
    void damage(std::uint64_t bytesFromEnd) const {
        std::fstream f(path, std::ios::in | std::ios::out | std::ios::binary);
        const auto at = static_cast<std::streamoff>(size() - bytesFromEnd);
        f.seekg(at);
        const int c = f.get();
        f.seekp(at);
        f.put(static_cast<char>(c ^ 1));
    }
    [[nodiscard]] std::uint64_t size() const { return std::filesystem::file_size(path); }
    [[nodiscard]] std::uint64_t recovered() const {
        std::uint64_t n = 0;
        const JournalWriter w(path, kConfig, [&](const Command& c) { EXPECT_EQ(c.sequence, ++n); });
        EXPECT_EQ(w.lastSequence(), n);
        return n;
    }
};

TEST(Crc32c, KnownAnswer) {
    // The check value published with the polynomial.
    EXPECT_EQ(crc32c(std::as_bytes(std::span("123456789", 9))), 0xE3069283U);
    EXPECT_EQ(crc32c({}), 0U);
}

TEST_F(JournalTest, RecoversWhatWasWrittenAcrossReopens) {
    write(3);
    write(4);
    EXPECT_EQ(recovered(), 7U);
}

TEST_F(JournalTest, HeaderKeepsTheConfig) {
    write(1);
    const JournalScan scan = scanJournal(path, {});
    EXPECT_EQ(scan.config.symbols, kConfig.symbols);
    EXPECT_EQ(scan.config.orderCapacity, kConfig.orderCapacity);
    EXPECT_EQ(scan.records, 1U);
}

TEST_F(JournalTest, AnotherConfigIsRefused) {
    write(1);
    EngineConfig other = kConfig;
    other.symbols[0].maxPrice = 101;
    EXPECT_THROW(JournalWriter(path, other, {}), std::runtime_error);
}

// A crash can cut the last record at any byte.
TEST_F(JournalTest, TornFinalRecordIsCutOffAtEveryLength) {
    write(3);
    const std::uint64_t full = size();
    for (std::uint64_t cut = 1; cut < sizeof(JournalRecord); ++cut) {
        std::filesystem::resize_file(path, full - cut);
        EXPECT_EQ(recovered(), 2U) << cut;
        EXPECT_EQ(size(), full - sizeof(JournalRecord));
        write(1); // the journal goes on where it left off
        EXPECT_EQ(recovered(), 3U);
        EXPECT_EQ(size(), full);
    }
}

TEST_F(JournalTest, DamagedFinalRecordIsCutOff) {
    write(3);
    damage(10);
    EXPECT_EQ(recovered(), 2U);
}

TEST_F(JournalTest, ZeroFilledTailIsCutOff) {
    write(3);
    std::filesystem::resize_file(path, size() + 1000); // extended but never written
    EXPECT_EQ(recovered(), 3U);
}

TEST_F(JournalTest, CorruptionInTheMiddleIsAnError) {
    write(5);
    damage(2 * sizeof(JournalRecord) + 10);
    EXPECT_THROW((void)recovered(), std::runtime_error);
}

TEST_F(JournalTest, MissingRecordIsAnError) {
    {
        JournalWriter w(path, kConfig, {});
        ASSERT_TRUE(w.append(records(1, 2)));
        ASSERT_TRUE(w.append(records(4, 2)));
    }
    EXPECT_THROW((void)recovered(), std::runtime_error);
}

TEST_F(JournalTest, DamagedHeaderIsAnError) {
    write(1);
    damage(size() - 9);
    EXPECT_THROW((void)recovered(), std::runtime_error);
}

TEST_F(JournalTest, OtherFilesAreRefusedAndLeftAlone) {
    std::ofstream(path) << "not a journal, do not overwrite me";
    const std::uint64_t before = size();
    EXPECT_THROW(JournalWriter(path, kConfig, {}), std::runtime_error);
    EXPECT_EQ(size(), before);
}

TEST_F(JournalTest, FailedWriteIsReported) {
    JournalWriter w(path, kConfig, {});
    ::signal(SIGXFSZ, SIG_IGN);
    rlimit old{};
    ASSERT_EQ(::getrlimit(RLIMIT_FSIZE, &old), 0);
    const rlimit small{4096, old.rlim_max};
    ASSERT_EQ(::setrlimit(RLIMIT_FSIZE, &small), 0);
    const bool ok = w.append(records(1, 1000));
    ::setrlimit(RLIMIT_FSIZE, &old);
    EXPECT_FALSE(ok);
}

} // namespace
} // namespace me
