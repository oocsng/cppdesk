#include "clipboard_file_manager.hpp"
#include "../core/crypto_identity.hpp"
#include "../core/secret_text.hpp"
#include "../capture/screen_capture.hpp"
#include "../ai/picture.hpp"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <bcrypt.h>
#include <shlobj.h>
#include <shellapi.h>
#include <exdisp.h>
#include <servprov.h>
#elif defined(__APPLE__)
#include <CommonCrypto/CommonDigest.h>
#include <unistd.h>
#include <sys/stat.h>
#include <cstdlib>
#include "../core/spawn.hpp"
#include "mac_clipboard.hpp"
#else
#include <unistd.h>
#include <sys/stat.h>
#include <cstdlib>
#include "../core/spawn.hpp"
#include "x11_clipboard.hpp"
#include <openssl/evp.h>
#endif

#include <filesystem>
#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <chrono>
#include <cmath>
#include <limits>
#include <new>
#include <set>
#include <future>
#include <thread>

namespace cppdesk {

namespace {

inline uint64_t currentTimeMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()
    ).count());
}

constexpr uint64_t MAX_TRANSFER_FILE_BYTES = 2ULL * 1024ULL * 1024ULL * 1024ULL; // 2 GB cap

std::string sanitizeFilename(const std::string& rawName) {
    std::filesystem::path p(rawName);
    std::string base = p.filename().string();
    if (base.empty() || base == "." || base == "..") base = "received_file.bin";
    for (char& c : base) {
        if (c == '<' || c == '>' || c == ':' || c == '"' ||
            c == '/' || c == '\\' || c == '|' || c == '?' || c == '*' ||
            static_cast<unsigned char>(c) < 32) {
            c = '_';
        }
    }
    while (!base.empty() && (base.back() == ' ' || base.back() == '.')) base.pop_back();
    if (base.empty()) base = "received_file.bin";
    std::string stemUpper = base.substr(0, base.find('.'));
    for (char& c : stemUpper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    static const char* kReserved[] = {
        "CON", "PRN", "AUX", "NUL",
        "COM1", "COM2", "COM3", "COM4", "COM5", "COM6", "COM7", "COM8", "COM9",
        "LPT1", "LPT2", "LPT3", "LPT4", "LPT5", "LPT6", "LPT7", "LPT8", "LPT9"
    };
    for (const char* r : kReserved) {
        if (stemUpper == r) { base = "_" + base; break; }
    }
    return base;
}

std::string formatBytesSize(uint64_t bytes) {
    char buf[64];
    if (bytes < 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
    } else if (bytes < 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    }
    return std::string(buf);
}

std::string wideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
#if defined(_WIN32)
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), static_cast<int>(w.size()), out.data(), len, nullptr, nullptr);
    return out;
#else
    std::string out;
    out.reserve(w.size());
    for (wchar_t wc : w) {
        uint32_t cp = static_cast<uint32_t>(wc);
        if (cp <= 0x7Fu) {
            out.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            out.push_back(static_cast<char>(0xC0u | (cp >> 6)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            out.push_back(static_cast<char>(0xE0u | (cp >> 12)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            out.push_back(static_cast<char>(0xF0u | (cp >> 18)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 12) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | ((cp >> 6) & 0x3Fu)));
            out.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }
    return out;
#endif
}

} // namespace

std::string FileTransferItem::formatSpeed(double bytesPerSec) {
    if (!std::isfinite(bytesPerSec) || bytesPerSec <= 0.0) {
        return "0 KB/s";
    }
    char buf[64];
    if (bytesPerSec >= 1024.0 * 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.1f MB/s", bytesPerSec / (1024.0 * 1024.0));
    } else if (bytesPerSec >= 1024.0) {
        std::snprintf(buf, sizeof(buf), "%.0f KB/s", bytesPerSec / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "%.0f B/s", bytesPerSec);
    }
    return std::string(buf);
}

std::string FileTransferItem::formatEta(double etaSec) {
    if (!std::isfinite(etaSec) || etaSec < 0.0) return "";
    if (etaSec >= 3600.0) return "ETA > 1h";
    int s = static_cast<int>(etaSec + 0.5);
    if (s >= 3600) {
        return "ETA > 1h";
    }
    if (s < 60) {
        return "ETA " + std::to_string(s) + "s";
    }
    int m = s / 60;
    int remS = s % 60;
    return "ETA " + std::to_string(m) + "m " + std::to_string(remS) + "s";
}

#if defined(_WIN32)
struct FileTransferManager::IncrementalSha256 {
    BCRYPT_ALG_HANDLE  hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    bool               valid = false;

    IncrementalSha256() {
        if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) >= 0) {
            if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) >= 0) {
                valid = true;
            }
        }
    }

    ~IncrementalSha256() {
        if (hHash) BCryptDestroyHash(hHash);
        if (hAlg) BCryptCloseAlgorithmProvider(hAlg, 0);
    }

    bool ok() const { return valid; }

    bool update(const void* data, size_t len) {
        if (!valid) return false;
        if (!data || len == 0) return true;
        const auto* p = static_cast<const uint8_t*>(data);
        while (len > 0) {
            const ULONG chunk = static_cast<ULONG>(std::min<size_t>(len, 0x7FFFFFFFu));
            if (BCryptHashData(hHash, const_cast<PUCHAR>(p), chunk, 0) < 0) {
                valid = false;
                return false;
            }
            p += chunk;
            len -= chunk;
        }
        return true;
    }

    std::string finishHex() {
        if (!valid || !hHash) return {};
        std::array<uint8_t, 32> digest{};
        NTSTATUS st = BCryptFinishHash(hHash, digest.data(), static_cast<ULONG>(digest.size()), 0);
        BCryptDestroyHash(hHash);
        hHash = nullptr;
        valid = false;
        if (st < 0) return {};
        return CryptoUtils::toHex(digest.data(), digest.size());
    }
};
#elif defined(__APPLE__)
struct FileTransferManager::IncrementalSha256 {
    CC_SHA256_CTX ctx;
    bool valid = false;

    IncrementalSha256() {
        CC_SHA256_Init(&ctx);
        valid = true;
    }

    ~IncrementalSha256() = default;

    bool ok() const { return valid; }

    bool update(const void* data, size_t len) {
        if (!valid) return false;
        if (!data || len == 0) return true;
        const auto* p = static_cast<const uint8_t*>(data);
        while (len > 0) {
            const CC_LONG chunk = static_cast<CC_LONG>(std::min<size_t>(len, 0x7FFFFFFFu));
            CC_SHA256_Update(&ctx, p, chunk);
            p += chunk;
            len -= chunk;
        }
        return true;
    }

    std::string finishHex() {
        if (!valid) return {};
        std::array<uint8_t, 32> digest{};
        CC_SHA256_Final(digest.data(), &ctx);
        valid = false;
        return CryptoUtils::toHex(digest.data(), digest.size());
    }
};
#else
struct FileTransferManager::IncrementalSha256 {
    EVP_MD_CTX* ctx_ = nullptr;
    bool        valid = false;

    IncrementalSha256() {
        ctx_ = EVP_MD_CTX_new();
        valid = ctx_ && EVP_DigestInit_ex(ctx_, EVP_sha256(), nullptr) == 1;
    }

    ~IncrementalSha256() {
        if (ctx_) EVP_MD_CTX_free(ctx_);
    }

    bool ok() const { return valid; }

    bool update(const void* data, size_t len) {
        if (!valid) return false;
        if (!data || len == 0) return true;
        if (EVP_DigestUpdate(ctx_, data, len) != 1) valid = false;
        return valid;
    }

    std::string finishHex() {
        if (!valid) return {};
        std::array<uint8_t, 32> digest{};
        unsigned int outLen = 0;
        const bool good = EVP_DigestFinal_ex(ctx_, digest.data(), &outLen) == 1 && outLen == digest.size();
        valid = false;
        if (!good) return {};
        return CryptoUtils::toHex(digest.data(), digest.size());
    }
};
#endif

// ---------------- ClipboardHistoryManager & Classify ----------------

static std::string classifyClipboardText(const std::string& text) {
    if (text.empty()) return "Text";
    size_t start = text.find_first_not_of(" \t\r\n");
    if (start != std::string::npos) {
        std::string sub = text.substr(start);
        if (sub.rfind("http://", 0) == 0 || sub.rfind("https://", 0) == 0 || sub.rfind("www.", 0) == 0) {
            return "URL";
        }
    }
    if ((text.size() >= 3 && text[1] == ':' && (text[2] == '\\' || text[2] == '/')) ||
        (text.size() >= 2 && text[0] == '\\' && text[1] == '\\') ||
        (text.size() >= 1 && text[0] == '/' && text.find(' ') == std::string::npos)) {
        return "Path";
    }
    static const char* codeKeywords[] = {
        "{", "}", "class ", "struct ", "function ", "def ", "public:", "private:",
        "#include", "import ", "const ", "let ", "var ", "=>", "namespace ", "return;"
    };
    for (const char* kw : codeKeywords) {
        if (text.find(kw) != std::string::npos) {
            return "Code";
        }
    }
    return "Text";
}

void ClipboardHistoryManager::addItem(const std::string& text, bool isFromRemote) {
    if (text.empty() || text.size() > 256 * 1024) return;   // 50 huge items would pile up in memory
    if (ClipboardManager::isKey(text)) return;
    bool allWs = std::all_of(text.begin(), text.end(), [](char c) {
        return c == ' ' || c == '\t' || c == '\r' || c == '\n';
    });
    if (allWs) return;

    std::lock_guard<std::mutex> lock(mutex_);
    if (!items_.empty() && items_.front().text == text) {
        return;
    }

    ClipboardHistoryItem item;
    item.id = nextId_++;
    item.text = text;
    item.typeBadge = classifyClipboardText(text);
    item.timestampMs = currentTimeMs();
    item.isFromRemote = isFromRemote;
    item.charCount = text.size();

    std::string preview;
    preview.reserve(std::min<size_t>(text.size(), 120));
    for (char c : text) {
        if (preview.size() >= 120) break;
        if (c == '\r' || c == '\n' || c == '\t') preview += ' ';
        else preview += c;
    }
    item.previewText = std::move(preview);

    items_.insert(items_.begin(), std::move(item));
    if (items_.size() > 50) {
        items_.pop_back();
    }
}

std::vector<ClipboardHistoryItem> ClipboardHistoryManager::items() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

std::vector<ClipboardHistoryItem> ClipboardHistoryManager::search(const std::string& query) const {
    std::lock_guard<std::mutex> lock(mutex_);
    if (query.empty()) return items_;

    auto toLowerAscii = [](unsigned char c) { return static_cast<char>(std::tolower(c)); };
    std::string qLower = query;
    std::transform(qLower.begin(), qLower.end(), qLower.begin(), toLowerAscii);

    std::vector<ClipboardHistoryItem> res;
    for (const auto& it : items_) {
        std::string txtLower = it.text;
        std::transform(txtLower.begin(), txtLower.end(), txtLower.begin(), toLowerAscii);
        std::string typeLower = it.typeBadge;
        std::transform(typeLower.begin(), typeLower.end(), typeLower.begin(), toLowerAscii);
        if (txtLower.find(qLower) != std::string::npos || typeLower.find(qLower) != std::string::npos) {
            res.push_back(it);
        }
    }
    return res;
}

bool ClipboardHistoryManager::copyItemToClipboard(uint32_t id) {
    std::string txt;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& it : items_) {
            if (it.id == id) {
                txt = it.text;
                break;
            }
        }
    }
    if (txt.empty()) return false;
    return ClipboardManager::setClipboardUtf8(txt);
}

void ClipboardHistoryManager::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.clear();
}

bool ClipboardHistoryManager::deleteItem(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = std::remove_if(items_.begin(), items_.end(), [id](const ClipboardHistoryItem& item) {
        return item.id == id;
    });
    if (it != items_.end()) {
        items_.erase(it, items_.end());
        return true;
    }
    return false;
}

size_t ClipboardHistoryManager::count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_.size();
}

// ---------------- ClipboardManager ----------------

