#include "ui_window.hpp"
#include "theme.hpp"
#include "recording_canvas.hpp"
#include "widen.hpp"
#include "../capture/screen_capture.hpp"
#include "../control/shell_clipboard.hpp"
#include <gdiplus.h>

#include <windowsx.h>
#include <dwmapi.h>
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wincodec.h>
#ifdef DeleteFile
#undef DeleteFile
#endif

#include <cstdio>
#include <cmath>
#include <fstream>
#include <filesystem>
#include <algorithm>

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif

namespace cppdesk {

namespace {

struct VersionMismatchData {
    std::string hostVer;
    std::string viewerVer;
};

std::wstring utf8ToWide(const std::string& str) {
    if (str.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), nullptr, 0);
    if (len <= 0) return L"";
    std::wstring w(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), static_cast<int>(str.size()), w.data(), len);
    return w;
}

std::string wideToUtf8(const wchar_t* w) {
    if (!w || !*w) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1) return {};
    std::string out(static_cast<size_t>(len - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w, -1, out.data(), len, nullptr, nullptr);
    return out;
}

} // namespace

constexpr float kMinWidthDips = 900.0f;    // the smallest window every screen fits in
constexpr float kMinHeightDips = 600.0f;

// ---------------- Windows Platform Shell ----------------

class WinShell : public ui::PlatformShell {
public:
    explicit WinShell(CppDeskWindow& w) : w_(w) {}

    void invalidate() override {
        if (w_.hwnd_) InvalidateRect(w_.hwnd_, nullptr, FALSE);
    }

    void setCursor(ui::CursorShape shape) override {
        LPCTSTR id = IDC_ARROW;
        switch (shape) {
            case ui::CursorShape::Hand: id = IDC_HAND; break;
            case ui::CursorShape::IBeam: id = IDC_IBEAM; break;
            case ui::CursorShape::ResizeH: id = IDC_SIZEWE; break;
            case ui::CursorShape::ResizeV: id = IDC_SIZENS; break;
            default: break;
        }
        SetCursor(LoadCursor(nullptr, id));
    }

    float dpiScale() const override { return static_cast<float>(w_.dpi_) / 96.0f; }

    void setTextCaret(const std::optional<ui::Rect>& rect) override {
        caret_ = rect;
        placeCaret(GetFocus() == w_.hwnd_);
    }
    // Voice typing types only into a window with a system caret. The app draws its own, so this one stays unseen:
    // XOR with a black bitmap changes nothing. Called every frame, and with the focus coming and going.
    void placeCaret(bool focused) {
        const bool on = focused && caret_;
        const float s = dpiScale();
        const SIZE size = on ? SIZE{ std::max<LONG>(1, std::lround((caret_->right - caret_->left) * s)), std::max<LONG>(1, std::lround((caret_->bottom - caret_->top) * s)) } : SIZE{};
        if (size.cx != caretSize_.cx || size.cy != caretSize_.cy) {
            if (caretBits_) {
                DestroyCaret();
                DeleteObject(std::exchange(caretBits_, nullptr));
            }
            caretSize_ = size;
            caretAt_ = { -1, -1 };
            if (on) {
                const std::vector<uint8_t> black(static_cast<size_t>((size.cx + 15) / 16 * 2 * size.cy), 0);   // rows are whole words
                caretBits_ = CreateBitmap(size.cx, size.cy, 1, 1, black.data());
                CreateCaret(w_.hwnd_, caretBits_, 0, 0);
                ShowCaret(w_.hwnd_);
            }
        }
        if (!on) return;
        const POINT at{ std::lround(caret_->left * s), std::lround(caret_->top * s) };
        if (at.x == caretAt_.x && at.y == caretAt_.y) return;
        caretAt_ = at;
        SetCaretPos(at.x, at.y);
    }

    // Snapshots draw at a fixed instant so clock-driven pulses and timeouts are repeatable.
    uint64_t nowMs() const override { return w_.snapshotMode_ ? 10000 : GetTickCount64(); }

    void setTextInputActive(bool) override {}

    // The Windows dialogs are modal but keep painting the window, so they answer before returning.
    void chooseOpenFile(const std::string& title, const std::string& filterName, const std::string& filterPattern,
                        ChosenPath chosen) override {
        const std::vector<std::string> paths = openFileDialog(title, filterName + " (" + filterPattern + ")", filterPattern, false);
        chosen(paths.empty() ? std::nullopt : std::optional<std::string>(paths.front()));
    }
    void chooseOpenFiles(const std::string& title, const std::string& filterName, const std::string& filterPattern,
                         ChosenPaths chosen) override {
        chosen(openFileDialog(title, filterName, filterPattern, true));   // too many patterns to show in the name
    }
    std::vector<std::string> clipboardFiles() override {   // CF_HDROP only: what CppDesk offers from the other computer is not that
        std::vector<VirtualFileEntry> entries;
        std::vector<std::wstring> paths;
        std::vector<std::string> out;
        if (ShellClipboard::getLocalClipboardFiles(entries, paths))
            for (const std::wstring& path : paths) out.push_back(wideToUtf8(path.c_str()));
        return out;
    }
    void chooseFolder(const std::string& title, ChosenPath chosen) override { chosen(folderDialog(title)); }

    std::vector<std::string> openFileDialog(const std::string& title, const std::string& filterLabel,
                                            const std::string& filterPattern, bool many) {
        std::wstring wTitle = utf8ToWide(title);
        std::wstring filter = utf8ToWide(filterLabel);
        filter.push_back(L'\0');
        filter += utf8ToWide(filterPattern);
        filter.push_back(L'\0');
        filter += L"All Files (*.*)";
        filter.push_back(L'\0');
        filter += L"*.*";
        filter.push_back(L'\0');
        std::vector<wchar_t> file(many ? 32768 : MAX_PATH, L'\0');
        OPENFILENAMEW ofn{};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = w_.hwnd_;
        ofn.lpstrFile = file.data();
        ofn.nMaxFile = static_cast<DWORD>(file.size());
        ofn.lpstrFilter = filter.c_str();
        ofn.nFilterIndex = 1;
        ofn.lpstrTitle = wTitle.c_str();
        ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST | OFN_NOCHANGEDIR | (many ? OFN_ALLOWMULTISELECT | OFN_EXPLORER : 0);
        std::vector<std::string> out;
        if (!GetOpenFileNameW(&ofn)) return out;
        // Several: the folder, then each name, each ended by a zero; one: its whole path
        const std::wstring first = file.data();
        const wchar_t* name = many ? file.data() + first.size() + 1 : L"";
        if (*name == L'\0') out.push_back(wideToUtf8(first.c_str()));
        for (; *name; name += wcslen(name) + 1) out.push_back(wideToUtf8((first + L"\\" + name).c_str()));
        return out;
    }

