#include "bootstrap.hpp"
#include "install_transaction.hpp"
#include <windows.h>
#include "../resources/resource.h"
#include <chrono>
#include <fstream>
#include <regex>
#include <set>
namespace fetcher {
void ensureBaseConfiguration(const fs::path &root) {
    if (fs::exists(root / "openmw.cfg"))
        return;
    auto folder = utf8(ordinaryPath(root).generic_wstring());
    if (folder.find_first_of("\"\r\n") != std::string::npos)
        throw std::runtime_error("Invalid installation configuration path.");
    fs::create_directories(root / "userdata");
    writeAtomic(root / "openmw.cfg",
                "# Fetcher first-install configuration anchor.\nresources=\"" + folder +
                    "/resources\"\nuser-data=\"" + folder + "/userdata\"\n");
}
namespace {
void need(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}
Json embeddedDefault(int id, Json fallback) {
    const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
    if (!resource) return fallback; // Native test binaries and legacy setup do not embed launcher resources.
    const auto loaded = LoadResource(nullptr, resource);
    const auto data = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
    const auto size = SizeofResource(nullptr, resource);
    need(data && size, "Embedded configuration is unreadable.");
    return parseJson(std::string(data, size));
}
Json asset(const Json &release, const std::string &name) {
    need(release.at("assets").is_array(), "Release has no asset list.");
    Json result;
    for (const auto &entry : release.at("assets")) {
        if (entry.at("name") != name)
            continue;
        need(result.is_null(), "Release contains duplicate setup assets.");
        auto digest = entry.at("digest").get<std::string>();
        need(std::regex_match(digest, std::regex("sha256:[0-9a-f]{64}")),
             "Setup requires a GitHub SHA-256 digest for " + name);
        auto downloadUrl = entry.at("browser_download_url").get<std::string>();
        validateDownloadUrl(downloadUrl);
        result = {{"url", downloadUrl}, {"sha256", digest.substr(7)},
                  {"downloadBytes", entry.value("size", Json())},
                  {"commit", release.value("target_commitish", "")}};
    }
    need(!result.is_null(), "Setup release is missing " + name);
    return result;
}
std::string clientRelease(const Json &channel) {
    auto repository = channel.at("clientRepository").get<std::string>();
    auto tag = channel.at("clientReleaseTag").get<std::string>();
    need(std::regex_match(repository, std::regex("[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+")) &&
             std::regex_match(tag, std::regex("[A-Za-z0-9_.-]+")),
         "Invalid client release in the verified setup package.");
    return "https://api.github.com/repos/" + repository + "/releases/tags/" + tag;
}
void executable(const fs::path &path) {
    noLinks(path);
    need(fs::is_regular_file(path) && fs::file_size(path) >= 64,
         "Setup package is missing a Windows executable.");
    std::ifstream input(path, std::ios::binary);
    unsigned char header[64]{};
    input.read(reinterpret_cast<char *>(header), sizeof(header));
    need(bool(input), "Could not read a setup executable header.");
    std::uint64_t offset = std::uint32_t(header[60]) | (std::uint32_t(header[61]) << 8) |
                           (std::uint32_t(header[62]) << 16) | (std::uint32_t(header[63]) << 24);
    need(header[0] == 'M' && header[1] == 'Z' && offset <= fs::file_size(path) - 6,
         "Setup package contains an invalid Windows executable.");
    input.seekg(static_cast<std::streamoff>(offset));
    unsigned char signature[6];
    input.read(reinterpret_cast<char *>(signature), sizeof(signature));
    need(bool(input) && signature[0] == 'P' && signature[1] == 'E' && signature[2] == 0 &&
             signature[3] == 0 && signature[4] == 0x64 && signature[5] == 0x86,
         "Setup requires Windows x64 executables.");
}
void inventoryContains(const fs::path &stage, const std::string &manifest,
                       const std::set<std::string> &required) {
    auto inventory = readJson(stage / manifest);
    std::set<std::string> found;
    for (const auto &record : inventory.at("files"))
        found.insert(lower(record.at("path")));
    for (const auto &name : required)
        need(found.count(name) != 0, "Setup inventory is missing " + name);
}
}
Json clientChannel(const fs::path &root) {
    const auto path = root / "fetcher-update-channel.json";
    if (fs::exists(path)) return readJson(path);
    return embeddedDefault(IDR_CHANNEL,
                    {{"clientRepository", "Fetcher-Simulator/Fetcher-Simulator"},
                     {"clientReleaseTag", "Fetcher-Simulator-Experimental"},
                     {"clientAssetName", "fetcher-simulator.zip"}});
}
Json clientPolicy(const fs::path &root) {
    const auto path = root / "fetcher-client-protection-policy.json";
    if (fs::exists(path)) return readJson(path);
    return embeddedDefault(IDR_POLICY, Json::object());
}
Json launcherAsset(const Json &release) {
    auto reference = asset(release, "FetcherLauncher.exe");
    const auto &bytes = reference.at("downloadBytes");
    need(bytes.is_number_unsigned() && bytes > 0 && bytes <= 128 * 1024 * 1024,
         "Missing or invalid GitHub launcher asset size.");
    reference["source"] = "Fetcher-Simulator/Fetcher-Launcher@fetcher-launcher";
    return reference;
}
Json bootstrapInstall(const fs::path &directory, const Log &log, const std::string &launcherUrl,
                      const std::string &clientUrl) {
    need(!directory.empty(), "Choose an installation folder.");
    auto root = longPath(directory);
    need(ordinaryPath(root) != ordinaryPath(root).root_path(),
         "Choose a dedicated installation folder, not a drive root.");
    noLinks(root);
    InstallLock lock(root);
    assertGameStopped(root);
    recoverInstallTransactions(root);
    auto managed = root / "_fetcher_launcher";
    const auto channel = clientChannel(root);
    const auto policy = clientPolicy(root);
    if (log) log("Checking the Fetcher Launcher release.\n");
    const auto launcher = launcherAsset(parseJson(httpGet(launcherUrl)));
    installLauncher(root, launcher, log);
    if (log) log("Checking the game client release.\n");
    const auto client = asset(parseJson(httpGet(clientUrl.empty() ? clientRelease(channel) : clientUrl)),
                              channel.at("clientAssetName"));
    auto hash = client.at("sha256").get<std::string>();
    auto staging = managed / "staging";
    auto archive = staging / ("bootstrap-" + hash + ".zip");
    download(client.at("url"), archive, hash, log, {}, client.value("downloadBytes", std::uint64_t{0}));
    auto stamp = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    auto stage = staging / ("bootstrap-" + stamp);
    try {
        extractZip(archive, stage);
        inventoryContains(stage, "fetcher-client-files.json",
                          {"openmw.exe", "openmw-wizard.exe", "openmw-iniimporter.exe",
                           "qt6core.dll", "qt6gui.dll", "qt6widgets.dll", "qt6svg.dll",
                           "platforms/qwindows.dll", "imageformats/qsvg.dll",
                           "iconengines/qsvgicon.dll", "qt.conf"});
        executable(stage / "openmw.exe");
        executable(stage / "openmw-wizard.exe");
        executable(stage / "openmw-iniimporter.exe");
        need(fs::is_directory(stage / "resources" / "vfs-mw"),
             "Client setup package is missing resources/vfs-mw.");
        if (log) log("Installing verified game client.\n");
        installTransaction(root, stage, policy, false);
        writeAtomic(managed / "client.json", client.dump(2));
        removeManaged(staging, stage);
        fs::remove(archive);
    } catch (...) {
        if (fs::exists(stage)) removeManaged(staging, stage);
        throw;
    }
    ensureBaseConfiguration(root);
    if (log)
        log("Setup complete. Select your owned Morrowind Data Files and a server profile in the "
            "launcher.\n");
    return {{"installRoot", utf8(ordinaryPath(root).wstring())},
            {"launcher", utf8(ordinaryPath(root / "FetcherLauncher.exe").wstring())},
            {"launcherRelease", launcher},
            {"client", client},
            {"installed", true}};
}
}
