// The welcome card on first launch, and the guided tour.
#include "../src/ui/tour.hpp"

namespace {

template <class F> void tourSettings(IdentityManager& id, F change) {
    AppSettings s = id.settings();
    change(s);
    id.updateSettings(s);
}

void tourKey(UiBench& b, uint16_t vk) {
    b.app->onKey(KeyEvent{ vk, 0, true, false });
    b.app->onKey(KeyEvent{ vk, 0, false, false });
}

// The settings file as it is on disk; the history is in it
std::string savedConfig(const IdentityManager& id) {
    std::ifstream in(id.configFilePath(), std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), {});
}

bool welcomeShown(UiBench& b) { return drawsText(b.settle(), "Welcome to CppDesk"); }

// New people see it once; a config from before it existed is somebody who knows the app
void testWelcomeSeenConfig() {
    const auto path = std::filesystem::temp_directory_path() / "cppdesk_welcome_seen.ini";
    std::error_code ec;
    struct { const char* file; bool seen; } cases[] = {
        { nullptr, false }, { "desk_id=123456789\n", true }, { "desk_id=123456789\nwelcome_seen=0\n", false }, { "desk_id=123456789\nwelcome_seen=1\n", true } };
    for (const auto& c : cases) {
        std::filesystem::remove(path, ec);
        if (c.file) secWrite(path, c.file);
        for (int start = 0; start < 2; ++start) {   // and the same after a restart
            IdentityManager id(5401);
            id.setConfigPathForTest(path);
            TEST_ASSERT(id.loadOrCreate() && id.settings().welcomeSeen == c.seen);
            TEST_ASSERT(id.save());
        }
    }
    for (const bool seen : { true, false }) {   // "Reset all settings" does not bring it back, or hide it
        IdentityManager id(5401);
        id.setConfigPathForTest(path);
        id.loadOrCreate();
        AppSettings s = id.settings();
        s.welcomeSeen = seen;
        id.updateSettings(s);
        id.resetSettingsToDefault();
        IdentityManager again(5401);
        again.setConfigPathForTest(path);
        TEST_ASSERT(again.loadOrCreate() && again.settings().welcomeSeen == seen);
    }
    std::filesystem::remove(path, ec);
}

void testWelcomeCard() {
    for (const char* button : { "tour_welcome_skip", "tour_welcome_start" }) {
        UiBench b(5402);
        TEST_ASSERT(!b.id.settings().welcomeSeen);
        b.app->onTick();
        const std::string ops = b.settle();
        TEST_ASSERT(drawsText(ops, "Welcome to CppDesk") && drawsText(ops, "Want a quick tour? It takes about a minute.") &&
                    drawsText(ops, "Take the tour") && drawsText(ops, "Skip"));
        TEST_ASSERT(!b.id.settings().welcomeSeen);   // closing the app here shows it again next time
        // The page under it is out of reach
        b.app->onText("123");
        TEST_ASSERT(!b.click("btn_connect") && drawsText(b.settle(), "Desk ID or name"));
        TEST_ASSERT(b.click(button) && b.id.settings().welcomeSeen);
        b.app->onTick();
        TEST_ASSERT(!welcomeShown(b));
    }
    UiBench known(5402);   // the same desk with a config that has seen it
    tourSettings(known.id, [](AppSettings& s) { s.welcomeSeen = true; });
    known.app->onTick();
    TEST_ASSERT(!welcomeShown(known));
    UiBench away(5402);   // on another page it waits for Home
    away.app->switchTabForTest(ActiveTab::Settings);
    away.app->onTick();
    TEST_ASSERT(!welcomeShown(away));
    away.app->switchTabForTest(ActiveTab::Dashboard);
    away.app->onTick();
    TEST_ASSERT(welcomeShown(away));
}

void testWelcomeKeys() {
    UiBench b(5403);
    b.app->onTick();
    b.settle();
    tourKey(b, VK_ESCAPE);
    TEST_ASSERT(!welcomeShown(b) && b.id.settings().welcomeSeen);

    // Enter takes the tour, and does not press Connect under the card, not even while it is held
    UiBench e(5403);
    e.app->onText("123456789");
    e.app->onTick();
    e.settle();
    for (int i = 0; i < 3; ++i) {
        e.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
        e.app->onText("\r");
        e.settle();
    }
    TEST_ASSERT(e.id.settings().welcomeSeen && e.app->activeTabForTest() == ActiveTab::Dashboard && e.app->sessionTabsForTest().tabCount() == 0);
}

