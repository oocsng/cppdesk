#pragma once

// Windows looks for a bare "cmd.exe" next to the running program first, and CppDesk.exe often runs from Downloads.

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <algorithm>
#include <filesystem>
#include <sstream>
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

inline bool isFile(const std::wstring& path) {
    const DWORD attrs = GetFileAttributesW(path.c_str());
    return attrs != INVALID_FILE_ATTRIBUTES && !(attrs & FILE_ATTRIBUTE_DIRECTORY);
}

// The full path of a program that comes with Windows, or empty when it has none of that name
inline std::wstring systemProgram(std::wstring name) {
    if (name.empty() || name.find_first_of(L"\\/:\"") != std::wstring::npos) return {};
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    const std::wstring sys = systemDirectory();
    for (const std::wstring& folder : {sys, sys + L"\\WindowsPowerShell\\v1.0", windowsDirectory()}) {
        const std::wstring path = folder + L"\\" + name;
        if (isFile(path)) return path;
    }
    return {};
}

// The first of that name in the folders PATH gives in full, leaving out the app's own
inline std::wstring programOnPath(std::wstring name) {
    if (name.find(L'.') == std::wstring::npos) name += L".exe";
    wchar_t self[MAX_PATH] = {};
    GetModuleFileNameW(nullptr, self, MAX_PATH);
    const std::filesystem::path app = std::filesystem::path(self).parent_path();
    const wchar_t* var = _wgetenv(L"PATH");
    std::wstringstream folders(var ? var : L"");
    for (std::wstring folder; std::getline(folders, folder, L';');) {
        std::erase(folder, L'"');
        std::error_code ec;
        if (!std::filesystem::path(folder).is_absolute() || std::filesystem::equivalent(folder, app, ec)) continue;
        const std::wstring path = (std::filesystem::path(folder) / name).wstring();
        if (isFile(path)) return path;
    }
    return {};
}

// The same command line with a bare program name turned into its full path, or empty when there is no such
// program: left to itself Windows looks in the app's folder and the current one before PATH
inline std::wstring withSystemProgram(const std::wstring& commandLine) {
    const size_t start = std::min(commandLine.find_first_not_of(L" \t"), commandLine.size());
    const bool quoted = start < commandLine.size() && commandLine[start] == L'"';
    const size_t end = quoted ? commandLine.find(L'"', start + 1)
                              : std::min(commandLine.find_first_of(L" \t", start), commandLine.size());
    if (end == std::wstring::npos) return {};   // a quote that never closes
    const std::wstring name = commandLine.substr(start + quoted, end - start - quoted);
    if (name.find_first_of(L"\\/:") != std::wstring::npos) return commandLine;   // a path stays as typed
    std::wstring path = systemProgram(name);
    if (path.empty() && !name.empty()) path = programOnPath(name);
    return path.empty() ? path : L"\"" + path + L"\"" + commandLine.substr(end + quoted);
}

} // namespace cppdesk
#endif
