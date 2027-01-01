// The session view: small things that make it quicker to use.
namespace {

void qolPress(UiBench& b, uint16_t vk, const std::vector<uint16_t>& mods = {}) {
    for (uint16_t m : mods) { b.shell.held.insert(m); b.app->onKey({ m, 0, true, false }); }
    b.app->onKey({ vk, 0, true, false });
    b.app->onKey({ vk, 0, false, false });
    for (uint16_t m : mods) { b.shell.held.erase(m); b.app->onKey({ m, 0, false, false }); }
}

// The received files go to a folder of the test's own
struct QolFolder {
    std::filesystem::path dir;
    explicit QolFolder(UiBench& b, const std::string& name) : dir(std::filesystem::temp_directory_path() / name) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        b.net->fileTransferManager().setReceiveDirectory(dir.string());
    }
    ~QolFolder() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    std::vector<std::string> files(const std::string& sub = "") const {
        std::vector<std::string> names;
        std::error_code ec;
        for (const auto& e : std::filesystem::directory_iterator(sub.empty() ? dir : dir / sub, ec))
            if (e.is_regular_file()) names.push_back(e.path().filename().string());
        std::sort(names.begin(), names.end());
        return names;
    }
};

// A live session with a PC of the test's own; it notes the keys it gets and touches nothing here
struct QolSession {
    std::mutex m;
    std::vector<std::pair<uint16_t, bool>> keys;
    std::atomic<int> releases{0};   // "let go of everything" arrives as key 0 going up
    FixHHost host;
    UiBench b;
    const bool control;   // without it a pointer over the picture moves nothing on this PC
    QolSession(int hostInst, uint64_t viewerInst, bool takeControl = false) : host(hostInst), b(viewerInst), control(takeControl) {
        host.net->setHostKeySinkForTest([this](uint16_t vk, bool down) {
            if (vk == 0 && !down) ++releases;
            std::lock_guard<std::mutex> lk(m);
            keys.emplace_back(vk, down);
        });
        b.net->setClipboardSyncEnabled(false);
        TEST_ASSERT(host.net->start() && b.net->startViewerOnly());
        connect();
    }
    ~QolSession() {
        b.net->disconnectViewer();
        host.net->stop();
    }
    void connect() {
        b.app->connectTo("127.0.0.1:" + std::to_string(host.net->hostListenPort()));
        TEST_ASSERT(fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000));
        b.app->onTick();
        b.settle();
        if (drawsText(b.settle(), "Not now")) { qolPress(b, VK_ESCAPE); b.settle(); }
        if (!control) return;   // this PC is the other one too, so the session starts in view only
        qolPress(b, VK_F8);
        b.settle();
        TEST_ASSERT(controls());
    }
    bool saw(uint16_t vk, bool down) {
        std::lock_guard<std::mutex> lk(m);
        return std::find(keys.begin(), keys.end(), std::make_pair(vk, down)) != keys.end();
    }
    bool controls() {
        { std::lock_guard<std::mutex> lk(m); keys.clear(); }
        qolPress(b, 'Q');
        return fixHWait([&] { return saw('Q', true); }, 2000);
    }
};

void testQolQualityChoice() {
    UiBench b(5501, "session_view");
    const struct { const char* id; const char* label; ConnectionProfile profile; } all[] = {
        { "sess_q_low", "Low bandwidth", ConnectionProfile::LowBandwidth }, { "sess_q_bal", "Balanced", ConnectionProfile::BalancedBandwidth },
        { "sess_q_high", "High", ConnectionProfile::HighBandwidth }, { "sess_q_ultra", "Very high", ConnectionProfile::VeryHighBandwidth } };
    for (const auto& c : all) {
        TEST_ASSERT(b.click("sess_more"));
        std::string ops = b.settle();
        QualityPreset qp; uint8_t fps; bool adaptive;
        getProfileSettings(c.profile, qp, fps, adaptive);
        TEST_ASSERT(drawsText(ops, std::string(c.label) + ", " + std::to_string(fps) + " FPS"));
        TEST_ASSERT(b.click(c.id));
        TEST_ASSERT(b.net->viewerStats().connectionProfile == c.profile);
        TEST_ASSERT(b.id.settings().connectionProfile == c.profile && b.id.settings().targetFps == fps &&
                    b.id.settings().defaultQuality == qp && b.id.settings().adaptiveFps == adaptive);
        b.settle();
        // The tick is on that line, and on no other of the four
        TEST_ASSERT(b.click("sess_more"));
        ops = b.settle();
        for (const auto& other : all) {
            const auto r = b.app->regionRect(other.id);
            TEST_ASSERT(r.has_value());
            bool tick = false;
            std::istringstream in(ops);
            for (std::string line; std::getline(in, line);) {
                float l = 0, t = 0, right = 0, bottom = 0;
                if (r && line.ends_with("|" + std::string(other.label) + ", " + std::to_string(other.profile == ConnectionProfile::LowBandwidth ? 15 :
                        other.profile == ConnectionProfile::BalancedBandwidth ? 30 : other.profile == ConnectionProfile::HighBandwidth ? 45 : 60) + " FPS") &&
                    std::sscanf(line.c_str(), "drawText %f %f %f %f", &l, &t, &right, &bottom) == 4) tick = r->right - right > 20.0f;   // room left for it
            }
            TEST_ASSERT(tick == (other.profile == c.profile));
        }
        qolPress(b, VK_ESCAPE);
        b.settle();
    }
}

