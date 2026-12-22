#include "Toolchain.hpp"
#include "clang/Basic/Diagnostic.h"
#include "clang/Basic/DiagnosticOptions.h"
#include "clang/Driver/Compilation.h"
#include "clang/Driver/Driver.h"
#include "clang/Driver/Job.h"
#include "clang/Driver/Tool.h"
#include "clang/Frontend/CompilerInstance.h"
#include "clang/Frontend/CompilerInvocation.h"
#include "clang/Frontend/TextDiagnosticPrinter.h"
#include "clang/FrontendTool/Utils.h"
#include "lld/Common/Driver.h"
#include "llvm/Config/llvm-config.h"
#include "llvm/ADT/IntrusiveRefCntPtr.h"
#include "llvm/Support/MemoryBuffer.h"
#include "llvm/Support/TargetSelect.h"
#include "llvm/Support/VirtualFileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Support/thread.h"
#include "llvm/TargetParser/Host.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <exception>
#include <fstream>
#include <iterator>
#include <limits>
#include <mutex>
#include <optional>
#include <stdexcept>

LLD_HAS_DRIVER(macho)

int cc1as_main(llvm::ArrayRef<const char*> Argv, const char* Argv0, void* MainAddr);

namespace RxToolchain {

namespace {

constexpr unsigned ThreadStackBytes = 16u << 20;

std::once_flag targetsInitialized;
std::mutex assemblerLock;
std::mutex linkerLock;

void InitializeTargets() {
    std::call_once(targetsInitialized, [] {
        llvm::InitializeAllTargetInfos();
        llvm::InitializeAllTargets();
        llvm::InitializeAllTargetMCs();
        llvm::InitializeAllAsmPrinters();
        llvm::InitializeAllAsmParsers();
    });
}

std::vector<const char*> Pointers(const std::vector<std::string>& arguments) {
    if (arguments.empty()) throw std::invalid_argument("no tool arguments");
    std::vector<const char*> pointers;
    pointers.reserve(arguments.size());
    for (const auto& argument : arguments) pointers.push_back(argument.c_str());
    return pointers;
}

}

std::string CompilerVersion() {
    return std::string("LLVM ") + LLVM_VERSION_STRING;
}

std::vector<VirtualFile> LoadHeaders(const std::filesystem::path& rxIncludeDirectory) {
    std::vector<VirtualFile> files;
    for (const auto& entry : std::filesystem::directory_iterator(rxIncludeDirectory)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".hpp") continue;
        std::ifstream input(entry.path(), std::ios::binary);
        if (!input) throw std::runtime_error("cannot read " + entry.path().string());
        files.push_back({std::string(HeaderRoot) + "/rx/" + entry.path().filename().string(),
                         std::string(std::istreambuf_iterator<char>(input), {})});
    }
    if (files.empty()) throw std::runtime_error("no rx headers in " + rxIncludeDirectory.string());
    std::sort(files.begin(), files.end(), [](const VirtualFile& left, const VirtualFile& right) { return left.path < right.path; });
    return files;
}

std::vector<std::string> GameCompileArguments(const std::filesystem::path& source, const std::filesystem::path& object,
                                              const std::filesystem::path& generatedDirectory, bool compact) {
    std::vector<std::string> arguments{"clang++", std::string("--target=") + GameTarget, "-std=c++20", "-w", compact ? "-O0" : "-O1", "-ffp-contract=off", "-fPIC",
            "-mcpu=apple-a12", "-nostdinc", "-nostdinc++", "-DRX_FREESTANDING", "-I", HeaderRoot, "-I", generatedDirectory.string(),
            "-c", source.string(), "-o", object.string()};
    if (compact) arguments.insert(arguments.begin() + 1, "-DRX_COMPACT_ARITHMETIC");
    return arguments;
}

std::vector<std::string> GameAssembleArguments(const std::filesystem::path& source, const std::filesystem::path& object,
                                               const std::filesystem::path& includeDirectory) {
    return {"clang", std::string("--target=") + GameTarget, "-c", "-I", includeDirectory.string(), source.string(), "-o", object.string()};
}

std::vector<std::string> GameLinkArguments(const std::vector<std::filesystem::path>& objects,
                                           const std::vector<std::filesystem::path>& inputs, const std::filesystem::path& output) {
    std::vector<std::string> arguments{"ld64.lld", "-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", "18.0",
                                       "-install_name", "@rpath/Game.dylib", "-rpath", "@loader_path", "-rpath", "@executable_path/Frameworks", "-o", output.string()};
    for (const auto& path : objects) arguments.push_back(path.string());
    for (const auto& path : inputs) arguments.push_back(path.string());
    return arguments;
}

