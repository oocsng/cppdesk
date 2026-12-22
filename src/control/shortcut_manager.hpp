#pragma once

#include <string>

#if defined(_WIN32)
struct HWND__;
struct tagCOPYDATASTRUCT;
#endif

namespace cppdesk {

class ShortcutManager {
public:
    // Creates a Windows .lnk shortcut on the current user's desktop
    static bool createDesktopShortcut(const std::string& deskId, const std::string& customAlias = "");

    // Check if cppdesk:// URL protocol is registered in HKCU
    static bool isUriProtocolRegistered();

    // Register or unregister cppdesk:// URL protocol in HKCU
    static bool setUriProtocolRegistered(bool enable);

    // Parses a raw command line string or URI into a clean 9-digit desk ID if present
    static std::string parseStartupConnectTarget(const std::wstring& cmdLine);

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
