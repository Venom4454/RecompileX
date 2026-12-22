#include "CheckedSize.hpp"
#include "Convert.hpp"
#include "ElfImage.hpp"
#include "GuestImage.hpp"
#include "SelfUnwrap.hpp"
#include "Translator.hpp"
#include <relinker/pipeline/Conversion.hpp>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <mutex>
#include <set>
#include <optional>
#include <stdexcept>
#include <string_view>
#include <system_error>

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

void Add(RxIpa::Sha256& hash, const std::string& text) {
    hash.Update(std::span<const std::uint8_t>(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

std::string Relative(const std::string& argument, const std::filesystem::path& root) {
    const auto prefix = root.string();
    auto text = argument;
    for (auto at = text.find(prefix); at != std::string::npos; at = text.find(prefix, at + 1)) text.replace(at, prefix.size(), "@");
    return text;
}

std::string Seconds(double seconds) {
    char text[32];
    std::snprintf(text, sizeof text, "%.1f", seconds);
    return text;
}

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
        CheckCancelled(cancelled);
        say(std::string(name) + "...");
        const auto start = Clock::now();
        body();
        const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
        result.stages.push_back({name, seconds});
        say(std::string(name) + " done in " + Seconds(seconds) + " s");
    };
    result.titleId = TitleId(game);
    result.title = TitleName(game);
    say("title " + result.titleId + " (" + result.title + ")");

    const auto base = root / "base.ipa";
    stage("base", [&] {
        CopyBase(baseIpa, base);
        const auto inspected = RxIpa::InspectBase(base, options.executableName);
        say("base " + baseIpa.filename().string() + ": " + std::to_string(inspected.frameworks.size()) + " frameworks" +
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
            CheckCancelled(cancelled);
            say("translation checkpoint: " + std::string(checkpoint));
        });
        say("function discovery complete: " + std::to_string(functions.size()) + " functions");
        const auto parts = options.parts ? options.parts : std::max<std::size_t>(32, static_cast<std::size_t>(options.jobs) * 4);
        say("translation stage reading relocation metadata and resolving jump imports without materializing a guest image copy");
        const auto jumps = rx::ReadJumpImports(result.application);
        say("jump imports discovered: " + std::to_string(jumps.size()));
        say("translation stage sizing and streaming generated C++");
        const auto translation = rx::TranslateSplitToDirectory(image, functions, parts, jumps, translated, [&](std::string_view checkpoint) {
            CheckCancelled(cancelled);
            say("translation checkpoint: " + std::string(checkpoint));
        });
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
        std::uint64_t sourceBytes = 0;
        std::uint64_t largestSourceBytes = 0;
        for (const auto& source : sources) {
            std::error_code error;
            const auto fileBytes = std::filesystem::file_size(source, error);
            if (error) throw std::runtime_error("cannot measure generated compilation-unit size " + source.filename().string() + ": " + error.message());
            const auto bytes = rx::CheckedSizeToUint64(fileBytes, "generated compilation-unit size");
            if (bytes > UINT64_MAX - sourceBytes) throw std::overflow_error("total generated compilation-unit size exceeds 64-bit range");
            sourceBytes += bytes;
            largestSourceBytes = std::max(largestSourceBytes, bytes);
        }
        say("compilation units " + std::to_string(sources.size()) + ", total generated source bytes " + std::to_string(sourceBytes) +
            ", largest unit " + std::to_string(largestSourceBytes) + " bytes, requested compiler workers " + std::to_string(options.jobs));
        std::vector<std::vector<std::string>> all;
        std::vector<std::filesystem::path> outputs;
        for (const auto& source : sources) {
            outputs.push_back(objects / (source.stem().string() + ".o"));
            all.push_back(RxToolchain::GameCompileArguments(source, outputs.back(), translated));
        }
        outputs.push_back(objects / "Image_s.o");
        all.push_back(RxToolchain::GameAssembleArguments(imageDirectory / "Image.s", outputs.back(), imageDirectory));
        result.sources = all.size();
        const auto cache = options.cache.empty() ? std::filesystem::path() : options.cache / result.titleId;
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
                Add(key, common + "\n" + RxIpa::FileSha256(sources[index]) + "\n");
                for (const auto& argument : all[index]) Add(key, Relative(argument, root) + "\n");
                keys[index] = key.HexDigest();
            }
        }
        std::vector<std::vector<std::string>> commands;
        std::vector<std::size_t> positions;
        for (std::size_t index = 0; index < all.size(); ++index) {
            const auto cached = keys[index].empty() ? std::filesystem::path() : cache / (keys[index] + ".o");
            std::error_code missing;
            if (!cached.empty() && std::filesystem::is_regular_file(cached, missing) && std::filesystem::file_size(cached, missing) > 0) {
                std::filesystem::copy_file(cached, outputs[index]);
                ++result.reused;
                continue;
            }
            commands.push_back(all[index]);
            positions.push_back(index);
        }
        if (result.reused)
            say("reusing " + std::to_string(result.reused) + " of " + std::to_string(all.size()) + " compiled files from an earlier conversion of this game");
        say("native compilation starting: " + std::to_string(commands.size()) + " cache misses, " + std::to_string(result.reused) +
            " cached objects, at most " + std::to_string(std::max(1u, options.jobs)) + " compiler workers");
        std::mutex saving;
        std::size_t done = 0;
        const auto results = RxToolchain::CompileAll(commands, headers, std::max(1u, options.jobs), cancelled,
            [&](std::size_t index, const RxToolchain::Result& compiled) {
                const auto position = positions[index];
                std::lock_guard lock(saving);
                ++done;
                if (compiled.success && !keys[position].empty()) {
                    const auto part = cache / (keys[position] + ".o.part");
                    std::error_code ignored;
                    std::filesystem::copy_file(outputs[position], part, std::filesystem::copy_options::overwrite_existing, ignored);
                    if (!ignored) std::filesystem::rename(part, cache / (keys[position] + ".o"), ignored);
                    if (ignored) std::filesystem::remove(part, ignored);
                }
                say("compiled " + std::to_string(done + result.reused) + "/" + std::to_string(all.size()) + " " +
                    std::filesystem::path(all[position][all[position].size() - 3]).filename().string() + (compiled.success ? "" : " FAILED"));
            });
        CheckCancelled(cancelled);
        for (std::size_t index = 0; index < results.size(); ++index)
            if (!results[index].success)
                throw std::runtime_error("compiling " + std::filesystem::path(all[positions[index]][all[positions[index]].size() - 3]).filename().string() +
                                         " failed:\n" + results[index].diagnostics);
        for (const auto& object : outputs) {
            std::error_code error;
            const auto fileBytes = std::filesystem::file_size(object, error);
            if (error) throw std::runtime_error("cannot measure compiled object size " + object.filename().string() + ": " + error.message());
            const auto bytes = rx::CheckedSizeToUint64(fileBytes, "compiled object size");
            if (bytes > UINT64_MAX - result.objectBytes) throw std::overflow_error("total compiled object size exceeds 64-bit range");
            result.objectBytes += bytes;
        }
        say("native compilation complete: " + std::to_string(result.objectBytes) + " object bytes");
        if (!cache.empty()) {
            std::set<std::string> used;
            for (const auto& key : keys) if (!key.empty()) used.insert(key + ".o");
            std::error_code ignored;
            for (const auto& entry : std::filesystem::directory_iterator(cache, ignored))
                if (!used.contains(entry.path().filename().string())) std::filesystem::remove(entry.path(), ignored);
        }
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
        std::vector<std::filesystem::path> inputs;
        for (const auto& file : result.link.files) inputs.push_back(root / "link" / file);
        const auto linked = RxToolchain::Link(RxToolchain::GameLinkArguments(objectFiles, inputs, result.gameLibrary));
        if (!linked.success) throw std::runtime_error("linking failed:\n" + linked.diagnostics);
    });

    stage("package", [&] {
        RxIpa::PackageOptions package;
        package.game = {result.titleId, result.title};
        package.playerUpdate = options.playerUpdate;
        result.package = RxIpa::PackageGame(base, result.gameLibrary, outputIpa, options.executableName, package);
        if (result.package.libraryLayout) {
            std::string games;
            for (const auto& game : result.package.games) games += (games.empty() ? "" : ", ") + game;
            say(std::string("player library") + (result.package.playerUpdated ? " (player updated)" : "") + ": " + games);
        } else {
            say("player holds one game in Game.dylib");
        }
        result.stored = RxIpa::WrapStored(outputIpa, "RecompileX-" + result.titleId + ".ipa", outputZip);
        result.ipa = outputIpa;
        result.zip = outputZip;
    });
    return result;
}

}