namespace {

// There is one clipboard, so these hold for every engine in the process
std::atomic<int>      g_pauses{0};
std::atomic<uint32_t> g_pausesEnded{0};
std::mutex            g_blockedMutex;
std::set<std::string> g_blockedHashes;

// Polled several times a second outside Windows, so text of any length gets the cheap hash once it is too long to send.
std::string textHash(const std::string& text) {
    return text.size() > MAX_CLIPBOARD_TEXT ? std::to_string(std::hash<std::string>{}(text)) : CryptoUtils::sha256Hex(text);
}

} // namespace

#if defined(_WIN32)

ClipboardManager::ClipboardManager() : pausesSeen_(g_pausesEnded.load()) {
    lastSeqNumber_ = GetClipboardSequenceNumber();
}

// The marks password managers put beside their text. The clipboard is open.
static bool openClipboardHoldsPassword() {
    static const UINT exclude = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static const UINT history = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    static const UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    if (IsClipboardFormatAvailable(exclude)) return true;
    for (const UINT format : { history, cloud }) {
        const HANDLE data = IsClipboardFormatAvailable(format) ? GetClipboardData(format) : nullptr;
        if (!data || GlobalSize(data) < sizeof(DWORD)) continue;
        const auto* allowed = static_cast<const DWORD*>(GlobalLock(data));
        const bool no = allowed && *allowed == 0;
        if (allowed) GlobalUnlock(data);
        if (no) return true;
    }
    return false;
}

bool ClipboardManager::holdsPassword() {
    const OpenedClipboard clipboard(8);
    return !clipboard || openClipboardHoldsPassword();
}

static std::string readClipboard(bool* isPassword) {
    if (!IsClipboardFormatAvailable(CF_UNICODETEXT)) {
        return {};
    }
    const OpenedClipboard clipboard(8);
    if (!clipboard) {
        return {};
    }
    if (isPassword) *isPassword = openClipboardHoldsPassword();

    std::string result;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
        const wchar_t* wText = static_cast<const wchar_t*>(GlobalLock(hData));
        if (wText) {
            int utf8Len = WideCharToMultiByte(CP_UTF8, 0, wText, -1, nullptr, 0, nullptr, nullptr);
            if (utf8Len > 1) {
                result.resize(static_cast<size_t>(utf8Len - 1));
                WideCharToMultiByte(CP_UTF8, 0, wText, -1, result.data(), utf8Len, nullptr, nullptr);
            }
            GlobalUnlock(hData);
        }
    }
    return result;
}

std::string ClipboardManager::getClipboardUtf8() { return readClipboard(nullptr); }

// The clipboard is open
static bool writeClipboard(const std::string& utf8Text) {
    int wLen = MultiByteToWideChar(CP_UTF8, 0, utf8Text.c_str(), -1, nullptr, 0);
    if (wLen <= 0) return false;

    EmptyClipboard();

    HGLOBAL hGlobal = GlobalAlloc(GMEM_MOVEABLE, static_cast<size_t>(wLen) * sizeof(wchar_t));
    if (!hGlobal) {
        return false;
    }

    bool ok = false;
    wchar_t* wBuf = static_cast<wchar_t*>(GlobalLock(hGlobal));
    if (wBuf) {
        MultiByteToWideChar(CP_UTF8, 0, utf8Text.c_str(), -1, wBuf, wLen);
        GlobalUnlock(hGlobal);
        if (SetClipboardData(CF_UNICODETEXT, hGlobal)) {
            ok = true;
        } else {
            GlobalFree(hGlobal);
        }
    } else {
        GlobalFree(hGlobal);
    }

    return ok;
}

bool ClipboardManager::clearClipboard() {
    const OpenedClipboard clipboard(8);
    return clipboard && EmptyClipboard();
}

bool ClipboardManager::setClipboardUtf8(const std::string& utf8Text) {
    if (utf8Text.empty()) return false;
    const OpenedClipboard clipboard(8);
    return clipboard && writeClipboard(utf8Text);
}

