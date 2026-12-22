#include "install_transaction.hpp"
#include <windows.h>
#include "../resources/resource.h"
#include <cstring>
#include <fstream>
#include <algorithm>
#include <chrono>
#include <regex>
#include <set>
namespace fetcher {
namespace {
int crashAfter = 0;
DWORD launcherGeneration(const fs::path &path) {
    if (!fs::is_regular_file(path)) return 0;
    noLinks(path);
    auto module = LoadLibraryExW(path.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE);
    if (!module) return 0;
    DWORD generation = 0;
    auto resource = FindResourceW(module, MAKEINTRESOURCEW(IDR_LAUNCHER_GENERATION), RT_RCDATA);
    if (resource && SizeofResource(module, resource) == sizeof(generation)) {
        auto bytes = LockResource(LoadResource(module, resource));
        if (bytes) std::memcpy(&generation, bytes, sizeof(generation));
    }
    FreeLibrary(module);
    return generation;
}
void need(bool ok, const std::string &message) {
    if (!ok)
        throw std::runtime_error(message);
}
void verifyLauncher(const fs::path &path, const Json &release, DWORD minimum) {
    noLinks(path);
    need(fs::is_regular_file(path) && fs::file_size(path) == release.at("downloadBytes") &&
             sha256(path) == release.at("sha256"),
         "Launcher does not match the GitHub release size and SHA-256.");
    std::ifstream input(path, std::ios::binary);
    IMAGE_DOS_HEADER dos{};
    IMAGE_NT_HEADERS64 pe{};
    input.read(reinterpret_cast<char *>(&dos), sizeof(dos));
    need(input && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew >= LONG(sizeof(dos)),
         "Invalid launcher executable.");
    input.seekg(dos.e_lfanew);
    input.read(reinterpret_cast<char *>(&pe), sizeof(pe));
    need(input && pe.Signature == IMAGE_NT_SIGNATURE &&
             pe.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64 &&
             (pe.FileHeader.Characteristics & IMAGE_FILE_EXECUTABLE_IMAGE) &&
             !(pe.FileHeader.Characteristics & IMAGE_FILE_DLL) &&
             pe.OptionalHeader.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC &&
             pe.OptionalHeader.AddressOfEntryPoint != 0,
         "Launcher requires a Windows x64 executable.");
    const auto generation = launcherGeneration(path);
    need(generation >= 4 && generation >= minimum,
         "Missing or older launcher generation. Refusing to downgrade.");
}
bool allowed(const std::string &name, bool tools, const Json &policy) {
    if (!tools)
        return name == "fetcher-client-files.json" || !protectedClientPath(name, policy);
    static const std::set<std::string> names = {"apply-fetcher-public-test-config.bat",
                                                "apply-fetcher-public-test-config.ps1",
                                                "fetcher-canonical-fallbacks.cfg",
                                                "apply-fetcher-mod-compatibility.ps1",
                                                "apply-fetcher-zhi-compatibility.ps1",
                                                "fetcher-simulator-umo.json",
                                                "fetcher-client-patches.json",
                                                "fetcher-client-protection-policy.json",
                                                "fetcher-mod-compatibility-patches.json",
                                                "fetcher-update-channel.json",
                                                "fetcher_simulator_readme.txt",
                                                "install-fetcher-bardcraft-with-umo.bat",
                                                "install-fetcher-bardcraft-with-umo.ps1",
                                                "install-fetcher-client-mod-bundle.ps1",
                                                "install-fetcher-tester-tools.ps1",
                                                "setup-fetcher-updater.bat",
                                                "launch-fetcher-character.bat",
                                                "launch-fetcher-character.ps1",
                                                "update-fetcher-simulator.bat",
                                                "update-fetcher-simulator.ps1",
                                                "fetcherlauncher.exe",
                                                "fetcherlauncher-third-party-notices.txt",
                                                "ui/index.html",
                                                "ui/assets/fetcher-float.gif",
                                                "ui/assets/fetcher-float-right.gif",
                                                "ui/assets/potm2504a.jpg",
                                                "fetcher-tester-tools.json"};
    return lower(name) == launcherInventory || names.count(lower(name)) != 0;
}
std::string hashIfFile(const fs::path &path) {
    noLinks(path);
    if (!fs::exists(path))
        return "";
    need(fs::is_regular_file(path), "Update path is not a regular file.");
    return sha256(path);
}
bool validId(const std::string &id) {
    return std::regex_match(id, std::regex("tx-(tools|client)-[0-9]+"));
}
fs::path backupPath(const fs::path &root, const std::string &id) {
    need(validId(id), "Invalid update backup identifier.");
    auto path = longPath(root / "_fetcher_launcher" / "rollback" / id);
    noLinks(path);
    return path;
}
Json journal(const fs::path &backup) {
    auto value = readJson(backup / "transaction.json");
    need(value.value("schemaVersion", 0) == 1 && value.at("files").is_array() &&
             value.at("files").size() <= 100000,
         "Unsupported update recovery journal.");
    need(value.at("kind") == "tools" || value.at("kind") == "client",
         "Unknown update recovery kind.");
    need(utf8(backup.filename().wstring())
                 .rfind("tx-" + value.at("kind").get<std::string>() + "-", 0) == 0,
         "Update recovery kind does not match its directory.");
    std::set<std::string> paths;
    for (const auto &record : value.at("files")) {
        auto name = record.at("path").get<std::string>();
        safeRelative(name);
        need(paths.insert(lower(name)).second &&
                 allowed(name, value.at("kind") == "tools", value.at("policy")),
             "Update recovery journal contains a protected or duplicate path.");
        for (auto key : {"before", "after"}) {
            auto hash = record.at(key).get<std::string>();
            need(hash.empty() || std::regex_match(hash, std::regex("[0-9a-f]{64}")),
                 "Invalid recovery file hash.");
        }
    }
    return value;
}
void atomicCopy(const fs::path &source, const fs::path &target, const fs::path &temporary,
                const std::string &expected = {}) {
    noLinks(source);
    noLinks(target);
    noLinks(temporary);
    fs::create_directories(target.parent_path());
    fs::create_directories(temporary.parent_path());
    fs::copy_file(source, temporary, fs::copy_options::overwrite_existing);
    if (!expected.empty())
        need(sha256(temporary) == expected, "Update file changed during installation.");
    need(MoveFileExW(temporary.c_str(), target.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0,
         "Could not replace an update file; close this installation's game/launcher and retry.");
}
void restore(const fs::path &root, const fs::path &backup) {
    auto plan = journal(backup);
    // Validate every backup and current target before changing anything. Interrupted recovery
    // is idempotent: a target may contain either its old or its planned replacement bytes.
    for (const auto &record : plan.at("files")) {
        auto rel = safeRelative(record.at("path"));
        auto before = record.at("before").get<std::string>();
        auto after = record.at("after").get<std::string>();
        if (!before.empty())
            need(hashIfFile(backup / "files" / rel) == before,
                 "Backup is missing/corrupt; recovery stopped.");
        auto current = hashIfFile(root / rel);
        need(current == before || current == after,
             "An installed file changed after the update. Recovery stopped to preserve that edit.");
    }
    writeAtomic(backup / "restoring.json", "{\"restoring\":true}");
    std::size_t index = 0;
    for (auto record = plan.at("files").rbegin(); record != plan.at("files").rend(); ++record) {
        auto rel = safeRelative(record->at("path"));
        auto target = root / rel;
        if (record->at("before") != "")
            atomicCopy(backup / "files" / rel, target, backup / "work" / std::to_string(index++));
        else if (fs::exists(target)) {
            noLinks(target);
            fs::remove(target);
        }
    }
    auto receipt =
        root / "_fetcher_launcher" / (plan.at("kind") == "tools" ? "tools.json" : "client.json");
    noLinks(receipt);
    if (fs::exists(receipt))
        fs::remove(receipt);
    writeAtomic(backup / "rolled-back.json", "{\"rolledBack\":true}");
}
std::vector<fs::path> backups(const fs::path &root) {
    auto path = longPath(root / "_fetcher_launcher" / "rollback");
    noLinks(path);
    std::vector<fs::path> result;
    if (!fs::exists(path))
        return result;
    for (const auto &entry : fs::directory_iterator(path)) {
        auto id = utf8(entry.path().filename().wstring());
        if (validId(id)) {
            noLinks(entry.path());
            need(entry.is_directory(), "Invalid update backup directory.");
            result.push_back(entry.path());
        }
        need(result.size() <= 512,
             "Too many retained updates; archive old backups before updating.");
    }
    std::sort(result.begin(), result.end());
    return result;
}
}
void fixtureInstallCrashAfter(int files) {
    need(files >= 0 && files <= 100000, "Invalid fixture crash counter.");
    crashAfter = files;
}
// Retire a finished journal atomically before deleting its contents. A crash during
// deletion must never turn a committed transaction into an incomplete one.
void discardFinishedBackup(const fs::path &backup) {
    auto retired = backup.parent_path() / (L"retired-" + backup.filename().wstring());
    noLinks(backup);
    noLinks(retired);
    fs::rename(backup, retired);
    removeManaged(retired.parent_path(), retired);
}
Json listInstallBackups(const fs::path &root) {
    Json result = Json::array();
    for (const auto &backup : backups(root)) {
        if (!fs::exists(backup / "transaction.json") || !fs::exists(backup / "complete.json") ||
            fs::exists(backup / "rolled-back.json"))
            continue;
        auto plan = journal(backup);
        result.push_back({{"id", utf8(backup.filename().wstring())},
                          {"kind", plan.at("kind")},
                          {"files", plan.at("files").size()}});
    }
    std::reverse(result.begin(), result.end());
    return result;
}
bool retireLegacyLauncherUi(const fs::path &root) {
    InstallLock lock(root);
    if (launcherGeneration(root / "FetcherLauncher.exe") < 2) return false;
    const auto manifest = root / "fetcher-tester-tools.json";
    noLinks(manifest);
    if (!fs::is_regular_file(manifest)) return false;
    auto inventory = readJson(manifest);
    if (inventory.value("schemaVersion", 0) != 1 || inventory.value("launcherEmbeddedUi", false)) return false;
    auto records = inventory.at("files");
    need(records.is_array() && records.size() <= 100000, "Invalid tools inventory.");
    bool verified = false;
    for (const auto &record : records)
        if (lower(record.at("path")) == "fetcherlauncher.exe" &&
            hashIfFile(root / "FetcherLauncher.exe") == record.at("sha256")) verified = true;
    if (!verified) return false;
    for (const auto &record : records) {
        auto name = record.at("path").get<std::string>();
        if (lower(name).rfind("ui/", 0) != 0) continue;
        auto path = root / safeRelative(name);
        noLinks(path);
        if (fs::is_regular_file(path) && hashIfFile(path) == record.at("sha256")) fs::remove(path);
    }
    records.erase(std::remove_if(records.begin(), records.end(), [](const Json &record) {
        return lower(record.at("path")).rfind("ui/", 0) == 0;
    }), records.end());
    inventory["files"] = records;
    inventory["launcherEmbeddedUi"] = true;
    writeAtomic(manifest, inventory.dump(2));
    // Remove empty directories only; never remove unowned or edited files.
    for (auto dir : {root / "ui/assets", root / "ui"}) {
        noLinks(dir);
        if (fs::is_directory(dir) && fs::is_empty(dir)) fs::remove(dir);
    }
    return true;
}
Json recoverInstallTransactions(const fs::path &root) {
    InstallLock lock(root);
    Json recovered = Json::array();
    auto directory = longPath(root / "_fetcher_launcher/rollback");
    noLinks(directory);
    if (fs::exists(directory)) {
        for (const auto &entry : fs::directory_iterator(directory)) {
            auto name = utf8(entry.path().filename().wstring());
            if (name.rfind("retired-", 0) == 0 && validId(name.substr(8))) {
                try { removeManaged(directory, entry.path()); } catch (const std::exception &) {}
            }
        }
    }
    for (const auto &backup : backups(root)) {
        if (!fs::exists(backup / "transaction.json")) continue;
        if (fs::exists(backup / "rolled-back.json") ||
            (fs::exists(backup / "complete.json") && !fs::exists(backup / "restoring.json"))) {
            try { journal(backup); discardFinishedBackup(backup); } catch (const std::exception &) {}
            continue;
        }
        assertGameStopped(root);
        auto plan = journal(backup);
        restore(root, backup);
        recovered.push_back(plan.at("kind"));
        try { discardFinishedBackup(backup); } catch (const std::exception &) {}
    }
    return recovered;
}
void restoreInstallBackup(const fs::path &root, const std::string &id) {
    InstallLock lock(root);
    assertGameStopped(root);
    auto backup = backupPath(root, id);
    need(fs::exists(backup / "complete.json") && !fs::exists(backup / "rolled-back.json"),
         "That update cannot be restored.");
    restore(root, backup);
}
static void applyTransaction(const fs::path &root, const fs::path &stage, const Json &policy,
                             bool tools, const Progress &progress, bool preserveChannel,
                             const Json *release) {
    InstallLock lock(root);
    assertGameStopped(root);
    recoverInstallTransactions(root);
    noLinks(root);
    noLinks(stage);
    const auto manifest = release ? launcherInventory :
        (tools ? "fetcher-tester-tools.json" : "fetcher-client-files.json");
    const auto installedGeneration = tools ? launcherGeneration(root / "FetcherLauncher.exe") : 0;
    Json inventory;
    if (release) {
        // The release, never a staging manifest or local receipt, supplies both expected values.
        verifyLauncher(stage / "FetcherLauncher.exe", *release, installedGeneration);
        inventory = {{"schemaVersion", 1}, {"launcherEmbeddedUi", true}, {"launcherRestartHandshake", 1},
                     {"files", Json::array({{{"path", "FetcherLauncher.exe"},
                                             {"size", release->at("downloadBytes")},
                                             {"sha256", release->at("sha256")}}})}};
    } else {
        noLinks(stage / manifest);
        inventory = readJson(stage / manifest);
    }
    need(inventory.value("schemaVersion", 0) == 1 && inventory.at("files").is_array() &&
             !inventory.at("files").empty() && inventory.at("files").size() <= 100000,
         "Invalid update inventory.");
    need(tools || fs::is_regular_file(stage / "openmw.exe"),
         "Client archive is missing openmw.exe.");
    Json records = inventory.at("files");
    std::set<std::string> names;
    for (const auto &record : records) {
        auto name = record.at("path").get<std::string>();
        auto rel = safeRelative(name);
        need(lower(name) != manifest && names.insert(lower(name)).second &&
                 (release || (lower(name) != launcherInventory && allowed(name, tools, policy))),
             "Update archive contains a protected/duplicate file.");
        need(fs::is_regular_file(stage / rel) &&
                 fs::file_size(stage / rel) == record.at("size").get<std::uintmax_t>() &&
                 hashIfFile(stage / rel) == record.at("sha256"),
             "Update inventory hash/size verification failed.");
    }
    const auto incoming = tools && !release ? launcherGeneration(stage / "FetcherLauncher.exe") : 0;
    const bool preserveLauncher = !release && installedGeneration && installedGeneration >= incoming;
    const bool rewriteBridge = preserveLauncher || (installedGeneration && incoming);
    const bool rewriteInventory = release || rewriteBridge;
    if (rewriteBridge) {
        auto runtime = [preserveLauncher](const Json &record) {
            auto name = lower(record.at("path"));
            return (preserveLauncher && name == "fetcherlauncher.exe") || name.rfind("ui/", 0) == 0;
        };
        records.erase(std::remove_if(records.begin(), records.end(), runtime), records.end());
        inventory["files"] = records;
        if (preserveLauncher) {
            const auto exe = root / "FetcherLauncher.exe";
            inventory["files"].push_back({{"path", "FetcherLauncher.exe"}, {"size", fs::file_size(exe)},
                                          {"sha256", sha256(exe)}});
        }
        inventory["launcherEmbeddedUi"] = true;
        inventory["launcherRestartHandshake"] = 1;
        for (auto it = names.begin(); it != names.end();) {
            if (it->rfind("ui/", 0) == 0) it = names.erase(it);
            else ++it;
        }
        names.insert("fetcherlauncher.exe");
    }
    // A standalone release never takes ownership of, or retires, prior package files.
    if (!release && fs::exists(root / manifest)) {
        noLinks(root / manifest);
        auto old = readJson(root / manifest);
        need(old.at("files").is_array() && old.at("files").size() <= 100000,
             "Invalid old update inventory.");
        for (const auto &record : old.at("files")) {
            auto name = record.at("path").get<std::string>();
            safeRelative(name);
            if (lower(name) != launcherInventory && !names.count(lower(name)) && allowed(name, tools, policy)) {
                // Retire only verified launcher-owned legacy UI files. Preserve local edits.
                if (tools && lower(name).rfind("ui/", 0) == 0 &&
                    fs::exists(root / safeRelative(name)) &&
                    hashIfFile(root / safeRelative(name)) != record.value("sha256", ""))
                    continue;
                records.push_back({{"path", name}, {"sha256", ""}});
                names.insert(lower(name));
            }
        }
    }
    if (tools && preserveChannel && fs::is_regular_file(root / "fetcher-update-channel.json")) {
        records.erase(std::remove_if(records.begin(), records.end(), [](const Json &record) {
            return lower(record.at("path")) == "fetcher-update-channel.json";
        }), records.end());
    }
    const auto effectiveManifest = inventory.dump(2);
    records.push_back({{"path", manifest}, {"sha256", rewriteInventory ? textSha256(effectiveManifest) : sha256(stage / manifest)}});
    need(records.size() <= 100000, "Update transaction contains too many files.");
    auto stamp = std::to_string(std::chrono::system_clock::now().time_since_epoch().count());
    auto backup = backupPath(root, std::string("tx-") + (tools ? "tools-" : "client-") + stamp);
    fs::create_directories(backup);
    Json plan = {{"schemaVersion", 1},
                 {"kind", tools ? "tools" : "client"},
                 {"policy", policy},
                 {"files", Json::array()}};
    const auto totalSteps = records.size() * 2 + 1;
    if (progress)
        progress(0, totalSteps);
    for (const auto &record : records) {
        auto name = record.at("path").get<std::string>();
        auto rel = safeRelative(name);
        auto before = hashIfFile(root / rel);
        if (!before.empty()) {
            fs::create_directories((backup / "files" / rel).parent_path());
            fs::copy_file(root / rel, backup / "files" / rel);
        }
        plan["files"].push_back(
            {{"path", name}, {"before", before}, {"after", record.at("sha256")}});
        if (progress)
            progress(plan["files"].size(), totalSteps);
    }
    auto encodedPlan = plan.dump(2);
    need(encodedPlan.size() <= 8 * 1024 * 1024,
         "Update recovery journal exceeds the supported metadata limit.");
    writeAtomic(backup / "transaction.json", encodedPlan);
    try {
        std::size_t index = 0;
        for (const auto &record : plan.at("files")) {
            auto rel = safeRelative(record.at("path"));
            auto target = root / rel;
            if (record.at("after") != "") {
                if (rewriteInventory && rel == fs::path(manifest)) {
                    auto effective = backup / "effective-inventory.json";
                    writeAtomic(effective, effectiveManifest);
                    atomicCopy(effective, target, backup / "work" / std::to_string(index));
                } else
                    atomicCopy(stage / rel, target, backup / "work" / std::to_string(index),
                               release ? record.at("after").get<std::string>() : "");
            }
            else if (fs::exists(target)) {
                noLinks(target);
                fs::remove(target);
            }
            ++index;
            if (crashAfter > 0 && index == static_cast<std::size_t>(crashAfter))
                TerminateProcess(GetCurrentProcess(), 87);
            if (progress)
                progress(records.size() + index, totalSteps);
        }
        if (release)
            verifyLauncher(root / "FetcherLauncher.exe", *release, installedGeneration);
        writeAtomic(backup / "complete.json", "{\"complete\":true}");
    } catch (...) {
        restore(root, backup);
        try { discardFinishedBackup(backup); } catch (const std::exception &) {}
        throw;
    }
    try { discardFinishedBackup(backup); } catch (const std::exception &) {}
    if (progress)
        progress(totalSteps, totalSteps);
}

void installTransaction(const fs::path &root, const fs::path &stage, const Json &policy,
                        bool tools, const Progress &progress, bool preserveChannel) {
    applyTransaction(root, stage, policy, tools, progress, preserveChannel, nullptr);
}
bool currentLauncher(const fs::path &root, const Json &release) {
    const auto exe = root / "FetcherLauncher.exe";
    noLinks(exe);
    if (!fs::is_regular_file(exe) || fs::file_size(exe) != release.at("downloadBytes") ||
        sha256(exe) != release.at("sha256"))
        return false;
    need(launcherGeneration(exe) >= 4, "Release is missing a standalone launcher generation.");
    return true;
}
void installLauncher(const fs::path &root, const Json &release, const Log &log,
                     const Progress &transfer, const Progress &install) {
    InstallLock lock(root);
    assertGameStopped(root);
    recoverInstallTransactions(root);
    const auto managed = root / "_fetcher_launcher";
    const auto stage = managed / "staging" / "launcher";
    const auto exe = stage / "FetcherLauncher.exe";
    noLinks(stage);
    auto cleanup = [&] {
        for (auto file : {exe, stage / "FetcherLauncher.exe.partial"}) {
            noLinks(file);
            if (fs::is_regular_file(file)) fs::remove(file);
        }
        if (fs::is_directory(stage) && fs::is_empty(stage)) fs::remove(stage);
    };
    try {
        if (!currentLauncher(root, release)) {
            download(release.at("url"), exe, release.at("sha256"), log, transfer,
                     release.at("downloadBytes").get<std::uint64_t>());
            applyTransaction(root, stage, Json::object(), true, install, false, &release);
        }
        need(currentLauncher(root, release), "Expected launcher was not installed.");
        writeAtomic(managed / "tools.json", release.dump(2));
    } catch (...) {
        try { cleanup(); } catch (const std::exception &) {}
        throw;
    }
    cleanup();
}
}
