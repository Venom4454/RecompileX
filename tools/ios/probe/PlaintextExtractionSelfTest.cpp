#include "PlaintextExtractionSelfTest.hpp"
#include "GamePackage.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>
#include <sstream>
#include <sys/stat.h>
#include <unistd.h>
#include <vector>

namespace RxPkg {

namespace {

constexpr const char* ExpectedManifestSHA256 = "3eb8ad683182efe52cba230d80276c5f8b4d0a020b1b147fc64b138e58eeeb6b";
constexpr const char* ExpectedTitleId = "PPSA00000";
constexpr std::uint32_t ExpectedEntryCount = 6;
constexpr std::uint32_t ExpectedFileCount = 4;
constexpr std::uint32_t MaxSelfTestChunkBytes = 4u << 20;

struct SelfTestManifest {
    std::string sourceSHA256;
    std::map<std::string, std::string> files;
};

struct PrivateDirectory {
    std::filesystem::path path;
    dev_t device = 0;
    ino_t inode = 0;
    bool created = false;
};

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

PrivateDirectory CreatePrivateDirectory(const std::filesystem::path& parent) {
    std::error_code error;
    if (!std::filesystem::is_directory(parent, error) || error)
        throw std::runtime_error("self-test temporary parent is not an accessible directory");
    std::string pattern = (parent / "RecompileX-Plaintext-CNT-SelfTest-XXXXXX").string();
    std::vector<char> mutablePattern(pattern.begin(), pattern.end());
    mutablePattern.push_back('\0');
    char* created = ::mkdtemp(mutablePattern.data());
    if (!created) throw std::runtime_error("cannot create private self-test temporary directory: " + std::string(std::strerror(errno)));
    PrivateDirectory directory;
    directory.path = created;
    struct stat status {};
    if (::lstat(created, &status) != 0 || !S_ISDIR(status.st_mode) || S_ISLNK(status.st_mode)) {
        static_cast<void>(::rmdir(created));
        throw std::runtime_error("cannot establish private self-test temporary directory identity");
    }
    directory.device = status.st_dev;
    directory.inode = status.st_ino;
    directory.created = true;
    return directory;
}

bool RemovePrivateDirectory(const PrivateDirectory& directory) noexcept {
    if (!directory.created) return true;
    struct stat status {};
    if (::lstat(directory.path.c_str(), &status) != 0) return errno == ENOENT;
    if (!S_ISDIR(status.st_mode) || S_ISLNK(status.st_mode) || status.st_dev != directory.device || status.st_ino != directory.inode)
        return false;
    std::error_code error;
    std::filesystem::remove_all(directory.path, error);
    return !error && !std::filesystem::exists(directory.path, error) && !error;
}

}

PlaintextSelfTestResult RunPlaintextExtractionSelfTest(const std::filesystem::path& fixture,
                                                        const std::filesystem::path& manifestPath,
                                                        const std::filesystem::path& temporaryParent,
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
        temporary = CreatePrivateDirectory(temporaryParent);
        const auto output = temporary.path / "extracted";
        ExtractLimits extractLimits;
        extractLimits.chunkBytes = limits.chunkBytes;
        extractLimits.cancelled = limits.cancelled;
        extractLimits.progress = limits.progress;
        const Extraction extraction = ExtractPlaintextMetadata(source, output, extractLimits);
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

}
