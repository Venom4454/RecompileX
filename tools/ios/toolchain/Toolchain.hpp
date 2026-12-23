#ifndef RX_IOS_TOOLCHAIN_HPP
#define RX_IOS_TOOLCHAIN_HPP

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <span>
#include <string>
#include <vector>

namespace RxToolchain {

struct VirtualFile {
    std::string path;
    std::string contents;
};

struct Result {
    bool success = false;
    bool canRunAgain = true;
    std::string diagnostics;
};

struct CompileEvent {
    std::string phase;
    bool started = false;
    std::size_t index = 0;
    std::size_t total = 0;
    unsigned workerLimit = 0;
    unsigned activeWorkers = 0;
    std::string sourceName;
    std::string objectName;
    std::uint64_t sourceBytes = 0;
    bool sourceBytesKnown = false;
    std::uint64_t objectBytes = 0;
    bool objectBytesKnown = false;
    std::uint64_t availableMemoryBytes = 0;
    bool availableMemoryKnown = false;
    double elapsedSeconds = 0;
    bool success = false;
};

struct CompileAdmissionDecision {
    unsigned workerLimit = 1;
    std::uint64_t availableMemoryBytes = 0;
    bool availableMemoryKnown = false;
};

inline std::filesystem::path CompileSourcePath(const std::vector<std::string>& arguments) {
    bool afterCompile = false;
    std::filesystem::path source;
    for (std::size_t index = 0; index < arguments.size(); ++index) {
        const auto& argument = arguments[index];
        if (!afterCompile) {
            afterCompile = argument == "-c";
            continue;
        }
        if (argument == "-o") break;
        if (argument == "-I" || argument == "-D" || argument == "-U" || argument == "-isystem" ||
            argument == "-include" || argument == "-iquote" || argument == "-target" || argument == "--target") {
            if (index + 1 < arguments.size()) ++index;
            continue;
        }
        if (argument.empty() || argument.front() == '-') continue;
        const auto extension = std::filesystem::path(argument).extension().string();
        if (extension == ".c" || extension == ".cc" || extension == ".cpp" || extension == ".cxx" || extension == ".m" ||
            extension == ".mm" || extension == ".s" || extension == ".S")
            source = argument;
    }
    return source;
}

using CompileObserver = std::function<void(const CompileEvent&)>;
using CompileAdmission = std::function<CompileAdmissionDecision(std::size_t next, std::span<const std::size_t> active)>;

inline constexpr const char* HeaderRoot = "/recompilex/include";
inline constexpr const char* GameTarget = "arm64-apple-ios18.0";

std::string CompilerVersion();
std::vector<VirtualFile> LoadHeaders(const std::filesystem::path& rxIncludeDirectory);
std::vector<std::string> GameCompileArguments(const std::filesystem::path& source, const std::filesystem::path& object,
                                              const std::filesystem::path& generatedDirectory, bool compact = false);
std::vector<std::string> GameAssembleArguments(const std::filesystem::path& source, const std::filesystem::path& object,
                                               const std::filesystem::path& includeDirectory);
std::vector<std::string> GameLinkArguments(const std::vector<std::filesystem::path>& objects,
                                           const std::vector<std::filesystem::path>& inputs, const std::filesystem::path& output);
Result Compile(const std::vector<std::string>& arguments, const std::vector<VirtualFile>& files);
std::vector<Result> CompileAll(const std::vector<std::vector<std::string>>& commands, const std::vector<VirtualFile>& files, unsigned jobs,
                               const std::atomic_bool* cancelled = nullptr,
                               const std::function<void(std::size_t index, const Result& result)>& finished = {},
                               const CompileObserver& observer = {}, const CompileAdmission& admission = {});
Result Link(const std::vector<std::string>& arguments);

struct Challenge {
    std::filesystem::path library;
    std::uint32_t expected = 0;
    Result compile;
    Result link;
};

struct PartBuild {
    std::filesystem::path object;
    Result result;
    double seconds = 0;
};

std::vector<VirtualFile> EmbeddedHeaders();
Challenge BuildChallenge(const std::filesystem::path& directory, std::uint16_t value, const std::vector<VirtualFile>& headers);
PartBuild CompilePart(const std::filesystem::path& source, const std::filesystem::path& moduleHeader, const std::filesystem::path& directory,
                      const std::vector<VirtualFile>& headers);

}

#endif
