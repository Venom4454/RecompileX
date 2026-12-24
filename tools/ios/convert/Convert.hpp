#ifndef RX_IOS_CONVERT_HPP
#define RX_IOS_CONVERT_HPP

#include "LinkInputs.hpp"
#include "CompilationCache.hpp"
#include "Toolchain.hpp"
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace RxConvert {

inline constexpr std::size_t TranslationUnitTargetBytes = 8u * 1024u * 1024u;

struct ConvertOptions {
    unsigned jobs = 2;
    std::size_t parts = 0;
    bool releaseCachedSources = false;
    std::string executableName = "RxPlayer";
    std::filesystem::path playerUpdate;
    std::filesystem::path cache;
    std::filesystem::path recoveryDocuments;
    std::string recoveryIdentifier;
    std::function<std::optional<std::uint64_t>()> availableProcessMemory;
    std::function<bool(const CompilePreflight&)> authorizeCompilation;
    const std::atomic_bool* paused = nullptr;
};

struct StageTime {
    std::string name;
    double seconds = 0;
};

struct ConvertReport {
    std::string titleId;
    std::string title;
    std::filesystem::path application;
    std::filesystem::path gameLibrary;
    std::filesystem::path ipa;
    std::filesystem::path zip;
    std::filesystem::path linkedRecovery;
    std::size_t functions = 0;
    std::size_t recoveredEntries = 0;
    std::size_t instructions = 0;
    std::size_t untranslated = 0;
    std::size_t sources = 0;
    std::uint64_t generatedSourceBytes = 0;
    std::uint64_t largestTranslationUnitBytes = 0;
    std::uint64_t objectBytes = 0;
    std::size_t reused = 0;
    RxIpa::LinkInputs link;
    RxIpa::GamePackage package;
    RxIpa::StoredArchive stored;
    std::vector<StageTime> stages;
};

using Reporter = std::function<void(const std::string& message)>;

std::string TitleId(const std::filesystem::path& game);
std::string TitleName(const std::filesystem::path& game);
ConvertReport ConvertGame(const std::filesystem::path& game, const std::filesystem::path& baseIpa, const std::filesystem::path& work,
                          const std::filesystem::path& outputIpa, const std::filesystem::path& outputZip,
                          const std::vector<RxToolchain::VirtualFile>& headers, const ConvertOptions& options,
                          const Reporter& report = {}, const std::atomic_bool* cancelled = nullptr);

}

#endif