    std::optional<std::string> folderDialog(const std::string& title) {
        std::optional<std::string> result;
        IFileDialog* pfd = nullptr;
        if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd))) || !pfd) {
            return result;
        }
        DWORD options = 0;
        if (SUCCEEDED(pfd->GetOptions(&options))) pfd->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        std::wstring wTitle = utf8ToWide(title);
        pfd->SetTitle(wTitle.c_str());
        if (SUCCEEDED(pfd->Show(w_.hwnd_))) {
            IShellItem* item = nullptr;
            if (SUCCEEDED(pfd->GetResult(&item)) && item) {
                PWSTR path = nullptr;
                if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result = wideToUtf8(path);
                    CoTaskMemFree(path);
                }
                item->Release();
            }
        }
        pfd->Release();
        return result;
    }

    void openUrl(const std::string& url) override {
        if (!UiPlatform::isSafeExternalUrl(url)) return;
        ShellExecuteW(nullptr, L"open", utf8ToWide(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    void openFolder(const std::filesystem::path& folder) override {
        ShellExecuteW(nullptr, L"explore", folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL);   // "explore" never runs a file
    }

    // Starting a second copy now would hit the single-instance mutex; WinMain launches it after CloseHandle.
    void relaunchApp() override {
        w_.relaunchRequested_ = true;
        w_.requestClose();
    }

    bool setFullscreen(bool on) override { return w_.hwnd_ ? w_.setFullscreenWindow(on) : false; }
    void setDarkTitleBar(bool) override { w_.applyWindowThemeAttribute(); }
    void applyTextSize() override { w_.applyTextSize(); }
    void setFrameIntervalMs(unsigned ms) override {
        if (w_.hwnd_) SetTimer(w_.hwnd_, 1, ms, nullptr);
    }
    void quitApp() override {
        w_.requestClose();
    }
    bool relaunchElevated() override { return InputInjector::relaunchAsAdmin(w_.hwnd_); }
    void playAlertSound() override { MessageBeep(MB_OK); }
    bool isWindowForeground() const override {
        return w_.hwnd_ && GetForegroundWindow() == w_.hwnd_ && !IsIconic(w_.hwnd_);
    }
    bool systemPrefersReducedMotion() const override {
        BOOL animate = TRUE;
        return SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &animate, 0) && !animate;
    }
    void bringToFront() override {
        if (!w_.hwnd_ || SetForegroundWindow(w_.hwnd_)) return;
        // Windows refuses focus to a background process; sharing the foreground thread's input queue lifts that.
        const DWORD fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
        const DWORD ourThread = GetCurrentThreadId();
        if (fgThread && fgThread != ourThread && AttachThreadInput(ourThread, fgThread, TRUE)) {
            SetForegroundWindow(w_.hwnd_);
            AttachThreadInput(ourThread, fgThread, FALSE);
        }
    }

    // Physical pixels throughout: the process is per-monitor DPI aware, so these agree with GetCursorPos.
    static ui::Rect toRect(const RECT& r) {
        return {static_cast<float>(r.left), static_cast<float>(r.top), static_cast<float>(r.right), static_cast<float>(r.bottom)};
    }
    static POINT toPoint(ui::Point p) { return {static_cast<LONG>(std::lround(p.x)), static_cast<LONG>(std::lround(p.y))}; }
    std::optional<ui::Point> cursorScreenPos() const override {
        POINT p{};
        if (!GetCursorPos(&p)) return std::nullopt;
        return ui::Point{static_cast<float>(p.x), static_cast<float>(p.y)};
    }
    ui::Rect desktopBounds() const override {
        const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        return {static_cast<float>(x), static_cast<float>(y), static_cast<float>(x + GetSystemMetrics(SM_CXVIRTUALSCREEN)),
                static_cast<float>(y + GetSystemMetrics(SM_CYVIRTUALSCREEN))};
    }
    ui::Rect monitorBoundsAt(ui::Point p) const override {
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(MonitorFromPoint(toPoint(p), MONITOR_DEFAULTTONEAREST), &mi)) return desktopBounds();
        return toRect(mi.rcMonitor);
    }
    void warpCursor(ui::Point p) override {
        const POINT pt = toPoint(p);
        SetCursorPos(pt.x, pt.y);
    }
    void moveWindowToMonitorAt(ui::Point p) override {
        if (!w_.hwnd_) return;
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(MonitorFromPoint(toPoint(p), MONITOR_DEFAULTTONEAREST), &mi)) return;
        SetWindowPos(w_.hwnd_, nullptr, mi.rcWork.left, mi.rcWork.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    ui::WindowPresence windowPresence() const override {
        if (!w_.hwnd_ || !IsWindowVisible(w_.hwnd_)) return ui::WindowPresence::Hidden;
        return IsIconic(w_.hwnd_) ? ui::WindowPresence::Minimized : ui::WindowPresence::Shown;
    }
    void setWindowPresence(ui::WindowPresence p) override {
        if (!w_.hwnd_) return;
        switch (p) {
            case ui::WindowPresence::Shown:
                ShowWindow(w_.hwnd_, SW_SHOW);
                if (IsIconic(w_.hwnd_)) ShowWindow(w_.hwnd_, SW_RESTORE);
                break;
            case ui::WindowPresence::Minimized: ShowWindow(w_.hwnd_, SW_MINIMIZE); break;
            case ui::WindowPresence::Hidden: ShowWindow(w_.hwnd_, SW_HIDE); break;
        }
    }
    bool widenWindow(float dips) override { return w_.hwnd_ && w_.widenWindow(dips); }
    bool planStretch(float dips) override { return w_.hwnd_ && w_.planWidth(dips); }
    bool stretchWindow(float open, ui::Color behind) override { return w_.hwnd_ && w_.stretchWindow(open, behind); }
    std::vector<uint8_t> clipboardPicture() override { return ClipboardManager::getClipboardPicture(); }
    bool windowMaximized() const override { return w_.hwnd_ && IsZoomed(w_.hwnd_); }
    // Voice typing (Win+H). The registry is only read.
    static std::optional<uint32_t> inputPersonalization() {
        DWORD value = 0, size = sizeof(value);
        if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Policies\\Microsoft\\InputPersonalization", L"AllowInputPersonalization",
                         RRF_RT_REG_DWORD, nullptr, &value, &size) != ERROR_SUCCESS) return std::nullopt;
        return value;
    }
    bool dictationOff() const override { return inputPersonalization() == 0u; }
    ui::Dictation startDictation() override {
        bool modifier = false;
        for (const int vk : { VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN }) modifier |= (GetAsyncKeyState(vk) & 0x8000) != 0;
        const ui::Dictation gate = ui::dictationGate(inputPersonalization(), isWindowForeground(), modifier);
        if (gate != ui::Dictation::Started) return gate;
        const WORD vks[4] = { VK_LWIN, 'H', 'H', VK_LWIN };
        INPUT keys[4]{};
        for (int i = 0; i < 4; ++i) {
            keys[i].type = INPUT_KEYBOARD;
            keys[i].ki.wVk = vks[i];
            if (i >= 2) keys[i].ki.dwFlags = KEYEVENTF_KEYUP;
        }
        return SendInput(4, keys, sizeof(INPUT)) == 4 ? gate : ui::Dictation::Failed;
    }
    void setMouseCapture(bool capture) override {
        if (capture) {
            if (w_.hwnd_) SetCapture(w_.hwnd_);
        } else {
            ReleaseCapture();
        }
    }
    bool isKeyDown(uint16_t vk) const override {
        return vk == VK_LBUTTON ? (GetAsyncKeyState(vk) & 0x8000) != 0 : (GetKeyState(vk) & 0x8000) != 0;
    }
    void trackMouseLeave() override {
        if (!w_.hwnd_) return;
        TRACKMOUSEEVENT tme{};
        tme.cbSize = sizeof(tme);
        tme.dwFlags = w_.frameHot_ ? TME_LEAVE | TME_NONCLIENT : TME_LEAVE;   // the window's own buttons are not client area
        tme.hwndTrack = w_.hwnd_;
        TrackMouseEvent(&tme);
    }
    bool loadAppIcon(std::vector<uint8_t>& bgra, int& width, int& height) override {
        return w_.loadAppIconPixels(bgra, width, height);
    }
    void checkForUpdates(bool manual) override {
        std::shared_ptr<CppDeskWindow::LiveToken> token = w_.liveToken_;
        AutoUpdater::checkForUpdatesAsync("oocsng", "cppdesk", CPP_DESK_VERSION, [token, manual](const UpdateInfo& info) {
            std::lock_guard<std::mutex> alive(token->m);
            CppDeskWindow* self = token->w;
            if (self && self->hwnd_ && IsWindow(self->hwnd_)) {
                auto* pInfo = new UpdateInfo(info);
                if (!PostMessageW(self->hwnd_, WM_DESK_UPDATE_CHECK_DONE, reinterpret_cast<WPARAM>(pInfo), manual ? 1 : 0)) {
                    delete pInfo;
                }
            }
        }, updateGate_);
    }
    void startUpdateDownload(const std::string& url, uint64_t, const std::string& sha256,
                             const std::string& version, std::function<void(bool, const std::string&)> done) override {
        std::wstring targetPath = AutoUpdater::createStagingExePath();
        if (targetPath.empty()) {
            done(false, "Couldn't create a secure folder for the update");
            return;
        }
        wchar_t currentExe[MAX_PATH]{};
        DWORD exeLen = GetModuleFileNameW(nullptr, currentExe, MAX_PATH);
        if (exeLen == 0 || exeLen >= MAX_PATH) {
            done(false, "Couldn't find the CppDesk program file");
            return;
        }
        std::wstring currExePath(currentExe, exeLen);
        std::shared_ptr<CppDeskWindow::LiveToken> token = w_.liveToken_;
        AutoUpdater::downloadUpdateAssetAsync(
            url, targetPath,
            [token](uint64_t downloaded, uint64_t total, double speed) {
                std::lock_guard<std::mutex> alive(token->m);
                CppDeskWindow* self = token->w;
                if (!self || !self->hwnd_) return;
                auto* p = new UpdateProgressData{ downloaded, total, speed };
                if (!PostMessageW(self->hwnd_, WM_APP_UPDATE_PROGRESS, reinterpret_cast<WPARAM>(p), 0)) {
                    delete p;
                }
            },
            [token, targetPath, currExePath, done](bool success, const std::string& err) {
                if (!success) {
                    done(false, err == AutoUpdater::kNotVerified ? err : "Download failed: " + err);
                    return;
                }
                if (!AutoUpdater::validatePeBinary(targetPath)) {
                    DeleteFileW(targetPath.c_str());
                    done(false, "The update file is damaged");
                    return;
                }
                done(true, "Restarting CppDesk...");
                if (AutoUpdater::launchSelfUpdate(targetPath, currExePath)) {
                    std::lock_guard<std::mutex> alive(token->m);
                    CppDeskWindow* self = token->w;
                    if (self && self->hwnd_) PostMessageW(self->hwnd_, WM_APP_FORCE_QUIT, 0, 0);
                } else {
                    done(false, "Couldn't start the updater");
                }
            },
            sha256,
            version,
            updateGate_);
    }
    void cancelUpdates() {
        updateGate_->invalidate();
        AutoUpdater::cancelPendingOperations();
    }
    // Windows background service mode is not supported (ServiceMain stub disabled).
    ui::ServiceState serviceState() const override { return ui::ServiceState::NotInstalled; }
    bool runServiceAction(ui::ServiceAction) override { return false; }

    bool has(ui::Capability c) const override {
        return c != ui::Capability::HostPermissions && c != ui::Capability::WindowsService;
    }

