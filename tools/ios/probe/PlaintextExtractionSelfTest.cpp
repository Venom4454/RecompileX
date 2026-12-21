#include "PlaintextExtractionSelfTest.hpp"
#include "GamePackage.hpp"
#include "SandboxPath.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <dirent.h>
#include <fstream>
#include <fcntl.h>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <vector>

namespace RxPkg {

namespace {

constexpr const char* ExpectedManifestSHA256 = "3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b";
constexpr const char* ExpectedTitleId = "PPSA00000";
constexpr std::uint32_t ExpectedEntryCount = 6;
constexpr std::uint32_t ExpectedFileCount = 4;
constexpr std::uint32_t MaxSelfTestChunkBytes = 4u << 20;

class SelfTestDescriptor {
public:
    explicit SelfTestDescriptor(int descriptor = -1) : descriptor_(descriptor) {}
    ~SelfTestDescriptor() { if (descriptor_ >= 0) static_cast<void>(::close(descriptor_)); }
    SelfTestDescriptor(const SelfTestDescriptor&) = delete;
    SelfTestDescriptor& operator=(const SelfTestDescriptor&) = delete;
    int Get() const { return descriptor_; }
private:
    int descriptor_;
};

struct SelfTestManifest {
    std::string sourceSHA256;
    std::map<std::string, std::string> files;
};

struct PrivateDirectory {
    std::filesystem::path path;
    std::string name;
    int parentDescriptor = -1;
    int descriptor = -1;
    dev_t parentDevice = 0;
    ino_t parentInode = 0;
    dev_t device = 0;
    ino_t inode = 0;
    bool created = false;

    PrivateDirectory() = default;
    PrivateDirectory(const PrivateDirectory&) = delete;
    PrivateDirectory& operator=(const PrivateDirectory&) = delete;
    PrivateDirectory(PrivateDirectory&& other) noexcept
        : path(std::move(other.path)), name(std::move(other.name)), parentDescriptor(other.parentDescriptor),
          descriptor(other.descriptor), parentDevice(other.parentDevice), parentInode(other.parentInode),
          device(other.device), inode(other.inode), created(other.created) {
        other.parentDescriptor = -1;
        other.descriptor = -1;
        other.created = false;
    }
    PrivateDirectory& operator=(PrivateDirectory&& other) noexcept {
        if (this != &other) {
            if (descriptor >= 0) static_cast<void>(::close(descriptor));
            if (parentDescriptor >= 0) static_cast<void>(::close(parentDescriptor));
            path = std::move(other.path);
            name = std::move(other.name);
            parentDescriptor = other.parentDescriptor;
            descriptor = other.descriptor;
            parentDevice = other.parentDevice;
            parentInode = other.parentInode;
            device = other.device;
            inode = other.inode;
            created = other.created;
            other.parentDescriptor = -1;
            other.descriptor = -1;
            other.created = false;
        }
        return *this;
    }
    ~PrivateDirectory() {
        if (descriptor >= 0) static_cast<void>(::close(descriptor));
        if (parentDescriptor >= 0) static_cast<void>(::close(parentDescriptor));
    }
};

std::atomic<std::uint64_t> privateDirectorySequence{0};

bool IsSHA256(const std::string& value) {
    if (value.size() != 64) return false;
    for (char character : value)
        if (!((character >= '0' && character <= '9') || (character >= 'a' && character <= 'f'))) return false;
    return true;
}

std::string HashText(const std::string& value) {
    RxIpa::Sha256 hash;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(value.data());
    hash.Update(std::span<const std::uint8_t>(bytes, value.size()));
    return hash.HexDigest();
}

std::string ReadManifest(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error || !std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status))
        throw std::runtime_error("embedded self-test manifest is missing or is not a regular file");
    const auto size = std::filesystem::file_size(path, error);
    if (error || size > 4096) throw std::runtime_error("embedded self-test manifest exceeds its size bound");
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot read embedded self-test manifest");
    std::string value((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    if (input.bad() || value.size() != size) throw std::runtime_error("cannot finish reading embedded self-test manifest");
    return value;
}

SelfTestManifest ParseManifest(const std::string& value) {
    std::istringstream input(value);
    std::string line;
    if (!std::getline(input, line) || line != "recompilex-plaintext-cnt-self-test-v1")
        throw std::runtime_error("embedded self-test manifest has an unsupported format");
    SelfTestManifest manifest;
    if (!std::getline(input, line) || line.rfind("source ", 0) != 0)
        throw std::runtime_error("embedded self-test manifest is missing its source digest");
    manifest.sourceSHA256 = line.substr(7);
    if (!IsSHA256(manifest.sourceSHA256)) throw std::runtime_error("embedded self-test source digest is malformed");
    while (std::getline(input, line)) {
        if (line.rfind("entry ", 0) != 0) throw std::runtime_error("embedded self-test file digest record is malformed");
        const std::size_t separator = line.find("  ", 6);
        if (separator == std::string::npos) throw std::runtime_error("embedded self-test file digest record has no path");
        const std::string digest = line.substr(6, separator - 6);
        const std::string path = line.substr(separator + 2);
        if (!IsSHA256(digest) || path.empty() || !manifest.files.emplace(path, digest).second)
            throw std::runtime_error("embedded self-test file digest record is invalid or duplicated");
    }
    const std::set<std::string> expectedPaths = {
        "eboot.bin", "fixture/chunked.bin", "fixture/readme.txt", "sce_sys/param.json"
    };
    std::set<std::string> actualPaths;
    for (const auto& [path, digest] : manifest.files) {
        static_cast<void>(digest);
        actualPaths.insert(path);
    }
    if (actualPaths != expectedPaths) throw std::runtime_error("embedded self-test manifest file list is incompatible");
    return manifest;
}

std::string HashRetainedSource(PackageSource& source, const std::atomic_bool* cancelled) {
    RxIpa::Sha256 hash;
    std::array<std::uint8_t, 64u << 10> buffer{};
    std::uint64_t offset = 0;
    while (offset < source.Size()) {
        if (cancelled && cancelled->load(std::memory_order_acquire)) throw std::runtime_error("self-test cancelled during source integrity verification");
        const auto amount = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), source.Size() - offset));
        source.ReadAt(offset, buffer.data(), amount, cancelled);
        hash.Update(std::span<const std::uint8_t>(buffer.data(), amount));
        offset += amount;
    }
    source.VerifyUnchanged();
    return hash.HexDigest();
}

