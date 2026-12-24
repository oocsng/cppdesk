#include "file_sync_manager.hpp"
#include "../core/win_compat.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#ifdef DeleteFile
#undef DeleteFile
#endif
#endif

#include <cmath>
#include <cstdio>
#include <cwctype>
#include <chrono>
#include <algorithm>
#include <numeric>
#include <unordered_set>
#include <map>
#include <utility>
#if !defined(_WIN32)
#include <fcntl.h>
#include <limits.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cppdesk {

namespace {

constexpr uint64_t MAX_SYNC_FILE_BYTES = 2ULL * 1024 * 1024 * 1024;
constexpr uint32_t MAX_BLOCKS_PER_FILE =
    static_cast<uint32_t>(MAX_SYNC_FILE_BYTES / FileSyncManager::SYNC_BLOCK_SIZE);
constexpr size_t MAX_SYNC_ENTRIES = 100000;
constexpr size_t MAX_SCAN_BYTES = 8 * 1024 * 1024;   // one reply; the host's send queue holds 16 MB
constexpr size_t MAX_ITEM_PATH_BYTES = 4096;          // no desk can list a longer one: Windows stops at 260, Linux at 4096
constexpr size_t MAX_OUTSTANDING_ITEMS = 32;
constexpr size_t MAX_HASHED_AHEAD = 16;   // files asked about and not finished; with the rest, less than the 128 packets a host queues
constexpr uint64_t MAX_AHEAD_FILE_BYTES = 1024 * 1024;   // the host hashes a bigger one only when its turn comes
constexpr size_t MAX_HOST_FILE_REQUESTS = 256;
constexpr uint64_t PEER_TIMEOUT_MS = 120000;
constexpr const char* OLD_PEER_MESSAGE = "The other desk runs an older CppDesk that cannot sync folders safely. Update it and try again.";
constexpr size_t MAX_HOST_PACKET = 128 * 1024;       // a block, or a path of up to 64 KB, with its header
constexpr uint32_t COMPARE_BLOCKS_PER_PUMP = 128;    // 8 MB: the viewer's session loop has pictures to draw too
constexpr int DISK_ITEMS_PER_PUMP = 16;              // deletes or new folders: about 30 ms, for the same reason
constexpr uint64_t MAX_UNANSWERED_BYTES = 4 * 1024 * 1024;   // 64 blocks, half of what the host queues
constexpr uint64_t REPORT_BYTES = 512 * 1024;
constexpr const char* OUTSIDE_MESSAGE = "it is not inside the synced folder, or exists with different capital letters";
constexpr const char* CHANGED_MESSAGE = "it changed after the preview, or exists with different capital letters";

uint32_t generateSyncId() {
    static std::atomic<uint32_t> s_counter{1};
    uint32_t id = static_cast<uint32_t>(GetTickCount64()) ^ (s_counter.fetch_add(1) * 2654435761u);
    return (id == 0) ? 1u : id;
}

#if defined(_WIN32)
std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return std::wstring();
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, str.c_str(), -1, nullptr, 0);
    UINT cp = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    if (len <= 1) {
        cp = CP_ACP;
        flags = 0;
        len = MultiByteToWideChar(cp, flags, str.c_str(), -1, nullptr, 0);
        if (len <= 1) return std::wstring();
    }
    std::wstring w(len - 1, L'\0');
    MultiByteToWideChar(cp, flags, str.c_str(), -1, w.data(), len);
    return w;
}

std::string wideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) return std::string();
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return std::string();
    std::string u(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), -1, u.data(), len, nullptr, nullptr);
    return u;
}
#endif

std::filesystem::path toFsPath(const std::string& utf8) {
#if defined(_WIN32)
    return std::filesystem::path(utf8ToWide(utf8));
#else
    return std::filesystem::path(utf8);
#endif
}

std::string fromFsPath(const std::filesystem::path& p) {
#if defined(_WIN32)
    return wideToUtf8(p.wstring());
#else
    return p.string();
#endif
}

bool isReparseOrSymlink(const std::filesystem::path& p) {
    std::error_code ec;
    auto st = std::filesystem::symlink_status(p, ec);
    if (!ec && std::filesystem::is_symlink(st)) return true;
#if defined(_WIN32)
    DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return true;
    }
#endif
    return false;
}

bool isPathInside(const std::filesystem::path& childPath,
                  const std::filesystem::path& parentPath,
                  bool allowEqual = false) {
    if (parentPath.empty() || childPath.empty()) return false;
    std::error_code ec;
    std::filesystem::path parentCanon = std::filesystem::weakly_canonical(parentPath, ec);
    if (ec || parentCanon.empty()) return false;
    std::filesystem::path childCanon = std::filesystem::weakly_canonical(childPath, ec);
    if (ec || childCanon.empty()) return false;

    // Reject symlinks/reparse points along the relative path inside parentPath.
    std::filesystem::path relLex = childPath.lexically_normal().lexically_relative(parentPath.lexically_normal());
    if (!relLex.empty() && relLex != ".") {
        std::filesystem::path cur = parentCanon;
        for (const auto& part : relLex) {
            if (part == "..") return false;
            if (part == "." || part.empty()) continue;
            cur /= part;
            if (isReparseOrSymlink(cur)) return false;
        }
    }

#if defined(_WIN32)
    std::wstring childNorm = childCanon.generic_wstring();
    std::wstring parentNorm = parentCanon.generic_wstring();
    for (wchar_t& ch : childNorm) ch = static_cast<wchar_t>(std::towlower(ch));
    for (wchar_t& ch : parentNorm) ch = static_cast<wchar_t>(std::towlower(ch));
    while (parentNorm.size() > 1 && parentNorm.back() == L'/' &&
           !(parentNorm.size() == 3 && parentNorm[1] == L':')) {
        parentNorm.pop_back();
    }
    while (childNorm.size() > 1 && childNorm.back() == L'/' &&
           !(childNorm.size() == 3 && childNorm[1] == L':')) {
        childNorm.pop_back();
    }
    if (childNorm == parentNorm) return allowEqual;
    if (childNorm.size() <= parentNorm.size()) return false;
    if (childNorm.compare(0, parentNorm.size(), parentNorm) != 0) return false;
    return parentNorm.back() == L'/' || childNorm[parentNorm.size()] == L'/';
#else
    std::string childNorm = childCanon.generic_string();
    std::string parentNorm = parentCanon.generic_string();
    while (parentNorm.size() > 1 && parentNorm.back() == '/') parentNorm.pop_back();
    while (childNorm.size() > 1 && childNorm.back() == '/') childNorm.pop_back();
    if (childNorm == parentNorm) return allowEqual;
    if (childNorm.size() <= parentNorm.size()) return false;
    if (childNorm.compare(0, parentNorm.size(), parentNorm) != 0) return false;
    return parentNorm.back() == '/' || childNorm[parentNorm.size()] == '/';
#endif
}

// The path an item really has on disk: on Windows "foo." opens "foo" and "LONGNA~1" opens "Long name", and a disk
// that ignores case opens "photos" for "Photos". Empty when it cannot be told. A link is itself unless followed.
std::filesystem::path realPath(const std::filesystem::path& p, [[maybe_unused]] bool follow = false) {
#if defined(_WIN32)
    const HANDLE h = CreateFileW(p.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | (follow ? 0 : FILE_FLAG_OPEN_REPARSE_POINT), nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::wstring name(MAX_PATH, L'\0');
    DWORD n = GetFinalPathNameByHandleW(h, name.data(), static_cast<DWORD>(name.size()), FILE_NAME_NORMALIZED | VOLUME_NAME_NONE);
    if (n > name.size()) {
        name.resize(n);
        n = GetFinalPathNameByHandleW(h, name.data(), n, FILE_NAME_NORMALIZED | VOLUME_NAME_NONE);
    }
    CloseHandle(h);
    if (n >= name.size()) return {};
    name.resize(n);
    return name;
#elif defined(__APPLE__)
    const int fd = open(p.c_str(), O_EVTONLY | (follow ? 0 : O_SYMLINK));
    if (fd < 0) return {};
    char name[PATH_MAX] = {};
    const bool ok = fcntl(fd, F_GETPATH, name) == 0;
    close(fd);
    return ok ? std::filesystem::path(name) : std::filesystem::path();
#else
    return p;
#endif
}

// False when rel, or as much of it as exists, opens an item that its folder lists under another name
bool opensItself(const std::filesystem::path& base, std::string rel) {
    std::error_code ec;
    while (!std::filesystem::exists(std::filesystem::symlink_status(base / toFsPath(rel), ec))) {
        const size_t slash = rel.rfind('/');
        if (slash == std::string::npos) return true;
        rel.resize(slash);
    }
    const std::filesystem::path real = realPath(base, true);   // the synced folder may itself be a link
    return !real.empty() && realPath(base / toFsPath(rel)) == real / toFsPath(rel);
}

// Names that a disk which ignores case may take for one another give the same text
std::string foldCase(const std::string& s) {
#if defined(_WIN32)
    std::wstring w = utf8ToWide(s);
    CharUpperBuffW(w.data(), static_cast<DWORD>(w.size()));
    return wideToUtf8(w);
#else
    std::string out = s;   // shortcut: only A to Z here, other letters end as a refused item; fold them if that is reported
    for (char& c : out) if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
    return out;
#endif
}

// Creates the staging file. When it replaces a file, only its owner may read it until it has that file's permissions.
bool createPart(const std::filesystem::path& p, [[maybe_unused]] bool replaces) {
#if defined(_WIN32)
    return std::ofstream(p, std::ios::binary | std::ios::trunc).is_open();
#else
    const int fd = open(p.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, replaces ? 0600 : 0666);
    if (fd < 0) return false;
    close(fd);
    return true;
#endif
}

bool copyFile(const std::filesystem::path& from, const std::filesystem::path& to, const std::function<bool()>& keepGoing) {
    std::ifstream is(from, std::ios::binary);
    std::ofstream os(to, std::ios::binary | std::ios::trunc);
    std::vector<char> buffer(1024 * 1024);
    while (is && os) {
        if (keepGoing && !keepGoing()) return false;
        is.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
        os.write(buffer.data(), is.gcount());
    }
    os.close();
    return is.eof() && os.good();
}

uint64_t toUnixSeconds(std::filesystem::file_time_type t) {
    auto sec = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::file_clock::to_sys(t).time_since_epoch()).count();
    return (sec > 0) ? static_cast<uint64_t>(sec) : 0ULL;
}

// Size and time of a regular file; false for anything else, links included
bool statFile(const std::filesystem::path& p, uint64_t& size, uint64_t& mtimeSec) {
    std::error_code ec;
    if (isReparseOrSymlink(p) || !std::filesystem::is_regular_file(std::filesystem::symlink_status(p, ec))) return false;
    size = std::filesystem::file_size(p, ec);
    if (ec) return false;
    auto ftime = std::filesystem::last_write_time(p, ec);
    if (ec) return false;
    mtimeSec = toUnixSeconds(ftime);
    return true;
}

bool matchesExpect(const std::filesystem::path& p, const SyncExpect& e) {
    if (e.exists) {
        uint64_t size = 0, mtime = 0;
        return statFile(p, size, mtime) && size == e.size && mtime == e.mtimeSec;
    }
    std::error_code ec;
    return !std::filesystem::exists(std::filesystem::symlink_status(p, ec));
}

