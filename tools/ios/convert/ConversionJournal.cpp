#include "ConversionJournal.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <limits>
#include <mutex>
#include <stdexcept>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace RxConvert {
namespace {

constexpr std::size_t ProgressLimit = 262144;
constexpr std::size_t StageLimit = 65536;
constexpr std::size_t CheckpointLimit = 16384;
constexpr std::size_t IdentityLimit = 16384;
constexpr std::size_t TerminalLimit = 16384;
constexpr std::size_t RecordLimit = 8192;

class Descriptor {
public:
    explicit Descriptor(int value = -1) : value_(value) {}
    ~Descriptor() { if (value_ >= 0) static_cast<void>(::close(value_)); }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    Descriptor(Descriptor&& other) noexcept : value_(other.value_) { other.value_ = -1; }
    Descriptor& operator=(Descriptor&& other) noexcept {
        if (this != &other) {
            if (value_ >= 0) static_cast<void>(::close(value_));
            value_ = other.value_;
            other.value_ = -1;
        }
        return *this;
    }
    int Get() const { return value_; }
    int Release() { const int value = value_; value_ = -1; return value; }

private:
    int value_ = -1;
};

std::atomic_uint64_t temporarySequence{0};

bool SafeToken(std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](unsigned char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') || character == '-' || character == '_';
    });
}

