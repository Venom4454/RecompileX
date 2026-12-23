#include "../Toolchain.hpp"

#include <stdexcept>
#include <string>
#include <vector>

int main() {
    const auto require = [](bool value) {
        if (!value) throw std::runtime_error("compile source argument selection failed");
    };
    const std::vector<std::string> assembly{
        "clang", "--target=arm64-apple-ios18.0", "-c", "-I", "/tmp/image", "/tmp/image/Image.s", "-o", "/tmp/Image_s.o"};
    const std::vector<std::string> cpp{
        "clang++", "--target=arm64-apple-ios18.0", "-std=c++20", "-I", "/recompilex/include", "-c",
        "/tmp/translated/Part0000.cpp", "-o", "/tmp/objects/Part0000.o"};
    require(RxToolchain::CompileSourcePath(assembly).filename() == "Image.s");
    require(RxToolchain::CompileSourcePath(cpp).filename() == "Part0000.cpp");
    require(RxToolchain::CompileSourcePath({"clang", "-c", "-I", "/tmp/image", "-o", "/tmp/Image_s.o"}).empty());
}