private:
    CppDeskWindow& w_;
    std::optional<ui::Rect> caret_;   // window DIPs
    HBITMAP caretBits_ = nullptr;
    SIZE caretSize_{};
    POINT caretAt_{ -1, -1 };
    std::shared_ptr<AutoUpdater::CallbackGate> updateGate_ = std::make_shared<AutoUpdater::CallbackGate>();
};

CppDeskWindow::CppDeskWindow(IdentityManager& identity, NetworkEngine& network, const std::string& autoConnectTarget)
    : identity_(identity)
    , network_(network)
{
    liveToken_->w = this;
    shell_ = std::make_unique<WinShell>(*this);
    app_ = std::make_unique<AppUi>(identity_, network_, *shell_, autoConnectTarget);
    app_->setAiService(ai::systemAiService(identity_.settings().ai));

    // Network callbacks arrive on worker threads; hand them to the UI thread as window messages.
    std::shared_ptr<LiveToken> token = liveToken_;
    network_.setOnScratchpadUpdateCallback([token](const ScratchpadUpdatePayload& p) {
        std::lock_guard<std::mutex> alive(token->m);
        CppDeskWindow* self = token->w;
        if (!self || !self->hwnd_) return;
        auto* copy = new ScratchpadUpdatePayload(p);
        if (!PostMessageW(self->hwnd_, WM_APP_SCRATCHPAD_UPDATE, reinterpret_cast<WPARAM>(copy), 0)) {
            delete copy;
        }
    });

    network_.setOnCommandPaletteOutputCallback([token](const CommandPaletteOutputPayload& p) {
        std::lock_guard<std::mutex> alive(token->m);
        CppDeskWindow* self = token->w;
        if (!self || !self->hwnd_) return;
        auto* copy = new CommandPaletteOutputPayload(p);
        if (!PostMessageW(self->hwnd_, WM_APP_COMMAND_PALETTE, reinterpret_cast<WPARAM>(copy), 0)) {
            delete copy;
        }
    });

    LARGE_INTEGER freq{}, now{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&now);
    qpcFreq_ = freq.QuadPart;
    lastQpcCounter_ = now.QuadPart;
}

void CppDeskWindow::unregisterNetworkCallbacks() {
    {
        std::lock_guard<std::mutex> alive(liveToken_->m);
        liveToken_->w = nullptr;
    }
    network_.setOnScratchpadUpdateCallback(nullptr);
    network_.setOnCommandPaletteOutputCallback(nullptr);
    network_.setOnFrameDecodedCallback(nullptr);
    network_.setOnVersionMismatchCallback(nullptr);
    network_.setOnVersionUpgradeNoticeCallback(nullptr);
}

void CppDeskWindow::requestClose() {
    if (!hwnd_) return;
    if (app_) app_->onCloseRequested();
    DestroyWindow(hwnd_);
}

CppDeskWindow::~CppDeskWindow() {
    if (shell_) static_cast<WinShell*>(shell_.get())->cancelUpdates();
    unregisterNetworkCallbacks();
    app_.reset();
    releaseGraphics();
}

// The scale of `monitor` times the user's text size
void CppDeskWindow::updateDpi(HMONITOR monitor) {
    monitor_ = monitor;
    float room = 1.0f;
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoW(monitor, &info)) {
        room = std::min(static_cast<float>(info.rcWork.right - info.rcWork.left) / static_cast<float>(dipToPx(kMinWidthDips, monitorDpi_)),
                        static_cast<float>(info.rcWork.bottom - info.rcWork.top) / static_cast<float>(dipToPx(kMinHeightDips, monitorDpi_)));
    }
    dpi_ = static_cast<unsigned>(static_cast<float>(monitorDpi_) * textScale(identity_.settings().textSize, room));
}

void CppDeskWindow::applyTextSize() {
    if (!hwnd_) return;
    const HMONITOR monitor = MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST);
    updateDpi(monitor);
    if (renderTarget_) renderTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
    // Bigger text needs a bigger smallest window: grow this one if it is now too small.
    RECT r{};
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    const int minW = dipToPx(kMinWidthDips, dpi_), minH = dipToPx(kMinHeightDips, dpi_);
    if (GetWindowRect(hwnd_, &r) && (r.right - r.left < minW || r.bottom - r.top < minH) && GetMonitorInfoW(monitor, &info)) {
        const SpanFit x = fitSpanToWork(r.left, std::max<int>(r.right - r.left, minW), info.rcWork.left, info.rcWork.right);
        const SpanFit y = fitSpanToWork(r.top, std::max<int>(r.bottom - r.top, minH), info.rcWork.top, info.rcWork.bottom);
        SetWindowPos(hwnd_, nullptr, x.pos, y.pos, x.size, y.size, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    app_->onResized();
}

void CppDeskWindow::applyWindowThemeAttribute() {
    if (!hwnd_) return;
    BOOL dark = identity_.settings().darkTheme ? TRUE : FALSE;
    DwmSetWindowAttribute(hwnd_, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));
    DWORD cornerPref = 2; // DWMWCP_ROUND (native rounded window corners)
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &cornerPref, sizeof(cornerPref));
}