static Result CompileObserved(const std::vector<std::string>& arguments, const std::vector<VirtualFile>& files,
                              const std::function<void(const char*)>& phase) {
    const auto argv = Pointers(arguments);
    InitializeTargets();
    Result result;
    llvm::raw_string_ostream stream(result.diagnostics);
    auto options = llvm::makeIntrusiveRefCnt<clang::DiagnosticOptions>();
    clang::DiagnosticsEngine diagnostics(llvm::makeIntrusiveRefCnt<clang::DiagnosticIDs>(), options,
                                         new clang::TextDiagnosticPrinter(stream, options.get()));
    auto memory = llvm::makeIntrusiveRefCnt<llvm::vfs::InMemoryFileSystem>();
    for (const auto& file : files)
        if (!memory->addFile(file.path, 0, llvm::MemoryBuffer::getMemBuffer(file.contents, file.path)))
            throw std::invalid_argument("conflicting virtual file " + file.path);
    auto overlay = llvm::makeIntrusiveRefCnt<llvm::vfs::OverlayFileSystem>(llvm::vfs::getRealFileSystem());
    overlay->pushOverlay(memory);
    clang::driver::Driver driver(argv.front(), llvm::sys::getDefaultTargetTriple(), diagnostics, "RecompileX compiler", overlay);
    std::unique_ptr<clang::driver::Compilation> compilation(driver.BuildCompilation(argv));
    if (!compilation || compilation->containsError() || diagnostics.hasErrorOccurred()) return result;
    const auto run = [&](const clang::driver::Command& job) {
        const std::string tool = job.getCreator().getName();
        std::vector<const char*> frontend(job.getArguments().begin(), job.getArguments().end());
        const std::string_view mode = frontend.empty() ? std::string_view() : std::string_view(frontend.front());
        if (tool == "clang::as" && mode == "-cc1as") {
            stream.flush();
            std::lock_guard lock(assemblerLock);
            if (phase) phase("assembler");
            if (cc1as_main(llvm::ArrayRef(frontend).drop_front(), argv.front(), nullptr) == 0) return true;
            stream << "error: the assembler failed; its messages went to standard error\n";
            return false;
        }
        if (tool != "clang" || mode != "-cc1") {
            stream << "error: unsupported compile job " << tool << '\n';
            return false;
        }
        std::erase_if(frontend, [](const char* argument) { return std::string_view(argument) == "-disable-free"; });
        auto instance = std::make_unique<clang::CompilerInstance>();
        if (!clang::CompilerInvocation::CreateFromArgs(instance->getInvocation(), llvm::ArrayRef(frontend).drop_front(), diagnostics, argv.front()))
            return false;
        instance->createDiagnostics(new clang::TextDiagnosticPrinter(stream, &instance->getDiagnosticOpts()), true);
        instance->createFileManager(overlay);
        const bool emittingObject = instance->getFrontendOpts().ProgramAction == clang::frontend::EmitObj;
        if (phase && !emittingObject) phase("Clang auxiliary frontend");
        if (phase && emittingObject) {
            phase("Clang frontend and IR generation");
            instance->getCodeGenOpts().PassBuilderCallbacks.emplace_back([phase](llvm::PassBuilder&) {
                phase("LLVM optimizer pipeline setup, exact machine-code start unavailable");
            });
        }
        const bool success = clang::ExecuteCompilerInvocation(instance.get());
        instance.reset();
        if (phase && emittingObject && success) phase("object emitted, compiler instance released");
        return success;
    };
    result.success = !compilation->getJobs().empty();
    for (const auto& job : compilation->getJobs()) {
        if (!run(job)) {
            result.success = false;
            break;
        }
    }
    if (!result.success) compilation->CleanupFileMap(compilation->getFailureResultFiles(), nullptr, false);
    compilation->CleanupFileList(compilation->getTempFiles(), false);
    stream.flush();
    return result;
}

Result Compile(const std::vector<std::string>& arguments, const std::vector<VirtualFile>& files) {
    return CompileObserved(arguments, files, {});
}