void testQolStatistics() {
    // Measured against the chosen rate, as strict as 25 of 30 was
    TEST_ASSERT(!frameRateLow(57.0f, 60) && frameRateLow(40.0f, 60));
    TEST_ASSERT(!frameRateLow(25.0f, 30) && frameRateLow(24.0f, 30));
    TEST_ASSERT(!frameRateLow(15.0f, 15) && frameRateLow(10.0f, 15));
    TEST_ASSERT(formatElapsed(42'999) == "0:42" && formatElapsed(725'000) == "12:05" && formatElapsed(3'800'000) == "1:03:20" && formatElapsed(0) == "0:00");

    QolSession s(5502, 5503);
    UiBench& b = s.b;
    TEST_ASSERT(b.click("sess_more"));
    b.settle();
    TEST_ASSERT(b.click("sess_hud_btn"));
    std::string ops = b.settle();
    TEST_ASSERT(ops.find(" of " + std::to_string(b.net->viewerStats().targetFps) + " FPS\n") != std::string::npos);
    TEST_ASSERT(drawsText(ops, "Connected") && drawsText(ops, "0:00"));
    b.shell.clock += 725'000;
    TEST_ASSERT(drawsText(b.settle(), "12:05"));
    // A new connection counts from its own start
    b.net->disconnectViewer();
    TEST_ASSERT(fixHWait([&] { return !b.net->isViewerActive() && !s.host.net->hostSessionStatus().active; }, 5000));
    b.app->onTick();
    TEST_ASSERT(!drawsText(b.settle(), "12:05"));
    s.connect();
    b.shell.clock += 3000;
    TEST_ASSERT(drawsText(b.settle(), "0:03"));
}