std::vector<uint8_t> ClipboardManager::getClipboardPicture() try {
    constexpr size_t kMaxPictureBytes = 31u * 1024u * 1024u;   // as X11: capped before copying
    static const UINT png = RegisterClipboardFormatW(L"PNG");
    std::vector<uint8_t> out;
    int w = 0, h = 0;
    {
        const OpenedClipboard clipboard(8);
        if (!clipboard) return {};
        if (const HANDLE data = IsClipboardFormatAvailable(png) ? GetClipboardData(png) : nullptr) {
            const size_t size = GlobalSize(data);
            if (size > kMaxPictureBytes) return {};
            if (const auto* bytes = static_cast<const uint8_t*>(GlobalLock(data))) {
                out.assign(bytes, bytes + size);
                GlobalUnlock(data);
            }
            if (!out.empty()) return out;
        }
        // Windows makes this one from CF_DIB and CF_DIBV5, so no header another program wrote is trusted here
        const HBITMAP bitmap = IsClipboardFormatAvailable(CF_BITMAP) ? static_cast<HBITMAP>(GetClipboardData(CF_BITMAP)) : nullptr;
        BITMAP bm{};
        if (!bitmap || !GetObjectW(bitmap, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) return {};
        w = bm.bmWidth;
        h = bm.bmHeight;
        if (static_cast<int64_t>(w) * h > 50'000'000) return {};   // more than readPicture takes
        BITMAPINFO to{};
        to.bmiHeader.biSize = sizeof(to.bmiHeader);
        to.bmiHeader.biWidth = w;
        to.bmiHeader.biHeight = -h;   // from the top down
        to.bmiHeader.biPlanes = 1;
        to.bmiHeader.biBitCount = 32;
        to.bmiHeader.biCompression = BI_RGB;
        out.resize(static_cast<size_t>(w) * h * 4);
        const HDC dc = GetDC(nullptr);
        const int rows = GetDIBits(dc, bitmap, 0, static_cast<UINT>(h), out.data(), &to, DIB_RGB_COLORS);
        ReleaseDC(nullptr, dc);
        if (rows != h) return {};
    }
    return ai::makePicture(out.data(), w, h, { 0.0f, 0.0f, 1.0f, 1.0f }, ai::kOwnPictureLongSide).png;
} catch (const std::bad_alloc&) {
    return {};
}

bool ClipboardManager::getClipboardImageJpeg(std::vector<uint8_t>& outJpeg, uint32_t& outW, uint32_t& outH, int maxDim) {
    if (!IsClipboardFormatAvailable(CF_BITMAP)) {
        return false;
    }
    const OpenedClipboard clipboard;
    if (!clipboard) {
        return false;
    }

    HBITMAP hBmp = static_cast<HBITMAP>(GetClipboardData(CF_BITMAP));
    if (!hBmp) {
        return false;
    }

    BITMAP bm{};
    if (!GetObjectW(hBmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0) {
        return false;
    }

    int srcW = bm.bmWidth;
    int srcH = bm.bmHeight;
    int dstW = srcW;
    int dstH = srcH;
    if (maxDim > 0 && (dstW > maxDim || dstH > maxDim)) {
        if (dstW >= dstH) {
            dstH = std::max(1, static_cast<int>(static_cast<double>(dstH) * maxDim / dstW));
            dstW = maxDim;
        } else {
            dstW = std::max(1, static_cast<int>(static_cast<double>(dstW) * maxDim / dstH));
            dstH = maxDim;
        }
    }

    HDC hdcScreen = GetDC(nullptr);
    HDC hdcSrc = CreateCompatibleDC(hdcScreen);
    HDC hdcDst = CreateCompatibleDC(hdcScreen);
    HGDIOBJ hOldSrc = SelectObject(hdcSrc, hBmp);

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = dstW;
    bi.bmiHeader.biHeight = -dstH; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    void* pBits = nullptr;
    HBITMAP hBmpDst = CreateDIBSection(hdcDst, &bi, DIB_RGB_COLORS, &pBits, nullptr, 0);
    HGDIOBJ hOldDst = nullptr;
    if (hBmpDst && pBits) {
        hOldDst = SelectObject(hdcDst, hBmpDst);
        SetStretchBltMode(hdcDst, HALFTONE);
        SetBrushOrgEx(hdcDst, 0, 0, nullptr);
        StretchBlt(hdcDst, 0, 0, dstW, dstH, hdcSrc, 0, 0, srcW, srcH, SRCCOPY);
    }

    std::vector<uint8_t> encoded;
    if (pBits) {
        encoded = TileCodec::encodeJpeg(static_cast<const uint8_t*>(pBits), dstW, dstH, 80);
    }

    if (hOldDst) SelectObject(hdcDst, hOldDst);
    if (hBmpDst) DeleteObject(hBmpDst);
    if (hOldSrc) SelectObject(hdcSrc, hOldSrc);
    DeleteDC(hdcDst);
    DeleteDC(hdcSrc);
    ReleaseDC(nullptr, hdcScreen);

    if (encoded.empty()) {
        return false;
    }
    outJpeg = std::move(encoded);
    outW = static_cast<uint32_t>(dstW);
    outH = static_cast<uint32_t>(dstH);
    return true;
}

std::string ClipboardManager::getClipboardUtf8(bool& unread) {
    const std::string text = readClipboard(nullptr);
    unread = text.empty() && IsClipboardFormatAvailable(CF_UNICODETEXT);   // busy
    return text;
}

bool ClipboardManager::readChangedLocked(std::string& text, std::string& hash, bool& isPassword) {
    if (notPlaced_) {
        const OpenedClipboard clipboard(8);
        if (!clipboard) return false;
        const NotPlaced waiting = *std::exchange(notPlaced_, std::nullopt);
        // Compared while it is open, so a copy made since is never written over
        if (GetClipboardSequenceNumber() == waiting.number && writeClipboard(waiting.text)) {
            notePlacedLocked(textHash(waiting.text));
            lastSeqNumber_ = GetClipboardSequenceNumber();
            return false;
        }
    }
    uint32_t seq = GetClipboardSequenceNumber();
    if (seq == lastSeqNumber_ && !seenUnread_) {
        return false;
    }
    lastSeqNumber_ = seq;

    const bool unreadIsThis = seenUnread_ && seenCopy_.mayStillBeThere();   // before the read, which could be of a later copy
    text = readClipboard(&isPassword);
    if (text.empty() && IsClipboardFormatAvailable(CF_UNICODETEXT)) lastSeqNumber_ = 0;   // busy: look again next time
    if (text.empty()) {
        const OpenedClipboard clipboard;   // open, so nobody is in the middle of a copy
        if (seen_ && clipboard && !IsClipboardFormatAvailable(CF_UNICODETEXT)) notePlacedLocked({});   // the same text after this is a new copy
        return false;
    }
    hash = textHash(text);
    return !isOldLocked(text, hash, unreadIsThis);
}

void ClipboardManager::applyRemoteClipboard(const std::string& utf8Text, [[maybe_unused]] SessionTarget from) {
    if (utf8Text.empty() || syncPaused()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    ++copies_;
    history_.addItem(utf8Text, true);
    if (!setClipboardUtf8(utf8Text)) {   // what was there still is, and counts as it did
        notPlaced_ = NotPlaced{ utf8Text, from, GetClipboardSequenceNumber() };
        return;
    }
    notePlacedLocked(textHash(utf8Text));
    lastSeqNumber_ = GetClipboardSequenceNumber();
}

#else

ClipboardManager::ClipboardManager() : pausesSeen_(g_pausesEnded.load()) {
    lastSeqNumber_ = 1;
}

static std::string g_posixClipboardText;
static std::mutex g_posixClipboardMutex;

std::string ClipboardManager::getClipboardUtf8() {
#if defined(__linux__)
    if (X11Clipboard::instance().available()) return X11Clipboard::instance().getText().value_or("");
#elif defined(__APPLE__)
    if (std::string text; macClipboardGetText(text)) return text;
#endif
    std::lock_guard<std::mutex> lock(g_posixClipboardMutex);
    return g_posixClipboardText;
}

bool ClipboardManager::setClipboardUtf8(const std::string& utf8Text) {
#if defined(__linux__)
    if (X11Clipboard::instance().available()) return X11Clipboard::instance().setText(utf8Text);
#elif defined(__APPLE__)
    if (macClipboardSetText(utf8Text)) return true;
#endif
    std::lock_guard<std::mutex> lock(g_posixClipboardMutex);
    g_posixClipboardText = utf8Text;
    return true;
}

bool ClipboardManager::clearClipboard() { return setClipboardUtf8(""); }

std::vector<uint8_t> ClipboardManager::getClipboardPicture() {
#if defined(__linux__)
    if (X11Clipboard::instance().available()) return X11Clipboard::instance().getPicture();
#elif defined(__APPLE__)
    return macClipboardGetPicture();
#endif
    return {};
}

bool ClipboardManager::getClipboardImageJpeg(std::vector<uint8_t>& /*outJpeg*/, uint32_t& /*outW*/, uint32_t& /*outH*/, int /*maxDim*/) {
    return false;
}

bool ClipboardManager::holdsPassword() {
#if defined(__linux__)
    return X11Clipboard::instance().available() && X11Clipboard::instance().holdsPassword();
#elif defined(__APPLE__)
    return macClipboardHoldsPassword();
#else
    return false;
#endif
}

std::string ClipboardManager::getClipboardUtf8([[maybe_unused]] bool& unread) {
#if defined(__linux__)
    if (X11Clipboard::instance().available()) return X11Clipboard::instance().getText(500, &unread).value_or("");
#endif
    return getClipboardUtf8();
}

bool ClipboardManager::readChangedLocked(std::string& text, std::string& hash, bool& isPassword) {
    const bool unreadIsThis = seenUnread_ && seenCopy_.mayStillBeThere();   // before the read, which could be of a later copy
    text = getClipboardUtf8();
    if (text.empty()) return false;
    hash = textHash(text);
    if (isOldLocked(text, hash, unreadIsThis)) return false;
    isPassword = holdsPassword();
    return getClipboardUtf8() == text;   // replaced between the two looks: the mark may be the newer text's
}

void ClipboardManager::applyRemoteClipboard(const std::string& utf8Text, [[maybe_unused]] SessionTarget from) {
    if (utf8Text.empty() || syncPaused()) return;
    std::lock_guard<std::mutex> lock(mutex_);
    ++copies_;
    history_.addItem(utf8Text, true);
    if (!setClipboardUtf8(utf8Text)) return;   // what was there still is, and counts as it did
    notePlacedLocked(textHash(utf8Text));
    lastSeqNumber_++;
}

#endif

ClipboardCopy ClipboardCopy::current() {
    ClipboardCopy c;
#if defined(_WIN32)
    c.owner = reinterpret_cast<uintptr_t>(GetClipboardOwner());
    c.number = GetClipboardSequenceNumber();
#elif defined(__APPLE__)
    c.number = macClipboardChangeCount();
#elif defined(__linux__)
    if (X11Clipboard::instance().available()) {
        c.owner = X11Clipboard::instance().owner();
        c.number = X11Clipboard::instance().copiedAt();
    }
#endif
    return c;
}

ClipboardCopy::Now ClipboardCopy::now() const {
#if defined(__linux__)
    if (!X11Clipboard::instance().available()) return Now::Unknown;
    if (X11Clipboard::instance().owner() != owner) return Now::Maybe;
    const uint64_t at = number ? X11Clipboard::instance().copiedAt() : 0;   // an owner that did not say is not asked again
    return !at ? Now::Unknown : at == number ? Now::Same : Now::New;
#elif defined(__APPLE__)
    return current().number == number ? Now::Same : Now::New;
#else
    return current().number == number ? Now::Same : Now::Maybe;
#endif
}

bool ClipboardCopy::mayStillBeThere() const {
    const Now n = now();
#if defined(_WIN32)
    // An app that closes hands its text over, which raises the number and leaves no owner
    if (const uint64_t by = current().owner; n == Now::Maybe) return !by || by == owner;
#endif
    return n == Now::Same || n == Now::Unknown;
}

void ClipboardManager::noteSeenLocked(bool newSession) {
    std::string text;
    bool unread = false;
    ClipboardCopy copy = ClipboardCopy::current();
    text = getClipboardUtf8(unread);
#if defined(_WIN32)
    // Reading can make the app that copied hand the text over, and the number rises: read again, to know the number after it
    for (int i = 0; i < 2 && copy.now() != ClipboardCopy::Now::Same; ++i) {
        copy = ClipboardCopy::current();
        text = getClipboardUtf8(unread);
    }
    lastSeqNumber_ = static_cast<uint32_t>(copy.number);
#endif
    std::string hash = text.empty() ? "" : textHash(text);
    if (!newSession && !unread && !seen_ && hash == lastAppliedHash_) return;   // sent or received in this session
    if (newSession || hash != lastAppliedHash_) seenSaid_ = false;
    lastAppliedHash_ = std::move(hash);
    seen_ = true;
    seenUnread_ = unread;
    seenCopy_ = copy;
}

void ClipboardManager::notePlacedLocked(std::string hash) {
    lastAppliedHash_ = std::move(hash);
    seen_ = seenUnread_ = false;
}

bool ClipboardManager::isOldLocked(const std::string& text, const std::string& hash, bool unreadIsThis) {
    using Now = ClipboardCopy::Now;
    seenUnread_ = false;
    if (unreadIsThis) lastAppliedHash_ = hash;
    if (hash != lastAppliedHash_) return false;
    if (!seen_) return true;
    const Now now = seenCopy_.now();
    if (now == Now::Maybe && !seenSaid_) {
        seenSaid_ = true;
        noteTextNotSent(isKey(text) ? TextNotSent::Key : text.size() > MAX_CLIPBOARD_TEXT ? TextNotSent::TooLong : TextNotSent::CopiedBefore);
    }
    return now != Now::New;
}

void ClipboardManager::startOfSession() {
    std::lock_guard<std::mutex> lock(mutex_);
    pausesSeen_ = pausesEnded();   // or the first look would take what is copied until then for a copy from the pause
    notPlaced_.reset();
    noteSeenLocked(true);
}

void ClipboardManager::endOfSession(SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (notPlaced_ && notPlaced_->from == session) notPlaced_.reset();
}

ClipboardManager::Pause::Pause() { ++g_pauses; }
ClipboardManager::Pause::~Pause() {
    ++g_pausesEnded;   // first, so no engine looks at the clipboard without knowing of the pause
    --g_pauses;
}

uint32_t ClipboardManager::pausesEnded() { return g_pausesEnded.load(); }

bool ClipboardManager::syncPaused() { return g_pauses.load() > 0; }

void ClipboardManager::blockText(const std::string& sha256Hex) {
    {
        std::lock_guard<std::mutex> lock(g_blockedMutex);
        g_blockedHashes.insert(sha256Hex);
    }
    std::lock_guard<std::mutex> lock(mutex_);   // or a look at the clipboard that began before could still keep it
    ++copies_;   // a session that is about to send it drops it
    for (const auto& item : history_.items()) {
        if (CryptoUtils::sha256Hex(item.text) == sha256Hex) history_.deleteItem(item.id);
    }
}

bool ClipboardManager::isKey(const std::string& text) {
    if (looksLikeApiKey(text)) return true;
    std::lock_guard<std::mutex> lock(g_blockedMutex);
    return !g_blockedHashes.empty() && g_blockedHashes.contains(CryptoUtils::sha256Hex(text));
}

bool ClipboardManager::pollLocalChange(std::string& outNewText) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (syncPaused()) return false;
    if (const uint32_t ended = pausesEnded(); ended != pausesSeen_) {
        pausesSeen_ = ended;
        noteSeenLocked(false);
        return false;
    }
    std::string text, hash;
    bool isPassword = false;
    if (!readChangedLocked(text, hash, isPassword) || syncPaused()) return false;   // again: a pause may have begun before the read
    return acceptLocalTextLocked(text, std::move(hash), isPassword, outNewText);
}

void ClipboardManager::noteSentByHand(const std::string& text, bool isPassword) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string hash = textHash(text);
    if (!isPassword && (seen_ || hash != lastAppliedHash_)) history_.addItem(text, false);
    notePlacedLocked(std::move(hash));
    ++copies_;
}

bool ClipboardManager::copyFromHistory(uint32_t id) {
    std::lock_guard<std::mutex> lock(mutex_);   // or a look in between would take it for the text from before
    if (!history_.copyItemToClipboard(id)) return false;
    if (seen_) notePlacedLocked({});
    return true;
}

bool ClipboardManager::acceptLocalTextLocked(std::string& text, std::string hash, bool isPassword, std::string& outNewText) {
    notePlacedLocked(std::move(hash));
    ++copies_;
    if (isPassword) {
        noteTextNotSent(TextNotSent::Private);
        return false;
    }
    if (isKey(text)) {
        noteTextNotSent(TextNotSent::Key);
        return false;
    }
    history_.addItem(text, false);
    if (text.size() > MAX_CLIPBOARD_TEXT) {
        noteTextNotSent(TextNotSent::TooLong);
        return false;
    }
    outNewText = std::move(text);
    return true;
}

#if defined(_WIN32)
namespace {

template <class T>
struct ComPtr {
    T* p = nullptr;
    ~ComPtr() { if (p) p->Release(); }
    T** put() { return &p; }
    void** putVoid() { return reinterpret_cast<void**>(&p); }
};

// The folder an Explorer window (top-level HWND) is showing, via its active shell view
std::optional<std::filesystem::path> explorerFolderOf(HWND root) {
    ComPtr<IShellWindows> windows;
    if (FAILED(CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_ALL, IID_IShellWindows, windows.putVoid()))) return std::nullopt;
    long count = 0;
    windows.p->get_Count(&count);
    for (long i = 0; i < count; ++i) {
        VARIANT idx;
        VariantInit(&idx);
        idx.vt = VT_I4;
        idx.lVal = i;
        ComPtr<IDispatch> disp;
        if (FAILED(windows.p->Item(idx, disp.put())) || !disp.p) continue;
        ComPtr<IWebBrowserApp> app;
        if (FAILED(disp.p->QueryInterface(IID_IWebBrowserApp, app.putVoid()))) continue;
        SHANDLE_PTR h = 0;
        if (FAILED(app.p->get_HWND(&h)) || reinterpret_cast<HWND>(h) != root) continue;

        ComPtr<IServiceProvider> sp;
        ComPtr<IShellBrowser> browser;
        ComPtr<IShellView> view;
        ComPtr<IFolderView> folderView;
        ComPtr<IPersistFolder2> folder;
        if (FAILED(app.p->QueryInterface(IID_IServiceProvider, sp.putVoid())) ||
            FAILED(sp.p->QueryService(SID_STopLevelBrowser, IID_IShellBrowser, browser.putVoid()))) return std::nullopt;
        // Windows 11 tabs share one top-level window: only the active tab is the first ShellTabWindowClass child
        HWND tab = nullptr;
        const HWND activeTab = FindWindowExW(root, nullptr, L"ShellTabWindowClass", nullptr);
        if (activeTab && SUCCEEDED(browser.p->GetWindow(&tab)) && tab != activeTab) continue;
        if (FAILED(browser.p->QueryActiveShellView(view.put())) ||
            FAILED(view.p->QueryInterface(IID_IFolderView, folderView.putVoid())) ||
            FAILED(folderView.p->GetFolder(IID_IPersistFolder2, folder.putVoid()))) return std::nullopt;
        PIDLIST_ABSOLUTE pidl = nullptr;
        if (FAILED(folder.p->GetCurFolder(&pidl)) || !pidl) return std::nullopt;
        wchar_t path[MAX_PATH] = {};
        const bool ok = SHGetPathFromIDListW(pidl, path) != FALSE;   // false for virtual folders (This PC, Network...)
        CoTaskMemFree(pidl);
        if (!ok) return std::nullopt;
        return std::filesystem::path(path);
    }
    return std::nullopt;
}

std::optional<std::filesystem::path> lookupDropFolder(int x, int y) {
    const HWND hit = WindowFromPoint(POINT{ x, y });
    const HWND root = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
    if (!root) return std::nullopt;
    wchar_t cls[64] = {};
    GetClassNameW(root, cls, 64);
    const bool onDesktop = wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0;
    if (!onDesktop && wcscmp(cls, L"CabinetWClass") != 0) return std::nullopt;

    const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    std::optional<std::filesystem::path> result;
    if (onDesktop) {
        PWSTR desk = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk)) && desk) result = std::filesystem::path(desk);
        CoTaskMemFree(desk);
    } else {
        result = explorerFolderOf(root);
    }
    if (SUCCEEDED(co)) CoUninitialize();
    return result;
}

} // namespace

