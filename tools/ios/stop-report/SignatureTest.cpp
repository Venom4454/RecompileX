#include "Signature.hpp"

#include "../probe/GamePackage.hpp"

#include <cstdio>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {

stop_report::SignatureResult CheckFile(const std::vector<std::uint8_t>& file) {
    std::vector<std::uint8_t> buffer((64u << 10) + (128u << 10));
    const auto read = [&](std::uint64_t offset, std::uint8_t* target, std::size_t bytes) {
        if (offset > file.size() || bytes > file.size() - offset) return false;
        std::memcpy(target, file.data() + offset, bytes);
        return true;
    };
    const auto hash = [](const std::uint8_t* data, std::size_t bytes, std::uint8_t* found) {
        RxIpa::Sha256 digest;
        digest.Update({data, bytes});
        const std::string text = digest.HexDigest();
        for (std::size_t index = 0; index < 32; ++index) found[index] = static_cast<std::uint8_t>(std::stoul(text.substr(index * 2, 2), nullptr, 16));
    };
    return stop_report::CheckSignature(buffer.data(), buffer.size(), read, hash);
}

bool Expect(const char* name, bool passed, const stop_report::SignatureResult& result) {
    if (!passed) std::printf("failed %s: %s, %llu pages, %llu different, first %#llx\n", name, result.failure ? result.failure : "read", static_cast<unsigned long long>(result.pages),
                             static_cast<unsigned long long>(result.different), static_cast<unsigned long long>(result.offsets[0]));
    return passed;
}

}

int main(int count, char** arguments) {
    if (count != 3) return 2;
    const auto load = [](const char* path) {
        std::ifstream input(path, std::ios::binary);
        return std::vector<std::uint8_t>(std::istreambuf_iterator<char>(input), {});
    };
    auto file = load(arguments[1]);
    const auto intact = CheckFile(file);
    bool passed = Expect("intact", intact.failure == nullptr && intact.different == 0 && intact.pages > 40 && intact.covered == intact.signatureOffset && intact.executableBytes != 0, intact);
    if (!passed) return 1;
    const std::uint64_t early = 3 * intact.pageBytes + 5;
    const std::uint64_t late = intact.covered - 1;
    file[early] ^= 1;
    file[late] ^= 1;
    const auto changed = CheckFile(file);
    passed = Expect("changed", changed.failure == nullptr && changed.different == 2 && changed.offsets[0] == early / intact.pageBytes * intact.pageBytes &&
                    changed.offsets[1] == late / intact.pageBytes * intact.pageBytes, changed) && passed;
    file.resize(file.size() - 64);
    const auto shortened = CheckFile(file);
    passed = Expect("shortened", shortened.failure != nullptr || shortened.different == 2, shortened) && passed;
    const auto unsignedLibrary = CheckFile(load(arguments[2]));
    passed = Expect("unsigned", unsignedLibrary.failure != nullptr && std::strcmp(unsignedLibrary.failure, "no signature") == 0, unsignedLibrary) && passed;
    if (passed) std::puts("ok signature");
    return passed ? 0 : 1;
}
