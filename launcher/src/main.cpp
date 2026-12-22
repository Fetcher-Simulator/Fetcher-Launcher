#include "webview/webview.h"
#include "resource.h"
#include "native_backend.hpp"
#include "install_transaction.hpp"
#include "launcher_runtime.hpp"
#include "umo_helper.hpp"

#include <windows.h>
#include <shobjidl.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <regex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {
class WinHandle {
  public:
    WinHandle() = default;
    explicit WinHandle(HANDLE handle) : mHandle(handle) {}
    ~WinHandle() { reset(); }

    WinHandle(const WinHandle &) = delete;
    WinHandle &operator=(const WinHandle &) = delete;

    WinHandle(WinHandle &&other) noexcept : mHandle(other.release()) {}
    WinHandle &operator=(WinHandle &&other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    HANDLE get() const { return mHandle; }

    HANDLE release() {
        HANDLE value = mHandle;
        mHandle = nullptr;
        return value;
    }

    void reset(HANDLE handle = nullptr) {
        if (mHandle != nullptr && mHandle != INVALID_HANDLE_VALUE) {
            CloseHandle(mHandle);
        }
        mHandle = handle;
    }

    explicit operator bool() const { return mHandle != nullptr && mHandle != INVALID_HANDLE_VALUE; }

  private:
    HANDLE mHandle = nullptr;
};

std::string WideToUtf8(const std::wstring &value) {
    if (value.empty()) {
        return {};
    }

    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0,
                                         nullptr, nullptr);
    if (size <= 0) {
        return {};
    }

    std::string result(static_cast<std::size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size,
                        nullptr, nullptr);
    return result;
}

std::wstring Utf8ToWide(const std::string &value) {
    if (value.empty()) {
        return {};
    }

    const int size =
        MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0);
    if (size <= 0) {
        return {};
    }

    std::wstring result(static_cast<std::size_t>(size), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size);
    return result;
}

std::string BytesToUtf8(const char *data, std::size_t size) {
    if (size == 0) {
        return {};
    }

    int wideSize =
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, data, static_cast<int>(size), nullptr, 0);
    UINT codePage = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (wideSize <= 0) {
        codePage = CP_OEMCP;
        flags = 0;
        wideSize = MultiByteToWideChar(codePage, flags, data, static_cast<int>(size), nullptr, 0);
    }
    if (wideSize <= 0) {
        return {};
    }

    std::wstring wide(static_cast<std::size_t>(wideSize), L'\0');
    MultiByteToWideChar(codePage, flags, data, static_cast<int>(size), wide.data(), wideSize);
    return WideToUtf8(wide);
}

std::string ReadTextFile(const fs::path &path) {
    std::ifstream input(path, std::ios::binary);
    if (!input) {
        return {};
    }

    std::ostringstream contents;
    contents << input.rdbuf();
    return contents.str();
}

std::string JsonEscape(const std::string &value) {
    static constexpr char hex[] = "0123456789abcdef";
    std::string result;
    result.reserve(value.size() + 16);

    for (const unsigned char ch : value) {
        switch (ch) {
        case '\\':
            result += "\\\\";
            break;
        case '"':
            result += "\\\"";
            break;
        case '\b':
            result += "\\b";
            break;
        case '\f':
            result += "\\f";
            break;
        case '\n':
            result += "\\n";
            break;
        case '\r':
            result += "\\r";
            break;
        case '\t':
            result += "\\t";
            break;
        default:
            if (ch < 0x20) {
                result += "\\u00";
                result += hex[(ch >> 4) & 0x0f];
                result += hex[ch & 0x0f];
            } else {
                result.push_back(static_cast<char>(ch));
            }
            break;
        }
    }
    return result;
}

std::string JsonString(const std::string &value) { return "\"" + JsonEscape(value) + "\""; }

std::string StripAnsi(const std::string &value) {
    static const std::regex ansiPattern("\\x1b\\[[0-9;?]*[ -/]*[@-~]");
    return std::regex_replace(value, ansiPattern, "");
}

std::string ExtractLastJsonObject(const std::string &value) {
    std::size_t end = value.find_last_not_of(" \t\r\n");
    while (end != std::string::npos) {
        const std::size_t lineStart = value.rfind('\n', end);
        const std::size_t start = lineStart == std::string::npos ? 0 : lineStart + 1;
        std::string line = value.substr(start, end - start + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) {
            line.pop_back();
        }
        const std::size_t first = line.find_first_not_of(" \t");
        if (first != std::string::npos && line[first] == '{' && line.back() == '}') {
            return line.substr(first);
        }
        if (lineStart == std::string::npos) {
            break;
        }
        end = value.find_last_not_of(" \t\r\n", lineStart);
    }
    return {};
}

std::string ExtractJsonString(const std::string &json, const std::string &key) {
    const std::regex pattern("\\\"" + key + "\\\"\\s*:\\s*\\\"([^\\\"]*)\\\"");
    std::smatch match;
    if (std::regex_search(json, match, pattern) && match.size() > 1) {
        return match[1].str();
    }
    return {};
}

fs::path GetExecutablePath() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return {};
    }
    return fs::path(std::wstring(buffer.data(), length));
}

