#include "PkgInspector.hpp"
#include "PlaintextExtractionSelfTest.hpp"
#include "SandboxPath.hpp"
#include <atomic>
#include <dirent.h>
#include <filesystem>
#include <fcntl.h>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace {

class HostDescriptor {
public:
    explicit HostDescriptor(int descriptor = -1) : descriptor_(descriptor) {}
    ~HostDescriptor() { if (descriptor_ >= 0) static_cast<void>(::close(descriptor_)); }
    HostDescriptor(const HostDescriptor&) = delete;
    HostDescriptor& operator=(const HostDescriptor&) = delete;
    int Get() const { return descriptor_; }
private:
    int descriptor_;
};

std::string Quote(const std::string& value) {
    std::string result = "\"";
    for (const char character : value) {
        if (character == '"' || character == '\\') result.push_back('\\');
        if (character == '\n') result += "\\n";
        else if (character == '\r') result += "\\r";
        else result.push_back(character);
    }
    result.push_back('"');
    return result;
}

void Print(const RxPkg::Inspection& value) {
    std::cout << "{\"format\":" << Quote(RxPkg::FormatName(value.format)) << ",\"state\":" << Quote(RxPkg::AccessName(value.state))
              << ",\"metadata\":" << Quote(RxPkg::AccessName(value.metadata)) << ",\"payload\":" << Quote(RxPkg::AccessName(value.payload))
              << ",\"contentClass\":" << Quote(RxPkg::ContentClassName(value.contentClass)) << ",\"signatureMode\":" << static_cast<unsigned>(value.signatureMode)
              << ",\"titleId\":" << Quote(value.titleId)
              << ",\"contentId\":" << Quote(value.contentId) << ",\"version\":" << Quote(value.version)
              << ",\"entries\":" << value.entries.size()
              << ",\"declaredEntryCount\":" << value.declaredEntryCount
              << ",\"parsedEntryCount\":" << value.parsedEntryCount
              << ",\"parsedProtectedEntryCount\":" << value.parsedProtectedEntryCount
              << ",\"publicHeaderMetadataReadable\":" << (value.publicHeaderMetadataReadable ? "true" : "false")
              << ",\"entryTableValidated\":" << (value.entryTableValidated ? "true" : "false")
              << ",\"entryDiagnostic\":";
    if (!value.entryDiagnostic.present) {
        std::cout << "null";
    } else {
        const auto& entry = value.entryDiagnostic;
        std::cout << "{\"declaredCount\":" << entry.declaredCount << ",\"parsedCount\":" << entry.parsedCount
                  << ",\"index\":" << entry.index << ",\"id\":" << entry.id
                  << ",\"nameOffset\":" << entry.nameOffset << ",\"flags1\":" << entry.flags1 << ",\"flags2\":" << entry.flags2
                  << ",\"cntOffset\":" << entry.cntOffset << ",\"tableStart\":" << entry.tableStart << ",\"tableEnd\":" << entry.tableEnd
                  << ",\"entryOffset\":" << entry.entryOffset << ",\"entrySize\":" << entry.entrySize
                  << ",\"storedSize\":" << entry.storedSize << ",\"absoluteRangeValid\":" << (entry.absoluteRangeValid ? "true" : "false")
                  << ",\"absoluteStart\":" << entry.absoluteStart << ",\"absoluteEnd\":" << entry.absoluteEnd
                  << ",\"bodyDeclared\":" << (entry.bodyDeclared ? "true" : "false")
                  << ",\"bodyStart\":" << entry.bodyStart << ",\"bodyEnd\":" << entry.bodyEnd
                  << ",\"classification\":" << Quote(entry.classification) << ",\"rule\":" << Quote(entry.rule) << "}";
    }
    std::cout << ",\"diagnostic\":" << Quote(value.diagnostic) << "}\n";
}