// Esc closes the card or the tour once: its repeat does not take the window out of full screen, the next press does
void testGuideHeldEsc() {
    for (const bool card : { true, false }) {
        UiBench b(5421);
        tourKey(b, VK_F11);
        TEST_ASSERT(b.shell.fullscreen);
        if (card) b.app->showWelcome();
        else b.app->startTour();
        b.settle();
        for (int i = 0; i < 3; ++i) {
            b.app->onKey(KeyEvent{ VK_ESCAPE, 0, true, false });
            b.settle();
        }
        TEST_ASSERT(b.app->tourTarget().width() == 0.0f && !welcomeShown(b) && b.shell.fullscreen);
        b.app->onKey(KeyEvent{ VK_ESCAPE, 0, false, false });
        tourKey(b, VK_ESCAPE);
        TEST_ASSERT(!b.shell.fullscreen);
    }
}

// It grows from 96% to 100% while it fades in; with Reduce motion it only fades
void testWelcomeMotion() {
    for (const bool reduce : { false, true }) {
        UiBench b(5404);
        tourSettings(b.id, [&](AppSettings& s) { s.reduceMotion = reduce ? 1 : 2; });
        b.app->onTick();
        float firstScale = 0.0f, lastScale = 0.0f, firstFade = 1.0f;
        for (int i = 0; i < 90; ++i) {
            const std::string ops = b.frame();
            const size_t at = ops.find("|Welcome to CppDesk");
            if (at == std::string::npos) continue;
            float scale = 0.0f;
            std::sscanf(ops.c_str() + ops.rfind("setTransform ", at), "setTransform %f", &scale);
            if (firstScale == 0.0f) {
                firstScale = scale;
                firstFade = opacityAt(ops, at);
            }
            lastScale = scale;
        }
        TEST_ASSERT(firstFade > 0.0f && firstFade < 0.9f && lastScale == 1.0f);
        TEST_ASSERT(reduce ? firstScale == 1.0f : firstScale >= 0.96f && firstScale < 0.99f);
    }
}

// Anything that needs an answer comes first, and the card comes back when Home is idle
void testWelcomeWaits() {
    {   // a link
        UiBench b(5405);
        b.app->onTick();
        TEST_ASSERT(welcomeShown(b));
        b.app->askToConnect("123456789");
        const std::string ops = b.settle();
        TEST_ASSERT(!drawsText(ops, "Welcome to CppDesk") && !b.id.settings().welcomeSeen);
        b.app->onTick();
        TEST_ASSERT(!welcomeShown(b));
        tourKey(b, VK_ESCAPE);
        b.settle();
        b.app->onTick();
        TEST_ASSERT(welcomeShown(b));
    }
    {   // a required update
        UiBench b(5405);
        b.app->onTick();
        TEST_ASSERT(welcomeShown(b));
        UpdateInfo info;
        info.success = info.checkSucceeded = info.updateRequired = info.mandatory = true;
        info.latestVersion = "9.9.9";
        b.app->onUpdateCheckDone(info, false);
        b.app->onTick();
        const std::string ops = b.settle();
        TEST_ASSERT(drawsText(ops, "Update required") && !drawsText(ops, "Welcome to CppDesk"));
    }
    {   // opened with a computer to connect to: not before the connection starts, and not over it
        UiBench b(5405);
        AppUi app(b.id, *b.net, b.shell, "127.0.0.1:1");
        auto shown = [&] {
            app.onTick();
            for (int i = 0; i < 60; ++i) app.render(b.rc, 1280, 800, 1.0 / 60.0);
            return drawsText(b.rc.serialize(), "Welcome to CppDesk");
        };
        TEST_ASSERT(!shown());
        app.startAutoConnect();
        TEST_ASSERT(!shown() && app.activeTabForTest() == ActiveTab::RemoteSession);
    }
    {   // someone asks to connect to this desk, and then is connected
        FixHHost host(5406);
        host.net->setAutoAcceptIncoming(false);
        TEST_ASSERT(host.net->start());
        FakeShell shell;
        AppUi app(host.id, *host.net, shell, "");
        ui::RecordingCanvas rc;
        auto ops = [&] {
            app.onTick();
            for (int i = 0; i < 60; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
            return rc.serialize();
        };
        tourSettings(host.id, [](AppSettings& s) { s.welcomeSeen = false; });
        TEST_ASSERT(drawsText(ops(), "Welcome to CppDesk"));
        FixHWire v;
        auto login = std::async(std::launch::async, [&] { return v.loginAsViewer(host.net->hostListenPort()); });
        TEST_ASSERT(fixHWait([&] { return host.net->pendingIncomingRequest().active; }, 8000));
        TEST_ASSERT(!drawsText(ops(), "Welcome to CppDesk") && app.regionRect("modal_accept"));
        host.net->respondToIncomingRequest(true, PERM_ALL);
        TEST_ASSERT(login.get() && fixHWait([&] { return host.net->hostSessionStatus().active; }));
        TEST_ASSERT(!drawsText(ops(), "Welcome to CppDesk"));
        host.net->endHostSession();
        TEST_ASSERT(fixHWait([&] { return !host.net->hostSessionStatus().active; }, 8000));
        TEST_ASSERT(drawsText(ops(), "Welcome to CppDesk"));
    }
}

// Settings > General > About opens it again, but not during a session
void testShowTutorialAgain() {
    UiBench b(5407, "settings_about");
    TEST_ASSERT(drawsText(b.settle(), "Tutorial") && b.click("sett_show_tutorial"));
    TEST_ASSERT(welcomeShown(b));
    TEST_ASSERT(b.click("tour_welcome_skip") && !welcomeShown(b));
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings);
    b.app->showGuestForTest("Dana");
    TEST_ASSERT(drawsText(b.settle(), "End your session first") && !b.has("sett_show_tutorial"));
}

