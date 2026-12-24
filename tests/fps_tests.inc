// Frame rate: the chosen rate is the one that comes out

// Made-up times: each frame works for 12 ms, then sleeps until the pacer's next wake
void testFramePacerHoldsEachRate() {
    std::cout << "[FPS] the pacer holds 15, 30, 45 and 60...\n" << std::flush;
    using namespace std::chrono;
    for (const int fps : {15, 30, 45, 60}) {
        FramePacer pacer;
        steady_clock::time_point now{hours(1)};
        auto frame = [&] {
            now += milliseconds(12);
            now = std::max(now, pacer.nextWake(now, static_cast<uint8_t>(fps)));
        };
        frame();   // the first one starts the clock
        const auto start = now;
        for (int i = 0; i < 600; ++i) frame();
        const double offMs = duration<double, std::milli>(now - start).count() - 600'000.0 / fps;
        if (std::abs(offMs) > 1.0) std::cout << "  " << fps << " FPS: off by " << offMs << " ms\n";
        TEST_ASSERT(std::abs(offMs) <= 1.0);
    }
}

void testFramePacerAfterStall() {
    std::cout << "[FPS] the pacer does not catch up after a stall...\n" << std::flush;
    using namespace std::chrono;
    const auto isAbout = [](steady_clock::duration a, double ms) { return std::abs(duration<double, std::milli>(a).count() - ms) < 0.01; };
    FramePacer pacer;
    steady_clock::time_point now{hours(1)};
    now = pacer.nextWake(now, 60);
    now = pacer.nextWake(now, 60);
    now += milliseconds(500);
    TEST_ASSERT(pacer.nextWake(now, 60) == now);
    for (int i = 0; i < 5; ++i) {
        const auto wake = pacer.nextWake(now, 60);
        TEST_ASSERT(isAbout(wake - now, 1000.0 / 60));
        now = wake;
    }
    auto wake = pacer.nextWake(now, 30);   // a new rate counts from the next frame
    TEST_ASSERT(isAbout(wake - now, 1000.0 / 30));
    now = wake;
    wake = pacer.nextWake(now, 45);
    TEST_ASSERT(isAbout(wake - now, 1000.0 / 45));

    // A frame that is only a little late is made up for, so the average holds
    now = wake + milliseconds(20);
    TEST_ASSERT(isAbout(pacer.nextWake(now, 45) - wake, 1000.0 / 45));
}

void testFrameSleepIsAccurate() {
    std::cout << "[FPS] the wait for the next frame ends on time...\n" << std::flush;
    using namespace std::chrono;
#if defined(_WIN32)
    timeBeginPeriod(1);   // as WinMain does
#endif
    FramePacer pacer;
    std::vector<double> lateMs;
    for (int i = 0; i < 60; ++i) {
        const auto due = pacer.nextWake(steady_clock::now(), 60);
        sleepUntilFrame(due);
        lateMs.push_back(std::abs(duration<double, std::milli>(steady_clock::now() - due).count()));
    }
#if defined(_WIN32)
    timeEndPeriod(1);
#endif
    std::sort(lateMs.begin(), lateMs.end());
    if (lateMs[30] >= 4.0) std::cout << "  usually off by " << lateMs[30] << " ms\n";
    TEST_ASSERT(lateMs[30] < 4.0);   // the usual frame: a busy PC may delay single ones
}

void testSharedMonitorPlace() {
    std::cout << "[FPS] the pointer follows a monitor that moves...\n" << std::flush;
    MonitorDesc desc, now;
    desc.x = 1920;
    now.x = 2560;
    now.y = -120;
    TEST_ASSERT(!net_detail::updateSharedMonitor(desc, now, 1920, 1080));   // same size: nothing for the viewer
    TEST_ASSERT(desc.x == 2560 && desc.y == -120 && desc.width == 1920 && desc.height == 1080);
    TEST_ASSERT(net_detail::updateSharedMonitor(desc, now, 1280, 720));
    TEST_ASSERT(desc.x == 2560 && desc.width == 1280 && desc.height == 720);
    TEST_ASSERT(!net_detail::updateSharedMonitor(desc, now, 1280, 720));
}

