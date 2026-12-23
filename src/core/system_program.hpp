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

// The full path of a program that comes with Windows, or empty when it has none of that name
inline std::wstring systemProgram(std::wstring name) {
    if (name.empty() || name.find_first_of(L"\\/:\"") != std::wstring::npos) return {};
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    for (const wchar_t* sub : {L"\\", L"\\WindowsPowerShell\\v1.0\\"}) {
        const std::wstring path = systemDirectory() + sub + name;
        const DWORD attrs = GetFileAttributesW(path.c_str());
        if (attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY)) return path;
    }
    return {};
}

// The same command line, starting the program that comes with Windows if it names one
inline std::wstring withSystemProgram(const std::wstring& commandLine) {
    const size_t end = std::min(commandLine.find_first_of(L" \t"), commandLine.size());
    const std::wstring path = systemProgram(commandLine.substr(0, end));
    return path.empty() ? commandLine : L"\"" + path + L"\"" + commandLine.substr(end);
}

} // namespace cppdesk
#endif