void testQolScreenshots() {
    UiBench b(5504, "session_view");
    QolFolder folder(b, "cppdesk_qol_shots");
    qolPress(b, 'S', { VK_CONTROL, VK_MENU });
    auto files = folder.files();
    TEST_ASSERT(files.size() == 1);
    int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0, end = 0;
    TEST_ASSERT(!files.empty() && std::sscanf(files[0].c_str(), "Screenshot_%4d-%2d-%2d_%2d-%2d-%2d.bmp%n", &y, &mo, &d, &h, &mi, &se, &end) == 6 &&
                end == static_cast<int>(files[0].size()) && y >= 2025);
    TEST_ASSERT(!files.empty() && drawsText(b.settle(), "Saved " + files[0]));

    // Several in one second are all kept
    for (int i = 0; i < 4; ++i) qolPress(b, 'S', { VK_CONTROL, VK_MENU });
    TEST_ASSERT(folder.files().size() == 5);

    // Held down it takes one picture, and AltGr+S is a letter
    b.shell.held = { VK_CONTROL, VK_MENU };
    for (int i = 0; i < 10; ++i) b.app->onKey({ 'S', 0, true, false });
    b.app->onKey({ 'S', 0, false, false });
    b.shell.held.clear();
    TEST_ASSERT(folder.files().size() == 6);
    qolPress(b, 'S', { VK_CONTROL, VK_MENU, VK_RMENU });
    TEST_ASSERT(folder.files().size() == 6);

    // The button opens the folder the file is in, and the toast goes
    b.settle();
    TEST_ASSERT(b.click("toast_action"));
    TEST_ASSERT(b.shell.openedFolders.size() == 1 && b.shell.openedFolders[0] == folder.dir);
    TEST_ASSERT(!drawsText(b.settle(), "Open folder"));

    // A click beside the button closes the toast: the folder is still there later, unlike an Undo
    qolPress(b, 'S', { VK_CONTROL, VK_MENU });
    TEST_ASSERT(drawsText(b.settle(), "Open folder") && b.click("toast"));
    TEST_ASSERT(!drawsText(b.settle(), "Open folder") && b.shell.openedFolders.size() == 1);

    // A recording is one folder further
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT(b.click("sess_more"));
        b.settle();
        TEST_ASSERT(b.click("sess_record"));
        b.settle();
        TEST_ASSERT(b.has("toast_action") == (i == 1));
    }
    TEST_ASSERT(folder.files("Recordings").size() == 1 && b.click("toast_action"));
    TEST_ASSERT(b.shell.openedFolders.size() == 2 && b.shell.openedFolders.back() == folder.dir / "Recordings");

    // A folder from a config file can be relative; the file manager gets the whole path
    b.net->fileTransferManager().setReceiveDirectory("-cppdesk_qol_relative");
    qolPress(b, 'S', { VK_CONTROL, VK_MENU });
    b.settle();
    TEST_ASSERT(b.click("toast_action"));
    TEST_ASSERT(b.shell.openedFolders.size() == 3 && b.shell.openedFolders.back() == std::filesystem::current_path() / "-cppdesk_qol_relative");
    std::error_code ec;
    std::filesystem::remove_all("-cppdesk_qol_relative", ec);
}

void testQolKeysWhileControlling() {
    QolSession s(5505, 5506, true);
    UiBench& b = s.b;
    QolFolder folder(b, "cppdesk_qol_live");
    TEST_ASSERT(fixHWait([&] { b.frame(); return b.net->viewerStats().frameWidth > 0; }, 5000));
    b.settle();
    // Ctrl and Alt go up first, and the letter still repeats: one picture, and nothing typed on the other PC
    auto holdLetter = [&](uint16_t vk) {
        b.shell.held = { VK_CONTROL, VK_MENU };
        b.app->onKey({ VK_CONTROL, 0, true, false });
        b.app->onKey({ VK_MENU, 0, true, false });
        b.app->onKey({ vk, 0, true, false });
        b.shell.held.clear();
        b.app->onKey({ VK_MENU, 0, false, false });
        b.app->onKey({ VK_CONTROL, 0, false, false });
        for (int i = 0; i < 3; ++i) b.app->onKey({ vk, 0, true, false });
        b.app->onKey({ vk, 0, false, false });
    };
    // Keys arrive in order, so once a later one is there, an earlier one would be too
    auto arrivedAfter = [&](uint16_t vk) {
        qolPress(b, vk);
        return fixHWait([&] { return s.saw(vk, true); }, 2000);
    };
    holdLetter('S');
    TEST_ASSERT(arrivedAfter('Y') && !s.saw('S', true) && folder.files().size() == 1);

    // The chat takes the keyboard, so what is held on the other PC is let go. The key types nothing in the box.
    const int before = s.releases;
    b.shell.held = { VK_CONTROL, VK_MENU };
    b.app->onKey({ VK_CONTROL, 0, true, false });
    b.app->onKey({ VK_MENU, 0, true, false });
    b.app->onKey({ 'C', 0, true, false });
    b.app->onText("\xC4\x87");
    b.app->onKey({ 'C', 0, false, false });
    b.app->onKey({ VK_MENU, 0, false, false });
    b.app->onKey({ VK_CONTROL, 0, false, false });
    b.shell.held.clear();
    TEST_ASSERT(fixHWait([&] { return s.releases > before; }, 2000));
    TEST_ASSERT(b.app->isTextInputFocused() && drawsText(b.settle(), "Message...") && b.has("field_chat_input"));

    // Again closes it, and the other PC has the keyboard back
    holdLetter('C');
    b.settle();
    TEST_ASSERT(!b.has("field_chat_input") && arrivedAfter('Z') && !s.saw('C', true));
}