void Print(const RxPkg::PlaintextSelfTestResult& value) {
    std::cout << "{\"passed\":" << (value.passed ? "true" : "false")
              << ",\"cancelled\":" << (value.cancelled ? "true" : "false")
              << ",\"manifestIntegrity\":" << (value.manifestIntegrity ? "true" : "false")
              << ",\"sourceIntegrity\":" << (value.sourceIntegrity ? "true" : "false")
              << ",\"entryTableValidated\":" << (value.entryTableValidated ? "true" : "false")
              << ",\"directoryStructureValid\":" << (value.directoryStructureValid ? "true" : "false")
              << ",\"preliminaryExecutableCandidate\":" << (value.preliminaryExecutableCandidate ? "true" : "false")
              << ",\"gameInputEligible\":" << (value.gameInputEligible ? "true" : "false")
              << ",\"eligibilityConsistent\":" << (value.eligibilityConsistent ? "true" : "false")
              << ",\"fullConversionReady\":" << (value.fullConversionReady ? "true" : "false")
              << ",\"cleanupSucceeded\":" << (value.cleanupSucceeded ? "true" : "false")
              << ",\"declaredEntryCount\":" << value.declaredEntryCount
              << ",\"parsedEntryCount\":" << value.parsedEntryCount
              << ",\"parsedProtectedEntryCount\":" << value.parsedProtectedEntryCount
              << ",\"extractedFileCount\":" << value.extractedFileCount
              << ",\"expectedSourceSHA256\":" << Quote(value.expectedSourceSHA256)
              << ",\"actualSourceSHA256\":" << Quote(value.actualSourceSHA256)
              << ",\"actualManifestSHA256\":" << Quote(value.actualManifestSHA256)
              << ",\"titleId\":" << Quote(value.titleId)
              << ",\"executableCompatibility\":" << Quote(value.executableCompatibility)
              << ",\"directoryValidationDiagnostic\":" << Quote(value.directoryValidationDiagnostic)
              << ",\"files\":[";
    for (std::size_t index = 0; index < value.files.size(); ++index) {
        if (index != 0) std::cout << ',';
        const auto& file = value.files[index];
        std::cout << "{\"path\":" << Quote(file.path) << ",\"expectedSHA256\":" << Quote(file.expectedSHA256)
                  << ",\"actualSHA256\":" << Quote(file.actualSHA256)
                  << ",\"verified\":" << (file.verified ? "true" : "false")
                  << ",\"diagnostic\":" << Quote(file.diagnostic) << '}';
    }
    std::cout << "],\"diagnostic\":" << Quote(value.diagnostic) << "}\n";
}