// ---------------- The tour ----------------

void tourStart(UiBench& b) {
    b.app->startTour();
    b.settle();
}

std::string tourCount(size_t step) { return std::to_string(step + 1) + " of " + std::to_string(tourSteps().size()); }

bool tourShown(const std::string& ops) { return ops.find(" of " + std::to_string(tourSteps().size()) + "\n") != std::string::npos; }

bool overlaps(const UiRect& a, const UiRect& b) {
    return std::min(a.right, b.right) - std::max(a.left, b.left) > 0.5f && std::min(a.bottom, b.bottom) - std::max(a.top, b.top) > 0.5f;
}

void testTourSteps() {
    UiBench b(5410);
    b.app->onTick();
    b.settle();
    TEST_ASSERT(b.click("tour_welcome_start"));
    const size_t last = tourSteps().size() - 1;
    for (size_t i = 0; i <= last; ++i) {
        const std::string ops = b.settle();
        TEST_ASSERT(drawsText(ops, tourCount(i)) && drawsText(ops, tourSteps()[i].title) && drawsText(ops, tourSteps()[i].text));
        TEST_ASSERT(b.has("tour_back") == (i > 0) && b.has("tour_skip") == (i < last) && drawsText(ops, i < last ? "Next" : "Done"));
        const UiRect lit = b.app->tourTarget();
        TEST_ASSERT(lit.width() > 20.0f && lit.height() > 20.0f);
        TEST_ASSERT(b.click("tour_next"));
    }
    TEST_ASSERT(!tourShown(b.settle()) && b.app->activeTabForTest() == ActiveTab::Dashboard && b.has("btn_connect"));

    tourStart(b);
    b.click("tour_next");
    b.settle();
    TEST_ASSERT(b.click("tour_back") && drawsText(b.settle(), tourCount(0)));
    TEST_ASSERT(b.click("tour_skip") && !tourShown(b.settle()));
}

void testTourKeys() {
    UiBench b(5411, "dashboard_light");
    tourStart(b);
    tourKey(b, VK_RIGHT);
    TEST_ASSERT(drawsText(b.settle(), tourCount(1)));
    tourKey(b, VK_RETURN);
    TEST_ASSERT(drawsText(b.settle(), tourCount(2)));
    tourKey(b, VK_LEFT);
    TEST_ASSERT(drawsText(b.settle(), tourCount(1)));
    tourKey(b, VK_LEFT);
    tourKey(b, VK_LEFT);
    TEST_ASSERT(drawsText(b.settle(), tourCount(0)));   // not before the first
    tourKey(b, VK_ESCAPE);
    TEST_ASSERT(!tourShown(b.settle()));

    // One press of Enter is one step, and the one on Done does not reach the page
    b.app->onText("123456789");
    tourStart(b);
    for (size_t i = 0; i < tourSteps().size(); ++i) {
        for (int held = 0; held < 3; ++held) {
            b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
            b.app->onText("\r");
        }
        if (i + 1 < tourSteps().size()) TEST_ASSERT(drawsText(b.settle(), tourCount(i + 1)));
        else TEST_ASSERT(!tourShown(b.settle()));
        if (i + 1 < tourSteps().size()) b.app->onKey(KeyEvent{ VK_RETURN, 0, false, false });
    }
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Dashboard && b.app->sessionTabsForTest().tabCount() == 0);
}

