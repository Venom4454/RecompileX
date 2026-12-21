#ifndef RX_IOS_PLAINTEXT_EXTRACTION_SELF_TEST_HPP
#define RX_IOS_PLAINTEXT_EXTRACTION_SELF_TEST_HPP

#include "PkgInspector.hpp"
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace RxPkg {

struct PlaintextSelfTestLimits {
    std::uint32_t chunkBytes = 256u << 10;
    const std::atomic_bool* cancelled = nullptr;
    std::function<void(std::uint64_t done, std::uint64_t total)> progress;
};

struct PlaintextSelfTestFile {
    std::string path;
    std::string expectedSHA256;
    std::string actualSHA256;
    bool verified = false;
};

struct PlaintextSelfTestResult {
    bool passed = false;
    bool cancelled = false;
    bool manifestIntegrity = false;
    bool sourceIntegrity = false;
    bool entryTableValidated = false;
    bool directoryStructureValid = false;
    bool preliminaryExecutableCandidate = false;
    bool gameInputEligible = false;
    bool fullConversionReady = false;
    bool cleanupSucceeded = true;
    std::uint32_t declaredEntryCount = 0;
    std::uint32_t parsedEntryCount = 0;
    std::uint32_t parsedProtectedEntryCount = 0;
    std::uint32_t extractedFileCount = 0;
    std::string expectedSourceSHA256;
    std::string actualSourceSHA256;
    std::string actualManifestSHA256;
    std::string titleId;
    std::string diagnostic;
    std::vector<PlaintextSelfTestFile> files;
};

PlaintextSelfTestResult RunPlaintextExtractionSelfTest(const std::filesystem::path& fixture,
                                                        const std::filesystem::path& manifest,
                                                        const std::filesystem::path& temporaryParent,
                                                        const PlaintextSelfTestLimits& limits = {});
PlaintextSelfTestResult RunPlaintextExtractionSelfTestAt(const std::filesystem::path& fixture,
                                                          const std::filesystem::path& manifest,
                                                          int trustedTemporaryParentDescriptor,
                                                          const std::filesystem::path& trustedTemporaryParentIdentityPath,
                                                          const PlaintextSelfTestLimits& limits = {});

}

#endif
