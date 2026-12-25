// X11 screen capture between pictures, and the name Windows shows on notifications.

// Windows shows the exe's FileDescription as the sender of its notifications, so it is the name alone.
void testNotificationName() {
    std::cout << "[TEST] The exe is described as just CppDesk..." << std::endl;
#if defined(CPPDESK_SOURCE_DIR)
    const std::filesystem::path src = std::filesystem::path(CPPDESK_SOURCE_DIR) / "src";
#else
    const std::filesystem::path src = "src";
#endif
    auto between = [&](const char* name, const std::string& open, const std::string& close) {
        std::ifstream in(src / name, std::ios::binary);
        const std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        const size_t at = text.find(open);
        const size_t from = at == std::string::npos ? text.size() : at + open.size();
        return text.substr(from, text.find(close, from) - from);
    };
    TEST_ASSERT(between("cppdesk.rc", "\"FileDescription\", \"", "\"") == "CppDesk");
    TEST_ASSERT(between("cppdesk.manifest", "<description>", "</description>") == "CppDesk");
}

// The monitors changed: the shared one stays the shared one, whatever its number, place or size is now
void testSharedMonitorAfterChange() {
    std::cout << "[TEST] The shared monitor is found again after the monitors change..." << std::endl;
    auto monitor = [](int index, const char* name, int x, int w, bool isVirtual = false) {
        MonitorDesc m;
        m.index = index;
        m.name = name;
        m.x = x;
        m.y = 0;
        m.width = w;
        m.height = 1080;
        m.isVirtual = isVirtual;
        return m;
    };
    const MonitorDesc was = monitor(1, "DP-1", 1920, 1920);
    auto now = [&](const std::vector<MonitorDesc>& list, const char* picked = "DP-1") { return ScreenCapturer::findMonitorAgain(list, was, picked); };
    TEST_ASSERT(now({ monitor(0, "HDMI-1", 0, 1920), monitor(1, "DP-1", 1920, 1280) }) == 1);      // another size
    TEST_ASSERT(now({ monitor(0, "DP-1", 0, 1920) }) == 0);                                        // the one before it is gone
    TEST_ASSERT(now({ monitor(0, "eDP-1", 1920, 800), monitor(1, "HDMI-1", 2720, 1920), monitor(2, "DP-1", 0, 1920) }) == 2);
    TEST_ASSERT(now({ monitor(0, "eDP-1", 1600, 800), monitor(1, "HDMI-1", 0, 1600), monitor(2, "Virtual", 1920, 800, true) }) == 0);   // gone: the nearest
    // DP-1 only stands in for the one last picked: that one is taken when it is back, and until then DP-1 stays
    TEST_ASSERT(now({ monitor(0, "DP-1", 1920, 1920), monitor(1, "HDMI-1", 0, 1920) }, "HDMI-1") == 1);
    TEST_ASSERT(now({ monitor(0, "eDP-1", 1920, 800), monitor(1, "DP-1", 0, 1920) }, "HDMI-1") == 1);

    MonitorDesc desc = was, moved = was;
    moved.index = 0;
    TEST_ASSERT(net_detail::updateSharedMonitor(desc, moved, was.width, was.height));   // the viewer hears its new number
    TEST_ASSERT(desc.index == 0 && !net_detail::updateSharedMonitor(desc, moved, was.width, was.height));
}