// Nothing done to the dimmed app reaches it
void testTourBlocksInput() {
    for (size_t step = 0; step < tourSteps().size(); ++step) {
        UiBench b(5412, "dashboard_light");
        b.h = 600.0f;   // so that Settings scrolls
        b.app->startTour();
        b.app->goToTourStep(static_cast<int>(step));
        const std::string before = b.settle();
        const AppSettings s = b.id.settings();
        const UiRect box = b.app->tourBoxForTest();
        for (float y = 20.0f; y < b.h; y += 22.0f) {
            for (float x = 6.0f; x < b.w; x += 36.0f) {
                if (box.contains(x, y) || (y < 44.0f && x > b.w - 145.0f)) continue;   // the window's own buttons work
                b.moveTo(x, y);
                for (MouseButtonId m : { MouseButtonId::Left, MouseButtonId::Right }) {
                    b.app->onMouseButton(m, true, x, y);
                    b.app->onMouseButton(m, false, x, y);
                }
                b.app->onWheel(0.0f, -120.0f, x, y);
            }
        }
        TEST_ASSERT(b.app->cursorShape() == ui::CursorShape::Arrow);
        b.moveTo(b.w - 8.0f, 300.0f);   // the scroll bar of Settings
        b.app->onMouseButton(MouseButtonId::Left, true, b.w - 8.0f, 500.0f);
        b.app->onMouseMove(b.w - 8.0f, 550.0f);
        b.app->onMouseButton(MouseButtonId::Left, false, b.w - 8.0f, 550.0f);
        b.app->onText("abc\r");
        for (uint16_t vk : { uint16_t(VK_F1), uint16_t(VK_F8), uint16_t(VK_F11), uint16_t(VK_TAB), uint16_t(VK_DOWN), uint16_t(VK_NEXT), uint16_t(VK_END), uint16_t(VK_DELETE) }) tourKey(b, vk);
        b.shell.held = { VK_CONTROL, VK_SHIFT };
        for (char k : { 'P', 'T', 'W', 'M', 'N', 'F' }) tourKey(b, static_cast<uint16_t>(k));
        b.shell.held = { VK_CONTROL };
        for (char k : { '1', '2', '3', '4', 'T', 'W', 'K', 'V' }) tourKey(b, static_cast<uint16_t>(k));
        b.shell.held.clear();
        b.app->onFilesDropped({ "C:/nothing.txt" }, 600.0f, 300.0f);
        b.app->onMouseLeave();
        TEST_ASSERT(b.settle() == before);
        TEST_ASSERT(b.id.settings().defaultPermissions == s.defaultPermissions && b.id.settings().defaultQuality == s.defaultQuality &&
                    b.id.settings().darkTheme == s.darkTheme && !b.shell.fullscreen);
    }
}

// A desk list in letters a quarter wider than the test font's, as another system's may be
struct WideCanvas : ui::RecordingCanvas {
    float measureTextWidth(std::string_view t, ui::FontRole f) override { return 1.25f * ui::RecordingCanvas::measureTextWidth(t, f); }
};

// The box is always whole, and beside what it explains wherever there is room beside it
void testTourBoxInside() {
    UiBench b(5413, "dashboard_light");
    WideCanvas wide;
    for (uint8_t text = 0; text <= 3; ++text) {
        tourSettings(b.id, [&](AppSettings& s) { s.textSize = text; });
        for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 1280.0f, 800.0f }, { 2560.0f, 1400.0f }, { 640.0f, 420.0f } }) {
            b.app->startTour();
            for (size_t i = 0; i < tourSteps().size(); ++i) {
                b.app->goToTourStep(static_cast<int>(i));
                for (int f = 0; f < 90; ++f) b.app->render(text % 2 ? static_cast<ui::Canvas&>(wide) : b.rc, w, h, 1.0 / 60.0);
                const UiRect box = b.app->tourBoxForTest(), lit = b.app->tourTarget();
                TEST_ASSERT(box.left >= 8.0f && box.top >= 8.0f && box.right <= w - 8.0f && box.bottom <= h - 8.0f);
                TEST_ASSERT(box.width() > 200.0f && box.height() > 80.0f);
                if (w < 900.0f) continue;   // smaller than the window can be: whole is enough
                TEST_ASSERT(lit.width() > 0.0f && lit.left >= 0.0f && lit.top >= 0.0f && lit.right <= w && lit.bottom <= h);
                if (std::string(tourSteps()[i].regions.front()) != "stage") TEST_ASSERT(!overlaps(box, lit));
            }
            b.app->endTour();
        }
    }
}