bool CppDeskWindow::create(HINSTANCE hInstance, int nCmdShow) {
    if (!initGraphics()) {
        return false;
    }

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW | CS_DBLCLKS;
    wc.lpfnWndProc = &CppDeskWindow::WndProcStatic;
    wc.hInstance = hInstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    HICON appIcon = LoadIconW(hInstance, MAKEINTRESOURCEW(101));
    if (!appIcon) appIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.hIcon = appIcon;
    wc.hIconSm = appIcon;
    wc.lpszClassName = L"CppDeskMainWindowClass";
    RegisterClassExW(&wc);

    std::string title = "CppDesk";
    if (identity_.instanceId() > 1) {
        title += " #" + std::to_string(identity_.instanceId());
    }
    std::wstring wTitle = utf8ToWide(title);

    int offset = (identity_.instanceId() - 1) * 44;
    constexpr float kInitialWidthDips = 1220.0f;
    constexpr float kInitialHeightDips = 760.0f;
    const unsigned systemDpi = GetDpiForSystem();
    hwnd_ = CreateWindowExW(
        WS_EX_ACCEPTFILES,
        wc.lpszClassName,
        wTitle.c_str(),
        WS_OVERLAPPEDWINDOW,
        100 + offset,
        70 + offset,
        dipToPx(kInitialWidthDips, systemDpi),
        dipToPx(kInitialHeightDips, systemDpi),
        nullptr,
        nullptr,
        hInstance,
        this
    );

    if (!hwnd_) {
        return false;
    }

    // The window may have opened on a monitor whose DPI differs from the system DPI. Size it for that monitor
    // and keep it inside the work area: 1220x760 DIPs at 150% is taller than a 1080p screen.
    monitorDpi_ = GetDpiForWindow(hwnd_);
    if (monitorDpi_ == 0) monitorDpi_ = 96;
    updateDpi(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST));
    {
        const int widthPx = dipToPx(kInitialWidthDips, dpi_);
        const int heightPx = dipToPx(kInitialHeightDips, dpi_);
        MONITORINFO monitorInfo{};
        monitorInfo.cbSize = sizeof(monitorInfo);
        RECT placed{};
        GetWindowRect(hwnd_, &placed);
        if (GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitorInfo)) {
            const RECT& work = monitorInfo.rcWork;
            const SpanFit x = fitSpanToWork(placed.left, widthPx, work.left, work.right);
            const SpanFit y = fitSpanToWork(placed.top, heightPx, work.top, work.bottom);
            SetWindowPos(hwnd_, nullptr, x.pos, y.pos, x.size, y.size, SWP_NOZORDER | SWP_NOACTIVATE);
        } else if (dpi_ != systemDpi) {
            SetWindowPos(hwnd_, nullptr, 0, 0, widthPx, heightPx, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }

    // The frame was measured before this window could answer for it: measure again, now without the title bar
    SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    applyWindowThemeAttribute();
    DragAcceptFiles(hwnd_, TRUE);
    // When this copy runs as administrator, a link opened by the normal user must still reach it
    ChangeWindowMessageFilterEx(hwnd_, WM_COPYDATA, MSGFLT_ALLOW, nullptr);

    {
        auto notif = std::make_unique<NotificationManager>();
        notif->init(hwnd_, hInstance, title);
        app_->setNotificationManager(std::move(notif));
    }

    {
        std::lock_guard<std::mutex> alive(liveToken_->m);
        liveToken_->w = this;
    }
    std::shared_ptr<LiveToken> token = liveToken_;
    network_.setOnFrameDecodedCallback([token]() {
        std::lock_guard<std::mutex> alive(token->m);
        CppDeskWindow* self = token->w;
        if (self && self->app_ && self->app_->claimFrameRedraw() && self->hwnd_) {
            PostMessageW(self->hwnd_, WM_APP_FRAME_READY, 0, 0);
        }
    });

    network_.setOnVersionMismatchCallback([token](const std::string& hostVer, const std::string& viewerVer) {
        std::lock_guard<std::mutex> alive(token->m);
        CppDeskWindow* self = token->w;
        if (!self || !self->hwnd_) return;
        auto* copy = new VersionMismatchData{ hostVer, viewerVer };
        if (!PostMessageW(self->hwnd_, WM_APP_VERSION_MISMATCH, reinterpret_cast<WPARAM>(copy), 0)) {
            delete copy;
        }
    });

    network_.setOnVersionUpgradeNoticeCallback([token](const VersionUpgradeNoticePayload& notice) {
        std::lock_guard<std::mutex> alive(token->m);
        CppDeskWindow* self = token->w;
        if (!self || !self->hwnd_) return;
        auto* copy = new std::string(notice.senderVersion);
        if (!PostMessageW(self->hwnd_, WM_APP_VERSION_UPGRADE, reinterpret_cast<WPARAM>(copy), 0)) {
            delete copy;
        }
    });

    ShowWindow(hwnd_, nCmdShow);
    UpdateWindow(hwnd_);

    SetTimer(hwnd_, 1, 32, nullptr);

    app_->startAutoConnect();
    return true;
}

int CppDeskWindow::messageLoop() {
    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return static_cast<int>(msg.wParam);
}

bool CppDeskWindow::initGraphics() {
    HRESULT hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &d2dFactory_);
    if (FAILED(hr) || !d2dFactory_) return false;

    hr = DWriteCreateFactory(
        DWRITE_FACTORY_TYPE_SHARED,
        __uuidof(IDWriteFactory),
        reinterpret_cast<IUnknown**>(&dwriteFactory_)
    );
    if (FAILED(hr) || !dwriteFactory_) return false;

    d2dCanvas_ = std::make_unique<ui::D2DCanvas>(d2dFactory_, dwriteFactory_);
    return true;
}

void CppDeskWindow::discardDeviceResources() {
    // Detaching drops every canvas image, so the handles are simply cleared.
    if (d2dCanvas_) d2dCanvas_->detach();
    if (renderTarget_) { renderTarget_->Release(); renderTarget_ = nullptr; }
    hwndTarget_ = nullptr;
    if (app_) app_->onGraphicsLost();   // app_ is already gone during teardown
}

void CppDeskWindow::releaseGraphics() {
    discardDeviceResources();
    d2dCanvas_.reset();
    if (dwriteFactory_) { dwriteFactory_->Release(); dwriteFactory_ = nullptr; }
    if (d2dFactory_) { d2dFactory_->Release(); d2dFactory_ = nullptr; }
}

bool CppDeskWindow::loadAppIconPixels(std::vector<uint8_t>& bgra, int& outW, int& outH) {

    TileCodec::initGdiPlus();

    Gdiplus::Bitmap* gdiBmp = nullptr;
    IStream* pStream = nullptr;

    // 1. Embedded RCDATA resource 102
    HRSRC hRes = FindResourceW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(102), RT_RCDATA);
    if (hRes) {
        HGLOBAL hData = LoadResource(GetModuleHandleW(nullptr), hRes);
        if (hData) {
            void* pBytes = LockResource(hData);
            DWORD dwSize = SizeofResource(GetModuleHandleW(nullptr), hRes);
            if (pBytes && dwSize > 0) {
                HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, dwSize);
                if (hMem) {
                    void* pDest = GlobalLock(hMem);
                    if (pDest) {
                        std::memcpy(pDest, pBytes, dwSize);
                        GlobalUnlock(hMem);
                        if (CreateStreamOnHGlobal(hMem, TRUE, &pStream) == S_OK) {
                            gdiBmp = Gdiplus::Bitmap::FromStream(pStream, FALSE);
                        } else {
                            GlobalFree(hMem);
                            pStream = nullptr;
                        }
                    } else {
                        GlobalFree(hMem);
                    }
                }
            }
        }
    }

    // 2. Fallback to assets/icon.png on disk
    if (!gdiBmp || gdiBmp->GetLastStatus() != Gdiplus::Ok) {
        if (gdiBmp) { delete gdiBmp; gdiBmp = nullptr; }
        if (pStream) { pStream->Release(); pStream = nullptr; }
        if (std::filesystem::exists("assets/icon.png")) {
            gdiBmp = Gdiplus::Bitmap::FromFile(L"assets/icon.png");
        }
    }

    // 3. Fallback to Win32 icon 101
    if (!gdiBmp || gdiBmp->GetLastStatus() != Gdiplus::Ok) {
        if (gdiBmp) { delete gdiBmp; gdiBmp = nullptr; }
        if (pStream) { pStream->Release(); pStream = nullptr; }
        HICON hIcon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(101), IMAGE_ICON, 64, 64, LR_DEFAULTCOLOR);
        if (hIcon) {
            gdiBmp = new Gdiplus::Bitmap(hIcon);
            DestroyIcon(hIcon);
        }
    }

    if (!gdiBmp || gdiBmp->GetLastStatus() != Gdiplus::Ok) {
        if (gdiBmp) delete gdiBmp;
        if (pStream) pStream->Release();
        return false;
    }

    bool loaded = false;
    UINT w = gdiBmp->GetWidth();
    UINT h = gdiBmp->GetHeight();
    if (w > 0 && h > 0) {
        Gdiplus::Rect lockRect(0, 0, w, h);
        Gdiplus::BitmapData bdata;
        if (gdiBmp->LockBits(&lockRect, Gdiplus::ImageLockModeRead, PixelFormat32bppPARGB, &bdata) == Gdiplus::Ok) {
            bgra.resize(static_cast<size_t>(w) * h * 4);
            for (UINT y = 0; y < h; ++y) {
                std::memcpy(bgra.data() + static_cast<size_t>(y) * w * 4,
                            static_cast<const uint8_t*>(bdata.Scan0) + static_cast<ptrdiff_t>(y) * bdata.Stride,
                            static_cast<size_t>(w) * 4);
            }
            outW = static_cast<int>(w);
            outH = static_cast<int>(h);
            loaded = true;
            gdiBmp->UnlockBits(&bdata);
        }
    }

    delete gdiBmp;
    if (pStream) {
        pStream->Release();
        pStream = nullptr;
    }
    return loaded;
}


