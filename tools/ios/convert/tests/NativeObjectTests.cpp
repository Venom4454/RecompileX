#include "../NativeObject.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <vector>

namespace {

void Put32(std::vector<unsigned char>& bytes, std::size_t offset, std::uint32_t value) {
    for (unsigned shift = 0; shift < 32; shift += 8)
        bytes[offset + shift / 8] = static_cast<unsigned char>((value >> shift) & 0xffu);
}

void Write(const std::filesystem::path& path, const std::vector<unsigned char>& bytes) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    output.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
    if (!output.flush()) throw std::runtime_error("cannot write synthetic Mach-O object fixture");
}

void Require(bool condition, const char* message) {
    if (condition) return;
    std::cerr << message << '\n';
    std::exit(1);
}

}

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    const std::filesystem::path root = argv[1];
    std::filesystem::remove_all(root);
    std::filesystem::create_directory(root);
    std::vector<unsigned char> valid(40);
    Put32(valid, 0, 0xfeedfacfu);
    Put32(valid, 4, 0x0100000cu);
    Put32(valid, 12, 1);
    Put32(valid, 16, 1);
    Put32(valid, 20, 8);
    Put32(valid, 32, 2);
    Put32(valid, 36, 8);
    const auto object = root / "valid.o";
    Write(object, valid);
    Require(RxConvert::IsArm64MachObject(object), "valid ARM64 MH_OBJECT header was rejected");

    auto malformed = valid;
    Put32(malformed, 0, 0);
    Write(root / "bad-magic.o", malformed);
    Require(!RxConvert::IsArm64MachObject(root / "bad-magic.o"), "bad Mach-O magic was accepted");
    malformed = valid;
    Put32(malformed, 4, 0x01000007u);
    Write(root / "wrong-cpu.o", malformed);
    Require(!RxConvert::IsArm64MachObject(root / "wrong-cpu.o"), "non-ARM64 object was accepted");
    malformed = valid;
    Put32(malformed, 12, 6);
    Write(root / "wrong-type.o", malformed);
    Require(!RxConvert::IsArm64MachObject(root / "wrong-type.o"), "non-object Mach-O file type was accepted");
    malformed = valid;
    Put32(malformed, 36, 7);
    Write(root / "truncated-command.o", malformed);
    Require(!RxConvert::IsArm64MachObject(root / "truncated-command.o"), "truncated load command was accepted");
    malformed = valid;
    Put32(malformed, 36, 0);
    Write(root / "zero-command.o", malformed);
    Require(!RxConvert::IsArm64MachObject(root / "zero-command.o"), "zero-length load command was accepted");
    std::vector<unsigned char> truncated(valid.begin(), valid.begin() + 24);
    Write(root / "truncated-header.o", truncated);
    Require(!RxConvert::IsArm64MachObject(root / "truncated-header.o"), "truncated object header was accepted");
    std::error_code linkError;
    std::filesystem::create_symlink(object, root / "symlink.o", linkError);
    if (!linkError) Require(!RxConvert::IsArm64MachObject(root / "symlink.o"), "symlinked cache object was accepted");
    std::filesystem::remove_all(root);
    std::cout << "native object validation tests: 7 passed\n";
}