// Text from the peer that the UI will show: one short line
std::string peerText(std::string s) {
    if (s.size() > 200) {
        size_t cut = 200;
        while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
        s.resize(cut);
    }
    for (char& ch : s) {
        if (static_cast<unsigned char>(ch) < 0x20) ch = ' ';
    }
    return s;
}

std::string swapCase(std::string s) {
    for (char& c : s) if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) c ^= 0x20;
    return s;
}

// Whether a disk takes "a" for "A", for a folder with no name in it to test. True when that cannot be told.
bool folderIgnoresCase(const std::filesystem::path& root) {
#if defined(_WIN32)
    // Windows keeps this per folder. 23 is FileCaseSensitiveInfo, which not every header has; Windows before 1803 fails.
    const HANDLE h = CreateFileW(root.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return true;
    ULONG flags = 0;
    const bool known = GetFileInformationByHandleEx(h, static_cast<FILE_INFO_BY_HANDLE_CLASS>(23), &flags, sizeof(flags)) != 0;
    CloseHandle(h);
    return !known || (flags & 1) == 0;
#else
    // The folder's own name, or that of the nearest folder above it on the same disk that has a letter
    std::error_code ec;
    for (std::filesystem::path p = std::filesystem::canonical(root, ec); !ec && p.has_relative_path(); p = p.parent_path()) {
        struct stat self{}, above{};
        if (stat(p.c_str(), &self) != 0 || stat(p.parent_path().c_str(), &above) != 0 || self.st_dev != above.st_dev) return true;
        const std::string name = p.filename().string(), other = swapCase(name);
        if (other != name) return std::filesystem::equivalent(p, p.parent_path() / other, ec);
    }
    return true;
#endif
}

// Lists everything under root. False, with a reason, unless every folder and file could be read: a partial list
// would make the missing part look deleted.
bool scanTree(const std::filesystem::path& root, std::vector<SyncFileEntry>& out, uint32_t& skipped, bool& ignoresCase, std::string& why,
              const std::function<bool()>& keepGoing) {
    out.clear();
    skipped = 0;
    bool caseKnown = false;
    std::unordered_set<std::string> holders;
    std::error_code ec;
    if (!std::filesystem::is_directory(root, ec)) {
        why = "the folder does not exist";
        return false;
    }
    size_t bytes = 0;
    std::string last = ".";
    std::filesystem::recursive_directory_iterator it(root, ec), end;
    while (!ec && it != end) {
        if (keepGoing && !keepGoing()) {
            why = "stopped";
            return false;
        }
        const auto& entry = *it;
        const std::filesystem::path rel = entry.path().lexically_relative(root);
        std::string raw = fromFsPath(rel);
#if defined(_WIN32)
        std::replace(raw.begin(), raw.end(), '\\', '/');
#endif
        last = raw;
        std::error_code entryEc;
        const auto type = entry.symlink_status(entryEc).type();
        SyncFileEntry e;
        // statFile refuses links itself, and on Windows looking for one is the slowest step here
        const bool readable = type == std::filesystem::file_type::regular && statFile(entry.path(), e.sizeBytes, e.mtimeSec);
        const bool plain = readable || (!isReparseOrSymlink(entry.path()) &&
            (type == std::filesystem::file_type::directory || type == std::filesystem::file_type::regular));
        if (!plain) it.disable_recursion_pending();
        e.relativePath = FileSyncManager::normalizePath(raw);
        if (e.relativePath != raw || toFsPath(raw) != rel) {   // the other side could not name it, so leave it out and say so
            ++skipped;
            if (const size_t slash = raw.rfind('/'); slash != std::string::npos) holders.insert(raw.substr(0, slash));
            it.disable_recursion_pending();
            it.increment(ec);
            continue;
        }
        if (plain && !caseKnown) {
            const std::string name = fromFsPath(entry.path().filename()), other = swapCase(name);
            caseKnown = other != name;
            if (caseKnown) ignoresCase = std::filesystem::equivalent(entry.path(), entry.path().parent_path() / toFsPath(other), entryEc);
        }
        if (!plain) {
            e.isDirectory = 2;
        } else if (type == std::filesystem::file_type::directory) {
            e.isDirectory = 1;
        } else if (!readable) {
            why = "cannot read \"" + raw + "\"";
            return false;
        }
        bytes += raw.size() + 19;
        if (out.size() >= MAX_SYNC_ENTRIES || bytes > MAX_SCAN_BYTES) {
            why = "the folder holds too many items (the limit is about 100000)";
            return false;
        }
        out.push_back(std::move(e));
        it.increment(ec);
    }
    if (ec) {
        why = "cannot read \"" + last + "\"";
        return false;
    }
    if (!caseKnown) ignoresCase = folderIgnoresCase(root);
    for (auto& e : out) if (holders.count(e.relativePath)) e.isDirectory = 3;
    std::sort(out.begin(), out.end(), [](const SyncFileEntry& a, const SyncFileEntry& b) {
        return a.relativePath < b.relativePath;
    });
    return true;
}

} // namespace

FileSyncManager::FileSyncManager() = default;

FileSyncManager::~FileSyncManager() {
    reset();
}

std::string FileSyncManager::normalizePath(const std::string& p) {
    std::string s = p;
    for (char& c : s) {
        if (c == '\\') c = '/';
    }

    size_t start = 0;
    while (start < s.size()) {
        if (s[start] == ' ' || s[start] == '\t' || s[start] == '/') {
            start++;
            continue;
        }
        if (s[start] == '.' && (start + 1 < s.size()) && s[start + 1] == '/') {
            start += 2;
            continue;
        }
        break;
    }

    size_t end = s.size();
    while (end > start && (s[end - 1] == ' ' || s[end - 1] == '\t' || s[end - 1] == '/')) {
        end--;
    }

    std::string result = s.substr(start, end - start);
    if (result.empty() || result == "." || result == ".." ||
        result.find(':') != std::string::npos || result.find("..") != std::string::npos) {
        return "";
    }
    // Reject any "." or empty segments inside the normalized path
    size_t segStart = 0;
    while (segStart <= result.size()) {
        size_t slash = result.find('/', segStart);
        size_t segEnd = (slash == std::string::npos) ? result.size() : slash;
        std::string seg = result.substr(segStart, segEnd - segStart);
        // "." and "..", and names that open another item on Windows, which drops a dot or space at the end
        if (!seg.empty() && (seg.back() == '.' || seg.back() == ' ')) return "";
        if (slash == std::string::npos) break;
        segStart = slash + 1;
    }
    if (toFsPath(result).is_absolute()) {
        return "";
    }
    return result;
}

bool FileSyncManager::scanLocalDirectory(const std::string& rootPath, std::vector<SyncFileEntry>& outEntries) {
    uint32_t skipped = 0;
    bool ignoresCase = true;
    std::string why;
    return scanTree(toFsPath(rootPath), outEntries, skipped, ignoresCase, why, nullptr);
}

bool FileSyncManager::computeBlockHashes(
    const std::string& fullPath,
    uint64_t fileSize,
    std::vector<std::array<uint8_t, 32>>& outHashes,
    const std::function<bool()>& keepGoing)
{
    outHashes.clear();
    if (fileSize == 0) return true;
    if (fileSize > MAX_SYNC_FILE_BYTES) return false;
    // Before the open: Windows can take a second to close a big file, and a session that is ending waits for it
    if (keepGoing && !keepGoing()) return false;

    std::ifstream is(toFsPath(fullPath), std::ios::binary);
    if (!is.is_open()) return false;

    size_t totalBlocks = static_cast<size_t>((fileSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE);
    outHashes.reserve(totalBlocks);

    std::vector<uint8_t> buffer(SYNC_BLOCK_SIZE);
    uint64_t remaining = fileSize;

    while (remaining > 0 && is) {
        if (keepGoing && !keepGoing()) return false;
        size_t toRead = static_cast<size_t>(std::min<uint64_t>(SYNC_BLOCK_SIZE, remaining));
        is.read(reinterpret_cast<char*>(buffer.data()), toRead);
        std::streamsize bytesRead = is.gcount();
        if (bytesRead <= 0) break;
        outHashes.push_back(CryptoUtils::sha256(buffer.data(), static_cast<size_t>(bytesRead)));
        remaining -= static_cast<uint64_t>(bytesRead);
    }

    return (outHashes.size() == totalBlocks);
}

std::string FileSyncManager::formatSpeed(double bps) {
    if (bps <= 0.0) return "0 KB/s";
    char buf[64];
    if (bps >= 1024.0 * 1024.0 * 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.1f GB/s", bps / (1024.0 * 1024.0 * 1024.0));
    } else if (bps >= 1024.0 * 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.1f MB/s", bps / (1024.0 * 1024.0));
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f KB/s", bps / 1024.0);
    }
    return buf;
}

std::string FileSyncManager::formatEta(double etaSec) {
    if (etaSec < 0.0 || !std::isfinite(etaSec) || etaSec > 86400.0) return "ETA --";
    int s = static_cast<int>(etaSec);
    char buf[64];
    if (s < 60) {
        std::snprintf(buf, sizeof(buf), "ETA %ds", s);
    } else if (s < 3600) {
        std::snprintf(buf, sizeof(buf), "ETA %dm %02ds", s / 60, s % 60);
    } else {
        std::snprintf(buf, sizeof(buf), "ETA %dh %02dm", s / 3600, (s % 3600) / 60);
    }
    return buf;
}

void FileSyncManager::setLocalRoot(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (localRoot_ != path) dropPlanLocked();
    localRoot_ = path;
}

std::string FileSyncManager::localRoot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return localRoot_;
}

void FileSyncManager::setRemoteRoot(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (remoteRoot_ != path) dropPlanLocked();
    remoteRoot_ = path;
}

std::string FileSyncManager::remoteRoot() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return remoteRoot_;
}

void FileSyncManager::setSyncMode(SyncMode mode) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mode_ != mode) dropPlanLocked();
    mode_ = mode;
}

SyncMode FileSyncManager::syncMode() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mode_;
}

void FileSyncManager::setMirrorPurge(bool purge) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (mirrorPurge_ != purge) dropPlanLocked();
    mirrorPurge_ = purge;
}

bool FileSyncManager::mirrorPurge() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return mirrorPurge_;
}

SyncState FileSyncManager::syncState() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_;
}

void FileSyncManager::setSyncState(SyncState state) {
    std::lock_guard<std::mutex> lock(mutex_);
    state_ = state;
}

SyncMetrics FileSyncManager::metrics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return metrics_;
}

SyncTelemetry FileSyncManager::telemetry() const {
    std::lock_guard<std::mutex> lock(mutex_);
    SyncTelemetry t;
    t.state = state_;
    t.transferredBytes = transferredBytes_;
    t.totalBytes = totalBytes_;
    t.speedBps = smoothedBps_;
    if (smoothedBps_ > 1024.0 && transferredBytes_ < totalBytes_) {
        t.etaSeconds = static_cast<double>(totalBytes_ - transferredBytes_) / smoothedBps_;
    } else {
        t.etaSeconds = 0.0;
    }
    t.currentFileIndex = currentFileIndex_;
    t.totalFiles = totalFiles_;
    t.currentFileName = currentFileName_;
    t.errorMessage = errorMessage_;
    t.copiedCount = copiedCount_;
    t.deletedCount = deletedCount_;
    t.failedCount = failedCount_;
    t.skippedCount = skippedCount_;
    return t;
}

