#include "runtime/journal.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <cstddef>
#include <cstring>
#include <stdexcept>
#include <system_error>
#include <utility>

#include "runtime/crc32c.h"

namespace me {
namespace {

constexpr char kFileMagic[8] = {'M', 'E', 'J', 'R', 'N', 'L', '0', '1'};

struct FileHeader {
    char magic[8];
    std::uint32_t orderCapacity;
    std::uint32_t symbolCount;
};
struct FileSymbol {
    std::uint32_t id;
    std::uint32_t reserved;
    Price minPrice;
    Price maxPrice;
};
static_assert(sizeof(FileHeader) == 16 && sizeof(FileSymbol) == 24);
constexpr std::uint32_t kMaxSymbols = 65536;

class File {
public:
    File(const std::string& path, int flags, mode_t mode = 0)
        : fd_(::open(path.c_str(), flags | O_CLOEXEC, mode)) {}
    ~File() {
        if (fd_ >= 0) ::close(fd_);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    [[nodiscard]] int get() const { return fd_; }
    int release() { return std::exchange(fd_, -1); }

private:
    int fd_;
};

[[noreturn]] void fail(const std::string& what) {
    throw std::runtime_error("journal: " + what + ": " + std::strerror(errno));
}

bool writeAll(int fd, const void* data, std::size_t size) noexcept {
    const char* p = static_cast<const char*>(data);
    while (size > 0) {
        const ssize_t n = ::write(fd, p, size);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

// Reads until `size` bytes or end of file.
std::size_t readUpTo(int fd, void* data, std::size_t size) {
    std::size_t done = 0;
    while (done < size) {
        const ssize_t n = ::read(fd, static_cast<char*>(data) + done, size - done);
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            fail("read");
        }
        done += static_cast<std::size_t>(n);
    }
    return done;
}

std::vector<std::byte> encodeHeader(const EngineConfig& config) {
    FileHeader h{};
    std::memcpy(h.magic, kFileMagic, sizeof h.magic);
    h.orderCapacity = config.orderCapacity;
    h.symbolCount = static_cast<std::uint32_t>(config.symbols.size());
    std::vector<std::byte> out(sizeof h + config.symbols.size() * sizeof(FileSymbol) + 8);
    std::memcpy(out.data(), &h, sizeof h);
    std::size_t at = sizeof h;
    for (const SymbolConfig& s : config.symbols) {
        const FileSymbol f{s.id, 0, s.minPrice, s.maxPrice};
        std::memcpy(out.data() + at, &f, sizeof f);
        at += sizeof f;
    }
    const std::uint32_t crc = crc32c(std::span(out).first(at));
    std::memcpy(out.data() + at, &crc, sizeof crc); // then 4 zero bytes, to keep alignment
    return out;
}

EngineConfig readHeader(int fd, std::uint64_t& size) {
    FileHeader h{};
    if (readUpTo(fd, &h, sizeof h) != sizeof h ||
        std::memcmp(h.magic, kFileMagic, sizeof h.magic) != 0)
        throw std::runtime_error("journal: not a journal file");
    if (h.symbolCount == 0 || h.symbolCount > kMaxSymbols)
        throw std::runtime_error("journal: damaged header");
    std::vector<FileSymbol> symbols(h.symbolCount);
    std::uint32_t tail[2] = {};
    const std::size_t bytes = symbols.size() * sizeof(FileSymbol);
    if (readUpTo(fd, symbols.data(), bytes) != bytes ||
        readUpTo(fd, tail, sizeof tail) != sizeof tail)
        throw std::runtime_error("journal: damaged header");
    EngineConfig config;
    config.orderCapacity = h.orderCapacity;
    for (const FileSymbol& s : symbols) config.symbols.push_back({s.id, s.minPrice, s.maxPrice});
    const std::vector<std::byte> expected = encodeHeader(config);
    std::uint32_t crc = 0;
    std::memcpy(&crc, expected.data() + expected.size() - 8, sizeof crc);
    if (crc != tail[0]) throw std::runtime_error("journal: damaged header");
    size = expected.size();
    return config;
}

// A crash while creating the file must not leave half a header, so it is
// written aside and renamed. The directory is synced too, or the new name
// itself could be lost.
void createDurably(const std::string& path, const EngineConfig& config) {
    const std::string temporary = path + ".tmp";
    {
        const File file(temporary, O_WRONLY | O_CREAT | O_TRUNC, 0644);
        const auto header = encodeHeader(config);
        if (file.get() < 0 || !writeAll(file.get(), header.data(), header.size()) ||
            ::fsync(file.get()) != 0)
            fail("create " + temporary);
    }
    if (::rename(temporary.c_str(), path.c_str()) != 0) fail("rename " + temporary);
    const std::size_t slash = path.rfind('/');
    const File directory(slash == std::string::npos ? "." : path.substr(0, slash + 1),
                         O_RDONLY | O_DIRECTORY);
    if (directory.get() < 0 || ::fsync(directory.get()) != 0) fail("sync directory");
}

} // namespace

JournalRecord makeRecord(const Command& command) noexcept {
    JournalRecord r{0, kRecordMagic, command};
    r.crc = crc32c(std::as_bytes(std::span(&r, 1)).subspan(sizeof r.crc));
    return r;
}

bool isIntact(const JournalRecord& r) noexcept {
    return r.magic == kRecordMagic &&
           r.crc == crc32c(std::as_bytes(std::span(&r, 1)).subspan(sizeof r.crc));
}

JournalScan scanJournal(const std::string& path, const std::function<void(const Command&)>& visit,
                        const std::function<void(const EngineConfig&)>& onConfig) {
    const File file(path, O_RDONLY);
    if (file.get() < 0) fail("open " + path);
    JournalScan scan;
    scan.config = readHeader(file.get(), scan.validBytes);
    if (onConfig) onConfig(scan.config);

    std::vector<JournalRecord> chunk(16384);
    bool damaged = false;
    for (;;) {
        const std::size_t bytes =
            readUpTo(file.get(), chunk.data(), chunk.size() * sizeof(JournalRecord));
        const std::size_t whole = bytes / sizeof(JournalRecord);
        for (std::size_t i = 0; i < whole; ++i) {
            const JournalRecord& r = chunk[i];
            if (!isIntact(r)) {
                damaged = true;
                scan.tornBytes += sizeof r;
                continue; // keep looking: is anything after this intact?
            }
            if (damaged)
                throw std::runtime_error("journal: corrupt record " +
                                         std::to_string(scan.records + 1) +
                                         " is followed by intact ones");
            if (r.command.sequence != scan.records + 1)
                throw std::runtime_error("journal: record " + std::to_string(scan.records + 1) +
                                         " has sequence " + std::to_string(r.command.sequence));
            ++scan.records;
            scan.validBytes += sizeof r;
            if (visit) visit(r.command);
        }
        scan.tornBytes += bytes % sizeof(JournalRecord);
        if (bytes < chunk.size() * sizeof(JournalRecord)) return scan;
    }
}

JournalWriter::JournalWriter(const std::string& path, const EngineConfig& config,
                             const std::function<void(const Command&)>& onRecovered) {
    struct stat info{};
    if (::stat(path.c_str(), &info) != 0) {
        if (errno != ENOENT) fail("stat " + path);
        createDurably(path, config);
    }
    const JournalScan scan = scanJournal(path, onRecovered, [&](const EngineConfig& stored) {
        if (stored.symbols != config.symbols || stored.orderCapacity != config.orderCapacity)
            throw std::runtime_error("journal: " + path + " was written with another config");
    });
    File file(path, O_WRONLY);
    if (file.get() < 0) fail("open " + path);
    if (scan.tornBytes > 0 && (::ftruncate(file.get(), static_cast<off_t>(scan.validBytes)) != 0 ||
                               ::fsync(file.get()) != 0))
        fail("truncate torn tail");
    if (::lseek(file.get(), 0, SEEK_END) < 0) fail("seek");
    lastSequence_ = scan.records;
    truncatedBytes_ = scan.tornBytes;
    fd_ = file.release();
}

JournalWriter::~JournalWriter() {
    if (fd_ >= 0) ::close(fd_);
}

bool JournalWriter::append(std::span<const JournalRecord> records) noexcept {
    if (records.empty()) return true;
    if (!writeAll(fd_, records.data(), records.size_bytes())) return false;
    lastSequence_ = records.back().command.sequence;
    return true;
}

bool JournalWriter::sync() noexcept { return ::fdatasync(fd_) == 0; }

} // namespace me