std::optional<std::filesystem::path> resolveDropFolder(int screenX, int screenY) {
    // A hung Explorer must not hold the session thread: the lookup runs detached and is abandoned after 1 s
    auto prom = std::make_shared<std::promise<std::optional<std::filesystem::path>>>();
    auto fut = prom->get_future();
    std::thread([prom, screenX, screenY] { prom->set_value(lookupDropFolder(screenX, screenY)); }).detach();
    if (fut.wait_for(std::chrono::milliseconds(1000)) != std::future_status::ready) return std::nullopt;
    return fut.get();
}
#endif

// ---------------- FileTransferManager ----------------

static constexpr const char* kDefaultReceivedFolder = "CppDesk_Received";

std::string FileTransferManager::defaultReceiveDirectory() {
    std::filesystem::path dl;
#if defined(_WIN32)
    // Wide API: the ANSI one returns bytes std::filesystem (UTF-8 here) cannot decode when the profile name is not ASCII
    PWSTR profileDir = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profileDir)) && profileDir) {
        dl = std::filesystem::path(profileDir) / "Downloads" / kDefaultReceivedFolder;
    }
    CoTaskMemFree(profileDir);
#else
    const char* home = std::getenv("HOME");
    if (home) {
        dl = std::filesystem::path(home) / "Downloads" / kDefaultReceivedFolder;
    }
#endif
    if (dl.empty()) {
        dl = kDefaultReceivedFolder;
    }
    return dl.string();
}

FileTransferManager::FileTransferManager() {
    receiveDir_ = defaultReceiveDirectory();
    std::error_code ec;
    std::filesystem::create_directories(receiveDir_, ec);
}

FileTransferManager::~FileTransferManager() {
    abortActiveTransfers();
}

void FileTransferManager::setReceiveDirectory(const std::string& dirPath) {
    std::lock_guard<std::mutex> lock(mutex_);
    receiveDir_ = dirPath;
    std::error_code ec;
    std::filesystem::create_directories(receiveDir_, ec);
}

std::string FileTransferManager::receiveDirectory() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return receiveDir_;
}

void FileTransferManager::pushItemLocked(FileTransferItem item) {
    items_.insert(items_.begin(), std::move(item));
    // The oldest finished row goes; one still in progress stays, or its failure would never be seen.
    while (items_.size() > 150) {
        auto it = std::find_if(items_.rbegin(), items_.rend() - 1, [](const FileTransferItem& i) {
            return i.status != TransferStatus::InProgress;
        });
        if (it == items_.rend() - 1) break;
        items_.erase(std::next(it).base());
    }
}

void FileTransferManager::openReceiveDirectoryInExplorer() const {
    std::string dir = receiveDirectory();
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
#if defined(_WIN32)
    ShellExecuteW(nullptr, L"open", std::filesystem::path(dir).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#elif defined(__APPLE__)
    cppdesk::spawn::detached({"open", dir});
#else
    cppdesk::spawn::detached({"xdg-open", dir});
#endif
}

// Files offered but not finished, per session. Below the receiver's limit of 10, which a v1.0 receiver enforces silently.
static constexpr int kMaxOfferedFiles = 4;
static constexpr size_t kMaxQueuedFiles = 10000;

// A v1.0 peer numbers its transfers from 1 and matches a cancel on the number alone, so ours must never equal its own.
static uint32_t transferIdBase(SessionTarget session) {
    switch (session) {
        case SessionTarget::Viewer: return 0x40000000u;
        case SessionTarget::Host:   return 0x80000000u;
        default:                    return 0;
    }
}

bool FileTransferManager::openOutgoing(ActiveOutgoing& out) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(out.path, ec)) return false;
    out.totalBytes = std::filesystem::file_size(out.path, ec);
    if (ec || out.totalBytes > MAX_TRANSFER_FILE_BYTES) return false;
    out.hasher = std::make_unique<IncrementalSha256>();
    if (!out.hasher->ok()) return false;
    out.stream.open(out.path, std::ios::binary);
    return out.stream.is_open();
}

std::vector<uint8_t> FileTransferManager::offerPacket(const ActiveOutgoing& out) {
    ByteWriter w;
    w.writeU32(out.transferId);
    w.writeU64(out.totalBytes);
    w.writeString(out.fileName);
    w.writeU8(static_cast<uint8_t>(out.targetHint));
    w.writeF32(out.dropNx);
    w.writeF32(out.dropNy);
    return w.takeBuffer();
}

uint32_t FileTransferManager::startOutgoingFile(const std::string& filePath, const SendPacketFn& sendPacket,
                                               FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget session) {
    return startOutgoingFile(std::filesystem::path(filePath), sendPacket, targetHint, dropNx, dropNy, session);
}

uint32_t FileTransferManager::startOutgoingFile(const std::filesystem::path& p, const SendPacketFn& sendPacket,
                                               FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget session) {
    std::error_code ec;
    if (!std::filesystem::exists(p, ec) || !std::filesystem::is_regular_file(p, ec)) {
        return 0;
    }

    // string() can throw for names the ANSI code page cannot represent; fall back to UTF-8 rather than unwinding the session thread.
    auto narrow = [](const std::filesystem::path& x) {
        try {
            return x.string();
        } catch (...) {
            auto u = x.u8string();
            return std::string(reinterpret_cast<const char*>(u.data()), u.size());
        }
    };

    auto out = std::make_unique<ActiveOutgoing>();
    out->session = session;
    out->targetHint = targetHint;
    out->dropNx = dropNx;
    out->dropNy = dropNy;
    out->path = p;
    out->fileName = sanitizeFilename(narrow(p.filename()));
    out->startTimeMs = currentTimeMs();
    out->lastSampleTimeMs = out->startTimeMs;
    const bool opened = openOutgoing(*out);

    uint32_t tid = 0;
    std::vector<uint8_t> offer;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const bool queueFull = outgoingQueue_.size() >= kMaxQueuedFiles;
        tid = transferIdBase(session) | nextTransferId_++;
        out->transferId = tid;

        FileTransferItem item;
        item.transferId = tid;
        item.session = session;
        item.fileName = out->fileName;
        item.savedPath = narrow(p);
        item.totalBytes = out->totalBytes;
        item.transferredBytes = 0;
        item.isOutgoing = true;
        item.status = (opened && !queueFull) ? TransferStatus::InProgress : TransferStatus::Failed;
        item.statusText = !opened ? "Failed (unreadable or over 2 GB)" : queueFull ? "Failed (too many files waiting)" : "Sending (0%)";
        item.startTimeMs = out->startTimeMs;
        item.speedBps = 0.0;
        item.etaSeconds = -1.0;
        pushItemLocked(std::move(item));
        if (!opened || queueFull) return 0;

        const auto offered = std::count_if(outgoingQueue_.begin(), outgoingQueue_.end(), [&](const auto& o) {
            return o->offered && o->session == session;
        });
        if (!sendPacket || offered >= kMaxOfferedFiles) {
            out->stream.close();   // reopened and offered at the front of the queue
            out->hasher.reset();
            outgoingQueue_.push_back(std::move(out));
            return tid;
        }
        out->offered = true;
        offer = offerPacket(*out);
    }

    // Queued only after the offer has gone out: the session thread must not send a chunk before it.
    const bool sent = sendPacket(PacketType::FILE_OFFER, offer);
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& item : items_) {
        if (item.transferId == tid && item.isOutgoing) {
            if (!sent) {
                item.status = TransferStatus::Failed;
                item.statusText = "Failed (couldn't send)";
            } else if (item.status == TransferStatus::InProgress) {   // not refused, cancelled or aborted meanwhile
                outgoingQueue_.push_back(std::move(out));
            }
            break;
        }
    }
    return sent ? tid : 0;
}

int FileTransferManager::startOutgoingPath(const std::string& path, const SendPacketFn& sendPacket,
                                          FileOfferTarget targetHint, float dropNx, float dropNy, SessionTarget session) {
    std::filesystem::path p(path);
    std::error_code ec;
    if (!std::filesystem::exists(p, ec)) {
        return 0;
    }

    if (std::filesystem::is_directory(p, ec)) {
        int queued = 0;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(p, std::filesystem::directory_options::skip_permission_denied, ec)) {
            if (entry.is_regular_file(ec)) {
                if (startOutgoingFile(entry.path().string(), sendPacket, targetHint, dropNx, dropNy, session) > 0) {
                    ++queued;
                }
            }
        }
        return queued;
    }

    if (std::filesystem::is_regular_file(p, ec)) {
        return (startOutgoingFile(path, sendPacket, targetHint, dropNx, dropNy, session) > 0) ? 1 : 0;
    }

    return 0;
}

bool FileTransferManager::pumpOutgoingChunks(const SendPacketFn& sendPacket, int maxChunks, SessionTarget session) {
    if (!sendPacket) return false;
    bool didWork = false;

    std::vector<uint32_t> cancels;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(cancelsToSend_, [&](const auto& c) {
            if (c.first != session) return false;
            cancels.push_back(c.second);
            return true;
        });
    }
    for (uint32_t id : cancels) {
        ByteWriter w;
        w.writeU32(id);
        sendPacket(PacketType::FILE_CANCEL, w.buffer());
        didWork = true;
    }

    for (int i = 0; i < maxChunks; ++i) {
        uint32_t tid = 0;
        uint64_t offset = 0;
        std::vector<uint8_t> chunkBuf;
        std::vector<uint8_t> offer;
        bool finished = false;
        bool failed = false;
        std::string failReason;
        std::string finalShaHex;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            const auto front = std::find_if(outgoingQueue_.begin(), outgoingQueue_.end(), [&](const auto& o) {
                return o->session == session;
            });
            if (front == outgoingQueue_.end()) break;

            auto& active = *front;
            tid = active->transferId;
            offset = active->offset;

            if (!active->offered) {
                if (openOutgoing(*active)) {
                    active->offered = true;
                    active->startTimeMs = currentTimeMs();
                    active->lastSampleTimeMs = active->startTimeMs;
                    offer = offerPacket(*active);
                    for (auto& item : items_) {
                        if (item.transferId == tid && item.isOutgoing) {
                            item.totalBytes = active->totalBytes;
                            item.startTimeMs = active->startTimeMs;
                            break;
                        }
                    }
                } else {
                    failed = true;
                    failReason = "Failed (unreadable or over 2 GB)";
                }
            }

            if (!failed && active->offset < active->totalBytes) {
                if (!active->stream.good()) {
                    failed = true;
                    failReason = "Failed (couldn't read the file)";
                } else {
                    size_t toRead = static_cast<size_t>(
                        std::min<uint64_t>(FILE_CHUNK_SIZE, active->totalBytes - active->offset)
                    );
                    chunkBuf.resize(toRead);
                    active->stream.read(reinterpret_cast<char*>(chunkBuf.data()), static_cast<std::streamsize>(toRead));
                    std::streamsize got = active->stream.gcount();
                    if (got > 0) {
                        chunkBuf.resize(static_cast<size_t>(got));
                        if (active->hasher && !active->hasher->update(chunkBuf.data(), chunkBuf.size())) {
                            failed = true;
                            failReason = "Failed (couldn't check the file)";
                            chunkBuf.clear();
                        } else {
                            active->offset += static_cast<uint64_t>(got);
                        }
                    } else {
                        // Premature EOF or I/O failure before totalBytes
                        failed = true;
                        failReason = "Failed (couldn't read the file)";
                        chunkBuf.clear();
                    }
                }
            }

            if (!failed && active->offset >= active->totalBytes) {
                finished = true;
            }

            if (finished) {
                if (active->hasher) {
                    finalShaHex = active->hasher->finishHex();
                }
                if (finalShaHex.empty()) {
                    finished = false;
                    failed = true;
                    failReason = "Failed (couldn't check the file)";
                }
            }

            uint64_t nowMs = currentTimeMs();
            uint64_t elapsedSampleMs = nowMs - active->lastSampleTimeMs;
            if (elapsedSampleMs >= 200) {
                double dt = static_cast<double>(elapsedSampleMs) / 1000.0;
                double instantSpeed = static_cast<double>(active->offset - active->lastSampleBytes) / dt;
                active->emaSpeedBps = (active->emaSpeedBps <= 0.0)
                    ? instantSpeed
                    : (0.25 * instantSpeed + 0.75 * active->emaSpeedBps);
                active->lastSampleTimeMs = nowMs;
                active->lastSampleBytes = active->offset;
            }

            for (auto& item : items_) {
                if (item.transferId == tid && item.isOutgoing) {
                    item.transferredBytes = active->offset;
                    item.speedBps = active->emaSpeedBps;
                    if (active->emaSpeedBps > 1024.0 && item.totalBytes > item.transferredBytes) {
                        item.etaSeconds = static_cast<double>(item.totalBytes - item.transferredBytes) / active->emaSpeedBps;
                    } else {
                        item.etaSeconds = -1.0;
                    }
                    if (failed) {
                        item.status = TransferStatus::Failed;
                        item.statusText = failReason;
                        item.speedBps = 0.0;
                        item.etaSeconds = -1.0;
                    } else if (finished) {
                        item.status = TransferStatus::Completed;
                        item.sha256Hex = finalShaHex;
                        item.speedBps = 0.0;
                        item.etaSeconds = -1.0;
                        uint64_t totalElapsedMs = nowMs - item.startTimeMs;
                        if (totalElapsedMs > 0) {
                            item.avgSpeedBps = (static_cast<double>(item.totalBytes) * 1000.0) / static_cast<double>(totalElapsedMs);
                        }
                        item.statusText = "Sent (" + formatBytesSize(item.totalBytes) + ") • " + FileTransferItem::formatSpeed(item.avgSpeedBps);
                    } else {
                        int pct = static_cast<int>(item.progressFraction() * 100.0f);
                        std::string st = "Sending (" + std::to_string(pct) + "%) • " + FileTransferItem::formatSpeed(item.speedBps);
                        if (item.etaSeconds >= 0.0) {
                            st += " • " + FileTransferItem::formatEta(item.etaSeconds);
                        }
                        item.statusText = st;
                    }
                    break;
                }
            }

            if (finished || failed) {
                active->stream.close();
                outgoingQueue_.erase(front);
            }
        }

        auto failSend = [&](uint32_t failedTid) {
            std::lock_guard<std::mutex> lock(mutex_);
            for (auto it = outgoingQueue_.begin(); it != outgoingQueue_.end(); ++it) {
                if ((*it)->transferId == failedTid) {
                    (*it)->stream.close();
                    outgoingQueue_.erase(it);
                    break;
                }
            }
            for (auto& item : items_) {
                if (item.transferId == failedTid && item.isOutgoing) {
                    item.status = TransferStatus::Failed;
                    item.statusText = "Failed (couldn't send)";
                    item.speedBps = 0.0;
                    item.etaSeconds = -1.0;
                    break;
                }
            }
        };

        if (!offer.empty() && !sendPacket(PacketType::FILE_OFFER, offer)) {
            failSend(tid);
            break;
        }

        if (failed) {
            ByteWriter w;
            w.writeU32(tid);
            sendPacket(PacketType::FILE_CANCEL, w.buffer());
            didWork = true;
            continue;
        }

        if (!chunkBuf.empty()) {
            ByteWriter w;
            w.writeU32(tid);
            w.writeU64(offset);
            w.writeU32(static_cast<uint32_t>(chunkBuf.size()));
            w.writeBytes(chunkBuf.data(), chunkBuf.size());
            if (!sendPacket(PacketType::FILE_CHUNK, w.buffer())) {
                failSend(tid);
                break;
            }
            didWork = true;
        }

        if (finished) {
            ByteWriter w;
            w.writeU32(tid);
            w.writeString(finalShaHex);
            if (!sendPacket(PacketType::FILE_COMPLETE, w.buffer())) {
                failSend(tid);
                break;
            }
            didWork = true;
        }
    }
    return didWork;
}