bool WriteAll(int descriptor, std::string_view bytes) {
    std::size_t offset = 0;
    while (offset < bytes.size()) {
        const auto count = ::write(descriptor, bytes.data() + offset, bytes.size() - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool Sync(int descriptor) {
    int result = 0;
    do {
        result = ::fsync(descriptor);
    } while (result != 0 && errno == EINTR);
    return result == 0;
}

bool ReadAll(int descriptor, std::string& output, std::size_t size) {
    output.resize(size);
    std::size_t offset = 0;
    while (offset < size) {
        const auto count = ::read(descriptor, output.data() + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

std::optional<std::string> ReadAt(int directory, const char* name, std::size_t maximum) {
    Descriptor descriptor(::openat(directory, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (descriptor.Get() < 0) return std::nullopt;
    struct stat status{};
    if (::fstat(descriptor.Get(), &status) != 0 || !S_ISREG(status.st_mode) || status.st_size < 0 ||
        static_cast<std::uint64_t>(status.st_size) > maximum) return std::nullopt;
    std::string output;
    if (!ReadAll(descriptor.Get(), output, static_cast<std::size_t>(status.st_size))) return std::nullopt;
    return output;
}

enum class AtomicPublication {
    NotPublished,
    PublishedDurabilityUncertain,
    Durable,
};

AtomicPublication AtomicReplaceDetailed(int directory, const char* name, std::string_view bytes, std::size_t maximum) {
    if (bytes.size() > maximum) return AtomicPublication::NotPublished;
    std::string temporary;
    Descriptor descriptor;
    for (unsigned attempt = 0; attempt < 16; ++attempt) {
        const auto sequence = temporarySequence.fetch_add(1, std::memory_order_relaxed);
        temporary = std::string(name) + ".tmp-" + std::to_string(static_cast<unsigned long long>(::getpid())) + "-" +
            std::to_string(sequence);
        descriptor = Descriptor(::openat(directory, temporary.c_str(),
            O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (descriptor.Get() >= 0) break;
        if (errno != EEXIST) return AtomicPublication::NotPublished;
    }
    if (descriptor.Get() < 0) return AtomicPublication::NotPublished;
    const bool written = WriteAll(descriptor.Get(), bytes);
    const bool synced = written && Sync(descriptor.Get());
    if (!synced || ::renameat(directory, temporary.c_str(), directory, name) != 0) {
        static_cast<void>(::unlinkat(directory, temporary.c_str(), 0));
        return AtomicPublication::NotPublished;
    }
    return Sync(directory) ? AtomicPublication::Durable : AtomicPublication::PublishedDurabilityUncertain;
}

bool AtomicReplace(int directory, const char* name, std::string_view bytes, std::size_t maximum) {
    return AtomicReplaceDetailed(directory, name, bytes, maximum) == AtomicPublication::Durable;
}

std::string BoundedRecord(std::string_view value) {
    if (value.size() <= RecordLimit) return std::string(value);
    std::string result(value.substr(0, RecordLimit - 24));
    result += " [record truncated]\n";
    return result;
}

bool AppendBounded(int directory, const char* name, std::string_view value, std::size_t maximum) {
    if (maximum < RecordLimit + 1) return false;
    std::string record = BoundedRecord(value);
    if (record.empty() || record.back() != '\n') record.push_back('\n');
    if (record.size() >= maximum) return false;
    auto previous = ReadAt(directory, name, maximum);
    if (!previous && errno != ENOENT) {
        struct stat status{};
        if (::fstatat(directory, name, &status, AT_SYMLINK_NOFOLLOW) == 0) return false;
        if (errno != ENOENT) return false;
    }
    std::string current = previous.value_or(std::string());
    if (current.size() + record.size() <= maximum) {
        Descriptor descriptor(::openat(directory, name, O_WRONLY | O_APPEND | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600));
        if (descriptor.Get() < 0) return false;
        struct stat status{};
        if (::fstat(descriptor.Get(), &status) != 0 || !S_ISREG(status.st_mode)) return false;
        return WriteAll(descriptor.Get(), record) && Sync(descriptor.Get());
    }
    const auto retain = maximum - record.size();
    std::size_t begin = current.size() > retain ? current.size() - retain : 0;
    if (begin != 0) {
        const auto newline = current.find('\n', begin);
        begin = newline == std::string::npos ? current.size() : newline + 1;
    }
    std::string rotated = current.substr(begin);
    if (rotated.size() + record.size() > maximum) return false;
    rotated += record;
    return AtomicReplace(directory, name, rotated, maximum);
}

std::uint64_t ModificationTime(const struct stat& status) {
#if defined(__APPLE__)
    const auto seconds = static_cast<std::uint64_t>(status.st_mtimespec.tv_sec);
    const auto nanoseconds = static_cast<std::uint64_t>(status.st_mtimespec.tv_nsec);
#else
    const auto seconds = static_cast<std::uint64_t>(status.st_mtim.tv_sec);
    const auto nanoseconds = static_cast<std::uint64_t>(status.st_mtim.tv_nsec);
#endif
    if (seconds > UINT64_MAX / 1000000000ull) return UINT64_MAX;
    return seconds * 1000000000ull + nanoseconds;
}

std::string TerminalName(ConversionTerminalState state) {
    switch (state) {
    case ConversionTerminalState::Completed: return "completed";
    case ConversionTerminalState::Failed: return "failed";
    case ConversionTerminalState::Cancelled: return "cancelled";
    }
    return "failed";
}

}

ConversionJournal::ConversionJournal(int directory, std::string directoryName)
    : directory_(directory), directoryName_(std::move(directoryName)) {}

ConversionJournal::~ConversionJournal() {
    if (directory_ >= 0) static_cast<void>(::close(directory_));
}

std::unique_ptr<ConversionJournal> ConversionJournal::Create(const std::filesystem::path& documents, std::string_view id,
                                                              std::string_view identity) {
    if (!SafeToken(id)) throw std::invalid_argument("conversion journal identifier is invalid");
    const std::string directoryName = "RecompileX-Game-" + std::string(id) + "-conversion";
    Descriptor root(::open(documents.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (root.Get() < 0) throw std::runtime_error("cannot open the application Documents directory for conversion diagnostics");
    if (::mkdirat(root.Get(), directoryName.c_str(), 0700) != 0)
        throw std::runtime_error("cannot create the private conversion diagnostic directory");
    Descriptor directory(::openat(root.Get(), directoryName.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (directory.Get() < 0) {
        static_cast<void>(::unlinkat(root.Get(), directoryName.c_str(), AT_REMOVEDIR));
        throw std::runtime_error("cannot open the private conversion diagnostic directory");
    }
    auto journal = std::unique_ptr<ConversionJournal>(new ConversionJournal(directory.Release(), directoryName));
    const auto discard = [&] {
        for (const char* file : {"identity", "stages", "checkpoint", "resources", "progress", "terminal"})
            static_cast<void>(::unlinkat(journal->directory_, file, 0));
        static_cast<void>(::close(journal->directory_));
        journal->directory_ = -1;
        static_cast<void>(::unlinkat(root.Get(), directoryName.c_str(), AT_REMOVEDIR));
    };
    std::string initial = "conversion diagnostic format=2\n";
    initial += BoundedRecord(identity);
    if (!AtomicReplace(journal->directory_, "identity", initial, IdentityLimit)) {
        discard();
        throw std::runtime_error("cannot durably publish conversion identity metadata");
    }
    if (!journal->Checkpoint("stage=initial conversion checkpoint", {})) {
        discard();
        throw std::runtime_error("cannot durably publish the initial conversion checkpoint");
    }
    if (!journal->Stage("stage=conversion started", {})) {
        discard();
        throw std::runtime_error("cannot persist the initial conversion stage");
    }
    return journal;
}

bool ConversionJournal::Stage(std::string_view detail, std::string_view resources) {
    std::lock_guard lock(mutex_);
    const auto record = BoundedRecord(detail);
    const bool stageWritten = AppendBounded(directory_, "stages", record, StageLimit);
    const bool checkpointWritten = AtomicReplace(directory_, "checkpoint", record, CheckpointLimit);
    const bool resourcesWritten = resources.empty() || AtomicReplace(directory_, "resources", BoundedRecord(resources), CheckpointLimit);
    return stageWritten && checkpointWritten && resourcesWritten;
}

bool ConversionJournal::Checkpoint(std::string_view detail, std::string_view resources) {
    std::lock_guard lock(mutex_);
    const bool checkpointWritten = AtomicReplace(directory_, "checkpoint", BoundedRecord(detail), CheckpointLimit);
    const bool resourcesWritten = resources.empty() || AtomicReplace(directory_, "resources", BoundedRecord(resources), CheckpointLimit);
    return checkpointWritten && resourcesWritten;
}

bool ConversionJournal::Progress(std::string_view detail) {
    std::lock_guard lock(mutex_);
    return AppendBounded(directory_, "progress", detail, ProgressLimit);
}

bool ConversionJournal::Finish(ConversionTerminalState state, std::string_view detail, std::string_view resources) {
    return FinishDetailed(state, detail, resources).Complete();
}

ConversionJournalFinish ConversionJournal::FinishDetailed(ConversionTerminalState state, std::string_view detail,
                                                            std::string_view resources) {
    std::lock_guard lock(mutex_);
    const std::string terminal = "state=" + TerminalName(state) + "\ndetail=" + BoundedRecord(detail);
    ConversionJournalFinish result;
    result.resourcesPublished = resources.empty() || AtomicReplace(directory_, "resources", BoundedRecord(resources), CheckpointLimit);
    const auto terminalPublication = AtomicReplaceDetailed(directory_, "terminal", terminal, TerminalLimit);
    result.terminalPublished = terminalPublication != AtomicPublication::NotPublished;
    result.terminalDurable = terminalPublication == AtomicPublication::Durable;
    const std::string stage = "terminal " + TerminalName(state) + ": " + BoundedRecord(detail);
    result.stageRecorded = AppendBounded(directory_, "stages", stage, StageLimit);
    return result;
}

std::string ConversionJournal::DirectoryName() const {
    return directoryName_;
}

std::optional<RecoveredConversionJournal> ConversionJournal::RecoverLatest(const std::filesystem::path& documents) {
    Descriptor root(::open(documents.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (root.Get() < 0) return std::nullopt;
    Descriptor enumeration(::dup(root.Get()));
    if (enumeration.Get() < 0) return std::nullopt;
    DIR* raw = ::fdopendir(enumeration.Release());
    if (!raw) return std::nullopt;
    struct DirectoryCloser {
        void operator()(DIR* directory) const { if (directory) static_cast<void>(::closedir(directory)); }
    };
    std::unique_ptr<DIR, DirectoryCloser> directories(raw);
    std::optional<RecoveredConversionJournal> latest;
    std::uint64_t latestTime = 0;
    while (const auto* entry = ::readdir(directories.get())) {
        const std::string name(entry->d_name);
        constexpr std::string_view prefix = "RecompileX-Game-";
        constexpr std::string_view suffix = "-conversion";
        if (!name.starts_with(prefix) || !name.ends_with(suffix)) continue;
        struct stat directoryStatus{};
        if (::fstatat(root.Get(), name.c_str(), &directoryStatus, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(directoryStatus.st_mode)) continue;
        Descriptor directory(::openat(root.Get(), name.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (directory.Get() < 0) continue;
        const auto identity = ReadAt(directory.Get(), "identity", IdentityLimit);
        if (!identity) continue;
        const auto time = ModificationTime(directoryStatus);
        RecoveredConversionJournal recovered;
        recovered.directoryName = name;
        recovered.state = "interrupted";
        recovered.report = *identity;
        if (const auto stages = ReadAt(directory.Get(), "stages", StageLimit)) recovered.report += "\nStage transitions:\n" + *stages;
        if (const auto checkpoint = ReadAt(directory.Get(), "checkpoint", CheckpointLimit)) recovered.report += "\nLatest checkpoint:\n" + *checkpoint;
        if (const auto resources = ReadAt(directory.Get(), "resources", CheckpointLimit)) recovered.report += "\nLatest resource measurements:\n" + *resources;
        if (const auto progress = ReadAt(directory.Get(), "progress", ProgressLimit)) recovered.report += "\nRecent progress:\n" + *progress;
        if (const auto terminal = ReadAt(directory.Get(), "terminal", TerminalLimit)) {
            recovered.report += "\nTerminal state:\n" + *terminal;
            const auto marker = terminal->find("state=");
            if (marker != std::string::npos) {
                const auto end = terminal->find('\n', marker);
                const auto state = terminal->substr(marker + 6, end == std::string::npos ? std::string::npos : end - marker - 6);
                if (state == "completed" || state == "failed" || state == "cancelled") recovered.state = state;
                else recovered.report += "\nTerminal marker is malformed; conversion classified as interrupted.\n";
            } else {
                recovered.report += "\nTerminal marker is malformed; conversion classified as interrupted.\n";
            }
        }
        if (!latest || time >= latestTime) {
            latest = std::move(recovered);
            latestTime = time;
        }
    }
    return latest;
}

}
