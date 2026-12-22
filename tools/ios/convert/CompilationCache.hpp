#ifndef TOOLS_IOS_CONVERT_COMPILATIONCACHE_HPP
#define TOOLS_IOS_CONVERT_COMPILATIONCACHE_HPP

#include "NativeObject.hpp"

#include <atomic>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>

namespace RxConvert {

using ObjectDigest = std::function<std::string(const std::filesystem::path&)>;

inline bool CachedObjectMatches(const std::filesystem::path& object, const std::filesystem::path& digestPath,
                                const ObjectDigest& digest) {
    std::error_code error;
    const auto objectStatus = std::filesystem::symlink_status(object, error);
    if (error || !std::filesystem::is_regular_file(objectStatus) || !IsArm64MachObject(object)) return false;
    error.clear();
    const auto digestStatus = std::filesystem::symlink_status(digestPath, error);
    if (error || !std::filesystem::is_regular_file(digestStatus)) return false;
    const auto digestBytes = std::filesystem::file_size(digestPath, error);
    if (error || digestBytes == 0 || digestBytes > 128) return false;
    std::ifstream input(digestPath, std::ios::binary);
    std::string expected;
    if (!input || !std::getline(input, expected) || expected.empty() || expected.size() > 96) return false;
    try {
        return digest(object) == expected;
    } catch (const std::exception&) {
        return false;
    }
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
    if (!std::filesystem::copy_file(source, objectPart, std::filesystem::copy_options::none, error) || error) return false;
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
        output.flush();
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
