#include "ElfImage.hpp"
#include "GuestImage.hpp"
#include "Translator.hpp"

#include <algorithm>
#include <cstdio>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

int Usage() {
    std::cerr << "usage: rx <input.elf> (-o <output.cpp> | --output-dir <directory> --parts <count> [--target-part-bytes <bytes>]) [--application-area-end <address>] [--function <name>]... [--report]\n";
    return 2;
}

}

int main(int argc, char** argv) {
    try {
        std::string input;
        std::string output;
        std::string directory;
        std::size_t parts = 0;
        std::size_t targetPartBytes = 0;
        rx::TranslationTarget target;
        std::vector<std::string> names;
        bool report = false;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "-o" && index + 1 < argc) output = argv[++index];
            else if (argument == "--function" && index + 1 < argc) names.push_back(argv[++index]);
            else if (argument == "--output-dir" && index + 1 < argc) directory = argv[++index];
            else if (argument == "--parts" && index + 1 < argc) parts = std::stoul(argv[++index]);
            else if (argument == "--target-part-bytes" && index + 1 < argc) targetPartBytes = std::stoull(argv[++index]);
            else if (argument == "--application-area-end" && index + 1 < argc) target.applicationAreaEnd = std::stoull(argv[++index], nullptr, 0);
            else if (argument == "--report") report = true;
            else if (!argument.empty() && argument[0] != '-' && input.empty()) input = argument;
            else return Usage();
        }
        if (input.empty() || output.empty() == directory.empty() || directory.empty() != (parts == 0) ||
            (targetPartBytes != 0 && directory.empty())) return Usage();

        const auto image = rx::ElfImage::Load(input);
        std::vector<std::uint64_t> pointers;
        const auto jumps = rx::ReadJumpImports(input, [&](std::uint64_t address) { if (image.IsExecutable(address)) pointers.push_back(address); });
        std::vector<rx::ImageSymbol> functions;
        std::vector<rx::ImageSymbol> entries;
        if (names.empty()) {
            functions = rx::DiscoverFunctions(image, image.Functions());
            entries = rx::DiscoverEntries(image, functions, pointers);
        } else {
            for (const auto& name : names) {
                const auto function = image.FunctionNamed(name);
                if (!function) {
                    std::cerr << "rx: " << input << " has no function named " << name << "\n";
                    return 1;
                }
                functions.push_back(*function);
            }
            std::sort(functions.begin(), functions.end(), [](const rx::ImageSymbol& left, const rx::ImageSymbol& right) { return left.address < right.address; });
        }

        rx::TranslationReport summary;
        if (directory.empty()) {
            const auto translation = rx::Translate(image, functions, jumps, entries, target);
            std::ofstream stream(output, std::ios::binary);
            if (!stream) {
                std::cerr << "rx: cannot write " << output << "\n";
                return 1;
            }
            stream << translation.source;
            summary = translation.report;
        } else {
            summary = rx::TranslateSplitToDirectory(image, functions, parts, jumps, directory,
                [](std::string_view checkpoint) { std::cerr << "rx: " << checkpoint << '\n'; }, targetPartBytes, target);
            const auto recovered = rx::TranslateEntriesToDirectory(image, functions, entries, jumps, directory, targetPartBytes, target);
            summary.functions += recovered.functions;
            summary.instructions += recovered.instructions;
            summary.unsupportedInstructions += recovered.unsupportedInstructions;
            summary.traps += recovered.traps;
            summary.generatedSourceBytes += recovered.generatedSourceBytes;
            summary.largestFunctionSourceBytes = std::max(summary.largestFunctionSourceBytes, recovered.largestFunctionSourceBytes);
            summary.largestCompilationUnitBytes = std::max(summary.largestCompilationUnitBytes, recovered.largestCompilationUnitBytes);
            summary.movedAreaEnds.insert(summary.movedAreaEnds.end(), recovered.movedAreaEnds.begin(), recovered.movedAreaEnds.end());
            for (const auto& [mnemonic, count] : recovered.unsupported) summary.unsupported[mnemonic] += count;
        }
        std::cout << "rx: " << summary.functions << " functions, " << summary.instructions << " instructions, " << summary.unsupportedInstructions
                  << " without a translation, " << summary.traps << " traps, " << summary.generatedSourceBytes << " generated source bytes, "
                  << summary.largestFunctionSourceBytes << " largest function bytes, " << summary.largestCompilationUnitBytes << " largest compilation unit bytes\n";
        std::cout << "rx: " << entries.size() << " entries recovered beside the function table\n";
        for (const auto address : summary.movedAreaEnds)
            std::cout << "rx: application area end moved to 0x" << std::hex << target.applicationAreaEnd << " at 0x" << address << std::dec << "\n";
        if (report) {
            std::vector<std::pair<std::string, std::size_t>> missing(summary.unsupported.begin(), summary.unsupported.end());
            std::sort(missing.begin(), missing.end(), [](const auto& left, const auto& right) { return left.second > right.second; });
            for (const auto& [mnemonic, count] : missing) std::cout << "  " << count << "\t" << mnemonic << "\n";
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "rx: " << error.what() << "\n";
        return 1;
    }
}
