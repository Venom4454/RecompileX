#ifndef RX_IOS_SANDBOX_PATH_HPP
#define RX_IOS_SANDBOX_PATH_HPP

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstddef>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>

namespace RxPkg::Internal {

struct SandboxPathResolution {
    std::filesystem::path path;
    bool trustedAliasResolved = false;
};

inline SandboxPathResolution ResolveTrustedSystemAliasPath(const std::filesystem::path& absolutePath,
                                                            std::string_view linkTarget,
                                                            const std::filesystem::path& privateRoot = "/private") {
    SandboxPathResolution result{absolutePath, false};
    if (!absolutePath.is_absolute() || !privateRoot.is_absolute()) return result;
    const auto relative = absolutePath.relative_path();
    auto component = relative.begin();
    if (component == relative.end() || (*component != "var" && *component != "tmp")) return result;
    const std::string alias = component->string();
    std::filesystem::path aliasRoot;
    const std::string relativeTarget = "private/" + alias;
    const std::string absoluteTarget = "/private/" + alias;
    if (linkTarget == relativeTarget || linkTarget == absoluteTarget) {
        aliasRoot = privateRoot / alias;
    } else if (alias == "tmp" && (linkTarget == "private/var/tmp" || linkTarget == "/private/var/tmp")) {
        aliasRoot = privateRoot / "var" / "tmp";
    } else {
        return result;
    }
    std::filesystem::path resolved = aliasRoot;
    for (++component; component != relative.end(); ++component) resolved /= *component;
    result.path = resolved.lexically_normal();
    result.trustedAliasResolved = true;
    return result;
}

inline std::string FormatOutputTraversalDiagnostic(std::string_view action, std::size_t componentIndex,
                                                    std::string_view component, int error,
                                                    bool trustedAliasResolved, bool symbolicLink = false) {
    const bool uuid = component.size() == 36 && component[8] == '-' && component[13] == '-' &&
        component[18] == '-' && component[23] == '-' &&
        std::all_of(component.begin(), component.end(), [](unsigned char value) {
            return value == '-' || std::isxdigit(value) != 0;
        });
    std::string safeName;
    if (uuid) {
        safeName = "<sandbox-id redacted>";
    } else {
        safeName.reserve(component.size());
        for (char character : component) {
            const auto value = static_cast<unsigned char>(character);
            if (value >= 0x20 && value <= 0x7e && value != '\'' && value != '\\') safeName.push_back(static_cast<char>(value));
            else safeName.push_back('?');
        }
        if (safeName.size() > 72) safeName = safeName.substr(0, 72) + "...";
    }
    std::string classification = "filesystem error";
    if (symbolicLink || error == ELOOP) classification = "symbolic-link component";
    else if (error == ENOENT) classification = "missing directory";
    else if (error == ENOTDIR) classification = "non-directory component";
    else if (error == EACCES || error == EPERM) classification = "permission failure";
    return std::string(action) + " at component[" + std::to_string(componentIndex) + "] '" + safeName + "': " +
        classification + " (errno " + std::to_string(error) + ": " + std::strerror(error) +"); trusted sandbox alias resolved=" +
        (trustedAliasResolved ? "yes" : "no");
}

inline std::string FormatApplicationAnchorDiagnostic(std::string_view stage, std::string_view action,
                                                      std::string_view component, int error,
                                                      bool anchorEstablished) {
    std::string safeName;
    safeName.reserve(component.size());
    for (char character : component) {
        const auto value = static_cast<unsigned char>(character);
        if (value >= 0x20 && value <= 0x7e && value != '\'' && value != '\\') safeName.push_back(static_cast<char>(value));
        else safeName.push_back('?');
    }
    if (safeName.size() > 72) safeName = safeName.substr(0, 72) + "...";
    return "extraction stage " + std::string(stage) + ": " + std::string(action) + " at component '" + safeName +
        "' (errno " + std::to_string(error) + ": " + std::strerror(error) +"); trusted application anchor established=" +
        (anchorEstablished ? "yes" : "no");
}

}

#endif
