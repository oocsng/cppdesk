#include "shortcut_manager.hpp"
#include "../core/crypto_identity.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <shlwapi.h>
#else
#include <cstring>
#include <fcntl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#include <vector>
#include <sstream>
#include <algorithm>
#include <filesystem>

namespace cppdesk {

#if defined(_WIN32)
namespace {

std::wstring getCurrentExecutablePath() {
    std::vector<wchar_t> buf(MAX_PATH, L'\0');
    while (buf.size() <= 32768) {
        DWORD len = GetModuleFileNameW(NULL, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size() - 1) {
            return std::wstring(buf.data(), len);
        }
        buf.resize(buf.size() * 2, L'\0');
    }
    return {};
}

} // namespace
#endif

std::string ShortcutManager::sanitizeDeskId(const std::string& input) {
    std::string clean;
    for (char c : input) {
        if (c >= '0' && c <= '9') {
            clean += c;
        }
    }
    if (clean.size() > 9) {
        clean = clean.substr(0, 9);
    }
    return clean;
}

bool ShortcutManager::createDesktopShortcut(const std::string& deskId, const std::string& customAlias) {
#if !defined(_WIN32)
    (void)deskId; (void)customAlias;
    return false;
#else
    std::string cleanId = sanitizeDeskId(deskId);
    if (cleanId.size() != 9) {
        return false;
    }

    std::wstring exePath = getCurrentExecutablePath();
    if (exePath.empty()) {
        return false;
    }

    PWSTR pDesktopPath = nullptr;
    HRESULT hr = SHGetKnownFolderPath(FOLDERID_Desktop, 0, NULL, &pDesktopPath);
    if (FAILED(hr) || !pDesktopPath) {
        if (pDesktopPath) {
            CoTaskMemFree(pDesktopPath);
            pDesktopPath = nullptr;
        }
        return false;
    }

    std::wstring desktopDir = pDesktopPath;
    if (pDesktopPath) {
        CoTaskMemFree(pDesktopPath);
        pDesktopPath = nullptr;
    }

    std::wstring safeName;
    if (!customAlias.empty()) {
        int wlen = MultiByteToWideChar(CP_UTF8, 0, customAlias.c_str(), -1, NULL, 0);
        if (wlen > 0) {
            std::vector<wchar_t> wbuf(wlen);
            MultiByteToWideChar(CP_UTF8, 0, customAlias.c_str(), -1, wbuf.data(), wlen);
            safeName = wbuf.data();
        }
    }
    if (safeName.empty()) {
        std::wstring wId(cleanId.begin(), cleanId.end());
        safeName = L"CppDesk - " + wId;
    } else {
        safeName = L"CppDesk - " + safeName;
    }

    // Sanitize filename for Windows
    for (auto& ch : safeName) {
        if (ch == L'\\' || ch == L'/' || ch == L':' || ch == L'*' ||
            ch == L'?' || ch == L'"' || ch == L'<' || ch == L'>' || ch == L'|') {
            ch = L'_';
        }
    }

    std::wstring fullPath = desktopDir + L"\\" + safeName + L".lnk";

    HRESULT coInitHr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    IShellLinkW* psl = nullptr;
    hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (LPVOID*)&psl);
    bool success = false;
    if (SUCCEEDED(hr) && psl) {
        psl->SetPath(exePath.c_str());
        std::wstring args = L"--connect " + std::wstring(cleanId.begin(), cleanId.end());
        psl->SetArguments(args.c_str());
        psl->SetDescription(L"Connect to CppDesk Remote");

        IPersistFile* ppf = nullptr;
        hr = psl->QueryInterface(IID_IPersistFile, (LPVOID*)&ppf);
        if (SUCCEEDED(hr) && ppf) {
            hr = ppf->Save(fullPath.c_str(), TRUE);
            if (SUCCEEDED(hr)) {
                success = true;
            }
            ppf->Release();
        }
        psl->Release();
    }

