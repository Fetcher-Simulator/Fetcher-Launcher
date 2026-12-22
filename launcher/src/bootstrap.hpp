#pragma once
#include "native_platform.hpp"
namespace fetcher {
inline constexpr char launcherReleaseUrl[] =
    "https://api.github.com/repos/Fetcher-Simulator/Fetcher-Launcher/releases/tags/fetcher-launcher";
Json launcherAsset(const Json &release);
Json clientChannel(const fs::path &root);
Json clientPolicy(const fs::path &root);
void ensureBaseConfiguration(const fs::path &root);
// Alternate release endpoints are supplied only by the headless loopback test entry point.
Json bootstrapInstall(const fs::path &root, const Log &log = {},
                      const std::string &launcherUrl = launcherReleaseUrl,
                      const std::string &clientUrl = "");
}