#if defined(_WIN32)
// A window of one colour on the primary monitor, kept in front
struct FpsColourWindow {
    static constexpr int kSize = 160;
    HWND hwnd = nullptr;
    explicit FpsColourWindow(const wchar_t* title, COLORREF colour) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"CppDeskFpsTest";
        RegisterClassW(&wc);
        hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, title, WS_POPUP,
                               40, 40, kSize, kSize, nullptr, nullptr, wc.hInstance, nullptr);
        ShowWindow(hwnd, SW_SHOWNOACTIVATE);
        paint(colour);
    }
    ~FpsColourWindow() { DestroyWindow(hwnd); }
    void paint(COLORREF colour) {
        const HDC dc = GetDC(hwnd);
        const HBRUSH brush = CreateSolidBrush(colour);
        const RECT all{ 0, 0, kSize, kSize };
        FillRect(dc, &all, brush);
        DeleteObject(brush);
        ReleaseDC(hwnd, dc);
        GdiFlush();
    }
    // The middle of the window in the capturer's last picture
    bool shownIn(const ScreenCapturer& c, COLORREF colour) const { return shownIn(c, colour, c.currentMonitor()); }
    bool shownIn(const ScreenCapturer& c, COLORREF colour, const MonitorDesc& monitor) const {
        RECT r{};
        GetWindowRect(hwnd, &r);
        const int x = (r.left + r.right) / 2 - monitor.x, y = (r.top + r.bottom) / 2 - monitor.y;
        const uint8_t* p = &c.currentFrameBgra()[(static_cast<size_t>(y) * c.frameWidth() + x) * 4];
        return std::abs(p[0] - GetBValue(colour)) < 8 && std::abs(p[1] - GetGValue(colour)) < 8 && std::abs(p[2] - GetRValue(colour)) < 8;
    }
};

struct FpsGrab {
    ScreenCapturer capturer;
    std::vector<EncodedTile> tiles;
    bool once(bool refresh = false) {
        bool keyframe = false;
        CursorState cursor;
        return capturer.captureDirtyTiles(refresh, QualityPreset::Balanced, tiles, keyframe, cursor);
    }
    bool until(const std::function<bool()>& done, int ms = 3000) {
        const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms);
        while (std::chrono::steady_clock::now() < end) {
            if (once() && done()) return true;
        }
        return false;
    }
};

// Not every Windows can do it: a CI runner may have no graphics device
bool fpsWgcWorksHere() {
    WgcCapture probe;
    return probe.start(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY));
}

void testWgcCapture() {
    std::cout << "[FPS] Windows Graphics Capture on its own...\n" << std::flush;
    WgcCapture wgc;
    std::vector<uint8_t> px;
    int w = 0, h = 0;
    bool isNew = true;
    TEST_ASSERT(!wgc.start(nullptr) && !wgc.running());
    TEST_ASSERT(!wgc.copyLatest(px, w, h, isNew) && !isNew && px.empty());
    if (!wgc.start(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY))) {
        std::cout << "  not available here\n";
        return;
    }
    FpsColourWindow window(L"fps", RGB(200, 40, 90));
    TEST_ASSERT(fixHWait([&] { return wgc.copyLatest(px, w, h, isNew) && isNew; }));
    TEST_ASSERT(w == GetSystemMetrics(SM_CXSCREEN) && h == GetSystemMetrics(SM_CYSCREEN) && px.size() == static_cast<size_t>(w) * h * 4);

    // Nothing new: the picture is left alone
    TEST_ASSERT(fixHWait([&] {
        px.assign(4, 77);
        return wgc.copyLatest(px, w, h, isNew) && !isNew;
    }));
    TEST_ASSERT(px == std::vector<uint8_t>(4, 77));
    wgc.stop();
    TEST_ASSERT(!wgc.running() && !wgc.copyLatest(px, w, h, isNew) && !isNew);

    // Started, but no picture ever comes: it gives up
    TEST_ASSERT(wgc.start(MonitorFromPoint({ 0, 0 }, MONITOR_DEFAULTTOPRIMARY)));
    wgc.withholdPicturesForTest();
    const uint64_t from = GetTickCount64();
    while (wgc.running() && GetTickCount64() - from < 3000) TEST_ASSERT(!wgc.copyLatest(px, w, h, isNew));
    TEST_ASSERT(!wgc.running() && GetTickCount64() - from > 500);
}