void testQolMiddleClickClosesTab() {
    UiBench b(5507, "session_tabs_3");
    const auto& tabs = b.app->sessionTabsForTest();
    const uint32_t active = tabs.activeTabId();
    uint32_t other = 0;
    for (const auto& t : tabs.tabs()) if (t.id != active) other = t.id;
    TEST_ASSERT(b.click("tab_chip_" + std::to_string(other), MouseButtonId::Middle));
    TEST_ASSERT(tabs.tabCount() == 2 && !tabs.getTab(other) && tabs.activeTabId() == active);
    b.settle();
    TEST_ASSERT(b.click("tab_chip_" + std::to_string(active), MouseButtonId::Middle));   // the one in use
    TEST_ASSERT(tabs.tabCount() == 1 && !tabs.getTab(active));
    b.settle();
    TEST_ASSERT(b.click("sess_chat", MouseButtonId::Middle) && tabs.tabCount() == 1);   // tabs only
    b.settle();
    TEST_ASSERT(!b.has("field_chat_input"));
    TEST_ASSERT(b.click("sess_more"));   // under an open menu a tab is out of reach
    b.settle();
    const uint32_t last = tabs.activeTabId();
    TEST_ASSERT(!b.click("tab_chip_" + std::to_string(last), MouseButtonId::Middle) && tabs.tabCount() == 1);
}

void openTerminal(UiBench& b) {
    TEST_ASSERT(b.click("sess_chat"));
    b.settle();
    TEST_ASSERT(b.click("drawer_group_tools"));
    b.settle();
    TEST_ASSERT(b.click("drawer_tab_term"));
    b.settle();
    TEST_ASSERT(b.click("field_term_input"));
}

void testQolTerminalHistory() {
    UiBench b(5508, "session_tabs_3");
    openTerminal(b);
    auto shows = [&](const std::string& text) { return drawsText(b.settle(), text); };
    qolPress(b, VK_UP);   // nothing yet
    TEST_ASSERT(shows("Command..."));
    b.shell.held = { VK_RETURN };   // typed Enter: without the key it is a dictated line break
    for (const char* c : { "dir one", "dir two", "dir two" }) b.app->onText(std::string(c) + "\r");
    b.shell.held.clear();
    b.app->onText("half ty");
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("dir two") && !shows("half ty"));
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("dir one"));   // the same command twice is one step
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("dir one"));
    qolPress(b, VK_DOWN);
    qolPress(b, VK_DOWN);
    TEST_ASSERT(shows("half ty"));
    qolPress(b, VK_DOWN);
    TEST_ASSERT(shows("half ty"));

    // Another tab has its own
    const auto& tabs = b.app->sessionTabsForTest();
    const uint32_t first = tabs.activeTabId();
    TEST_ASSERT(tabs.getTab(first)->termHistory.size() == 2);
    for (const auto& t : tabs.tabs()) TEST_ASSERT(t.id == first || t.termHistory.empty());

    // A command, recalled or typed, does not go along to another desk
    uint32_t other = 0;
    for (const auto& t : tabs.tabs()) if (t.id != first) other = t.id;
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("dir two"));
    TEST_ASSERT(b.click("tab_chip_" + std::to_string(other)));
    TEST_ASSERT(tabs.activeTabId() == other && shows("Command..."));
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("Command..."));
    b.app->onText("typed here");
    TEST_ASSERT(shows("typed here"));
    TEST_ASSERT(b.click("tab_chip_" + std::to_string(first)));
    TEST_ASSERT(tabs.activeTabId() == first && shows("Command..."));
    qolPress(b, VK_DOWN);   // back at the end of its history, with no old draft
    TEST_ASSERT(shows("Command..."));
    qolPress(b, VK_UP);
    TEST_ASSERT(shows("dir two"));
    qolPress(b, VK_DOWN);
    TEST_ASSERT(shows("Command..."));

    // Nor to a new connection, or past the end of a session
    qolPress(b, VK_UP);
    b.app->connectTo("127.0.0.1:1");   // fixed-port-ok: nothing answers there
    TEST_ASSERT(tabs.tabCount() == 4 && shows("Command..."));
    b.app->onText("typed here");
    while (tabs.tabCount() > 0) {
        TEST_ASSERT(b.click("tab_chip_" + std::to_string(tabs.activeTabId()), MouseButtonId::Middle));
        b.settle();
    }
    TEST_ASSERT(b.app->terminalTextForTest().empty());
}