void testTourFoldedSidebar() {
    UiBench b(5414, "sidebar_collapsed");
    TEST_ASSERT(b.id.settings().sidebarCollapsed && !b.has("desk_block"));
    tourStart(b);
    TEST_ASSERT(b.app->tourTarget().left >= 0.0f && b.app->tourTarget().width() > 100.0f && b.id.settings().sidebarCollapsed);
    TEST_ASSERT(b.click("tour_skip"));
    b.settle();
    TEST_ASSERT(b.id.settings().sidebarCollapsed && !b.has("desk_block"));
}

// The opening and the box glide as one and never pass their place; with Reduce motion they fade where they stand
void testTourMotion() {
    UiBench b(5415, "dashboard_light");
    tourStart(b);
    const UiRect from = b.app->tourBoxForTest(), litFrom = b.app->tourOpeningForTest();
    TEST_ASSERT(b.click("tour_next"));
    std::vector<UiRect> box, lit;
    for (int i = 0; i < 90; ++i) {
        b.frame();
        box.push_back(b.app->tourBoxForTest());
        lit.push_back(b.app->tourOpeningForTest());
    }
    const float boxWay = box.back().left - from.left, litWay = lit.back().left - litFrom.left;
    TEST_ASSERT(std::fabs(boxWay) > 50.0f && std::fabs(litWay) > 50.0f);
    TEST_ASSERT(std::fabs(box.front().left - from.left) < 0.2f * std::fabs(boxWay));
    for (size_t i = 1; i < box.size(); ++i) {
        TEST_ASSERT((box[i].left - box[i - 1].left) * boxWay >= -0.5f);
        const float p = (box[i].left - from.left) / boxWay, q = (lit[i].left - litFrom.left) / litWay;
        TEST_ASSERT(p <= 1.005f && std::fabs(p - q) < 0.02f);
    }
    TEST_ASSERT(std::fabs(lit.back().left - b.app->tourTarget().left) < 0.5f && std::fabs(lit.back().bottom - b.app->tourTarget().bottom) < 0.5f);

    tourSettings(b.id, [](AppSettings& s) { s.reduceMotion = 1; });
    b.settle();
    TEST_ASSERT(b.click("tour_back"));
    std::string ops = b.frame();
    TEST_ASSERT(std::fabs(b.app->tourBoxForTest().left - from.left) < 0.5f);
    const size_t at = ops.find("|" + std::string(tourSteps()[0].text));
    TEST_ASSERT(at != std::string::npos && opacityAt(ops, at) < 0.9f);
    ops = b.settle();
    TEST_ASSERT(opacityAt(ops, ops.find("|" + std::string(tourSteps()[0].text))) > 0.99f && !drawsText(ops, tourSteps()[1].text));
}

// It ends at once for what needs an answer, and at the page it was started from
void testTourGivesWay() {
    UiBench b(5416, "settings_about");
    tourStart(b);
    b.app->askToConnect("123456789");
    TEST_ASSERT(!tourShown(b.frame()) && b.app->activeTabForTest() == ActiveTab::Settings);
    TEST_ASSERT(drawsText(b.settle(), "Connect to 123 456 789?") && b.has("link_connect_cancel"));
    b.click("link_connect_cancel");
    b.settle();
    TEST_ASSERT(b.has("sett_show_tutorial"));   // the page, scrolled as it was

    tourStart(b);
    b.app->restoreFromTray(NotificationType::FileTransferDone);   // a clicked notification shows its panel
    TEST_ASSERT(!tourShown(b.settle()) && drawsText(b.settle(), "Choose files\xE2\x80\xA6"));
}

