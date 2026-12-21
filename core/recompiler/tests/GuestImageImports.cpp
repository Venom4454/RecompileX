#include "GuestImage.hpp"
#include <iostream>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    try {
        const auto image = rx::ReadGuestImage(argv[1]);
        const auto expected = rx::FindJumpImports(image);
        const auto actual = rx::ReadJumpImports(argv[1]);
        if (actual != expected) return 1;
        if (actual.size() != 1 || actual.begin()->second != rx::JumpImport::SetJump) return 1;
        std::cout << "jump import metadata matches without materializing the guest image: " << actual.size() << '\n';
        return 0;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
