#ifndef TOOLS_IOS_CONVERT_LINKEDGAMERECOVERY_HPP
#define TOOLS_IOS_CONVERT_LINKEDGAMERECOVERY_HPP

#include "../probe/GamePackage.hpp"

#include <filesystem>
#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace RxConvert {

struct LinkedGameArtifact {
    std::filesystem::path directory;
    std::filesystem::path library;
    std::filesystem::path manifest;
    std::string sha256;
    std::uint64_t bytes = 0;
};

using LinkedGameCheckpoint = std::function<void(std::string_view)>;

LinkedGameArtifact PersistLinkedGame(const std::filesystem::path& documents, const std::string& identifier,
                                     const std::filesystem::path& source, const std::filesystem::path& baseIpa,
                                     const std::string& executableName, const std::string& titleId,
                                     const std::string& title, const std::vector<std::string>& frameworks,
                                     const RxIpa::StreamLimits& limits = {},
                                     const LinkedGameCheckpoint& checkpoint = {});

}

#endif
