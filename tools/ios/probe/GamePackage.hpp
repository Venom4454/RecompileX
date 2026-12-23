#ifndef RX_IOS_GAME_PACKAGE_HPP
#define RX_IOS_GAME_PACKAGE_HPP

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace RxIpa {

class Sha256 {
public:
    Sha256();
    void Update(std::span<const std::uint8_t> bytes);
    std::string HexDigest();

private:
    void Block(const std::uint8_t* block);
    std::array<std::uint32_t, 8> state_;
    std::array<std::uint8_t, 64> buffer_{};
    std::size_t buffered_ = 0;
    std::uint64_t length_ = 0;
    bool finished_ = false;
};

struct StreamLimits {
    std::uint64_t archiveBytes = 0xfffffffeull;
    std::uint64_t expandedBytes = 3ull << 30;
    std::uint64_t entryBytes = 1ull << 30;
    std::uint64_t metadataBytes = 64ull << 20;
    std::uint32_t entries = 65535;
    const std::atomic_bool* cancelled = nullptr;
    std::function<void(std::uint64_t done, std::uint64_t total)> progress;
};

StreamLimits GameArtifactStreamLimits(StreamLimits limits = {});

struct BaseApplication {
    std::string appRoot;
    std::vector<std::uint8_t> infoPlist;
    std::vector<std::string> frameworks;
    std::uint32_t entries = 0;
    std::uint64_t archiveBytes = 0;
    std::uint64_t expandedBytes = 0;
    bool hasGameLibrary = false;
    bool libraryPlayer = false;
    std::vector<std::string> games;
};

struct GameLibrary {
    std::string sha256;
    std::uint64_t bytes = 0;
    std::string installName;
    std::vector<std::string> dependencies;
    std::uint32_t minimumOS = 0;
    std::uint32_t sdk = 0;
    bool codeSignature = false;
};

struct GamePackage {
    BaseApplication base;
    GameLibrary library;
    std::string ipaSHA256;
    std::uint64_t ipaBytes = 0;
    std::uint32_t ipaEntries = 0;
    bool libraryLayout = false;
    bool playerUpdated = false;
    std::string gameMember;
    std::vector<std::string> games;
};

struct LibraryGame {
    std::string titleId;
    std::string title;
};

struct PackageOptions {
    LibraryGame game;
    std::filesystem::path playerUpdate;
};

struct InstalledGame {
    std::filesystem::path library;
    std::filesystem::path metadata;
    std::string sha256;
    std::uint64_t bytes = 0;
};

struct StoredArchive {
    std::string sha256;
    std::uint64_t bytes = 0;
    std::string innerSHA256;
};

inline constexpr const char* GameLibraryName = "Game.dylib";
inline constexpr const char* LibraryMarkerName = "RecompileXLibrary.json";

bool LibraryTitleId(const std::string& titleId);
std::string LibraryGameName(const std::string& titleId);
std::string LibraryMetadataName(const std::string& titleId);
std::string LibraryMetadata(const LibraryGame& game);
std::string FileGameName(const std::string& titleId);
std::string FileMetadataName(const std::string& titleId);

using FrameworkFilter = std::function<bool(const std::string& name)>;
using FrameworkVisitor = std::function<void(const std::string& name, std::span<const std::uint8_t> bytes)>;

BaseApplication InspectBase(const std::filesystem::path& ipa, const std::string& executableName, const StreamLimits& limits = {});
BaseApplication ReadBaseFrameworks(const std::filesystem::path& ipa, const std::string& executableName, const FrameworkFilter& wanted,
                                   const FrameworkVisitor& visit, const StreamLimits& limits = {});
GameLibrary InspectGameLibrary(const std::filesystem::path& library, const std::vector<std::string>& frameworks, const StreamLimits& limits = {});
GamePackage PackageGame(const std::filesystem::path& baseIpa, const std::filesystem::path& library,
                        const std::filesystem::path& outputIpa, const std::string& executableName,
                        const StreamLimits& limits = {});
GamePackage PackageGame(const std::filesystem::path& baseIpa, const std::filesystem::path& library,
                        const std::filesystem::path& outputIpa, const std::string& executableName,
                        const PackageOptions& options, const StreamLimits& limits = {});
GamePackage UpdatePlayer(const std::filesystem::path& baseIpa, const std::filesystem::path& outputIpa, const std::string& executableName,
                         const std::filesystem::path& playerUpdate, const StreamLimits& limits = {});
InstalledGame InstallGameFile(const std::filesystem::path& library, const LibraryGame& game, const std::filesystem::path& folder,
                              const std::vector<std::string>& frameworks, const StreamLimits& limits = {});
StoredArchive WrapStored(const std::filesystem::path& input, const std::string& memberName,
                         const std::filesystem::path& outputZip, const StreamLimits& limits = {});
std::string FileSha256(const std::filesystem::path& path, const StreamLimits& limits = {});

}

#endif
