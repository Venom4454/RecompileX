#include "CheckedSize.hpp"
#include "CompilationCache.hpp"
#include "CompilationPolicy.hpp"
#include "Convert.hpp"
#include "LinkedGameRecovery.hpp"
#include "ElfImage.hpp"
#include "GuestImage.hpp"
#include "SelfUnwrap.hpp"
#include "Translator.hpp"
#include <relinker/pipeline/Conversion.hpp>
#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <format>
#include <fstream>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>

namespace RxConvert {

namespace {

using Clock = std::chrono::steady_clock;

class RelinkProgress final : public Domain::IProgress {
public:
    explicit RelinkProgress(const Reporter& report) : report_(report) {}
    void Report(const Domain::ProgressEvent&) override {}
    void Message(std::string_view message) override {
        if (report_) report_("relink: " + std::string(message));
    }

private:
    const Reporter& report_;
};

void CheckCancelled(const std::atomic_bool* cancelled) {
    if (cancelled && cancelled->load()) throw std::runtime_error("conversion cancelled");
}

void WaitWhilePaused(const std::atomic_bool* paused, const std::atomic_bool* cancelled, const Reporter& report) {
    CheckCancelled(cancelled);
    if (!paused || !paused->load(std::memory_order_acquire)) return;
    if (report) report("conversion paused at a safe checkpoint; completed cache entries and linked recovery files are retained");
    while (paused->load(std::memory_order_acquire)) {
        CheckCancelled(cancelled);
        std::this_thread::sleep_for(std::chrono::milliseconds(250));
    }
    CheckCancelled(cancelled);
    if (report) report("conversion resumed from its latest in-process checkpoint; unfinished translation or active compiler work may need to repeat after termination");
}

constexpr std::uint64_t PhoneApplicationAreaEnd = 0x8400000000;

void CheckRegular(const std::filesystem::path& path) {
    std::error_code error;
    const auto status = std::filesystem::symlink_status(path, error);
    if (error) throw std::runtime_error("cannot open " + path.filename().string() + ": " + error.message());
    if (!std::filesystem::is_regular_file(status)) throw std::runtime_error("not a regular file: " + path.filename().string());
}

void CopyBase(const std::filesystem::path& from, const std::filesystem::path& to) {
    CheckRegular(from);
    std::error_code error;
    if (!std::filesystem::copy_file(from, to, error) || error)
        throw std::runtime_error("cannot copy the base IPA " + from.filename().string() + ": " + error.message());
}

void AddCount(std::size_t& total, std::size_t count) {
    if (count > std::numeric_limits<std::size_t>::max() - total) throw std::length_error("recovered translation count exceeds addressable size");
    total += count;
}

void Add(RxIpa::Sha256& hash, const std::string& text) {
    hash.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::string Seconds(double seconds) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f", seconds);
    return text;
}

class CompileResourceSampler {
public:
    CompileResourceSampler(const Reporter& report, std::shared_ptr<CompileActivityTracker> activity)
        : activity_(std::move(activity)) {
        worker_ = std::thread([this, report] {
            std::unique_lock lock(mutex_);
            while (!condition_.wait_for(lock, std::chrono::seconds(15), [&] { return stopping_; })) {
                lock.unlock();
                try {
                    const auto sample = activity_->Snapshot();
                    std::string activeJobs;
                    for (std::size_t i = 0; i < sample.activeIndices.size(); ++i)
                        activeJobs += (activeJobs.empty() ? "" : ",") + std::to_string(sample.activeIndices[i] + 1) +
                            " last boundary=" + sample.phases[i];
                    report("compiler resource sample: completed " + std::to_string(sample.completed) + "/" + std::to_string(sample.total) +
                           ", active jobs " + std::to_string(sample.active) + " [" + activeJobs +
                           "]");
                } catch (...) {
                }
                lock.lock();
            }
        });
    }

    ~CompileResourceSampler() {
        {
            std::lock_guard lock(mutex_);
            stopping_ = true;
        }
        condition_.notify_all();
        if (worker_.joinable()) worker_.join();
    }

    CompileResourceSampler(const CompileResourceSampler&) = delete;
    CompileResourceSampler& operator=(const CompileResourceSampler&) = delete;

private:
    std::shared_ptr<CompileActivityTracker> activity_;
    std::mutex mutex_;
    std::condition_variable condition_;
    bool stopping_ = false;
    std::thread worker_;
};

std::vector<std::uint8_t> ReadFile(const std::filesystem::path& path) {
    CheckRegular(path);
    std::ifstream file(path, std::ios::binary);
    if (!file) throw std::runtime_error("cannot read " + path.filename().string());
    return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(file), {});
}

void WriteFile(const std::filesystem::path& path, std::span<const std::uint8_t> bytes) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!file.flush()) throw std::runtime_error("cannot write " + path.filename().string());
}

std::uint64_t Read64(std::span<const std::uint8_t> bytes, std::size_t offset) {
    if (offset > bytes.size() || bytes.size() - offset < 8) throw std::runtime_error("truncated ELF field");
    std::uint64_t value = 0;
    for (int index = 7; index >= 0; --index) value = (value << 8) | bytes[offset + static_cast<std::size_t>(index)];
    return value;
}

