#include "LinkedGameRecovery.hpp"

#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace RxConvert {
namespace {

class Descriptor {
public:
    explicit Descriptor(int value = -1) : value_(value) {}
    ~Descriptor() { if (value_ >= 0) static_cast<void>(::close(value_)); }
    Descriptor(const Descriptor&) = delete;
    Descriptor& operator=(const Descriptor&) = delete;
    int Get() const { return value_; }

private:
    int value_ = -1;
};

bool SafeIdentifier(std::string_view value) {
    return !value.empty() && value.size() <= 64 && std::all_of(value.begin(), value.end(), [](unsigned char character) {
        return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
            (character >= '0' && character <= '9') || character == '-' || character == '_';
    });
}

bool WriteAll(int descriptor, const std::uint8_t* bytes, std::size_t size) {
    std::size_t offset = 0;
    while (offset < size) {
        const auto count = ::write(descriptor, bytes + offset, size - offset);
        if (count < 0 && errno == EINTR) continue;
        if (count <= 0) return false;
        offset += static_cast<std::size_t>(count);
    }
    return true;
}

bool CopyAll(int input, int output, const RxIpa::StreamLimits& limits, const LinkedGameCheckpoint& checkpoint,
             std::uint64_t expectedBytes) {
    std::vector<std::uint8_t> buffer(1u << 20);
    std::uint64_t copied = 0;
    std::uint64_t nextCheckpoint = 256ull << 20;
    for (;;) {
        if (limits.cancelled && limits.cancelled->load(std::memory_order_acquire))
            throw std::runtime_error("linked-library preservation was cancelled during bounded copy");
        ssize_t count = 0;
        do {
            count = ::read(input, buffer.data(), buffer.size());
        } while (count < 0 && errno == EINTR);
        if (count < 0) return false;
        if (count == 0) {
            if (copied != expectedBytes) throw std::runtime_error("linked-library copy ended after " + std::to_string(copied) +
                " of " + std::to_string(expectedBytes) + " expected bytes");
            return true;
        }
        const auto length = static_cast<std::uint64_t>(count);
        if (copied > expectedBytes || length > expectedBytes - copied)
            throw std::runtime_error("linked-library copy exceeded its recorded source size");
        if (!WriteAll(output, buffer.data(), static_cast<std::size_t>(count))) return false;
        copied += length;
        if (checkpoint && copied >= nextCheckpoint) {
            checkpoint("linked recovery copy progress: " + std::to_string(copied) + " of " + std::to_string(expectedBytes) + " bytes");
            nextCheckpoint = copied > UINT64_MAX - (256ull << 20) ? UINT64_MAX : copied + (256ull << 20);
        }
    }
}

void Checkpoint(const LinkedGameCheckpoint& callback, std::string value) {
    if (callback) callback(value);
}

bool SameSource(const struct stat& before, const struct stat& after) {
#if defined(__APPLE__)
    const auto beforeModifyNanos = before.st_mtimespec.tv_nsec;
    const auto afterModifyNanos = after.st_mtimespec.tv_nsec;
    const auto beforeChangeNanos = before.st_ctimespec.tv_nsec;
    const auto afterChangeNanos = after.st_ctimespec.tv_nsec;
#else
    const auto beforeModifyNanos = before.st_mtim.tv_nsec;
    const auto afterModifyNanos = after.st_mtim.tv_nsec;
    const auto beforeChangeNanos = before.st_ctim.tv_nsec;
    const auto afterChangeNanos = after.st_ctim.tv_nsec;
#endif
    return before.st_dev == after.st_dev && before.st_ino == after.st_ino && before.st_size == after.st_size &&
        before.st_mtime == after.st_mtime && beforeModifyNanos == afterModifyNanos &&
        before.st_ctime == after.st_ctime && beforeChangeNanos == afterChangeNanos;
}

std::string Manifest(const std::string& identifier, const std::string& titleId, const std::string& title,
                     const std::string& executableName, const std::string& librarySha, std::uint64_t libraryBytes,
                     const std::string& baseSha, const RxIpa::GameLibrary& library) {
    std::ostringstream output;
    output << "format=1\nstate=linked-library-validated\nidentifier=" << std::quoted(identifier)
           << "\ntitleId=" << std::quoted(titleId) << "\ntitle=" << std::quoted(title)
           << "\nexecutable=" << std::quoted(executableName) << "\nlibrary=Game.dylib\nlibrarySHA256=" << librarySha
           << "\nlibraryBytes=" << libraryBytes << "\nbaseIPASHA256=" << baseSha
           << "\ninstallName=" << std::quoted(library.installName) << "\nminimumOS=" << library.minimumOS
           << "\nsdk=" << library.sdk << "\n";
    return output.str();
}

}

