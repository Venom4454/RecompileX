#include "../CompilationCache.hpp"

#include <array>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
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
    if (!output.flush()) throw std::runtime_error("cannot write synthetic cache object");
}

std::string Digest(const std::filesystem::path& path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) throw std::runtime_error("cannot hash cache fixture");
    std::uint64_t hash = 1469598103934665603ull;
    char byte = 0;
    while (input.get(byte)) {
        hash ^= static_cast<unsigned char>(byte);
        hash *= 1099511628211ull;
    }
    std::ostringstream text;
    text << std::hex << std::setw(16) << std::setfill('0') << hash;
    return text.str();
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
    const auto identity = RxConvert::ObjectKeyMaterial("headers", "source", {"-O1", "/one/part.cpp"}, "/one");
    Require(identity == "headers\nsource\n-O1\n@/part.cpp\n", "cache encoding changed");
    Require(identity == RxConvert::ObjectKeyMaterial("headers", "source", {"-O1", "/two/part.cpp"}, "/two"), "work directory invalidated cache");
    Require(identity != RxConvert::ObjectKeyMaterial("headers", "source", {"-O0", "/one/part.cpp"}, "/one"), "optimization flag ignored");
    Require(identity != RxConvert::ObjectKeyMaterial("headers", "changed", {"-O1", "/one/part.cpp"}, "/one"), "source digest ignored");
    Require(identity != RxConvert::ObjectKeyMaterial("different", "source", {"-O1", "/one/part.cpp"}, "/one"), "compiler/header identity ignored");
    RxConvert::CompilePreflight preflight;
    preflight.misses.push_back({"Image.s", "assembly cache not supported", 32ull << 20, 0, 0, true});
    Require(!RxConvert::RequiresCompilationAuthorization(preflight), "small non-C++ assembly miss unnecessarily required confirmation");
    preflight.misses.push_back({"Part0000.cpp", "object is absent", 7ull << 20, 100001, 1, false});
    preflight.uncachedCppSourceBytes = 7ull << 20;
    Require(RxConvert::RequiresCompilationAuthorization(preflight), "complex uncached C++ work did not require authorization");
    preflight.misses = {{"Part0001.cpp", "object is absent", 4ull << 20, 100, 1, false}};
    preflight.uncachedCppSourceBytes = 4ull << 20;
    Require(!RxConvert::RequiresCompilationAuthorization(preflight), "small single C++ miss was classified as substantial");
    preflight.misses.push_back({"Part0002.cpp", "digest mismatch", 4ull << 20, 100, 1, false});
    Require(RxConvert::RequiresCompilationAuthorization(preflight), "multiple C++ misses did not require authorization");
    const auto source = root / "compiled.o";
    std::vector<unsigned char> bytes(41);
    Put32(bytes, 0, 0xfeedfacfu);
    Put32(bytes, 4, 0x0100000cu);
    Put32(bytes, 12, 1);
    Put32(bytes, 16, 1);
    Put32(bytes, 20, 8);
    Put32(bytes, 32, 2);
    Put32(bytes, 36, 8);
    bytes.back() = 9;
    Write(source, bytes);
    const auto object = root / "cached.o";
    const auto checksum = root / "cached.sha256";
    const RxConvert::ObjectDigest digest = Digest;
    const auto missing = RxConvert::InspectCachedObject(object, checksum, digest);
    Require(!missing.valid && missing.reason == "object is absent", "missing cache entry reason is not actionable");
    Require(!RxConvert::CachedObjectMatches(object, checksum, digest), "missing cache entry was accepted");
    Require(RxConvert::PublishCachedObject(source, object, checksum, digest), "valid object did not publish to cache");
    Require(RxConvert::CachedObjectMatches(object, checksum, digest), "published cache entry did not verify");
    Require(RxConvert::InspectCachedObject(object, checksum, digest).valid, "verified cache inspection rejected a valid hit");
    auto changed = bytes;
    changed.back() = 10;
    Write(object, changed);
    Require(!RxConvert::CachedObjectMatches(object, checksum, digest), "body-corrupted cache object was accepted");
    Require(RxConvert::PublishCachedObject(source, object, checksum, digest), "cache repair did not republish verified object");
    Require(RxConvert::CachedObjectMatches(object, checksum, digest), "repaired cache entry did not verify");
    Write(checksum, std::vector<unsigned char>{'b', 'a', 'd', '\n'});
    const auto mismatched = RxConvert::InspectCachedObject(object, checksum, digest);
    Require(!mismatched.valid && mismatched.reason == "object SHA-256 does not match its sidecar", "digest mismatch reason is not actionable");
    Require(!RxConvert::CachedObjectMatches(object, checksum, digest), "mismatched digest metadata was accepted");
    Require(RxConvert::PublishCachedObject(source, object, checksum, digest), "cache did not recover from mismatched digest metadata");
    std::ofstream(checksum, std::ios::app) << "incomplete replacement\n";
    Require(!RxConvert::CachedObjectMatches(object, checksum, digest), "trailing digest data accepted");
    std::filesystem::remove(checksum);
    Require(!RxConvert::CachedObjectMatches(object, checksum, digest), "object-only interruption accepted");
    Require(RxConvert::PublishCachedObject(source, object, checksum, digest), "interrupted entry repair failed");
    const auto invalid = root / "invalid.o";
    Write(invalid, std::vector<unsigned char>{0, 1, 2});
    Require(RxConvert::InspectCachedObject(invalid, checksum, digest).reason == "object is not a valid arm64 Mach-O object",
            "invalid Mach-O cache reason is not actionable");
    Require(!RxConvert::PublishCachedObject(invalid, object, checksum, digest), "non-Mach-O object was published");
    const auto orphan = root / "interrupted.o.part-test";
    std::filesystem::copy_file(source, orphan);
    Require(!RxConvert::CachedObjectMatches(orphan, root / "interrupted.sha256", digest),
            "orphaned interrupted object was treated as a completed cache hit");
    std::filesystem::remove_all(root);
    std::cout << "compilation cache tests: 18 passed\n";
}