std::vector<SyncDiffItem> FileSyncManager::diffItems() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return diffItems_;
}

uint32_t FileSyncManager::beginPreview(const std::string& localRoot, const std::string& remoteRoot, SyncMode mode, bool purge) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == SyncState::Syncing) return 0;
    stopLocked(SyncState::Scanning, "");
    if (previewId_ == 0) previewId_ = 1;
    localRoot_ = localRoot;
    remoteRoot_ = remoteRoot;
    mode_ = mode;
    mirrorPurge_ = purge;
    localEntries_.clear();
    remoteEntries_.clear();
    copiedCount_ = deletedCount_ = failedCount_ = 0;
    transferredBytes_ = totalBytes_ = 0;
    currentFileIndex_ = totalFiles_ = 0;
    lastPeerTickMs_ = GetTickCount64();
    return previewId_;
}

uint32_t FileSyncManager::previewId() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return previewId_;
}

bool FileSyncManager::startLocalScan() {
    uint32_t id = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        state_ = SyncState::Scanning;
        id = previewId_;
    }
    return runLocalScan(id);
}

bool FileSyncManager::runLocalScan(uint32_t previewId) {
    std::string root;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (previewId_ != previewId || state_ != SyncState::Scanning) return false;
        root = localRoot_;
    }
    std::vector<SyncFileEntry> entries;
    uint32_t skipped = 0;
    bool ignoresCase = true;
    std::string why;
    const bool ok = scanTree(toFsPath(root), entries, skipped, ignoresCase, why, [this, previewId]() { return this->previewId() == previewId; });
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (previewId_ != previewId || state_ != SyncState::Scanning) return false;
        if (!ok) {
            stopLocked(SyncState::Failed, "Could not read the folder on this desk: " + why + ".");
            return false;
        }
        localEntries_ = std::move(entries);
        localSkipped_ = skipped;
        localIgnoresCase_ = ignoresCase;
        localScanOk_ = true;
    }
    generateDiffPlan();
    return true;
}

bool FileSyncManager::planMatches(const std::string& localRoot, const std::string& remoteRoot, SyncMode mode, bool purge) const {
    std::lock_guard<std::mutex> lock(mutex_);
    return state_ == SyncState::DiffReady && localRoot_ == localRoot && remoteRoot_ == remoteRoot &&
           mode_ == mode && mirrorPurge_ == purge;
}

void FileSyncManager::invalidatePlan() {
    std::lock_guard<std::mutex> lock(mutex_);
    dropPlanLocked();
}

void FileSyncManager::dropPlanLocked() {
    localScanOk_ = remoteScanOk_ = false;
    diffItems_.clear();
    metrics_ = SyncMetrics{};
    if (state_ == SyncState::DiffReady || state_ == SyncState::Scanning) {
        state_ = SyncState::Idle;
        ++previewId_;
    }
}

void FileSyncManager::failSync(const std::string& why) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ == SyncState::Scanning || state_ == SyncState::DiffReady || state_ == SyncState::Syncing) {
        stopLocked(SyncState::Failed, why);
    }
}

bool FileSyncManager::checkTimeout(uint64_t nowMs) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool waiting = (state_ == SyncState::Scanning && !remoteScanOk_) || (state_ == SyncState::Syncing && !awaiting_.empty());
    if (!waiting || nowMs <= lastPeerTickMs_ || nowMs - lastPeerTickMs_ < PEER_TIMEOUT_MS) return false;
    stopLocked(SyncState::Failed, "The other desk stopped answering.");
    return true;
}

void FileSyncManager::setLocalEntries(std::vector<SyncFileEntry> entries) {
    std::lock_guard<std::mutex> lock(mutex_);
    localEntries_ = std::move(entries);
    localScanOk_ = true;
}

std::vector<SyncFileEntry> FileSyncManager::localEntries() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return localEntries_;
}

void FileSyncManager::handleScanResp(const SyncScanRespPayload& resp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (resp.scanId != previewId_ || remoteScanOk_) return;   // a late reply, or a second one for the same preview
    lastPeerTickMs_ = GetTickCount64();
    if (resp.syncVersion == 0) {
        stopLocked(SyncState::Failed, OLD_PEER_MESSAGE);
        return;
    }
    if (resp.statusCode != 0) {
        stopLocked(SyncState::Failed, resp.message.empty() ? "The other desk could not read its shared sync folder." : peerText(resp.message));
        return;
    }
    remoteEntries_.clear();
    remoteEntries_.reserve(resp.entries.size());
    remoteSkipped_ = resp.skippedCount;
    remoteIgnoresCase_ = resp.ignoresCase != 0;
    for (const auto& entry : resp.entries) {
        if (entry.relativePath.empty() || entry.relativePath.size() > MAX_ITEM_PATH_BYTES ||
            normalizePath(entry.relativePath) != entry.relativePath) ++remoteSkipped_;
        else remoteEntries_.push_back(entry);
    }
    remoteScanOk_ = true;
}

void FileSyncManager::setRemoteEntries(std::vector<SyncFileEntry> entries) {
    std::lock_guard<std::mutex> lock(mutex_);
    remoteEntries_ = std::move(entries);
    remoteScanOk_ = true;
}

std::vector<SyncFileEntry> FileSyncManager::remoteEntries() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return remoteEntries_;
}

void FileSyncManager::generateDiffPlan() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!localScanOk_ || !remoteScanOk_) return;
    diffItems_.clear();
    metrics_ = SyncMetrics{};

    std::unordered_map<std::string, const SyncFileEntry*> localMap;
    std::unordered_map<std::string, const SyncFileEntry*> remoteMap;

    for (const auto& e : localEntries_) {
        localMap[e.relativePath] = &e;
    }
    for (const auto& e : remoteEntries_) {
        remoteMap[e.relativePath] = &e;
    }

    std::unordered_map<std::string, bool> allPaths;
    for (const auto& kv : localMap) allPaths[kv.first] = true;
    for (const auto& kv : remoteMap) allPaths[kv.first] = true;

    auto timeMatch = [](uint64_t t1, uint64_t t2) {
        return (t1 >= t2 ? (t1 - t2) : (t2 - t1)) <= 2ULL;
    };

    // A link or device on either side, or a file facing a folder: leave it and everything below it alone.
    std::unordered_set<std::string> blocked, holdsBlocked;
    auto keepParents = [&holdsBlocked, &allPaths](const std::string& path) {
        for (size_t s = path.rfind('/'); s != std::string::npos && s > 0; s = path.rfind('/', s - 1)) {
            // Every scan lists the folders above an item; storing others would let a made-up path use up the memory
            const std::string parent = path.substr(0, s);
            if (!allPaths.count(parent) || !holdsBlocked.insert(parent).second) break;
        }
    };
    for (const auto& kv : allPaths) {
        auto lit = localMap.find(kv.first);
        auto rit = remoteMap.find(kv.first);
        int l = (lit != localMap.end()) ? lit->second->isDirectory : -1;
        int r = (rit != remoteMap.end()) ? rit->second->isDirectory : -1;
        if (l == 3 || r == 3) {
            holdsBlocked.insert(kv.first);
            keepParents(kv.first);
            if (l == 3) l = 1;
            if (r == 3) r = 1;
        }
        if (l < 2 && r < 2 && (l == r || l < 0 || r < 0)) continue;
        blocked.insert(kv.first);
        keepParents(kv.first);
    }
    auto isBlocked = [&blocked](const std::string& path) {
        if (blocked.empty()) return false;
        for (size_t s = path.find('/'); s != std::string::npos; s = path.find('/', s + 1)) {
            if (blocked.count(path.substr(0, s))) return true;
        }
        return blocked.count(path) != 0;
    };
    metrics_.skippedCount = static_cast<uint32_t>(blocked.size()) + localSkipped_ + remoteSkipped_;

    // Where the disk to be written to takes "a" for "A", so does this: what lacks an exact counterpart is left alone
    if ((mode_ != SyncMode::PullMirror && remoteIgnoresCase_) || (mode_ != SyncMode::PushMirror && localIgnoresCase_)) {
        std::map<std::string, std::vector<const std::string*>> sameName;   // in order: a folder, then what goes with it
        for (const auto& kv : allPaths) sameName[foldCase(kv.first)].push_back(&kv.first);
        for (const auto& group : sameName) {
            if (group.second.size() < 2) continue;
            uint32_t here = 0, there = 0;
            for (const std::string* path : group.second) {
                const bool hasLocal = localMap.count(*path) != 0;
                if (isBlocked(*path) || hasLocal == (remoteMap.count(*path) != 0)) continue;
                blocked.insert(*path);
                keepParents(*path);
                ++(hasLocal ? here : there);
            }
            metrics_.skippedCount += std::max(here, there);
        }
    }

    for (const auto& kv : allPaths) {
        const std::string& path = kv.first;
        if (isBlocked(path)) continue;
        auto lit = localMap.find(path);
        auto rit = remoteMap.find(path);

        bool hasLocal = (lit != localMap.end());
        bool hasRemote = (rit != remoteMap.end());

        SyncDiffItem item;
        item.relativePath = path;
        item.localSize = hasLocal ? lit->second->sizeBytes : 0;
        item.remoteSize = hasRemote ? rit->second->sizeBytes : 0;
        item.localMtime = hasLocal ? lit->second->mtimeSec : 0;
        item.remoteMtime = hasRemote ? rit->second->mtimeSec : 0;
        item.isDirectory = hasLocal ? (lit->second->isDirectory != 0) : (rit->second->isDirectory != 0);

        if (mode_ == SyncMode::PushMirror) {
            if (hasLocal && !hasRemote) {
                item.status = SyncDiffStatus::NewLocal;
            } else if (hasLocal && hasRemote) {
                if (item.isDirectory) {
                    item.status = SyncDiffStatus::Match;
                } else if (item.localSize == item.remoteSize && timeMatch(item.localMtime, item.remoteMtime)) {
                    item.status = SyncDiffStatus::Match;
                } else {
                    item.status = SyncDiffStatus::ModifiedLocal;
                }
            } else if (!hasLocal && hasRemote) {
                if (mirrorPurge_) {
                    item.status = SyncDiffStatus::DeleteTarget;
                } else {
                    item.status = SyncDiffStatus::Match;
                }
            }
        } else if (mode_ == SyncMode::PullMirror) {
            if (!hasLocal && hasRemote) {
                item.status = SyncDiffStatus::NewRemote;
            } else if (hasLocal && hasRemote) {
                if (item.isDirectory) {
                    item.status = SyncDiffStatus::Match;
                } else if (item.localSize == item.remoteSize && timeMatch(item.localMtime, item.remoteMtime)) {
                    item.status = SyncDiffStatus::Match;
                } else {
                    item.status = SyncDiffStatus::ModifiedRemote;
                }
            } else if (hasLocal && !hasRemote) {
                if (mirrorPurge_) {
                    item.status = SyncDiffStatus::DeleteTarget;
                } else {
                    item.status = SyncDiffStatus::Match;
                }
            }
        } else { // TwoWay
            if (hasLocal && !hasRemote) {
                item.status = SyncDiffStatus::NewLocal;
            } else if (!hasLocal && hasRemote) {
                item.status = SyncDiffStatus::NewRemote;
            } else if (hasLocal && hasRemote) {
                if (item.isDirectory) {
                    item.status = SyncDiffStatus::Match;
                } else if (item.localSize == item.remoteSize && timeMatch(item.localMtime, item.remoteMtime)) {
                    item.status = SyncDiffStatus::Match;
                } else if (item.localMtime >= item.remoteMtime) {
                    item.status = SyncDiffStatus::ModifiedLocal;
                } else {
                    item.status = SyncDiffStatus::ModifiedRemote;
                }
            }
        }

        if (item.isDirectory && item.status == SyncDiffStatus::DeleteTarget && holdsBlocked.count(path)) {
            item.status = SyncDiffStatus::Match;
        }

        if (!item.isDirectory) {
            metrics_.totalFiles++;
            if (item.status == SyncDiffStatus::NewLocal) {
                metrics_.newCount++;
                metrics_.bytesToTransfer += item.localSize;
            } else if (item.status == SyncDiffStatus::NewRemote) {
                metrics_.newCount++;
                metrics_.bytesToTransfer += item.remoteSize;
            } else if (item.status == SyncDiffStatus::ModifiedLocal) {
                metrics_.modCount++;
                metrics_.bytesToTransfer += item.localSize;
            } else if (item.status == SyncDiffStatus::ModifiedRemote) {
                metrics_.modCount++;
                metrics_.bytesToTransfer += item.remoteSize;
            } else if (item.status == SyncDiffStatus::DeleteTarget) {
                metrics_.delCount++;
            } else {
                metrics_.matchCount++;
            }
        } else {
            if (item.status == SyncDiffStatus::NewLocal || item.status == SyncDiffStatus::NewRemote) {
                metrics_.newCount++;
            } else if (item.status == SyncDiffStatus::DeleteTarget) {
                metrics_.delCount++;
            } else {
                metrics_.matchCount++;
            }
        }

        item.sizeBytes = (item.localSize > 0) ? item.localSize : item.remoteSize;
        if (item.isDirectory) {
            if (item.status == SyncDiffStatus::DeleteTarget) {
                item.action = SyncActionType::DeleteDir;
            } else {
                item.action = SyncActionType::CreateDir;
            }
        } else {
            if (item.status == SyncDiffStatus::DeleteTarget) {
                item.action = SyncActionType::DeleteFile;
            } else if (item.status == SyncDiffStatus::NewRemote || item.status == SyncDiffStatus::ModifiedRemote) {
                item.action = SyncActionType::RequestFile;
            } else {
                item.action = SyncActionType::CreateDir;
            }
        }

        diffItems_.push_back(std::move(item));
    }

    std::sort(diffItems_.begin(), diffItems_.end(), [](const SyncDiffItem& a, const SyncDiffItem& b) {
        return a.relativePath < b.relativePath;
    });

    state_ = SyncState::DiffReady;
}

