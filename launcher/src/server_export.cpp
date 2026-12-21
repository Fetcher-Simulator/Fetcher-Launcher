#include "server_export.hpp"
#include "server_manifest.hpp"

#include <miniz.h>
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <iomanip>
#include <map>
#include <memory>
#include <regex>
#include <set>
#include <sstream>

namespace fetcher {
namespace {
constexpr auto GiB = 1024ull * 1024 * 1024;
const std::set<std::string> vanillaFiles = {
    "morrowind.esm", "tribunal.esm", "bloodmoon.esm", "morrowind.bsa", "tribunal.bsa", "bloodmoon.bsa",
    "builtin.omwscripts"};
const std::set<std::string> assetFolders = {
    "animations", "bookart", "fonts", "icons", "l10n", "meshes", "music", "scripts", "shaders",
    "sound", "splash", "textures", "video"};
const std::set<std::string> blockedExtensions = {
    ".exe", ".dll", ".com", ".bat", ".cmd", ".ps1", ".psm1", ".psd1", ".msi", ".msp", ".scr", ".cpl",
    ".lnk", ".url", ".hta", ".vbs", ".vbe", ".wsf", ".wsh", ".pif", ".reg", ".py", ".jar"};

void need(bool condition, const std::string &message) {
    if (!condition)
        throw std::runtime_error(message);
}

std::string trim(std::string value) {
    auto first = value.find_first_not_of(" \t\r");
    if (first == std::string::npos)
        return {};
    return value.substr(first, value.find_last_not_of(" \t\r") - first + 1);
}

struct Config {
    std::vector<fs::path> data;
    fs::path localData;
    std::vector<std::string> plugins, groundcover, archives, fallbacks;
    std::string encoding = "win1252";
};

void readConfig(const fs::path &path, Config &config, std::set<fs::path> &visited) {
    need(visited.size() < 32 && visited.insert(path).second, "Configuration includes repeat or form a cycle.");
    noLinks(path);
    auto text = read(path);
    if (text.rfind("\xef\xbb\xbf", 0) == 0)
        text.erase(0, 3);
    std::istringstream input(text);
    std::vector<fs::path> includes;
    std::vector<std::pair<std::string, std::string>> entries;
    std::string line;
    while (std::getline(input, line)) {
        auto separator = line.find('=');
        if (separator == std::string::npos)
            continue;
        auto key = trim(line.substr(0, separator));
        auto value = trim(line.substr(separator + 1));
        if (value.empty() || key.empty() || key.front() == '#')
            continue;
        if (value.front() == '"') {
            std::istringstream quoted(value);
            quoted >> std::quoted(value, '"', '&');
            need(bool(quoted), "Invalid quoted value in openmw.cfg.");
        } else
            value = trim(value.substr(0, value.find('#')));
        if (!value.empty())
            entries.emplace_back(std::move(key), std::move(value));
    }
    for (const auto &[key, value] : entries) {
        if (key != "replace")
            continue;
        if (value == "data") config.data.clear();
        if (value == "content") config.plugins.clear();
        if (value == "groundcover") config.groundcover.clear();
        if (value == "fallback-archive") config.archives.clear();
        if (value == "fallback") config.fallbacks.clear();
    }
    for (const auto &[key, value] : entries) {
        if (key == "data" || key == "data-local" || key == "config") {
            need(value.front() != '?', "Use explicit paths in the exported configuration's data and config entries.");
            auto target = (path.parent_path() / fs::path(wide(value))).lexically_normal();
            if (key == "data") config.data.push_back(target);
            if (key == "data-local") config.localData = target;
            if (key == "config") includes.push_back(target / "openmw.cfg");
        } else if (key == "content") config.plugins.push_back(value);
        else if (key == "groundcover") config.groundcover.push_back(value);
        else if (key == "fallback-archive") config.archives.push_back(value);
        else if (key == "fallback") config.fallbacks.push_back(value);
        else if (key == "encoding") config.encoding = value;
    }
    for (const auto &include : includes)
        readConfig(include, config, visited);
}

Config loadConfig(const fs::path &path) {
    Config config;
    std::set<fs::path> visited;
    readConfig(fs::absolute(path).lexically_normal(), config, visited);
    if (!config.localData.empty() && fs::is_directory(config.localData))
        config.data.push_back(config.localData);
    need(!config.plugins.empty(), "Choose an openmw.cfg with an enabled load order.");
    return config;
}

bool isGameData(const fs::path &root) {
    return fs::is_regular_file(root / "Morrowind.esm") && fs::is_regular_file(root / "Morrowind.bsa");
}

struct Source {
    std::string relative;
    fs::path file;
    std::uintmax_t bytes;
};

std::map<std::string, Source> collectMods(const Config &config) {
    std::set<std::string> required;
    for (const auto *list : {&config.plugins, &config.groundcover, &config.archives})
        for (const auto &name : *list) {
            auto relative = safeRelative(name);
            need(relative == relative.filename(), "Invalid plugin or archive name.");
            if (!vanillaFiles.count(lower(name)))
                required.insert(lower(name));
        }
    std::map<std::string, Source> files;
    for (const auto &root : config.data) {
        noLinks(root);
        need(fs::is_directory(root), "Missing data directory: " + utf8(root.wstring()));
        if (lower(utf8(root.filename().wstring())) == "vfs-mw")
            continue;
        if (isGameData(root)) {
            for (const auto &name : required)
                need(!fs::exists(root / wide(name)),
                     "Move required mods out of the owned Morrowind Data Files folder before exporting: " + name);
            continue;
        }
        // Keep the effective file for each VFS path, including data-local overrides.
        for (auto it = fs::recursive_directory_iterator(root); it != fs::recursive_directory_iterator(); ++it) {
            auto path = it->path().lexically_relative(root);
            auto first = lower(utf8(path.begin()->wstring()));
            if (it->is_directory()) {
                if (!assetFolders.count(first) || it->is_symlink())
                    it.disable_recursion_pending();
                else
                    noLinks(it->path());
                continue;
            }
            if (!it->is_regular_file() || it->is_symlink())
                continue;
            auto name = utf8(path.generic_wstring());
            auto key = lower(name);
            if ((!assetFolders.count(first) && !required.count(key)) ||
                blockedExtensions.count(lower(utf8(path.extension().wstring()))))
                continue;
            safeRelative(name);
            noLinks(it->path());
            files.insert_or_assign(key, Source{name, it->path(), it->file_size()});
            need(files.size() <= 100000, "Mod pack exceeds the ZIP file-count limit.");
        }
    }
    for (const auto &name : required)
        need(files.count(name) != 0, "A required plugin or archive is missing from the mod pack: " + name);
    need(!files.empty(), "No exportable mods were found in the configured mod folders.");
    return files;
}
}

Json exportServerZip(const fs::path &configPath, const fs::path &output, const Log &log) {
    const auto config = loadConfig(configPath);
    const auto files = collectMods(config);
    noLinks(output);
    need(fs::is_directory(output.parent_path()) && !fs::exists(output),
         "Choose an existing output folder and a pack version with no ZIP yet.");
    std::uintmax_t total = 0;
    for (const auto &[key, file] : files) {
        need(file.bytes <= 2 * GiB && total <= 8 * GiB - file.bytes, "Unpacked mod pack exceeds the supported size.");
        total += file.bytes;
    }
    const auto space = diskSpace(output.parent_path());
    if (space.at("availableBytes").is_number_unsigned())
        need(total <= space.at("availableBytes").get<std::uintmax_t>(), "Insufficient output disk space.");
    auto stage = output;
    stage += L".tmp-" + std::to_wstring(std::chrono::steady_clock::now().time_since_epoch().count());
    auto close = [](FILE *file) { fclose(file); };
    mz_zip_archive zip{};
    bool writing = false;
    try {
        std::unique_ptr<FILE, decltype(close)> destination(_wfopen(longPath(stage).c_str(), L"wb"), close);
        need(destination != nullptr, "Could not create ZIP in the selected folder.");
        need(mz_zip_writer_init_cfile(&zip, destination.get(), MZ_ZIP_FLAG_WRITE_ZIP64) != 0,
             "Could not initialize mod pack ZIP.");
        writing = true;
        std::size_t count = 0;
        for (const auto &[key, file] : files) {
            std::unique_ptr<FILE, decltype(close)> input(_wfopen(longPath(file.file).c_str(), L"rb"), close);
            const auto entry = "Data Files/" + file.relative;
            need(input != nullptr && mz_zip_writer_add_cfile(&zip, entry.c_str(), input.get(), file.bytes,
                     nullptr, nullptr, 0, MZ_BEST_SPEED, nullptr, 0, nullptr, 0) != 0,
                 "Could not write ZIP entry: " + file.relative);
            if (log && (++count % 100 == 0 || count == files.size()))
                log("Packed " + std::to_string(count) + " / " + std::to_string(files.size()) + " files.\n");
        }
        need(mz_zip_writer_finalize_archive(&zip) != 0, "Could not finish the mod pack ZIP.");
        mz_zip_writer_end(&zip);
        writing = false;
        destination.reset();
        const auto bytes = fs::file_size(stage);
        need(bytes <= 4 * GiB, "Mod pack ZIP exceeds the supported download size.");
        const auto digest = sha256(stage);
        need(MoveFileW(longPath(stage).c_str(), longPath(output).c_str()) != 0,
             "Could not publish the completed ZIP. Check whether the destination already exists.");
        return {{"zip", utf8(output.wstring())}, {"config", utf8(configPath.wstring())},
                {"bytes", bytes}, {"expandedBytes", total}, {"sha256", digest},
                {"content", config.plugins}, {"groundcover", config.groundcover},
                {"archives", config.archives}, {"fallbacks", config.fallbacks}, {"encoding", config.encoding}};
    } catch (...) {
        if (writing)
            mz_zip_writer_end(&zip);
        std::error_code ec;
        fs::remove(stage, ec);
        throw;
    }
}

Json exportServerProfile(const Json &request, const Json &archive, const Log &log) {
    const auto folder = fs::absolute(fs::path(wide(request.at("folder"))));
    const auto configPath = fs::absolute(fs::path(wide(request.at("config")))).lexically_normal();
    const auto config = loadConfig(configPath);
    Json profile = {{"schemaVersion", 1}, {"id", request.at("id")}, {"version", request.at("version")},
        {"name", request.at("name")}, {"host", request.at("host")}, {"port", request.at("port")},
        {"content", config.plugins}, {"groundcover", config.groundcover}, {"encoding", config.encoding}};
    if (!config.archives.empty()) profile["fallbackArchives"] = config.archives;
    profile["fallbacks"] = config.fallbacks;
    if (request.at("method") == "zip") {
        need(archive.is_object() && archive.contains("zip") &&
                 archive.at("config") == utf8(configPath.wstring()) && archive.at("content") == config.plugins &&
                 archive.at("archives") == config.archives && archive.at("groundcover") == config.groundcover,
             "Create a ZIP for the current configuration before saving the profile.");
        auto path = fs::path(wide(archive.at("zip")));
        noLinks(path);
        need(sha256(path) == archive.at("sha256"), "The exported ZIP changed. Create a new pack before publishing.");
        const auto url = request.at("url").get<std::string>();
        validateDownloadUrl(url);
        profile["packages"] = Json::array({{{"id", "server-mod-pack"}, {"name", request.at("name")},
            {"url", url}, {"sha256", archive.at("sha256")}, {"archiveFormat", "zip"},
            {"downloadBytes", archive.at("bytes")}, {"expandedBytes", archive.at("expandedBytes")},
            {"dataDirs", Json::array({"Data Files"})}}});
    } else {
        const auto listPath = request.at("umoList").get<std::string>();
        need(!listPath.empty(), "Choose an existing UMO JSON list.");
        const auto input = fs::path(wide(listPath));
        noLinks(input);
        const auto list = readJson(input, 2 * 1024 * 1024);
        profile["umoMods"] = list.is_array() ? list : list.at("mods");
    }
    const auto encoded = profile.dump(2);
    auto normalized = normalizeDiscoveredManifest(encoded, textSha256(encoded), profile.at("host"), profile.at("port"));
    need(!normalized.at("packages").empty(), "Provide at least one required archive.");
    for (const auto &package : normalized.at("packages"))
        if (package.contains("url"))
            validateDownloadUrl(package.at("url"));
    noLinks(folder);
    need(fs::is_directory(folder), "Choose an existing output folder.");
    const auto output = folder / "launcher-profile.json";
    noLinks(output);
    if (fs::exists(output))
        need(readJson(output).value("id", "") == profile.at("id"),
             "This output folder already has a profile for a different server.");
    writeAtomic(output, encoded);
    if (log)
        log("Saved " + utf8(output.wstring()) + ".\n");
    return {{"profilePath", utf8(output.wstring())}};
}
}