void testQolTerminalHistoryEnds() {
    QolSession s(5509, 5510);
    UiBench& b = s.b;
    const auto& tabs = b.app->sessionTabsForTest();
    openTerminal(b);
    b.shell.held = { VK_RETURN };
    b.app->onText("echo qol-secret\r");
    b.shell.held.clear();
    TEST_ASSERT(tabs.activeTab() && tabs.activeTab()->termHistory.size() == 1);
    TEST_ASSERT(b.id.save() && savedConfig(b.id).find("qol-secret") == std::string::npos);

    // With a second tab the ended one stays, without what was typed in it
    const uint32_t id = tabs.activeTabId();
    b.app->connectTo("127.0.0.1:1");   // fixed-port-ok: nothing answers there
    TEST_ASSERT(fixHWait([&] { return !s.host.net->hostSessionStatus().active; }, 5000));
    s.connect();
    TEST_ASSERT(tabs.tabCount() == 2 && tabs.activeTabId() == id && tabs.activeTab()->termHistory.size() == 1);
    TEST_ASSERT(b.click("field_term_input"));
    qolPress(b, VK_UP);
    TEST_ASSERT(b.app->terminalTextForTest() == "echo qol-secret");
    s.host.net->stop();   // the other PC ends it
    TEST_ASSERT(fixHWait([&] {
        b.app->onTick();
        return tabs.activeTab() && tabs.activeTab()->state != ViewerConnectionState::Connected;
    }, 30000));
    TEST_ASSERT(tabs.tabCount() == 2 && tabs.activeTabId() == id && tabs.activeTab()->termHistory.empty() && tabs.activeTab()->termDraft.empty());
    TEST_ASSERT(b.app->terminalTextForTest().empty());
}