// Resting the pointer on an edge with a desk behind it connects; not while the tour explains the window
void testTourKeepsGlideHome() {
    UiBench b(5417);
    const uint64_t desk = 555000501;
    b.id.addPairedHost({ desk, "Reception", PairingKey::PublicKey{}, 1700000000ULL });
    tourSettings(b.id, [&](AppSettings& s) {
        s.welcomeSeen = true;
        glidePlace(s, GlideEdge::Right, desk);
    });
    DiscoveredPeer peer;
    peer.deskId = desk;
    peer.hostname = "Reception";
    peer.ip = "127.0.0.1";
    peer.port = 1;
    b.net->injectDiscoveredPeerForTest(peer);
    b.shell.cursor = ui::Point{ 1919, 540 };
    auto rest = [&] {
        for (int i = 0; i < 4; ++i) {
            b.shell.clock += 200;
            b.app->onTick();
        }
        return b.app->sessionTabsForTest().tabCount();
    };
    b.app->startTour();
    TEST_ASSERT(rest() == 0);
    b.app->endTour();
    TEST_ASSERT(rest() == 1);
}

// Steps 6 to 10 show a session that is not there: a drawing under the real bar, and nothing behind it
void testTourSample() {
    TEST_ASSERT(tourSteps().size() == 12);
    TEST_ASSERT(std::string(tourSteps()[4].title) == "Meet Deskpal" &&
                std::string(tourSteps()[4].text) == "Your helper. Ask how something works in CppDesk, or what a message means." &&
                tourSteps()[4].regions == std::vector<std::string>{ "side_deskpal" });
    TEST_ASSERT(std::string(tourSteps()[6].title) == "Deskpal in a session" &&
                std::string(tourSteps()[6].text) == "Here it sees the other screen. Ask \"What does this mean?\" Nothing is sent before you press Send." &&
                tourSteps()[6].regions == std::vector<std::string>{ "sess_deskpal" });
    const auto path = std::filesystem::temp_directory_path() / "cppdesk_tour_sample.ini";
    for (const char* page : { "home_desks", "settings_about", "sidebar_collapsed" }) {
        for (int way = 0; way < 2; ++way) {   // to the end, and skipped in the middle of the sample
            UiBench b(5418, page);
            b.id.setConfigPathForTest(path);
            TEST_ASSERT(b.id.save());
            const std::string file = savedConfig(b.id), before = b.settle();
            const ActiveTab tab = b.app->activeTabForTest();
            const size_t history = b.id.recentSessions().size();
            b.app->startTour();
            for (size_t i = 0; i < (way == 0 ? tourSteps().size() : 9); ++i) {
                const std::string ops = b.settle();
                b.app->onTick();
                const bool sample = i >= 5 && i <= 9;
                TEST_ASSERT(drawsText(ops, "Sample computer") == sample && drawsText(ops, "This desk is ready") == !sample);
                TEST_ASSERT(drawsText(ops, "Keyboard shortcuts") == (i == 8));   // the open More menu
                TEST_ASSERT(!b.app->panelOpen());   // the tour never opens Deskpal
                TEST_ASSERT(!b.has("sess_disconnect") && !b.has("sess_chat") && !b.has("sess_record") && !b.has("sess_deskpal") && !b.has("side_deskpal"));   // under the dimming, out of reach
                TEST_ASSERT(b.app->activeTabForTest() != ActiveTab::RemoteSession);   // what every path that sends asks for
                TEST_ASSERT(b.net->viewerStats().state == ViewerConnectionState::Disconnected && b.app->sessionTabsForTest().tabCount() == 0);
                b.app->goToTourStep(static_cast<int>(i) + 1);
            }
            if (way == 1) b.app->endTour();
            TEST_ASSERT(b.settle() == before && b.app->activeTabForTest() == tab);
            TEST_ASSERT(b.id.recentSessions().size() == history && savedConfig(b.id) == file);
            TEST_ASSERT(b.app->sessionTabsForTest().tabCount() == 0);
        }
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

// Deskpal is closed while the tour runs and comes back as it was afterwards; the tour works without an AI
void testTourDeskpal() {
    for (const bool wasOpen : { false, true }) {
        UiBench b(5422, "home_desks");
        if (wasOpen) {
            TEST_ASSERT(b.click("side_deskpal") && b.app->panelOpen());
            b.settle();
        }
        b.app->startTour();
        TEST_ASSERT(!b.app->panelOpen());
        for (size_t i = 0; i < tourSteps().size(); ++i) {
            const std::string ops = b.settle();
            TEST_ASSERT(!b.app->panelOpen());
            if (i == 4) {
                TEST_ASSERT(drawsText(ops, "Meet Deskpal") && drawsText(ops, "Your helper. Ask how something works in CppDesk, or what a message means."));
                TEST_ASSERT(b.app->tourTarget().width() > 30.0f && b.app->tourTarget().height() > 20.0f);
            } else if (i == 6) {
                TEST_ASSERT(drawsText(ops, "Deskpal in a session") && drawsText(ops, "Here it sees the other screen. Ask \"What does this mean?\" Nothing is sent before you press Send."));
                TEST_ASSERT(b.app->tourTarget().width() > 30.0f && b.app->tourTarget().height() > 20.0f);
            }
            b.app->goToTourStep(static_cast<int>(i) + 1);
        }
        b.settle();
        TEST_ASSERT(b.app->panelOpen() == wasOpen);
    }
}

// Someone at the door, or an update that cannot wait, takes the sample away at once
void testTourSampleGivesWay() {
    {
        UiBench b(5419, "settings_about");
        b.id.addOrUpdateRecentSession(123456789, "Reception", "127.0.0.1");
        const std::string file = savedConfig(b.id);
        const size_t history = b.id.recentSessions().size();
        TEST_ASSERT(!file.empty() && history > 0);
        b.app->startTour();
        b.app->goToTourStep(8);
        TEST_ASSERT(drawsText(b.settle(), "Sample computer"));
        UpdateInfo info;
        info.success = info.checkSucceeded = info.updateRequired = info.mandatory = true;
        info.latestVersion = "9.9.9";
        b.app->onUpdateCheckDone(info, false);
        b.app->onTick();
        const std::string ops = b.frame();
        TEST_ASSERT(!tourShown(ops) && !drawsText(ops, "Sample computer") && !drawsText(ops, "Keyboard shortcuts") && b.app->activeTabForTest() == ActiveTab::Settings);
        TEST_ASSERT(drawsText(b.settle(), "Update required"));
        TEST_ASSERT(savedConfig(b.id) == file && b.id.recentSessions().size() == history && b.app->sessionTabsForTest().tabCount() == 0);
    }
    {
        FixHHost host(5420);
        host.id.addOrUpdateRecentSession(123456789, "Reception", "127.0.0.1");
        host.net->setAutoAcceptIncoming(false);
        TEST_ASSERT(host.net->start());
        FakeShell shell;
        AppUi app(host.id, *host.net, shell, "");
        ui::RecordingCanvas rc;
        auto ops = [&](int frames) {
            for (int i = 0; i < frames; ++i) app.render(rc, 1280, 800, 1.0 / 60.0);
            return rc.serialize();
        };
        const std::string file = savedConfig(host.id);
        const size_t history = host.id.recentSessions().size();
        TEST_ASSERT(!file.empty() && history > 0);
        app.startTour();
        app.goToTourStep(5);
        TEST_ASSERT(drawsText(ops(60), "Sample computer"));
        FixHWire v;
        auto login = std::async(std::launch::async, [&] { return v.loginAsViewer(host.net->hostListenPort()); });
        TEST_ASSERT(fixHWait([&] { return host.net->pendingIncomingRequest().active; }, 8000));
        const std::string first = ops(1);
        TEST_ASSERT(!tourShown(first) && !drawsText(first, "Sample computer") && app.activeTabForTest() == ActiveTab::Dashboard);
        ops(60);
        TEST_ASSERT(app.regionRect("modal_accept").has_value());
        TEST_ASSERT(savedConfig(host.id) == file && host.id.recentSessions().size() == history && app.sessionTabsForTest().tabCount() == 0);
        host.net->respondToIncomingRequest(false, 0);
        login.get();
        TEST_ASSERT(!tourShown(ops(60)));
    }
}

} // namespace

void testTour() {
    std::cout << "[TOUR] The welcome card and the guided tour..." << std::endl;
    testWelcomeSeenConfig();
    testWelcomeCard();
    testWelcomeKeys();
    testGuideHeldEsc();
    testWelcomeMotion();
    testWelcomeWaits();
    testShowTutorialAgain();
    testTourSteps();
    testTourKeys();
    testTourBlocksInput();
    testTourBoxInside();
    testTourFoldedSidebar();
    testTourMotion();
    testTourGivesWay();
    testTourKeepsGlideHome();
    testTourSample();
    testTourDeskpal();
    testTourSampleGivesWay();
}
