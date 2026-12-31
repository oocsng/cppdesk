#include "privacy_cloak_manager.hpp"
#if defined(_WIN32)
#include <dwmapi.h>
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#endif
#include <cwctype>
#include <algorithm>
#include <condition_variable>
#include <map>
#include <sstream>
#include <thread>

namespace cppdesk {

namespace {

std::wstring toLowerW(const std::wstring& str) {
    std::wstring lower = str;
    for (auto& ch : lower) {
        ch = static_cast<wchar_t>(std::towlower(ch));
    }
    return lower;
}

std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return L"";
#if defined(_WIN32)
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), w.data(), len);
    return w;
#else
    std::wstring out;
    size_t i = 0;
    while (i < str.size()) {
        unsigned char c = static_cast<unsigned char>(str[i]);
        uint32_t cp = 0;
        if (c < 0x80) {
            cp = c;
            ++i;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < str.size() &&
                   (static_cast<unsigned char>(str[i + 1]) & 0xC0) == 0x80) {
            cp = ((c & 0x1Fu) << 6) | (static_cast<unsigned char>(str[i + 1]) & 0x3Fu);
            if (cp < 0x80) cp = 0xFFFD;
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < str.size() &&
                   (static_cast<unsigned char>(str[i + 1]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(str[i + 2]) & 0xC0) == 0x80) {
            cp = ((c & 0x0Fu) << 12) |
                 ((static_cast<unsigned char>(str[i + 1]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(str[i + 2]) & 0x3Fu);
            if (cp < 0x800 || (cp >= 0xD800 && cp <= 0xDFFF)) cp = 0xFFFD;
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < str.size() &&
                   (static_cast<unsigned char>(str[i + 1]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(str[i + 2]) & 0xC0) == 0x80 &&
                   (static_cast<unsigned char>(str[i + 3]) & 0xC0) == 0x80) {
            cp = ((c & 0x07u) << 18) |
                 ((static_cast<unsigned char>(str[i + 1]) & 0x3Fu) << 12) |
                 ((static_cast<unsigned char>(str[i + 2]) & 0x3Fu) << 6) |
                 (static_cast<unsigned char>(str[i + 3]) & 0x3Fu);
            if (cp < 0x10000 || cp > 0x10FFFF) cp = 0xFFFD;
            i += 4;
        } else {
            cp = 0xFFFD;
            ++i;
        }
        out.push_back(static_cast<wchar_t>(cp));
    }
    return out;
#endif
}

std::string wideToUtf8(const std::wstring& wstr) {
    if (wstr.empty()) return "";
#if !defined(_WIN32)
    // wchar_t is UTF-32 here.
    std::string out;
    for (wchar_t wc : wstr) {
        uint32_t cp = static_cast<uint32_t>(wc);
        if (cp < 0x80) {
            out += static_cast<char>(cp);
        } else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    return out;
#else
    int len = WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return "";
    std::string str(static_cast<size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wstr.c_str(), static_cast<int>(wstr.size()), str.data(), len, nullptr, nullptr);
    return str;
#endif
}

std::string trim(const std::string& s) {
    auto start = s.find_first_not_of(" \t\r\n");
    if (start == std::string::npos) return "";
    auto end = s.find_last_not_of(" \t\r\n");
    return s.substr(start, end - start + 1);
}

} // namespace

const std::vector<std::wstring>& PrivacyCloakManager::defaultSensitiveKeywords() {
    static const std::vector<std::wstring> s_defaults = {
        L"KeePass",
        L"Bitwarden",
        L"1Password",
        L"Authenticator",
        L"Credential",
        L"Wallet",
        L".env",
        L"Banking",
        L"Chase",
        L"Wells Fargo",
        L"MetaMask",
        L"Ledger Live",
        L"Incognito",
        L"Private",
        L"WireGuard",
        L"VPN"
    };
    return s_defaults;
}

void PrivacyCloakManager::setCustomKeywords(const std::string& commaSeparated) {
    std::lock_guard<std::mutex> lock(mutex_);
    keywords_.clear();
    std::stringstream ss(commaSeparated);
    std::string token;
    while (std::getline(ss, token, ',')) {
        std::string t = trim(token);
        if (!t.empty()) {
            keywords_.push_back(utf8ToWide(t));
        }
    }
    if (keywords_.empty()) {
        keywords_ = defaultSensitiveKeywords();
    }
}

std::string PrivacyCloakManager::customKeywords() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::string result;
    for (size_t i = 0; i < keywords_.size(); ++i) {
        if (i > 0) result += ", ";
        result += wideToUtf8(keywords_[i]);
    }
    return result;
}

bool PrivacyCloakManager::matchesSensitiveTitle(const std::wstring& title) const {
    if (title.empty()) return false;
    std::wstring lowerTitle = toLowerW(title);

    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& kw : keywords_) {
        if (kw.empty()) continue;
        if (lowerTitle.find(toLowerW(kw)) != std::wstring::npos) {
            return true;
        }
    }
    return false;
}

#if defined(_WIN32)
// Follows the sensitive windows from a thread of its own. A picture shows them where they were, not where they are when it
// has been taken, so everywhere they have been lately is covered too.
class PrivacyCloakManager::WindowWatch {
public:
    // Windows still draws a window after it has closed (165 ms measured) or changed size (300 ms). On a busy PC the
    // compositor can stand still for 2.4 s and draws all that afterwards, so only the time it works counts.
    static constexpr uint64_t kLingerMs = 400;
    // A window that goes to the tray is hidden as it minimizes, and then Windows draws it flying for longer (490 ms measured)
    static constexpr uint64_t kTrayFlightMs = 600;

    explicit WindowWatch(const PrivacyCloakManager& cloak) : cloak_(cloak) {
        thread_ = std::thread([this] { run(); });
        std::unique_lock<std::mutex> lock(mutex_);
        changed_.wait(lock, [this] { return threadId_ != 0; });
        clockThread_ = std::thread([this] { runClock(); });
    }
    ~WindowWatch() {
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread_.join();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        lingers_.notify_one();
        clockThread_.join();
    }

    uint64_t clock() const { return composed_; }

    Cover cover(uint64_t since) {
        std::unique_lock<std::mutex> lock(mutex_);
        since_ = since;
        const uint64_t mine = ++asked_;
        PostThreadMessageW(threadId_, WM_APP, 0, 0);
        if (!changed_.wait_for(lock, std::chrono::milliseconds(200), [&] { return answered_ >= mine; })) return { {}, false, true };
        return answer_;
    }

private:
    enum class State { Gone, Away, Shown };   // Away: minimized, or on another virtual desktop
    struct Window {
        State state = State::Gone;
        RECT rect{};
    };
    struct Past {
        HWND hwnd;
        RECT rect;
        uint64_t until;
    };

    bool matches(HWND hwnd) const {
        wchar_t title[256] = {};
        // Not GetWindowText: that one waits for the window's thread when it is ours
        return InternalGetWindowText(hwnd, title, 256) > 0 && cloak_.matchesSensitiveTitle(title);
    }

    Window read(HWND hwnd) const {
        if (!IsWindowVisible(hwnd) || !matches(hwnd)) return {};
        DWORD cloaked = 0;
        if (IsIconic(hwnd) || (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked)) return { State::Away, {} };
        Window w{ State::Shown, {} };
        if (!GetWindowRect(hwnd, &w.rect) || IsRectEmpty(&w.rect)) return {};
        return w;
    }

    // The clock's time until which what has just changed may still be drawn
    uint64_t linger(uint64_t ms = kLingerMs) {
        std::lock_guard<std::mutex> lock(mutex_);
        const uint64_t end = composed_ + ms;
        lingerEnd_ = std::max<uint64_t>(lingerEnd_, end);   // a longer one may be running
        lingers_.notify_one();
        return end;
    }

    void fly(uint64_t ms = kLingerMs) { flightEnd_ = std::max(flightEnd_, linger(ms)); }

    void runClock() {
        using namespace std::chrono;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        uint64_t failing = 0;
        std::unique_lock<std::mutex> lock(mutex_);
        while (true) {
            lingers_.wait(lock, [this] { return quit_ || composed_ <= lingerEnd_; });
            if (quit_) return;
            lock.unlock();
            DwmFlush();   // returns when the compositor has done its next round
            auto last = steady_clock::now();
            while (!quit_ && composed_ <= lingerEnd_) {
                const bool flushed = SUCCEEDED(DwmFlush()), stopped = cloak_.clockStopped_;
                const auto passed = duration_cast<milliseconds>(steady_clock::now() - last);
                last += passed;
                const uint64_t round = std::min<uint64_t>(passed.count(), 34);   // a longer round is a standstill
                if (flushed && !stopped) {
                    failing = 0;
                    composed_ += round;
                    if (round == 0) Sleep(1);
                } else {
                    // An error is not a standstill: after 5 s of them the time counts again, or the picture would never move
                    if (!stopped) {
                        if (failing == 0) OutputDebugStringW(L"CppDesk: DwmFlush failed\n");
                        failing += round + 1;
                        if (failing > 5000) composed_ += round;
                    }
                    Sleep(10);
                }
            }
            lock.lock();
        }
    }

    void look(HWND hwnd) {
        const Window is = read(hwnd);
        const auto known = windows_.find(hwnd);
        const Window was = known == windows_.end() ? Window{} : known->second;
        if (is.state == was.state && EqualRect(&is.rect, &was.rect)) return;
        if (was.state == State::Shown) {
            std::erase_if(past_, [&](const Past& p) { return p.until + 5000 < composed_; });
            past_.push_back({ hwnd, was.rect, linger() });
        }
        // Windows draws it flying to or from the taskbar, or sliding in with its desktop
        if (was.state != State::Gone && is.state != State::Gone && is.state != was.state) fly();
        // Hidden and still minimized
        if (was.state != State::Gone && is.state == State::Gone && IsIconic(hwnd)) fly(kTrayFlightMs);
        if (is.state == State::Gone) windows_.erase(known);
        else windows_[hwnd] = is;
    }

    void answer() {
        std::unique_lock<std::mutex> lock(mutex_);
        const uint64_t asked = asked_, since = since_;
        lock.unlock();
        // What happened before this question has left its events in the queue
        MSG msg;
        bool askedAgain = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return PostQuitMessage(0);
            askedAgain |= msg.message == WM_APP;
        }
        if (askedAgain) PostThreadMessageW(threadId_, WM_APP, 0, 0);
        // Every window once more: the keywords may be new, and Windows may keep the events of some apps from us
        std::vector<HWND> all;
        for (const auto& [hwnd, window] : windows_) all.push_back(hwnd);
        EnumWindows([](HWND hwnd, LPARAM out) -> BOOL {
            reinterpret_cast<std::vector<HWND>*>(out)->push_back(hwnd);
            return TRUE;
        }, reinterpret_cast<LPARAM>(&all));
        for (const HWND hwnd : all) look(hwnd);

        // One box per window, from the oldest place that may show to the newest: what lies between is covered too
        std::map<HWND, RECT> boxes;
        for (const auto& [hwnd, window] : windows_) {
            if (window.state == State::Shown) boxes[hwnd] = window.rect;
        }
        Cover cover;
        for (const Past& p : past_) {
            if (p.until < since) continue;
            RECT& box = boxes[p.hwnd];
            UnionRect(&box, &box, &p.rect);
            cover.lingers = true;
        }
        for (const auto& [hwnd, box] : boxes) cover.rects.push_back(box);
        cover.skip = flightEnd_ >= since;
        lock.lock();
        answer_ = std::move(cover);
        answered_ = asked;
        changed_.notify_all();
    }

    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // to see each place before the next one
        current_ = this;
        const auto onEvent = [](HWINEVENTHOOK, DWORD event, HWND hwnd, LONG object, LONG child, DWORD, DWORD) {
            // The window may be hidden again by now, and then its state says nothing about the flight
            if (event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND) {
                if (current_->windows_.contains(hwnd) || current_->matches(hwnd)) current_->fly();
            }
            if (hwnd && object == OBJID_WINDOW && child == CHILDID_SELF && (current_->windows_.contains(hwnd) || GetAncestor(hwnd, GA_ROOT) == hwnd)) current_->look(hwnd);
        };
        HWINEVENTHOOK hooks[4];
        size_t n = 0;
        for (const auto& [first, last] : { std::pair<DWORD, DWORD>{ EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE }, { EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_NAMECHANGE },
                                           { EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED }, { EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND } }) {
            hooks[n++] = SetWinEventHook(first, last, nullptr, onEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
            if (!hooks[n - 1]) OutputDebugStringW(L"CppDesk: a window event hook failed, windows are read once per picture\n");
        }
        MSG msg;
        PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);   // makes the queue
        {
            std::lock_guard<std::mutex> lock(mutex_);
            threadId_ = GetCurrentThreadId();
        }
        changed_.notify_all();
        while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
            if (msg.message == WM_APP) answer();
        }
        for (const HWINEVENTHOOK hook : hooks) {
            if (hook) UnhookWinEvent(hook);
        }
    }

    static inline thread_local WindowWatch* current_ = nullptr;
    const PrivacyCloakManager& cloak_;
    // The watching thread's own
    std::map<HWND, Window> windows_;
    std::vector<Past> past_;
    uint64_t flightEnd_ = 0;

    std::mutex mutex_;
    std::condition_variable changed_;
    DWORD threadId_ = 0;
    uint64_t asked_ = 0, answered_ = 0, since_ = 0;
    Cover answer_;
    std::thread thread_;

    std::condition_variable lingers_;
    std::atomic<bool> quit_{ false };
    std::atomic<uint64_t> composed_{ 1 }, lingerEnd_{ 0 };
    std::thread clockThread_;
};

