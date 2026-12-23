#ifndef TOOLS_IOS_CONVERT_COMPILATIONCACHE_HPP
#define TOOLS_IOS_CONVERT_COMPILATIONCACHE_HPP

#include "NativeObject.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <stdexcept>
#include <string>
#include <vector>

namespace RxConvert {

using ObjectDigest = std::function<std::string(const std::filesystem::path&)>;

struct CompileCacheMiss {
    std::string source;
    std::string reason;
    std::uint64_t sourceBytes = 0;
    std::uint64_t instructions = 0;
    std::uint64_t largestFunctionBytes = 0;
    bool assembly = false;
};

struct CompilePreflight {
    std::size_t verifiedHits = 0;
    std::vector<CompileCacheMiss> misses;
    std::uint64_t uncachedSourceBytes = 0;
    std::uint64_t uncachedCppSourceBytes = 0;
    bool substantial = false;
};

inline bool RequiresCompilationAuthorization(const CompilePreflight& preflight) {
    const auto cxxMisses = static_cast<std::size_t>(std::count_if(preflight.misses.begin(), preflight.misses.end(),
        [](const CompileCacheMiss& miss) { return !miss.assembly; }));
    return cxxMisses > 1 || preflight.uncachedCppSourceBytes >= (64ull << 20) ||
        std::any_of(preflight.misses.begin(), preflight.misses.end(), [](const CompileCacheMiss& miss) {
            return !miss.assembly && (miss.sourceBytes >= (8ull << 20) || miss.instructions >= 100000 ||
                                      miss.largestFunctionBytes >= (16ull << 20));
        });
}

struct CachedObjectInspection {
    bool valid = false;
    std::string reason;
};

inline CachedObjectInspection InspectCachedObject(const std::filesystem::path& object, const std::filesystem::path& digestPath,
                                                  const ObjectDigest& digest) {
    std::error_code error;
    const auto objectStatus = std::filesystem::symlink_status(object, error);
    if (error == std::errc::no_such_file_or_directory) return {false, "object is absent"};
    if (error) return {false, "object status failed: " + error.message()};
    if (!std::filesystem::is_regular_file(objectStatus)) return {false, "object is not a regular file"};
    if (!IsArm64MachObject(object)) return {false, "object is not a valid arm64 Mach-O object"};
    error.clear();
    const auto digestStatus = std::filesystem::symlink_status(digestPath, error);
    if (error == std::errc::no_such_file_or_directory) return {false, "digest sidecar is absent"};
    if (error) return {false, "digest sidecar status failed: " + error.message()};
    if (!std::filesystem::is_regular_file(digestStatus)) return {false, "digest sidecar is not a regular file"};
    const auto digestBytes = std::filesystem::file_size(digestPath, error);
    if (error) return {false, "digest sidecar size failed: " + error.message()};
    if (digestBytes == 0 || digestBytes > 128) return {false, "digest sidecar size is invalid"};
    std::ifstream input(digestPath, std::ios::binary);
    std::string expected;
    if (!input || !std::getline(input, expected) || expected.empty() || expected.size() > 96 || input.peek() != std::char_traits<char>::eof())
        return {false, "digest sidecar contents are malformed"};
    try {
        if (digest(object) != expected) return {false, "object SHA-256 does not match its sidecar"};
    } catch (const std::exception& exception) {
        return {false, "object digest validation failed: " + std::string(exception.what())};
    } catch (...) {
        return {false, "object digest validation failed"};
    }
    return {true, "verified object and digest"};
}

inline std::string ObjectKeyMaterial(const std::string& common, const std::string& sourceDigest,
                                     const std::vector<std::string>& arguments, const std::filesystem::path& root) {
    const auto prefix = root.string();
    if (prefix.empty()) throw std::invalid_argument("empty compiler work path");
    auto material = common + "\n" + sourceDigest + "\n";
    for (auto argument : arguments) {
        for (auto at = argument.find(prefix); at != std::string::npos; at = argument.find(prefix, at + 1))
            argument.replace(at, prefix.size(), "@");
        material += argument + "\n";
    }
    return material;
}

inline bool CachedObjectMatches(const std::filesystem::path& object, const std::filesystem::path& digestPath,
                                const ObjectDigest& digest) {
    return InspectCachedObject(object, digestPath, digest).valid;
}

inline bool PublishCachedObject(const std::filesystem::path& source, const std::filesystem::path& object,
                                const std::filesystem::path& digestPath, const ObjectDigest& digest) {
    static std::atomic_uint64_t sequence{0};
    const auto nonce = std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + "-" +
        std::to_string(sequence.fetch_add(1, std::memory_order_relaxed));
    const auto objectPart = object.string() + ".part-" + nonce;
    const auto digestPart = digestPath.string() + ".part-" + nonce;
    std::error_code error;
    if (!IsArm64MachObject(source)) return false;
    if (!std::filesystem::copy_file(source, objectPart, std::filesystem::copy_options::none, error) || error) {
        if (error != std::errc::file_exists) {
            std::error_code ignored;
            std::filesystem::remove(objectPart, ignored);
        }
        return false;
    }
    const auto removeParts = [&] {
        std::error_code ignored;
        std::filesystem::remove(objectPart, ignored);
        std::filesystem::remove(digestPart, ignored);
    };
    if (!IsArm64MachObject(objectPart)) {
        removeParts();
        return false;
    }
    std::string value;
    try {
        value = digest(objectPart);
        if (value.empty() || value != digest(source)) {
            removeParts();
            return false;
        }
    } catch (const std::exception&) {
        removeParts();
        return false;
    }
    if (value.size() > 96) {
        removeParts();
        return false;
    }
    {
        std::ofstream output(digestPart, std::ios::binary | std::ios::out);
        output << value << '\n';
        output.close();
        if (!output) {
            removeParts();
            return false;
        }
    }
    std::filesystem::remove(digestPath, error);
    if (error) {
        removeParts();
        return false;
    }
    std::filesystem::rename(objectPart, object, error);
    if (error) {
        removeParts();
        return false;
    }
    std::filesystem::rename(digestPart, digestPath, error);
    if (error) {
        std::error_code ignored;
        std::filesystem::remove(digestPart, ignored);
        return false;
    }
    return CachedObjectMatches(object, digestPath, digest);
}

}

#endif