    if (SUCCEEDED(coInitHr)) {
        CoUninitialize();
    }
    return success;
#endif
}

bool ShortcutManager::isUriProtocolRegistered() {
#if !defined(_WIN32)
    return false;
#else
    HKEY hKey = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk", 0, KEY_READ, &hKey) == ERROR_SUCCESS) {
        RegCloseKey(hKey);
        return true;
    }
    return false;
}

bool ShortcutManager::setUriProtocolRegistered(bool enable) {
    if (!enable) {
        // Delete protocol key tree
        LSTATUS st = RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk");
        return (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
    }

    std::wstring exePath = getCurrentExecutablePath();
    if (exePath.empty()) {
        return false;
    }

    HKEY hKey = nullptr;
    LSTATUS st = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk", 0, NULL, 0,
                                KEY_WRITE, NULL, &hKey, NULL);
    if (st != ERROR_SUCCESS) {
        return false;
    }

    const wchar_t* desc = L"URL:CppDesk Remote Connection";
    LSTATUS stDesc = RegSetValueExW(hKey, NULL, 0, REG_SZ, (const BYTE*)desc, (DWORD)((wcslen(desc) + 1) * sizeof(wchar_t)));
    const wchar_t* emptyVal = L"";
    LSTATUS stProto = RegSetValueExW(hKey, L"URL Protocol", 0, REG_SZ, (const BYTE*)emptyVal, (DWORD)sizeof(wchar_t));
    RegCloseKey(hKey);
    if (stDesc != ERROR_SUCCESS || stProto != ERROR_SUCCESS) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk");
        return false;
    }

    HKEY hCmdKey = nullptr;
    st = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk\\shell\\open\\command", 0, NULL, 0,
                         KEY_WRITE, NULL, &hCmdKey, NULL);
    if (st != ERROR_SUCCESS) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk");
        return false;
    }

    std::wstring cmd = L"\"" + exePath + L"\" \"%1\"";
    LSTATUS stCmd = RegSetValueExW(hCmdKey, NULL, 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(hCmdKey);
    if (stCmd != ERROR_SUCCESS) {
        RegDeleteTreeW(HKEY_CURRENT_USER, L"Software\\Classes\\cppdesk");
        return false;
    }

    return true;
#endif
}

#if !defined(_WIN32)
// There is no URL-scheme registry to write to here.
bool ShortcutManager::setUriProtocolRegistered(bool) {
    return false;
}
#endif

std::string ShortcutManager::deskIdFromLink(const std::string& link) {
    if (link.rfind("cppdesk://", 0) != 0) return "";
    std::string id = link.substr(10);
    while (!id.empty() && (id.back() == '/' || id.back() == '\\')) id.pop_back();
    const uint64_t deskId = CryptoUtils::parseDeskId(id);
    return deskId ? std::to_string(deskId) : "";
}

#if defined(_WIN32)
bool ShortcutManager::sendConnectRequest(HWND window, const std::string& deskId) {
    COPYDATASTRUCT data{};
    data.dwData = kConnectRequest;
    data.cbData = static_cast<DWORD>(deskId.size());
    data.lpData = const_cast<char*>(deskId.data());
    DWORD_PTR handled = 0;
    return SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 3000, &handled) && handled;
}

std::string ShortcutManager::readConnectRequest(const COPYDATASTRUCT* data) {
    if (!data || data->dwData != kConnectRequest || !data->lpData || data->cbData != 9) return "";
    return std::string(static_cast<const char*>(data->lpData), data->cbData);
}
#else
namespace {
bool inboxAddress(const std::string& path, sockaddr_un& addr) {
    addr = {};
    addr.sun_family = AF_UNIX;
    if (path.size() >= sizeof(addr.sun_path)) return false;
    std::memcpy(addr.sun_path, path.c_str(), path.size() + 1);
    return true;
}
} // namespace