void PrivacyCloakManager::watch() {
    if (!isEnabled()) {
        watch_.reset();
    } else if (!watch_) {
        watch_ = std::make_unique<WindowWatch>(*this);
        watch_->cover(watch_->clock());   // the windows that are open now
        Sleep(static_cast<DWORD>(WindowWatch::kLingerMs));
    }
}

uint64_t PrivacyCloakManager::clock() const { return watch_ ? watch_->clock() : 0; }

PrivacyCloakManager::Cover PrivacyCloakManager::cover(uint64_t since) {
    return watch_ ? watch_->cover(since) : Cover{};
}
#else
class PrivacyCloakManager::WindowWatch {};
void PrivacyCloakManager::watch() {}
uint64_t PrivacyCloakManager::clock() const { return 0; }
PrivacyCloakManager::Cover PrivacyCloakManager::cover(uint64_t) { return {}; }
#endif

PrivacyCloakManager::PrivacyCloakManager() : keywords_(defaultSensitiveKeywords()) {}
PrivacyCloakManager::~PrivacyCloakManager() = default;

void PrivacyCloakManager::redactCaptureBuffer(
    uint8_t* bgra,
    int width,
    int height,
    int monitorX,
    int monitorY,
    const std::vector<RECT>& sensitiveRects) const
{
    if (!bgra || width <= 0 || height <= 0 || sensitiveRects.empty()) {
        return;
    }

    uint8_t style = 0;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (!enabled_) return;
        style = redactionStyle_;
    }

    for (const auto& rc : sensitiveRects) {
        int left = std::max<int>(static_cast<int>(rc.left), monitorX);
        int right = std::min<int>(static_cast<int>(rc.right), monitorX + width);
        int top = std::max<int>(static_cast<int>(rc.top), monitorY);
        int bottom = std::min<int>(static_cast<int>(rc.bottom), monitorY + height);

        if (left >= right || top >= bottom) continue;

        int lx = left - monitorX;
        int ly = top - monitorY;
        int lw = right - left;
        int lh = bottom - top;

        if (style == 0) {
            // Style 0: Solid Charcoal (0x1E1E1E, Alpha 0xFF)
            constexpr uint32_t CHARCOAL_PIXEL = 0xFF1E1E1E; // BGRA format
            for (int y = ly; y < ly + lh; ++y) {
                uint32_t* row = reinterpret_cast<uint32_t*>(bgra + (static_cast<size_t>(y) * width + lx) * 4);
                std::fill_n(row, lw, CHARCOAL_PIXEL);
            }
        } else {
            // Style 1: Mosaic / 16x16 Pixelation Block
            constexpr int BLOCK_SIZE = 16;
            for (int by = ly; by < ly + lh; by += BLOCK_SIZE) {
                int blockH = std::min(BLOCK_SIZE, ly + lh - by);
                for (int bx = lx; bx < lx + lw; bx += BLOCK_SIZE) {
                    int blockW = std::min(BLOCK_SIZE, lx + lw - bx);

                    // Compute average B, G, R
                    uint64_t sumB = 0;
                    uint64_t sumG = 0;
                    uint64_t sumR = 0;
                    int pixelCount = blockW * blockH;

                    for (int dy = 0; dy < blockH; ++dy) {
                        const uint8_t* p = bgra + (static_cast<size_t>(by + dy) * width + bx) * 4;
                        for (int dx = 0; dx < blockW; ++dx) {
                            sumB += p[dx * 4 + 0];
                            sumG += p[dx * 4 + 1];
                            sumR += p[dx * 4 + 2];
                        }
                    }

                    uint8_t avgB = static_cast<uint8_t>(sumB / pixelCount);
                    uint8_t avgG = static_cast<uint8_t>(sumG / pixelCount);
                    uint8_t avgR = static_cast<uint8_t>(sumR / pixelCount);
                    uint32_t mosaicPixel = (0xFFu << 24) |
                                           (static_cast<uint32_t>(avgR) << 16) |
                                           (static_cast<uint32_t>(avgG) << 8) |
                                           static_cast<uint32_t>(avgB);

                    for (int dy = 0; dy < blockH; ++dy) {
                        uint32_t* row = reinterpret_cast<uint32_t*>(bgra + (static_cast<size_t>(by + dy) * width + bx) * 4);
                        std::fill_n(row, blockW, mosaicPixel);
                    }
                }
            }
        }
    }
}

} // namespace cppdesk
