// Append-only log of the engine's inputs. Replaying it rebuilds everything.
//
// File: header, then fixed-size records. The header holds the engine config,
// because the same commands give different output under another config.
#pragma once

#include <cstdint>
#include <functional>
#include <span>
#include <string>
#include <vector>

#include "core/config.h"
#include "core/types.h"

namespace me {

struct JournalRecord {
    std::uint32_t crc; // CRC-32C of every byte after this field
    std::uint32_t magic;
    Command command; // holds the sequence number and client id
};
static_assert(sizeof(JournalRecord) == 56);
inline constexpr std::uint32_t kRecordMagic = 0x3152454AU; // "JER1"

JournalRecord makeRecord(const Command& command) noexcept;
bool isIntact(const JournalRecord& record) noexcept;

struct JournalScan {
    EngineConfig config;
    std::uint64_t records = 0;    // intact records, sequences 1..records
    std::uint64_t validBytes = 0; // header plus intact records
    std::uint64_t tornBytes = 0;  // unusable bytes after them
};

// Reads the whole file, passing each command on in order. A damaged tail is
// reported in tornBytes. Throws std::runtime_error if the header is bad, a
// sequence number is wrong, or an intact record follows a damaged one: that is
// corruption in the middle, and dropping the rest would lose commands.
JournalScan scanJournal(const std::string& path, const std::function<void(const Command&)>& visit,
                        const std::function<void(const EngineConfig&)>& onConfig = {});

class JournalWriter {
public:
    // Creates the file durably if it is missing. Otherwise scans it, checks
    // that the config matches, cuts off a torn tail and continues after it.
    // Throws std::runtime_error if any of that fails.
    JournalWriter(const std::string& path, const EngineConfig& config,
                  const std::function<void(const Command&)>& onRecovered);
    ~JournalWriter();
    JournalWriter(const JournalWriter&) = delete;
    JournalWriter& operator=(const JournalWriter&) = delete;

    // Both return false on failure. The journal must not be used after that:
    // after a failed fsync the kernel may have dropped the dirty pages, so
    // retrying could report success for data that is gone.
    [[nodiscard]] bool append(std::span<const JournalRecord> records) noexcept;
    [[nodiscard]] bool sync() noexcept;

    [[nodiscard]] std::uint64_t lastSequence() const noexcept { return lastSequence_; }
    [[nodiscard]] std::uint64_t truncatedBytes() const noexcept { return truncatedBytes_; }

private:
    int fd_ = -1;
    std::uint64_t lastSequence_ = 0;
    std::uint64_t truncatedBytes_ = 0;
};

} // namespace me