bool FileTransferManager::cancelTransfer(uint32_t transferId, const SendPacketFn& sendPacket, SessionTarget session) {
    bool found = false;
    bool outgoing = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto it = outgoingQueue_.begin(); it != outgoingQueue_.end(); ++it) {
            if ((*it)->transferId == transferId && (*it)->session == session) {
                (*it)->stream.close();
                outgoingQueue_.erase(it);
                found = true;
                break;
            }
        }
        for (auto it = incomingStreams_.begin(); it != incomingStreams_.end(); ++it) {
            if ((*it)->transferId == transferId && (*it)->session == session) {
                (*it)->stream.close();
                std::error_code ec;
                std::filesystem::remove((*it)->partPath, ec);
                incomingStreams_.erase(it);
                found = true;
                break;
            }
        }
        for (auto& item : items_) {
            if (item.transferId == transferId && item.session == session && item.status == TransferStatus::InProgress) {
                item.status = TransferStatus::Cancelled;
                item.statusText = "Cancelled";
                item.speedBps = 0.0;
                item.etaSeconds = -1.0;
                found = true;
                outgoing = item.isOutgoing;
                break;
            }
        }
        if (outgoing && sendPacket) cancelsToSend_.emplace_back(session, transferId);
    }
    if (found && !outgoing && sendPacket) {
        ByteWriter w;
        w.writeU32(transferId);
        sendPacket(PacketType::FILE_CANCEL, w.buffer());
    }
    return found;
}

void FileTransferManager::abortActiveTransfers(SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto ending = [&](SessionTarget s) { return session == SessionTarget::Auto || s == session; };
    std::erase_if(outgoingQueue_, [&](const auto& out) { return ending(out->session); });
    std::erase_if(cancelsToSend_, [&](const auto& c) { return ending(c.first); });
    std::erase_if(incomingStreams_, [&](const auto& inc) {
        if (!ending(inc->session)) return false;
        inc->stream.close();
        std::error_code ec;
        std::filesystem::remove(inc->partPath, ec);
        return true;
    });

    for (auto& item : items_) {
        if (item.status == TransferStatus::InProgress && ending(item.session)) {
            item.status = TransferStatus::Cancelled;
            item.statusText = "Interrupted";
            item.speedBps = 0.0;
            item.etaSeconds = -1.0;
        }
    }
}

void FileTransferManager::sendRefusal(uint32_t transferId, const SendPacketFn& sendPacket) {
    if (!sendPacket) return;
    ByteWriter w;
    w.writeU32(transferId);
    w.writeU8(1);   // refused, not cancelled by the user; v1.0 reads only the id
    sendPacket(PacketType::FILE_CANCEL, w.buffer());
}

void FileTransferManager::handleFileOffer(uint32_t transferId, uint64_t totalBytes, const std::string& fileName,
                                         const std::filesystem::path& dropFolder, const SendPacketFn& sendPacket,
                                         SessionTarget session) {
    if (!acceptOffer(transferId, totalBytes, fileName, dropFolder, session)) sendRefusal(transferId, sendPacket);
}

void FileTransferManager::handleFileChunk(uint32_t transferId, uint64_t offset, const uint8_t* chunkData, size_t chunkLen,
                                         const SendPacketFn& sendPacket, SessionTarget session) {
    if (!acceptChunk(transferId, offset, chunkData, chunkLen, session)) sendRefusal(transferId, sendPacket);
}

void FileTransferManager::handleFileComplete(uint32_t transferId, const std::string& sha256Hex,
                                            const SendPacketFn& sendPacket, SessionTarget session) {
    if (!acceptComplete(transferId, sha256Hex, session)) sendRefusal(transferId, sendPacket);
}

// Free against existing files, .part files and the files still arriving
std::optional<std::filesystem::path> FileTransferManager::freePathLocked(const std::filesystem::path& wanted) const {
    auto isPathTaken = [&](const std::filesystem::path& cand) -> bool {
        std::string candStr = cand.string();
        std::string candPart = candStr + ".part";
        std::error_code checkEc;
        if (std::filesystem::exists(cand, checkEc) || std::filesystem::exists(candPart, checkEc)) {
            return true;
        }
        for (const auto& active : incomingStreams_) {
            if (active->savePath == candStr || active->partPath == candPart) {
                return true;
            }
        }
        return false;
    };

    if (!isPathTaken(wanted)) return wanted;
    std::string stem = wanted.stem().string();
    std::string ext = wanted.extension().string();
    for (int n = 1; n < 1000; ++n) {
        auto candidate = wanted.parent_path() / (stem + " (" + std::to_string(n) + ")" + ext);
        if (!isPathTaken(candidate)) return candidate;
    }
    return std::nullopt;
}

bool FileTransferManager::acceptOffer(uint32_t transferId, uint64_t totalBytes, const std::string& fileName,
                                     const std::filesystem::path& dropFolder, SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::error_code ec;

    std::string baseDir = receiveDir_;
    // Only a folder we can actually create a file in is used (not C:\ or Program Files on a non-elevated host)
    auto canWriteIn = [&](const std::filesystem::path& dir) {
        const auto probe = dir / ".cppdesk_write_test";
        const bool existed = std::filesystem::exists(probe, ec);
        bool ok = false;
        { std::ofstream f(probe, std::ios::app); ok = f.is_open(); }
        if (!existed) std::filesystem::remove(probe, ec);
        return ok;
    };
    if (!dropFolder.empty() && std::filesystem::is_directory(dropFolder, ec) && canWriteIn(dropFolder)) {
        baseDir = dropFolder.string();
    } else {
        std::filesystem::create_directories(baseDir, ec);
    }

    std::string cleanName = sanitizeFilename(fileName);
    std::filesystem::path targetPath = std::filesystem::path(baseDir) / cleanName;

    // Reject duplicate active transferId
    for (const auto& existing : incomingStreams_) {
        if (existing->transferId == transferId && existing->session == session) {
            return true;   // the first offer stands
        }
    }

    // Verify file size limit and available disk space
    constexpr uint64_t kDiskReserveBytes = 16ULL * 1024 * 1024;
    bool spaceOk = (totalBytes <= MAX_TRANSFER_FILE_BYTES);
    if (spaceOk) {
        auto spaceInfo = std::filesystem::space(baseDir, ec);
        if (!ec && (spaceInfo.available == 0 ||
                    totalBytes > spaceInfo.available ||
                    spaceInfo.available - totalBytes < kDiskReserveBytes)) {
            spaceOk = false;
        }
    }

    if (!spaceOk) {
        FileTransferItem item;
        item.transferId = transferId;
        item.session = session;
        item.fileName = cleanName;
        item.totalBytes = totalBytes;
        item.isOutgoing = false;
        item.status = TransferStatus::Failed;
        item.statusText = "Rejected (too large or not enough disk space)";
        pushItemLocked(std::move(item));
        return false;
    }

    if (incomingStreams_.size() >= 10) {
        FileTransferItem item;
        item.transferId = transferId;
        item.session = session;
        item.fileName = cleanName;
        item.totalBytes = totalBytes;
        item.isOutgoing = false;
        item.status = TransferStatus::Failed;
        item.statusText = "Rejected (too many files waiting)";
        pushItemLocked(std::move(item));
        return false;
    }

    const auto freePath = freePathLocked(targetPath);
    if (freePath) targetPath = *freePath;
    if (!freePath) {
        FileTransferItem item;
        item.transferId = transferId;
        item.session = session;
        item.fileName = cleanName;
        item.totalBytes = totalBytes;
        item.isOutgoing = false;
        item.status = TransferStatus::Failed;
        item.statusText = "Rejected (file name already in use)";
        pushItemLocked(std::move(item));
        return false;
    }

    std::string partPathStr = targetPath.string() + ".part";
    auto inc = std::make_unique<ActiveIncoming>();
    inc->transferId = transferId;
    inc->session = session;
    inc->fileName = targetPath.filename().string();
    inc->partPath = partPathStr;
    inc->savePath = targetPath.string();
    inc->totalBytes = totalBytes;
    inc->receivedBytes = 0;
    inc->startTimeMs = currentTimeMs();
    inc->lastSampleTimeMs = inc->startTimeMs;
    inc->lastSampleBytes = 0;
    inc->emaSpeedBps = 0.0;
    inc->hasher = std::make_unique<IncrementalSha256>();
    bool hasherOk = inc->hasher && inc->hasher->ok();
    if (hasherOk) {
        // a path, not the string: open(const char*) reads the ANSI code page, so a non-ASCII folder fails there
        inc->stream.open(std::filesystem::path(partPathStr), std::ios::binary | std::ios::trunc);
    }

    FileTransferItem item;
    item.transferId = transferId;
    item.session = session;
    item.fileName = inc->fileName;
    item.savedPath = inc->savePath;
    item.totalBytes = totalBytes;
    item.transferredBytes = 0;
    item.isOutgoing = false;
    item.startTimeMs = inc->startTimeMs;
    item.speedBps = 0.0;
    item.etaSeconds = -1.0;
    if (hasherOk && inc->stream.is_open()) {
        item.status = TransferStatus::InProgress;
        item.statusText = (totalBytes == 0) ? "Receiving (0 B)" : "Receiving (0%)";
        incomingStreams_.push_back(std::move(inc));
    } else {
        item.status = TransferStatus::Failed;
        item.statusText = hasherOk ? "Failed (couldn't write the file)" : "Failed (couldn't check the file)";
    }
    const bool accepted = item.status == TransferStatus::InProgress;
    pushItemLocked(std::move(item));
    return accepted;
}