void SetLauncherWindowIcon(webview::webview &window) {
    const auto nativeWindow = window.window();
    if (!nativeWindow.ok()) {
        return;
    }

    const HWND handle = static_cast<HWND>(nativeWindow.value());
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    if (handle == nullptr || instance == nullptr) {
        return;
    }

    const auto loadIcon = [instance](int width, int height) {
        return static_cast<HICON>(LoadImageW(instance, MAKEINTRESOURCEW(IDI_FETCHER_LAUNCHER), IMAGE_ICON,
                                             width, height, LR_DEFAULTCOLOR | LR_SHARED));
    };

    if (const HICON largeIcon = loadIcon(GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON))) {
        SendMessageW(handle, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(largeIcon));
    }
    if (const HICON smallIcon = loadIcon(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON))) {
        SendMessageW(handle, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon));
    }
}

std::wstring QuoteArgument(const std::wstring &value) {
    std::wstring result = L"\"";
    std::size_t backslashes = 0;

    for (const wchar_t ch : value) {
        if (ch == L'\\') {
            ++backslashes;
            continue;
        }
        if (ch == L'\"') {
            result.append(backslashes * 2 + 1, L'\\');
            result.push_back(L'\"');
            backslashes = 0;
            continue;
        }

        result.append(backslashes, L'\\');
        backslashes = 0;
        result.push_back(ch);
    }

    result.append(backslashes * 2, L'\\');
    result.push_back(L'\"');
    return result;
}

struct UpdaterProcessResult {
    DWORD exitCode = 1;
    std::string errorMessage;
};
UpdaterProcessResult RunNativeUpdater(const fs::path &root, bool quick, bool status, bool noSelfUpdate,
                                      const std::function<void(const std::string &)> &log) {
    try {
        fetcher::Backend backend(root, log);
        if (noSelfUpdate) backend.disableSelfUpdate();
        const auto result = backend.check(!quick, !status);
        log(result.dump() + "\n");
        return {0, {}};
    } catch (const std::exception &e) {
        log(std::string("Native updater: ") + e.what() + "\n");
        return {1, e.what()};
    }
}

struct Options {
    fs::path installRoot;
    fs::path logFile;
    fs::path requestFile;
    bool selfTest = false;
    bool uiSmokeTest = false;
    bool runUpdater = false;
    bool explicitRoot = false;
    bool quickCheck = false;
    bool statusOnly = false;
    bool staged = false;
    bool debug = false;
    bool noSelfUpdate = false;
    bool allowLocalFixtures = false;
    std::string nexusFixture;
    std::string umoNxm;
    std::wstring restartReadyEvent;
    std::wstring resumeConnection;
};

Options ParseOptions() {
    Options options;
    options.installRoot = GetExecutablePath().parent_path();

    int argumentCount = 0;
    LPWSTR *arguments = CommandLineToArgvW(GetCommandLineW(), &argumentCount);
    if (arguments == nullptr) {
        return options;
    }

    for (int index = 1; index < argumentCount; ++index) {
        const std::wstring argument = arguments[index];
        if (argument == L"--install-root" && index + 1 < argumentCount) {
            options.installRoot = fs::path(arguments[++index]);
            options.explicitRoot = true;
        } else if (argument == L"--log-file" && index + 1 < argumentCount) {
            options.logFile = fs::path(arguments[++index]);
        } else if (argument == L"--request-file" && index + 1 < argumentCount) {
            options.requestFile = arguments[++index];
        } else if (argument == L"--self-test") {
            options.selfTest = true;
        } else if (argument == L"--smoke-test-ui") {
            options.uiSmokeTest = true;
        } else if (argument == L"--run-updater") {
            options.runUpdater = true;
        } else if (argument == L"--quick-check") {
            options.quickCheck = true;
        } else if (argument == L"--status-only") {
            options.statusOnly = true;
        } else if (argument == L"--staged") {
            options.staged = true;
        } else if (argument == L"--allow-local-fixtures") {
            options.allowLocalFixtures = true;
        } else if (argument == L"--nexus-fixture-url" && index + 1 < argumentCount) {
            options.nexusFixture = WideToUtf8(arguments[++index]);
        } else if (argument == L"--umo-nxm" && index + 1 < argumentCount) {
            options.umoNxm = WideToUtf8(arguments[++index]);
        } else if (argument == L"--no-self-update") {
            options.noSelfUpdate = true;
        } else if (argument == L"--debug") {
            options.debug = true;
        } else if (argument == L"--resume-connection" && index + 1 < argumentCount) {
            options.resumeConnection = arguments[++index];
        } else if (argument == L"--restart-ready-event" && index + 1 < argumentCount) {
            std::wstring name = arguments[++index];
            if (name.size() < 128 && std::regex_match(name,
                    std::wregex(L"Local\\\\FetcherLauncherRestart-[0-9-]+")))
                options.restartReadyEvent = std::move(name);
        }
    }
    LocalFree(arguments);

    std::error_code error;
    const fs::path absolute = fs::absolute(options.installRoot, error);
    if (!error) {
        options.installRoot = absolute.lexically_normal();
    }
    return options;
}