std::vector<SyncDiffItem> FileSyncManager::generateDiffPlan(
    const std::vector<SyncFileEntry>& localEntries,
    const std::vector<SyncFileEntry>& remoteEntries,
    SyncMode mode,
    bool purge)
{
    FileSyncManager mgr;
    mgr.setSyncMode(mode);
    mgr.setMirrorPurge(purge);
    mgr.setLocalEntries(localEntries);
    mgr.setRemoteEntries(remoteEntries);
    mgr.generateDiffPlan();
    return mgr.diffItems();
}

std::string FileSyncManager::resolveTargetRoot() const {
    return stagingRootOverride_.empty() ? localRoot_ : stagingRootOverride_;
}

// Full path of a synced item, or nothing when it would leave the root or pass through a link
std::optional<std::filesystem::path> FileSyncManager::resolveInsideLocked(const std::string& normPath) const {
    const std::string root = resolveTargetRoot();
    if (root.empty() || normPath.empty()) return std::nullopt;
    const std::filesystem::path rootP = toFsPath(root);
    std::error_code ec;
    if (!std::filesystem::is_directory(rootP / toFsPath(hostSubdir_), ec)) return std::nullopt;
    std::filesystem::path full = rootP / toFsPath(hostSubdir_) / toFsPath(normPath);
    if (!isPathInside(full, rootP, false) || !opensItself(rootP / toFsPath(hostSubdir_), normPath)) return std::nullopt;
    return full;
}

void FileSyncManager::setStagingRootOverride(const std::string& path) {
    std::lock_guard<std::mutex> lock(mutex_);
    stagingRootOverride_ = path;
}

std::string FileSyncManager::stagingRootOverride() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return stagingRootOverride_;
}

bool FileSyncManager::startSync() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (state_ != SyncState::DiffReady) {
        return false;
    }

    state_ = SyncState::Syncing;
    ++previewId_;
    localScanOk_ = remoteScanOk_ = false;   // the plan is used up: the next start needs a new preview
    activeSyncId_ = generateSyncId();
    transferredBytes_ = 0;
    totalBytes_ = metrics_.bytesToTransfer;
    currentFileIndex_ = 0;
    totalFiles_ = metrics_.newCount + metrics_.modCount + metrics_.delCount;
    copiedCount_ = deletedCount_ = failedCount_ = 0;
    skippedCount_ = metrics_.skippedCount;
    firstFailure_.clear();
    syncStartTickMs_ = GetTickCount64();
    lastTelemetryTickMs_ = syncStartTickMs_;
    lastPeerTickMs_ = syncStartTickMs_;
    smoothedBps_ = 0.0;
    lastSpeedBps_ = 0.0;
    errorMessage_.clear();

    pendingActions_.clear();
    outgoingFiles_.clear();
    awaiting_.clear();
    pendingFolders_.clear();
    pendingDeletes_.clear();
    deleting_ = false;
    unansweredBytes_ = 0;
    removePartFilesLocked();
    incomingFiles_.clear();

    const std::filesystem::path localRootP = toFsPath(localRoot_);
    for (const auto& item : diffItems_) {
        const bool toRemote = item.status == SyncDiffStatus::NewLocal || item.status == SyncDiffStatus::ModifiedLocal;
        const bool toLocal = item.status == SyncDiffStatus::NewRemote || item.status == SyncDiffStatus::ModifiedRemote;
        if (item.status == SyncDiffStatus::DeleteTarget) {
            if (mirrorPurge_ && mode_ != SyncMode::TwoWay) pendingDeletes_.push_back(item);
        } else if (!toRemote && !toLocal) {
            continue;
        } else if (item.isDirectory && toLocal) {
            pendingFolders_.push_back(item.relativePath);
        } else if (item.isDirectory) {
            PendingAction act;
            act.req.actionId = nextFileId_++;
            act.req.actionType = static_cast<uint8_t>(SyncActionType::CreateDir);
            act.req.targetPath = item.relativePath;
            pendingActions_.push_back(std::move(act));
        } else if ((toRemote ? item.localSize : item.remoteSize) > MAX_SYNC_FILE_BYTES) {
            itemFailedLocked(item.relativePath, "larger than 2 GB");
        } else if (toRemote) {
            OutgoingFileTask task;
            task.fileId = nextFileId_++;
            task.relativePath = item.relativePath;
            task.fullSourcePath = localRootP / toFsPath(item.relativePath);
            task.totalSize = item.localSize;
            task.mtimeSec = item.localMtime;
            task.totalBlocks = (item.localSize > 0) ? static_cast<uint32_t>((item.localSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE) : 1;
            task.target = { 1, static_cast<uint8_t>(item.status == SyncDiffStatus::ModifiedLocal), item.remoteSize, item.remoteMtime };
            task.verifySource = true;
            outgoingFiles_.push_back(std::move(task));
        } else {
            PendingAction act;
            act.req.actionId = nextFileId_++;
            act.req.actionType = static_cast<uint8_t>(SyncActionType::RequestFile);
            act.req.targetPath = item.relativePath;
            act.req.expect = { 1, 1, item.remoteSize, item.remoteMtime };
            act.localTarget = { 1, static_cast<uint8_t>(item.status == SyncDiffStatus::ModifiedRemote), item.localSize, item.localMtime };
            pendingActions_.push_back(std::move(act));
        }
    }

    if (totalFiles_ == 0) {
        stopLocked(SyncState::Completed, "");
    }
    return true;
}

void FileSyncManager::itemFailedLocked(const std::string& path, const std::string& why) {
    currentFileIndex_++;
    failedCount_++;
    if (firstFailure_.empty()) firstFailure_ = path + ": " + why;
}

void FileSyncManager::itemDoneLocked(uint32_t id, bool ok, const std::string& why) {
    auto it = awaiting_.find(id);
    if (it == awaiting_.end()) return;
    const SyncActionReqPayload req = std::move(it->second);
    awaiting_.erase(it);
    if (!ok) {
        auto in = incomingFiles_.find(id);
        if (in != incomingFiles_.end()) {
            std::error_code ec;
            in->second.part.reset();
            if (!in->second.partFullPath.empty()) std::filesystem::remove(in->second.partFullPath, ec);
            incomingFiles_.erase(in);
        }
        itemFailedLocked(req.targetPath, why);
        return;
    }
    currentFileIndex_++;
    switch (static_cast<SyncActionType>(req.actionType)) {
        case SyncActionType::RequestFile:
        case SyncActionType::FileDone:
            copiedCount_++;
            break;
        case SyncActionType::DeleteFile:
        case SyncActionType::DeleteDir:
            deletedCount_++;
            break;
        default:
            break;
    }
}

void FileSyncManager::deleteSomeLocked() {
    deleting_ = true;
    const bool onRemote = (mode_ == SyncMode::PushMirror);
    for (int n = 0; !pendingDeletes_.empty() && (onRemote || n < DISK_ITEMS_PER_PUMP); ++n) {
        const SyncDiffItem item = std::move(pendingDeletes_.back());   // the last first: contents before their folder
        pendingDeletes_.pop_back();
        SyncExpect expect{ 1, 1, onRemote ? item.remoteSize : item.localSize, onRemote ? item.remoteMtime : item.localMtime };
        if (onRemote) {
            PendingAction act;
            act.req.actionId = nextFileId_++;
            act.req.actionType = static_cast<uint8_t>(item.isDirectory ? SyncActionType::DeleteDir : SyncActionType::DeleteFile);
            act.req.targetPath = item.relativePath;
            act.req.expect = expect;
            pendingActions_.push_back(std::move(act));
            continue;
        }
        const std::string why = deleteInsideLocked(item.relativePath, item.isDirectory, expect);
        if (why.empty()) {
            currentFileIndex_++;
            deletedCount_++;
        } else {
            itemFailedLocked(item.relativePath, why);
        }
    }
}

std::string FileSyncManager::createDirInsideLocked(const std::string& normPath) {
    const auto full = resolveInsideLocked(normPath);
    if (!full) return OUTSIDE_MESSAGE;
    std::error_code ec;
    std::filesystem::create_directories(*full, ec);
    // Looked at again: Windows can report success for a name like NUL and make nothing
    if (ec || !std::filesystem::is_directory(*full, ec) || !resolveInsideLocked(normPath)) return "the folder could not be created";
    return "";
}

// Deletes one previewed item. A folder goes only when it is empty, so nothing the preview did not list is lost.
std::string FileSyncManager::deleteInsideLocked(const std::string& normPath, bool isDir, const SyncExpect& expect) {
    const auto full = resolveInsideLocked(normPath);
    if (!full) return OUTSIDE_MESSAGE;
    std::error_code ec;
#if defined(_WIN32)
    // While this handle is open nothing can take the item's place, so what is checked below is what goes
    struct Handle { HANDLE h; ~Handle() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); } } item{
        CreateFileW(full->c_str(), DELETE | FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                    FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, nullptr) };
    if (!resolveInsideLocked(normPath)) return CHANGED_MESSAGE;
