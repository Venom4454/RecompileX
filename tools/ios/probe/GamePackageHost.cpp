#include "GamePackage.hpp"
#include "../convert/LinkedGameRecovery.hpp"
#include <iostream>
#include <string>

namespace {

void PrintLibrary(const RxIpa::GameLibrary& library) {
    std::cout << "{\"sha256\":\"" << library.sha256 << "\",\"bytes\":" << library.bytes
              << ",\"minimumOS\":" << library.minimumOS << ",\"sdk\":" << library.sdk
              << ",\"codeSignature\":" << (library.codeSignature ? "true" : "false")
              << ",\"dependencies\":" << library.dependencies.size() << "}";
}

}

int main(int argc, char** argv) {
    try {
        const std::string mode = argc > 1 ? argv[1] : "";
        if (mode == "package" && argc == 6) {
            const auto package = RxIpa::PackageGame(argv[2], argv[3], argv[4], argv[5], RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"ipaSHA256\":\"" << package.ipaSHA256 << "\",\"ipaBytes\":" << package.ipaBytes
                      << ",\"ipaEntries\":" << package.ipaEntries << ",\"baseEntries\":" << package.base.entries
                      << ",\"appRoot\":\"" << package.base.appRoot << "\",\"replaced\":"
                      << (package.base.hasGameLibrary ? "true" : "false") << ",\"library\":";
            PrintLibrary(package.library);
            std::cout << "}\n";
            return 0;
        }
        if (mode == "library" && (argc == 8 || argc == 9)) {
            RxIpa::PackageOptions options;
            options.game = {argv[6], argv[7]};
            if (argc == 9) options.playerUpdate = argv[8];
            const auto package = RxIpa::PackageGame(argv[2], argv[3], argv[4], argv[5], options, RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"ipaSHA256\":\"" << package.ipaSHA256 << "\",\"libraryLayout\":" << (package.libraryLayout ? "true" : "false")
                      << ",\"playerUpdated\":" << (package.playerUpdated ? "true" : "false") << ",\"gameMember\":\"" << package.gameMember
                      << "\",\"games\":[";
            for (std::size_t index = 0; index < package.games.size(); ++index)
                std::cout << (index ? "," : "") << "\"" << package.games[index] << "\"";
            std::cout << "]}\n";
            return 0;
        }
        if (mode == "wrap" && argc == 5) {
            const auto wrapped = RxIpa::WrapStored(argv[2], argv[3], argv[4], RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"sha256\":\"" << wrapped.sha256 << "\",\"bytes\":" << wrapped.bytes
                      << ",\"innerSHA256\":\"" << wrapped.innerSHA256 << "\"}\n";
            return 0;
        }
        if (mode == "update" && argc == 6) {
            const auto package = RxIpa::UpdatePlayer(argv[2], argv[3], argv[4], argv[5], RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"ipaSHA256\":\"" << package.ipaSHA256 << "\",\"playerUpdated\":" << (package.playerUpdated ? "true" : "false")
                      << ",\"gameMember\":\"" << package.gameMember << "\",\"games\":[";
            for (std::size_t index = 0; index < package.games.size(); ++index)
                std::cout << (index ? "," : "") << "\"" << package.games[index] << "\"";
            std::cout << "]}\n";
            return 0;
        }
        if (mode == "install" && argc >= 6) {
            const std::vector<std::string> frameworks(argv + 6, argv + argc);
            const auto installed = RxIpa::InstallGameFile(argv[2], {argv[3], argv[4]}, argv[5], frameworks,
                                                           RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"library\":\"" << installed.library.filename().string() << "\",\"metadata\":\""
                      << installed.metadata.filename().string() << "\",\"sha256\":\"" << installed.sha256
                      << "\",\"bytes\":" << installed.bytes << "}\n";
            return 0;
        }
        if (mode == "sha256" && argc == 3) {
            std::cout << RxIpa::FileSha256(argv[2]) << '\n';
            return 0;
        }
        if (mode == "limits" && argc == 2) {
            const auto limits = RxIpa::GameArtifactStreamLimits();
            std::cout << "{\"libraryMemberBytes\":" << limits.entryBytes << ",\"expandedArchiveBytes\":" << limits.expandedBytes
                      << ",\"archiveBytes\":" << limits.archiveBytes << ",\"zip32MemberBytes\":4294967294}\n";
            return 0;
        }
        if (mode == "inspect-base" && argc == 3) {
            const auto base = RxIpa::InspectBase(argv[2], "RxPlayer", RxIpa::GameArtifactStreamLimits());
            std::cout << "{\"entries\":" << base.entries << ",\"expandedBytes\":" << base.expandedBytes
                      << ",\"hasGameLibrary\":" << (base.hasGameLibrary ? "true" : "false") << "}\n";
            return 0;
        }
        if (mode == "inspect-large" && argc == 3) {
            const auto library = RxIpa::InspectGameLibrary(argv[2], {}, RxIpa::GameArtifactStreamLimits());
            PrintLibrary(library);
            std::cout << '\n';
            return 0;
        }
        if ((mode == "persist-linked" || mode == "persist-linked-interrupt") && argc >= 9) {
            const std::vector<std::string> frameworks(argv + 9, argv + argc);
            const bool interrupt = mode == "persist-linked-interrupt";
            const auto checkpoint = [&](std::string_view value) {
                std::cerr << value << '\n';
                if (interrupt && value.starts_with("linked recovery copy progress:"))
                    throw std::runtime_error("injected recovery interruption after durable copy progress");
            };
            const auto saved = RxConvert::PersistLinkedGame(argv[2], argv[3], argv[4], argv[5], argv[6], argv[7], argv[8],
                                                              frameworks, RxIpa::GameArtifactStreamLimits(), checkpoint);
            std::cout << "{\"library\":\"" << saved.library.string() << "\",\"manifest\":\"" << saved.manifest.string()
                      << "\",\"sha256\":\"" << saved.sha256 << "\",\"bytes\":" << saved.bytes << "}\n";
            return 0;
        }
        return 2;
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