LinkedGameArtifact PersistLinkedGame(const std::filesystem::path& documents, const std::string& identifier,
                                     const std::filesystem::path& source, const std::filesystem::path& baseIpa,
                                     const std::string& executableName, const std::string& titleId,
                                     const std::string& title, const std::vector<std::string>& frameworks,
                                     const RxIpa::StreamLimits& limits, const LinkedGameCheckpoint& checkpoint) {
    if (!SafeIdentifier(identifier)) throw std::invalid_argument("linked-library recovery identifier is invalid");
    Descriptor input(::open(source.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    if (input.Get() < 0) throw std::runtime_error("cannot open the linked Game.dylib for recovery");
    struct stat sourceBefore{};
    if (::fstat(input.Get(), &sourceBefore) != 0 || !S_ISREG(sourceBefore.st_mode) || sourceBefore.st_size < 0)
        throw std::runtime_error("linked Game.dylib is not a regular file");
    const auto sourceBytes = static_cast<std::uint64_t>(sourceBefore.st_size);
    Checkpoint(checkpoint, "linked recovery source size=" + std::to_string(sourceBytes) + " bytes; validating source Mach-O metadata and streaming SHA-256 before creating recovery storage...");
    const auto verified = RxIpa::InspectGameLibrary(source, frameworks, limits);
    if (verified.bytes != sourceBytes) throw std::runtime_error("linked Game.dylib size changed during source inspection");
    Checkpoint(checkpoint, "linked recovery source validation complete: " + std::to_string(verified.bytes) + " bytes, SHA-256 " + verified.sha256 + "...");
    Checkpoint(checkpoint, "linked recovery hashing base IPA in bounded chunks...");
    const auto baseSha = RxIpa::FileSha256(baseIpa, limits);
    Checkpoint(checkpoint, "linked recovery base IPA hash complete: " + baseSha + "...");
    if (limits.cancelled && limits.cancelled->load(std::memory_order_acquire))
        throw std::runtime_error("linked-library recovery was cancelled before creating recovery storage");
    Checkpoint(checkpoint, "linked recovery opening Documents and creating a unique no-overwrite attempt directory...");
    Descriptor root(::open(documents.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (root.Get() < 0) throw std::runtime_error("cannot open the application Documents directory for linked-library recovery");
    if (::mkdirat(root.Get(), "RecompileX-Linked", 0700) != 0 && errno != EEXIST)
        throw std::runtime_error("cannot create the application linked-library recovery directory");
    Descriptor recovery(::openat(root.Get(), "RecompileX-Linked", O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (recovery.Get() < 0) throw std::runtime_error("linked-library recovery root is missing, replaced or not a directory");
    if (::mkdirat(recovery.Get(), identifier.c_str(), 0700) != 0)
        throw std::runtime_error("linked-library recovery identifier already exists or cannot be created");
    Descriptor directory(::openat(recovery.Get(), identifier.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
    if (directory.Get() < 0) throw std::runtime_error("cannot open the new linked-library recovery directory");
    Checkpoint(checkpoint, "linked recovery attempt directory created; opening exclusive staging file...");
    Descriptor output(::openat(directory.Get(), ".Game.dylib.part", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (output.Get() < 0) throw std::runtime_error("cannot create the linked-library recovery file");
    if (::fchmod(output.Get(), 0755) != 0) throw std::runtime_error("cannot set linked-library recovery file permissions");
    Checkpoint(checkpoint, "linked recovery copy of " + std::to_string(sourceBytes) + " bytes in bounded 1 MiB chunks...");
    if (!CopyAll(input.Get(), output.Get(), limits, checkpoint, sourceBytes)) throw std::runtime_error("copying the linked Game.dylib into recovery storage failed");
    if (::fsync(output.Get()) != 0) throw std::runtime_error("cannot synchronize the linked-library recovery file");
    struct stat sourceAfter{};
    struct stat outputStatus{};
    if (::fstat(input.Get(), &sourceAfter) != 0 || !SameSource(sourceBefore, sourceAfter) ||
        ::fstat(output.Get(), &outputStatus) != 0 || sourceAfter.st_size != outputStatus.st_size)
        throw std::runtime_error("linked Game.dylib changed while it was being preserved");
    Checkpoint(checkpoint, "linked recovery copy complete: " + std::to_string(sourceBytes) + " bytes; source identity unchanged...");
    const auto stagedPath = documents / "RecompileX-Linked" / identifier / ".Game.dylib.part";
    Checkpoint(checkpoint, "linked recovery verifying copied file SHA-256 in bounded chunks...");
    const auto copiedSha = RxIpa::FileSha256(stagedPath, limits);
    if (copiedSha != verified.sha256) throw std::runtime_error("copied linked Game.dylib does not match the inspected source SHA-256");
    Checkpoint(checkpoint, "linked recovery copied-file hash verified: " + copiedSha + "...");
    const auto manifest = Manifest(identifier, titleId, title, executableName, verified.sha256, verified.bytes, baseSha, verified);
    Checkpoint(checkpoint, "linked recovery writing and synchronizing validation manifest...");
    Descriptor manifestFile(::openat(directory.Get(), ".manifest.part", O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (manifestFile.Get() < 0) throw std::runtime_error("cannot create the linked-library recovery manifest");
    if (!WriteAll(manifestFile.Get(), reinterpret_cast<const std::uint8_t*>(manifest.data()), manifest.size()) || ::fsync(manifestFile.Get()) != 0)
        throw std::runtime_error("cannot write or synchronize the linked-library recovery manifest");
    if (::linkat(directory.Get(), ".Game.dylib.part", directory.Get(), "Game.dylib", 0) != 0 ||
        ::unlinkat(directory.Get(), ".Game.dylib.part", 0) != 0)
        throw std::runtime_error("cannot atomically publish the validated linked Game.dylib without overwriting an existing file");
    if (::linkat(directory.Get(), ".manifest.part", directory.Get(), "manifest.txt", 0) != 0 ||
        ::unlinkat(directory.Get(), ".manifest.part", 0) != 0)
        throw std::runtime_error("cannot atomically publish the linked-library recovery manifest");
    if (::fsync(directory.Get()) != 0) throw std::runtime_error("linked-library recovery was published but directory durability is uncertain");
    Checkpoint(checkpoint, "linked recovery publication complete: validated library and manifest are durable...");
    LinkedGameArtifact result;
    result.directory = documents / "RecompileX-Linked" / identifier;
    result.library = result.directory / "Game.dylib";
    result.manifest = result.directory / "manifest.txt";
    result.sha256 = verified.sha256;
    result.bytes = verified.bytes;
    return result;
}

}