std::vector<Result> CompileAll(const std::vector<std::vector<std::string>>& commands, const std::vector<VirtualFile>& files, unsigned jobs,
                               const std::atomic_bool* cancelled, const std::function<void(std::size_t, const Result&)>& finished,
                               const CompileObserver& observer, const CompileAdmission& admission) {
    std::vector<Result> results(commands.size());
    std::atomic_bool failed = false;
    std::mutex reportLock;
    std::mutex scheduleLock;
    std::condition_variable scheduleReady;
    std::size_t next = 0;
    std::vector<std::size_t> active;
    std::exception_ptr admissionFailure;
    const auto count = std::max(1u, std::min<unsigned>(jobs, static_cast<unsigned>(commands.size())));
    active.reserve(count);
    const auto emit = [&](const CompileEvent& event) {
        if (!observer) return;
        try {
            observer(event);
        } catch (...) {
        }
    };
    const auto work = [&] {
        for (;;) {
            std::size_t index = 0;
            unsigned currentWorkers = 0;
            CompileAdmissionDecision decision;
            {
                std::unique_lock lock(scheduleLock);
                for (;;) {
                    if (failed.load() || (cancelled && cancelled->load()) || next >= commands.size()) return;
                    try {
                        decision = admission ? admission(next, active) : CompileAdmissionDecision{count, 0, false};
                    } catch (...) {
                        admissionFailure = std::current_exception();
                        failed = true;
                        scheduleReady.notify_all();
                        return;
                    }
                    decision.workerLimit = std::clamp(decision.workerLimit, 1u, count);
                    if (active.size() < decision.workerLimit) {
                        index = next++;
                        active.push_back(index);
                        currentWorkers = static_cast<unsigned>(active.size());
                        break;
                    }
                    scheduleReady.wait(lock);
                }
            }
            const auto& command = commands[index];
            std::filesystem::path source;
            std::filesystem::path object;
            for (std::size_t argument = 0; argument < command.size(); ++argument) {
                if (command[argument] == "-c" && argument + 1 < command.size()) source = command[argument + 1];
                if (command[argument] == "-o" && argument + 1 < command.size()) object = command[argument + 1];
            }
            const auto startedAt = std::chrono::steady_clock::now();
            CompileEvent start;
            start.started = true;
            start.index = index;
            start.total = commands.size();
            start.workerLimit = decision.workerLimit;
            start.activeWorkers = currentWorkers;
            start.availableMemoryBytes = decision.availableMemoryBytes;
            start.availableMemoryKnown = decision.availableMemoryKnown;
            start.sourceName = source.filename().string();
            start.objectName = object.filename().string();
            std::error_code sourceError;
            const auto sourceLength = std::filesystem::file_size(source, sourceError);
            if (!sourceError && sourceLength <= std::numeric_limits<std::uint64_t>::max()) {
                start.sourceBytes = static_cast<std::uint64_t>(sourceLength);
                start.sourceBytesKnown = true;
            }
            emit(start);
            Result result;
            try {
                result = CompileObserved(command, files, [&](const char* phase) {
                    if (!observer) return;
                    CompileEvent update;
                    update.index = index;
                    update.phase = phase;
                    update.sourceName = start.sourceName;
                    update.elapsedSeconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();
                    emit(update);
                });
            } catch (const std::exception& error) {
                result.diagnostics = std::string("error: ") + error.what() + '\n';
            } catch (...) {
                result.diagnostics = "error: compiler job terminated with an unknown native exception\n";
            }
            if (!result.success) failed = true;
            const auto elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startedAt).count();
            CompileEvent completion;
            completion.index = index;
            completion.total = commands.size();
            completion.workerLimit = decision.workerLimit;
            completion.availableMemoryBytes = decision.availableMemoryBytes;
            completion.availableMemoryKnown = decision.availableMemoryKnown;
            completion.sourceName = start.sourceName;
            completion.objectName = start.objectName;
            completion.sourceBytes = start.sourceBytes;
            completion.sourceBytesKnown = start.sourceBytesKnown;
            completion.elapsedSeconds = elapsed;
            completion.success = result.success;
            std::error_code objectError;
            const auto objectLength = std::filesystem::file_size(object, objectError);
            if (!objectError && objectLength <= std::numeric_limits<std::uint64_t>::max()) {
                completion.objectBytes = static_cast<std::uint64_t>(objectLength);
                completion.objectBytesKnown = true;
            }
            {
                std::lock_guard lock(reportLock);
                results[index] = std::move(result);
                if (finished) {
                    try {
                        finished(index, results[index]);
                    } catch (const std::exception& error) {
                        results[index].diagnostics += std::string("warning: compiler completion callback failed: ") + error.what() + '\n';
                    } catch (...) {
                        results[index].diagnostics += "warning: compiler completion callback failed\n";
                    }
                }
            }
            {
                std::lock_guard lock(scheduleLock);
                std::erase(active, index);
                completion.activeWorkers = static_cast<unsigned>(active.size());
            }
            emit(completion);
            scheduleReady.notify_all();
        }
    };
    std::vector<llvm::thread> threads;
    for (unsigned index = 0; index < count; ++index) threads.emplace_back(std::optional<unsigned>(ThreadStackBytes), work);
    for (auto& thread : threads) thread.join();
    if (admissionFailure) std::rethrow_exception(admissionFailure);
    return results;
}

