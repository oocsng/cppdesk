#include "core/protocol.hpp"
#include "core/crypto_identity.hpp"
#include "net/network_engine.hpp"
#include "ui/ui_window.hpp"
#include "control/shortcut_manager.hpp"
#include "net/updater.hpp"
#if defined(_WIN32)
#include "control/windows_service_manager.hpp"
#endif
#if defined(__linux__)
#include "net/linux_updater.hpp"
#endif

#include <filesystem>
#include <fstream>

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <timeapi.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <climits>
#include <mach-o/dyld.h>
#endif
#include <iostream>
#endif

#include <string>
#include <vector>
#include <cstdio>
#include <chrono>
#include <thread>
#include <atomic>

// A fixed identity so every --ui-snapshot run draws the same screens: a known desk ID and session code.
static void prepareSnapshotIdentity(cppdesk::IdentityManager& id) {
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    {
        std::ofstream cfg(id.configFilePath(), std::ios::trunc);
        cfg << "desk_id=482910375\n" << "totp_secret=JBSWY3DPEHPK3PXP\n";
    }
    id.loadOrCreate();
    id.setSessionCode("k7m2qpx4");
}

#if defined(_WIN32)

// Windows takes the DLLs the app needs from System32 only, not from a fake one next to CppDesk.exe (often in Downloads)
extern "C" const IMAGE_LOAD_CONFIG_DIRECTORY64 _load_config_used = {
    .Size = sizeof(IMAGE_LOAD_CONFIG_DIRECTORY64), .DependentLoadFlags = LOAD_LIBRARY_SEARCH_SYSTEM32 };

// Not the ban on generated code: graphics drivers compile shaders inside the process.
static void hardenProcess() {
    SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS);

    PROCESS_MITIGATION_IMAGE_LOAD_POLICY images{};   // no DLLs from a network share or from a sandboxed program's folder
    images.NoRemoteImages = 1;
    images.NoLowMandatoryLabelImages = 1;
    SetProcessMitigationPolicy(ProcessImageLoadPolicy, &images, sizeof(images));
}

// No AppInit DLLs or other programs' hook DLLs from here on. The main window gets this only after its first focus:
// switched on before that, Windows voice typing (Win+H) finds no text box in it.
static void blockHookDlls() {
    PROCESS_MITIGATION_EXTENSION_POINT_DISABLE_POLICY extensions{};
    extensions.DisableExtensionPoints = 1;
    SetProcessMitigationPolicy(ProcessExtensionPointDisablePolicy, &extensions, sizeof(extensions));
}