bool FileTransferManager::acceptChunk(uint32_t transferId, uint64_t offset, const uint8_t* chunkData, size_t chunkLen,
                                     SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = incomingStreams_.begin(); it != incomingStreams_.end(); ++it) {
        auto& inc = *it;
        if (inc->transferId == transferId && inc->session == session) {
            if (chunkLen == 0 || inc->receivedBytes + chunkLen > inc->totalBytes || offset != inc->receivedBytes) {
                if (inc->stream.is_open()) inc->stream.close();
                std::error_code ec;
                std::filesystem::remove(inc->partPath, ec);
                for (auto& item : items_) {
                    if (item.transferId == transferId && item.session == session && !item.isOutgoing) {
                        item.status = TransferStatus::Failed;
                        item.statusText = "Stopped (unexpected data received)";
                        break;
                    }
                }
                incomingStreams_.erase(it);
                return false;
            }

            if (inc->stream.is_open()) {
                inc->stream.write(reinterpret_cast<const char*>(chunkData), static_cast<std::streamsize>(chunkLen));
                if (!inc->stream.good()) {
                    inc->stream.close();
                    std::error_code ec;
                    std::filesystem::remove(inc->partPath, ec);
                    for (auto& item : items_) {
                        if (item.transferId == transferId && item.session == session && !item.isOutgoing) {
                            item.status = TransferStatus::Failed;
                            item.statusText = "Stopped (couldn't write the file)";
                            break;
                        }
                    }
                    incomingStreams_.erase(it);
                    return false;
                }
                if (inc->hasher && !inc->hasher->update(chunkData, chunkLen)) {
                    inc->stream.close();
                    std::error_code ec;
                    std::filesystem::remove(inc->partPath, ec);
                    for (auto& item : items_) {
                        if (item.transferId == transferId && item.session == session && !item.isOutgoing) {
                            item.status = TransferStatus::Failed;
                            item.statusText = "Stopped (couldn't check the file)";
                            break;
                        }
                    }
                    incomingStreams_.erase(it);
                    return false;
                }
                inc->receivedBytes += chunkLen;
            }

            uint64_t nowMs = currentTimeMs();
            uint64_t elapsedSampleMs = nowMs - inc->lastSampleTimeMs;
            if (elapsedSampleMs >= 200) {
                double dt = static_cast<double>(elapsedSampleMs) / 1000.0;
                double instantSpeed = static_cast<double>(inc->receivedBytes - inc->lastSampleBytes) / dt;
                inc->emaSpeedBps = (inc->emaSpeedBps <= 0.0)
                    ? instantSpeed
                    : (0.25 * instantSpeed + 0.75 * inc->emaSpeedBps);
                inc->lastSampleTimeMs = nowMs;
                inc->lastSampleBytes = inc->receivedBytes;
            }

            for (auto& item : items_) {
                if (item.transferId == transferId && item.session == session && !item.isOutgoing) {
                    item.transferredBytes = inc->receivedBytes;
                    item.speedBps = inc->emaSpeedBps;
                    if (inc->emaSpeedBps > 1024.0 && item.totalBytes > item.transferredBytes) {
                        item.etaSeconds = static_cast<double>(item.totalBytes - item.transferredBytes) / inc->emaSpeedBps;
                    } else {
                        item.etaSeconds = -1.0;
                    }
                    int pct = static_cast<int>(item.progressFraction() * 100.0f);
                    std::string st = "Receiving (" + std::to_string(pct) + "%) • " + FileTransferItem::formatSpeed(item.speedBps);
                    if (item.etaSeconds >= 0.0) {
                        st += " • " + FileTransferItem::formatEta(item.etaSeconds);
                    }
                    item.statusText = st;
                    break;
                }
            }
            break;
        }
    }
    return true;
}

bool FileTransferManager::acceptComplete(uint32_t transferId, const std::string& sha256Hex, SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string computedSha;
    std::string partPath;
    std::string finalPath;
    uint64_t receivedBytes = 0;
    uint64_t totalBytes = 0;
    bool foundStream = false;
    bool written = false;

    for (auto it = incomingStreams_.begin(); it != incomingStreams_.end(); ++it) {
        if ((*it)->transferId == transferId && (*it)->session == session) {
            (*it)->stream.flush();
            (*it)->stream.close();
            written = (*it)->stream.good();   // the last bytes leave the buffer only now, and the disk may be full
            if ((*it)->hasher) {
                computedSha = (*it)->hasher->finishHex();
            }
            partPath = (*it)->partPath;
            finalPath = (*it)->savePath;
            receivedBytes = (*it)->receivedBytes;
            totalBytes = (*it)->totalBytes;
            foundStream = true;
            incomingStreams_.erase(it);
            break;
        }
    }

    bool bytesComplete = foundStream && (receivedBytes == totalBytes);
    bool hashValid = bytesComplete && !sha256Hex.empty() && !computedSha.empty() && (computedSha == sha256Hex);
    bool renameOk = false;
    std::error_code ec;
    if (foundStream) {
        // The name was free when the file was offered; something may have been saved there since
        for (int attempt = 0; attempt < 3 && hashValid && written && !renameOk; ++attempt) {
            if (std::filesystem::exists(finalPath, ec)) {
                const auto freePath = freePathLocked(finalPath);
                if (!freePath) break;
                finalPath = freePath->string();
            }
#if defined(_WIN32)
            renameOk = MoveFileExW(std::filesystem::path(partPath).c_str(), std::filesystem::path(finalPath).c_str(), 0) != 0;
#else
            std::filesystem::rename(partPath, finalPath, ec);
            renameOk = !ec;
#endif
        }
        if (!renameOk) std::filesystem::remove(partPath, ec);
    }

    uint64_t nowMs = currentTimeMs();
    for (auto& item : items_) {
        if (item.transferId == transferId && item.session == session && !item.isOutgoing) {
            item.speedBps = 0.0;
            item.etaSeconds = -1.0;
            if (hashValid && renameOk) {
                item.transferredBytes = receivedBytes;
                item.savedPath = finalPath;
                item.fileName = std::filesystem::path(finalPath).filename().string();
                item.status = TransferStatus::Completed;
                item.sha256Hex = computedSha;
                uint64_t totalElapsedMs = nowMs - item.startTimeMs;
                if (totalElapsedMs > 0) {
                    item.avgSpeedBps = (static_cast<double>(item.totalBytes) * 1000.0) / static_cast<double>(totalElapsedMs);
                }
                item.statusText = "Verified (" + formatBytesSize(item.totalBytes) + ") • " + FileTransferItem::formatSpeed(item.avgSpeedBps);
            } else if (!bytesComplete) {
                item.status = TransferStatus::Failed;
                item.statusText = "Failed (incomplete transfer)";
            } else if (!hashValid) {
                item.status = TransferStatus::Failed;
                item.statusText = "Failed (file arrived damaged)";
            } else {
                item.status = TransferStatus::Failed;
                item.statusText = "Failed (couldn't save the file)";
            }
            break;
        }
    }
    return !foundStream || renameOk;
}

void FileTransferManager::handleFileCancel(uint32_t transferId, bool refused, SessionTarget session) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = incomingStreams_.begin(); it != incomingStreams_.end(); ++it) {
        if ((*it)->transferId == transferId && (*it)->session == session) {
            (*it)->stream.close();
            std::error_code ec;
            std::filesystem::remove((*it)->partPath, ec);
            incomingStreams_.erase(it);
            break;
        }
    }
    for (auto it = outgoingQueue_.begin(); it != outgoingQueue_.end(); ++it) {
        if ((*it)->transferId == transferId && (*it)->session == session) {
            (*it)->stream.close();
            outgoingQueue_.erase(it);
            break;
        }
    }
    for (auto& item : items_) {
        if (item.transferId == transferId && item.session == session) {
            // A small file can be fully sent, and shown so, before its refusal arrives.
            const bool notTaken = refused && item.isOutgoing;
            item.status = notTaken ? TransferStatus::Failed : TransferStatus::Cancelled;
            item.statusText = notTaken ? "Failed (not accepted by the other desk)" : "Cancelled";
            item.speedBps = 0.0;
            item.etaSeconds = -1.0;
            break;
        }
    }
}

void FileTransferManager::refuseIncoming(SessionTarget session, const SendPacketFn& sendPacket) {
    std::vector<uint32_t> refused;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        std::erase_if(incomingStreams_, [&](const auto& inc) {
            if (inc->session != session) return false;
            inc->stream.close();
            std::error_code ec;
            std::filesystem::remove(inc->partPath, ec);
            refused.push_back(inc->transferId);
            return true;
        });
        for (auto& item : items_) {
            if (item.isOutgoing || item.session != session || item.status != TransferStatus::InProgress) continue;
            item.status = TransferStatus::Failed;
            item.statusText = "Failed (file transfer is off)";
            item.speedBps = 0.0;
            item.etaSeconds = -1.0;
        }
    }
    for (uint32_t id : refused) sendRefusal(id, sendPacket);
}

void FileTransferManager::clearCompleted() {
    std::lock_guard<std::mutex> lock(mutex_);
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [](const FileTransferItem& it) {
            return it.status != TransferStatus::InProgress;
        }),
        items_.end()
    );
}

std::vector<FileTransferItem> FileTransferManager::snapshotTransfers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return items_;
}

bool FileTransferManager::hasActiveTransfers() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& it : items_) {
        if (it.status == TransferStatus::InProgress) {
            return true;
        }
    }
    return !outgoingQueue_.empty() || !incomingStreams_.empty();
}

double FileTransferManager::aggregateActiveBandwidthBps() const {
    std::lock_guard<std::mutex> lock(mutex_);
    double totalBps = 0.0;
    for (const auto& it : items_) {
        if (it.status == TransferStatus::InProgress && it.speedBps > 0.0) {
            totalBps += it.speedBps;
        }
    }
    return totalBps;
}

// ---------------- ClipboardFileTransferManager ----------------

#if !defined(_WIN32)
namespace {

std::filesystem::path privateStagingRoot() {
    auto verifyOrCreate0700 = [](const std::filesystem::path& p) -> bool {
        struct stat st{};
        if (::lstat(p.c_str(), &st) == 0) {
            if (!S_ISDIR(st.st_mode) || S_ISLNK(st.st_mode)) return false;
            if (st.st_uid != geteuid()) return false;
            if ((st.st_mode & 0077) != 0) {
                if (::chmod(p.c_str(), 0700) != 0) return false;
            }
            return true;
        }
        return ::mkdir(p.c_str(), 0700) == 0;
    };

    if (const char* xdg = std::getenv("XDG_RUNTIME_DIR"); xdg && *xdg) {
        std::filesystem::path p = std::filesystem::path(xdg) / "cppdesk_clipboard";
        if (verifyOrCreate0700(p)) return p;
    }
    const char* tmp = std::getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    std::filesystem::path perUser = std::filesystem::path(tmp) / ("cppdesk_clipboard_" + std::to_string(geteuid()));
    if (verifyOrCreate0700(perUser)) return perUser;

    std::string tmpl = std::string(tmp) + "/cppdesk_stgroot_XXXXXX";
    std::vector<char> buf(tmpl.begin(), tmpl.end());
    buf.push_back('\0');
    if (char* created = ::mkdtemp(buf.data())) {
        return std::filesystem::path(created);
    }
    return {};
}

} // namespace
#endif

