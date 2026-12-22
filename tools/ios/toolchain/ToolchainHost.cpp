#include "Toolchain.hpp"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

using Clock = std::chrono::steady_clock;

double Seconds(Clock::time_point start) {
    return std::chrono::duration<double>(Clock::now() - start).count();
}

std::string Json(const std::string& text) {
    std::string quoted = "\"";
    for (const auto character : text) {
        const auto byte = static_cast<unsigned char>(character);
        if (character == '"' || character == '\\') {
            quoted += '\\';
            quoted += character;
        } else if (byte < 0x20) {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\u%04x", byte);
            quoted += escaped;
        } else {
            quoted += character;
        }
    }
    return quoted + '"';
}

int Report(const RxToolchain::Result& result) {
    std::cout << "{\"success\":" << (result.success ? "true" : "false") << ",\"canRunAgain\":" << (result.canRunAgain ? "true" : "false")
              << ",\"diagnostics\":" << Json(result.diagnostics) << "}\n";
    return result.success ? 0 : 1;
}

int Game(char** argv, int argc) {
    const std::filesystem::path rxInclude = argv[2];
    const std::filesystem::path generated = argv[3];
    const std::filesystem::path image = argv[4];
    const std::filesystem::path objects = argv[5];
    const std::filesystem::path output = argv[6];
    const unsigned jobs = static_cast<unsigned>(std::stoul(argv[7]));
    std::vector<std::filesystem::path> inputs(argv + 8, argv + argc);
    if (!std::filesystem::create_directory(objects)) throw std::runtime_error("objects directory already exists");
    std::vector<std::filesystem::path> sources;
    for (const auto& entry : std::filesystem::directory_iterator(generated))
        if (entry.path().extension() == ".cpp") sources.push_back(entry.path());
    std::sort(sources.begin(), sources.end(), [](const auto& left, const auto& right) {
        const auto leftSize = std::filesystem::file_size(left);
        const auto rightSize = std::filesystem::file_size(right);
        return leftSize != rightSize ? leftSize > rightSize : left < right;
    });
    sources.push_back(image / "Image.cpp");
    std::vector<std::vector<std::string>> commands;
    for (const auto& source : sources)
        commands.push_back(RxToolchain::GameCompileArguments(source, objects / (source.stem().string() + ".o"), generated));
    commands.push_back(RxToolchain::GameAssembleArguments(image / "Image.s", objects / "Image_s.o", image));
    const auto headers = RxToolchain::LoadHeaders(rxInclude / "rx");
    const auto compileStart = Clock::now();
    std::atomic_uint frontend = 0, optimizer = 0, released = 0;
    const auto results = RxToolchain::CompileAll(commands, headers, jobs, nullptr, [&](std::size_t index, const RxToolchain::Result& result) {
        std::cerr << (result.success ? "compiled " : "FAILED ") << commands[index][commands[index].size() - 3] << " after "
                  << Seconds(compileStart) << " s\n" << result.diagnostics;
    }, [&](const RxToolchain::CompileEvent& event) {
        if (event.phase.starts_with("Clang frontend")) ++frontend;
        if (event.phase.starts_with("LLVM optimizer")) ++optimizer;
        if (event.phase.starts_with("object emitted")) ++released;
    });
    std::cerr << "compiler boundaries frontend=" << frontend.load() << " optimizer=" << optimizer.load()
              << " released=" << released.load() << '\n';
    const auto compileSeconds = Seconds(compileStart);
    std::size_t compiled = 0;
    for (const auto& result : results) compiled += result.success ? 1 : 0;
    if (compiled != commands.size()) {
        std::cout << "{\"success\":false,\"compiled\":" << compiled << ",\"files\":" << commands.size() << "}\n";
        return 1;
    }
    std::vector<std::filesystem::path> objectFiles;
    for (const auto& entry : std::filesystem::directory_iterator(objects)) objectFiles.push_back(entry.path());
    std::sort(objectFiles.begin(), objectFiles.end());
    const auto linkStart = Clock::now();
    const auto link = RxToolchain::Link(RxToolchain::GameLinkArguments(objectFiles, inputs, output));
    std::cout << "{\"success\":" << (link.success ? "true" : "false") << ",\"compiled\":" << compiled << ",\"jobs\":" << jobs
              << ",\"compileSeconds\":" << compileSeconds << ",\"linkSeconds\":" << Seconds(linkStart)
              << ",\"canRunAgain\":" << (link.canRunAgain ? "true" : "false") << ",\"diagnostics\":" << Json(link.diagnostics) << "}\n";
    return link.success ? 0 : 1;
}

}

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        if (mode == "compile" && argc == 6) {
            const auto headers = RxToolchain::LoadHeaders(std::filesystem::path(argv[2]) / "rx");
            return Report(RxToolchain::Compile(RxToolchain::GameCompileArguments(argv[4], argv[5], argv[3]), headers));
        }
        if (mode == "assemble" && argc == 5)
            return Report(RxToolchain::Compile(RxToolchain::GameAssembleArguments(argv[3], argv[4], argv[2]), {}));
        if (mode == "run" && argc >= 3)
            return Report(RxToolchain::Compile(std::vector<std::string>(argv + 2, argv + argc), {}));
        if (mode == "link" && argc >= 4) {
            const std::vector<std::string> arguments(argv + 2, argv + argc);
            const auto first = RxToolchain::Link(arguments);
            if (!first.success || !first.canRunAgain) return Report(first);
            return Report(RxToolchain::Link(arguments));
        }
        if (mode == "game" && argc >= 8) return Game(argv, argc);
        if (mode == "headers" && argc == 3) {
            const auto loaded = RxToolchain::LoadHeaders(std::filesystem::path(argv[2]) / "rx");
            const auto embedded = RxToolchain::EmbeddedHeaders();
            const bool same = loaded.size() == embedded.size() &&
                std::equal(loaded.begin(), loaded.end(), embedded.begin(), [](const auto& left, const auto& right) {
                    return left.path == right.path && left.contents == right.contents;
                });
            std::cout << "{\"headers\":" << embedded.size() << ",\"identical\":" << (same ? "true" : "false") << "}\n";
            return same ? 0 : 1;
        }
        if (mode == "part" && argc == 6) {
            const auto headers = RxToolchain::LoadHeaders(std::filesystem::path(argv[2]) / "rx");
            const auto part = RxToolchain::CompilePart(argv[3], argv[4], argv[5], headers);
            std::cout << "{\"success\":" << (part.result.success ? "true" : "false") << ",\"object\":" << Json(part.object.string())
                      << ",\"seconds\":" << part.seconds << ",\"diagnostics\":" << Json(part.result.diagnostics) << "}\n";
            return part.result.success ? 0 : 1;
        }
        if (mode == "challenge" && argc == 5) {
            const auto headers = RxToolchain::LoadHeaders(std::filesystem::path(argv[2]) / "rx");
            const auto challenge = RxToolchain::BuildChallenge(argv[3], static_cast<std::uint16_t>(std::stoul(argv[4])), headers);
            std::cout << "{\"compiled\":" << (challenge.compile.success ? "true" : "false") << ",\"linked\":" << (challenge.link.success ? "true" : "false")
                      << ",\"expected\":" << challenge.expected << ",\"library\":" << Json(challenge.library.string())
                      << ",\"diagnostics\":" << Json(challenge.compile.diagnostics + challenge.link.diagnostics) << "}\n";
            return challenge.link.success ? 0 : 1;
        }
        std::cerr << "usage: toolchain_host compile <rx-include> <generated-dir> <source> <object> | assemble <include-dir> <source> <object> |"
                     " run <clang arguments...> | link <ld64.lld arguments...> |"
                     " game <rx-include> <generated-dir> <image-dir> <objects-dir> <output> <jobs> <link input>...\n";
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