void testCaptureOrder() {
    std::cout << "[FPS] duplication refused: WGC, then GDI...\n" << std::flush;
    const bool wgcWorks = fpsWgcWorksHere();
    const COLORREF red = RGB(200, 40, 90), blue = RGB(30, 60, 220);
    FpsColourWindow window(L"fps", red);
    FpsGrab g;

    g.capturer.refuseDuplicationForTest(true);
    TEST_ASSERT(g.once(true) && !g.tiles.empty());
    TEST_ASSERT(g.capturer.usingWgc() == wgcWorks && !g.capturer.usingDxgi());
    TEST_ASSERT(g.until([&] { return window.shownIn(g.capturer, red); }));
    window.paint(blue);
    TEST_ASSERT(g.until([&] { return window.shownIn(g.capturer, blue); }));
    if (wgcWorks) {
        TEST_ASSERT(g.until([&] { return g.tiles.empty(); }));   // nothing new, nothing sent
        g.until([] { return false; }, 1500);                     // neither a still screen nor trying duplication again ends it
        TEST_ASSERT(g.capturer.usingWgc());
    }

    g.capturer.selectMonitor(-1);   // all displays: always GDI
    TEST_ASSERT(g.once() && !g.capturer.usingWgc() && g.capturer.hasGdiCachedResources());

    FpsGrab f;
    f.capturer.refuseDuplicationForTest(false);
    TEST_ASSERT(f.once(true) && !f.tiles.empty());
    TEST_ASSERT(!f.capturer.usingWgc() && !f.capturer.usingDxgi() && f.capturer.hasGdiCachedResources());
    TEST_ASSERT(window.shownIn(f.capturer, blue));
    if (wgcWorks) TEST_ASSERT(f.until([&] { return f.capturer.usingWgc() || f.capturer.usingDxgi(); }));   // tried again
}

void testCloakCoversWgc() {
    std::cout << "[FPS] the privacy cloak covers what WGC captures...\n" << std::flush;
    if (!fpsWgcWorksHere()) {
        std::cout << "  not available here\n";
        return;
    }
    const COLORREF red = RGB(200, 40, 90), blue = RGB(30, 60, 220);
    FpsColourWindow window(L"fps payroll", red);
    FpsGrab g;
    g.capturer.privacyCloak().setCustomKeywords("fps payroll");
    g.capturer.privacyCloak().setEnabled(true);
    g.capturer.refuseDuplicationForTest(true);
    int shown = 0, frames = 0;
    g.until([&] {
        window.paint(++frames % 2 ? red : blue);
        shown += window.shownIn(g.capturer, red) || window.shownIn(g.capturer, blue);
        return false;
    }, 800);
    g.until([&] {   // and while nothing changes
        shown += window.shownIn(g.capturer, red) || window.shownIn(g.capturer, blue);
        return false;
    }, 300);
    TEST_ASSERT(g.capturer.usingWgc() && frames > 5 && shown == 0);
    TEST_ASSERT(window.shownIn(g.capturer, RGB(0x1E, 0x1E, 0x1E)));

    // The monitor gets another place in the layout, at the same size: the cover follows
    const MonitorDesc place = g.capturer.currentMonitor();
    g.capturer.misplaceMonitorForTest();
    g.until([&] {
        window.paint(++frames % 2 ? red : blue);
        shown += window.shownIn(g.capturer, red, place) || window.shownIn(g.capturer, blue, place);
        return false;
    }, 500);
    TEST_ASSERT(g.capturer.usingWgc() && shown == 0);
    TEST_ASSERT(window.shownIn(g.capturer, RGB(0x1E, 0x1E, 0x1E), place));
    TEST_ASSERT(g.capturer.currentMonitor().x == place.x && g.capturer.currentMonitor().y == place.y);
    g.capturer.privacyCloak().setEnabled(false);
    TEST_ASSERT(g.until([&] {
        window.paint(++frames % 2 ? red : blue);
        return window.shownIn(g.capturer, red) || window.shownIn(g.capturer, blue);
    }));
}
#endif

void testFps() {
    testFramePacerHoldsEachRate();
    testFramePacerAfterStall();
    testFrameSleepIsAccurate();
    testSharedMonitorPlace();
#if defined(_WIN32)
    testWgcCapture();
    testCaptureOrder();
    testCloakCoversWgc();
#endif
}