bool OpenPath(const fs::path &path, const fs::path &workingDirectory) {
    const HINSTANCE result =
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr,
                      workingDirectory.empty() ? nullptr : workingDirectory.c_str(), SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(result) > 32;
}

fs::path FindUiFile(const fs::path &executablePath) {
    const fs::path executableDirectory = executablePath.parent_path();
    const std::vector<fs::path> candidates = {
        executableDirectory / L"ui" / L"index.html",
        executableDirectory.parent_path() / L"ui" / L"index.html",
    };

    for (const fs::path &candidate : candidates) {
        if (fs::exists(candidate)) {
            return candidate;
        }
    }
    return {};
}

bool PathsEquivalent(const fs::path &left, const fs::path &right) {
    std::error_code leftError;
    std::error_code rightError;
    const fs::path normalizedLeft = fs::weakly_canonical(left, leftError);
    const fs::path normalizedRight = fs::weakly_canonical(right, rightError);
    const std::wstring leftText = (leftError ? fs::absolute(left) : normalizedLeft).wstring();
    const std::wstring rightText = (rightError ? fs::absolute(right) : normalizedRight).wstring();
    return _wcsicmp(leftText.c_str(), rightText.c_str()) == 0;
}

fs::path GetLauncherStageBase() {
    PWSTR rawPath = nullptr;
    const HRESULT result = SHGetKnownFolderPath(FOLDERID_LocalAppData, KF_FLAG_CREATE, nullptr, &rawPath);
    if (FAILED(result) || rawPath == nullptr) {
        if (rawPath != nullptr) {
            CoTaskMemFree(rawPath);
        }
        throw std::runtime_error("Windows could not resolve the LocalAppData folder.");
    }

    const fs::path localAppData(rawPath);
    CoTaskMemFree(rawPath);
    return localAppData / L"FetcherSimulator" / L"LauncherStaging";
}

fs::path EmbeddedUi(const fs::path &executable) {
    const auto hash = fetcher::sha256(executable);
    const auto root = GetLauncherStageBase().parent_path() / L"EmbeddedUI" / fetcher::wide(hash);
    fetcher::InstallLock lock(root);
    const std::pair<int, const wchar_t*> resources[] = {
        {IDR_UI_HTML, L"index.html"},
        {IDR_ROCKET_LEFT, L"assets/fetcher-float.gif"},
        {IDR_ROCKET_RIGHT, L"assets/fetcher-float-right.gif"},
        {IDR_BACKGROUND, L"assets/potm2504a.jpg"}
    };
    for (const auto &[id, name] : resources) {
        const auto resource = FindResourceW(nullptr, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10));
        const auto loaded = resource ? LoadResource(nullptr, resource) : nullptr;
        const auto size = resource ? SizeofResource(nullptr, resource) : 0;
        const auto data = loaded ? static_cast<const char*>(LockResource(loaded)) : nullptr;
        if (!data || !size) throw std::runtime_error("Embedded launcher resource is missing.");
        const std::string bytes(data, size);
        const auto path = root / name;
        fetcher::noLinks(path);
        if (!fs::is_regular_file(path) || fs::file_size(path) != size ||
            fetcher::sha256(path) != fetcher::textSha256(bytes)) {
            auto temporary = path;
            temporary += L".new";
            fetcher::noLinks(temporary);
            fetcher::writeAtomic(path, bytes);
        }
    }
    return root / L"index.html";
}

void CleanupOldStagedLaunchers(const fs::path &currentExecutable) {
    std::error_code error;
    const fs::path stageBase = GetLauncherStageBase();
    if (!fs::exists(stageBase, error) || error) {
        return;
    }

    for (const fs::directory_entry &entry : fs::directory_iterator(stageBase, error)) {
        if (error) {
            return;
        }
        if (!entry.is_directory()) {
            continue;
        }

        const std::wstring name = entry.path().filename().wstring();
        if (name.rfind(L"stage-", 0) != 0) {
            continue;
        }
        if (!currentExecutable.empty() && PathsEquivalent(entry.path(), currentExecutable.parent_path())) {
            continue;
        }

        try {
            fetcher::removeManaged(stageBase, entry.path());
        } catch (const std::exception &) {
            // An active launcher or a linked path is never removed during cleanup.
        }
    }
}

bool StartStagedLauncher(const Options &options, const fs::path &executablePath) {
    if (options.staged || options.selfTest || options.uiSmokeTest || options.runUpdater ||
        !PathsEquivalent(executablePath.parent_path(), options.installRoot)) {
        return false;
    }

    CleanupOldStagedLaunchers({});

    const auto ticks = std::chrono::high_resolution_clock::now().time_since_epoch().count();
    const fs::path stageRoot = GetLauncherStageBase() / (L"stage-" + std::to_wstring(GetCurrentProcessId()) +
                                                         L"-" + std::to_wstring(ticks));
    const fs::path stagedExecutable = stageRoot / L"FetcherLauncher.exe";
    fs::create_directories(stageRoot);
    fs::copy_file(executablePath, stagedExecutable);
    if (fetcher::sha256(stagedExecutable) != fetcher::sha256(executablePath))
        throw std::runtime_error("Launcher changed during startup.");

    std::wstring commandLine = QuoteArgument(stagedExecutable.wstring()) + L" --staged --install-root " +
                               QuoteArgument(options.installRoot.wstring());
    if (options.noSelfUpdate) commandLine += L" --no-self-update";
    if (options.debug) {
        commandLine += L" --debug";
    }
    std::vector<wchar_t> mutableCommand(commandLine.begin(), commandLine.end());
    mutableCommand.push_back(L'\0');

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION processInfo{};
    const BOOL created = CreateProcessW(nullptr, mutableCommand.data(), nullptr, nullptr, FALSE, 0, nullptr,
                                        options.installRoot.c_str(), &startup, &processInfo);
    if (!created) {
        throw std::runtime_error("Windows could not start the staged Fetcher Launcher.");
    }

    CloseHandle(processInfo.hThread);
    CloseHandle(processInfo.hProcess);
    return true;
}

