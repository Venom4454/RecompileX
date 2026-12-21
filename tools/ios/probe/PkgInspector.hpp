#ifndef RX_IOS_PKG_INSPECTOR_HPP
#define RX_IOS_PKG_INSPECTOR_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace RxPkg {

enum class PackageFormat { Unknown, OrdinaryArchive, Ps4Package, Ps5Finalized, Ps5Patch, Ps5MetadataContainer };
enum class AccessState { Accessible, Protected, Unsupported, Unavailable, Incomplete, Malformed, NotPresent, Cancelled };
enum class ContentClass { Unknown, BaseGame, Update, Dlc };

struct PackageEntry {
    std::uint32_t id = 0;
    std::string name;
    std::uint64_t offset = 0;
    std::uint64_t size = 0;
    bool encrypted = false;
    bool structural = false;
};

struct ContainerEntryDiagnostic {
    bool present = false;
    bool bodyDeclared = false;
    bool absoluteRangeValid = false;
    std::uint32_t declaredCount = 0;
    std::uint32_t parsedCount = 0;
    std::uint32_t index = 0;
    std::uint32_t id = 0;
    std::uint32_t nameOffset = 0;
    std::uint32_t flags1 = 0;
    std::uint32_t flags2 = 0;
    std::uint64_t cntOffset = 0;
    std::uint64_t tableStart = 0;
    std::uint64_t tableEnd = 0;
    std::uint64_t entryOffset = 0;
    std::uint64_t entrySize = 0;
    std::uint64_t storedSize = 0;
    std::uint64_t absoluteStart = 0;
    std::uint64_t absoluteEnd = 0;
    std::uint64_t bodyStart = 0;
    std::uint64_t bodyEnd = 0;
    std::string classification;
    std::string rule;
};

struct Inspection {
    PackageFormat format = PackageFormat::Unknown;
    AccessState state = AccessState::Unsupported;
    AccessState metadata = AccessState::Unavailable;
    AccessState payload = AccessState::Unsupported;
    ContentClass contentClass = ContentClass::Unknown;
    std::uint64_t fileBytes = 0;
    std::uint64_t metadataOffset = 0;
    std::uint64_t payloadOffset = 0;
    std::uint64_t payloadBytes = 0;
    std::uint32_t contentType = 0;
    std::uint32_t contentFlags = 0;
    std::uint8_t signatureMode = 0;
    std::uint16_t formatVersion = 0;
    std::uint32_t declaredEntryCount = 0;
    std::uint32_t parsedEntryCount = 0;
    std::uint32_t parsedProtectedEntryCount = 0;
    bool publicHeaderMetadataReadable = false;
    bool entryTableValidated = false;
    std::string titleId;
    std::string contentId;
    std::string version;
    std::string diagnostic;
    ContainerEntryDiagnostic entryDiagnostic;
    std::vector<PackageEntry> entries;
};

struct InspectLimits {
    std::uint32_t entries = 65536;
    std::uint64_t metadataBytes = 64ull << 20;
    const std::atomic_bool* cancelled = nullptr;
};

struct ExtractLimits {
    std::uint64_t entryBytes = 1ull << 30;
    std::uint64_t expandedBytes = 3ull << 30;
    std::uint64_t freeStorageReserve = 64ull << 20;
    std::uint32_t chunkBytes = 256u << 10;
    const std::atomic_bool* cancelled = nullptr;
    std::function<void(std::uint64_t done, std::uint64_t total)> progress;
};

enum class ExecutableCompatibility { NotChecked, Missing, Candidate, Compatible, Invalid, Unsupported };

struct Extraction {
    std::filesystem::path directory;
    std::uint32_t files = 0;
    std::uint64_t bytes = 0;
    bool directoryStructureValid = false;
    ExecutableCompatibility executable = ExecutableCompatibility::NotChecked;
    bool preliminaryExecutableCandidate = false;
    bool executableCompatible = false;
    bool gameInputEligible = false;
    bool fullConversionReady = false;
    std::string titleId;
    std::string directoryValidationDiagnostic;
    std::string diagnostic;
};

struct GameDirectoryValidation {
    bool directoryStructureValid = false;
    ExecutableCompatibility executable = ExecutableCompatibility::NotChecked;
    bool gameInputEligible = false;
    bool fullConversionReady = false;
    std::string titleId;
    std::string diagnostic;
};

class PackageSource {
public:
    explicit PackageSource(const std::filesystem::path& path);
    ~PackageSource();
    PackageSource(PackageSource&&) noexcept;
    PackageSource& operator=(PackageSource&&) noexcept;
    PackageSource(const PackageSource&) = delete;
    PackageSource& operator=(const PackageSource&) = delete;

    std::uint64_t Size() const;
    void ReadAt(std::uint64_t offset, std::uint8_t* bytes, std::size_t size,
                const std::atomic_bool* cancelled = nullptr) const;
    void VerifyUnchanged() const;

private:
    struct State;
    std::unique_ptr<State> state_;
};

Inspection InspectPackage(const std::filesystem::path& path, const InspectLimits& limits = {});
Inspection InspectPackage(PackageSource& source, const InspectLimits& limits = {});
Extraction ExtractPlaintextMetadata(const std::filesystem::path& path, const std::filesystem::path& output,
                                    const ExtractLimits& limits = {});
Extraction ExtractPlaintextMetadata(PackageSource& source, const std::filesystem::path& output,
                                    const ExtractLimits& limits = {});
Extraction ExtractPlaintextMetadataAt(PackageSource& source, int trustedParentDescriptor,
                                      const std::filesystem::path& trustedParentIdentityPath,
                                      const std::string& outputName, const ExtractLimits& limits = {});
Extraction ExtractPlaintextMetadataAt(PackageSource& source, int trustedParentDescriptor,
                                      const std::filesystem::path& trustedParentIdentityPath,
                                      const std::string& outputName, const std::string& expectedTitleId,
                                      const ExtractLimits& limits = {});
GameDirectoryValidation ValidateGameDirectory(const std::filesystem::path& path, const std::string& expectedTitleId = {});
std::string FormatName(PackageFormat format);
std::string AccessName(AccessState state);
std::string ContentClassName(ContentClass value);
std::string ExecutableCompatibilityName(ExecutableCompatibility value);

}

#endif