std::uint64_t Entry(std::span<const std::uint8_t> elf) {
    if (elf.size() < 64 || elf[0] != 0x7f || elf[1] != 'E' || elf[2] != 'L' || elf[3] != 'F' || elf[4] != 2)
        throw std::runtime_error("the unwrapped executable is not a 64-bit ELF");
    return Read64(elf, 24);
}

std::uint64_t LowestLoad(std::span<const std::uint8_t> elf) {
    Entry(elf);
    const auto table = Read64(elf, 32);
    const std::size_t size = static_cast<std::size_t>(elf[54] | elf[55] << 8);
    const std::size_t count = static_cast<std::size_t>(elf[56] | elf[57] << 8);
    std::optional<std::uint64_t> low;
    for (std::size_t index = 0; index < count; ++index) {
        const auto offset = static_cast<std::size_t>(table) + index * size;
        if (offset + 24 > elf.size()) throw std::runtime_error("truncated program header");
        const auto type = std::uint32_t(elf[offset]) | std::uint32_t(elf[offset + 1]) << 8 | std::uint32_t(elf[offset + 2]) << 16 |
                          std::uint32_t(elf[offset + 3]) << 24;
        const auto address = Read64(elf, offset + 16);
        if (type == 1 && (!low || address < *low)) low = address;
    }
    return low.value_or(0);
}

}

std::string JsonText(const std::string& text, std::size_t& cursor) {
    std::string value;
    for (++cursor; cursor < text.size(); ++cursor) {
        const char character = text[cursor];
        if (character == '"') return value;
        if (character != '\\') {
            value += character;
            continue;
        }
        if (++cursor >= text.size()) break;
        const char escaped = text[cursor];
        if (escaped == 'n') value += '\n';
        else if (escaped == 't') value += '\t';
        else if (escaped == 'r') value += '\r';
        else if (escaped == 'b') value += '\b';
        else if (escaped == 'f') value += '\f';
        else if (escaped == 'u' && cursor + 4 < text.size()) {
            const auto code = static_cast<unsigned>(std::stoul(text.substr(cursor + 1, 4), nullptr, 16));
            cursor += 4;
            if (code < 0x80) {
                value += static_cast<char>(code);
            } else if (code < 0x800) {
                value += static_cast<char>(0xC0 | (code >> 6));
                value += static_cast<char>(0x80 | (code & 0x3F));
            } else {
                value += static_cast<char>(0xE0 | (code >> 12));
                value += static_cast<char>(0x80 | ((code >> 6) & 0x3F));
                value += static_cast<char>(0x80 | (code & 0x3F));
            }
        } else value += escaped;
    }
    return {};
}

std::string JsonValueAfter(const std::string& text, const std::string& key, std::size_t from) {
    const auto found = text.find("\"" + key + "\"", from);
    if (found == std::string::npos) return {};
    auto cursor = text.find_first_not_of(" \t\r\n", found + key.size() + 2);
    if (cursor == std::string::npos || text[cursor] != ':') return {};
    cursor = text.find_first_not_of(" \t\r\n", cursor + 1);
    if (cursor == std::string::npos || text[cursor] != '"') return {};
    return JsonText(text, cursor);
}

std::string TitleId(const std::filesystem::path& game) {
    const auto parameters = game / "sce_sys" / "param.json";
    std::error_code error;
    if (std::filesystem::is_regular_file(parameters, error)) {
        const auto bytes = ReadFile(parameters);
        const std::string text(bytes.begin(), bytes.end());
        const auto key = text.find("\"titleId\"");
        if (key != std::string::npos) {
            auto cursor = text.find_first_not_of(" \t\r\n", key + 9);
            if (cursor != std::string::npos && text[cursor] == ':') {
                cursor = text.find_first_not_of(" \t\r\n", cursor + 1);
                if (cursor != std::string::npos && text[cursor] == '"') {
                    const auto end = text.find('"', cursor + 1);
                    const auto value = end == std::string::npos ? std::string() : text.substr(cursor + 1, end - cursor - 1);
                    if (!value.empty() && value.find_first_not_of("ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") == std::string::npos) return value;
                }
            }
        }
    }
    auto name = game.filename().string();
    if (name.empty()) name = game.parent_path().filename().string();
    return name;
}

std::string TitleName(const std::filesystem::path& game) {
    const auto parameters = game / "sce_sys" / "param.json";
    std::error_code error;
    if (std::filesystem::is_regular_file(parameters, error)) {
        try {
            const auto bytes = ReadFile(parameters);
            const std::string text(bytes.begin(), bytes.end());
            const auto language = JsonValueAfter(text, "defaultLanguage", 0);
            if (!language.empty()) {
                const auto section = text.find("\"" + language + "\"", text.find("\"localizedParameters\""));
                if (section != std::string::npos) {
                    const auto name = JsonValueAfter(text, "titleName", section);
                    if (!name.empty()) return name;
                }
            }
            const auto name = JsonValueAfter(text, "titleName", 0);
            if (!name.empty()) return name;
        } catch (const std::exception&) {
        }
    }
    auto name = game.filename().string();
    if (name.empty()) name = game.parent_path().filename().string();
    return name;
}