std::size_t OpenDescriptorCount() {
    DIR* listing = ::opendir("/dev/fd");
    if (!listing) throw std::runtime_error("cannot enumerate open descriptors for ownership regression");
    std::size_t count = 0;
    while (dirent* item = ::readdir(listing)) {
        if (item->d_name[0] >= '0' && item->d_name[0] <= '9') ++count;
    }
    if (::closedir(listing) != 0) throw std::runtime_error("cannot close descriptor enumeration handle");
    return count;
}

}

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        if (mode == "inspect" && argc == 3) {
            Print(RxPkg::InspectPackage(argv[2]));
            return 0;
        }
        if (mode == "inspect-cancel" && argc == 3) {
            std::atomic_bool cancelled{true};
            RxPkg::InspectLimits limits;
            limits.cancelled = &cancelled;
            Print(RxPkg::InspectPackage(argv[2], limits));
            return 0;
        }
        if ((mode == "self-test" || mode == "self-test-cancel" || mode == "self-test-title-mismatch" ||
             mode == "self-test-scratch-replacement") && argc == 5) {
            std::atomic_bool cancelled{false};
            RxPkg::PlaintextSelfTestLimits limits;
            if (mode == "self-test-cancel") {
                limits.chunkBytes = 4096;
                limits.cancelled = &cancelled;
                limits.progress = [&](std::uint64_t, std::uint64_t) { cancelled.store(true, std::memory_order_release); };
            }
            if (mode == "self-test-title-mismatch") limits.expectedTitleId = "PPSA99999";
            if (mode == "self-test-scratch-replacement") {
                limits.afterScratchIdentityRecorded = [](const std::filesystem::path& scratch) {
                    auto moved = scratch;
                    moved += ".moved";
                    std::error_code error;
                    std::filesystem::rename(scratch, moved, error);
                    if (error) throw std::runtime_error("test could not move the created self-test scratch directory");
                    if (!std::filesystem::create_directory(scratch, error) || error)
                        throw std::runtime_error("test could not create a replacement self-test scratch directory");
                    std::ofstream marker(scratch / "replacement.txt", std::ios::binary);
                    if (!marker || !(marker << "preserve"))
                        throw std::runtime_error("test could not write a self-test scratch replacement marker");
                };
            }
            const auto result = RxPkg::RunPlaintextExtractionSelfTest(argv[2], argv[3], argv[4], limits);
            Print(result);
            return result.passed ? 0 : (result.cancelled ? 4 : 1);
        }
        if ((mode == "extract" || mode == "extract-streaming") && argc == 4) {
            RxPkg::ExtractLimits limits;
            std::uint64_t progressCalls = 0;
            if (mode == "extract-streaming") {
                limits.chunkBytes = 4096;
                limits.progress = [&](std::uint64_t, std::uint64_t) { ++progressCalls; };
            }
            const auto result = RxPkg::ExtractPlaintextMetadata(argv[2], argv[3], limits);
            const auto validation = RxPkg::ValidateGameDirectory(result.directory, result.titleId);
            std::cout << "{\"files\":" << result.files << ",\"bytes\":" << result.bytes
                      << ",\"chunkBytes\":" << limits.chunkBytes << ",\"progressCalls\":" << progressCalls
                      << ",\"directoryStructureValid\":" << (validation.directoryStructureValid ? "true" : "false")
                      << ",\"executableCompatibility\":" << Quote(RxPkg::ExecutableCompatibilityName(validation.executable))
                      << ",\"preliminaryExecutableCandidate\":" << (validation.executable == RxPkg::ExecutableCompatibility::Candidate ? "true" : "false")
                      << ",\"executableCompatible\":" << (validation.executable == RxPkg::ExecutableCompatibility::Compatible ? "true" : "false")
                      << ",\"gameInputEligible\":" << (validation.gameInputEligible ? "true" : "false")
                      << ",\"fullConversionReady\":" << (validation.fullConversionReady ? "true" : "false")
                      << ",\"titleId\":" << Quote(result.titleId)
                      << ",\"directoryValidationDiagnostic\":" << Quote(validation.diagnostic)
                      << ",\"diagnostic\":" << Quote(result.diagnostic) << "}\n";
            return 0;
        }
        if (mode == "extract-anchor" && argc >= 5 && argc <= 7) {
            const std::filesystem::path root = argv[3];
            const std::string outputName = argv[4];
            const std::string race = argc >= 6 ? argv[5] : "none";
            const std::filesystem::path identityPath = argc == 7 ? argv[6] : root;
            HostDescriptor descriptor(::open(root.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
            if (descriptor.Get() < 0) throw std::runtime_error("host test could not open trusted directory anchor");
            RxPkg::PackageSource source(argv[2]);
            RxPkg::ExtractLimits limits;
            limits.chunkBytes = 4096;
            std::atomic_bool cancelled{false};
            bool injected = false;
            if (race == "cancel") {
                limits.cancelled = &cancelled;
                limits.progress = [&](std::uint64_t, std::uint64_t) { cancelled.store(true, std::memory_order_release); };
            } else if (race != "none" && race != "mismatch") {
                limits.progress = [&](std::uint64_t, std::uint64_t) {
                    if (injected) return;
                    injected = true;
                    if (race == "destination") {
                        if (::mkdirat(descriptor.Get(), outputName.c_str(), 0700) != 0)
                            throw std::runtime_error("test could not create a racing extraction destination");
                        HostDescriptor marker(::openat(descriptor.Get(), (outputName + "/preserve.txt").c_str(),
                            O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC | O_NOFOLLOW, 0600));
                        if (marker.Get() < 0) throw std::runtime_error("test could not create the racing destination marker");
                        const char markerBytes[] = "preserve";
                        if (::write(marker.Get(), markerBytes, sizeof(markerBytes) - 1) != static_cast<ssize_t>(sizeof(markerBytes) - 1))
                            throw std::runtime_error("test could not write the racing destination marker");
                    } else if (race == "replace") {
                        const auto backup = root.string() + ".original";
                        if (::rename(root.c_str(), backup.c_str()) != 0 || ::mkdir(root.c_str(), 0700) != 0)
                            throw std::runtime_error("test could not replace the trusted anchor path");
                    }
                };
            }
            const std::size_t descriptorsBefore = OpenDescriptorCount();
            const auto result = RxPkg::ExtractPlaintextMetadataAt(source, descriptor.Get(), identityPath, outputName, limits);
            const auto validation = RxPkg::ValidateGameDirectory(result.directory, result.titleId);
            const std::size_t descriptorsAfter = OpenDescriptorCount();
            std::cout << "{\"files\":" << result.files << ",\"bytes\":" << result.bytes
                      << ",\"directoryStructureValid\":" << (validation.directoryStructureValid ? "true" : "false")
                      << ",\"executableCompatibility\":" << Quote(RxPkg::ExecutableCompatibilityName(validation.executable))
                      << ",\"preliminaryExecutableCandidate\":" << (validation.executable == RxPkg::ExecutableCompatibility::Candidate ? "true" : "false")
                      << ",\"gameInputEligible\":" << (validation.gameInputEligible ? "true" : "false")
                      << ",\"fullConversionReady\":" << (validation.fullConversionReady ? "true" : "false")
                      << ",\"directoryValidationDiagnostic\":" << Quote(validation.diagnostic)
                      << ",\"descriptorCountBefore\":" << descriptorsBefore
                      << ",\"descriptorCountAfter\":" << descriptorsAfter
                      << ",\"output\":" << Quote(result.directory.string()) << "}\n";
            return 0;
        }
        if (mode == "resolve-sandbox-alias" && argc == 5) {
            const auto resolution = RxPkg::Internal::ResolveTrustedSystemAliasPath(argv[2], argv[3], argv[4]);
            std::cout << "{\"path\":" << Quote(resolution.path.string())
                      << ",\"trustedAliasResolved\":" << (resolution.trustedAliasResolved ? "true" : "false") << "}\n";
            return 0;
        }
        if (mode == "extract-sandbox-alias" && argc == 7) {
            const auto resolution = RxPkg::Internal::ResolveTrustedSystemAliasPath(argv[3], argv[4], argv[5]);
            if (!resolution.trustedAliasResolved) throw std::runtime_error("test sandbox alias target is not trusted");
            RxPkg::ExtractLimits limits;
            limits.chunkBytes = 4096;
            const auto output = resolution.path / argv[6];
            const auto result = RxPkg::ExtractPlaintextMetadata(argv[2], output, limits);
            std::cout << "{\"trustedAliasResolved\":true,\"files\":" << result.files
                      << ",\"bytes\":" << result.bytes << ",\"output\":" << Quote(output.string()) << "}\n";
            return 0;
        }
        if (mode == "format-path-error" && argc == 6) {
            const auto result = RxPkg::Internal::FormatOutputTraversalDiagnostic(
                "output parent traversal failed", 4, argv[4], std::stoi(argv[2]),
                std::string(argv[5]) == "1", std::string(argv[3]) == "1");
            std::cout << result << '\n';
            return 0;
        }
        if (mode == "extract-cancel" && argc == 4) {
            std::atomic_bool cancelled{false};
            RxPkg::ExtractLimits limits;
            limits.chunkBytes = 4096;
            limits.cancelled = &cancelled;
            limits.progress = [&](std::uint64_t, std::uint64_t) { cancelled.store(true, std::memory_order_release); };
            RxPkg::ExtractPlaintextMetadata(argv[2], argv[3], limits);
            return 3;
        }
        if (mode == "extract-no-space" && argc == 4) {
            RxPkg::ExtractLimits limits;
            limits.freeStorageReserve = std::numeric_limits<std::uint64_t>::max();
            RxPkg::ExtractPlaintextMetadata(argv[2], argv[3], limits);
            return 3;
        }
        if (mode == "extract-large-chunk" && argc == 4) {
            RxPkg::ExtractLimits limits;
            limits.chunkBytes = 5u << 20;
            RxPkg::ExtractPlaintextMetadata(argv[2], argv[3], limits);
            return 3;
        }
        if (mode == "source-ownership" && argc == 4) {
            const std::size_t baseline = OpenDescriptorCount();
            {
                RxPkg::PackageSource owner(argv[2]);
                for (unsigned iteration = 0; iteration < 64; ++iteration) {
                    RxPkg::PackageSource next(argv[2]);
                    owner = std::move(next);
                    if (owner.Size() == 0) throw std::runtime_error("moved package source lost its file state");
                }
            }
            const std::size_t afterMoves = OpenDescriptorCount();
            for (unsigned iteration = 0; iteration < 64; ++iteration) {
                try {
                    RxPkg::PackageSource invalid(argv[3]);
                    static_cast<void>(invalid.Size());
                    throw std::runtime_error("directory unexpectedly opened as a package source");
                } catch (const std::runtime_error& error) {
                    if (std::string(error.what()).find("must be a readable regular file") == std::string::npos) throw;
                }
            }
            const std::size_t afterFailures = OpenDescriptorCount();
            std::cout << "{\"baseline\":" << baseline << ",\"afterMoves\":" << afterMoves
                      << ",\"afterConstructorFailures\":" << afterFailures << "}\n";
            return baseline == afterMoves && baseline == afterFailures ? 0 : 1;
        }
        if ((mode == "extract-destination-race" || mode == "extract-source-replace" || mode == "extract-source-modify" ||
             mode == "extract-stage-replace" ||
             mode == "extract-parent-symlink-race") && argc == 4) {
            bool changed = false;
            RxPkg::ExtractLimits limits;
            limits.chunkBytes = 4096;
            limits.progress = [&](std::uint64_t, std::uint64_t) {
                if (changed) return;
                changed = true;
                if (mode == "extract-destination-race") {
                    std::filesystem::create_directory(argv[3]);
                    std::ofstream sentinel(std::filesystem::path(argv[3]) / "preserve.txt");
                    sentinel << "created during extraction";
                } else if (mode == "extract-parent-symlink-race") {
                    const auto parent = std::filesystem::path(argv[3]).parent_path();
                    const auto backup = parent.string() + ".original";
                    std::filesystem::rename(parent, backup);
                    std::filesystem::create_directory_symlink(backup, parent);
                } else if (mode == "extract-source-replace") {
                    const std::filesystem::path source = argv[2];
                    const auto backup = source.string() + ".original";
                    std::filesystem::rename(source, backup);
                    std::ofstream replacement(source, std::ios::binary);
                    replacement << "replacement source";
                } else if (mode == "extract-source-modify") {
                    std::ofstream modified(argv[2], std::ios::binary | std::ios::trunc);
                    modified << "modified source";
                } else {
                    const auto parent = std::filesystem::path(argv[3]).parent_path();
                    const std::string prefix = std::filesystem::path(argv[3]).filename().string() + ".rxpkg-stage-";
                    std::filesystem::path stage;
                    for (const auto& entry : std::filesystem::directory_iterator(parent)) {
                        if (entry.path().filename().string().starts_with(prefix)) { stage = entry.path(); break; }
                    }
                    if (stage.empty()) throw std::runtime_error("cannot locate extraction stage for replacement regression");
                    std::filesystem::remove_all(stage);
                    std::filesystem::create_directory(stage);
                    std::ofstream sentinel(stage / "do-not-delete.txt");
                    sentinel << "unrelated replacement directory";
                }
            };
            static_cast<void>(RxPkg::ExtractPlaintextMetadata(argv[2], argv[3], limits));
            return 3;
        }
        if (mode == "validate-game" && (argc == 3 || argc == 4)) {
            const auto validation = RxPkg::ValidateGameDirectory(argv[2], argc == 4 ? argv[3] : "");
            std::cout << "{\"directoryStructureValid\":" << (validation.directoryStructureValid ? "true" : "false")
                      << ",\"executable\":" << Quote(RxPkg::ExecutableCompatibilityName(validation.executable))
                      << ",\"gameInputEligible\":" << (validation.gameInputEligible ? "true" : "false")
                      << ",\"fullConversionReady\":" << (validation.fullConversionReady ? "true" : "false")
                      << ",\"titleId\":" << Quote(validation.titleId) << ",\"diagnostic\":" << Quote(validation.diagnostic) << "}\n";
            return 0;
        }
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
