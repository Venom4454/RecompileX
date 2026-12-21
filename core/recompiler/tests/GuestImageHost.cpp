#include "GuestImage.hpp"

#include <exception>
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 4) return 2;
    try {
        const std::string mode = argv[1];
#if defined(__APPLE__)
        constexpr auto format = rx::ObjectFormat::MachO;
#else
        constexpr auto format = rx::ObjectFormat::Elf;
#endif
        if (mode == "reference") {
            const auto layout = rx::ReadGuestImage(argv[2]);
            rx::WriteGuestImage(layout, argv[3], format, layout.entry);
            std::cout << "reference image bytes=" << layout.virtualSize << " fixups=" << layout.fixups.size() << '\n';
        } else if (mode == "stream") {
            const auto layout = rx::ReadGuestImageMetadata(argv[2]);
            rx::WriteGuestImageFromFile(argv[2], argv[3], format, layout.entry);
            std::cout << "streamed image bytes=" << layout.virtualSize << " fixups=" << layout.fixups.size() << '\n';
        } else {
            return 2;
        }
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