PrivateDirectory CreatePrivateDirectory(int parentDescriptor, const std::filesystem::path& parentIdentityPath) {
    if (parentDescriptor < 0 || parentIdentityPath.empty() || !parentIdentityPath.is_absolute())
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "validate application-provided temporary root", "<trusted root>", EINVAL, false));
    PrivateDirectory directory;
    directory.parentDescriptor = ::dup(parentDescriptor);
    if (directory.parentDescriptor < 0)
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "retain temporary root descriptor", "<trusted root>", errno, false));
    if (::fcntl(directory.parentDescriptor, F_SETFD, FD_CLOEXEC) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "mark temporary root descriptor close-on-exec", "<trusted root>", error, false));
    }
    struct stat parentStatus {};
    if (::fstat(directory.parentDescriptor, &parentStatus) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "inspect retained temporary root", "<trusted root>", error, false));
    }
    if (!S_ISDIR(parentStatus.st_mode))
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "temporary root descriptor is not a directory", "<trusted root>", ENOTDIR, false));
    SelfTestDescriptor named(::open(parentIdentityPath.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
    if (named.Get() < 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "open OS-provided temporary root directly", "<trusted root>", error, false));
    }
    struct stat namedStatus {};
    if (::fstat(named.Get(), &namedStatus) != 0) {
        const int error = errno;
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "inspect reopened temporary root", "<trusted root>", error, false));
    }
    if (namedStatus.st_dev != parentStatus.st_dev || namedStatus.st_ino != parentStatus.st_ino)
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test temporary anchor establishment", "temporary root identity does not match its OS-provided path",
            "<trusted root>", ESTALE, false));
    directory.parentDevice = parentStatus.st_dev;
    directory.parentInode = parentStatus.st_ino;
    for (unsigned attempt = 0; attempt < 1024; ++attempt) {
        directory.name = "RecompileX-Plaintext-CNT-SelfTest-" + std::to_string(static_cast<unsigned long long>(::getpid())) +
            "-" + std::to_string(privateDirectorySequence.fetch_add(1, std::memory_order_relaxed));
        if (::mkdirat(directory.parentDescriptor, directory.name.c_str(), 0700) == 0) break;
        if (errno != EEXIST) {
            const int error = errno;
            throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
                "self-test scratch creation", "create private scratch directory relative to temporary root", directory.name, error, true));
        }
        directory.name.clear();
    }
    if (directory.name.empty()) throw std::runtime_error("self-test cannot allocate a unique private temporary directory");
    directory.descriptor = ::openat(directory.parentDescriptor, directory.name.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (directory.descriptor < 0) {
        const int error = errno;
        static_cast<void>(::unlinkat(directory.parentDescriptor, directory.name.c_str(), AT_REMOVEDIR));
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test scratch identity", "open private scratch directory without following symlinks", directory.name, error, true));
    }
    struct stat status {};
    struct stat namedDirectory {};
    if (::fstat(directory.descriptor, &status) != 0) {
        const int error = errno;
        static_cast<void>(::close(directory.descriptor));
        directory.descriptor = -1;
        static_cast<void>(::unlinkat(directory.parentDescriptor, directory.name.c_str(), AT_REMOVEDIR));
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test scratch identity", "inspect private scratch directory", directory.name, error, true));
    }
    if (::fstatat(directory.parentDescriptor, directory.name.c_str(), &namedDirectory, AT_SYMLINK_NOFOLLOW) != 0) {
        const int error = errno;
        if (directory.descriptor >= 0) static_cast<void>(::close(directory.descriptor));
        directory.descriptor = -1;
        static_cast<void>(::unlinkat(directory.parentDescriptor, directory.name.c_str(), AT_REMOVEDIR));
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test scratch identity", "revalidate private scratch directory entry", directory.name, error, true));
    }
    if (!S_ISDIR(status.st_mode) || !S_ISDIR(namedDirectory.st_mode) || status.st_dev != namedDirectory.st_dev ||
        status.st_ino != namedDirectory.st_ino) {
        if (directory.descriptor >= 0) static_cast<void>(::close(directory.descriptor));
        directory.descriptor = -1;
        static_cast<void>(::unlinkat(directory.parentDescriptor, directory.name.c_str(), AT_REMOVEDIR));
        throw std::runtime_error(Internal::FormatApplicationAnchorDiagnostic(
            "self-test scratch identity", "private scratch directory identity changed", directory.name, ESTALE, true));
    }
    directory.path = parentIdentityPath / directory.name;
    directory.device = status.st_dev;
    directory.inode = status.st_ino;
    directory.created = true;
    return directory;
}

