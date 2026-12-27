#pragma once

#include <cstdint>
#include <string>
#include <vector>

#if defined(_WIN32)
struct HWND__;
struct tagCOPYDATASTRUCT;
#endif

namespace cppdesk {

// What the command line asks for.
struct StartupOptions {
    int           instanceId = 1;
    bool          serviceControl = false;   // --service-install, -uninstall, -start or -stop
    bool          serviceRun = false;
    bool          hostOnly = false;
    bool          relayServer = false;
    uint16_t      relayPort = 0;            // 0 = the default
    bool          uiSnapshotRecord = false;
    std::wstring  uiSnapshotDir;
    int           uiSnapshotWidth = 0;      // 0 = default (1280); valid: 640..3840
    int           uiSnapshotHeight = 0;     // 0 = default (800); valid: 480..2160
    int           uiSnapshotText = -1;      // -1 = default; 0=small, 1=medium, 2=large, 3=largest
    bool          uiSnapshotBad = false;    // invalid --ui-snapshot-size or --ui-snapshot-text
    std::wstring  updateTarget;
    unsigned long updateWaitPid = 0;
    std::string   connectTarget;            // a 9-digit desk ID, or whatever else followed --connect
    bool          fromLink = false;         // a cppdesk:// link named it, so the user must confirm
    // False for the ways the Windows app runs without its main window
    bool opensWindow() const { return !serviceControl && !serviceRun && !relayServer && uiSnapshotDir.empty() && updateTarget.empty(); }
};

class ShortcutManager {
public:
    // Reads the arguments after the program name, up to the first link (see isLinkArgument).
    static StartupOptions parseStartupOptions(const std::vector<std::wstring>& args);

    // Creates a Windows .lnk shortcut on the current user's desktop
    static bool createDesktopShortcut(const std::string& deskId, const std::string& customAlias = "");

    // Check if cppdesk:// URL protocol is registered in HKCU
    static bool isUriProtocolRegistered();

    // Register or unregister cppdesk:// URL protocol in HKCU
    static bool setUriProtocolRegistered(bool enable);

    // Parses a raw command line string or URI into a clean 9-digit desk ID if present. fromLink: a cppdesk:// link
    // named it, so the user must confirm before anything connects.
    static std::string parseStartupConnectTarget(const std::wstring& cmdLine, bool* fromLink = nullptr);

    // True for the argument the URL handler passes. A link can hold a quote and so add arguments of its own:
    // nothing on the command line from this one on may be read as an option.
    static bool isLinkArgument(const std::wstring& arg);

    // The 9-digit desk ID of a cppdesk:// link, or "" when the link holds anything besides one
    static std::string deskIdFromLink(const std::string& link);

    // A second copy of the app hands its desk ID to the running one, which asks the user before it connects.
#if defined(_WIN32)
    static constexpr unsigned long kConnectRequest = 0x4B4C4443;   // WM_COPYDATA dwData, 'CDLK'
    static bool sendConnectRequest(HWND__* window, const std::string& deskId);
    static std::string readConnectRequest(const tagCOPYDATASTRUCT* data);   // "" when it is something else
#else
    static int openConnectInbox(const std::string& socketPath);    // -1 on failure
    static bool sendConnectRequest(const std::string& socketPath, const std::string& deskId);
    static std::string readConnectRequest(int inbox);              // "" when nothing waits
#endif

    // Sanitizes desk ID string (removing spaces, non-digits)
    static std::string sanitizeDeskId(const std::string& input);
};

} // namespace cppdesk