ClipboardFileTransferManager::ClipboardFileTransferManager()
    : state_(std::make_shared<SharedState>()), pausesSeen_(ClipboardManager::pausesEnded()) {
    static std::atomic<uint32_t> instanceCount{0};
    std::error_code ec;
#if defined(_WIN32)
    wchar_t tempPath[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, tempPath);
    const std::wstring root = std::wstring(tempPath) + L"CppDesk_Clipboard\\";
    const std::wstring ownPrefix = L"stg_" + std::to_wstring(GetCurrentProcessId()) + L"_";
    stagingDir_ = root + ownPrefix + std::to_wstring(++instanceCount) + L"\\";
    lastSequenceNumber_ = GetClipboardSequenceNumber();
    try {
        const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
        for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
            if (e.is_symlink(ec)) continue;
            const std::wstring name = e.path().filename().wstring();
            const bool leftover = (name.rfind(L"stg_", 0) == 0 && name.rfind(ownPrefix, 0) != 0) ||
                                  e.path().extension() == ".part";
            if (!leftover) continue;
            const auto written = e.last_write_time(ec);
            if (!ec && written < cutoff) std::filesystem::remove_all(e.path(), ec);
        }
    } catch (...) {}
    std::filesystem::create_directories(stagingDir_, ec);
#else
    const std::filesystem::path root = privateStagingRoot();
    const std::string ownPrefix = "stg_" + std::to_string(getpid()) + "_";
    if (!root.empty()) {
        try {
            const auto cutoff = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
            for (const auto& e : std::filesystem::directory_iterator(root, ec)) {
                if (e.is_symlink(ec)) continue;
                const std::string name = e.path().filename().string();
                const bool leftover = (name.rfind("stg_", 0) == 0 && name.rfind(ownPrefix, 0) != 0) ||
                                      e.path().extension() == ".part";
                if (!leftover) continue;
                const auto written = e.last_write_time(ec);
                if (!ec && written < cutoff) std::filesystem::remove_all(e.path(), ec);
            }
        } catch (...) {}
        std::string tmpl = (root / (ownPrefix + std::to_string(++instanceCount) + "_XXXXXX")).string();
        std::vector<char> buf(tmpl.begin(), tmpl.end());
        buf.push_back('\0');
        if (char* created = ::mkdtemp(buf.data())) {
            std::string dirStr = std::string(created) + "/";
            stagingDir_.assign(dirStr.begin(), dirStr.end());
        }
    }
    lastSequenceNumber_ = 1;
#endif
}

ClipboardFileTransferManager::~ClipboardFileTransferManager() {
    clearOwnOffer();
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->destroyed = true;
        state_->incoming.cancelled = true;
        state_->incoming.inProgress = false;
        state_->asked.clear();
        state_->activeSendFn = nullptr;
        state_->chunkCv.notify_all();
        state_->incoming = {};
        state_->outgoing = {};
    }
    purgeStaging();
    std::error_code ec;
    if (!stagingDir_.empty()) {
        std::filesystem::remove_all(stagingDir_, ec);
    }
}

void ClipboardFileTransferManager::clearOwnOffer() {
    if (!hasActiveOffer_.exchange(false)) return;
    ShellClipboard::clearClipboardIfCurrent(offerGeneration_.load());
}

void ClipboardFileTransferManager::purgeStaging() {
    std::error_code ec;
    if (!stagingDir_.empty() && std::filesystem::exists(stagingDir_, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(stagingDir_, ec)) {
            if (entry.is_symlink(ec)) continue;
            if (entry.path().extension() == ".part") {
                std::filesystem::remove(entry.path(), ec);
            }
        }
    }
}

void ClipboardFileTransferManager::noteSeen(bool newSession) {
    const uint32_t pausesEnded = ClipboardManager::pausesEnded();
    std::vector<VirtualFileEntry> files;
    std::vector<std::wstring> paths;
    bool unread = false;
    ClipboardCopy copy = ClipboardCopy::current();
    ShellClipboard::getLocalClipboardFiles(files, paths, &unread);
#if defined(_WIN32)
    for (int i = 0; i < 2 && copy.now() != ClipboardCopy::Now::Same; ++i) {   // as for text
        copy = ClipboardCopy::current();
        unread = false;
        ShellClipboard::getLocalClipboardFiles(files, paths, &unread);
    }
#endif
    std::lock_guard<std::mutex> lock(state_->mutex);
    lastSequenceNumber_ = static_cast<uint32_t>(copy.number);
    pausesSeen_ = pausesEnded;
    if (!newSession && !seen_ && !unread && paths == state_->outgoing.fullPaths) return;   // offered in this session
    state_->outgoing.manifestHash.clear();   // the files offered before, copied again after these, are a new copy
    seen_ = true;
    seenUnread_ = unread;
    seenSaid_ = 0;
    seenPaths_ = { paths.begin(), paths.end() };
    seenCopy_ = copy;
}

bool ClipboardFileTransferManager::pollLocalClipboardFiles(const SendPacketFn& sendPacket, SessionTarget session, bool byHand) {
    using Now = ClipboardCopy::Now;
    if (!byHand && ClipboardManager::syncPaused()) return false;
    std::unique_lock<std::mutex> lock(state_->mutex);   // both sessions' threads poll
    if (!byHand && ClipboardManager::pausesEnded() != pausesSeen_) {
        lock.unlock();
        noteSeen(false);
        return false;
    }
#if defined(_WIN32)
    uint32_t seq = GetClipboardSequenceNumber();
    if (seq == lastSequenceNumber_ && !seenUnread_ && !byHand) return false;
    lastSequenceNumber_ = seq;
#endif
    // Elsewhere the files are read every poll and the manifest check below drops repeats.
    const bool seen = seen_ && !byHand, seenUnread = seenUnread_;
    const ClipboardCopy seenCopy = seenCopy_;

    std::vector<VirtualFileEntry> files;
    std::vector<std::wstring> fullPaths;
    lock.unlock();
    const Now now = seen ? seenCopy.now() : Now::New;
    if (now == Now::Same && !seenUnread) return false;
    const bool unreadIsThis = seenUnread && seenCopy.mayStillBeThere();
    bool busy = false;
    const bool haveFiles = ShellClipboard::getLocalClipboardFiles(files, fullPaths, &busy);
    if (!byHand && ClipboardManager::syncPaused()) return false;   // again: a pause may have begun before the read
    lock.lock();
    if (!haveFiles) {
        if (busy) {
            lastSequenceNumber_ = 0;   // look again next time, or this copy would never be offered
            return false;
        }
#if defined(_WIN32)
        if (IsClipboardFormatAvailable(CF_HDROP)) return false;   // still files, only unreadable just now
#endif
        state_->outgoing.manifestHash.clear();   // the same files copied again are a new copy
        seen_ = seenUnread_ = false;
        return false;
    }
    if (seen) {
        const std::set<std::wstring> paths(fullPaths.begin(), fullPaths.end());
        if (unreadIsThis) seenPaths_ = paths;
        seenUnread_ = false;
        // By path only, as a file may have grown since. Fewer files are another selection, unless the others are gone from the disk
        const bool old = std::includes(seenPaths_.begin(), seenPaths_.end(), paths.begin(), paths.end()) &&
                         std::none_of(seenPaths_.begin(), seenPaths_.end(), [&paths](const std::wstring& p) {
                             std::error_code ec;
                             return !paths.contains(p) && std::filesystem::is_regular_file(p, ec);
                         });
        if (old && now != Now::New) {
            if (now == Now::Maybe && std::exchange(seenSaid_, paths.size()) != paths.size()) copiedBefore_ = true;
            return false;
        }
    }
    seen_ = seenUnread_ = false;

    uint64_t totalBytes = 0;
    std::string manifest;
    for (size_t i = 0; i < files.size(); ++i) {
        totalBytes += files[i].fileSize;
        manifest += std::to_string(files[i].fileSize) + ":" + wideToUtf8(fullPaths[i]) + ";";
    }

    constexpr uint64_t MAX_CAP = 2ULL * 1024ULL * 1024ULL * 1024ULL; // 2 GB
    if (totalBytes > MAX_CAP) {
        return false;
    }

    if (manifest == state_->outgoing.manifestHash && !byHand) {
        return false;
    }

    state_->outgoing.transferId = ++nextTransferId_;
    state_->outgoing.session = session;
    state_->outgoing.files = files;
    state_->outgoing.fullPaths = fullPaths;
    state_->outgoing.totalBytes = totalBytes;
    state_->outgoing.manifestHash = manifest;

    if (sendPacket) {
        std::vector<uint8_t> pkt;
        serializeClipboardFileList(state_->outgoing.transferId, state_->outgoing.files, pkt);
        sendPacket(PacketType::CLIPBOARD_FILE_LIST, pkt);
    }
    return true;
}