// A restart carries only a validated endpoint, operation and login preference.
// Identity and the managed profile are looked up again by endpoint after startup.
fetcher::Json ConnectionIntent(const fetcher::Json &request) {
    const auto op = request.at("op").get<std::string>();
    if (op != "joinDirect" && op != "joinServer")
        throw std::runtime_error("Invalid pending connection.");
    const auto host = request.at("host").get<std::string>();
    const auto port = request.at("port").get<int>();
    fetcher::endpoint(host, port);
    return {{"op", op}, {"host", host}, {"port", port},
            {"promptForLogin", request.value("promptForLogin", false)}};
}

std::string ConfirmRestart(Options &options) {
    auto eventName = std::move(options.restartReadyEvent);
    options.restartReadyEvent.clear();
    if (eventName.empty() || !options.staged) return "{}";
    WinHandle ready(OpenEventW(EVENT_MODIFY_STATE, FALSE, eventName.c_str()));
    if (!ready) return "{}";
    WinHandle proceed(OpenEventW(SYNCHRONIZE, FALSE, (eventName + L"-continue").c_str()));
    // Open both handles before signalling. A failed or timed-out parent never grants permission.
    if (!SetEvent(ready.get()) || !proceed || options.resumeConnection.empty() ||
        WaitForSingleObject(proceed.get(), 15000) != WAIT_OBJECT_0)
        return "{}";
    try {
        return fetcher::Json{{"resume", ConnectionIntent(fetcher::Json::parse(
            WideToUtf8(options.resumeConnection)))}}.dump();
    } catch (const std::exception &) {
        return "{}";
    }
}

void RestartLauncher(const fs::path &root, bool debug, bool noSelfUpdate, const fetcher::Json &resume) {
    const auto suffix = std::to_wstring(GetCurrentProcessId()) + L"-" +
        std::to_wstring(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    const auto eventName = L"Local\\FetcherLauncherRestart-" + suffix;
    WinHandle ready(CreateEventW(nullptr, TRUE, FALSE, eventName.c_str()));
    if (!ready) throw std::runtime_error("Could not create launcher restart acknowledgement.");
    const auto stage = GetLauncherStageBase() / (L"stage-" + suffix);
    bool handshake = false;
    {
        fetcher::InstallLock lock(root);
        handshake = fetcher::stageLauncherRuntime(root, stage);
    }
    auto executable = stage / L"FetcherLauncher.exe";
    auto command = QuoteArgument(executable.wstring()) + L" --staged --install-root " +
                   QuoteArgument(root.wstring()) + L" --restart-ready-event " + QuoteArgument(eventName);
    WinHandle proceed;
    if (!resume.is_null()) {
        if (!handshake) throw std::runtime_error("This launcher cannot resume automatically. Reopen it to join.");
        proceed.reset(CreateEventW(nullptr, FALSE, FALSE, (eventName + L"-continue").c_str()));
        if (!proceed || GetLastError() == ERROR_ALREADY_EXISTS)
            throw std::runtime_error("Could not create a one-time connection handoff.");
        command += L" --resume-connection " + QuoteArgument(fetcher::wide(ConnectionIntent(resume).dump()));
    }
    if (debug) command += L" --debug";
    if (noSelfUpdate) command += L" --no-self-update";
    std::vector<wchar_t> buffer(command.begin(), command.end());
    buffer.push_back(0);
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION child{};
    if (!CreateProcessW(executable.c_str(), buffer.data(), nullptr, nullptr, FALSE, 0, nullptr,
                        root.c_str(), &startup, &child))
        throw std::runtime_error("The updated launcher could not start. This window remains open.");
    WinHandle process(child.hProcess), thread(child.hThread);
    if (handshake) {
        HANDLE handles[] = {ready.get(), process.get()};
        if (WaitForMultipleObjects(2, handles, FALSE, 15000) == WAIT_OBJECT_0 &&
            (!proceed || SetEvent(proceed.get()))) return;
    } else {
        // Older rollback targets cannot acknowledge the new bridge; require their GUI message loop.
        DWORD code = 0;
        if (WaitForInputIdle(process.get(), 15000) == 0 &&
            GetExitCodeProcess(process.get(), &code) && code == STILL_ACTIVE) return;
    }
    throw std::runtime_error("The updated launcher did not confirm startup. This window remains open; retry Restart launcher.");
}

std::string PathToFileUrl(const fs::path &path) {
    std::string value = WideToUtf8(fs::absolute(path).wstring());
    std::replace(value.begin(), value.end(), '\\', '/');

    static constexpr char hex[] = "0123456789ABCDEF";
    std::string result = "file:///";
    result.reserve(value.size() + 16);
    for (const unsigned char ch : value) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~' || ch == '/' || ch == ':') {
            result.push_back(static_cast<char>(ch));
        } else {
            result.push_back('%');
            result.push_back(hex[(ch >> 4) & 0x0f]);
            result.push_back(hex[ch & 0x0f]);
        }
    }
    return result;
}

