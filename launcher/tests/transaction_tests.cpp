#include "native_backend.hpp"
#include "install_transaction.hpp"
#include <windows.h>
#include "../resources/resource.h"
#include <iostream>
using namespace fetcher;
namespace {
int checks = 0;
void check(bool value, const char *message) {
    ++checks;
    if (!value)
        throw std::runtime_error(message);
}
template <class F> void rejects(F fn, const char *message) {
    bool failed = false;
    try {
        fn();
    } catch (const std::exception &) {
        failed = true;
    }
    check(failed, message);
}
void inventory(const fs::path &stage, bool tools, const std::vector<std::string> &files) {
    Json records = Json::array();
    for (const auto &name : files)
        records.push_back({{"path", name},
                           {"size", fs::file_size(stage / name)},
                           {"sha256", sha256(stage / name)}});
    writeAtomic(stage / (tools ? "fetcher-tester-tools.json" : "fetcher-client-files.json"),
                Json{{"schemaVersion", 1}, {"files", records}}.dump());
}
void seed(const fs::path &root, const fs::path &stage, bool tools) {
    writeAtomic(root / "openmw.cfg", "personal configuration");
    writeAtomic(root / "settings.cfg", "personal settings");
    writeAtomic(root / "userdata/save.omwsave", "personal save");
    auto exe = tools ? "FetcherLauncher.exe" : "openmw.exe";
    writeAtomic(root / exe, "old executable");
    writeAtomic(stage / exe, "new executable");
    if (tools) {
        writeAtomic(root / "ui/index.html", "old interface");
        writeAtomic(stage / "ui/index.html", "new interface");
        writeAtomic(stage / "ui/assets/fetcher-float.gif", "new asset");
        inventory(stage, true, {exe, "ui/index.html", "ui/assets/fetcher-float.gif"});
    } else {
        writeAtomic(root / "old-client.dat", "old resource");
        writeAtomic(stage / "new-client.dat", "new resource");
        inventory(root, false, {exe, "old-client.dat"});
        inventory(stage, false, {exe, "new-client.dat"});
    }
}
void generationFixture(const fs::path &source, const fs::path &target, DWORD generation) {
    fs::create_directories(target.parent_path());
    fs::copy_file(source, target, fs::copy_options::overwrite_existing);
    auto update = BeginUpdateResourceW(target.c_str(), FALSE);
    check(update != nullptr, "open generation fixture");
    check(UpdateResourceW(update, RT_RCDATA, MAKEINTRESOURCEW(IDR_LAUNCHER_GENERATION),
                          MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL), &generation, sizeof(generation)) != 0,
          "write generation fixture");
    check(EndUpdateResourceW(update, FALSE) != 0, "commit generation fixture");
}
void preserved(const fs::path &root) {
    check(read(root / "openmw.cfg") == "personal configuration" &&
              read(root / "settings.cfg") == "personal settings" &&
              read(root / "userdata/save.omwsave") == "personal save",
          "personal files preserved");
}
void crash(const fs::path &exe, const fs::path &root, const fs::path &stage, bool tools,
           int point) {
    auto command = L"\"" + exe.wstring() + L"\" --crash \"" + root.wstring() + L"\" \"" +
                   stage.wstring() + L"\" " + (tools ? L"tools" : L"client") + L" " +
                   std::to_wstring(point);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    check(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                         nullptr, nullptr, &startup, &process) != 0,
          "start interrupted-update child");
    auto waited = WaitForSingleObject(process.hProcess, 10000);
    DWORD code = 0;
    GetExitCodeProcess(process.hProcess, &code);
    if (waited != WAIT_OBJECT_0)
        TerminateProcess(process.hProcess, 99);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    check(waited == WAIT_OBJECT_0 && code == 87,
          "child terminated at an actual update write boundary");
}
}
int wmain(int argc, wchar_t **argv) {
    if (argc == 5 && std::wstring(argv[1]) == L"--install") {
        installTransaction(argv[2], argv[3], Json::object(), std::wstring(argv[4]) == L"tools");
        return 0;
    }
    if (argc == 6 && std::wstring(argv[1]) == L"--crash") {
        fixtureInstallCrashAfter(std::stoi(argv[5]));
        installTransaction(argv[2], argv[3], Json::object(), std::wstring(argv[4]) == L"tools");
        return 3;
    }
    auto root = fs::temp_directory_path() /
                (L"fetcher-transaction-tests-" + std::to_wstring(GetCurrentProcessId()));
    try {
        wchar_t buffer[32768];
        GetModuleFileNameW(nullptr, buffer, 32768);
        fs::path exe = buffer;
        for (bool tools : {true, false})
            for (int point : {1, 2, 3}) {
                auto test =
                    root / (std::string(tools ? "tools-" : "client-") + std::to_string(point));
                auto install = test / "install", stage = test / "stage";
                seed(install, stage, tools);
                auto manifest = tools ? "fetcher-tester-tools.json" : "fetcher-client-files.json";
                auto before = fs::exists(install / manifest) ? read(install / manifest) : "";
                crash(exe, install, stage, tools, point);
                check(read(install / (tools ? "FetcherLauncher.exe" : "openmw.exe")) ==
                          "new executable",
                      "partial new files exist before restart");
                Backend recovered(install);
                check(read(install / (tools ? "FetcherLauncher.exe" : "openmw.exe")) ==
                          "old executable",
                      "restart restores executable");
                if (tools)
                    check(read(install / "ui/index.html") == "old interface" &&
                              !fs::exists(install / "ui/assets/fetcher-float.gif"),
                          "restart restores UI/removes added asset");
                else
                    check(read(install / "old-client.dat") == "old resource" &&
                              !fs::exists(install / "new-client.dat"),
                          "restart restores deleted resources");
                check(before.empty() ? !fs::exists(install / manifest)
                                     : read(install / manifest) == before,
                      "restart restores original inventory");
                check(recoverInstallTransactions(install).empty(), "recovery is idempotent");
                preserved(install);
            }
        for (int point : {1, 2, 3}) {
            auto test = root / ("generation-" + std::to_string(point));
            auto installed = test / "install", incoming = test / "stage";
            seed(installed, incoming, true);
            generationFixture(exe, installed / "FetcherLauncher.exe", 1);
            generationFixture(exe, incoming / "FetcherLauncher.exe", 2);
            writeAtomic(installed / "ui/custom.txt", "personal UI file");
            inventory(installed, true, {"FetcherLauncher.exe", "ui/index.html"});
            inventory(incoming, true, {"FetcherLauncher.exe", "ui/index.html"});
            auto oldHash = sha256(installed / "FetcherLauncher.exe");
            auto newHash = sha256(incoming / "FetcherLauncher.exe");
            crash(exe, installed, incoming, true, point);
            Backend recovered(installed);
            check(sha256(installed / "FetcherLauncher.exe") == oldHash, "interrupted generation upgrade rolls back");
            check(read(installed / "ui/index.html") == "old interface", "interrupted migration restores legacy UI");
            Backend::installTools(installed, incoming);
            check(sha256(installed / "FetcherLauncher.exe") == newHash, "higher generation replaces installed launcher");
            check(!fs::exists(installed / "ui/index.html"), "verified obsolete UI removed");
            check(read(installed / "ui/custom.txt") == "personal UI file", "unowned UI file preserved");
            generationFixture(exe, incoming / "FetcherLauncher.exe", 1);
            inventory(incoming, true, {"FetcherLauncher.exe"});
            Backend::installTools(installed, incoming);
            check(sha256(installed / "FetcherLauncher.exe") == newHash, "lower generation rejected");
            preserved(installed);
        }
        {
            auto bridge = root / "bridge-startup", incoming = root / "bridge-stage";
            seed(bridge, incoming, true);
            generationFixture(exe, bridge / "FetcherLauncher.exe", 2);
            inventory(bridge, true, {"FetcherLauncher.exe", "ui/index.html"});
            writeAtomic(bridge / "ui/custom.txt", "personal");
            Backend migrated(bridge);
            check(!fs::exists(bridge / "ui/index.html"), "startup retires verified bridge UI");
            check(read(bridge / "ui/custom.txt") == "personal", "startup preserves unowned UI");
            check(readJson(bridge / "fetcher-tester-tools.json").value("launcherEmbeddedUi", false), "startup updates inventory");
        }
        auto install = root / "manual/install", stage = root / "manual/stage";
        seed(install, stage, true);
        Backend::installTools(install, stage);
        Backend backend(install);
        check(listInstallBackups(install).empty(), "successful update retains no rollback backup");
        check(read(install / "FetcherLauncher.exe") == "new executable", "committed update remains installed");
        preserved(install);
        // The actual public Vehicles archive inventories three client-owned menu images.
        auto branded = root / "branding/install", brandedStage = root / "branding/stage";
        seed(branded, brandedStage, false);
        const std::vector<std::string> branding = {
            "Data Files/textures/menu_mainmenu.dds", "Data Files/textures/menu_mainmenu_over.dds",
            "Data Files/textures/menu_mainmenu_pressed.dds"};
        std::vector<std::string> brandedFiles = {"openmw.exe", "new-client.dat"};
        for (const auto &name : branding) {
            writeAtomic(branded / name, "previous branding");
            writeAtomic(brandedStage / name, "published branding");
            brandedFiles.push_back(name);
        }
        writeAtomic(branded / "Data Files/personal.esp", "personal mod");
        inventory(brandedStage, false, brandedFiles);
        Backend::installClient(branded, brandedStage, Json::object());
        for (const auto &name : branding)
            check(read(branded / name) == "published branding", "published menu images install");
        check(read(branded / "Data Files/personal.esp") == "personal mod",
              "branding install preserves unrelated mod files");
        preserved(branded);
        check(listInstallBackups(branded).empty(), "successful client update retains no rollback backup");
        rejects([&] {
            Backend::installClient(branded, brandedStage,
                Json{{"exactPaths", Json::array({branding.front()})}});
        }, "explicit policy can protect a client-owned menu image");
        rejects([&] {
            Backend::installClient(branded, brandedStage,
                Json{{"prefixes", Json::array({"data files/"})}});
        }, "explicit policy can protect all Data Files");
        writeAtomic(brandedStage / "Data Files/personal.esp", "unwanted replacement");
        brandedFiles.push_back("Data Files/personal.esp");
        inventory(brandedStage, false, brandedFiles);
        rejects([&] { Backend::installClient(branded, brandedStage, Json::object()); },
                "arbitrary client-supplied mod files remain protected");
        check(read(branded / "Data Files/personal.esp") == "personal mod",
              "rejected mod payload preserves the original");
        preserved(branded);
        // An interrupted restore is safe to resume from a mixture of old and new bytes.
        auto resume = root / "resume/install", resumeStage = root / "resume/stage";
        seed(resume, resumeStage, true);
        crash(exe, resume, resumeStage, true, 2);
        auto resumeBackup = fs::directory_iterator(resume / "_fetcher_launcher/rollback")->path();
        writeAtomic(resume / "FetcherLauncher.exe", "old executable");
        writeAtomic(resumeBackup / "restoring.json", "{}");
        Backend restarted(resume);
        check(read(resume / "ui/index.html") == "old interface", "interrupted rollback resumes");
        preserved(resume);
        removeManaged(fs::temp_directory_path(), root);
        std::cout << "PASS update transactions: " << checks << " assertions\n";
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << "\n";
        return 1;
    }
}