#endif
    if (isDir ? !std::filesystem::is_directory(std::filesystem::symlink_status(*full, ec))
              : (!expect.known || !expect.exists || !matchesExpect(*full, expect))) {
        return CHANGED_MESSAGE;
    }
#if defined(_WIN32)
    FILE_DISPOSITION_INFO_EX now{ FILE_DISPOSITION_FLAG_DELETE | FILE_DISPOSITION_FLAG_POSIX_SEMANTICS };   // as DeleteFile does
    FILE_DISPOSITION_INFO onClose{ TRUE };                                                                  // disks without that
    const bool removed = item.h != INVALID_HANDLE_VALUE &&
        (SetFileInformationByHandle(item.h, FileDispositionInfoEx, &now, sizeof(now)) ||
         SetFileInformationByHandle(item.h, FileDispositionInfo, &onClose, sizeof(onClose)));
#else
    const bool removed = std::filesystem::remove(*full, ec) && !ec;
#endif
    if (!removed) {
        return isDir ? "the folder still has items in it, or is in use" : "it could not be deleted";
    }
    return "";
}

void FileSyncManager::removePartFilesLocked() {
    for (auto& kv : incomingFiles_) {
        if (!kv.second.partFullPath.empty()) {
            kv.second.part.reset();   // Windows does not delete an open file
            std::error_code ec;
            std::filesystem::remove(kv.second.partFullPath, ec);
        }
    }
}

void FileSyncManager::stopLocked(SyncState state, const std::string& why) {
    dropPlanLocked();
    state_ = state;
    errorMessage_ = why;
    ++previewId_;
    activeSyncId_ = 0;
    outgoingFiles_.clear();
    pendingActions_.clear();
    awaiting_.clear();
    pendingFolders_.clear();
    pendingDeletes_.clear();
    removePartFilesLocked();
    incomingFiles_.clear();
}

void FileSyncManager::cancelSync() {
    std::lock_guard<std::mutex> lock(mutex_);
    stopLocked(SyncState::Cancelled, "");
}

void FileSyncManager::reset() {
    std::lock_guard<std::mutex> lock(mutex_);
    stopLocked(SyncState::Idle, "");
    localEntries_.clear();
    remoteEntries_.clear();
    transferredBytes_ = 0;
    totalBytes_ = 0;
    currentFileIndex_ = 0;
    totalFiles_ = 0;
    copiedCount_ = deletedCount_ = failedCount_ = 0;
    currentFileName_.clear();
}

// Adds the blocks in the given range that differ from the target's; targetHashes holds the target's for that range
bool FileSyncManager::computeDirtyBlockIndices(
    const std::filesystem::path& fullSourcePath,
    uint64_t totalSize,
    uint32_t firstBlock,
    uint32_t blockCount,
    const std::vector<std::array<uint8_t, 32>>& targetHashes,
    std::vector<uint32_t>& outDirtyIndices)
{
    outDirtyIndices.clear();
    if (totalSize > MAX_SYNC_FILE_BYTES) return false;
    if (totalSize == 0 || targetHashes.empty()) {   // nothing to compare with: send it all, without hashing it first
        outDirtyIndices.resize(blockCount);
        std::iota(outDirtyIndices.begin(), outDirtyIndices.end(), firstBlock);
        return true;
    }

    std::ifstream is(fullSourcePath, std::ios::binary);
    is.seekg(static_cast<std::streamoff>(firstBlock) * static_cast<std::streamoff>(SYNC_BLOCK_SIZE), std::ios::beg);
    std::vector<uint8_t> buffer(SYNC_BLOCK_SIZE);
    for (uint32_t i = 0; i < blockCount; ++i) {
        const uint64_t offset = static_cast<uint64_t>(firstBlock + i) * SYNC_BLOCK_SIZE;
        const size_t toRead = static_cast<size_t>(std::min<uint64_t>(SYNC_BLOCK_SIZE, totalSize - offset));
        is.read(reinterpret_cast<char*>(buffer.data()), static_cast<std::streamsize>(toRead));
        if (is.gcount() != static_cast<std::streamsize>(toRead)) return false;
        if (i >= targetHashes.size() || CryptoUtils::sha256(buffer.data(), toRead) != targetHashes[i]) {
            outDirtyIndices.push_back(firstBlock + i);
        }
    }
    return true;
}

bool FileSyncManager::pumpOutgoingSync(const SendPacketFn& sendPacket, int maxBlocks) {
    auto sendFailed = [this]() {
        std::lock_guard<std::mutex> lock(mutex_);
        stopLocked(SyncState::Failed, "The connection ended.");
        return false;
    };
    // Gives up on one file: the viewer counts it, a host tells the viewer
    auto skipFile = [&](uint32_t fileId, const std::string& why) {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!outgoingFiles_.empty() && outgoingFiles_.front().fileId == fileId) outgoingFiles_.pop_front();
            if (awaiting_.count(fileId)) {
                itemDoneLocked(fileId, false, why);
                return true;
            }
        }
        SyncActionRespPayload done;
        done.actionId = fileId;
        done.actionType = static_cast<uint8_t>(SyncActionType::FileDone);
        done.statusCode = 1;
        done.message = why;
        std::vector<uint8_t> payload;
        serializeSyncActionResp(done, payload);
        return sendPacket(PacketType::SYNC_ACTION_RESP, payload);
    };

    // 1. Send pending action requests, a few at a time, without holding mutex_ across sendPacket
    std::vector<SyncActionReqPayload> actionsToSend;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ != SyncState::Syncing) return false;
        while (!pendingActions_.empty() && awaiting_.size() < MAX_OUTSTANDING_ITEMS) {
            PendingAction act = std::move(pendingActions_.front());
            pendingActions_.pop_front();
            act.req.syncId = activeSyncId_;
            const uint32_t id = act.req.actionId;
            if (static_cast<SyncActionType>(act.req.actionType) == SyncActionType::RequestFile) {
                registerIncomingFileLocked(id, act.req.targetPath, act.req.expect.size, act.req.expect.mtimeSec, activeSyncId_);
                auto in = incomingFiles_.find(id);
                if (in != incomingFiles_.end()) in->second.target = act.localTarget;
            }
            awaiting_[id] = act.req;
            actionsToSend.push_back(std::move(act.req));
            lastPeerTickMs_ = GetTickCount64();
        }
    }
    for (const auto& act : actionsToSend) {
        std::vector<uint8_t> payload;
        serializeSyncActionReq(act, payload);
        if (!sendPacket(PacketType::SYNC_ACTION_REQ, payload)) return sendFailed();
    }

    // Asks for the hashes of the first files at once, or many small ones would each wait for a round trip
    auto askForHashes = [&]() {
        std::vector<SyncHashReqPayload> toSend;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != SyncState::Syncing) return true;
            size_t unfinished = static_cast<size_t>(std::count_if(awaiting_.begin(), awaiting_.end(), [](const auto& kv) {
                return kv.second.actionType == static_cast<uint8_t>(SyncActionType::FileDone);
            }));
            for (auto& task : outgoingFiles_) {
                if (unfinished >= MAX_HASHED_AHEAD) break;
                if (task.hashesRequested) continue;
                if (&task != &outgoingFiles_.front() && task.target.exists && task.target.size > MAX_AHEAD_FILE_BYTES) break;
                SyncHashReqPayload hashReq;
                hashReq.syncId = activeSyncId_;
                hashReq.fileId = task.fileId;
                hashReq.relativePath = task.relativePath;
                hashReq.mtimeSec = task.mtimeSec;
                hashReq.target = task.target;
                task.hashesRequested = true;
                task.sentBefore = sentBlockBytes_;
                SyncActionReqPayload& item = awaiting_[task.fileId];
                item.actionId = task.fileId;
                item.actionType = static_cast<uint8_t>(SyncActionType::FileDone);
                item.targetPath = task.relativePath;
                lastPeerTickMs_ = GetTickCount64();
                toSend.push_back(std::move(hashReq));
                ++unfinished;
            }
        }
        for (const auto& hashReq : toSend) {
            std::vector<uint8_t> payload;
            serializeSyncHashReq(hashReq, payload);
            if (!sendPacket(PacketType::SYNC_HASH_REQ, payload)) return false;
        }
        return true;
    };

    // 2. Lazily stream outgoing file blocks without holding mutex_ across disk I/O or sendPacket
    if (maxBlocks > 0 && !askForHashes()) return sendFailed();
    int blocksSent = 0;
    std::ifstream source;        // kept open for this turn only, so nobody is kept from changing the file
    uint32_t sourceFileId = 0;
    while (blocksSent < maxBlocks) {
        enum class Step { Done, AskForHashes, ScanDirty, SendBlock };
        Step step = Step::Done;
        std::filesystem::path sourcePath;
        uint64_t totalSize = 0;
        uint32_t compareFirst = 0;
        uint32_t compareCount = 0;
        uint32_t fileId = 0;
        uint32_t syncId = 0;
        uint32_t blockIdx = 0;
        uint32_t dirtyTotal = 0;
        uint64_t sourceMtime = 0;
        bool verifySource = false;
        std::vector<std::array<uint8_t, 32>> targetHashes;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != SyncState::Syncing || outgoingFiles_.empty()) {
                break;
            }
            auto& fileTask = outgoingFiles_.front();

            if (!fileTask.hashesRequested) {
                step = Step::AskForHashes;
            } else if (!fileTask.hashesReceived) {
                // Waiting for peer SYNC_HASH_RESP; exit without spinning.
                break;
            } else if (!fileTask.scanDone) {
                fileId = fileTask.fileId;
                sourcePath = fileTask.fullSourcePath;
                totalSize = fileTask.totalSize;
                compareFirst = fileTask.scanCursor;
                compareCount = fileTask.totalBlocks - compareFirst;
                if (compareFirst < fileTask.targetHashes.size()) {   // past its end every block is new
                    compareCount = std::min(compareCount, COMPARE_BLOCKS_PER_PUMP);
                    const auto from = fileTask.targetHashes.begin() + compareFirst;
                    targetHashes.assign(from, from + std::min<size_t>(compareCount, fileTask.targetHashes.size() - compareFirst));
                }
                step = Step::ScanDirty;
            } else if (fileTask.dirtyCursor < fileTask.dirtyIndices.size()) {
                if (awaiting_.count(fileTask.fileId) && unansweredBytes_ >= MAX_UNANSWERED_BYTES) break;
                syncId = activeSyncId_;
                fileId = fileTask.fileId;
                sourcePath = fileTask.fullSourcePath;
                totalSize = fileTask.totalSize;
                blockIdx = fileTask.dirtyIndices[fileTask.dirtyCursor++];
                dirtyTotal = static_cast<uint32_t>(fileTask.dirtyIndices.size());
                sourceMtime = fileTask.mtimeSec;
                if (fileTask.dirtyCursor >= fileTask.dirtyIndices.size()) {
                    verifySource = fileTask.verifySource;   // with the last block, before the receiver can finish the file
                    outgoingFiles_.pop_front();
                }
                step = Step::SendBlock;
            } else {
                outgoingFiles_.pop_front();
                continue;
            }
        }

        if (step == Step::AskForHashes) {
            if (!askForHashes()) return sendFailed();
            break;
        }

        if (step == Step::ScanDirty) {
            std::vector<uint32_t> dirty;
            bool ok = computeDirtyBlockIndices(sourcePath, totalSize, compareFirst, compareCount, targetHashes, dirty);
            if (!ok) {
                if (!skipFile(fileId, "it could not be read")) return sendFailed();
                continue;
            }
            std::lock_guard<std::mutex> lock(mutex_);
            if (state_ != SyncState::Syncing || outgoingFiles_.empty() || outgoingFiles_.front().fileId != fileId) {
                break;
            }
            auto& fileTask = outgoingFiles_.front();
            fileTask.dirtyIndices.insert(fileTask.dirtyIndices.end(), dirty.begin(), dirty.end());
            fileTask.scanCursor += compareCount;
            currentFileName_ = fileTask.relativePath;
            lastPeerTickMs_ = GetTickCount64();   // comparing a big file is not the peer's silence
            if (fileTask.scanCursor < fileTask.totalBlocks) break;   // the rest on later turns
            // Same bytes: one block still carries the new time, or cuts a longer target to size
            if (fileTask.dirtyIndices.empty() && (fileTask.verifySource || fileTask.targetHashes.size() > fileTask.totalBlocks ||
                (fileTask.targetFileSize > 0 && fileTask.targetFileSize != fileTask.totalSize))) {
                fileTask.dirtyIndices.push_back(fileTask.totalBlocks - 1);
            }
            fileTask.dirtyCursor = 0;
            fileTask.scanDone = true;
            if (fileTask.dirtyIndices.empty()) {
                outgoingFiles_.pop_front();
            }
            continue;
        }

        if (step == Step::SendBlock) {
            SyncDeltaBlockPayload blockPayload;
            blockPayload.syncId = syncId;
            blockPayload.fileId = fileId;
            blockPayload.blockIndex = blockIdx;
            blockPayload.blockOffset = static_cast<uint64_t>(blockIdx) * SYNC_BLOCK_SIZE;
            blockPayload.totalFileSize = totalSize;
            blockPayload.totalBlocks = dirtyTotal;

            if (totalSize == 0) {
                blockPayload.blockHash = CryptoUtils::sha256("", 0);
            } else {
                if (!source.is_open() || sourceFileId != fileId) {
                    source = std::ifstream(sourcePath, std::ios::binary);
                    sourceFileId = fileId;
                }
                source.seekg(static_cast<std::streamoff>(blockPayload.blockOffset), std::ios::beg);
                size_t toRead = static_cast<size_t>(std::min<uint64_t>(SYNC_BLOCK_SIZE, totalSize - blockPayload.blockOffset));
                blockPayload.blockData.resize(toRead);
                source.read(reinterpret_cast<char*>(blockPayload.blockData.data()), toRead);
                if (source.gcount() != static_cast<std::streamsize>(toRead)) {
                    if (!skipFile(fileId, "it could not be read")) return sendFailed();
                    continue;
                }
                blockPayload.blockHash = CryptoUtils::sha256(blockPayload.blockData.data(), blockPayload.blockData.size());
            }

            if (verifySource && !matchesExpect(sourcePath, { 1, 1, totalSize, sourceMtime })) {
                if (!skipFile(fileId, "it changed after the preview")) return sendFailed();
                continue;
            }

            const size_t blockBytes = blockPayload.blockData.size();
            std::vector<uint8_t> payload;
            serializeSyncDeltaBlock(blockPayload, payload);
            {
                std::lock_guard<std::mutex> lock(mutex_);
                unansweredBytes_ += blockBytes;
                sentBlockBytes_ += blockBytes;
            }
            if (!sendPacket(PacketType::SYNC_DELTA_BLOCK, payload)) return sendFailed();

            {
                std::lock_guard<std::mutex> lock(mutex_);
                transferredBytes_ += blockBytes;
                lastPeerTickMs_ = GetTickCount64();
            }
            blocksSent++;
        }
    }

    // 3. Speed, then what follows once every copy has been answered: deletes, then the result
    bool tellHostToCleanUp = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (state_ == SyncState::Syncing) {
            for (int n = 0; !pendingFolders_.empty() && n < DISK_ITEMS_PER_PUMP; ++n) {
                const std::string why = createDirInsideLocked(pendingFolders_.front());
                if (why.empty()) currentFileIndex_++;
                else itemFailedLocked(pendingFolders_.front(), why);
                pendingFolders_.pop_front();
            }
            uint64_t now = GetTickCount64();
            bool allDone = pendingFolders_.empty() && outgoingFiles_.empty() && pendingActions_.empty() && incomingFiles_.empty() && awaiting_.empty();
            if (now - lastTelemetryTickMs_ >= 250 || allDone) {
                lastTelemetryTickMs_ = now;
                double elapsed = (now - syncStartTickMs_) / 1000.0;
                if (elapsed > 0.05) {
                    lastSpeedBps_ = static_cast<double>(transferredBytes_) / elapsed;
                    smoothedBps_ = (smoothedBps_ <= 0.0) ? lastSpeedBps_ : (smoothedBps_ * 0.7 + lastSpeedBps_ * 0.3);
                }
            }
            if (allDone && !pendingDeletes_.empty() && (failedCount_ == 0 || deleting_)) {
                deleteSomeLocked();
            } else if (allDone && failedCount_ == 0) {
                stopLocked(SyncState::Completed, "");
            } else if (allDone) {
                stopLocked(SyncState::Failed, std::to_string(failedCount_) + (failedCount_ == 1 ? " item failed. " : " items failed. First: ") +
                           firstFailure_ + "." + (pendingDeletes_.empty() ? "" : " Nothing was deleted."));
                tellHostToCleanUp = true;
            }
        }
    }
    if (tellHostToCleanUp) {
        SyncActionReqPayload abort;
        abort.actionType = static_cast<uint8_t>(SyncActionType::AbortSync);
        std::vector<uint8_t> payload;
        serializeSyncActionReq(abort, payload);
        sendPacket(PacketType::SYNC_ACTION_REQ, payload);
    }

    return (blocksSent > 0);
}