std::string FallbackHtml() {
    return R"html(<!doctype html><html><body style="background:#111;color:#eee;font-family:sans-serif;padding:2rem">
<h1>Fetcher Launcher</h1><p>The launcher UI file could not be found.</p>
<p>Expected <code>ui/index.html</code> beside FetcherLauncher.exe.</p></body></html>)html";
}

class LauncherApp {
  public:
    LauncherApp(webview::webview &window, fs::path root, const fs::path &executable,
                const fs::path &uiFile, bool debug, bool noSelfUpdate)
        : mWindow(window), mRoot(std::move(root)), mDebug(debug), mNoSelfUpdate(noSelfUpdate), mBackend(mRoot, [this](const std::string &text) {
              PostEvent(fetcher::Json{{"type", "log"}, {"text", text}}.dump());
          }, {}, [this](bool active) {
              mUmoActive = active;
              PostEvent(fetcher::Json{{"type", "umo-activity"}, {"active", active}}.dump());
          }, [this](std::string_view phase, int percent) {
              PostEvent(fetcher::Json{{"type", "update-progress"}, {"phase", phase}, {"percent", percent}}.dump());
          }) {
        if (noSelfUpdate) mBackend.disableSelfUpdate();
        if (!uiFile.empty()) mLoadedRuntime = fetcher::sha256(executable);
        mSnapshot = mBackend.state().dump();
    }
    ~LauncherApp() {
        Close();
        if (mPoll.joinable()) mPoll.join();
        if (mWorker.joinable())
            mWorker.join();
    }
    std::string GetStatusJson() {
        std::lock_guard<std::mutex> lock(mSnapshotMutex);
        return mSnapshot;
    }
    std::string Command(const std::string &arguments) {
        fetcher::Json request;
        try {
            request = fetcher::Json::parse(arguments).at(0);
            if (!request.is_object())
                throw std::runtime_error("Invalid action.");
        } catch (const std::exception &e) {
            return fetcher::Json{{"started", false}, {"error", e.what()}}.dump();
        }
        if (request.value("op", "") == "cancelUmo") {
            if (!mUmoActive.load())
                return R"({"accepted":false})";
            fetcher::cancelUmo();
            return "{\"accepted\":true}";
        }
        if (request.value("op", "") == "pollServers") return PollServers();
        if (mBusy.exchange(true))
            return R"({"started":false,"error":"Wait for the current operation to finish."})";
        if (mWorker.joinable())
            mWorker.join();
        ++mGeneration;
        fetcher::resetUmoCancellation();
        mWorker = std::thread([this, request] {
            bool ok = true;
            std::string error;
            try {
                if (request.value("op", "") != "restartLauncher")
                    mBackend.command(request);
            } catch (const std::exception &e) {
                ok = false;
                error = e.what();
            }
            auto state = mBackend.state();
            bool changed = false;
            try {
                changed = !mLoadedRuntime.empty() && fetcher::sha256(
                    mRoot / "FetcherLauncher.exe") != mLoadedRuntime;
            } catch (const std::exception &) {
                changed = true; // Missing/partial files must be verified before any handoff.
            }
            state["restartRequired"] = changed;
            const auto op = request.value("op", "");
            if (ok && !mClosing && changed && (op == "update" || op == "updateEngine" || op == "installServer" ||
                                  op == "repair" ||
                                  op == "restartLauncher")) {
                PostEvent(R"({"type":"restarting"})");
                try {
                    const bool canResume = op == "updateEngine" || op == "installServer";
                    RestartLauncher(mRoot, mDebug, mNoSelfUpdate,
                                    canResume ? request.value("resume", fetcher::Json()) : fetcher::Json());
                    mWindow.dispatch([this] {
                        if (!mClosing) { mClosing = true; mWindow.terminate(); }
                    });
                    return;
                } catch (const std::exception &e) {
                    ok = false;
                    error = e.what();
                }
            }
            {
                std::lock_guard<std::mutex> lock(mSnapshotMutex);
                mSnapshot = state.dump();
            }
            mBusy = false;
            PostEvent(fetcher::Json{
                {"type", "action-complete"},
                {"action", request.value("op", "")},
                {"ok", ok},
                {"error", error},
                {"state",
                 state}}.dump(-1, ' ', false, fetcher::Json::error_handler_t::replace));
        });
        return R"({"started":true})";
    }
    std::string OpenInstallFolder() {
        return OpenPath(mRoot, mRoot) ? R"({"ok":true})" : R"({"ok":false,"error":"Could not open folder."})";
    }
    void Close() { mClosing = true; fetcher::cancelUmo(); }

