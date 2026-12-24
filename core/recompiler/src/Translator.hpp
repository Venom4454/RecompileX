#ifndef CORE_RECOMPILER_SRC_TRANSLATOR_HPP
#define CORE_RECOMPILER_SRC_TRANSLATOR_HPP

#include "ElfImage.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace rx {

struct PartComplexity {
    std::size_t instructions = 0;
    std::size_t labels = 0;
    std::size_t largestFunction = 0;
};

inline constexpr std::uint64_t ConsoleApplicationAreaEnd = 0xfc00000000;

struct TranslationTarget {
    std::uint64_t applicationAreaEnd = ConsoleApplicationAreaEnd;
};

struct TranslationReport {
    std::map<std::string, PartComplexity> partComplexity;
    std::size_t functions = 0;
    std::size_t instructions = 0;
    std::size_t unsupportedInstructions = 0;
    std::size_t traps = 0;
    std::size_t generatedSourceBytes = 0;
    std::size_t largestFunctionSourceBytes = 0;
    std::size_t largestCompilationUnitBytes = 0;
    std::map<std::string, std::size_t> unsupported;
    std::vector<std::uint64_t> movedAreaEnds;
};

struct TranslationOutput {
    std::string source;
    TranslationReport report;
};

struct TranslatedFile {
    std::string name;
    std::string source;
};

struct SplitTranslation {
    std::vector<TranslatedFile> files;
    TranslationReport report;
};

enum class JumpImport {
    SetJump,
    LongJump,
};

using JumpImports = std::map<std::uint64_t, JumpImport>;
using TranslationProgress = std::function<void(std::string_view)>;

std::vector<ImageSymbol> DiscoverFunctions(const ElfImage& image, std::vector<ImageSymbol> functions,
                                           const TranslationProgress& progress = {});
std::vector<ImageSymbol> DiscoverEntries(const ElfImage& image, const std::vector<ImageSymbol>& functions,
                                         const std::vector<std::uint64_t>& pointers, const TranslationProgress& progress = {});
TranslationOutput Translate(const ElfImage& image, const std::vector<ImageSymbol>& functions, const JumpImports& jumps = {},
                            const std::vector<ImageSymbol>& entries = {}, const TranslationTarget& target = {});
SplitTranslation TranslateSplit(const ElfImage& image, const std::vector<ImageSymbol>& functions, std::size_t parts, const JumpImports& jumps = {});
TranslationReport TranslateSplitToDirectory(const ElfImage& image, const std::vector<ImageSymbol>& functions, std::size_t parts,
                                            const JumpImports& jumps, const std::filesystem::path& directory,
                                            const TranslationProgress& progress = {}, std::size_t targetPartBytes = 0,
                                            const TranslationTarget& target = {});
TranslationReport TranslateEntriesToDirectory(const ElfImage& image, const std::vector<ImageSymbol>& functions,
                                              const std::vector<ImageSymbol>& entries, const JumpImports& jumps,
                                              const std::filesystem::path& directory, std::size_t targetFileBytes = 0,
                                              const TranslationTarget& target = {});

}

#endif