ConvertReport ConvertGame(const std::filesystem::path& game, const std::filesystem::path& baseIpa, const std::filesystem::path& work,
                          const std::filesystem::path& outputIpa, const std::filesystem::path& outputZip,
                          const std::vector<RxToolchain::VirtualFile>& headers, const ConvertOptions& options,
                          const Reporter& report, const std::atomic_bool* cancelled) {
    if (!std::filesystem::create_directory(work)) throw std::runtime_error("work directory already exists");
    const auto root = std::filesystem::absolute(work).lexically_normal();
    ConvertReport result;
    const auto say = [&](const std::string& message) { if (report) report(message); };
    const auto stage = [&](const char* name, auto&& body) {
        WaitWhilePaused(options.paused, cancelled, report);
        say(std::string(name) + "...");
        const auto start = Clock::now();
        body();
        WaitWhilePaused(options.paused, cancelled, report);
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        result.stages.push_back({name, seconds});
        say(std::string(name) + " done in " + Seconds(seconds) + " s");
    };
    result.titleId = TitleId(game);
    result.title = TitleName(game);
    say("title " + result.titleId + " (" + result.title + ")");

    std::vector<std::string> baseFrameworks;
    const auto base = root / "base.ipa";
    stage("base", [&] {
        CopyBase(baseIpa, base);
        const auto inspected = RxIpa::InspectBase(base, options.executableName, RxIpa::GameArtifactStreamLimits());
        baseFrameworks = inspected.frameworks;
        say("base " + baseIpa.filename().string() + ": " + std::to_string(baseFrameworks.size()) + " frameworks" +
            (inspected.hasGameLibrary ? ", its Game.dylib will be replaced" : ""));
    });

    std::vector<std::uint8_t> elf;
    std::uint64_t guestEntryOffset = 0;
    stage("unwrap", [&] {
        std::error_code error;
        const auto inputBytes = std::filesystem::file_size(game / "eboot.bin", error);
        if (error) throw std::runtime_error("cannot stat eboot.bin: " + error.message());
        say("unwrap input executable bytes " + std::to_string(inputBytes));
        elf = UnwrapSelf(ReadFile(game / "eboot.bin"), "eboot.bin");
        guestEntryOffset = Entry(elf);
        say("unwrapped ELF bytes " + std::to_string(elf.size()));
        std::filesystem::create_directories(root / "source" / "sce_module");
        WriteFile(root / "source" / "eboot.elf", elf);
    });

    std::vector<std::uint8_t> application;
    std::uint64_t guestEntry = 0;
    result.application = root / "app.elf";
    stage("relink", [&] {
        Relinker::ConversionInput input;
        input.Executable = std::move(elf);
        input.InputPath = root / "source" / "eboot.elf";
        input.OutputPath = result.application;
        input.ModuleRoot = root / "source";
        Relinker::ConversionOptions relink;
        relink.TargetName = "eboot.elf";
        RelinkProgress progress(report);
        application = Relinker::Conversion(progress).Convert(std::move(input), relink).Executable;
        WriteFile(result.application, application);
        const auto lowestLoad = LowestLoad(application);
        if (guestEntryOffset > UINT64_MAX - lowestLoad) throw std::runtime_error("relinked ELF entry address overflows");
        guestEntry = lowestLoad + guestEntryOffset;
        say("relinked executable bytes " + std::to_string(application.size()));
        std::vector<std::uint8_t>().swap(application);
    });

    const auto translated = root / "translated";
    std::map<std::string, rx::PartComplexity> complexities;
    stage("translate", [&] {
        std::error_code error;
        const auto appBytes = std::filesystem::file_size(result.application, error);
        if (error) throw std::runtime_error("cannot stat relinked executable: " + error.message());
        say("translation input ELF bytes " + std::to_string(appBytes));
        say("translation stage loading ELF image");
        const auto image = rx::ElfImage::Load(result.application);
        const auto segments = image.Segments().size();
        say("ELF image loaded: file bytes " + std::to_string(image.FileBytes()) + ", file-backed PT_LOAD bytes " + std::to_string(image.MappedBytes()) +
            ", mapped virtual span bytes " + std::to_string(image.MappedSpanBytes()) + ", executable segment memory bytes " +
            std::to_string(image.ExecutableBytes()) + ", load segments " + std::to_string(segments) +
            ", symbol functions " + std::to_string(image.Functions().size()));
        say("translation stage discovering direct-call functions");
        const auto functions = rx::DiscoverFunctions(image, image.Functions(), [&](std::string_view checkpoint) {
            WaitWhilePaused(options.paused, cancelled, report);
            say("translation checkpoint: " + std::string(checkpoint));
        });
        say("function discovery complete: " + std::to_string(functions.size()) + " functions");
        const auto parts = options.parts ? options.parts : std::max<std::size_t>(32, static_cast<std::size_t>(options.jobs) * 4);
        const auto targetPartBytes = options.parts ? 0 : TranslationUnitTargetBytes;
        say("translation stage reading relocation metadata and resolving jump imports without materializing a guest image copy");
        std::vector<std::uint64_t> pointers;
        const auto jumps = rx::ReadJumpImports(result.application, [&](std::uint64_t address) {
            if (image.IsExecutable(address)) pointers.push_back(address);
        });
        std::sort(pointers.begin(), pointers.end());
        pointers.erase(std::unique(pointers.begin(), pointers.end()), pointers.end());
        say("jump imports discovered: " + std::to_string(jumps.size()));
        const rx::TranslationTarget target{PhoneApplicationAreaEnd};
        say("translation stage sizing and streaming generated C++" +
            std::string(targetPartBytes ? "; target source unit " + std::to_string(targetPartBytes) + " bytes, complete guest functions remain indivisible" : ""));
        auto translation = rx::TranslateSplitToDirectory(image, functions, parts, jumps, translated, [&](std::string_view checkpoint) {
            WaitWhilePaused(options.paused, cancelled, report);
            say("translation checkpoint: " + std::string(checkpoint));
        }, targetPartBytes, target);
        say("translation stage recovering call targets and code pointers the function table lacks");
        const auto entries = rx::DiscoverEntries(image, functions, pointers, [&](std::string_view checkpoint) {
            WaitWhilePaused(options.paused, cancelled, report);
            say("translation checkpoint: " + std::string(checkpoint));
        });
        auto recovered = rx::TranslateEntriesToDirectory(image, functions, entries, jumps, translated, targetPartBytes, target);
        std::string addresses;
        for (std::size_t index = 0; index < entries.size() && index < 8; ++index) addresses += (index ? ", " : "") + std::format("{:#x}", entries[index].address);
        if (entries.size() > 8) addresses += ", …";
        say("recovered entries: " + std::to_string(entries.size()) + (entries.empty() ? "" : " (" + addresses + ")") + ", " +
            std::to_string(recovered.instructions) + " instructions, " + std::to_string(recovered.generatedSourceBytes) +
            " generated source bytes in " + std::to_string(recovered.partComplexity.size()) + " separate files; existing translated files are unchanged");
        result.recoveredEntries = entries.size();
        auto moved = std::move(translation.movedAreaEnds);
        moved.insert(moved.end(), recovered.movedAreaEnds.begin(), recovered.movedAreaEnds.end());
        std::string limits;
        for (const auto address : moved) limits += std::format("{}{:#x}", limits.empty() ? " at " : ", ", address);
        say(std::format("console address limit {:#x} moved to {:#x} in {} instructions{}", rx::ConsoleApplicationAreaEnd, PhoneApplicationAreaEnd, moved.size(), limits));
        AddCount(translation.instructions, recovered.instructions);
        AddCount(translation.unsupportedInstructions, recovered.unsupportedInstructions);
        AddCount(translation.generatedSourceBytes, recovered.generatedSourceBytes);
        translation.largestFunctionSourceBytes = std::max(translation.largestFunctionSourceBytes, recovered.largestFunctionSourceBytes);
        translation.largestCompilationUnitBytes = std::max(translation.largestCompilationUnitBytes, recovered.largestCompilationUnitBytes);
        translation.partComplexity.merge(recovered.partComplexity);
        complexities = std::move(translation.partComplexity);
        result.functions = translation.functions;
        result.instructions = translation.instructions;
        result.untranslated = translation.unsupportedInstructions;
        result.generatedSourceBytes = translation.generatedSourceBytes;
        result.largestTranslationUnitBytes = translation.largestCompilationUnitBytes;
        say("translation complete: " + std::to_string(result.functions) + " functions, " + std::to_string(result.instructions) +
            " instructions, " + std::to_string(translation.generatedSourceBytes) + " generated source bytes, largest function " +
            std::to_string(translation.largestFunctionSourceBytes) + " bytes, largest compilation unit " +
            std::to_string(translation.largestCompilationUnitBytes) + " bytes");
        say("translated " + std::to_string(result.functions) + " functions, " + std::to_string(result.instructions) + " instructions");
    });

    const auto imageDirectory = root / "image";
    stage("image", [&] {
        rx::WriteGuestImageFromFile(result.application, imageDirectory, rx::ObjectFormat::MachO, guestEntry);
    });

    const auto objects = root / "objects";
    stage("compile", [&] {
        std::vector<std::filesystem::path> sources;
        for (const auto& entry : std::filesystem::directory_iterator(translated))
            if (entry.path().extension() == ".cpp") sources.push_back(entry.path());
        std::stable_sort(sources.begin(), sources.end(), [](const auto& left, const auto& right) {
            const auto leftSize = std::filesystem::file_size(left);
            const auto rightSize = std::filesystem::file_size(right);
            return leftSize != rightSize ? leftSize > rightSize : left < right;
        });
        sources.push_back(imageDirectory / "Image.cpp");
        std::filesystem::create_directory(objects);
        std::vector<CompilerLoad> loads;
        std::uint64_t sourceBytes = 0;
        std::uint64_t largestSourceBytes = 0;
        for (const auto& source : sources) {
            std::error_code error;
            const auto fileBytes = std::filesystem::file_size(source, error);
            if (error) throw std::runtime_error("cannot measure generated compilation-unit size " + source.filename().string() + ": " + error.message());
            const auto bytes = rx::CheckedSizeToUint64(fileBytes, "generated compilation-unit size");
            if (bytes > UINT64_MAX - sourceBytes) throw std::overflow_error("total generated compilation-unit size exceeds 64-bit range");
            const auto& complexity = complexities[source.filename().string()];
            loads.push_back({bytes, complexity.instructions, complexity.labels, complexity.largestFunction});
            sourceBytes += bytes;
            largestSourceBytes = std::max(largestSourceBytes, bytes);
        }
        say("compilation units " + std::to_string(sources.size()) + ", total generated source bytes " + std::to_string(sourceBytes) +
            ", largest unit " + std::to_string(largestSourceBytes) + " bytes, requested compiler workers " + std::to_string(options.jobs));
        std::error_code storageError;
        const auto storage = std::filesystem::space(root, storageError);
        if (storageError) {
            say("native compilation storage check unavailable: " + storageError.message());
        } else {
            const auto availableBytes = rx::CheckedSizeToUint64(storage.available, "available free storage");
            say("native compilation free storage " + std::to_string(storage.available) + " bytes; large generated-source workloads retain a " +
                std::to_string(LargeSourceFreeStorageReserveBytes) + " byte minimum reserve (not an output-size estimate)");
            if (!LargeCompilationHasStorageHeadroom(sourceBytes, true, availableBytes))
                throw std::runtime_error("native compilation stopped before compiler work: generated source is at least 1 GiB and free storage is below the 1 GiB safety reserve");
        }
        std::vector<std::vector<std::string>> all;
        std::vector<std::filesystem::path> outputs;
        for (const auto& source : sources) {
            outputs.push_back(objects / (source.stem().string() + ".o"));
            all.push_back(RxToolchain::GameCompileArguments(source, outputs.back(), translated, loads[all.size()].Compact()));
        }
        CompilerLoad assembly;
        assembly.assembly = true;
        for (const auto& entry : std::filesystem::directory_iterator(imageDirectory)) {
            if (entry.path().extension() != ".bin") continue;
            const auto bytes = rx::CheckedSizeToUint64(entry.file_size(), "image binary");
            if (bytes > UINT64_MAX - assembly.bytes) throw std::overflow_error("image byte count overflow");
            assembly.bytes += bytes;
        }
        loads.push_back(assembly);
        outputs.push_back(objects / "Image_s.o");
        all.push_back(RxToolchain::GameAssembleArguments(imageDirectory / "Image.s", outputs.back(), imageDirectory));
        result.sources = all.size();
        const auto cache = options.cache.empty() ? std::filesystem::path() : options.cache / result.titleId;
        const RxConvert::ObjectDigest objectDigest = [](const std::filesystem::path& path) { return RxIpa::FileSha256(path); };
        std::vector<std::string> keys(all.size());
        if (!cache.empty()) {
            std::filesystem::create_directories(cache);
            RxIpa::Sha256 shared;
            Add(shared, "recompilex-object-cache 1\n" + RxToolchain::CompilerVersion() + "\n");
            for (const auto& header : headers) Add(shared, header.path + "\n" + std::to_string(header.contents.size()) + "\n" + header.contents);
            std::vector<std::filesystem::path> included;
            for (const auto& entry : std::filesystem::directory_iterator(translated))
                if (entry.path().extension() != ".cpp") included.push_back(entry.path());
            std::sort(included.begin(), included.end());
            for (const auto& file : included) {
                Add(shared, file.filename().string() + "\n" + std::to_string(std::filesystem::file_size(file)) + "\n");
                Add(shared, RxIpa::FileSha256(file) + "\n");
            }
            const auto common = shared.HexDigest();
            for (std::size_t index = 0; index + 1 < all.size(); ++index) {
                RxIpa::Sha256 key;
                CheckCancelled(cancelled);
                Add(key, ObjectKeyMaterial(common, RxIpa::FileSha256(sources[index]), all[index], root));
                keys[index] = key.HexDigest();
            }
        }
        std::vector<std::vector<std::string>> commands;
        std::vector<std::size_t> positions;
        CompilePreflight preflight;
        const auto releaseSource = [&](std::size_t position) {
            if (!options.releaseCachedSources || position >= sources.size() || sources[position].parent_path() != translated) return;
            std::error_code error;
            std::filesystem::remove(sources[position], error);
            if (error) say("warning: temporary source cleanup failed for " + sources[position].filename().string());
        };
        for (std::size_t index = 0; index < all.size(); ++index) {
            CheckCancelled(cancelled);
            const auto cacheStem = keys[index].empty() ? std::filesystem::path() : cache / (keys[index] + ".verified");
            const auto cached = cacheStem.empty() ? std::filesystem::path() : std::filesystem::path(cacheStem.string() + ".o");
            const auto cachedDigest = cacheStem.empty() ? std::filesystem::path() : std::filesystem::path(cacheStem.string() + ".sha256");
            const auto validation = cached.empty()
                ? CachedObjectInspection{false, "image assembly is not part of the existing object cache identity"}
                : InspectCachedObject(cached, cachedDigest, objectDigest);
            if (validation.valid) {
                std::error_code linkError;
                if (options.releaseCachedSources) std::filesystem::create_hard_link(cached, outputs[index], linkError);
                if (!options.releaseCachedSources || linkError) std::filesystem::copy_file(cached, outputs[index]);
                releaseSource(index);
                ++result.reused;
                ++preflight.verifiedHits;
                continue;
            }
            const bool assemblyUnit = loads[index].assembly;
            const auto sourceName = assemblyUnit ? std::string("Image.s") : sources[index].filename().string();
            preflight.misses.push_back({sourceName, cache.empty() ? "no cache configured" : validation.reason,
                                        loads[index].bytes, loads[index].instructions, loads[index].largestFunction, assemblyUnit});
            if (loads[index].bytes > UINT64_MAX - preflight.uncachedSourceBytes)
                throw std::overflow_error("uncached compiler source size exceeds 64-bit range");
            preflight.uncachedSourceBytes += loads[index].bytes;
            if (!assemblyUnit) {
                if (loads[index].bytes > UINT64_MAX - preflight.uncachedCppSourceBytes)
                    throw std::overflow_error("uncached C++ source size exceeds 64-bit range");
                preflight.uncachedCppSourceBytes += loads[index].bytes;
            }
            commands.push_back(all[index]);
            positions.push_back(index);
        }
        preflight.substantial = RequiresCompilationAuthorization(preflight);
        say("cache preflight: " + std::to_string(preflight.verifiedHits) + " verified hits, " +
            std::to_string(preflight.misses.size()) + " misses, " + std::to_string(preflight.uncachedSourceBytes) +
            " uncached source bytes, " + std::to_string(preflight.uncachedCppSourceBytes) + " C++ bytes, substantial=" +
            (preflight.substantial ? "yes" : "no"));
        for (const auto& miss : preflight.misses)
            say("cache miss: " + miss.source + ", bytes=" + std::to_string(miss.sourceBytes) + ", reason=" + miss.reason);
        if (preflight.substantial) {
            if (!options.authorizeCompilation)
                throw std::runtime_error("substantial native compilation requires explicit caller authorization; no compiler job was started");
            if (!options.authorizeCompilation(preflight))
                throw std::runtime_error("substantial native compilation was declined; no compiler job was started");
            say("user authorized substantial native compilation after cache preflight");
        }
        if (result.reused)
            say("reusing " + std::to_string(result.reused) + " of " + std::to_string(all.size()) + " compiled files from an earlier conversion of this game");
        std::optional<std::uint64_t> startingAvailableMemory;
        try {
            if (options.availableProcessMemory) startingAvailableMemory = options.availableProcessMemory();
        } catch (...) {
            say("native compilation available-process-memory query failed; the first worker will be admitted conservatively and later queries will be retried");
        }
        const auto workerLimit = std::clamp(options.jobs, 1u, 3u);
        std::atomic_bool warmed = false;
        say("native compilation starting: " + std::to_string(commands.size()) + " cache misses, " + std::to_string(result.reused) +
            " cached objects, requested worker upper bound " + std::to_string(std::max(1u, options.jobs)) +
            ", adaptive cap " + std::to_string(workerLimit) + ", first job serialized" +
            ", initial available process memory " +
            (startingAvailableMemory ? std::to_string(*startingAvailableMemory) + " bytes" : "unavailable"));
        std::mutex saving;
        std::size_t done = 0;
        auto activity = std::make_shared<CompileActivityTracker>(all.size(), result.reused);
        CompileResourceSampler resourceSampler(report, activity);
        const auto results = RxToolchain::CompileAll(commands, headers, workerLimit, cancelled,
            [&](std::size_t index, const RxToolchain::Result& compiled) {
                const auto position = positions[index];
                std::lock_guard lock(saving);
                ++done;
                if (compiled.success && !keys[position].empty()) {
                    const auto stem = cache / (keys[position] + ".verified");
                    if (!PublishCachedObject(outputs[position], stem.string() + ".o", stem.string() + ".sha256", objectDigest))
                        say("warning: compiled object cache publication failed for " + outputs[position].filename().string() +
                            "; this object will be recompiled next time");
                    else releaseSource(position);
                }
                if (compiled.success) warmed = true;
                say("compiled " + std::to_string(done + result.reused) + "/" + std::to_string(all.size()) + " " +
                    std::filesystem::path(all[position][all[position].size() - 3]).filename().string() + (compiled.success ? "" : " FAILED"));
            },
            [&](const RxToolchain::CompileEvent& event) {
                if (!event.phase.empty()) {
                    activity->Phase(event.index, event.phase);
                    const auto prefix = loads[positions[event.index]].Exclusive() ? "exclusive compiler phase: " : "compiler phase: ";
                    say(prefix + event.sourceName + " +" + Seconds(event.elapsedSeconds) + " s " + event.phase);
                    return;
                }
                const bool accepted = event.started ? activity->Start(event.index) : activity->Finish(event.index);
                const auto snapshot = activity->Snapshot();
                if (event.started) {
                    std::string sourceBytes = event.sourceBytesKnown ? std::to_string(event.sourceBytes) : "unavailable";
                    std::string availableMemory = event.availableMemoryKnown ? std::to_string(event.availableMemoryBytes) : "unavailable";
                    const auto type = std::filesystem::path(event.sourceName).extension() == ".s" ? "assembly" : "C++";
                    const auto& load = loads[positions[event.index]];
                    const auto config = std::string("arm64-apple-ios18.0 ") +
                        (std::string_view(type) == "assembly"
                            ? "clang -c -I<image-dir>"
                            : std::string("clang++ -std=c++20 -w ") + (load.Compact() ? "-O0 -DRX_COMPACT_ARITHMETIC" : "-O1") + " -ffp-contract=off -fPIC -mcpu=apple-a12 -nostdinc -nostdinc++ -DRX_FREESTANDING -I/recompilex/include -I<generated-dir> -c");
                    say("compiler job started: id=" + std::to_string(event.index + 1) + "/" + std::to_string(event.total) +
                        ", unit=" + event.sourceName + ", type=" + type + ", sourceBytes=" + sourceBytes +
                        ", availableProcessMemoryAtAdmission=" + availableMemory +
                        ", cache=miss, activeWorkers=" + std::to_string(snapshot.active) + "/" + std::to_string(event.workerLimit) +
                        ", instructions=" + std::to_string(load.instructions) + ", labels=" + std::to_string(load.labels) +
                        ", largestFunctionBytes=" + std::to_string(load.largestFunction) + ", config=" + config + (accepted ? "" : ", activityEvent=invalid"));
                } else {
                    const auto objectBytes = event.objectBytesKnown ? std::to_string(event.objectBytes) : "unavailable";
                    std::string availableMemory = event.availableMemoryKnown ? std::to_string(event.availableMemoryBytes) : "unavailable";
                    say("compiler job finished: id=" + std::to_string(event.index + 1) + "/" + std::to_string(event.total) +
                        ", unit=" + event.sourceName + ", success=" + (event.success ? "yes" : "no") +
                        ", elapsedSeconds=" + Seconds(event.elapsedSeconds) + ", objectBytes=" + objectBytes +
                        ", availableProcessMemoryAtAdmission=" + availableMemory +
                        ", activeWorkers=" + std::to_string(snapshot.active) + ", completed=" + std::to_string(snapshot.completed) +
                        "/" + std::to_string(snapshot.total) + (accepted ? "" : ", activityEvent=invalid"));
                }
            },
            [&](std::size_t next, std::span<const std::size_t> active) {
                WaitWhilePaused(options.paused, cancelled, report);
                std::optional<std::uint64_t> available;
                try {
                    if (options.availableProcessMemory) available = options.availableProcessMemory();
                } catch (...) {
                    available.reset();
                }
                const auto& candidate = loads[positions[next]];
                bool exclusive = candidate.Exclusive();
                auto pending = candidate.bytes;
                for (const auto index : active) {
                    const auto& running = loads[positions[index]];
                    exclusive |= running.Exclusive();
                    if (running.bytes > UINT64_MAX - pending) throw std::overflow_error("pending compiler storage overflow");
                    pending += running.bytes;
                }
                auto limit = CompilerWorkerLimit(workerLimit, exclusive, warmed.load(), available);
                if (active.size() < limit && sourceBytes >= LargeSourceBytes) {
                    std::error_code error;
                    const auto space = std::filesystem::space(root, error);
                    if (!error && !CompilerStorageReady(rx::CheckedSizeToUint64(space.available, "compiler free space"), pending)) {
                        if (active.empty()) throw std::runtime_error("insufficient compiler storage: free space for objects and cache, then resume");
                        limit = 1;
                    }
                    if (active.empty() && available && *available < 512 * MiB)
                        throw std::runtime_error("less than 512 MiB process headroom before compiler admission: close other applications and retry");
                }
                return RxToolchain::CompileAdmissionDecision{limit, available.value_or(0), available.has_value()};
            });
        CheckCancelled(cancelled);
        for (std::size_t index = 0; index < results.size(); ++index)
            if (!results[index].success)
                throw std::runtime_error("compiling " + std::filesystem::path(all[positions[index]][all[positions[index]].size() - 3]).filename().string() +
                                         " failed:\n" + results[index].diagnostics);
        for (const auto& object : outputs) {
            if (!IsArm64MachObject(object))
                throw std::runtime_error("compiler output is not a structurally valid arm64 MH_OBJECT: " + object.filename().string());
            std::error_code error;
            const auto fileBytes = std::filesystem::file_size(object, error);
            if (error) throw std::runtime_error("cannot measure compiled object size " + object.filename().string() + ": " + error.message());
            const auto bytes = rx::CheckedSizeToUint64(fileBytes, "compiled object size");
            if (bytes > UINT64_MAX - result.objectBytes) throw std::overflow_error("total compiled object size exceeds 64-bit range");
            result.objectBytes += bytes;
        }
        say("native compilation complete: " + std::to_string(result.objectBytes) + " object bytes");
    });

    std::vector<std::filesystem::path> objectFiles;
    stage("link inputs", [&] {
        for (const auto& entry : std::filesystem::directory_iterator(objects)) objectFiles.push_back(entry.path());
        std::sort(objectFiles.begin(), objectFiles.end());
        say("link input objects: " + std::to_string(objectFiles.size()) + " files, " + std::to_string(result.objectBytes) + " bytes");
        result.link = RxIpa::WriteLinkInputs(base, options.executableName, objectFiles, result.application, root / "link", {},
                                             RxIpa::DeviceSystemLookup());
        if (!result.link.missingSource.empty()) {
            const auto object = objects / "MissingImports_s.o";
            const auto assembled = RxToolchain::Compile(RxToolchain::GameAssembleArguments(root / "link" / result.link.missingSource, object, root / "link"), headers);
            if (!assembled.success) throw std::runtime_error("assembling the missing imports failed:\n" + assembled.diagnostics);
            objectFiles.push_back(object);
            std::string names;
            for (std::size_t index = 0; index < result.link.plan.missing.size() && index < 8; ++index)
                names += (index ? ", " : "") + result.link.plan.missing[index].substr(1);
            if (result.link.plan.missing.size() > 8) names += ", …";
            say(std::to_string(result.link.plan.missing.size()) + " imports no library provides yet (" + names +
                "); the game stops with the import's name if it calls one");
        }
    });

    result.gameLibrary = root / "Game.dylib";
    stage("link", [&] {
        std::error_code error;
        const auto space = std::filesystem::space(root, error);
        if (result.generatedSourceBytes >= LargeSourceBytes && !error &&
            !CompilerStorageReady(rx::CheckedSizeToUint64(space.available, "link free space"), result.objectBytes))
            throw std::runtime_error("insufficient link storage: free space for native output and packaging, then resume");
        std::vector<std::filesystem::path> inputs;
        for (const auto& file : result.link.files) inputs.push_back(root / "link" / file);
        const auto linked = RxToolchain::Link(RxToolchain::GameLinkArguments(objectFiles, inputs, result.gameLibrary));
        if (!linked.success) throw std::runtime_error("linking failed:\n" + linked.diagnostics);
    });

    if (!options.recoveryDocuments.empty()) {
        stage("preserve linked output", [&] {
            if (options.recoveryIdentifier.empty()) throw std::runtime_error("linked output recovery identifier is missing");
            std::error_code libraryError;
            const auto libraryBytes = std::filesystem::file_size(result.gameLibrary, libraryError);
            if (libraryError) throw std::runtime_error("cannot measure linked game library before recovery validation: " + libraryError.message());
            const auto checkedLibraryBytes = rx::CheckedSizeToUint64(libraryBytes, "linked game library size");
            say("linked output size before recovery validation: " + std::to_string(checkedLibraryBytes) + " bytes; recovery will inspect, hash and copy it in bounded chunks...");
            auto recoveryLimits = RxIpa::GameArtifactStreamLimits();
            recoveryLimits.cancelled = cancelled;
            const auto saved = PersistLinkedGame(options.recoveryDocuments, options.recoveryIdentifier, result.gameLibrary, base,
                options.executableName, result.titleId, result.title, baseFrameworks, recoveryLimits,
                [&](std::string_view checkpoint) { say(std::string(checkpoint)); });
            result.linkedRecovery = saved.library;
            say("validated linked library retained for package-only retry: Documents/RecompileX-Linked/" +
                options.recoveryIdentifier + "/Game.dylib, " +
                std::to_string(saved.bytes) + " bytes, SHA-256 " + saved.sha256 + ", base IPA SHA-256 recorded in " +
                saved.manifest.filename().string());
        });
    }

    stage("package", [&] {
        RxIpa::PackageOptions package;
        package.game = {result.titleId, result.title};
        package.playerUpdate = options.playerUpdate;
        auto packageLimits = RxIpa::GameArtifactStreamLimits();
        packageLimits.cancelled = cancelled;
        auto lastPackageProgress = Clock::now() - std::chrono::seconds(1);
        packageLimits.progress = [&](std::uint64_t done, std::uint64_t total) {
            WaitWhilePaused(options.paused, cancelled, report);
            const auto now = Clock::now();
            if (done == total || now - lastPackageProgress >= std::chrono::seconds(1)) {
                lastPackageProgress = now;
                say("package progress: " + std::to_string(done) + "/" + std::to_string(total) + " bytes");
            }
        };
        std::error_code libraryError;
        const auto libraryBytes = std::filesystem::file_size(result.gameLibrary, libraryError);
        if (libraryError) throw std::runtime_error("cannot measure linked game library before packaging: " + libraryError.message());
        say("linked game library: " + std::to_string(libraryBytes) + " bytes; package member ceiling " +
            std::to_string(packageLimits.entryBytes) + " bytes, expanded IPA ceiling " +
            std::to_string(packageLimits.expandedBytes) + " bytes, ZIP32 archive ceiling " +
            std::to_string(packageLimits.archiveBytes) + " bytes");
        result.package = RxIpa::PackageGame(base, result.gameLibrary, outputIpa, options.executableName, package, packageLimits);
        if (result.package.libraryLayout) {
            std::string games;
            for (const auto& game : result.package.games) games += (games.empty() ? "" : ", ") + game;
            say(std::string("player library") + (result.package.playerUpdated ? " (player updated)" : "") + ": " + games);
        } else {
            say("player holds one game in Game.dylib");
        }
        result.stored = RxIpa::WrapStored(outputIpa, "RecompileX-" + result.titleId + ".ipa", outputZip, packageLimits);
        say("verified package sizes: Game.dylib " + std::to_string(result.package.library.bytes) +
            " bytes, IPA " + std::to_string(result.package.ipaBytes) + " bytes, LiveContainer ZIP " +
            std::to_string(result.stored.bytes) + " bytes");
        result.ipa = outputIpa;
        result.zip = outputZip;
    });
    return result;
}

}