#if defined(__linux__)
// The connection to the display and its shared memory stay between pictures, follow a size change, survive error replies
// and are given back at the end. A session follows the size change too.
void testX11CaptureReuse() {
    std::cout << "[TEST] X11 capture: one connection for many pictures, size changes, errors, nothing left behind..." << std::endl;
    std::map<std::string, std::string> saved;
    for (const char* name : {"WAYLAND_DISPLAY", "XDG_SESSION_TYPE"}) {
        if (const char* v = std::getenv(name)) saved[name] = v;
        unsetenv(name);
    }
    Display* dpy = XOpenDisplay(nullptr);
    TEST_ASSERT(dpy != nullptr);
    if (dpy) {
        const int screen = DefaultScreen(dpy);
        const Window root = RootWindow(dpy, screen);
        const int fullW = DisplayWidth(dpy, screen), fullH = DisplayHeight(dpy, screen);
        XSetWindowAttributes at{};
        at.override_redirect = True;
        Window win = XCreateWindow(dpy, root, 0, 0, fullW, fullH, 0, CopyFromParent, InputOutput, CopyFromParent,
                                   CWOverrideRedirect, &at);
        XMapRaised(dpy, win);
        GC gc = XCreateGC(dpy, win, 0, nullptr);

        // One colour everywhere except the last row and column of a w x h screen
        auto paint = [&](int w, int h, unsigned long inside, unsigned long edge) {
            XSetForeground(dpy, gc, edge);
            XFillRectangle(dpy, win, gc, 0, 0, fullW, fullH);
            XSetForeground(dpy, gc, inside);
            XFillRectangle(dpy, win, gc, 0, 0, w - 1, h - 1);
            XSync(dpy, False);
        };
        auto shows = [](const ScreenCapturer& cap, int w, int h, unsigned long inside, unsigned long edge) {
            const auto& f = cap.currentFrameBgra();
            if (cap.frameWidth() != w || cap.frameHeight() != h || f.size() != static_cast<size_t>(w) * h * 4) return false;
            auto pixel = [&](int x, int y) {
                const uint8_t* p = &f[(static_cast<size_t>(y) * w + x) * 4];
                return static_cast<unsigned long>(p[0] | p[1] << 8 | p[2] << 16);
            };
            return pixel(0, 0) == inside && pixel(w / 2, h / 2) == inside && pixel(w - 2, h - 2) == inside &&
                   pixel(w - 1, 0) == edge && pixel(0, h - 1) == edge && pixel(w - 1, h - 1) == edge;
        };
        auto capture = [](ScreenCapturer& cap) {
            std::vector<EncodedTile> tiles;
            bool key = false;
            CursorState cursor;
            return cap.captureDirtyTiles(false, QualityPreset::Balanced, tiles, key, cursor);
        };
        // This process's shared memory: how many pieces, and how many of them are not marked for removal
        auto segments = [] {
            std::ifstream in("/proc/sysvipc/shm");
            std::string line;
            std::getline(in, line);
            std::pair<int, int> n{0, 0};
            while (std::getline(in, line)) {
                std::istringstream row(line);
                long key = 0, id = 0, size = 0, creator = 0;
                std::string perms;
                row >> key >> id >> perms >> size >> creator;
                if (creator != getpid()) continue;
                ++n.first;
                if (!(std::strtol(perms.c_str(), nullptr, 8) & 01000)) ++n.second;   // SHM_DEST
            }
            return n;
        };
        auto openFiles = [] {
            return std::distance(std::filesystem::directory_iterator("/proc/self/fd"), std::filesystem::directory_iterator{});
        };

        // The screen's size, as a desktop changes it. Never on somebody's own screen: only in CI, or when asked to
        const bool mayResize = std::getenv("CI") || std::getenv("CPPDESK_TEST_X11_RESIZE");
        if (!mayResize) std::cout << "  size changes skipped: set CPPDESK_TEST_X11_RESIZE=1 on a virtual display" << std::endl;
        XRRScreenResources* res = mayResize ? XRRGetScreenResourcesCurrent(dpy, root) : nullptr;
        XRROutputInfo* output = res && res->noutput > 0 ? XRRGetOutputInfo(dpy, res, res->outputs[0]) : nullptr;
        XRRCrtcInfo* crtc = output && output->crtc ? XRRGetCrtcInfo(dpy, res, output->crtc) : nullptr;
        TEST_ASSERT(crtc != nullptr || !mayResize);
        const int smallW = fullW - 320, smallH = fullH - 200;
        RRMode smallMode = 0;
        if (crtc) {
            std::string name = "cppdesk-test";
            XRRModeInfo info{};
            info.width = static_cast<unsigned>(smallW);
            info.height = static_cast<unsigned>(smallH);
            info.name = name.data();
            info.nameLength = static_cast<unsigned>(name.size());
            smallMode = XRRCreateMode(dpy, root, &info);
            XRRAddOutputMode(dpy, res->outputs[0], smallMode);
        }
        auto resize = [&](bool small) {
            const int w = small ? smallW : fullW, h = small ? smallH : fullH;
            auto setMode = [&] {
                XRRSetCrtcConfig(dpy, res, output->crtc, CurrentTime, 0, 0, small ? smallMode : crtc->mode, crtc->rotation, res->outputs, 1);
            };
            if (small) setMode();   // the monitor must fit in the screen all the time
            XRRSetScreenSize(dpy, root, w, h, w * 254 / 960, h * 254 / 960);
            if (!small) setMode();
            XSync(dpy, False);
        };

        const auto segmentsBefore = segments();
        const auto filesBefore = openFiles();
        {
            ScreenCapturer cap;
            const int opened = ScreenCapturer::x11ConnectionsForTest();
            for (unsigned long i = 1; i <= 10; ++i) {
                paint(fullW, fullH, 0x102030 * i, 0xFFFFFF - i);
                TEST_ASSERT(capture(cap));
                TEST_ASSERT(shows(cap, fullW, fullH, 0x102030 * i, 0xFFFFFF - i));
            }
            TEST_ASSERT(ScreenCapturer::x11ConnectionsForTest() - opened == 1);
            TEST_ASSERT(segments().first == segmentsBefore.first + (XShmQueryExtension(dpy) ? 1 : 0));
            TEST_ASSERT(segments().second == segmentsBefore.second);

            if (crtc) {
                // The next picture has the screen's new size, over the same connection
                resize(true);
                paint(smallW, smallH, 0x3366CC, 0xFF8800);
                TEST_ASSERT(capture(cap));
                TEST_ASSERT(shows(cap, smallW, smallH, 0x3366CC, 0xFF8800));

                resize(false);
                paint(fullW, fullH, 0x99CC33, 0x112233);
                TEST_ASSERT(capture(cap));
                TEST_ASSERT(shows(cap, fullW, fullH, 0x99CC33, 0x112233));
                TEST_ASSERT(segments().first <= segmentsBefore.first + 1);
                TEST_ASSERT(ScreenCapturer::x11ConnectionsForTest() - opened == 1);
            }

            // The monitor is no longer where the capturer thinks: the X server answers with an error, and the next picture is right
            cap.misplaceMonitorForTest();
            TEST_ASSERT(!capture(cap));
            TEST_ASSERT(segments() == segmentsBefore);
            paint(fullW, fullH, 0x445566, 0x778899);
            TEST_ASSERT(capture(cap));
            TEST_ASSERT(shows(cap, fullW, fullH, 0x445566, 0x778899));

            // A virtual display is not read from X11: the shared memory goes when it is picked
            uint32_t virtualId = 0;
            TEST_ASSERT(VirtualDisplayManager::instance().createVirtualDisplay(640, 480, 60, false, &virtualId));
            const auto monitors = cap.enumerateMonitors();
            cap.selectMonitor(static_cast<int>(monitors.size()) - 1);
            TEST_ASSERT(cap.currentMonitor().isVirtual && capture(cap));
            TEST_ASSERT(segments() == segmentsBefore);
            VirtualDisplayManager::instance().destroyVirtualDisplay(virtualId);
            cap.enumerateMonitors();
            cap.selectMonitor(0);
            paint(fullW, fullH, 0x5566AA, 0x00FF00);
            TEST_ASSERT(capture(cap));
            TEST_ASSERT(shows(cap, fullW, fullH, 0x5566AA, 0x00FF00));

            int pictures = 0;
            const auto start = std::chrono::steady_clock::now();
            double seconds = 0;
            while ((seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count()) < 2.0) {
                paint(fullW, fullH, 0x010203u * (pictures % 80 + 1), 0);
                if (!capture(cap)) break;
                ++pictures;
            }
            std::cout << "  X11 capture: " << static_cast<int>(pictures / seconds) << " pictures/s at " << fullW << "x" << fullH
                      << std::endl;
            TEST_ASSERT(pictures > 0);
        }
        TEST_ASSERT(segments() == segmentsBefore);
        TEST_ASSERT(openFiles() == filesBefore);

        if (crtc) {   // a whole session: the viewer hears the new size, gets pictures of it, and its pointer lands where it should
            FixHHost host(5320);
            TEST_ASSERT(host.net->start());
            FixHWire v;
            TEST_ASSERT(v.loginAsViewer(host.net->hostListenPort()));
            auto told = [&](int w, int h) {
                return v.waitFor(PacketType::VIDEO_CONFIG, 4000, [&](const std::vector<uint8_t>& p) {
                    ByteReader r(p);
                    const int index = r.readI32(), cw = r.readI32(), ch = r.readI32(), monitors = r.readU16();
                    const int first = r.readI32(), x = r.readI32(), y = r.readI32(), mw = r.readI32(), mh = r.readI32();
                    return index == 0 && first == 0 && x == 0 && y == 0 && monitors == 1 && cw == w && ch == h && mw == w && mh == h;
                });
            };
            auto pictured = [&](int w, int h) {
                return v.waitFor(PacketType::VIDEO_FRAME_TILES, 4000, [&](const std::vector<uint8_t>& p) {
                    ByteReader r(p);
                    const int pw = r.readU16(), ph = r.readU16();
                    return pw == w && ph == h;
                });
            };
            auto pointerFollows = [&](int w, int h) {
                ByteWriter move;
                move.writeF32(0.75f);
                move.writeF32(0.75f);
                v.send(PacketType::INPUT_MOUSE_MOVE, move.buffer());
                return fixHWait([&] {
                    Window a = 0, b = 0;
                    int x = 0, y = 0, wx = 0, wy = 0;
                    unsigned int mask = 0;
                    XQueryPointer(dpy, root, &a, &b, &x, &y, &wx, &wy, &mask);
                    return std::abs(x - w * 3 / 4) <= 1 && std::abs(y - h * 3 / 4) <= 1;
                }, 2000);
            };
            TEST_ASSERT(told(fullW, fullH) && pictured(fullW, fullH) && pointerFollows(fullW, fullH));
            for (const bool small : {true, false}) {
                const int w = small ? smallW : fullW, h = small ? smallH : fullH;
                resize(small);
                TEST_ASSERT(told(w, h));
                TEST_ASSERT(pictured(w, h));
                TEST_ASSERT(pointerFollows(w, h));
            }

            // The monitor only moves: the viewer gets a fresh list, though the shared one keeps its number and size
            auto place = [&](int x, int y) {
                XRRSetCrtcConfig(dpy, res, output->crtc, CurrentTime, x, y, smallMode, crtc->rotation, res->outputs, 1);
                XSync(dpy, False);
            };
            place(0, 0);
            TEST_ASSERT(told(smallW, smallH));
            place(200, 100);
            TEST_ASSERT(v.waitFor(PacketType::MONITOR_LIST, 4000, [&](const std::vector<uint8_t>& p) {
                std::vector<MonitorDesc> list;
                return deserializeMonitorList(p.data(), p.size(), list) && list.size() == 1 && list[0].x == 200 && list[0].y == 100;
            }));
            resize(false);
        }

        if (smallMode) {
            XRRDeleteOutputMode(dpy, res->outputs[0], smallMode);
            XRRDestroyMode(dpy, smallMode);
        }
        if (crtc) XRRFreeCrtcInfo(crtc);
        if (output) XRRFreeOutputInfo(output);
        if (res) XRRFreeScreenResources(res);
        XFreeGC(dpy, gc);
        XDestroyWindow(dpy, win);
        XCloseDisplay(dpy);
    }
    for (const auto& [name, value] : saved) setenv(name.c_str(), value.c_str(), 1);
}
#endif