// The rows of the terminal as drawn: the words of each, which must fit the room it has
std::vector<std::string> terminalRows(const std::string& ops, ui::Canvas& measure) {
    std::vector<std::string> rows;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        ui::Rect r{};
        if (line.find(" Mono LC ") == std::string::npos ||
            std::sscanf(line.c_str(), "drawText %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) != 4) continue;
        rows.push_back(line.substr(line.find('|') + 1));
        const std::string words = rows.back().substr(0, rows.back().find_last_not_of(' ') + 1);
        TEST_ASSERT(measure.measureTextWidth(words, ui::FontRole::Mono) <= r.width());
    }
    return rows;
}

std::string joined(const std::vector<std::string>& rows) {
    std::string all;
    for (const auto& r : rows) all += r;
    return all;
}

void testQolTerminalWraps() {
    UiBench b(5523, "session_tabs_3");
    openTerminal(b);
    const std::string address = "   IPv4 Address. . . . . . . . . . . : 192.168.100.200";
    b.net->sendTerminalCommand(address);
    auto rows = terminalRows(b.settle(), b.rc);
    TEST_ASSERT(joined(rows) == "> " + address);
    TEST_ASSERT(std::find(rows.begin(), rows.end(), "192.168.100.200") != rows.end());   // whole, on a row of its own

    // No spaces: cut where the row is full, never inside a character, also when the letters are wider
    std::string word;
    for (int i = 0; i < 120; ++i) word += i % 3 ? "x" : "\xE6\x97\xA5";
    b.net->clearTerminalScrollback();
    b.net->sendTerminalCommand(word);
    struct Wider : ui::RecordingCanvas {
        float measureTextWidth(std::string_view t, ui::FontRole f) override {
            float w = 0.0f;
            for (unsigned char c : t) w += c < 0x80 ? 9.0f : c >= 0xC0 ? 17.0f : 0.0f;
            return f == ui::FontRole::Mono ? w : ui::RecordingCanvas::measureTextWidth(t, f);
        }
    } wide;
    const auto narrow = terminalRows(b.settle(), b.rc);
    b.app->render(wide, b.w, b.h, 1.0 / 60.0);
    rows = terminalRows(wide.serialize(), wide);
    TEST_ASSERT(rows.size() > narrow.size() && narrow.size() > 2);
    for (const auto& all : { narrow, rows }) {
        TEST_ASSERT(joined(all) == "> " + word);
        for (const auto& r : all) TEST_ASSERT(r.empty() || (static_cast<unsigned char>(r[0]) & 0xC0) != 0x80);
    }

    // A wider drawer needs fewer rows
    b.w = 640.0f;
    const size_t small = terminalRows(b.settle(), b.rc).size();
    b.w = 1280.0f;
    TEST_ASSERT(small >= narrow.size());
}

void testQolTerminalWrapScrolls() {
    UiBench b(5524, "session_tabs_3");
    openTerminal(b);
    for (int i = 0; i < 40; ++i) b.net->sendTerminalCommand("line" + std::to_string(i) + "-" + std::string(200, 'x') + "-end" + std::to_string(i));
    auto rows = terminalRows(b.settle(), b.rc);
    auto wheel = [&](float dy) {
        const auto field = b.app->regionRect("field_term_input");
        TEST_ASSERT(field.has_value());
        if (field) b.app->onWheel(0.0f, dy, field->centerX(), field->top - 60.0f);
        b.frame();
        return terminalRows(b.frame(), b.rc);
    };
    TEST_ASSERT(rows.size() > 10 && rows.back().empty() && joined(rows).ends_with("-end39"));   // the newest is in view
    const auto newest = rows;
    rows = wheel(120.0f);   // up to older output, one row at a time
    TEST_ASSERT(rows.size() == newest.size() && std::equal(rows.begin() + 1, rows.end(), newest.begin()));
    for (int i = 0; i < 400; ++i) rows = wheel(120.0f);
    TEST_ASSERT(rows.front().starts_with("> line0-") && rows.size() == newest.size());   // the first row of the oldest, and no further
    rows = wheel(-120.0f);
    TEST_ASSERT(!rows.front().starts_with("> line0-"));
    for (int i = 0; i < 400; ++i) rows = wheel(-120.0f);
    TEST_ASSERT(rows == newest);
    b.net->sendTerminalCommand("later");   // back at the newest row, the view follows new output
    TEST_ASSERT(joined(terminalRows(b.frame(), b.rc)).ends_with("> later"));
}

// As much output as is kept, in the longest lines: a frame measures next to nothing, at the newest line and at the oldest
void testQolTerminalWrapIsCheap() {
    UiBench b(5525, "session_tabs_3");
    openTerminal(b);
    std::string line;
    while (line.size() < 4000) line += "0123456789 \xE6\x97\xA5 ";
    for (int i = 0; i < 500; ++i) b.net->sendTerminalCommand(line);
    struct Counts : ui::RecordingCanvas {
        size_t measured = 0;
        float measureTextWidth(std::string_view t, ui::FontRole f) override {
            if (f == ui::FontRole::Mono) measured += t.size();
            return ui::RecordingCanvas::measureTextWidth(t, f);
        }
    } counts;
    for (int i = 0; i < 90; ++i) b.app->render(counts, b.w, b.h, 1.0 / 60.0);
    const auto field = b.app->regionRect("field_term_input");
    TEST_ASSERT(field.has_value());
    if (!field) return;
    for (const int notches : { 0, 60000 }) {
        for (int i = 0; i < notches; ++i) b.app->onWheel(0.0f, 120.0f, field->centerX(), field->top - 60.0f);
        counts.measured = 0;
        b.app->render(counts, b.w, b.h, 1.0 / 60.0);
        TEST_ASSERT(counts.measured < 100);
        const auto rows = terminalRows(counts.serialize(), b.rc);
        TEST_ASSERT(rows.size() > 10 && rows.size() < 60);
    }
}

void testQolCopyMessage() {
    const QolClipboard clipboard;   // the copy below leaves the real clipboard alone
    QolSession s(5511, 5512);
    UiBench& b = s.b;
    TEST_ASSERT(b.net->sendChatMessage("copy this"));
    TEST_ASSERT(b.click("sess_chat"));
    b.settle();
    TEST_ASSERT(b.click("chat_msg_0"));
    TEST_ASSERT(drawsText(b.settle(), "Message copied"));
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "copy this");
}

} // namespace

void testQolSession() {
    std::cout << "[QOL SESSION] The session view..." << std::endl;
    testQolQualityChoice();
    testQolStatistics();
    testQolScreenshots();
    testQolKeysWhileControlling();
    testQolMiddleClickClosesTab();
    testQolTerminalHistory();
    testQolTerminalHistoryEnds();
    testQolTerminalWraps();
    testQolTerminalWrapScrolls();
    testQolTerminalWrapIsCheap();
    testQolCopyMessage();
}