bool FileSyncManager::handleHashResp(const SyncHashRespPayload& resp) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (activeSyncId_ != 0 && resp.syncId != 0 && resp.syncId != activeSyncId_) {
        return false;
    }
    for (auto& task : outgoingFiles_) {
        if (task.fileId == resp.fileId && task.hashesRequested && !task.hashesReceived) {
            task.targetHashes = resp.blockHashes;
            task.targetFileSize = resp.targetFileSize;
            task.hashesReceived = true;
            // The host works in order, so what was sent before this was asked is behind it
            unansweredBytes_ = std::min(unansweredBytes_, sentBlockBytes_ - task.sentBefore);
            lastPeerTickMs_ = GetTickCount64();
            return true;
        }
    }
    return false;
}

void FileSyncManager::registerIncomingFileLocked(
    uint32_t fileId,
    const std::string& relativePath,
    uint64_t totalSize,
    uint64_t mtimeSec,
    uint32_t syncId)
{
    std::string norm = normalizePath(relativePath);
    if (norm.empty()) return;

    constexpr size_t MAX_INCOMING_FILES = 64;
    if (incomingFiles_.find(fileId) == incomingFiles_.end() && incomingFiles_.size() >= MAX_INCOMING_FILES) {
        auto oldestIt = incomingFiles_.begin();
        for (auto it = incomingFiles_.begin(); it != incomingFiles_.end(); ++it) {
            if (it->second.createdOrder < oldestIt->second.createdOrder) {
                oldestIt = it;
            }
        }
        if (!oldestIt->second.partFullPath.empty()) {
            oldestIt->second.part.reset();
            std::error_code ec;
            std::filesystem::remove(oldestIt->second.partFullPath, ec);
        }
        incomingFiles_.erase(oldestIt);
    }
    auto& in = incomingFiles_[fileId];
    in.syncId = syncId;
    in.fileId = fileId;
    in.createdOrder = nextIncomingOrder_++;
    in.relativePath = norm;
    in.totalSize = totalSize;
    in.mtimeSec = mtimeSec;
    uint32_t tb = (totalSize > 0) ? static_cast<uint32_t>((totalSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE) : 1;
    if (tb > MAX_BLOCKS_PER_FILE) tb = MAX_BLOCKS_PER_FILE;
    in.totalBlocks = tb;
    in.receivedBlocks = 0;
    in.blockReceived.assign(in.totalBlocks, false);
    in.initialized = false;
}

void FileSyncManager::registerIncomingFile(
    uint32_t fileId,
    const std::string& relativePath,
    uint64_t totalSize,
    uint64_t mtimeSec)
{
    std::lock_guard<std::mutex> lock(mutex_);
    registerIncomingFileLocked(fileId, relativePath, totalSize, mtimeSec, activeSyncId_);
}

void FileSyncManager::queueOutgoingFile(
    const std::string& relativePath,
    const std::string& sourceRoot,
    uint64_t totalSize,
    uint64_t mtimeSec,
    const std::vector<std::array<uint8_t, 32>>& targetHashes,
    uint32_t fileId)
{
    std::lock_guard<std::mutex> lock(mutex_);
    std::string norm = normalizePath(relativePath);
    if (norm.empty()) return;
    if (activeSyncId_ == 0) {
        activeSyncId_ = generateSyncId();
    }
    OutgoingFileTask t;
    t.fileId = (fileId != 0) ? fileId : nextFileId_++;
    t.relativePath = norm;
    t.fullSourcePath = toFsPath(sourceRoot) / toFsPath(norm);
    t.totalSize = totalSize;
    t.mtimeSec = mtimeSec;
    t.totalBlocks = (totalSize > 0) ? static_cast<uint32_t>((totalSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE) : 1;
    t.targetHashes = targetHashes;
    t.hashesRequested = true;
    t.hashesReceived = true;
    t.scanDone = false;
    outgoingFiles_.push_back(std::move(t));
}

bool FileSyncManager::handleDeltaBlock(const SyncDeltaBlockPayload& block, SyncActionRespPayload* done, const std::function<void()>& stillCopying) {
    std::unique_lock<std::mutex> lock(mutex_);
    bool finished = false;
    std::string why;
    const bool ok = applyDeltaBlockLocked(block, finished, why, lock, stillCopying);
    lastPeerTickMs_ = GetTickCount64();
    if (ok && awaiting_.count(block.fileId)) transferredBytes_ += block.blockData.size();
    if (!finished && why.empty()) return ok;

    auto in = incomingFiles_.find(block.fileId);
    if (in != incomingFiles_.end()) {
        std::error_code ec;
        in->second.part.reset();
        if (!ok && !in->second.partFullPath.empty()) std::filesystem::remove(in->second.partFullPath, ec);
        incomingFiles_.erase(in);
    }
    if (!ok) errorMessage_ = why;
    itemDoneLocked(block.fileId, ok, why);
    if (done) {
        done->actionId = block.fileId;
        done->actionType = static_cast<uint8_t>(SyncActionType::FileDone);
        done->statusCode = ok ? 0 : 1;
        done->message = why;
    }
    return ok;
}

// why stays empty when the block is merely not ours or malformed; a reason means its file cannot be finished
bool FileSyncManager::applyDeltaBlockLocked(const SyncDeltaBlockPayload& block, bool& finished, std::string& why, std::unique_lock<std::mutex>& lock,
                                            const std::function<void()>& stillCopying) {
    if (state_ != SyncState::Syncing) return false;
    if (block.syncId == 0) return false;
    if (activeSyncId_ == 0) {
        activeSyncId_ = block.syncId;
    } else if (block.syncId != activeSyncId_) {
        return false;
    }

    if (block.totalFileSize > MAX_SYNC_FILE_BYTES) return false;
    if (block.blockData.size() > SYNC_BLOCK_SIZE) return false;
    if (block.blockIndex >= MAX_BLOCKS_PER_FILE) return false;
    if (block.totalBlocks == 0 || block.totalBlocks > MAX_BLOCKS_PER_FILE) return false;
    if (block.blockOffset != static_cast<uint64_t>(block.blockIndex) * SYNC_BLOCK_SIZE) return false;

    if (block.totalFileSize == 0) {
        if (block.blockIndex != 0 || !block.blockData.empty() || block.totalBlocks != 1) {
            return false;
        }
    } else {
        uint32_t maxFileBlocks = static_cast<uint32_t>((block.totalFileSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE);
        if (block.blockIndex >= maxFileBlocks || block.totalBlocks > maxFileBlocks) {
            return false;
        }
        if (block.blockOffset >= block.totalFileSize ||
            block.blockData.size() > block.totalFileSize - block.blockOffset) {
            return false;
        }
    }

    // Only files this side registered are written (never guess a target path)
    auto it = incomingFiles_.find(block.fileId);
    if (it == incomingFiles_.end()) return false;

    // 1. Verify CNG SHA-256 integrity of the payload
    auto calculated = CryptoUtils::sha256(block.blockData.data(), block.blockData.size());
    if (calculated != block.blockHash) {
        why = "a block arrived damaged";
        return false;
    }

    auto& in = it->second;

    if (in.initialized) {
        if (block.totalFileSize != in.totalSize || block.totalBlocks != in.totalBlocks) {
            why = "it changed while it was being sent";
            return false;
        }
    } else {
        in.syncId = block.syncId;
        in.fileId = block.fileId;
        in.totalSize = block.totalFileSize;
        in.totalBlocks = block.totalBlocks;
        in.receivedBlocks = 0;
        in.blockReceived.clear();

        const uint32_t fileBlocks = (in.totalSize > 0) ? static_cast<uint32_t>((in.totalSize + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE) : 1;
        // A viewer sends no hashes with its request, so the file comes whole. Copying the old one would hold up its session loop.
        if (in.totalBlocks < fileBlocks && awaiting_.count(block.fileId)) {
            why = "the other desk sent only a part of it";
            return false;
        }
        const auto target = resolveInsideLocked(in.relativePath);
        if (!target) {
            why = OUTSIDE_MESSAGE;
            return false;
        }
        const std::filesystem::path targetP = *target;
        // The staging name must be free: a file of the user's may be called that
        std::filesystem::path partP = targetP;
        partP += ".part";
        for (int i = 1; i < 1000 && !matchesExpect(partP, {}); ++i) {
            partP = targetP;
            partP += ".part" + std::to_string(i);
        }
        if (!matchesExpect(partP, {})) {
            why = "no name is free for its temporary file";
            return false;
        }

        std::error_code ec;
        std::filesystem::create_directories(targetP.parent_path(), ec);
        if (ec) {
            why = "its folder could not be created";
            return false;
        }
        // Re-verify containment after directory creation in case of symlink swap
        if (!resolveInsideLocked(in.relativePath)) {
            why = OUTSIDE_MESSAGE;
            return false;
        }

        const bool replaces = std::filesystem::is_regular_file(targetP, ec);
        if (!createPart(partP, replaces)) {
            why = "its temporary file could not be written";
            return false;
        }
        in.targetFullPath = targetP;
        in.partFullPath = partP;

        // The old file is only needed as a base when some of its blocks stay
        if (in.totalBlocks < fileBlocks && replaces) {
            // Up to 2 GB: not under the lock, which the picture loop takes too
            lock.unlock();
            const bool copied = copyFile(targetP, partP, [&]() {
                if (stillCopying) stillCopying();
                return !keepGoing_ || keepGoing_();
            });
            lock.lock();
            it = incomingFiles_.find(block.fileId);
            if (it == incomingFiles_.end() || it->second.partFullPath != partP) {   // the sync was stopped meanwhile
                std::filesystem::remove(partP, ec);
                return false;
            }
            if (!copied) {
                why = "its temporary file could not be written";
                return false;
            }
        }

#if defined(_WIN32)
        in.part.reset(_wfopen(partP.c_str(), L"r+b"));
#else
        in.part.reset(fopen(partP.c_str(), "r+be"));
#endif
        in.initialized = true;
    }

    // 2. Seek and write delta block payload into staging .part file
    {
        FILE* fp = in.part.get();   // stays open for the whole file: opening it for every block took longer than writing
        if (!fp) {
            why = "its temporary file could not be written";
            return false;
        }

#if defined(_WIN32)
        if (_fseeki64(fp, static_cast<long long>(block.blockOffset), SEEK_SET) != 0) {
#else
        if (fseeko(fp, static_cast<off_t>(block.blockOffset), SEEK_SET) != 0) {
#endif
            why = "its temporary file could not be written";
            return false;
        }

        if (!block.blockData.empty()) {
            size_t written = fwrite(block.blockData.data(), 1, block.blockData.size(), fp);
            if (written != block.blockData.size()) {
                why = "its temporary file could not be written";
                return false;
            }
        }
        if (fflush(fp) != 0) {
            why = "its temporary file could not be written";
            return false;
        }
    }

    if (block.blockIndex >= in.blockReceived.size()) {
        in.blockReceived.resize(static_cast<size_t>(block.blockIndex) + 1u, false);
    }
    if (!in.blockReceived[block.blockIndex]) {
        in.blockReceived[block.blockIndex] = true;
        in.receivedBlocks++;
    }

    // 3. Finalize only once all expected dirty blocks have arrived
    if (in.receivedBlocks >= in.totalBlocks) {
        std::error_code ec;
        const bool closed = fclose(in.part.release()) == 0;
        std::filesystem::resize_file(in.partFullPath, in.totalSize, ec);
        if (ec || !closed) {
            why = "its temporary file could not be written";
            return false;
        }
        if (!resolveInsideLocked(in.relativePath) || (in.target.known && !matchesExpect(in.targetFullPath, in.target))) {
            why = CHANGED_MESSAGE;
            return false;
        }
#if !defined(_WIN32)
        const auto oldStatus = std::filesystem::status(in.targetFullPath, ec);
        if (std::filesystem::is_regular_file(oldStatus)) std::filesystem::permissions(in.partFullPath, oldStatus.permissions(), ec);
#endif

        bool renamed = false;
#if defined(_WIN32)
        const DWORD replace = (in.target.known && !in.target.exists) ? 0 : MOVEFILE_REPLACE_EXISTING;
        if (MoveFileExW(in.partFullPath.c_str(), in.targetFullPath.c_str(), replace)) {
            renamed = true;
        } else if (replace != 0) {
            std::filesystem::rename(in.partFullPath, in.targetFullPath, ec);
            renamed = !ec;
        }
#else
        std::filesystem::rename(in.partFullPath, in.targetFullPath, ec);
        renamed = !ec;
#endif
        if (!renamed) {
            why = "the old file could not be replaced (it may be open)";
            return false;
        }

#if defined(_WIN32)
        if (in.mtimeSec > 0) {
            HANDLE hFile = CreateFileW(
                in.targetFullPath.c_str(),
                FILE_WRITE_ATTRIBUTES,
                FILE_SHARE_READ | FILE_SHARE_WRITE,
                nullptr,
                OPEN_EXISTING,
                FILE_ATTRIBUTE_NORMAL,
                nullptr
            );
            if (hFile != INVALID_HANDLE_VALUE) {
                FILETIME ft{};
                uint64_t fileTime = (in.mtimeSec * 10000000ULL) + 116444736000000000ULL;
                ft.dwLowDateTime = static_cast<DWORD>(fileTime & 0xFFFFFFFF);
                ft.dwHighDateTime = static_cast<DWORD>(fileTime >> 32);
                SetFileTime(hFile, nullptr, nullptr, &ft);
                CloseHandle(hFile);
            }
        }
#else
        if (in.mtimeSec > 0) {
            const timespec times[2] = { { 0, UTIME_OMIT }, { static_cast<time_t>(in.mtimeSec), 0 } };
            utimensat(AT_FDCWD, in.targetFullPath.c_str(), times, 0);
        }
#endif
        finished = true;
    }

    return true;
}

// Viewer: the host can end a sync with a reason. It cannot declare one finished, the viewer counts that itself.
bool FileSyncManager::handleStatusUpdate(const SyncStatusUpdatePayload& status) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (status.syncState > static_cast<uint8_t>(SyncState::Cancelled)) {
        return false;
    }
    if (status.syncId == 0 || state_ != SyncState::Syncing || status.syncId != activeSyncId_) {
        return false;
    }
    lastPeerTickMs_ = GetTickCount64();
    const auto state = static_cast<SyncState>(status.syncState);
    if (state == SyncState::Failed || state == SyncState::Cancelled) {
        stopLocked(SyncState::Failed, status.errorMessage.empty() ? "The other desk stopped the sync." : peerText(status.errorMessage));
    } else {
        unansweredBytes_ -= std::min(unansweredBytes_, status.transferredBytes);
    }
    return true;
}

bool FileSyncManager::handleActionReq(const SyncActionReqPayload& req, SyncActionRespPayload& resp) {
    std::lock_guard<std::mutex> lock(mutex_);
    resp.actionId = req.actionId;
    resp.actionType = req.actionType;
    resp.statusCode = 0;
    resp.message = "OK";

    // Handle AbortSync before requiring target root or path validation
    if (static_cast<SyncActionType>(req.actionType) == SyncActionType::AbortSync) {
        stopLocked(SyncState::Cancelled, "");
        return true;
    }

    std::string norm = normalizePath(req.targetPath);
    if (norm.empty() || norm != req.targetPath) {
        resp.statusCode = 1;
        resp.message = "Invalid path";
        return false;
    }

    const auto inside = resolveInsideLocked(norm);
    if (!inside) {
        resp.statusCode = 2; // AccessDenied
        resp.message = OUTSIDE_MESSAGE;
        return false;
    }
    const std::filesystem::path full = *inside;

    switch (static_cast<SyncActionType>(req.actionType)) {
        case SyncActionType::CreateDir: {
            const std::string why = createDirInsideLocked(norm);
            if (!why.empty()) { resp.statusCode = 1; resp.message = why; }
            break;
        }
        case SyncActionType::DeleteFile:
        case SyncActionType::DeleteDir: {
            const std::string why = deleteInsideLocked(norm, static_cast<SyncActionType>(req.actionType) == SyncActionType::DeleteDir, req.expect);
            if (!why.empty()) { resp.statusCode = 1; resp.message = why; }
            break;
        }
        case SyncActionType::RequestFile: {
            uint64_t sz = 0, mt = 0;
            if (!statFile(full, sz, mt)) {
                resp.statusCode = 1;
                resp.message = "it could not be read";
            } else if (sz > MAX_SYNC_FILE_BYTES) {
                resp.statusCode = 1;
                resp.message = "larger than 2 GB";
            } else if (req.expect.known && (sz != req.expect.size || mt != req.expect.mtimeSec)) {
                resp.statusCode = 1;
                resp.message = CHANGED_MESSAGE;
            } else if (outgoingFiles_.size() >= MAX_HOST_FILE_REQUESTS) {
                resp.statusCode = 1;
                resp.message = "too many files were requested at once";
            } else {
                if (req.syncId != 0) {
                    activeSyncId_ = req.syncId;   // the viewer takes only blocks that carry its own sync id
                } else if (activeSyncId_ == 0) {
                    activeSyncId_ = generateSyncId();
                }
                OutgoingFileTask t;
                t.fileId = (req.actionId != 0) ? req.actionId : nextFileId_++;
                t.relativePath = norm;
                t.fullSourcePath = full;
                t.totalSize = sz;
                t.mtimeSec = mt;
                t.totalBlocks = (sz > 0) ? static_cast<uint32_t>((sz + SYNC_BLOCK_SIZE - 1) / SYNC_BLOCK_SIZE) : 1;
                t.hashesRequested = true;
                t.hashesReceived = true;
                t.scanDone = false;
                t.verifySource = true;
                outgoingFiles_.push_back(std::move(t));
                state_ = SyncState::Syncing;
            }
            break;
        }
        default:
            resp.statusCode = 1;
            resp.message = "Unknown action";
            break;
    }

    return (resp.statusCode == 0);
}

bool FileSyncManager::handleActionResp(const SyncActionRespPayload& resp) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = awaiting_.find(resp.actionId);
    if (state_ != SyncState::Syncing || it == awaiting_.end()) return false;
    lastPeerTickMs_ = GetTickCount64();
    const auto type = static_cast<SyncActionType>(it->second.actionType);
    const bool ok = (resp.statusCode == 0);
    // A requested file counts once its last block is written here; an OK only means the host will send it.
    if (ok && (type == SyncActionType::RequestFile || resp.actionType != it->second.actionType)) return true;
    if (type == SyncActionType::FileDone) {
        const auto task = std::find_if(outgoingFiles_.begin(), outgoingFiles_.end(),
                                       [&resp](const OutgoingFileTask& t) { return t.fileId == resp.actionId; });
        if (task != outgoingFiles_.end()) {
            if (ok) return true;   // still sending it: not done, whatever the host says
            outgoingFiles_.erase(task);
        }
    }
    itemDoneLocked(resp.actionId, ok, resp.message.empty() ? "the other desk refused it" : peerText(resp.message));
    return true;
}

bool FileSyncManager::handleScanReqHost(const SyncScanReqPayload& req, SyncScanRespPayload& resp) {
    resp.scanId = req.scanId;
    resp.rootPath = req.rootPath;
    const std::string root = localRoot();
    auto refuse = [&resp](uint8_t status, const std::string& message) {
        resp.statusCode = status;
        resp.message = message;
        resp.entries.clear();
        return false;
    };
    if (root.empty()) {
        return refuse(2, "The other desk has not chosen a shared sync folder.");
    }
    // The viewer names a folder inside the shared one; normalizePath alone would quietly strip a leading slash
    std::string sub;
    if (!req.rootPath.empty()) {
        if (req.rootPath[0] != '/' && req.rootPath[0] != '\\') sub = normalizePath(req.rootPath);
        if (sub.empty()) return refuse(2, "That folder is not inside the other desk's shared sync folder.");
    }
    const std::filesystem::path rootP = toFsPath(root);
    const std::filesystem::path scanP = sub.empty() ? rootP : rootP / toFsPath(sub);
    std::error_code ec;
    if (!std::filesystem::is_directory(rootP, ec)) {
        return refuse(1, "The other desk's shared sync folder is missing.");
    }
    if (!isPathInside(scanP, rootP, true)) {
        return refuse(2, "That folder is not inside the other desk's shared sync folder.");
    }
    if (!std::filesystem::is_directory(scanP, ec)) {
        return refuse(1, "That folder does not exist in the other desk's shared sync folder.");
    }
    std::string why;
    bool ignoresCase = true;
    if (!scanTree(scanP, resp.entries, resp.skippedCount, ignoresCase, why, keepGoing_)) {
        return refuse(3, "The other desk could not read its shared sync folder: " + why + ".");
    }
    resp.ignoresCase = ignoresCase ? 1 : 0;
    std::lock_guard<std::mutex> lock(mutex_);
    hostSubdir_ = sub;
    hostServed_ = true;
    resp.statusCode = 0;
    return true;
}

bool FileSyncManager::handleHashReqHost(const SyncHashReqPayload& req, SyncHashRespPayload& resp, const std::function<void()>& stillHashing) {
    resp.syncId = req.syncId;
    resp.fileId = req.fileId;
    resp.targetFileSize = 0;
    resp.blockHashes.clear();

    // Adopt peer syncId and transition into receiving state, then register fileId mapping
    std::filesystem::path full;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const std::string norm = normalizePath(req.relativePath);
        const auto inside = resolveInsideLocked(norm);
        if (!inside || norm != req.relativePath) return false;
        full = *inside;
        if (req.syncId != 0) {
            activeSyncId_ = req.syncId;
        }
        state_ = SyncState::Syncing;
        registerIncomingFileLocked(req.fileId, norm, 0, req.mtimeSec, req.syncId);
        auto in = incomingFiles_.find(req.fileId);
        if (in != incomingFiles_.end()) in->second.target = req.target;
    }

    uint64_t sz = 0, mtime = 0;
    if (!statFile(full, sz, mtime) || sz > MAX_SYNC_FILE_BYTES) {
        return true;   // nothing usable there: the viewer sends the whole file
    }
    if (computeBlockHashes(fromFsPath(full), sz, resp.blockHashes, [&]() {
            if (stillHashing) stillHashing();
            return !keepGoing_ || keepGoing_();
        })) {
        resp.targetFileSize = sz;
    } else {
        resp.blockHashes.clear();
    }
    return true;
}

namespace {
void sendSyncRefusal(uint32_t syncId, const std::string& why, const FileSyncManager::SendPacketFn& send) {
    SyncStatusUpdatePayload status;
    status.syncId = syncId;
    status.syncState = static_cast<uint8_t>(SyncState::Failed);
    status.errorMessage = why;
    std::vector<uint8_t> buf;
    serializeSyncStatusUpdate(status, buf);
    send(PacketType::SYNC_STATUS_UPDATE, buf);
}
constexpr const char* NEW_PREVIEW_MESSAGE = "The other desk's shared sync folder changed. Preview the changes again.";
} // namespace

void FileSyncManager::setHostFolder(const std::string& folder, const std::string& refusal, const SendPacketFn& send) {
    uint32_t endedSync = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        hostRefusal_ = refusal;
        if (folder == localRoot_) return;
        if (state_ == SyncState::Syncing) endedSync = refusedSyncId_ = activeSyncId_;
        stopLocked(SyncState::Idle, "");
        localRoot_ = folder;
        hostSubdir_.clear();
        hostServed_ = false;
    }
    if (endedSync != 0) sendSyncRefusal(endedSync, refusal.empty() ? NEW_PREVIEW_MESSAGE : refusal, send);
}

bool FileSyncManager::hostTakes(PacketType type, size_t payloadBytes, bool permitted) {
    // Without permission a request still goes on, to be refused; file data has nothing to wait for
    return payloadBytes <= MAX_HOST_PACKET && (permitted || type != PacketType::SYNC_DELTA_BLOCK);
}

void FileSyncManager::serveHost(PacketType type, const std::vector<uint8_t>& payload, const SendPacketFn& send) {
    std::string refusal;
    bool served = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        refusal = hostRefusal_;
        served = hostServed_;
    }
    // A sync request without a scan of the current folder is refused, once per sync
    auto allowed = [&](uint32_t syncId) {
        if (refusal.empty() && served) return true;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (syncId == 0 || syncId == refusedSyncId_) return false;
            refusedSyncId_ = syncId;
        }
        sendSyncRefusal(syncId, refusal.empty() ? NEW_PREVIEW_MESSAGE : refusal, send);
        return false;
    };
    std::vector<uint8_t> buf;
    auto sendActionResp = [&](const SyncActionRespPayload& resp) {
        serializeSyncActionResp(resp, buf);
        send(PacketType::SYNC_ACTION_RESP, buf);
    };
    // The viewer sends on only as this says how much is behind, and gives up on a host that says nothing
    uint64_t toldMs = GetTickCount64();
    auto report = [&](uint32_t syncId) {
        SyncStatusUpdatePayload status;
        status.syncId = syncId;
        status.syncState = static_cast<uint8_t>(SyncState::Syncing);
        status.transferredBytes = std::exchange(workedBytes_, 0);
        serializeSyncStatusUpdate(status, buf);
        send(PacketType::SYNC_STATUS_UPDATE, buf);
        toldMs = GetTickCount64();
    };
    auto reportEachSecond = [&](uint32_t syncId) { if (GetTickCount64() - toldMs >= 1000) report(syncId); };

    switch (type) {
        case PacketType::SYNC_SCAN_REQ: {
            SyncScanReqPayload req;
            if (!deserializeSyncScanReq(payload.data(), payload.size(), req)) return;
            // A v1.0.x viewer plans against an empty folder after any scan reply, even a refusal; a failed status stops it
            if ((req.flags & SYNC_SCAN_FLAG_CHECKED) == 0) {
                sendSyncRefusal(std::max<uint32_t>(req.scanId, 1), "Folder sync with that desk needs a newer CppDesk here. Update it and try again.", send);
                return;
            }
            SyncScanRespPayload resp;
            resp.scanId = req.scanId;
            if (refusal.empty()) {
                handleScanReqHost(req, resp);
            } else {
                resp.statusCode = 2; // AccessDenied
                resp.message = refusal;
            }
            serializeSyncScanResp(resp, buf);
            send(PacketType::SYNC_SCAN_RESP, buf);
            break;
        }
        case PacketType::SYNC_HASH_REQ: {
            SyncHashReqPayload req;
            if (!deserializeSyncHashReq(payload.data(), payload.size(), req) || !allowed(req.syncId)) return;
            SyncHashRespPayload resp;
            if (handleHashReqHost(req, resp, [&]() { reportEachSecond(req.syncId); })) {
                serializeSyncHashResp(resp, buf);
                send(PacketType::SYNC_HASH_RESP, buf);
            } else {
                sendActionResp({ req.fileId, static_cast<uint8_t>(SyncActionType::FileDone), 2, OUTSIDE_MESSAGE });
            }
            break;
        }
        case PacketType::SYNC_DELTA_BLOCK: {
            SyncDeltaBlockPayload block;
            if (!deserializeSyncDeltaBlock(payload.data(), payload.size(), block) || !allowed(block.syncId)) return;
            SyncActionRespPayload done;
            handleDeltaBlock(block, &done, [&]() { reportEachSecond(block.syncId); });
            if (done.actionType != 0) sendActionResp(done);
            workedBytes_ += block.blockData.size();
            if (workedBytes_ >= REPORT_BYTES) report(block.syncId);
            break;
        }
        case PacketType::SYNC_ACTION_REQ: {
            SyncActionReqPayload req;
            if (!deserializeSyncActionReq(payload.data(), payload.size(), req)) return;
            if (static_cast<SyncActionType>(req.actionType) != SyncActionType::AbortSync && !allowed(req.syncId)) return;
            SyncActionRespPayload resp;
            handleActionReq(req, resp);
            sendActionResp(resp);
            break;
        }
        default:
            break;
    }
}

} // namespace cppdesk