LRESULT CALLBACK CppDeskWindow::WndProcStatic(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    CppDeskWindow* self = nullptr;
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        self = static_cast<CppDeskWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        self->hwnd_ = hwnd;
    } else {
        self = reinterpret_cast<CppDeskWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    }

    if (self) {
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

constexpr UINT_PTR kAfterFocusTimer = 2;   // 1 is the frame tick

static int resizeEdgePx(HWND hwnd) {
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CYSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

void CppDeskWindow::extendPageOverTitleBar(NCCALCSIZE_PARAMS& frame) const {
    RECT& client = frame.rgrc[0];
    const LONG top = client.top;
    DefWindowProcW(hwnd_, WM_NCCALCSIZE, TRUE, reinterpret_cast<LPARAM>(&frame));   // keeps the edges that resize, and the shadow
    client.top = top;
    if (!IsZoomed(hwnd_)) return;
    client.top += resizeEdgePx(hwnd_);   // a maximized window hangs over the screen by this much
    // An auto-hidden taskbar only comes back if the window leaves it a line of pixels
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) return;
    auto hidden = [&](UINT edge) {
        APPBARDATA bar{};
        bar.cbSize = sizeof(bar);
        bar.uEdge = edge;
        bar.rc = mi.rcMonitor;
        return SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) != 0;
    };
    if (hidden(ABE_TOP)) client.top += 2;
    if (hidden(ABE_BOTTOM)) client.bottom -= 2;
    if (hidden(ABE_LEFT)) client.left += 2;
    if (hidden(ABE_RIGHT)) client.right -= 2;
}

LRESULT CppDeskWindow::hitTestFrame(POINT screen) const {
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    POINT pt = screen;
    ScreenToClient(hwnd_, &pt);
    const int edge = resizeEdgePx(hwnd_);
    const ui::WindowArea area = app_->windowAreaAt(toDip(pt.x), toDip(pt.y));
    if (area == ui::WindowArea::Close && (IsZoomed(hwnd_) || pt.y >= edge / 2)) return HTCLOSE;
    if (!IsZoomed(hwnd_) && pt.y >= 0 && pt.y < edge / 2 + 1) return pt.x < 2 * edge ? HTTOPLEFT : pt.x >= rc.right - 2 * edge ? HTTOPRIGHT : HTTOP;
    switch (area) {
        case ui::WindowArea::Caption:  return HTCAPTION;
        case ui::WindowArea::Minimize: return HTMINBUTTON;
        case ui::WindowArea::Maximize: return HTMAXBUTTON;   // Windows 11 shows its snap layouts over this
        default:                       return HTCLIENT;
    }
}

// The system knows our three buttons as its own, but we draw them: they light up through AppUi and act on release
bool CppDeskWindow::handleFrameButton(UINT msg, WPARAM hit, LPARAM lParam) {
    const bool button = hit == HTMINBUTTON || hit == HTMAXBUTTON || hit == HTCLOSE;
    if (!button) {
        if (frameHot_) {
            frameHot_ = framePressed_ = 0;
            app_->onMouseLeave();
        }
        return false;
    }
    POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
    ScreenToClient(hwnd_, &pt);
    if (!frameHot_) app_->onMouseLeave();   // so it asks for the leave message of this area
    frameHot_ = static_cast<LRESULT>(hit);
    app_->onMouseMove(toDip(pt.x), toDip(pt.y));
    if (msg == WM_NCMOUSEMOVE) return true;
    const bool down = msg != WM_NCLBUTTONUP;   // a double click is a second press
    app_->onMouseButton(MouseButtonId::Left, down, toDip(pt.x), toDip(pt.y));
    if (down) {
        framePressed_ = frameHot_;
    } else if (std::exchange(framePressed_, 0) == frameHot_) {
        PostMessageW(hwnd_, WM_SYSCOMMAND, hit == HTMINBUTTON ? SC_MINIMIZE : hit == HTCLOSE ? SC_CLOSE : IsZoomed(hwnd_) ? SC_RESTORE : SC_MAXIMIZE, 0);
    }
    return true;
}

