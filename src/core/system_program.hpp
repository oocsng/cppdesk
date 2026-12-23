#pragma once

// Windows looks for a bare "cmd.exe" next to the running program first, and CppDesk.exe often runs from Downloads.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <algorithm>
#include <string>

namespace cppdesk {

inline std::wstring systemDirectory() {
    wchar_t dir[MAX_PATH] = {};
    const UINT len = GetSystemDirectoryW(dir, MAX_PATH);
    return len < MAX_PATH ? std::wstring(dir, len) : std::wstring();
}

// Not GetWindowsDirectoryW, which is a per-user folder on a terminal server
inline std::wstring windowsDirectory() {
    wchar_t dir[MAX_PATH] = {};
    const UINT len = GetSystemWindowsDirectoryW(dir, MAX_PATH);
    return len < MAX_PATH ? std::wstring(dir, len) : std::wstring();
}

// The full path of a program that comes with Windows, or empty when it has none of that name
inline std::wstring systemProgram(std::wstring name) {
    if (name.empty() || name.find_first_of(L"\\/:\"") != std::wstring::npos) return {};
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    const std::wstring sys = systemDirectory();
    for (const std::wstring& folder : {sys, sys + L"\\WindowsPowerShell\\v1.0", windowsDirectory()}) {
        const std::wstring path = folder + L"\\" + name;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return path;
    }
    return {};
}

// The same command line, starting the program that comes with Windows if it names one
inline std::wstring withSystemProgram(const std::wstring& commandLine) {
    const bool quoted = commandLine.starts_with(L'"');
    const size_t end = quoted ? commandLine.find(L'"', 1) : std::min(commandLine.find_first_of(L" \t"), commandLine.size());
    if (end == std::wstring::npos) return commandLine;   // a quote that never closes
    const std::wstring path = systemProgram(commandLine.substr(quoted, end - quoted));
    return path.empty() ? commandLine : L"\"" + path + L"\"" + commandLine.substr(end + quoted);
}

} // namespace cppdesk
#endif