void ClipboardFileTransferManager::handleRemoteFileList(uint32_t transferId, const std::vector<VirtualFileEntry>& files, const SendPacketFn& sendPacket,
                                                       SessionTarget session) {
    if (files.empty()) return;

    constexpr uint64_t MAX_CAP = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    uint64_t totalBytes = 0;
    for (const auto& f : files) {
        if (f.fileSize > MAX_CAP || totalBytes > MAX_CAP - f.fileSize) {
            if (sendPacket) {
                ClipboardFileCancelHeader cancelHdr{ transferId, 2 }; // 2 = size limit exceeded
                std::vector<uint8_t> pkt(sizeof(cancelHdr));
                std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
                sendPacket(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
            }
            return;
        }
        totalBytes += f.fileSize;
    }
    if (totalBytes > MAX_CAP) {
        if (sendPacket) {
            ClipboardFileCancelHeader cancelHdr{ transferId, 2 }; // 2 = size limit exceeded
            std::vector<uint8_t> pkt(sizeof(cancelHdr));
            std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
            sendPacket(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
        }
        return;
    }

    std::vector<VirtualFileEntry> sanitizedFiles = files;
    for (auto& f : sanitizedFiles) {
        std::wstring clean = std::filesystem::path(f.fileName).filename().wstring();
        if (clean.empty() || clean == L"." || clean == L"..") {
            clean = L"received_file_" + std::to_wstring(f.fileIndex) + L".bin";
        }
        for (wchar_t& ch : clean) {
            if (ch == L'<' || ch == L'>' || ch == L':' || ch == L'"' ||
                ch == L'/' || ch == L'\\' || ch == L'|' || ch == L'?' || ch == L'*' ||
                static_cast<uint16_t>(ch) < 32) {
                ch = L'_';
            }
        }
        size_t pos = 0;
        while ((pos = clean.find(L"..", pos)) != std::wstring::npos) {
            clean.replace(pos, 2, L"__");
            pos += 2;
        }
        if (clean.empty()) {
            clean = L"received_file_" + std::to_wstring(f.fileIndex) + L".bin";
        }
        f.fileName = clean;
    }

    uint64_t serial = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        serial = ++state_->lastOfferSerial;
        state_->incoming.offerSerial = serial;
        state_->incoming.session = session;
        state_->incoming.transferId = transferId;
        state_->incoming.files = sanitizedFiles;
        state_->incoming.totalBytes = totalBytes;
        state_->incoming.transferredBytes = 0;
        state_->incoming.currentFileIndex = 0;
        state_->incoming.currentFileName = wideToUtf8(sanitizedFiles[0].fileName);
        state_->incoming.inProgress = false;
        state_->incoming.cancelled = false;
        state_->incoming.startTimeMs = 0;
        state_->incoming.transferRateMBs = 0.0f;
        state_->asked.clear();
        state_->readFile = NO_FILE;
        state_->askAhead = 1;
        state_->fastestMs = std::numeric_limits<uint64_t>::max();
        state_->activeSendFn = sendPacket;
        state_->chunkCv.notify_all();   // a paste of the files this offer replaces ends now
    }

    std::weak_ptr<SharedState> weakState = state_;
    auto reader = [weakState, serial](uint32_t fIndex, uint64_t off, uint32_t len, std::vector<uint8_t>& out) {
        auto st = weakState.lock();
        if (!st) return false;
        return ClipboardFileTransferManager::fetchChunkFromState(*st, serial, fIndex, off, len, out);
    };
    uint64_t generation = 0;
    if (ShellClipboard::setVirtualClipboardFiles(sanitizedFiles, reader, &generation)) {
        offerGeneration_.store(generation);
        hasActiveOffer_.store(true);
    }
}

bool ClipboardFileTransferManager::fetchChunkFromState(SharedState& st, uint64_t offerSerial, uint32_t fileIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& outData) {
    std::unique_lock<std::mutex> lock(st.mutex);
    // A paste started from an earlier offer must not go on with the current offer's files.
    if (st.destroyed || st.incoming.cancelled || st.incoming.offerSerial != offerSerial) return false;

    st.incoming.inProgress = true;
    st.incoming.currentFileIndex = fileIndex;
    if (st.incoming.startTimeMs == 0) {
        st.incoming.startTimeMs = currentTimeMs();
    }
    if (fileIndex >= st.incoming.files.size()) return false;
    st.incoming.currentFileName = wideToUtf8(st.incoming.files[fileIndex].fileName);
    const uint64_t fileSize = st.incoming.files[fileIndex].fileSize;
    const uint64_t end = std::min<uint64_t>(offset + std::min(length, CLIPBOARD_PIECE_BYTES), fileSize);
    if (!st.activeSendFn || offset > fileSize) return false;

    if (fileIndex != st.readFile || offset != st.readOffset) {   // not where the last read ended: nothing asked for so far is of use
        st.asked.clear();
        st.askOffset = offset;
        if (offset != 0) st.askAhead = 1;
    }
    st.readFile = NO_FILE;   // until this read has worked
    outData.clear();
    while (offset < end) {
        std::vector<ClipboardFileRequestHeader> toSend;
        while (st.asked.size() < st.askAhead && st.askOffset < fileSize) {
            ClipboardFileRequestHeader req{};
            req.transferId = st.incoming.transferId;
            req.fileIndex = fileIndex;
            req.offset = st.askOffset;
            req.length = static_cast<uint32_t>(std::min<uint64_t>(CLIPBOARD_PIECE_BYTES, fileSize - st.askOffset));
            st.asked.push_back({ fileIndex, req.offset, req.length, currentTimeMs() });
            st.askOffset += req.length;
            toSend.push_back(req);
        }
        const SendPacketFn sendFn = st.activeSendFn;
        lock.unlock();
        bool sent = true;
        for (const auto& req : toSend) {
            std::vector<uint8_t> pkt(sizeof(req));
            std::memcpy(pkt.data(), &req, sizeof(req));
            sent = sent && sendFn(PacketType::CLIPBOARD_FILE_REQUEST, pkt);
        }
        lock.lock();

        // A cancel, a new offer or a read somewhere else takes the piece away
        const auto waiting = [&] {
            return !st.destroyed && !st.incoming.cancelled && st.incoming.offerSerial == offerSerial && !st.asked.empty() &&
                   st.asked.front().fileIndex == fileIndex && st.asked.front().offset + st.asked.front().used == offset;
        };
        if (sent) {
            st.chunkCv.wait_for(lock, std::chrono::seconds(15), [&] {
                return !waiting() || st.asked.front().completed || st.asked.front().failed;
            });
        }
        if (!waiting()) return false;
        AskedPiece& piece = st.asked.front();
        if (!sent || !piece.completed) {
            st.asked.clear();   // what still arrives of it is no longer expected
            return false;
        }
        const size_t take = static_cast<size_t>(std::min<uint64_t>(end - offset, piece.data.size() - piece.used));
        outData.insert(outData.end(), piece.data.begin() + piece.used, piece.data.begin() + piece.used + take);
        piece.used += static_cast<uint32_t>(take);
        offset += take;
        if (piece.used < piece.data.size()) break;
        const bool whole = piece.data.size() == piece.length;
        st.asked.pop_front();
        if (!whole) {   // the file got shorter over there: the next read asks again from here
            st.asked.clear();
            st.askOffset = offset;
            break;
        }
    }
    st.readFile = fileIndex;
    st.readOffset = offset;
    st.incoming.transferredBytes += outData.size();

    uint64_t nowMs = currentTimeMs();
    uint64_t elapsedMs = nowMs - st.incoming.startTimeMs;
    if (elapsedMs > 200) {
        double sec = static_cast<double>(elapsedMs) / 1000.0;
        double mb = static_cast<double>(st.incoming.transferredBytes) / (1024.0 * 1024.0);
        st.incoming.transferRateMBs = static_cast<float>(mb / sec);
    }

    if (st.incoming.transferredBytes >= st.incoming.totalBytes) {
        st.incoming.inProgress = false;
    }
    return true;
}

bool ClipboardFileTransferManager::fetchChunk(uint32_t fileIndex, uint64_t offset, uint32_t length, std::vector<uint8_t>& outData) {
    uint64_t serial = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        serial = state_->incoming.offerSerial;
    }
    return fetchChunkFromState(*state_, serial, fileIndex, offset, length, outData);
}

void ClipboardFileTransferManager::handleFileRequest(uint32_t transferId, uint32_t fileIndex, uint64_t offset, uint32_t length, const SendPacketFn& sendPacket,
                                                     SessionTarget session) {
    std::wstring path;
    uint64_t expectedFileSize = 0;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (transferId != state_->outgoing.transferId || session != state_->outgoing.session ||
            fileIndex >= state_->outgoing.fullPaths.size() ||
            fileIndex >= state_->outgoing.files.size()) {
            return;
        }
        path = state_->outgoing.fullPaths[fileIndex];
        expectedFileSize = state_->outgoing.files[fileIndex].fileSize;
    }

    if (offset > expectedFileSize ||
        offset > static_cast<uint64_t>(std::numeric_limits<std::streamoff>::max())) {
        if (sendPacket) {
            ClipboardFileCancelHeader cancelHdr{ transferId, 3 }; // 3 = IO/range error
            std::vector<uint8_t> pkt(sizeof(cancelHdr));
            std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
            sendPacket(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
        }
        return;
    }

    std::ifstream file(std::filesystem::path(path), std::ios::binary);
    if (!file.is_open()) {
        if (sendPacket) {
            ClipboardFileCancelHeader cancelHdr{ transferId, 3 }; // 3 = IO error
            std::vector<uint8_t> pkt(sizeof(cancelHdr));
            std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
            sendPacket(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
        }
        return;
    }

    file.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
    uint64_t remaining = expectedFileSize - offset;
    uint32_t readSize = static_cast<uint32_t>(std::min<uint64_t>(std::min<uint32_t>(length, 64 * 1024), remaining));
    std::vector<uint8_t> buf(readSize);
    if (readSize > 0) {
        file.read(reinterpret_cast<char*>(buf.data()), readSize);
        std::streamsize bytesRead = file.gcount();
        if (bytesRead < 0) bytesRead = 0;
        buf.resize(static_cast<size_t>(bytesRead));
    }

    auto digest = CryptoUtils::sha256(buf.data(), buf.size());

    ClipboardFileChunkHeader chunkHdr{};
    chunkHdr.transferId = transferId;
    chunkHdr.fileIndex = fileIndex;
    chunkHdr.offset = offset;
    chunkHdr.dataLength = static_cast<uint32_t>(buf.size());
    std::memcpy(chunkHdr.sha256, digest.data(), 32);

    std::vector<uint8_t> pkt(sizeof(chunkHdr) + buf.size());
    std::memcpy(pkt.data(), &chunkHdr, sizeof(chunkHdr));
    if (!buf.empty()) {
        std::memcpy(pkt.data() + sizeof(chunkHdr), buf.data(), buf.size());
    }
    if (sendPacket) {
        sendPacket(PacketType::CLIPBOARD_FILE_CHUNK, pkt);
    }
}

void ClipboardFileTransferManager::refuseRequest(uint32_t transferId, const SendPacketFn& sendPacket) {
    ClipboardFileCancelHeader cancelHdr{ transferId, 1 };
    std::vector<uint8_t> pkt(sizeof(cancelHdr));
    std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
    sendPacket(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
}

void ClipboardFileTransferManager::handleFileChunk(uint32_t transferId, uint32_t fileIndex, uint64_t offset, const uint8_t* data, size_t len, const uint8_t sha256[32],
                                                   SessionTarget session) {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->destroyed || transferId != state_->incoming.transferId || session != state_->incoming.session || state_->incoming.cancelled) {
        return;
    }

    // Only accept a piece that was asked for and has not come yet, within declared file bounds.
    const auto piece = std::find_if(state_->asked.begin(), state_->asked.end(), [&](const AskedPiece& p) {
        return p.fileIndex == fileIndex && p.offset == offset && !p.completed && !p.failed;
    });
    if (piece == state_->asked.end()) return;

    if (fileIndex >= state_->incoming.files.size() ||
        len > piece->length ||
        offset > state_->incoming.files[fileIndex].fileSize ||
        len > state_->incoming.files[fileIndex].fileSize - offset ||
        (len > 0 && !data)) {
        piece->failed = true;
        state_->chunkCv.notify_all();
        return;
    }

    auto digest = CryptoUtils::sha256(data, len);
    if (std::memcmp(digest.data(), sha256, 32) != 0) {
        piece->failed = true;
        state_->chunkCv.notify_all();
        return;
    }

    // Ask further ahead only while that does not make the pieces late: on a slow link they would hold up the picture
    const uint64_t tookMs = currentTimeMs() - piece->askedMs;
    state_->fastestMs = std::min(state_->fastestMs, tookMs);
    if (tookMs <= state_->fastestMs + 20) state_->askAhead = std::min(state_->askAhead + 1, MAX_ASK_AHEAD);
    else if (state_->askAhead > 1) --state_->askAhead;
    else state_->fastestMs = tookMs;   // asked alone, so this is what the link needs now

    piece->data.assign(data, data + len);
    piece->completed = true;
    state_->chunkCv.notify_all();
}

void ClipboardFileTransferManager::handleFileCancel(uint32_t transferId, uint32_t /*reasonCode*/, SessionTarget session) {
    bool shouldClear = false;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        if (state_->incoming.transferId == transferId && state_->incoming.session == session) {
            state_->incoming.cancelled = true;
            state_->incoming.inProgress = false;
            state_->asked.clear();
            state_->chunkCv.notify_all();
            purgeStaging();
            shouldClear = true;
        }
    }
    if (shouldClear) {
        clearOwnOffer();
    }
}

void ClipboardFileTransferManager::cancelActiveTransfer(const SendPacketFn& sendPacket) {
    uint32_t tId = 0;
    SendPacketFn sendFn;
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        state_->incoming.cancelled = true;
        state_->incoming.inProgress = false;
        state_->asked.clear();
        tId = state_->incoming.transferId;
        sendFn = sendPacket ? sendPacket : state_->activeSendFn;
        state_->chunkCv.notify_all();
        purgeStaging();
    }
    clearOwnOffer();

    if (sendFn && tId > 0) {
        ClipboardFileCancelHeader cancelHdr{ tId, 1 }; // 1 = user cancelled
        std::vector<uint8_t> pkt(sizeof(cancelHdr));
        std::memcpy(pkt.data(), &cancelHdr, sizeof(cancelHdr));
        sendFn(PacketType::CLIPBOARD_FILE_CANCEL, pkt);
    }
}

void ClipboardFileTransferManager::reset(SessionTarget session) {
    {
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto ending = [&](SessionTarget s) { return session == SessionTarget::Auto || s == session; };
        if (ending(state_->outgoing.session)) state_->outgoing = {};
        if (!ending(state_->incoming.session)) return;
        state_->asked.clear();
        state_->chunkCv.notify_all();
        purgeStaging();
        state_->incoming = {};
        state_->activeSendFn = nullptr;
    }
    clearOwnOffer();   // last: a paste waiting for a chunk holds the clipboard thread until the lines above end it
}

bool ClipboardFileTransferManager::isTransferActive() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.inProgress && !state_->incoming.cancelled;
}

std::string ClipboardFileTransferManager::activeFileName() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.currentFileName;
}

float ClipboardFileTransferManager::activeProgressFraction() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    if (state_->incoming.totalBytes == 0) return 0.0f;
    float frac = static_cast<float>(static_cast<double>(state_->incoming.transferredBytes) / static_cast<double>(state_->incoming.totalBytes));
    return std::clamp(frac, 0.0f, 1.0f);
}

float ClipboardFileTransferManager::activeTransferRateMBs() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.transferRateMBs;
}

uint64_t ClipboardFileTransferManager::activeTransferredBytes() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.transferredBytes;
}

uint64_t ClipboardFileTransferManager::activeTotalBytes() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.totalBytes;
}

uint32_t ClipboardFileTransferManager::activeTransferId() const {
    std::lock_guard<std::mutex> lock(state_->mutex);
    return state_->incoming.transferId;
}

} // namespace cppdesk