LRESULT CppDeskWindow::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCCALCSIZE:
            if (!wParam || !ownFrame()) break;
            extendPageOverTitleBar(*reinterpret_cast<NCCALCSIZE_PARAMS*>(lParam));
            return 0;
        case WM_NCHITTEST: {
            if (!ownFrame()) break;
            const LRESULT hit = DefWindowProcW(hwnd_, msg, wParam, lParam);
            return hit == HTCLIENT ? hitTestFrame({ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) }) : hit;
        }
        case WM_NCMOUSEMOVE:
        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
        case WM_NCLBUTTONUP:
            if (handleFrameButton(msg, wParam, lParam)) return 0;
            break;
        case WM_NCMOUSELEAVE:
            handleFrameButton(msg, HTNOWHERE, lParam);
            break;
        case WM_NCRBUTTONUP:   // the window menu, as a title bar has it
            if (wParam == HTCAPTION) {
                HMENU menu = GetSystemMenu(hwnd_, FALSE);
                const bool zoomed = IsZoomed(hwnd_);
                EnableMenuItem(menu, SC_RESTORE, zoomed ? MF_ENABLED : MF_GRAYED);
                EnableMenuItem(menu, SC_MAXIMIZE, zoomed ? MF_GRAYED : MF_ENABLED);
                EnableMenuItem(menu, SC_MOVE, zoomed ? MF_GRAYED : MF_ENABLED);
                EnableMenuItem(menu, SC_SIZE, zoomed ? MF_GRAYED : MF_ENABLED);
                const int cmd = TrackPopupMenu(menu, TPM_RETURNCMD, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam), 0, hwnd_, nullptr);
                if (cmd) PostMessageW(hwnd_, WM_SYSCOMMAND, static_cast<WPARAM>(cmd), 0);
                return 0;
            }
            break;
        case WM_SETCURSOR: {
            if (LOWORD(lParam) == HTCLIENT) {
                shell_->setCursor(app_->cursorShape());
                return TRUE;
            }
            break;
        }
        case WM_MOUSELEAVE:
            if (!frameHot_) app_->onMouseLeave();   // it only moved on to one of the window's own buttons
            return 0;
        case WM_KILLFOCUS:
            static_cast<WinShell*>(shell_.get())->placeCaret(false);
            app_->onFocusChanged(false);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wParam) != WA_INACTIVE) {
                app_->onFocusChanged(true);
            }
            break;
        case WM_SETFOCUS:
            static_cast<WinShell*>(shell_.get())->placeCaret(true);
            app_->onFocusChanged(true);
            if (afterFocus_.startsTimer()) SetTimer(hwnd_, kAfterFocusTimer, 1500, nullptr);
            break;
        case WM_SYSCOMMAND: {
            app_->settlePanel();   // the size that is minimized or maximized from is a whole one
            if ((wParam & 0xFFF0) == SC_MINIMIZE && identity_.settings().minimizeToTray) {
                ShowWindow(hwnd_, SW_HIDE);
                return 0;
            }
            break;
        }
        case WM_CLOSE: {
            app_->settlePanel();
            if (identity_.settings().minimizeToTray) {
                ShowWindow(hwnd_, SW_HIDE);
                return 0;
            }
            requestClose();
            return 0;
        }
        case WM_COMMAND: {
            WORD cmdId = LOWORD(wParam);
            if (cmdId == IDM_TRAY_RESTORE) {
                restoreFromTray();
                return 0;
            } else if (cmdId == IDM_TRAY_COPY_ID) {
                app_->copyDeskId();
                return 0;
            } else if (cmdId == IDM_TRAY_MUTE) {
                app_->toggleNotificationsMuted();
                return 0;
            } else if (cmdId == IDM_TRAY_EXIT) {
                requestClose();
                return 0;
            }
            break;
        }
        case WM_TRAYICON: {
            UINT event = LOWORD(lParam);
            switch (event) {
                case WM_LBUTTONUP:
                case WM_LBUTTONDBLCLK:
                case NIN_SELECT:
                case NIN_KEYSELECT:
                case NIN_BALLOONUSERCLICK: {
                    NotificationManager* notif = app_->notifications();
                    NotificationType nType = notif ? notif->lastNotificationType() : NotificationType::GeneralInfo;
                    restoreFromTray(nType);
                    if (notif) notif->clearLastNotificationType();
                    return 0;
                }
                case WM_RBUTTONUP:
                case WM_CONTEXTMENU: {
                    POINT pt;
                    if (!GetCursorPos(&pt)) {
                        pt.x = static_cast<short>(LOWORD(wParam));
                        pt.y = static_cast<short>(HIWORD(wParam));
                    }
                    if (NotificationManager* notif = app_->notifications()) {
                        notif->showContextMenu(pt.x, pt.y, app_->trayStatusText());
                    }
                    return 0;
                }
            }
            return 0;
        }
        case WM_DPICHANGED: {
            monitorDpi_ = HIWORD(wParam);
            if (monitorDpi_ == 0) monitorDpi_ = 96;
            const RECT* suggested = reinterpret_cast<const RECT*>(lParam);
            updateDpi(MonitorFromRect(suggested, MONITOR_DEFAULTTONEAREST));
            SetWindowPos(hwnd_, nullptr, suggested->left, suggested->top,
                         suggested->right - suggested->left, suggested->bottom - suggested->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (renderTarget_) renderTarget_->SetDpi(static_cast<float>(dpi_), static_cast<float>(dpi_));
            app_->settlePanel();   // the window is not where the last step left it: the rest comes at once, in the new size
            shell_->invalidate();
            return 0;
        }
        case WM_SIZE: {
            fillStrip();   // first: resizing the render target below takes a moment
            if (renderTarget_) {
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                D2D1_SIZE_U sz = D2D1::SizeU(std::max<UINT32>(1, rc.right - rc.left),
                                             std::max<UINT32>(1, rc.bottom - rc.top));
                HRESULT hr = hwndTarget_ ? hwndTarget_->Resize(sz) : S_OK;
                if (hr == D2DERR_RECREATE_TARGET) {
                    discardDeviceResources();
                    shell_->invalidate();
                }
            }
            app_->onResized();
            return 0;
        }
        // Another monitor may have room for a bigger or only a smaller window, also with the same DPI. Not while the
        // user still drags it.
        case WM_ENTERSIZEMOVE:
            app_->settlePanel();
            draggingFrame_ = true;
            return 0;
        case WM_EXITSIZEMOVE:
        case WM_MOVE:
            if (msg == WM_EXITSIZEMOVE) draggingFrame_ = false;
            if (monitor_ && !draggingFrame_ && !IsIconic(hwnd_) && MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST) != monitor_) applyTextSize();
            return 0;
        case WM_CAPTURECHANGED:
            app_->onCaptureLost();
            return 0;
        case WM_TIMER:
            if (wParam == kAfterFocusTimer) {
                KillTimer(hwnd_, kAfterFocusTimer);
                afterFocus_.timerFired();
                return 0;
            }
            app_->onTick();
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            onPaint();
            EndPaint(hwnd_, &ps);
            return 0;
        }
        case WM_ERASEBKGND:
            return 1;

        case WM_MOUSEMOVE:
            handleFrameButton(msg, HTCLIENT, lParam);
            app_->onMouseMove(toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_LBUTTONDOWN:
            SetFocus(hwnd_);
            app_->onMouseButton(MouseButtonId::Left, true, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_LBUTTONUP:
            app_->onMouseButton(MouseButtonId::Left, false, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_RBUTTONDOWN:
            app_->onMouseButton(MouseButtonId::Right, true, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_RBUTTONUP:
            app_->onMouseButton(MouseButtonId::Right, false, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MBUTTONDOWN:
            app_->onMouseButton(MouseButtonId::Middle, true, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MBUTTONUP:
            app_->onMouseButton(MouseButtonId::Middle, false, toDip(GET_X_LPARAM(lParam)), toDip(GET_Y_LPARAM(lParam)));
            return 0;

        case WM_MOUSEWHEEL: {
            POINT pt{ GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };   // screen coordinates
            ScreenToClient(hwnd_, &pt);
            app_->onWheel(0.0f, static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)), toDip(pt.x), toDip(pt.y));
            return 0;
        }

        case WM_CHAR: {
            // WM_CHAR sends UTF-16 units one at a time; join surrogate pairs before handing over UTF-8.
            char32_t cp = 0;
            if (charAssembler_.push(static_cast<char16_t>(wParam), cp)) {
                app_->onText(textinput::encodeUtf8(cp));
            }
            return 0;
        }

        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
        case WM_KEYUP:
        case WM_SYSKEYUP: {
            KeyEvent e{};
            e.vk = static_cast<uint16_t>(wParam);
            e.scan = static_cast<uint16_t>((lParam >> 16) & 0xFF);
            e.down = (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN);
            e.extended = (lParam & (1 << 24)) != 0;
            app_->onKey(e);
            return 0;
        }
        case WM_DROPFILES:
            onDropFiles(reinterpret_cast<HDROP>(wParam));
            return 0;

        case WM_COPYDATA: {   // from a second copy of the app, or from any other program
            const auto* data = reinterpret_cast<const COPYDATASTRUCT*>(lParam);
            // A normal copy cannot show the window of an elevated one itself
            if (data && data->dwData == ShortcutManager::kConnectRequest) shell_->setWindowPresence(ui::WindowPresence::Shown);
            const std::string deskId = ShortcutManager::readConnectRequest(data);
            if (deskId.empty()) return FALSE;
            app_->askToConnect(deskId);
            return TRUE;
        }

        case WM_DESK_UPDATE_CHECK_DONE: {
            std::unique_ptr<UpdateInfo> info(reinterpret_cast<UpdateInfo*>(wParam));
            if (info) app_->onUpdateCheckDone(*info, lParam != 0);
            shell_->invalidate();
            return 0;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = dipToPx(kMinWidthDips, dpi_);
            mmi->ptMinTrackSize.y = dipToPx(kMinHeightDips, dpi_);
            return 0;
        }

        case WM_APP_SCRATCHPAD_UPDATE: {
            std::unique_ptr<ScratchpadUpdatePayload> own(reinterpret_cast<ScratchpadUpdatePayload*>(wParam));
            if (own) app_->onScratchpadUpdate(*own);
            return 0;
        }

        case WM_APP_COMMAND_PALETTE: {
            std::unique_ptr<CommandPaletteOutputPayload> own(reinterpret_cast<CommandPaletteOutputPayload*>(wParam));
            if (own) app_->onCommandPaletteOutput(*own);
            return 0;
        }

        case WM_APP_UPDATE_PROGRESS: {
            std::unique_ptr<UpdateProgressData> own(reinterpret_cast<UpdateProgressData*>(wParam));
            if (own) app_->onUpdateProgress(*own);
            return 0;
        }

        case WM_APP_FRAME_READY:
            app_->onFrameReady();
            return 0;

        case WM_APP_VERSION_MISMATCH: {
            std::unique_ptr<VersionMismatchData> own(reinterpret_cast<VersionMismatchData*>(wParam));
            if (own && app_) app_->onPeerVersionMismatch(own->hostVer, own->viewerVer);
            return 0;
        }

        case WM_APP_VERSION_UPGRADE: {
            std::unique_ptr<std::string> own(reinterpret_cast<std::string*>(wParam));
            if (own && app_) app_->onVersionUpgradeNotice(*own);
            return 0;
        }

        case WM_APP_FORCE_QUIT:
            requestClose();
            return 0;

        case WM_DESTROY:
            KillTimer(hwnd_, 1);
            if (shell_) static_cast<WinShell*>(shell_.get())->cancelUpdates();
            unregisterNetworkCallbacks();
            if (app_) app_->onWindowDestroyed();
            hwnd_ = nullptr;
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

// ---------------- Main Paint Orchestrator ----------------

void CppDeskWindow::onPaint() {
    if (!d2dFactory_ || !d2dCanvas_) return;

    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    float dt = (qpcFreq_ > 0)
        ? static_cast<float>(now.QuadPart - lastQpcCounter_) / static_cast<float>(qpcFreq_)
        : 0.016f;
    lastQpcCounter_ = now.QuadPart;

    const D2D1_SIZE_F clientDips = clientSizeDips();

    if (!renderTarget_) {
        D2D1_RENDER_TARGET_PROPERTIES rtProps = D2D1::RenderTargetProperties();
        rtProps.type = identity_.settings().hardwareAcceleration
            ? D2D1_RENDER_TARGET_TYPE_DEFAULT
            : D2D1_RENDER_TARGET_TYPE_SOFTWARE;
        // Target DPI = window DPI, so every layout number is a DIP and Direct2D scales it to pixels.
        rtProps.dpiX = static_cast<float>(dpi_);
        rtProps.dpiY = static_cast<float>(dpi_);
        D2D1_HWND_RENDER_TARGET_PROPERTIES hwndProps = D2D1::HwndRenderTargetProperties(hwnd_, clientSizePx());
        if (FAILED(d2dFactory_->CreateHwndRenderTarget(rtProps, hwndProps, &hwndTarget_)) || !hwndTarget_) {
            return;
        }
        renderTarget_ = hwndTarget_;
        d2dCanvas_->attach(renderTarget_, 1.0f);
    }

    app_->render(*d2dCanvas_, clientDips.width, clientDips.height, dt);
    if (d2dCanvas_->consumeRecreateNeeded()) {
        discardDeviceResources();
        shell_->invalidate();
    } else if (app_->wantsAnimationFrame()) {
        shell_->invalidate();
    }
}


D2D1_SIZE_U CppDeskWindow::clientSizePx() const {
    RECT rc{};
    if (hwnd_) GetClientRect(hwnd_, &rc);
    return D2D1::SizeU(static_cast<UINT32>(std::max<LONG>(1, rc.right - rc.left)),
                       static_cast<UINT32>(std::max<LONG>(1, rc.bottom - rc.top)));
}

D2D1_SIZE_F CppDeskWindow::clientSizeDips() const {
    if (snapshotMode_) return D2D1::SizeF(snapshotWidth_, snapshotHeight_);
    D2D1_SIZE_U px = clientSizePx();
    return D2D1::SizeF(pxToDip(static_cast<float>(px.width), dpi_), pxToDip(static_cast<float>(px.height), dpi_));
}

void CppDeskWindow::onDropFiles(HDROP hDrop) {
    POINT pt{};
    DragQueryPoint(hDrop, &pt);
    std::vector<std::string> paths;
    UINT count = DragQueryFileW(hDrop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        UINT len = DragQueryFileW(hDrop, i, nullptr, 0);
        if (len == 0) continue;
        std::wstring wPath(static_cast<size_t>(len) + 1, L'\0');
        UINT written = DragQueryFileW(hDrop, i, wPath.data(), len + 1);
        if (written > 0) {
            wPath.resize(written);
            paths.emplace_back(wideToUtf8(wPath.c_str()));
        }
    }
    DragFinish(hDrop);
    // DragQueryPoint returns physical client pixels; the UI works in DIPs.
    app_->onFilesDropped(paths, toDip(pt.x), toDip(pt.y));
}

bool CppDeskWindow::setFullscreenWindow(bool on) {
    app_->settlePanel();   // the place that is come back to has a whole width
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(hwnd_, GWL_STYLE));
    if (on) {
        savedWindowPlacement_.length = sizeof(WINDOWPLACEMENT);
        MONITORINFO mi{};
        mi.cbSize = sizeof(mi);
        if (GetWindowPlacement(hwnd_, &savedWindowPlacement_) &&
            GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTOPRIMARY), &mi)) {
            SetWindowLongPtrW(hwnd_, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
            SetWindowPos(hwnd_, HWND_TOP,
                         mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left,
                         mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            return true;
        }
        return false;
    } else {
        SetWindowLongPtrW(hwnd_, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
        SetWindowPlacement(hwnd_, &savedWindowPlacement_);
        SetWindowPos(hwnd_, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
        return true;
    }
}



// Where the window stands without and with that width, into widening_ and widthPlacedAt_. false: it cannot change
bool CppDeskWindow::planWidth(float dips) {
    if (!widthCanChange()) return false;
    RECT outer{}, seen{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetWindowRect(hwnd_, &outer) || !GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    // The edges that resize are part of the window but not seen: a window at the edge of the screen hangs over it by them
    if (FAILED(DwmGetWindowAttribute(hwnd_, DWMWA_EXTENDED_FRAME_BOUNDS, &seen, sizeof(seen))) || IsRectEmpty(&seen)) seen = outer;
    ui::Rect work = WinShell::toRect(mi.rcWork);
    work.left -= static_cast<float>(seen.left - outer.left);
    work.right += static_cast<float>(outer.right - seen.right);
    if (!widening_.plan(WinShell::toRect(outer), work, static_cast<float>(dipToPx(dips, dpi_)), static_cast<float>(dipToPx(kMinWidthDips, dpi_)))) return false;
    widthPlacedAt_ = outer;
    return true;
}

// Full screen, maximized, minimized or snapped to a side or a corner. Windows 10 1903 and later say the last
bool CppDeskWindow::widthCanChange() const {
    static const auto isArranged = reinterpret_cast<BOOL(WINAPI*)(HWND)>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "IsWindowArranged")));
    return ownFrame() && !IsZoomed(hwnd_) && !IsIconic(hwnd_) && !(isArranged && isArranged(hwnd_));
}

// false: the system did not do it, and the window is where it was
bool CppDeskWindow::placeWidth(const ui::Rect& to) {
    const RECT was = widthPlacedAt_;
    const auto place = [&](int left, int w) {
        RECT now{};
        // Moved and sized apart: done in one, the picture stays where it was on the screen and black is uncovered
        // beside it. SWP_DEFERERASE: else what is new shows black for a moment.
        return SetWindowPos(hwnd_, nullptr, left, was.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE) &&
               SetWindowPos(hwnd_, nullptr, 0, 0, w, was.bottom - was.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_DEFERERASE) &&
               GetWindowRect(hwnd_, &now) && now.left == left && now.right - now.left == w;
    };
    if (place(static_cast<int>(to.left), static_cast<int>(to.right - to.left))) {
        GetWindowRect(hwnd_, &widthPlacedAt_);
        return true;
    }
    place(was.left, was.right - was.left);
    return false;
}

bool CppDeskWindow::widenWindow(float dips) {
    return planWidth(dips) && placeWidth(widening_.at(dips > 0.0f ? 1.0f : 0.0f));
}

bool CppDeskWindow::stretchWindow(float open, ui::Color behind) {
    RECT now{}, before{};
    // Moved or sized by anyone else since the last step: it is no longer ours to place
    if (!widthCanChange() || !GetWindowRect(hwnd_, &now) || !EqualRect(&now, &widthPlacedAt_)) return false;
    const auto byte = [](float v) { return static_cast<BYTE>(std::lround(v * 255.0f)); };
    stripColour_ = RGB(byte(behind.r), byte(behind.g), byte(behind.b));
    DwmFlush();   // just after the screen has put a picture together: the new edge is painted before it does so again
    GetClientRect(hwnd_, &before);
    stripFrom_ = before.right;
    const bool placed = placeWidth(widening_.at(open));
    stripFrom_ = -1;
    return placed;
}

// Direct2D draws a little later, and until then what is new would be black: it gets the panel's colour at once
void CppDeskWindow::fillStrip() {
    RECT strip{};
    GetClientRect(hwnd_, &strip);
    if (stripFrom_ < 0 || strip.right <= stripFrom_) return;
    strip.left = stripFrom_;
    HDC dc = GetDC(hwnd_);
    HBRUSH brush = CreateSolidBrush(stripColour_);
    FillRect(dc, &strip, brush);
    DeleteObject(brush);
    ReleaseDC(hwnd_, dc);
    GdiFlush();
}

void CppDeskWindow::restoreFromTray(NotificationType contextType) {
    ShowWindow(hwnd_, SW_SHOW);
    if (IsIconic(hwnd_)) {
        ShowWindow(hwnd_, SW_RESTORE);
    }
    SetWindowPos(hwnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetForegroundWindow(hwnd_);
    app_->restoreFromTray(contextType);
}



// ---------------- Offscreen UI Snapshots (regression checks) ----------------

namespace {

bool writeBmp32(const std::wstring& path, const uint8_t* bgra, UINT width, UINT height, UINT stride) {
    BITMAPFILEHEADER bfh{};
    BITMAPINFOHEADER bih{};
    const DWORD imageBytes = width * height * 4;
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(bfh) + sizeof(bih);
    bfh.bfSize = bfh.bfOffBits + imageBytes;
    bih.biSize = sizeof(bih);
    bih.biWidth = static_cast<LONG>(width);
    bih.biHeight = -static_cast<LONG>(height);   // top-down
    bih.biPlanes = 1;
    bih.biBitCount = 32;
    bih.biCompression = BI_RGB;
    bih.biSizeImage = imageBytes;
    std::ofstream out(std::filesystem::path(path), std::ios::binary | std::ios::trunc);
    if (!out) return false;
    out.write(reinterpret_cast<const char*>(&bfh), sizeof(bfh));
    out.write(reinterpret_cast<const char*>(&bih), sizeof(bih));
    for (UINT y = 0; y < height; ++y) {
        out.write(reinterpret_cast<const char*>(bgra + static_cast<size_t>(y) * stride), width * 4);
    }
    return static_cast<bool>(out);
}

} // namespace

int CppDeskWindow::runUiSnapshots(IdentityManager& identity, NetworkEngine& network, const std::wstring& outDir,
                                  bool record, int width, int height, int textSize) {
    if ((width != 0 || height != 0) && (width < 640 || width > 3840 || height < 480 || height > 2160)) return 0;
    if (textSize < -1 || textSize > 3) return 0;
    const float dipW = width > 0 ? static_cast<float>(width) : kSnapshotWidth;
    const float dipH = height > 0 ? static_cast<float>(height) : kSnapshotHeight;
    const float scale = textSize >= 0 ? textScale(static_cast<uint8_t>(textSize), 1.5f) : 1.0f;
    const unsigned snapDpi = static_cast<unsigned>(std::lround(96.0f * scale));
    const UINT pxW = static_cast<UINT>(dipToPx(dipW, snapDpi)), pxH = static_cast<UINT>(dipToPx(dipH, snapDpi));
    if (textSize >= 0) {
        AppSettings s = identity.settings();
        s.textSize = static_cast<uint8_t>(textSize);
        identity.updateSettings(s);
    }

    std::error_code ec;
    std::filesystem::create_directories(outDir, ec);

    IWICImagingFactory* wic = nullptr;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    if (!wic) return 0;

    int written = 0;
    std::string timings;   // average frame time per state, for before/after performance checks
    LARGE_INTEGER qpcFreq{};
    QueryPerformanceFrequency(&qpcFreq);
    for (const auto& name : AppUi::snapshotStateNames()) {
        CppDeskWindow w(identity, network, "");
        w.snapshotMode_ = true;
        w.snapshotWidth_ = dipW;
        w.snapshotHeight_ = dipH;
        w.dpi_ = snapDpi;
        if (!w.initGraphics()) continue;

        IWICBitmap* bitmap = nullptr;
        wic->CreateBitmap(pxW, pxH, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &bitmap);
        if (!bitmap) continue;
        D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
            D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED),
            static_cast<float>(snapDpi), static_cast<float>(snapDpi));
        if (FAILED(w.d2dFactory_->CreateWicBitmapRenderTarget(bitmap, props, &w.renderTarget_)) || !w.renderTarget_) {
            bitmap->Release();
            continue;
        }
        w.d2dCanvas_->attach(w.renderTarget_, 1.0f);
        ui::RecordingCanvas recorder;
        ui::Canvas& canvas = record ? static_cast<ui::Canvas&>(recorder) : static_cast<ui::Canvas&>(*w.d2dCanvas_);

        w.app_->applySnapshotState(name);
        // Settle every spring at a fixed step; the snapshot state holds animation time still.
        constexpr double kDt = 1.0 / 60.0;
        constexpr int kFrames = 150;
        constexpr int kTimedFrom = 50;   // time only the settled frames
        double drawSeconds = 0.0;
        for (int frame = 0; frame < kFrames; ++frame) {
            LARGE_INTEGER t0{}, t1{};
            QueryPerformanceCounter(&t0);
            w.app_->render(canvas, dipW, dipH, kDt);
            QueryPerformanceCounter(&t1);
            if (frame >= kTimedFrom && qpcFreq.QuadPart > 0) {
                drawSeconds += static_cast<double>(t1.QuadPart - t0.QuadPart) / static_cast<double>(qpcFreq.QuadPart);
            }
        }
        char line[96];
        std::snprintf(line, sizeof(line), "%s %.3f ms\n", name.c_str(), 1000.0 * drawSeconds / (kFrames - kTimedFrom));
        timings += line;

        if (record) {
            std::ofstream ops(std::filesystem::path(outDir) / (name + ".ops.txt"), std::ios::binary | std::ios::trunc);
            ops << recorder.serialize();
            if (ops) ++written;
        } else {
            WICRect rc{ 0, 0, static_cast<INT>(pxW), static_cast<INT>(pxH) };
            IWICBitmapLock* lock = nullptr;
            if (SUCCEEDED(bitmap->Lock(&rc, WICBitmapLockRead, &lock)) && lock) {
                UINT stride = 0, size = 0;
                BYTE* data = nullptr;
                lock->GetStride(&stride);
                lock->GetDataPointer(&size, &data);
                std::wstring path = (std::filesystem::path(outDir) / (name + ".bmp")).wstring();
                if (data && writeBmp32(path, data, rc.Width, rc.Height, stride)) ++written;
                lock->Release();
            }
        }
        w.app_.reset();
        w.releaseGraphics();
        bitmap->Release();
        network.injectViewerFrameForTest({}, 0, 0);
    }
    {
        AppSettings s = identity.settings();
        s.darkTheme = false;
        identity.updateSettings(s);
    }
    wic->Release();
    std::ofstream(std::filesystem::path(outDir) / "timings.txt", std::ios::trunc) << timings;
    return written;
}

} // namespace cppdesk