  private:
    // Only fetch and probe on the independent worker. Commit the result on the
    // bridge thread if no foreground command has started since this request.
    std::string PollServers() {
        if (mBusy || mPolling) return R"({"started":false})";
        if (mPoll.joinable()) mPoll.join();
        mPolling = true;
        mPoll = std::thread([this, generation = mGeneration] {
            fetcher::Json list;
            try { list = fetcher::Backend::fetchServers(); }
            catch (const std::exception &) { /* A failed poll leaves the last list intact. */ }
            if (mClosing) return;
            mWindow.dispatch([this, generation, list = std::move(list)]() mutable {
                if (mClosing) return;
                mPolling = false;
                fetcher::Json result = {{"type", "server-list"}};
                if (generation == mGeneration && !mBusy && list.is_array()) {
                    try { result["servers"] = mBackend.applyServerList(std::move(list)); }
                    catch (const std::exception &) { /* Retain the prior list on storage errors. */ }
                }
                mWindow.eval("window.fetcherReceive && window.fetcherReceive(" + result.dump() + ");");
            });
        });
        return R"({"started":true})";
    }
    void PostEvent(const std::string &event) {
        if (mClosing)
            return;
        mWindow.dispatch([this, event] {
            if (!mClosing)
                mWindow.eval("window.fetcherReceive && window.fetcherReceive(" + event + ");");
        });
    }
    webview::webview &mWindow;
    fs::path mRoot;
    bool mDebug = false;
    bool mNoSelfUpdate = false;
    std::string mLoadedRuntime;
    fetcher::Backend mBackend;
    std::atomic<bool> mBusy{false}, mClosing{false}, mUmoActive{false};
    std::thread mWorker, mPoll;
    bool mPolling = false;
    std::uint64_t mGeneration = 0;
    std::mutex mSnapshotMutex;
    std::string mSnapshot;
};

} // namespace

