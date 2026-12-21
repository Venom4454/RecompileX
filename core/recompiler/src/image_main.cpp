#include "GuestImage.hpp"

#include <exception>
#include <optional>
#include <iostream>
#include <set>
#include <string>

namespace {

int Usage() {
    std::cerr << "usage: rx_image <relinked.elf> -o <directory> [--macho] [--entry <address>]\n";
    return 2;
}

}

int main(int argc, char** argv) {
    try {
        std::string input;
        std::string directory;
        bool macho = false;
        std::optional<std::uint64_t> entry;
        for (int index = 1; index < argc; ++index) {
            const std::string argument = argv[index];
            if (argument == "-o" && index + 1 < argc) directory = argv[++index];
            else if (argument == "--macho") macho = true;
            else if (argument == "--entry" && index + 1 < argc) entry = std::stoull(argv[++index], nullptr, 0);
            else if (!argument.empty() && argument[0] != '-' && input.empty()) input = argument;
            else return Usage();
        }
        if (input.empty() || directory.empty()) return Usage();
        const auto layout = rx::ReadGuestImageMetadata(input);
        rx::WriteGuestImageFromFile(input, directory, macho ? rx::ObjectFormat::MachO : rx::ObjectFormat::Elf, entry.value_or(layout.entry));
        std::size_t internal = 0;
        std::size_t outside = 0;
        std::set<std::string> symbols;
        for (const auto& fixup : layout.fixups) {
            if (fixup.kind == rx::FixupKind::Image) {
                ++internal;
                if (fixup.addend < 0 || static_cast<std::uint64_t>(fixup.addend) > layout.virtualSize) ++outside;
            } else {
                symbols.insert(fixup.symbol);
            }
        }
        std::cout << "rx_image: " << layout.virtualSize << " bytes from " << std::hex << "0x" << layout.low << std::dec << ", " << internal << " internal pointers ("
                  << outside << " outside the image), " << layout.fixups.size() - internal << " imports of " << symbols.size() << " symbols\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "rx_image: " << error.what() << "\n";
        return 1;
    }
}