int WINAPI WinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, LPSTR /*lpCmdLine*/, int nCmdShow) {
    hardenProcess();
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const cppdesk::StartupOptions options = cppdesk::ShortcutManager::parseStartupOptions(
        argv && argc > 1 ? std::vector<std::wstring>(argv + 1, argv + argc) : std::vector<std::wstring>());
    LocalFree(argv);
    if (!options.opensWindow()) blockHookDlls();
    // Request 1ms scheduler timer resolution for precise 60 FPS frame pacing and jitter-free sleep
    struct MultimediaTimerScope {
        MultimediaTimerScope() { timeBeginPeriod(1); }
        ~MultimediaTimerScope() { timeEndPeriod(1); }
    } mmTimerScope;
    // Windows 11 drops that precision while the window is minimized, unless told not to
    PROCESS_POWER_THROTTLING_STATE throttling{ PROCESS_POWER_THROTTLING_CURRENT_VERSION, PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION, 0 };
    SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof(throttling));

    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    OleInitialize(nullptr);

    const int instanceId = options.instanceId;

    if (options.serviceControl || options.serviceRun) {
        // Windows background service mode is not supported (ServiceMain stub disabled).
        OleUninitialize();
        return 1;
    }
    if (!options.updateTarget.empty()) {
        OleUninitialize();
        return cppdesk::AutoUpdater::applySelfUpdateAndRestart(options.updateTarget, options.updateWaitPid);
    }

    if (!options.uiSnapshotDir.empty()) {
        if (options.uiSnapshotBad) {
            OleUninitialize();
            return 1;
        }
        // Fixed identity so every run draws the same pixels: its own instance, a known desk ID and session code.
        constexpr int kSnapshotInstance = 4243;
        cppdesk::IdentityManager snapIdentity(kSnapshotInstance);
        prepareSnapshotIdentity(snapIdentity);
        cppdesk::NetworkEngine snapNetwork(snapIdentity);
        int written = cppdesk::CppDeskWindow::runUiSnapshots(snapIdentity, snapNetwork, options.uiSnapshotDir, options.uiSnapshotRecord,
                                                             options.uiSnapshotWidth, options.uiSnapshotHeight, options.uiSnapshotText);
        std::error_code ec;
        std::filesystem::remove(snapIdentity.configFilePath(), ec);
        OleUninitialize();
        return written > 0 ? 0 : 1;
    }

    if (options.relayServer) {
        const uint16_t relayPort = options.relayPort ? options.relayPort : cppdesk::DEFAULT_RELAY_PORT;
        cppdesk::RelayServer server;
        if (!server.start(relayPort)) {
            return 1;
        }
        while (server.isRunning()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
        }
        return 0;
    }

    // Clean up temporary update binary if left behind from previous self-update
    wchar_t tempDir[MAX_PATH]{};
    if (GetTempPathW(MAX_PATH, tempDir) > 0) {
        std::wstring updateTemp = std::wstring(tempDir) + L"CppDesk_update.exe";
        DeleteFileW(updateTemp.c_str());
    }

    // Enforce single-instance per instanceId to prevent zombie instances and duplicate tray icons
    std::wstring mutexName = L"Local\\CppDesk_SingleInstance_Mutex_" + std::to_wstring(instanceId);
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, mutexName.c_str());
    const DWORD mutexError = GetLastError();
    if (mutexError == ERROR_ALREADY_EXISTS || mutexError == ERROR_ACCESS_DENIED) {   // denied: the running copy is elevated
        blockHookDlls();   // this copy only hands over and leaves
        HWND existingHwnd = FindWindowW(L"CppDeskMainWindowClass", nullptr);
        if (existingHwnd) {
            if (IsIconic(existingHwnd)) {
                ShowWindow(existingHwnd, SW_RESTORE);
            } else {
                ShowWindow(existingHwnd, SW_SHOW);
            }
            SetForegroundWindow(existingHwnd);
            cppdesk::ShortcutManager::sendConnectRequest(existingHwnd, cppdesk::ShortcutManager::parseStartupConnectTarget(GetCommandLineW()));
        }
        if (hMutex) CloseHandle(hMutex);
        OleUninitialize();
        return 0;
    }
    // A remote "reboot to Safe Mode" lasts one boot: undo it as soon as we run, even if the viewer never returns.
    cppdesk::WindowsServiceManager::clearSafeBootIfActive();

    cppdesk::IdentityManager identity(instanceId);
    identity.loadOrCreate();

    cppdesk::NetworkEngine network(identity);
    network.start();

    bool fromLink = false;
    const std::string connectTarget = cppdesk::ShortcutManager::parseStartupConnectTarget(GetCommandLineW(), &fromLink);
    cppdesk::CppDeskWindow window(identity, network, fromLink ? "" : connectTarget);
    window.afterFirstFocus(blockHookDlls);
    if (!window.create(hInstance, nCmdShow)) {
        network.stop();
        if (hMutex) CloseHandle(hMutex);
        OleUninitialize();
        return 1;
    }
    if (fromLink) window.requestConnect(connectTarget);   // any web page can open a link, so ask first

    int exitCode = window.messageLoop();
    const bool shouldRelaunch = window.relaunchRequested();
    network.stop();
    if (hMutex) CloseHandle(hMutex);
    OleUninitialize();

    // Restart after releasing the single-instance mutex so the new copy does not exit on ERROR_ALREADY_EXISTS.
    if (shouldRelaunch) {
        std::wstring exePath(1024, L'\0');
        DWORD len = GetModuleFileNameW(nullptr, exePath.data(), static_cast<DWORD>(exePath.size()));
        if (len > 0 && len < exePath.size()) {
            exePath.resize(len);
            std::wstring cmdLine = GetCommandLineW();
            std::vector<wchar_t> cmdBuf(cmdLine.begin(), cmdLine.end());
            cmdBuf.push_back(L'\0');
            STARTUPINFOW si{};
            si.cb = sizeof(si);
            PROCESS_INFORMATION pi{};
            if (CreateProcessW(exePath.c_str(), cmdBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                CloseHandle(pi.hProcess);
                CloseHandle(pi.hThread);
            }
        }
    }

    return exitCode;
}

#elif defined(__APPLE__) || defined(__linux__) || defined(__unix__)

static std::atomic<bool> g_shutdownRequested{false};

static void handlePosixSignal(int sig) {
    (void)sig;
    g_shutdownRequested.store(true);
}

int main(int argc, char* argv[]) {
    // Ignore SIGPIPE to avoid unhandled socket closures killing process
    std::signal(SIGPIPE, SIG_IGN);
    std::signal(SIGINT, handlePosixSignal);
    std::signal(SIGTERM, handlePosixSignal);


    // One wide character per byte, so every byte of a UTF-8 argument survives the way there and back
    std::vector<std::wstring> args;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        args.emplace_back(arg.begin(), arg.end());
    }
    const cppdesk::StartupOptions options = cppdesk::ShortcutManager::parseStartupOptions(args);
    const int instanceId = options.instanceId;
    const bool fromLink = options.fromLink;
    const bool headlessHostOnly = options.hostOnly || options.serviceRun;
    const std::string connectTarget = options.connectTarget;
    const std::string uiSnapshotDir(options.uiSnapshotDir.begin(), options.uiSnapshotDir.end());