Result Link(const std::vector<std::string>& arguments) {
    const auto argv = Pointers(arguments);
    InitializeTargets();
    std::string output;
    std::string errors;
    llvm::raw_string_ostream out(output);
    llvm::raw_string_ostream err(errors);
    lld::Result code{};
    {
        std::lock_guard lock(linkerLock);
        code = lld::lldMain(argv, out, err, {{lld::Darwin, &lld::macho::link}});
    }
    out.flush();
    err.flush();
    return {code.retCode == 0, code.canRunAgain, output + errors};
}

Challenge BuildChallenge(const std::filesystem::path& directory, std::uint16_t value, const std::vector<VirtualFile>& headers) {
    if (!value) throw std::invalid_argument("the challenge value must not be zero");
    if (!std::filesystem::create_directory(directory)) throw std::runtime_error("challenge directory already exists");
    const unsigned offset = value / 2u;
    const auto write = [&](const char* name, const std::string& text) {
        std::ofstream file(directory / name, std::ios::binary);
        file << text;
        if (!file.flush()) throw std::runtime_error(std::string("cannot write ") + name);
    };
    write("Part.cpp", "#include \"rx/Std.hpp\"\nextern \"C\" std::uint32_t rx_challenge_part() {\n    return " +
                          std::to_string(value - offset) + "u;\n}\n");
    write("Probe.cpp", "#include \"rx/Std.hpp\"\nextern \"C\" std::uint32_t rx_challenge_part();\nextern \"C\" std::uint32_t rx_probe() {\n"
                       "    const double sum = static_cast<double>(rx_challenge_part()) + " + std::to_string(offset) + ".0;\n"
                       "    const auto bits = std::bit_cast<std::uint64_t>(sum);\n"
                       "    return bits == std::bit_cast<std::uint64_t>(" + std::to_string(value) + ".0) ? static_cast<std::uint32_t>(std::trunc(sum)) : 0u;\n}\n");
    write("libSystem.tbd", "--- !tapi-tbd\ntbd-version: 4\ntargets: [ arm64-ios ]\ninstall-name: '/usr/lib/libSystem.B.dylib'\n"
                           "current-version: 0\ncompatibility-version: 0\nexports:\n  - targets: [ arm64-ios ]\n"
                           "    symbols: [ 'dyld_stub_binder', '_trunc', '___stack_chk_fail', '___stack_chk_guard' ]\n...\n");
    Challenge challenge;
    challenge.expected = value;
    challenge.library = directory / "RxProbeChallenge.dylib";
    const auto results = CompileAll({GameCompileArguments(directory / "Probe.cpp", directory / "Probe.o", directory),
                                     GameCompileArguments(directory / "Part.cpp", directory / "Part.o", directory)}, headers, 2);
    challenge.compile.success = std::all_of(results.begin(), results.end(), [](const Result& result) { return result.success; });
    for (const auto& result : results) challenge.compile.diagnostics += result.diagnostics;
    if (!challenge.compile.success) return challenge;
    challenge.link = Link({"ld64.lld", "-dylib", "-arch", "arm64", "-platform_version", "ios", "18.0", "18.0", "-install_name",
                          "@rpath/RxProbeChallenge.dylib", "-o", challenge.library.string(), (directory / "Probe.o").string(),
                          (directory / "Part.o").string(), (directory / "libSystem.tbd").string()});
    return challenge;
}

PartBuild CompilePart(const std::filesystem::path& source, const std::filesystem::path& moduleHeader, const std::filesystem::path& directory,
                      const std::vector<VirtualFile>& headers) {
    if (source.extension() != ".cpp") throw std::invalid_argument("the part must be a .cpp file");
    if (moduleHeader.filename() != "Module.hpp") throw std::invalid_argument("the module header must be Module.hpp");
    if (!std::filesystem::create_directory(directory)) throw std::runtime_error("part directory already exists");
    std::filesystem::copy_file(source, directory / source.filename());
    std::filesystem::copy_file(moduleHeader, directory / "Module.hpp");
    PartBuild build;
    build.object = directory / (source.stem().string() + ".o");
    const auto start = std::chrono::steady_clock::now();
    auto results = CompileAll({GameCompileArguments(directory / source.filename(), build.object, directory)}, headers, 1);
    build.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
    build.result = std::move(results.front());
    return build;
}

}
