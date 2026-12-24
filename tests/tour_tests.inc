// The welcome card on first launch, and the guided tour.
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

} // namespace

void testTour() {
    std::cout << "[TOUR] The welcome card and the guided tour..." << std::endl;
    testWelcomeSeenConfig();
    testWelcomeCard();
    testWelcomeKeys();
    testWelcomeMotion();
    testWelcomeWaits();
    testShowTutorialAgain();
}
