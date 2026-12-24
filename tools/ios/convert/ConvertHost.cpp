#include "Convert.hpp"
#include <chrono>
#include <cstdlib>
#include <iostream>
#include <string>

int main(int argc, char** argv) {
    if (argc < 8 || argc > 10) {
        std::cerr << "usage: convert_host <game-directory> <base.ipa> <work-directory> <output.ipa> <output.zip> <rx-include> <jobs> [parts [PlayerUpdate.zip]]\n";
        return 2;
    }
    try {
        RxConvert::ConvertOptions options;
        options.jobs = static_cast<unsigned>(std::stoul(argv[7]));
        if (argc >= 9) options.parts = std::stoul(argv[8]);
        if (argc == 10) options.playerUpdate = argv[9];
        if (const char* cache = std::getenv("RX_CONVERT_CACHE"); cache != nullptr && *cache != '\0') options.cache = cache;
        options.authorizeCompilation = [](const RxConvert::CompilePreflight& preflight) {
            std::cerr << "compile preflight: " << preflight.verifiedHits << " verified hits, " << preflight.misses.size()
                      << " misses, " << preflight.uncachedCppSourceBytes << " uncached C++ bytes. Type COMPILE to authorize.\n";
            std::string response;
            return static_cast<bool>(std::getline(std::cin, response)) && response == "COMPILE";
        };
        const auto headers = RxToolchain::LoadHeaders(std::filesystem::path(argv[6]) / "rx");
        const auto start = std::chrono::steady_clock::now();
        const auto report = RxConvert::ConvertGame(argv[1], argv[2], argv[3], argv[4], argv[5], headers, options,
            [](const std::string& message) { std::cerr << message << '\n'; });
        std::cout << "{\"titleId\":\"" << report.titleId << "\",\"libraryLayout\":" << (report.package.libraryLayout ? "true" : "false") << ",\"functions\":" << report.functions << ",\"recoveredEntries\":" << report.recoveredEntries << ",\"instructions\":" << report.instructions
                  << ",\"untranslated\":" << report.untranslated << ",\"sources\":" << report.sources << ",\"reused\":" << report.reused << ",\"libraries\":" << report.link.plan.libraries.size()
                  << ",\"ipaSHA256\":\"" << report.package.ipaSHA256 << "\",\"librarySHA256\":\"" << report.package.library.sha256
                  << "\",\"zipSHA256\":\"" << report.stored.sha256 << "\",\"stages\":{";
        for (std::size_t index = 0; index < report.stages.size(); ++index)
            std::cout << (index ? "," : "") << '"' << report.stages[index].name << "\":" << report.stages[index].seconds;
        std::cout << "},\"seconds\":" << std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count() << "}\n";
        return 0;
    } catch (const std::exception& error) {
        std::cerr << "convert: " << error.what() << '\n';
        return 1;
    }
}