#if defined(__linux__) || defined(__APPLE__)
    if (!uiSnapshotDir.empty()) {
        if (options.uiSnapshotBad) return 1;
        constexpr int kSnapshotInstance = 4243;
        cppdesk::IdentityManager snapIdentity(kSnapshotInstance);
        prepareSnapshotIdentity(snapIdentity);
        cppdesk::NetworkEngine snapNetwork(snapIdentity);
        int written = cppdesk::CppDeskWindow::runUiSnapshots(snapIdentity, snapNetwork, uiSnapshotDir,
                                                             options.uiSnapshotWidth, options.uiSnapshotHeight, options.uiSnapshotText);
        std::error_code ec;
        std::filesystem::remove(snapIdentity.configFilePath(), ec);
        return written > 0 ? 0 : 1;
    }
#endif

    if (options.relayServer) {
        const uint16_t relayPort = options.relayPort ? options.relayPort : cppdesk::DEFAULT_RELAY_PORT;
        cppdesk::RelayServer server;
        if (!server.start(relayPort)) {
            std::cerr << "Failed to start relay server on port " << relayPort << "\n";
            return 1;
        }
        std::cout << "CppDesk Relay Server running on port " << relayPort << "...\n";
        while (server.isRunning() && !g_shutdownRequested.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        server.stop();
        return 0;
    }

    // Single-instance protection via POSIX advisory file locking in a user-private directory (never unlinked).
    std::string lockDir;
    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && xdg[0] == '/') {
        lockDir = std::string(xdg) + "/cppdesk";
    } else if (const char* home = std::getenv("HOME"); home && home[0] == '/') {
        lockDir = std::string(home) + "/.cppdesk";
    }
    int lockFd = -1;
    const std::string inboxPath = lockDir + "/connect_" + std::to_string(instanceId) + ".sock";
    if (!lockDir.empty()) {
        ::mkdir(lockDir.c_str(), 0700);
        ::chmod(lockDir.c_str(), 0700);
        std::string lockPath = lockDir + "/single_instance_" + std::to_string(instanceId) + ".lock";
        lockFd = open(lockPath.c_str(), O_CREAT | O_RDWR | O_NOFOLLOW | O_CLOEXEC, 0600);
        struct stat st{};
        if (lockFd < 0 || fstat(lockFd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
            flock(lockFd, LOCK_EX | LOCK_NB) != 0) {
            std::cout << "Another instance of CppDesk (instance " << instanceId << ") is already running.\n";
            if (!connectTarget.empty()) cppdesk::ShortcutManager::sendConnectRequest(inboxPath, connectTarget);
            if (lockFd >= 0) close(lockFd);
            return 0;
        }
    }

    cppdesk::IdentityManager identity(instanceId);
    identity.loadOrCreate();

    cppdesk::NetworkEngine network(identity);
    network.start();

#if defined(__linux__) || defined(__unix__)
    if (!std::getenv("DISPLAY")) {
        setenv("DISPLAY", ":0", 0);
    }
#endif

    if (headlessHostOnly) {
        std::cout << "CppDesk Host Daemon running (ID: " << identity.deskId() << ")...\n";
        while (network.isRunning() && !g_shutdownRequested.load()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }
        network.stop();
        if (lockFd >= 0) {
            flock(lockFd, LOCK_UN);
            close(lockFd);
        }
        return 0;
    }

    cppdesk::CppDeskWindow window(identity, network, fromLink ? "" : connectTarget);
    if (!window.create()) {
        std::cerr << "Failed to create CppDesk window.\n";
        network.stop();
        if (lockFd >= 0) {
            flock(lockFd, LOCK_UN);
            close(lockFd);
        }
        return 1;
    }
    if (fromLink) window.requestConnect(connectTarget);   // any web page can open a link, so ask first

#if defined(__linux__) || defined(__APPLE__)
    // The signal handler only sets a flag; close the window from here so Ctrl+C and SIGTERM end the app.
    // A second copy started for a link or --connect leaves its desk ID in the inbox.
    const int inbox = lockFd >= 0 ? cppdesk::ShortcutManager::openConnectInbox(inboxPath) : -1;
    std::atomic<bool> loopDone{false};
    std::thread signalWatcher([&] {
        while (!loopDone.load()) {
            if (g_shutdownRequested.exchange(false)) window.requestQuit();
            if (const std::string id = cppdesk::ShortcutManager::readConnectRequest(inbox); !id.empty()) window.requestConnect(id);
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
        }
    });
    int exitCode = window.messageLoop();
    loopDone = true;
    signalWatcher.join();
    if (inbox >= 0) {
        close(inbox);
        unlink(inboxPath.c_str());
    }
#else
    int exitCode = window.messageLoop();
#endif
    network.stop();

    if (lockFd >= 0) {
        flock(lockFd, LOCK_UN);
        close(lockFd);
    }

#if defined(__linux__)
    // Restart in place once the single-instance lock is released (a copy started earlier would see it held).
    if (window.relaunchRequested()) cppdesk::linux_update::restart(cppdesk::linux_update::current(), argv);
#elif defined(__APPLE__)
    if (window.relaunchRequested()) {
        char self[PATH_MAX] = {};
        uint32_t size = sizeof(self);
        if (_NSGetExecutablePath(self, &size) == 0) execv(self, argv);
    }
#endif
    return exitCode;
}

#endif