int runFetcherBootstrap();
int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    // A bare downloaded launcher uses the same verified installation workflow as setup.
    int argc = 0;
    auto argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool bootstrap = false;
    if (argv) {
        for (int i = 1; i < argc; ++i)
            if (std::wstring(argv[i]) == L"--install") bootstrap = true;
        LocalFree(argv);
    }
    Options options = ParseOptions();
    if (bootstrap && options.explicitRoot) return runFetcherBootstrap();
    if (options.requestFile.empty() && !options.runUpdater && !options.selfTest &&
        !options.uiSmokeTest && !options.staged && options.umoNxm.empty() &&
        !options.explicitRoot && (bootstrap ||
        (!fs::exists(options.installRoot / L"openmw.exe") &&
         !fs::exists(options.installRoot / L"_fetcher_launcher" / L"settings.json") &&
         !fs::exists(options.installRoot / L"fetcher-launcher-profiles.json") &&
         !fs::exists(options.installRoot / L"fetcher-client-files.json") &&
         !fs::exists(options.installRoot / L"fetcher-launcher-files.json") &&
         !fs::exists(options.installRoot / L"fetcher-tester-tools.json")))) {
        try {
            webview::webview window(options.debug, nullptr);
            window.set_title("Fetcher Launcher");
            SetLauncherWindowIcon(window);
            window.set_size(1120, 760, WEBVIEW_HINT_NONE);
            const fs::path defaultRoot = LR"(C:\Fetcher Simulator)";
            window.init("window.fetcherFirstRun = " + fetcher::Json(fetcher::utf8(defaultRoot.wstring())).dump() + ";");
            window.bind("fetcherPickPath", [&window](const std::string &) {
                IFileDialog *raw = nullptr;
                if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&raw))))
                    return fetcher::Json("").dump();
                std::unique_ptr<IFileDialog, void(*)(IFileDialog*)> dialog(raw, [](IFileDialog *p){ p->Release(); });
                DWORD flags = 0;
                dialog->GetOptions(&flags);
                dialog->SetOptions(flags | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
                const auto owner = window.window();
                if (FAILED(dialog->Show(owner.ok() ? static_cast<HWND>(owner.value()) : nullptr)))
                    return fetcher::Json("").dump();
                IShellItem *item = nullptr;
                if (FAILED(dialog->GetResult(&item))) return fetcher::Json("").dump();
                PWSTR path = nullptr;
                const auto result = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
                item->Release();
                if (FAILED(result)) return fetcher::Json("").dump();
                auto selected = fetcher::utf8(path);
                CoTaskMemFree(path);
                return fetcher::Json(selected).dump();
            });
            window.bind("fetcherCancelInstall", [&window](const std::string &) {
                window.dispatch([&window]{ window.terminate(); });
                return fetcher::Json(true).dump();
            });
            window.bind("fetcherConfirmInstall", [&](const std::string &arguments) {
                try {
                    auto selected = fs::path(fetcher::wide(fetcher::Json::parse(arguments).at(0).get<std::string>()));
                    if (!selected.is_absolute() || selected == selected.root_path())
                        throw std::runtime_error("Choose an absolute dedicated installation folder.");
                    selected = selected.lexically_normal();
                    fetcher::noLinks(selected);
                    if (fs::exists(selected) && (!fs::is_directory(selected) ||
                        (!fs::is_empty(selected) && !fs::exists(selected / L"FetcherLauncher.exe") &&
                         !fs::exists(selected / L"openmw.exe"))))
                        throw std::runtime_error("Choose an empty folder or an existing Fetcher installation.");
                    fs::create_directories(selected);
                    const auto destination = selected / L"FetcherLauncher.exe";
                    fetcher::noLinks(destination);
                    if (!fs::exists(destination)) fs::copy_file(GetExecutablePath(), destination);
                    std::vector<std::wstring> args{L"--install-root", selected.wstring()};
                    if (options.noSelfUpdate) args.push_back(L"--no-self-update");
                    if (options.debug) args.push_back(L"--debug");
                    fetcher::launch(GetExecutablePath(), args, selected);
                    window.dispatch([&window]{ window.terminate(); });
                    return fetcher::Json{{"ok", true}}.dump();
                } catch (const std::exception &e) {
                    return fetcher::Json{{"ok", false}, {"error", e.what()}}.dump();
                }
            });
            window.navigate(PathToFileUrl(EmbeddedUi(GetExecutablePath())));
            window.run();
            return 0;
        } catch (const std::exception &e) {
            MessageBoxW(nullptr, fetcher::wide(e.what()).c_str(), L"Fetcher Launcher", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
    // Browser callbacks bypass the worker/update lock and never open another launcher window.
    if (!options.umoNxm.empty()) {
        const auto callbackResult = options.installRoot / "_fetcher_launcher" / "umo" / "callback-result.json";
        try {
            fetcher::writeAtomic(callbackResult, "{\"received\":true,\"forwarded\":false}");
            auto publicLink = fetcher::parseUmoLink(options.umoNxm);
            publicLink.erase("query");
            publicLink["received"] = true;
            publicLink["forwarded"] = false;
            fetcher::writeAtomic(callbackResult, publicLink.dump());
            fetcher::forwardUmoLink(options.installRoot, options.umoNxm);
            publicLink["forwarded"] = true;
            fetcher::writeAtomic(callbackResult, publicLink.dump());
            return 0;
        } catch (...) {
            // Tokens and signed URLs must never reach a log or error report.
            return 1;
        }
    }
    fetcher::allowLocalFixtures(options.allowLocalFixtures && !options.requestFile.empty());
    if (!options.nexusFixture.empty()) fetcher::nexusFixtureUrl(options.nexusFixture);
    const fs::path executablePath = GetExecutablePath();
    fs::path uiPath;
    if (options.requestFile.empty() && !options.runUpdater) {
        try {
            uiPath = EmbeddedUi(executablePath);
        } catch (const std::exception &e) {
            if (!options.logFile.empty())
                fetcher::writeAtomic(options.logFile, fetcher::Json{{"error", e.what()}}.dump());
            else
                MessageBoxW(nullptr, fetcher::wide(e.what()).c_str(), L"Fetcher Launcher", MB_OK | MB_ICONERROR);
            return 1;
        }
    }
    if (options.uiSmokeTest && options.logFile.empty())
        return 2;
    if (options.uiSmokeTest && uiPath.empty()) {
        fetcher::writeAtomic(options.logFile,
            R"({"ok":false,"webView2Loaded":false,"error":"Launcher UI files are missing."})");
        return 1;
    }

    if (!options.requestFile.empty()) {
        try {
            fetcher::Backend backend(options.installRoot);
            if (options.noSelfUpdate) backend.disableSelfUpdate();
            auto result = backend.command(fetcher::readJson(options.requestFile));
            if (!options.logFile.empty())
                fetcher::writeAtomic(options.logFile, result.dump(2));
            return 0;
        } catch (const std::exception &e) {
            if (!options.logFile.empty())
                fetcher::writeAtomic(options.logFile, fetcher::Json{{"error", e.what()}}.dump(-1, ' ', false, fetcher::Json::error_handler_t::replace));
            return 1;
        }
    }
    if (options.runUpdater) {
        std::ofstream log;
        if (!options.logFile.empty()) {
            log.open(options.logFile, std::ios::binary | std::ios::trunc);
        }

        const UpdaterProcessResult result = RunNativeUpdater(
            options.installRoot, options.quickCheck, options.statusOnly, options.noSelfUpdate, [&log](const std::string &output) {
                if (log) {
                    log.write(output.data(), static_cast<std::streamsize>(output.size()));
                    log.flush();
                }
            });
        return static_cast<int>(result.exitCode);
    }

    if (options.selfTest) {
        const bool backendAvailable = true;
        const bool uiExists = !uiPath.empty() && fs::exists(uiPath);
        return backendAvailable && uiExists ? 0 : 1;
    }

    int uiSmokeResult = 1;
    try {
        if (StartStagedLauncher(options, executablePath)) {
            return 0;
        }
        CleanupOldStagedLaunchers(executablePath);
        if (!fetcher::recoverInstallTransactions(options.installRoot).empty()) {
            if (options.uiSmokeTest) {
                fetcher::writeAtomic(options.logFile,
                    R"({"ok":false,"error":"Recovered an interrupted install; rerun the UI smoke test."})");
                return 1;
            }
            if (!fs::is_regular_file(options.installRoot / L"FetcherLauncher.exe"))
                throw std::runtime_error(
                    "Interrupted first installation was restored. Run the setup/bootstrap again.");
            std::vector<std::wstring> args{L"--install-root", options.installRoot.wstring()};
            if (options.noSelfUpdate) args.push_back(L"--no-self-update");
            fetcher::launch(options.installRoot / L"FetcherLauncher.exe", args, options.installRoot);
            return 0;
        }

        webview::webview window(options.debug, nullptr);
        LauncherApp app(window, options.installRoot, executablePath, uiPath, options.debug, options.noSelfUpdate);

        window.set_title("Fetcher Launcher");
        SetLauncherWindowIcon(window);
        window.set_size(1120, 760, WEBVIEW_HINT_NONE);
        window.set_size(860, 620, WEBVIEW_HINT_MIN);

        window.bind("fetcherGetStatus", [&app](const std::string &) { return app.GetStatusJson(); });
        window.bind("fetcherUiReady", [&options](const std::string &) {
            return ConfirmRestart(options);
        });
        window.bind("fetcherCommand", [&app](const std::string &request) { return app.Command(request); });
        window.bind("fetcherPickPath", [&window](const std::string &arguments) {
            const auto kind = fetcher::Json::parse(arguments).at(0).get<std::string>();
            IFileDialog *raw = nullptr;
            if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&raw))))
                return fetcher::Json("").dump();
            auto release = [](IFileDialog *dialog) { dialog->Release(); };
            std::unique_ptr<IFileDialog, decltype(release)> dialog(raw, release);
            DWORD flags = 0;
            dialog->GetOptions(&flags);
            if (kind == "folder")
                flags |= FOS_PICKFOLDERS;
            dialog->SetOptions(flags | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            const auto owner = window.window();
            if (FAILED(dialog->Show(owner.ok() ? static_cast<HWND>(owner.value()) : nullptr)))
                return fetcher::Json("").dump();
            IShellItem *item = nullptr;
            if (FAILED(dialog->GetResult(&item)))
                return fetcher::Json("").dump();
            PWSTR path = nullptr;
            const auto result = item->GetDisplayName(SIGDN_FILESYSPATH, &path);
            item->Release();
            if (FAILED(result))
                return fetcher::Json("").dump();
            auto selected = fetcher::utf8(path);
            CoTaskMemFree(path);
            return fetcher::Json(selected).dump();
        });
        window.bind("fetcherOpenInstallFolder",
                    [&app](const std::string &) { return app.OpenInstallFolder(); });
        if (options.uiSmokeTest) {
            window.init("window.fetcherUiSmokeTest = true;");
            window.bind("fetcherUiSmokeComplete", [&](const std::string &arguments) {
                const auto value = fetcher::Json::parse(arguments).at(0);
                const fetcher::Json report = {
                    {"ok", value.value("ok", false)},
                    {"webView2Loaded", true},
                    {"bridgeReady", value.value("bridgeReady", false)},
                    {"checks", value.value("checks", fetcher::Json::object())},
                    {"error", value.value("error", "")}};
                fetcher::writeAtomic(options.logFile, report.dump(2));
                uiSmokeResult = report.at("ok").get<bool>() ? 0 : 1;
                window.dispatch([&window] { window.terminate(); });
                return R"({"recorded":true})";
            });
        }

        if (uiPath.empty()) {
            window.set_html(FallbackHtml());
        } else {
            window.navigate(PathToFileUrl(uiPath));
        }
        window.run();
        app.Close();
        if (options.uiSmokeTest)
            return uiSmokeResult;
    } catch (const webview::exception &exception) {
        if (options.uiSmokeTest) {
            DWORD session = 0;
            ProcessIdToSessionId(GetCurrentProcessId(), &session);
            const std::string detail = exception.what();
            fetcher::writeAtomic(options.logFile, fetcher::Json{{"ok", false},
                {"webView2Loaded", false}, {"windowsSession", session},
                {"errorCode", exception.error().code()},
                {"error", detail.empty() ? "WebView2 initialization failed in this Windows session." : detail}}.dump());
            return 1;
        }
        const std::wstring message = L"Fetcher Launcher could not start.\n\n" + Utf8ToWide(exception.what()) +
                                     L"\n\nMicrosoft Edge WebView2 Runtime may need to be installed.";
        MessageBoxW(nullptr, message.c_str(), L"Fetcher Launcher", MB_OK | MB_ICONERROR);
        return 1;
    } catch (const std::exception &exception) {
        if (options.uiSmokeTest) {
            fetcher::writeAtomic(options.logFile, fetcher::Json{{"ok", false},
                {"error", exception.what()}}.dump(-1, ' ', false, fetcher::Json::error_handler_t::replace));
            return 1;
        }
        const std::wstring message = Utf8ToWide(exception.what());
        MessageBoxW(nullptr, message.c_str(), L"Fetcher Launcher", MB_OK | MB_ICONERROR);
        return 1;
    }

    return 0;
}