bool RemovePrivateContents(int descriptor) noexcept {
    DIR* raw = ::fdopendir(::dup(descriptor));
    if (!raw) return false;
    bool success = true;
    for (;;) {
        errno = 0;
        dirent* item = ::readdir(raw);
        if (!item) {
            if (errno != 0) success = false;
            break;
        }
        if (std::strcmp(item->d_name, ".") == 0 || std::strcmp(item->d_name, "..") == 0) continue;
        struct stat named {};
        if (::fstatat(descriptor, item->d_name, &named, AT_SYMLINK_NOFOLLOW) != 0) {
            success = false;
            continue;
        }
        if (S_ISDIR(named.st_mode)) {
            SelfTestDescriptor child(::openat(descriptor, item->d_name, O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            struct stat opened {};
            if (child.Get() < 0 || ::fstat(child.Get(), &opened) != 0 || opened.st_dev != named.st_dev || opened.st_ino != named.st_ino ||
                !RemovePrivateContents(child.Get())) {
                success = false;
                continue;
            }
            struct stat current {};
            if (::fstatat(descriptor, item->d_name, &current, AT_SYMLINK_NOFOLLOW) != 0 || current.st_dev != named.st_dev ||
                current.st_ino != named.st_ino || ::unlinkat(descriptor, item->d_name, AT_REMOVEDIR) != 0) success = false;
        } else if (::unlinkat(descriptor, item->d_name, 0) != 0) {
            success = false;
        }
    }
    if (::closedir(raw) != 0) success = false;
    return success;
}

bool RemovePrivateDirectory(const PrivateDirectory& directory) noexcept {
    if (!directory.created) return true;
    struct stat parentStatus {};
    struct stat opened {};
    struct stat named {};
    if (directory.parentDescriptor < 0 || directory.descriptor < 0 ||
        ::fstat(directory.parentDescriptor, &parentStatus) != 0 || parentStatus.st_dev != directory.parentDevice ||
        parentStatus.st_ino != directory.parentInode || ::fstat(directory.descriptor, &opened) != 0 ||
        opened.st_dev != directory.device || opened.st_ino != directory.inode ||
        ::fstatat(directory.parentDescriptor, directory.name.c_str(), &named, AT_SYMLINK_NOFOLLOW) != 0 ||
        !S_ISDIR(named.st_mode) || named.st_dev != directory.device || named.st_ino != directory.inode)
        return false;
    if (!RemovePrivateContents(directory.descriptor)) return false;
    struct stat current {};
    return ::fstatat(directory.parentDescriptor, directory.name.c_str(), &current, AT_SYMLINK_NOFOLLOW) == 0 &&
        S_ISDIR(current.st_mode) && current.st_dev == directory.device && current.st_ino == directory.inode &&
        ::unlinkat(directory.parentDescriptor, directory.name.c_str(), AT_REMOVEDIR) == 0;
}

}

PlaintextSelfTestResult RunPlaintextExtractionSelfTestAt(const std::filesystem::path& fixture,
                                                          const std::filesystem::path& manifestPath,
                                                          int trustedTemporaryParentDescriptor,
                                                          const std::filesystem::path& trustedTemporaryParentIdentityPath,
                                                          const PlaintextSelfTestLimits& limits) {
    PlaintextSelfTestResult result;
    PrivateDirectory temporary;
    std::string failure;
    try {
        if (limits.chunkBytes == 0 || limits.chunkBytes > MaxSelfTestChunkBytes)
            throw std::runtime_error("self-test extraction chunk size must be between 1 byte and 4 MiB");
        const std::string manifestBytes = ReadManifest(manifestPath);
        result.actualManifestSHA256 = HashText(manifestBytes);
        result.manifestIntegrity = result.actualManifestSHA256 == ExpectedManifestSHA256;
        if (!result.manifestIntegrity) throw std::runtime_error("embedded self-test manifest SHA-256 mismatch");
        const SelfTestManifest expected = ParseManifest(manifestBytes);
        result.expectedSourceSHA256 = expected.sourceSHA256;
        PackageSource source(fixture);
        result.actualSourceSHA256 = HashRetainedSource(source, limits.cancelled);
        result.sourceIntegrity = result.actualSourceSHA256 == expected.sourceSHA256;
        if (!result.sourceIntegrity) throw std::runtime_error("embedded self-test source fixture SHA-256 mismatch");
        const Inspection inspection = InspectPackage(source, {.cancelled = limits.cancelled});
        result.declaredEntryCount = inspection.declaredEntryCount;
        result.parsedEntryCount = inspection.parsedEntryCount;
        result.parsedProtectedEntryCount = inspection.parsedProtectedEntryCount;
        result.entryTableValidated = inspection.entryTableValidated;
        result.titleId = inspection.titleId;
        if (inspection.format != PackageFormat::Ps5MetadataContainer || inspection.state != AccessState::Accessible ||
            inspection.metadata != AccessState::Accessible || inspection.payload != AccessState::NotPresent ||
            inspection.declaredEntryCount != ExpectedEntryCount || inspection.parsedEntryCount != ExpectedEntryCount ||
            inspection.parsedProtectedEntryCount != 0 || !inspection.entryTableValidated || inspection.titleId != ExpectedTitleId)
            throw std::runtime_error("embedded self-test CNT inspection assertions failed: " + inspection.diagnostic);
        temporary = CreatePrivateDirectory(trustedTemporaryParentDescriptor, trustedTemporaryParentIdentityPath);
        const auto output = temporary.path / "extracted";
        ExtractLimits extractLimits;
        extractLimits.chunkBytes = limits.chunkBytes;
        extractLimits.cancelled = limits.cancelled;
        extractLimits.progress = limits.progress;
        const Extraction extraction = ExtractPlaintextMetadataAt(source, temporary.descriptor, temporary.path, "extracted", extractLimits);
        result.extractedFileCount = extraction.files;
        result.directoryStructureValid = extraction.directoryStructureValid;
        result.gameInputEligible = extraction.gameInputEligible;
        result.fullConversionReady = extraction.fullConversionReady;
        const GameDirectoryValidation directory = ValidateGameDirectory(output, ExpectedTitleId);
        result.preliminaryExecutableCandidate = directory.executable == ExecutableCompatibility::Candidate;
        if (extraction.files != ExpectedFileCount || !extraction.directoryStructureValid || !result.preliminaryExecutableCandidate ||
            !extraction.gameInputEligible || extraction.fullConversionReady || directory.fullConversionReady)
            throw std::runtime_error("self-test extracted directory validation assertions failed: " + directory.diagnostic);
        for (const auto& [path, digest] : expected.files) {
            const auto member = output / std::filesystem::path(path);
            std::error_code error;
            const auto status = std::filesystem::symlink_status(member, error);
            if (error || !std::filesystem::is_regular_file(status) || std::filesystem::is_symlink(status))
                throw std::runtime_error("self-test extracted member is missing or unsafe: " + path);
            RxIpa::StreamLimits hashLimits;
            hashLimits.cancelled = limits.cancelled;
            const std::string actual = RxIpa::FileSha256(member, hashLimits);
            result.files.push_back({path, digest, actual, actual == digest});
            if (actual != digest) throw std::runtime_error("self-test extracted member SHA-256 mismatch: " + path);
        }
        result.sourceIntegrity = result.sourceIntegrity && HashRetainedSource(source, limits.cancelled) == expected.sourceSHA256;
        if (!result.sourceIntegrity) throw std::runtime_error("self-test source changed during extraction");
        if (result.files.size() != ExpectedFileCount) throw std::runtime_error("self-test did not verify all expected extracted files");
    } catch (const std::exception& error) {
        failure = error.what();
        result.cancelled = limits.cancelled && limits.cancelled->load(std::memory_order_acquire);
    }
    result.cleanupSucceeded = RemovePrivateDirectory(temporary);
    result.passed = failure.empty() && result.manifestIntegrity && result.sourceIntegrity && result.entryTableValidated &&
        result.declaredEntryCount == ExpectedEntryCount && result.parsedEntryCount == ExpectedEntryCount &&
        result.parsedProtectedEntryCount == 0 && result.extractedFileCount == ExpectedFileCount &&
        result.directoryStructureValid && result.preliminaryExecutableCandidate && result.gameInputEligible &&
        !result.fullConversionReady && result.files.size() == ExpectedFileCount && result.cleanupSucceeded;
    if (result.passed) result.diagnostic = "all embedded plaintext extraction self-test assertions passed";
    else if (!result.cleanupSucceeded) result.diagnostic = failure.empty() ? "self-test temporary output cleanup failed" : failure + "; self-test temporary output cleanup failed";
    else result.diagnostic = failure.empty() ? "one or more embedded plaintext extraction self-test assertions failed" : failure;
    return result;
}

PlaintextSelfTestResult RunPlaintextExtractionSelfTest(const std::filesystem::path& fixture,
                                                        const std::filesystem::path& manifestPath,
                                                        const std::filesystem::path& temporaryParent,
                                                        const PlaintextSelfTestLimits& limits) {
    const int descriptor = ::open(temporaryParent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW);
    if (descriptor < 0) {
        PlaintextSelfTestResult result;
        result.cleanupSucceeded = true;
        result.diagnostic = Internal::FormatApplicationAnchorDiagnostic(
            "self-test anchor establishment", "open OS-provided temporary directory directly", "<trusted root>", errno, false);
        return result;
    }
    const auto result = RunPlaintextExtractionSelfTestAt(fixture, manifestPath, descriptor, temporaryParent, limits);
    static_cast<void>(::close(descriptor));
    return result;
}

}