int ShortcutManager::openConnectInbox(const std::string& socketPath) {
    sockaddr_un addr;
    if (!inboxAddress(socketPath, addr)) return -1;
    const int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return -1;
    fcntl(fd, F_SETFD, FD_CLOEXEC);
    unlink(socketPath.c_str());   // left behind by a crash; the caller holds the single-instance lock
    if (bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

bool ShortcutManager::sendConnectRequest(const std::string& socketPath, const std::string& deskId) {
    sockaddr_un addr;
    if (!inboxAddress(socketPath, addr)) return false;
    const int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    const bool sent = sendto(fd, deskId.data(), deskId.size(), MSG_DONTWAIT, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) ==
                      static_cast<ssize_t>(deskId.size());
    close(fd);
    return sent;
}

std::string ShortcutManager::readConnectRequest(int inbox) {
    char buf[16];   // longer than a desk ID, so an oversized request arrives cut but still wrong
    const ssize_t n = recv(inbox, buf, sizeof(buf), MSG_DONTWAIT);
    return n > 0 ? std::string(buf, static_cast<size_t>(n)) : "";
}
#endif

static std::string linkText(const std::wstring& arg) {
    std::string link;
    for (wchar_t c : arg) link += c < 128 ? static_cast<char>(c) : '?';
    return link;
}

bool ShortcutManager::isLinkArgument(const std::wstring& arg) {
    std::wstring lower = arg;
    for (wchar_t& c : lower) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
    return lower.find(L"cppdesk:") != std::wstring::npos;
}

StartupOptions ShortcutManager::parseStartupOptions(const std::vector<std::wstring>& args) {
    StartupOptions o;
    bool haveDesk = false;   // the first valid desk ID counts
    auto connectTo = [&](const std::wstring& value, bool keepOther) {
        if (haveDesk) return;
        const std::string target(value.begin(), value.end());
        const std::string clean = sanitizeDeskId(target);
        haveDesk = clean.size() == 9;
        if (haveDesk) o.connectTarget = clean;
        else if (keepOther) o.connectTarget = target;
    };
    for (size_t i = 0; i < args.size(); ++i) {
        const std::wstring& arg = args[i];
        const bool hasValue = i + 1 < args.size();
        if (isLinkArgument(arg)) {   // the rest came with the link
            if (!haveDesk) {
                o.fromLink = true;
                o.connectTarget = deskIdFromLink(linkText(arg));
            }
            break;
        }
        if (arg == L"--service-install" || arg == L"--service-uninstall" || arg == L"--service-start" || arg == L"--service-stop") {
            o.serviceControl = true;
        } else if (arg == L"--service-run") {
            o.serviceRun = true;
        } else if (arg == L"--daemon" || arg == L"--host-only") {
            o.hostOnly = true;
        } else if (arg == L"--update-target" && hasValue) {
            o.updateTarget = args[++i];
        } else if (arg == L"--wait-pid" && hasValue) {
            try {
                o.updateWaitPid = std::stoul(args[++i]);
            } catch (...) {}
        } else if (arg == L"--instance" && hasValue) {
            try {
                o.instanceId = std::stoi(args[++i]);
            } catch (...) {}
        } else if (arg == L"--ui-snapshot" && hasValue) {
            o.uiSnapshotDir = args[++i];
        } else if (arg == L"--ui-snapshot-size" && !o.uiSnapshotDir.empty()) {
            o.uiSnapshotWidth = o.uiSnapshotHeight = 0;
            if (!hasValue) {
                o.uiSnapshotBad = true;
            } else {
                const std::wstring& v = args[++i];
                const size_t x = v.find_first_of(L"xX");
                auto num = [](const std::wstring& s) -> int {
                    if (s.empty() || s.size() > 5) return -1;
                    int n = 0;
                    for (wchar_t c : s) {
                        if (c < L'0' || c > L'9') return -1;
                        n = n * 10 + (c - L'0');
                    }
                    return n;
                };
                const int w = x == std::wstring::npos ? -1 : num(v.substr(0, x));
                const int h = x == std::wstring::npos ? -1 : num(v.substr(x + 1));
                if (w >= 640 && w <= 3840 && h >= 480 && h <= 2160) {
                    o.uiSnapshotWidth = w;
                    o.uiSnapshotHeight = h;
                } else {
                    o.uiSnapshotBad = true;
                }
            }
        } else if (arg == L"--ui-snapshot-text" && !o.uiSnapshotDir.empty()) {
            o.uiSnapshotText = -1;
            if (!hasValue) {
                o.uiSnapshotBad = true;
            } else {
                std::wstring v = args[++i];
                for (wchar_t& c : v) if (c >= L'A' && c <= L'Z') c += L'a' - L'A';
                if (v == L"small") o.uiSnapshotText = 0;
                else if (v == L"medium") o.uiSnapshotText = 1;
                else if (v == L"large") o.uiSnapshotText = 2;
                else if (v == L"largest") o.uiSnapshotText = 3;
                else o.uiSnapshotBad = true;
            }
        } else if (arg == L"--record") {
            o.uiSnapshotRecord = true;
        } else if ((arg == L"--connect" || arg == L"-c") && hasValue) {
            connectTo(args[++i], arg == L"--connect");
        } else if (arg.rfind(L"--connect=", 0) == 0) {
            connectTo(arg.substr(10), false);
        } else if (arg == L"--relay-server") {
            o.relayServer = true;
            if (hasValue) {
                try {
                    const int p = std::stoi(args[i + 1]);
                    if (p > 0 && p <= 65535) {
                        o.relayPort = static_cast<uint16_t>(p);
                        ++i;
                    }
                } catch (...) {}
            }
        }
    }
    return o;
}

std::string ShortcutManager::parseStartupConnectTarget(const std::wstring& cmdLine, bool* fromLink) {
    if (fromLink) *fromLink = false;
    if (cmdLine.empty()) {
        return "";
    }
    std::vector<std::wstring> args;
#if defined(_WIN32)
    int winArgc = 0;
    LPWSTR* argv = CommandLineToArgvW(cmdLine.c_str(), &winArgc);
    if (!argv || winArgc <= 0) {
        if (argv) {
            LocalFree(argv);
        }
        return "";
    }
    for (int i = 0; i < winArgc; ++i) args.emplace_back(argv[i]);
    LocalFree(argv);
#else
    // Split on spaces, keeping a double-quoted argument whole.
    {
        std::wstring cur;
        bool inQuotes = false, have = false;
        for (wchar_t c : cmdLine) {
            if (c == L'"') {
                inQuotes = !inQuotes;
                have = true;
            } else if (c == L' ' && !inQuotes) {
                if (have) args.push_back(cur);
                cur.clear();
                have = false;
            } else {
                cur += c;
                have = true;
            }
        }
        if (have) args.push_back(cur);
    }
#endif
    const int argc = static_cast<int>(args.size());

    std::string targetId;

    for (int i = 0; i < argc; ++i) {
        std::wstring arg = args[i];

        // Check for --connect <id> or -c <id>
        if (arg == L"--connect" || arg == L"-c") {
            if (i + 1 < argc) {
                std::wstring val = args[i + 1];
                std::string s(val.begin(), val.end());
                std::string clean = sanitizeDeskId(s);
                if (clean.size() == 9) {
                    targetId = clean;
                    break;
                }
            }
        } else if (arg.rfind(L"--connect=", 0) == 0) {
            std::wstring val = arg.substr(10);
            std::string s(val.begin(), val.end());
            std::string clean = sanitizeDeskId(s);
            if (clean.size() == 9) {
                targetId = clean;
                break;
            }
        } else if (i > 0 && isLinkArgument(arg)) {
            if (fromLink) *fromLink = true;
            targetId = deskIdFromLink(linkText(arg));
            break;
        }
    }

    return targetId;
}

} // namespace cppdesk
