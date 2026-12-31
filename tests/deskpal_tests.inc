// Deskpal, the panel beside the content: its place, its buttons, and what a click or a key in it does.

// Whether every control but the panel's and the window's own ends left of the panel
bool staysBeside(const UiBench& b, float edge) {
    for (const ClickRegion& c : b.app->regionsForTest())
        if (!c.id.starts_with("deskpal_") && !c.id.starts_with("ask_") && !c.id.starts_with("field_ask_") && !c.id.starts_with("queue_") && !c.id.starts_with("win_") && c.rect.right > edge + 0.01f) {
            std::cerr << "  " << c.id << " ends at " << c.rect.right << "\n";
            return false;
        }
    return true;
}

void testDeskpalPlace() {
    UiBench b(5801, "dashboard");
    TEST_ASSERT(!b.app->panelOpen() && b.app->contentWidth() == 1280.0f);
    b.shell.widens = true;
    b.app->togglePanel();
    TEST_ASSERT(b.app->panelOpen() && b.shell.widened == std::vector<float>{ 384.0f });
    b.settle();
    TEST_ASSERT(b.app->contentWidth() == 896.0f && staysBeside(b, 896.0f));
    TEST_ASSERT(b.openSettings());
    b.settle();
    TEST_ASSERT(staysBeside(b, 896.0f));
    b.w = 700.0f;   // never more than 48 percent
    b.settle();
    TEST_ASSERT(std::abs(b.app->contentWidth() - 364.0f) < 0.01f);
    b.w = 1280.0f;
    b.settle();

    // Closing gives the width back. Where the window cannot do it now (it was maximized), it is done when it can.
    b.shell.widens = false;
    b.app->togglePanel();
    b.settle();
    TEST_ASSERT(!b.app->panelOpen() && b.shell.widened.back() == -384.0f);
    b.settle();
    TEST_ASSERT(b.app->contentWidth() == 1280.0f);
    b.shell.widens = true;
    b.app->onTick();
    const size_t calls = b.shell.widened.size();
    TEST_ASSERT(b.shell.widened.back() == -384.0f);
    b.app->onTick();
    TEST_ASSERT(b.shell.widened.size() == calls);
    b.shell.widens = false;   // a window that did not get wider is not made narrower
    b.app->togglePanel();
    b.app->togglePanel();
    TEST_ASSERT(b.shell.widened.size() == calls + 1 && b.shell.widened.back() == 384.0f);

    // The window's own buttons stay in its corner, over the panel; beside them it still drags
    b.shell.ownFrame = true;
    b.app->togglePanel();
    b.settle();
    TEST_ASSERT(b.app->regionRect("win_close") && b.app->regionRect("win_close")->right == 1280.0f && staysBeside(b, 896.0f));
    TEST_ASSERT(b.app->windowAreaAt(1000.0f, 20.0f) == ui::WindowArea::Caption && b.app->windowAreaAt(1270.0f, 20.0f) == ui::WindowArea::Close);
    TEST_ASSERT(b.app->windowAreaAt(1000.0f, 60.0f) == ui::WindowArea::Client);
}

// With the panel open the picture is scaled into what is left, and a click lands where it is seen
void testDeskpalPicture() {
    UiSession s(5802);
    s.b.net->injectViewerFrameForTest(flat(640, 480, 90, 60, 30), 640, 480);
    s.b.app->onFrameReady();
    s.b.settle();
    tourKey(s.b, VK_F8);   // take control: a session with this PC starts as view only
    s.b.app->togglePanel();
    s.b.settle();
    TEST_ASSERT(staysBeside(s.b, 896.0f));
    inputAt(s.host, 300);

    auto button = [&](bool down, float x, float y) {
        s.b.moveTo(x, y);
        s.b.app->onMouseButton(MouseButtonId::Left, down, x, y);
        return s.host.waitFor(PacketType::INPUT_MOUSE_BUTTON, 3000, [&](const std::vector<uint8_t>& p) {
            float at[2]{};
            if (p.size() < 10 || (p[1] != 0) != down) return false;
            std::memcpy(at, p.data() + 2, sizeof(at));
            return !down || (std::abs(at[0] - x / 896.0f) < 0.001f && std::abs(at[1] - (y - 86.0f) / 672.0f) < 0.001f);   // 640x480, 1.4 times as large, in the middle
        });
    };
    TEST_ASSERT(button(true, 895.0f, 400.0f) && button(false, 895.0f, 400.0f));
    TEST_ASSERT(button(true, 448.0f, 100.0f));
    TEST_ASSERT(button(false, 1000.0f, 400.0f));   // let go over the panel: over there it is let go too
    inputAt(s.host, 300);

    for (float x : { 897.0f, 1000.0f, 1279.0f }) {
        s.b.shell.clock += 100;
        s.b.moveTo(x, 700.0f);
        s.b.app->onWheel(0.0f, 120.0f, x, 700.0f);
        for (MouseButtonId btn : { MouseButtonId::Left, MouseButtonId::Right, MouseButtonId::Middle }) {
            s.b.app->onMouseButton(btn, true, x, 700.0f);
            s.b.app->onMouseButton(btn, false, x, 700.0f);
        }
        s.b.settle();
    }
    TEST_ASSERT(inputAt(s.host, 300) == 0);
}

// The same button at home, in Settings, with the sidebar folded, in a session and in full screen; it opens and closes
void testDeskpalButtons() {
    for (const char* state : { "home_desks", "settings_about", "sidebar_collapsed", "session_view", "session_fullscreen", "sessions_empty" }) {
        UiBench b(5803, state);
        const std::string id = std::string(state).starts_with("session_") ? "sess_deskpal" : "side_deskpal";
        TEST_ASSERT(b.has(id) && !b.has("sess_ask") && !b.app->panelOpen());
        const auto at = b.app->regionRect(id);
        TEST_ASSERT(at && at->left >= 0.0f && at->width() >= 30.0f && at->height() >= 30.0f && at->bottom <= 90.0f);
        TEST_ASSERT(b.click(id) && b.app->panelOpen());
        const std::string ops = b.settle();
        TEST_ASSERT(b.has("ask_close") && drawsText(ops, "Deskpal") && drawsText(ops, "How can I help, Jane?"));   // also without a service for an AI
        TEST_ASSERT(b.has("ask_show_connect") == (id == "side_deskpal"));
        TEST_ASSERT(b.click(id) && !b.app->panelOpen());
        b.settle();
        TEST_ASSERT(b.click(id));
        b.settle();
        TEST_ASSERT(b.click("ask_close") && !b.app->panelOpen());
    }
    UiBench b(5803, "session_view");
    b.click("sess_more");
    b.settle();
    TEST_ASSERT(b.has("sess_taskmgr") && !b.has("sess_ask_ai"));

    // Nothing connected: Claude or ChatGPT, then Connect, which leads to Settings
    AskBench s(5804);
    s.ai->setups[0].saved = s.ai->setups[1].saved = false;
    TEST_ASSERT(s.click("sess_deskpal") && s.b.has("ask_pick_claude") && s.b.has("ask_pick_openai") && !s.b.has("field_ask_question") && !s.b.has("ask_menu"));
    s.type("lost");
    TEST_ASSERT(s.click("ask_pick_claude") && s.click("ask_connect"));
    TEST_ASSERT(s.b.app->activeTabForTest() == ActiveTab::Settings && drawsText(s.b.settle(), "Claude") && s.b.has("sett_ai_claude") && s.ai->asked.empty());
    s.ai->setups[1].saved = true;
    s.ai->chosen.maker = Maker::Claude;
    TEST_ASSERT(!drawsPart(s.tick(), "lost") && s.b.has("field_ask_question"));
}

void testDeskpalGreeting() {
    const auto greets = [](const std::string& name) {
        UiBench b(5805, "home_desks");
        AppSettings set = b.id.settings();
        set.displayName = name;
        b.id.updateSettings(set);
        b.click("side_deskpal");
        const std::string ops = b.settle();
        const size_t at = ops.find("|How can I help"), end = ops.find('\n', at);
        TEST_ASSERT(at != std::string::npos && ops.find(b.id.hostname(), at) == std::string::npos);
        return at == std::string::npos ? std::string() : ops.substr(at + 1, end - at - 1);
    };
    TEST_ASSERT(greets("Jane") == "How can I help, Jane?" && greets("") == "How can I help you?");
    const std::string cut = greets("Maximiliane Wolkenstein-Hohenfels");   // a name is never cut
    ui::RecordingCanvas rc;
    TEST_ASSERT(cut == "How can I help?" && rc.measureTextWidth(cut, ui::FontRole::Title) <= 336.0f);
}

// At home the talk is about CppDesk, in a session about the other computer, and neither sees the other
void testDeskpalTalks() {
    AskBench s(5806);
    TEST_ASSERT(s.click("sess_deskpal") && s.b.has("ask_plus") && s.click("ask_row_0"));
    TEST_ASSERT(drawsText(s.b.settle(), "Explain what I see") && s.ai->asked.empty() && s.click("ask_send") && s.ai->asked.size() == 1);
    TEST_ASSERT(s.ai->asked[0].subject == cppdesk::ai::Subject::OtherComputer && s.ai->asked[0].appFacts.empty());
    TEST_ASSERT(drawsText(s.b.settle(), "Looking at Office"));
    s.answer("A desktop.");
    s.type("Half a thought");
    s.b.app->switchTabForTest(ActiveTab::Dashboard);
    std::string ops = s.b.settle();
    TEST_ASSERT(s.b.app->panelOpen() && !drawsPart(ops, "A desktop.") && !drawsPart(ops, "Half a thought") && s.b.has("ask_plus") && s.b.has("ask_show_send_file"));
    TEST_ASSERT(s.ask("How do I send a file?") && s.ai->asked.back().subject == cppdesk::ai::Subject::CppDesk && s.ai->asked.back().turns.size() == 1);
    ops = s.answer("Open Files. [send_file]");
    TEST_ASSERT(drawsText(ops, "Open Files. \"Send a file\"") && s.b.has("ask_show_send_file") && !s.b.has("ask_note_0"));
    s.b.app->switchTabForTest(ActiveTab::RemoteSession);
    ops = s.b.settle();
    TEST_ASSERT(drawsPart(ops, "A desktop.") && drawsPart(ops, "Half a thought") && !drawsPart(ops, "Open Files."));
}

// The keys go where the person clicked last
void testDeskpalKeys() {
    UiSession s(5807);
    FakeAiService* ai = giveAi(s.b);
    ai->setups[0].saved = true;
    AskBench::sayAll(s.b);
    s.b.net->injectViewerFrameForTest(flat(640, 480, 90, 60, 30), 640, 480);
    s.b.app->onFrameReady();
    s.b.settle();
    tourKey(s.b, VK_F8);
    const auto key = [&](uint16_t vk) {   // how many of them reach the other computer
        inputAt(s.host, 200);
        tourKey(s.b, vk);
        s.b.settle();
        return inputAt(s.host, 300);
    };
    const auto press = [&](float x, float y) {
        s.b.moveTo(x, y);
        s.b.app->onMouseButton(MouseButtonId::Left, true, x, y);
        s.b.app->onMouseButton(MouseButtonId::Left, false, x, y);
        s.b.settle();
    };
    TEST_ASSERT(key('X') == 2);
    s.b.app->onKey(KeyEvent{ VK_SHIFT, 0, true, false });
    TEST_ASSERT(s.b.click("sess_deskpal"));   // it has the keyboard at once, and nothing stays pressed over there
    TEST_ASSERT(s.host.waitFor(PacketType::INPUT_KEY_EVENT, 3000, [](const std::vector<uint8_t>&) { return true; }));
    s.b.settle();
    TEST_ASSERT(key('X') == 0);
    s.b.app->onText("mine");
    TEST_ASSERT(drawsText(s.b.settle(), "mine"));
    for (int i = 0; i < 12; ++i) TEST_ASSERT(key(VK_TAB) == 0);   // Tab stays in it
    press(500.0f, 400.0f);
    TEST_ASSERT(key('X') == 2 && s.b.app->panelOpen());
    s.b.app->onText("not mine");
    TEST_ASSERT(!drawsPart(s.b.settle(), "not mine"));
    press(1100.0f, 60.0f);   // anywhere in the panel
    TEST_ASSERT(key('X') == 0);
    TEST_ASSERT(s.b.click("ask_plus"));
    s.b.settle();
    TEST_ASSERT(s.b.has("askm_screen") && key(VK_ESCAPE) == 0 && !s.b.has("askm_screen") && key('X') == 0);
    TEST_ASSERT(key(VK_ESCAPE) == 0 && s.b.app->panelOpen() && key('X') == 2);   // back to the picture; the session goes on
    TEST_ASSERT(s.b.net->viewerStats().state == ViewerConnectionState::Connected);

    // Pages that have keys of their own
    AskBench h(5808, "home_desks");
    TEST_ASSERT(h.click("side_deskpal"));
    for (int i = 0; i < 20; ++i) {
        tourKey(h.b, i % 2 ? VK_TAB : VK_DOWN);
        if (i % 2) h.b.app->onText("\t");
        h.b.settle();
        TEST_ASSERT(h.b.app->askFocusForTest().starts_with("ask_") || h.b.app->askFocusForTest() == "deskpal_edge" || h.b.app->isTextInputFocused());
    }
    TEST_ASSERT(h.click("field_ask_question"));
    h.type("Kept");
    tourKey(h.b, VK_ESCAPE);
    TEST_ASSERT(h.b.app->panelOpen() && !h.b.app->isTextInputFocused() && drawsText(h.b.settle(), "Kept"));
    h.type("lost");
    TEST_ASSERT(!drawsPart(h.b.settle(), "lost"));
}

void testDeskpalMenus() {
    AskBench s(5809);
    s.ai->offered = true;
    s.ai->chatGpt.state = cppdesk::ai::SignIn::Done;
    const struct { Maker maker; Way way; const char *name, *who; } uses[] = {
        { Maker::OpenAI, Way::Key, "ChatGPT", "Using ChatGPT with your API key" }, { Maker::OpenAI, Way::Account, "ChatGPT", "Using your ChatGPT plan" },
        { Maker::Claude, Way::Key, "Claude", "Using Claude with your API key" } };
    TEST_ASSERT(s.click("sess_deskpal"));
    for (const auto& u : uses) {
        s.ai->chosen.maker = u.maker;
        s.ai->chosen.way = u.way;
        TEST_ASSERT(drawsText(s.tick(), u.name) && s.click("ask_menu") && drawsText(s.b.settle(), u.who));
        for (const char* id : { "askm_new", "askm_change", "askm_disconnect", "askm_settings" }) TEST_ASSERT(s.b.has(id));
        TEST_ASSERT(s.b.has("askm_usage") == (u.way == Way::Account));
        tourKey(s.b, VK_ESCAPE);
        s.b.settle();
    }
    TEST_ASSERT(s.ask("Why?"));
    s.answer("So.");
    TEST_ASSERT(s.click("ask_menu") && s.click("askm_new"));
    TEST_ASSERT(!drawsPart(s.tick(), "So.") && s.ask("And?") && s.ai->asked.back().turns.size() == 1);

    // The key counts, the plan does not
    s.ai->used = { 12, 3000, 400 };
    TEST_ASSERT(s.click("ask_model") && drawsPart(s.b.settle(), "12 questions, about 3,400 tokens used since CppDesk was started"));
    TEST_ASSERT(s.click("askm_model_model-b") && s.ai->chosen.claudeModel == "model-b" && drawsText(s.b.settle(), "Model B"));

    // Disconnect asks first
    TEST_ASSERT(s.click("ask_menu") && s.click("askm_disconnect") && s.ai->setups[1].saved && s.b.has("askm_cancel"));
    TEST_ASSERT(s.click("askm_cancel") && s.ai->setups[1].saved);
    TEST_ASSERT(s.click("ask_menu") && s.click("askm_disconnect") && s.click("askm_yes") && !s.ai->setups[1].saved);

    TEST_ASSERT(s.click("ask_menu") || s.b.has("ask_connect"));
}

// A thing with a check mark under + goes away by the same item, and its words with it
void testDeskpalPlusOff() {
    AskBench s(5908);
    const auto pick = [&](const char* id) { TEST_ASSERT(s.click("ask_plus") && s.click(id)); };
    TEST_ASSERT(s.click("sess_deskpal"));
    pick("askm_message");
    s.type("old words");
    pick("askm_message");
    TEST_ASSERT(!s.b.has("field_ask_message"));
    s.type("Why?");   // the cursor is in the question
    TEST_ASSERT(s.click("ask_send") && s.ai->asked.size() == 1 && s.ai->asked.back().turns.back().question == "Why?");
    TEST_ASSERT(s.ai->asked.back().turns.back().untrusted.empty());
    s.answer("So.");
    pick("askm_message");
    TEST_ASSERT(s.b.has("field_ask_message") && !drawsPart(s.tick(), "old words"));

    TEST_ASSERT(s.b.has("ask_drop_picture"));
    pick("askm_screen");
    TEST_ASSERT(!s.b.has("ask_drop_picture") && s.ask("And?") && !s.ai->asked.back().turns.back().picture);
    s.answer("So.");
    pick("askm_screen");
    TEST_ASSERT(s.b.has("ask_drop_picture"));
}

// In the middle before the first question, at the bottom after it; at once with Reduce motion
void testDeskpalBox() {
    for (const bool reduce : { false, true }) {
        AskBench s(5810);
        tourSettings(s.b.id, [&](AppSettings& a) { a.reduceMotion = reduce ? 1 : 2; });
        TEST_ASSERT(s.click("sess_deskpal"));
        const float empty = s.b.app->regionRect("ask_send")->bottom;
        TEST_ASSERT(empty < 600.0f && s.click("field_ask_question"));
        s.type("Why?");
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.frame();
        s.b.frame();
        const float soon = s.b.app->regionRect("ask_stop")->bottom;
        s.b.settle();
        const float down = s.b.app->regionRect("ask_stop")->bottom;
        TEST_ASSERT(down > 760.0f && down < 800.0f && (reduce ? soon == down : soon > empty && soon < down - 20.0f));
        // A long question gets a third of the panel and no more
        s.answer("So.");
        s.type(longText());
        TEST_ASSERT(s.b.app->regionRect("field_ask_question")->height() > 200.0f && s.b.app->regionRect("field_ask_question")->height() < 290.0f);
    }
}

// From Help the words come along; nothing is sent, and a key among them is taken out
void testDeskpalFromHelp() {
    AskBench s(5811, "home_desks");
    helpOpen(s.b, std::string("why is it slow ") + kAskKey);
    TEST_ASSERT(s.click("help_ask") && s.b.app->panelOpen() && s.ai->asked.empty());
    std::string ops = s.b.settle();
    TEST_ASSERT(!s.b.has("help_close") && drawsText(ops, "why is it slow [key removed]") && drawsText(ops, "A key was taken out of the text."));
    TEST_ASSERT(s.click("ask_send") && s.ai->asked.size() == 1);
    s.answer("Because.");
    s.type("My draft");
    helpOpen(s.b, "and now?");
    TEST_ASSERT(s.click("help_ask") && drawsPart(s.b.settle(), "My draft") && drawsPart(s.b.settle(), "and now?"));   // added, not in its place

    UiBench b(5811, "home_desks");   // without an AI it leads to the choice of one
    giveAi(b);
    helpOpen(b, "send a file");
    TEST_ASSERT(b.click("help_ask"));
    b.settle();
    TEST_ASSERT(b.has("ask_connect") && b.has("ask_show_send_file") && b.click("ask_show_send_file"));
    ops = b.settle();
    TEST_ASSERT(placeShown(b) && drawsText(ops, "Choose this") && !overlaps(b.app->tourBoxForTest(), b.app->tourTarget()));
}

// Somebody is connected to this PC: one line, and nothing to press but the way out
void testDeskpalVisitor() {
    for (const char* state : { "home_desks", "session_view" }) {
        AskBench s(5812, state);
        TEST_ASSERT(s.click(s.b.has("sess_deskpal") ? "sess_deskpal" : "side_deskpal") && s.ask("Secret?"));
        s.b.app->showGuestForTest("Someone");
        const std::string ops = s.tick();
        TEST_ASSERT(drawsText(ops, kAskGuest) && !drawsPart(ops, "Secret?") && !drawsPart(ops, "How can I help"));
        for (const ClickRegion& c : s.b.app->regionsForTest()) TEST_ASSERT(!c.id.starts_with("field_ask_") && (!c.id.starts_with("ask_") || c.id == "ask_close"));
    }
}

// Settings with the panel open: under 640 content width, Settings closes the panel and opening the panel leaves Settings
void testDeskpalSettingsNarrow() {
    // Panel open on Home at 900 wide -> opening Settings closes the panel and it stays closed after Back
    for (int way = 0; way < 4; ++way) {
        AskBench s(5813, "home_desks");
        s.b.w = 900.0f;
        s.b.h = 600.0f;
        if (way == 2) s.ai->setups[0].saved = s.ai->setups[1].saved = false;   // Connect button in choice
        s.b.settle();
        TEST_ASSERT(s.click("side_deskpal") && s.b.app->panelOpen() && s.b.app->contentWidth() < 640.0f);
        if (way == 0) {
            s.b.app->switchTabForTest(ActiveTab::Settings);
            s.b.settle();
        } else if (way == 1) {   // Show me -> a Settings place
            s.b.app->showPlace("theme");
            s.b.settle();
        } else if (way == 2) {   // Connect in the panel
            TEST_ASSERT(s.click("ask_connect"));
        } else {                 // Settings in the maker menu
            TEST_ASSERT(s.click("ask_menu") && s.click("askm_settings"));
        }
        TEST_ASSERT(s.b.app->activeTabForTest() == ActiveTab::Settings && !s.b.app->panelOpen());
        if (way == 1) s.b.app->endTour();
        s.b.settle();
        TEST_ASSERT(s.click("side_back") && s.b.app->activeTabForTest() == ActiveTab::Dashboard && !s.b.app->panelOpen());
    }

    // Opening the panel while Settings is narrow leaves Settings for the page it came from
    for (const bool fromSession : { false, true }) {
        UiBench b(5814, fromSession ? "session_view" : "home_desks");
        b.w = 900.0f;
        b.h = 600.0f;
        b.settle();
        if (fromSession) {
            TEST_ASSERT(b.click("sess_sidebar"));
            b.settle();
            TEST_ASSERT(b.openSettings());
        } else {
            TEST_ASSERT(b.openSettings());
        }
        b.settle();
        TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings && !b.app->panelOpen());
        TEST_ASSERT(b.click("side_deskpal") && b.app->panelOpen());
        TEST_ASSERT(b.app->activeTabForTest() == (fromSession ? ActiveTab::RemoteSession : ActiveTab::Dashboard));
    }

    // Exact boundary: 1183 -> 799 (closes), 1184 -> 800 (stays), and when the window can widen at 900 it stays
    for (const float w : { 1183.0f, 1184.0f }) {
        UiBench b(5815, "home_desks");
        b.w = w;
        b.settle();
        TEST_ASSERT(b.click("side_deskpal"));
        b.app->switchTabForTest(ActiveTab::Settings);
        b.settle();
        TEST_ASSERT(b.app->panelOpen() == (w >= 1184.0f));
    }
    UiBench wide(5816, "home_desks");
    wide.w = 900.0f;
    wide.settle();
    TEST_ASSERT(wide.openSettings());
    wide.settle();
    wide.shell.widens = true;
    TEST_ASSERT(wide.click("side_deskpal") && wide.app->panelOpen() && wide.app->activeTabForTest() == ActiveTab::Settings);
}

// Task manager open, Deskpal's details wanted, drawer closed: the details are asked for again
void testDeskpalDetailsAfterTaskManager() {
    AskBench s(5817);
    NetworkEngine& net = *s.b.net;
    net.setClipboardSyncEnabled(false);
    TEST_ASSERT(net.startViewerOnly());
    FixHListener l;
    FixHWire host;
    TEST_ASSERT(fixL_ConnectToFake(net, l, host));
    const auto tick = [&] {
        s.b.app->showViewerStateForTest(net.viewerStats().state);
        s.tick();
    };
    const auto waitDiag = [&](uint8_t want) {
        return host.waitFor(PacketType::DIAGNOSTICS_REQ, 5000, [want](const std::vector<uint8_t>& p) { return p.size() == 1 && p[0] == want; });
    };
    tick();
    TEST_ASSERT(s.click("sess_more") && s.click("sess_taskmgr"));
    tick();
    TEST_ASSERT(waitDiag(1));
    TEST_ASSERT(s.click("sess_deskpal") && addToAsk(s.b, "details"));
    tick();
    TEST_ASSERT(s.click("drawer_close"));
    TEST_ASSERT(waitDiag(0));
    tick();
    TEST_ASSERT(waitDiag(1));
    SystemDiagnosticsPayload d;
    d.osVersion = "Windows 11 Pro";
    net.injectDiagnosticsForTest(d);
    tick();
    TEST_ASSERT(drawsPart(s.b.settle(), "Windows 11 Pro"));
    net.disconnectViewer();
    net.stop();
}

// With an AI connected, the tour still closes the panel, restores it afterwards, and never sends anything
void testDeskpalTourWithAi() {
    AskBench s(5818, "home_desks");
    TEST_ASSERT(s.click("side_deskpal") && s.b.app->panelOpen());
    s.b.app->startTour();
    TEST_ASSERT(!s.b.app->panelOpen());
    for (size_t i = 0; i < tourSteps().size(); ++i) {
        s.b.settle();
        TEST_ASSERT(!s.b.app->panelOpen());
        s.b.app->goToTourStep(static_cast<int>(i) + 1);
    }
    s.b.settle();
    TEST_ASSERT(s.b.app->panelOpen() && s.ai->asked.empty());
}

// The 9 Deskpal snapshot states (and their dark twins) are listed and draw what they name
void testDeskpalSnapshots() {
    const auto names = AppUi::snapshotStateNames();
    const char* const want[] = { "deskpal_home", "deskpal_home_ready", "deskpal_session", "deskpal_menu_maker", "deskpal_menu_plus",
                                 "deskpal_menu_model", "deskpal_hidden_side", "deskpal_fullscreen", "deskpal_locked" };
    for (const char* base : want) {
        for (const std::string name : { std::string(base), std::string(base) + "_dark" }) {
            TEST_ASSERT(std::find(names.begin(), names.end(), name) != names.end());
            UiBench b(5819, name);
            const std::string ops = b.settle();
            TEST_ASSERT(b.app->panelOpen());
            if (std::string(base) == "deskpal_home") TEST_ASSERT(b.has("ask_connect") && b.has("ask_pick_claude") && b.has("ask_pick_openai"));
            else if (std::string(base) == "deskpal_home_ready") TEST_ASSERT(b.has("field_ask_question") && b.has("ask_show_connect") && drawsText(ops, "How can I help, Jane?"));
            else if (std::string(base) == "deskpal_session") TEST_ASSERT(b.has("field_ask_question") && b.has("ask_plus") && b.has("ask_row_0"));
            else if (std::string(base) == "deskpal_menu_maker") TEST_ASSERT(b.has("askm_new") && b.has("askm_settings"));
            else if (std::string(base) == "deskpal_menu_plus") TEST_ASSERT(b.has("askm_part") && b.has("askm_screen") && b.has("askm_details"));
            else if (std::string(base) == "deskpal_menu_model") {
                TEST_ASSERT(drawsPart(ops, "tokens used since CppDesk was started"));
                WideCanvas wide;
                for (int f = 0; f < 4; ++f) b.app->render(wide, b.w, b.h, 1.0 / 60.0);
                const std::string wops = wide.serialize();
                const size_t at = wops.find("tokens used since CppDesk was started"), bol = wops.rfind('\n', at);
                const std::string line = wops.substr(bol == std::string::npos ? 0 : bol + 1, wops.find('\n', at) - (bol == std::string::npos ? 0 : bol + 1));
                float l = 0.0f, t = 0.0f, r = 0.0f, bt = 0.0f;
                char font[16] = {};
                TEST_ASSERT(std::sscanf(line.c_str(), "drawText %f %f %f %f %15s", &l, &t, &r, &bt, font) == 5);
                const std::string text = line.substr(line.find('|') + 1);
                TEST_ASSERT(std::string(font) == "Small" ? wide.measureTextWidth(text, ui::FontRole::Small) <= r - l + 1.0f
                                                         : wide.measureTextBlock(text, ui::FontRole::Tooltip, r - l).y <= bt - t + 1.0f);
            }
            if (std::string(base).starts_with("deskpal_menu_")) {   // menus stay inside the panel, never over the other screen
                const auto& regs = b.app->regionsForTest();
                const auto it = std::find_if(regs.begin(), regs.end(), [](const ClickRegion& c) { return c.id == "askm_menu_absorb"; });
                TEST_ASSERT(it != regs.end() && it->rect.left >= b.app->contentWidth() + 4.0f && it->rect.right <= b.w - 4.0f);
            }
            else if (std::string(base) == "deskpal_hidden_side") TEST_ASSERT(b.id.settings().sidebarCollapsed && b.has("side_deskpal") && b.has("field_ask_question"));
            else if (std::string(base) == "deskpal_fullscreen") TEST_ASSERT(b.has("island_fs_btn") && b.has("sess_deskpal") && b.has("field_ask_question"));
            else if (std::string(base) == "deskpal_locked") TEST_ASSERT(drawsText(ops, kAskGuest) && !b.has("field_ask_question"));
        }
    }
}

// The five visual details: Chat font for talk/box/note, left-aligned greeting, solid Deskpal pointer + session gap, sidebar alignment + gap, folded sidebar spacing
void testDeskpalLooks() {
    auto lastLineOf = [](const std::string& ops, const std::string& text) {
        const size_t at = ops.rfind("|" + text + "\n");
        if (at == std::string::npos) return std::string();
        const size_t bol = ops.rfind('\n', at);
        return ops.substr(bol == std::string::npos ? 0 : bol + 1, at + text.size() + 1 - (bol == std::string::npos ? 0 : bol + 1));
    };

    // 1. Chat font for question, answer, box/hint, note; Tooltip stays for small lines
    {
        UiBench b(5820, "ask_answer");
        const std::string ops = b.settle();
        TEST_ASSERT(lastLineOf(ops, "The printer does not print. What does this message mean?").find(" Chat ") != std::string::npos);
        TEST_ASSERT(lastLineOf(ops, "Reply").find(" Chat ") != std::string::npos);
        TEST_ASSERT(ops.find(" Chat ") != std::string::npos);
        const size_t ansAt = ops.find("|The spooler, the Windows service");
        TEST_ASSERT(ansAt != std::string::npos && ops.substr(ops.rfind('\n', ansAt) + 1, ansAt - ops.rfind('\n', ansAt)).find(" Chat ") != std::string::npos);
        const size_t withAt = ops.find("|Office's screen\n");
        TEST_ASSERT(withAt != std::string::npos && ops.substr(ops.rfind('\n', withAt) + 1, withAt - ops.rfind('\n', withAt)).find(" Tooltip ") != std::string::npos);
        TEST_ASSERT(lastLineOf(ops, "AI answers can be wrong. Check before you act.").find(" Tooltip ") != std::string::npos);
        TEST_ASSERT(b.click("ask_note_0"));
        const std::string noteOps = b.settle();
        const size_t nAt = noteOps.find("|Office, ");
        TEST_ASSERT(nAt != std::string::npos && noteOps.substr(noteOps.rfind('\n', nAt) + 1, nAt - noteOps.rfind('\n', nAt)).find(" Chat ") != std::string::npos);
    }
    {
        UiBench b(5821, "ask_notes");
        const std::string ops = b.settle();
        const size_t nAt = ops.find("|Your question, files and pictures go to OpenAI with your key.");
        TEST_ASSERT(nAt != std::string::npos && ops.substr(ops.rfind('\n', nAt) + 1, nAt - ops.rfind('\n', nAt)).find(" Chat ") != std::string::npos);
    }

    // 2. Greeting and "Choose who answers" are left-aligned at the panel's left text edge (contentWidth + 24)
    for (const char* state : { "deskpal_home", "deskpal_home_ready" }) {
        UiBench b(5822, state);
        const std::string ops = b.settle();
        const float leftEdge = b.app->contentWidth() + 24.0f;
        const std::string greet = lastLineOf(ops, "How can I help, Jane?");
        float gl = 0.0f;
        TEST_ASSERT(std::sscanf(greet.c_str(), "drawText %f", &gl) == 1 && std::abs(gl - leftEdge) < 0.5f && greet.find(" LC ") != std::string::npos);
        const std::string tag = lastLineOf(ops, "Deskpal");
        float tl = 0.0f;   // tag box starts at pointer tip x + 12
        TEST_ASSERT(std::sscanf(tag.c_str(), "drawText %f", &tl) == 1 && std::abs(tl - (leftEdge + 12.0f)) < 0.5f);
        if (std::string(state) == "deskpal_home") {
            const std::string choose = lastLineOf(ops, "Choose who answers");
            float cl = 0.0f;
            TEST_ASSERT(std::sscanf(choose.c_str(), "drawText %f", &cl) == 1 && std::abs(cl - leftEdge) < 0.5f && choose.find(" LC ") != std::string::npos);
        }
    }

    // 3. Solid Deskpal pointer (filled in accent, not outline with tint) + 8 more pixels (12 total) between Deskpal and Pointer in session bar
    {
        UiBench b(5823, "session_view");
        const std::string ops = b.settle();
        const auto dp = b.app->regionRect("sess_deskpal"), ptr = b.app->regionRect("sess_input_toggle");
        TEST_ASSERT(dp && ptr && std::abs((ptr->left - dp->right) - 12.0f) < 0.5f);
        // No 0.14-alpha tint fillPath inside Deskpal button (solid fill has alpha 1.00)
        TEST_ASSERT(ops.find("fillPath") != std::string::npos);
        const size_t dpText = ops.find("|Deskpal\n");
        TEST_ASSERT(dpText != std::string::npos);
        const size_t fp = ops.rfind("fillPath", dpText);
        TEST_ASSERT(fp != std::string::npos && ops.substr(fp, dpText - fp).find(",1.00\n") != std::string::npos);
    }

    // 4. Sidebar button: word in BodyBold at same x as "All", icon aligned with "All", 8 more pixels before "Desks"
    {
        UiBench b(5824, "home_desks");
        const std::string ops = b.settle();
        const std::string dp = lastLineOf(ops, "Deskpal"), all = lastLineOf(ops, "All"), desks = lastLineOf(ops, "Desks");
        float dpl = 0.0f, alll = 0.0f, desksTop = 0.0f;
        TEST_ASSERT(dp.find(" BodyBold ") != std::string::npos);
        TEST_ASSERT(std::sscanf(dp.c_str(), "drawText %f", &dpl) == 1 && std::sscanf(all.c_str(), "drawText %f", &alll) == 1 && std::abs(dpl - alll) < 0.5f);
        const auto btn = b.app->regionRect("side_deskpal");
        float dummy = 0.0f;
        TEST_ASSERT(btn && std::sscanf(desks.c_str(), "drawText %f %f", &dummy, &desksTop) == 2 && desksTop - btn->bottom >= 17.5f);
    }

    // 5. Folded sidebar top-left two icons: same height, 8 pixels between them
    {
        UiBench b(5825, "deskpal_hidden_side");
        b.settle();
        const auto tog = b.app->regionRect("side_toggle"), dp = b.app->regionRect("side_deskpal");
        TEST_ASSERT(tog && dp && std::abs(tog->height() - dp->height()) < 0.5f && std::abs((dp->left - tog->right) - 8.0f) < 0.5f);
    }
}

// Box 1: the other screen goes along by itself, with mouse position, unchanged reuse, black/missing skipped, notes first, Stop while making
void testDeskpalAutoScreen() {
    // 1. Notes first: screen is on in a session, shown as "Office's screen" with cross; nothing packed or sent before OK
    {
        AskBench s(5826, "session_view", false);
        TEST_ASSERT(s.click("sess_deskpal"));
        std::string ops = s.b.settle();
        TEST_ASSERT(s.b.has("ask_drop_picture") && drawsText(ops, "Office's screen") && s.b.app->askPacksForTest() == 0);
        // Move mouse over the middle of the remote picture (contentWidth=896, stage top=44..800, 1920x1080 aspect fit inside 896x756 -> 896x504 centered at y=44+126=170..674)
        s.b.moveTo(448.0f, 422.0f);
        TEST_ASSERT(!s.ask("What is here?") && s.ai->asked.empty() && s.b.app->askPacksForTest() == 0);
        ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, kAskPictureLine) && s.b.has("ask_ok"));
        TEST_ASSERT(s.click("ask_ok") && s.ai->asked.size() == 1 && s.b.app->askPacksForTest() == 1);
        const auto& t0 = s.ai->asked[0].turns[0];
        TEST_ASSERT(t0.picture && t0.picture->w == 1920 && t0.picture->h == 1080);
        TEST_ASSERT(t0.mouse && std::abs(t0.mouse->first - 960) <= 4 && std::abs(t0.mouse->second - 540) <= 4);
        ops = s.answer("A screen.");
        TEST_ASSERT(!drawsPart(ops, "The last picture goes along again."));

        // 2. Small change (430 x 120 message box on 1920 x 1080, ~2.5%): never reused as stale, sent bytes hold the new rectangle
        std::vector<uint8_t> withBox = flat(1920, 1080, 120, 120, 120);
        s.b.net->injectViewerFrameForTest(withBox, 1920, 1080);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.ask("Before message?") && s.b.app->askPacksForTest() == 2);
        const std::vector<uint8_t> beforePng = s.ai->asked.back().turns.back().picture->png;
        s.answer("Clean screen.");
        for (int y = 480; y < 600; ++y) {
            for (int x = 745; x < 1175; ++x) {
                uint8_t* p = &withBox[(static_cast<size_t>(y) * 1920 + static_cast<size_t>(x)) * 4];
                p[0] = 20; p[1] = 230; p[2] = 240; p[3] = 255;
            }
        }
        s.b.net->injectViewerFrameForTest(withBox, 1920, 1080);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.ask("What does this message mean?") && s.b.app->askPacksForTest() == 3);
        const std::vector<uint8_t> afterPng = s.ai->asked.back().turns.back().picture->png;
        const std::vector<uint8_t> expectedPng = cppdesk::ai::makePicture(withBox.data(), 1920, 1080, { 0.0f, 0.0f, 1.0f, 1.0f }, cppdesk::ai::kPictureLongSide).png;
        TEST_ASSERT(afterPng != beforePng && afterPng == expectedPng);
        s.answer("A warning box.");

        // 3. Another whole-frame change: packed anew
        s.b.net->injectViewerFrameForTest(flat(1920, 1080, 180, 140, 100), 1920, 1080);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.ask("And now?") && s.b.app->askPacksForTest() == 4);
        s.answer("Changed.");

        // 4. Cross turns it off for this talk until "+" -> "Office's screen" adds it again
        TEST_ASSERT(s.click("ask_drop_picture") && !s.b.has("ask_drop_picture"));
        TEST_ASSERT(s.ask("No picture please") && !s.ai->asked.back().turns.back().picture.has_value());
        TEST_ASSERT(!s.ai->asked.back().turns.back().mouse.has_value());
        ops = s.answer("Okay.");
        TEST_ASSERT(s.click("ask_plus"));
        TEST_ASSERT(drawsText(s.b.settle(), "Office's screen") && s.click("askm_screen") && s.b.has("ask_drop_picture"));
        TEST_ASSERT(s.ask("Back again?") && s.ai->asked.back().turns.back().picture.has_value());
        s.answer("Yes.");
    }

    // 5. No picture yet or black picture: goes without it and bubble does not claim one
    for (const bool black : { false, true }) {
        AskBench s(5827, black ? "session_view" : "session_waiting");
        s.b.app->showViewerStateForTest(ViewerConnectionState::Connected);
        if (black) {
            s.b.net->injectViewerFrameForTest(flat(1920, 1080, 0, 0, 0), 1920, 1080);
            s.b.app->onFrameReady();
        }
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Anything?"));
        TEST_ASSERT(!s.ai->asked.back().turns.back().picture.has_value());
        s.answer("Nothing.");
        TEST_ASSERT(s.click("ask_drop_picture"));   // remove box chip so only the bubble would draw "Office's screen"
        TEST_ASSERT(!drawsText(s.b.settle(), "Office's screen"));
    }

    // 6. Stop while the picture is being made (async): nothing sent, words come back into the box
    {
        UiSession s(5828);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(3840, 2160, 80, 110, 140), 3840, 2160);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();
        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("Wait a moment");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.settle();
        TEST_ASSERT(ai->asked.empty() && s.b.app->askMakingForTest() && s.b.has("ask_stop"));
        TEST_ASSERT(s.b.click("ask_stop"));
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askMakingForTest(); }, 3000));
        TEST_ASSERT(ai->asked.empty() && drawsText(s.b.settle(), "Wait a moment"));
    }
}

// Box 2: large view, hiding parts (whole and chosen part), frozen across Q2/Q3, New picture confirmation, Undo, Done, Esc, Tab, per-tab isolation
void testDeskpalLargeView() {
    auto decodeBgra = [](const std::vector<uint8_t>& png, int& w, int& h) {
        std::string why;
        std::vector<uint8_t> px;
        const ai::AiPicture pic = ai::readPicture(png, 4096, why, &px);
        w = pic.w;
        h = pic.h;
        return px;
    };
    auto pixelAt = [](const std::vector<uint8_t>& bgra, int w, int x, int y) {
        const size_t i = (static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)) * 4;
        return std::array<uint8_t, 3>{ bgra[i], bgra[i + 1], bgra[i + 2] };
    };
    const std::array<uint8_t, 3> kGrey{ ai::kHiddenBgr[0], ai::kHiddenBgr[1], ai::kHiddenBgr[2] };

    // 1. Whole screen: open large view, hide a part, Undo, hide again, Done, then Q1/Q2/Q3 send exact frozen hidden picture
    {
        AskBench s(5829);
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.b.has("ask_open_picture"));
        TEST_ASSERT(s.click("ask_open_picture"));
        TEST_ASSERT(s.b.has("ask_pic_hide") && s.b.has("ask_pic_new") && s.b.has("ask_pic_done") && !s.b.has("ask_pic_undo"));
        const auto picRect = s.b.app->regionRect("ask_pic_canvas");
        TEST_ASSERT(picRect.has_value());
        if (!picRect) return;
        // Box 0(b): large view picture border must be square (r0.00) so image corners never protrude past a round border
        {
            const std::string ops = s.b.settle();
            char want[128];
            std::snprintf(want, sizeof(want), "strokeRoundRect %.2f %.2f %.2f %.2f r0.00 ", picRect->left, picRect->top, picRect->right, picRect->bottom);
            TEST_ASSERT(ops.find(want) != std::string::npos);
        }

        // Drag a box over the center quarter (0.25..0.75 on both axes)
        auto dragBox = [&](float u0, float v0, float u1, float v1) {
            const float x0 = picRect->left + u0 * picRect->width(), y0 = picRect->top + v0 * picRect->height();
            const float x1 = picRect->left + u1 * picRect->width(), y1 = picRect->top + v1 * picRect->height();
            s.b.app->onMouseButton(MouseButtonId::Left, true, x0, y0);
            s.b.moveTo(x1, y1);
            s.b.app->onMouseButton(MouseButtonId::Left, false, x1, y1);
            return s.b.settle();
        };
        std::string ops = dragBox(0.25f, 0.25f, 0.75f, 0.75f);
        TEST_ASSERT(drawsText(ops, "Hidden") && s.b.has("ask_pic_undo"));

        // Tab reaches every button in large view
        std::set<std::string> tabbed;
        for (int i = 0; i < 20; ++i) {
            tourKey(s.b, VK_TAB);
            s.b.settle();
            if (!s.b.app->askFocusForTest().empty()) tabbed.insert(s.b.app->askFocusForTest());
        }
        for (const char* id : { "ask_pic_hide", "ask_pic_undo", "ask_pic_new", "ask_pic_done" }) TEST_ASSERT(tabbed.count(id) == 1);

        // Undo removes the box and hides Undo button
        TEST_ASSERT(s.click("ask_pic_undo") && !s.b.has("ask_pic_undo"));
        dragBox(0.25f, 0.25f, 0.75f, 0.75f);
        TEST_ASSERT(s.b.has("ask_pic_undo") && s.click("ask_pic_done") && !s.b.has("ask_pic_done"));

        const uint32_t packsFrozen = s.b.app->askPacksForTest();
        for (int q = 1; q <= 3; ++q) {
            if (q > 1) {   // change the remote screen completely between questions: frozen hidden picture must stay!
                s.b.net->injectViewerFrameForTest(flat(800, 600, static_cast<uint8_t>(20 * q), 240, 220), 800, 600);
                s.b.app->onFrameReady();
                s.b.settle();
            }
            TEST_ASSERT(s.ask("Question " + std::to_string(q)));
            TEST_ASSERT(s.b.app->askPacksForTest() == packsFrozen);
            const auto& sentPic = s.ai->asked.back().turns.back().picture;
            TEST_ASSERT(sentPic.has_value());
            if (sentPic) {
                int w = 0, h = 0;
                const auto px = decodeBgra(sentPic->png, w, h);
                TEST_ASSERT(w == 800 && h == 600 && !px.empty());
                if (!px.empty()) {
                    TEST_ASSERT(pixelAt(px, w, 400, 300) == kGrey);                              // inside hidden box
                    TEST_ASSERT((pixelAt(px, w, 50, 50) == std::array<uint8_t, 3>{ 200, 100, 40 }));   // original screen, not the changed one!
                }
            }
            s.answer("Answer " + std::to_string(q));
        }

        // New picture asks first ("This shows the hidden parts again."), Cancel keeps it, Confirm replaces with new frame
        TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_new"));
        TEST_ASSERT(drawsText(s.b.settle(), "This shows the hidden parts again.") && s.b.has("ask_pic_new_cancel") && s.b.has("ask_pic_new_confirm"));
        TEST_ASSERT(s.click("ask_pic_new_cancel") && s.b.has("ask_pic_undo"));
        TEST_ASSERT(s.click("ask_pic_new") && s.click("ask_pic_new_confirm") && !s.b.has("ask_pic_undo"));
        tourKey(s.b, VK_ESCAPE);
        s.b.settle();
        TEST_ASSERT(!s.b.has("ask_pic_done"));
        TEST_ASSERT(s.ask("After new picture"));
        if (s.ai->asked.back().turns.back().picture) {
            int w = 0, h = 0;
            const auto px = decodeBgra(s.ai->asked.back().turns.back().picture->png, w, h);
            TEST_ASSERT(!px.empty() && pixelAt(px, w, 400, 300) != kGrey);
        }
    }

    // 2. Chosen part + hidden box: hidden box is in 0..1 of the WHOLE source picture, painted at exact right place in the cropped part across Q1 & Q2
    {
        AskBench s(5830);
        // 800x600 frame: top-left quadrant red, bottom-right quadrant blue
        std::vector<uint8_t> frame = flat(800, 600, 20, 20, 220);
        for (int y = 300; y < 600; ++y)
            for (int x = 400; x < 800; ++x) {
                uint8_t* p = &frame[(static_cast<size_t>(y) * 800 + static_cast<size_t>(x)) * 4];
                p[0] = 220; p[1] = 80; p[2] = 20;
            }
        s.b.net->injectViewerFrameForTest(frame, 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && addToAsk(s.b, "part"));
        // Choose bottom-right quadrant of the rendered remote canvas (contentWidth=896, stage 44..800, 800x600 fits 896x672 centered at y=44+42=86..758)
        s.b.app->onMouseButton(MouseButtonId::Left, true, 448.0f, 422.0f);
        s.b.moveTo(896.0f, 758.0f);
        s.b.app->onMouseButton(MouseButtonId::Left, false, 896.0f, 758.0f);
        s.b.settle();
        TEST_ASSERT(s.click("ask_open_picture"));
        const auto picRect = s.b.app->regionRect("ask_pic_canvas");
        TEST_ASSERT(picRect.has_value());
        if (!picRect) return;
        // Box 0(b): large view picture border must be square (r0.00) so image corners never protrude past a round border
        {
            const std::string ops = s.b.settle();
            char want[128];
            std::snprintf(want, sizeof(want), "strokeRoundRect %.2f %.2f %.2f %.2f r0.00 ", picRect->left, picRect->top, picRect->right, picRect->bottom);
            TEST_ASSERT(ops.find(want) != std::string::npos);
        }
        // Hide the top-left quarter of the chosen part (which is 0.5..0.75, 0.5..0.75 of the whole picture)
        s.b.app->onMouseButton(MouseButtonId::Left, true, picRect->left + 0.05f * picRect->width(), picRect->top + 0.05f * picRect->height());
        s.b.moveTo(picRect->left + 0.45f * picRect->width(), picRect->top + 0.45f * picRect->height());
        s.b.app->onMouseButton(MouseButtonId::Left, false, picRect->left + 0.45f * picRect->width(), picRect->top + 0.45f * picRect->height());
        s.b.settle();
        TEST_ASSERT(s.click("ask_pic_done"));

        for (int q = 1; q <= 2; ++q) {
            TEST_ASSERT(s.ask("Part Q" + std::to_string(q)));
            const auto& sentPic = s.ai->asked.back().turns.back().picture;
            TEST_ASSERT(sentPic.has_value());
            if (sentPic) {
                int w = 0, h = 0;
                const auto px = decodeBgra(sentPic->png, w, h);
                TEST_ASSERT(w > 350 && w <= 410 && h > 250 && h <= 310 && !px.empty());
                if (!px.empty()) {
                    TEST_ASSERT(pixelAt(px, w, w / 4, h / 4) == kGrey);                              // hidden top-left of cropped part
                    TEST_ASSERT((pixelAt(px, w, w * 3 / 4, h * 3 / 4) == std::array<uint8_t, 3>{ 220, 80, 20 }));   // unhidden bottom-right of cropped part
                }
            }
            s.answer("Part A" + std::to_string(q));
        }
    }

    // 3. New tab: its own talk has its own hidden boxes (hiding in Tab 1 never affects Tab 2)
    {
        AskBench s(5831, "session_tabs_3");
        s.b.net->injectViewerFrameForTest(flat(800, 600, 180, 90, 50), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_open_picture"));
        const auto picRect = s.b.app->regionRect("ask_pic_canvas");
        TEST_ASSERT(picRect.has_value());
        if (!picRect) return;
        // Box 0(b): large view picture border must be square (r0.00) so image corners never protrude past a round border
        {
            const std::string ops = s.b.settle();
            char want[128];
            std::snprintf(want, sizeof(want), "strokeRoundRect %.2f %.2f %.2f %.2f r0.00 ", picRect->left, picRect->top, picRect->right, picRect->bottom);
            TEST_ASSERT(ops.find(want) != std::string::npos);
        }
        s.b.app->onMouseButton(MouseButtonId::Left, true, picRect->left + 0.1f * picRect->width(), picRect->top + 0.1f * picRect->height());
        s.b.moveTo(picRect->left + 0.9f * picRect->width(), picRect->top + 0.9f * picRect->height());
        s.b.app->onMouseButton(MouseButtonId::Left, false, picRect->left + 0.9f * picRect->width(), picRect->top + 0.9f * picRect->height());
        s.b.settle();
        TEST_ASSERT(s.b.has("ask_pic_undo") && s.click("ask_pic_done"));
        // Switch to tab 1 ("Office"): its talk has no hidden boxes
        TEST_ASSERT(s.click("tab_chip_1"));
        s.b.app->showViewerStateForTest(ViewerConnectionState::Connected);
        s.b.net->injectViewerFrameForTest(flat(800, 600, 40, 180, 90), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.ask("Tab 1 clean?"));
        if (s.ai->asked.back().turns.back().picture) {
            int w = 0, h = 0;
            const auto px = decodeBgra(s.ai->asked.back().turns.back().picture->png, w, h);
            TEST_ASSERT(!px.empty() && pixelAt(px, w, 400, 300) != kGrey);
        }
    }
}

// Box 3: pictures from this PC at home and in a session (+ file dialog, paste with text winning, drop on panel vs elsewhere, max 4, Reading tag, visitor, bad files)
void testDeskpalBoxOwnPictures() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cppdesk_test_own_pics";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir, ec);
    const auto samplePng = ai::makePicture(flat(120, 80, 40, 140, 220).data(), 120, 80, { 0, 0, 1, 1 }, 120).png;
    auto writeFile = [&](const std::string& name, const std::vector<uint8_t>& bytes) {
        const fs::path p = dir / name;
        std::ofstream out(p, std::ios::binary | std::ios::trunc);
        if (!bytes.empty()) out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return p.string();
    };
    const std::string good1 = writeFile("p1.png", samplePng), good2 = writeFile("p2.png", samplePng),
                      good3 = writeFile("p3.png", samplePng), good4 = writeFile("p4.png", samplePng),
                      good5 = writeFile("p5.png", samplePng);
    const std::string emptyFile = writeFile("empty.png", {});
    const std::string renamedTxt = writeFile("fake.png", { 'h', 'e', 'l', 'l', 'o', ' ', 'w', 'o', 'r', 'l', 'd' });
    const fs::path subDir = dir / "subdir";
    fs::create_directories(subDir, ec);

    // 1. At home: "+" -> "A picture from this PC", drop 5 at once -> max 4 + "At most 4 pictures.", cross removes, sends in AiTurn::own
    {
        AskBench h(5832, "home_desks");
        TEST_ASSERT(h.click("side_deskpal") && h.b.has("ask_plus"));
        h.b.shell.pickPath = good1;
        TEST_ASSERT(h.click("ask_plus") && drawsText(h.b.settle(), "Files or pictures") && h.click("askm_own"));
        TEST_ASSERT(h.b.has("ask_drop_own_0"));
        TEST_ASSERT(h.click("ask_drop_own_0") && !h.b.has("ask_drop_own_0"));

        // Drop 5 pictures at once on the panel (x >= contentWidth)
        h.b.app->onFilesDropped({ good1, good2, good3, good4, good5 }, h.b.app->contentWidth() + 40.0f, 300.0f);
        const std::string ops = h.b.settle();
        TEST_ASSERT(h.b.has("ask_drop_own_0") && h.b.has("ask_drop_own_3") && !h.b.has("ask_drop_own_4"));
        TEST_ASSERT(drawsText(ops, "At most 4 pictures."));
        TEST_ASSERT(h.ask("Four pics") && h.ai->asked.size() == 1 && h.ai->asked[0].turns[0].own.size() == 4);
        h.answer("Got four.");

        // Bad drops: folder and 0-byte file are refused in words; what reads as text is text, whatever its name says
        for (const auto& [bad, words] : { std::pair{ subDir.string(), "subdir cannot be added." }, std::pair{ emptyFile, "empty.png is empty." } }) {
            h.b.app->onFilesDropped({ bad }, h.b.app->contentWidth() + 40.0f, 300.0f);
            const std::string badOps = h.b.settle();
            TEST_ASSERT(!h.b.has("ask_drop_own_0") && badOps.find(words) != std::string::npos);
        }
        h.b.app->onFilesDropped({ renamedTxt }, h.b.app->contentWidth() + 40.0f, 300.0f);
        TEST_ASSERT(drawsText(h.b.settle(), "fake.png") && h.click("ask_drop_own_0") && !h.b.has("ask_drop_own_0"));
    }

    // 2. Paste: text on clipboard wins over a picture; empty text pastes the picture
    {
        const QolClipboard clip;
        AskBench h(5833, "home_desks");
        TEST_ASSERT(h.click("side_deskpal") && h.click("field_ask_question"));
        h.b.shell.clipPic = samplePng;
        if (clip.ready) {
            TEST_ASSERT(ClipboardManager::setClipboardUtf8("hello text"));
            h.type("\x16");
            TEST_ASSERT(drawsText(h.b.settle(), "hello text") && !h.b.has("ask_drop_own_0"));
            TEST_ASSERT(ClipboardManager::clearClipboard());
            h.type("\x16");
            TEST_ASSERT(h.b.has("ask_drop_own_0"));
        }
    }

    // 3. In a session: drop on the panel NEVER sends file to other computer; drop elsewhere still does
    {
        UiSession s(5834);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 480, 90, 60, 30), 640, 480);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();
        s.b.app->onFilesDropped({ good1 }, s.b.app->contentWidth() + 40.0f, 300.0f);
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); s.b.settle(); return s.b.has("ask_drop_own_0"); }, 3000));
        TEST_ASSERT(!s.host.waitFor(PacketType::FILE_OFFER, 250, [](const std::vector<uint8_t>&) { return true; }));
        // Drop on remote canvas (left of panel) still sends FILE_OFFER to host
        s.b.app->onFilesDropped({ good2 }, 300.0f, 300.0f);
        TEST_ASSERT(s.host.waitFor(PacketType::FILE_OFFER, 3000, [](const std::vector<uint8_t>&) { return true; }));
    }

    // 4. Async off-UI-thread reading shows "Reading" tag, and visitor connecting while reading shows nothing & sends nothing
    {
        const QolClipboard clip;
        if (clip.ready) {
            UiBench b(5835);   // non-snapshot (snapshotFrozen_ == false)
            AppSettings set = b.id.settings();
            set.welcomeSeen = true;
            b.id.updateSettings(set);
            FakeAiService* ai = giveAi(b);
            ai->setups[0].saved = true;
            AskBench::sayAll(b);
            b.settle();
            TEST_ASSERT(b.click("side_deskpal"));
            b.settle();
            TEST_ASSERT(b.click("field_ask_question"));
            std::promise<void> go;
            std::shared_future<void> wait = go.get_future().share();
            b.shell.clipPicFn = [wait, samplePng]() {
                wait.wait();
                return samplePng;
            };
            TEST_ASSERT(ClipboardManager::clearClipboard());
            b.app->onText("\x16");
            std::string ops = b.settle();
            TEST_ASSERT(drawsText(ops, "Reading"));
            // Visitor connects while reading: nothing shown, nothing sent
            b.app->showGuestForTest("Someone", PERM_CLIPBOARD, true);
            b.app->onTick();
            ops = b.settle();
            TEST_ASSERT(drawsText(ops, kAskGuest) && !drawsPart(ops, "Reading") && !b.app->askImageForTest());
            go.set_value();
            TEST_ASSERT(fixHWait([&] { b.app->onTick(); return !b.app->askOwnReadingForTest(); }, 3000));
            TEST_ASSERT(drawsText(b.settle(), kAskGuest) && !b.app->askImageForTest() && ai->asked.empty());
            b.app->showGuestForTest("");
            b.app->onTick();
            ops = b.settle();
            TEST_ASSERT(!drawsPart(ops, "Reading") && b.has("ask_drop_own_0"));
        }
    }

    fs::remove_all(dir, ec);
}

// Box 6 & Box 7: queue (max 5, cards, Edit/Remove/Send now, Ctrl+Enter, double-click/same-tick guard, Stop/error/other-tab/closed-panel, visitor, session over, key stripping, unified Send/Stop)
void testDeskpalQueue() {
    // 1. Unified Send/Stop button + queueing up to 5 + 6th shows "The queue is full." + key stripped in queued question + Edit & Remove
    {
        AskBench s(5836);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Running?"));
        // Box is empty while running -> Stop button shown
        TEST_ASSERT(s.b.has("ask_stop") && !s.b.has("ask_send"));
        // Typing into box while running switches button to Send (Box 7)
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("First queued");
        TEST_ASSERT(s.b.has("ask_send") && !s.b.has("ask_stop"));
        // Enter queues it -> box becomes empty -> Stop returns
        s.type("\r");
        std::string ops = s.b.settle();
        TEST_ASSERT(s.ai->asked.size() == 1 && s.b.has("ask_stop") && !s.b.has("ask_send"));
        TEST_ASSERT(drawsText(ops, "Next in queue") && s.b.has("queue_edit_0") && s.b.has("queue_remove_0") && s.b.has("queue_now_0"));

        // Queue 2nd..5th (including a pasted API key in the 2nd)
        s.type(std::string("Second with ") + kAskKey);
        TEST_ASSERT(s.click("ask_send"));
        s.type("Third\r");
        s.type("Fourth\r");
        s.type("Fifth\r");
        ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "Next in queue") && drawsText(ops, "2nd in queue") && drawsText(ops, "3rd in queue") && drawsText(ops, "4th in queue") && drawsText(ops, "5th in queue"));
        TEST_ASSERT(!drawsPart(ops, "sk-ant") && drawsText(ops, "A key was taken out of the text."));

        // 6th: "The queue is full.", words stay in box
        s.type("Sixth overflow\r");
        ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "The queue is full.") && drawsText(ops, "Sixth overflow") && !s.b.has("queue_now_5"));

        // Edit when box is NOT empty puts queued words BEFORE existing box text
        TEST_ASSERT(s.click("queue_edit_4"));
        ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "Fifth\nSixth overflow") && !s.b.has("queue_edit_4"));
        // Clear box, then Edit when box IS empty puts queued words cleanly into box
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("\x01\b");
        TEST_ASSERT(s.click("queue_edit_3"));
        TEST_ASSERT(drawsText(s.b.settle(), "Fourth") && !s.b.has("queue_edit_3"));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("\x01\b");

        // Remove drops 3rd ("Third")
        TEST_ASSERT(s.click("queue_remove_2") && !s.b.has("queue_remove_2"));

        // Answer ends well -> "Next in queue" ("First queued") goes automatically!
        s.answer("Done running.");
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "First queued");
        // Next answer ends well -> "Second with [key removed]" goes automatically, key stripped!
        s.answer("Done first.");
        TEST_ASSERT(s.ai->asked.size() == 3 && s.ai->asked.back().turns.back().question == "Second with [key removed]");
        s.answer("Done second.");
        TEST_ASSERT(!s.b.has("queue_now_0"));
    }

    // 2. Own pictures and choice of screen stay with their queued question; screen taken when it goes
    {
        AskBench s(5837);
        const auto png = ai::makePicture(flat(80, 60, 10, 200, 10).data(), 80, 60, { 0, 0, 1, 1 }, 80).png;
        const QolClipboard clip;
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Base?"));
        // Queue Q1 with screen OFF and (if clipboard ready) an own picture
        TEST_ASSERT(s.click("ask_drop_picture"));
        if (clip.ready) {
            s.b.shell.clipPic = png;
            TEST_ASSERT(ClipboardManager::clearClipboard());
            TEST_ASSERT(s.click("field_ask_question"));
            s.type("\x16");
            TEST_ASSERT(s.b.has("ask_drop_own_0"));
        }
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("No screen Q1\r");
        // Re-enable screen for Q2
        TEST_ASSERT(addToAsk(s.b, "screen"));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("With screen Q2\r");
        s.answer("Base answer.");
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "No screen Q1");
        TEST_ASSERT(!s.ai->asked.back().turns.back().picture.has_value());
        if (clip.ready) TEST_ASSERT(s.ai->asked.back().turns.back().own.size() == 1);
        // Change remote screen before Q2 goes -> Q2 takes the NEW screen when it goes
        s.b.net->injectViewerFrameForTest(flat(640, 480, 30, 60, 210), 640, 480);
        s.b.app->onFrameReady();
        s.b.settle();
        s.answer("Q1 answer.");
        TEST_ASSERT(s.ai->asked.size() == 3 && s.ai->asked.back().turns.back().question == "With screen Q2");
        TEST_ASSERT(s.ai->asked.back().turns.back().picture && s.ai->asked.back().turns.back().picture->w == 640);
        s.answer("Q2 answer.");
    }

    // 3. After Stop or error, queued questions stay and wait
    {
        AskBench s(5838);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("First?"));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Wait after stop\r");
        s.b.shell.clock += 1000;
        TEST_ASSERT(s.click("ask_stop"));
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 1 && s.b.has("queue_now_0"));   // stayed in queue!
        // Send now sends it!
        TEST_ASSERT(s.click("queue_now_0") && s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Wait after stop");
        // Queue another, fail with error -> stays in queue!
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Wait after error\r");
        s.ai->say("", true, AiFail::NoNetwork);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.b.has("queue_now_0"));
    }

    // 4. Send now (pressed twice, same-tick answer end) + Ctrl+Enter keeps queue order and marks running answer unfinished
    {
        AskBench s(5839);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Running?"));
        s.ai->say("Partial answer");
        s.tick();
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Queued A\r");
        s.type("Queued B\r");
        // Press Send now TWICE on Queued A before tick: goes ONCE, Queued B keeps its place!
        TEST_ASSERT(s.b.click("queue_now_0"));
        s.b.click("queue_now_0");   // second click must be ignored
        const std::string ops = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Queued A");
        TEST_ASSERT(drawsPart(ops, "Partial answer") && drawsPart(ops, "Unfinished.") && s.b.has("queue_now_0") && !s.b.has("queue_now_1"));

        // Send now at the exact same tick the answer finishes: goes ONCE!
        s.ai->say("Finished A.", true);
        TEST_ASSERT(s.b.click("queue_now_0"));
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 3 && s.ai->asked.back().turns.back().question == "Queued B" && !s.b.has("queue_now_0"));

        // Ctrl+Enter in box ends running answer (marked unfinished) and sends box immediately; queued items keep order!
        s.ai->say("Half B");
        s.tick();
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Stay C\r");
        s.type("Urgent D");
        s.b.shell.held = { VK_CONTROL };
        tourKey(s.b, VK_RETURN);
        s.b.shell.held.clear();
        const std::string ctrlOps = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 4 && s.ai->asked.back().turns.back().question == "Urgent D");
        TEST_ASSERT(drawsPart(ctrlOps, "Half B") && drawsPart(ctrlOps, "Unfinished.") && s.b.has("queue_now_0"));
        s.answer("Done D.");
        TEST_ASSERT(s.ai->asked.size() == 5 && s.ai->asked.back().turns.back().question == "Stay C");
    }

    // 5. Panel closed with a full queue: running answer finishes, queue stays and waits (no background captures while closed)
    {
        AskBench s(5840);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Open?"));
        TEST_ASSERT(s.click("field_ask_question"));
        for (int i = 1; i <= 5; ++i) s.type("Q" + std::to_string(i) + "\r");
        TEST_ASSERT(s.click("ask_close") && !s.b.app->panelOpen());
        s.answer("Finished while closed.");
        TEST_ASSERT(s.ai->asked.size() == 1);   // queue did NOT auto-send while panel closed
        TEST_ASSERT(s.click("sess_deskpal") && s.b.has("queue_now_4"));   // all 5 still waiting
    }

    // 6. Visitor connects while questions are queued, and session over: nothing sent, nothing shown, words back in box when usable
    {
        AskBench s(5841);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Running?"));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Secret queued\r");
        s.b.app->showGuestForTest("Someone", PERM_CLIPBOARD, true);
        std::string ops = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 1 && drawsText(ops, kAskGuest) && !drawsPart(ops, "Secret queued") && !s.b.has("queue_now_0"));
        s.b.app->showGuestForTest("");
        ops = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 1 && drawsPart(ops, "Secret queued") && !s.b.has("queue_now_0"));

        // Session over with queued question: nothing sent, words back in box when usable again
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("\x01\b");
        TEST_ASSERT(s.ask("Before drop?"));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("After reconnect\r");
        s.b.app->showViewerStateForTest(ViewerConnectionState::Error);
        ops = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && drawsText(ops, "The session has ended.") && !s.b.has("queue_now_0"));
        s.b.app->showViewerStateForTest(ViewerConnectionState::Connected);
        ops = s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && drawsPart(ops, "After reconnect") && !s.b.has("queue_now_0"));
    }
}

// Box 8: next questions (up to 2 buttons under newest answer, click fills box without sending, gone with next question)
void testDeskpalBoxNextQuestions() {
    AskBench s(5842);
    TEST_ASSERT(s.click("sess_deskpal") && s.ask("Why did it stop?"));
    s.ai->say("The spooler stopped.", true);
    s.ai->updates.back().next = { "How do I stop it happening again?", "It still does not print", "Third ignored" };
    std::string ops = s.tick();
    TEST_ASSERT(s.b.has("ask_next_0") && s.b.has("ask_next_1") && !s.b.has("ask_next_2"));
    TEST_ASSERT(drawsText(ops, "How do I stop it happening again?") && drawsText(ops, "It still does not print") && !drawsPart(ops, "Third ignored"));
    // Click fills box, sends nothing
    TEST_ASSERT(s.click("ask_next_1") && s.ai->asked.size() == 1 && drawsText(s.b.settle(), "It still does not print"));
    // Gone with the next question
    TEST_ASSERT(s.click("ask_send") && s.ai->asked.size() == 2 && !s.b.has("ask_next_0") && !s.b.has("ask_next_1"));
    s.answer("Try restarting.");
    TEST_ASSERT(!s.b.has("ask_next_0"));
}

// Box 9: model and effort in one menu ("Sonnet, Low"), only AiModel::efforts, model without levels shows name only, persisted in AiChoice::effort
void testDeskpalBoxModelEffort() {
    using Effort = cppdesk::ai::Effort;
    AskBench s(5843);
    s.ai->list = {
        { "sonnet", "Sonnet", { Effort::Low, Effort::Medium, Effort::High, Effort::XHigh, Effort::Max } },
        { "legacy", "Legacy", {} },
        { "short", "Short", { Effort::Low, Effort::High } },
    };
    TEST_ASSERT(s.click("sess_deskpal"));
    // First start: Low -> "Sonnet, Low"
    TEST_ASSERT(drawsText(s.b.settle(), "Sonnet, Low"));
    TEST_ASSERT(s.click("ask_model"));
    std::string ops = s.b.settle();
    TEST_ASSERT(s.b.has("askm_model_sonnet") && s.b.has("askm_model_legacy"));
    for (const char* w : { "Low", "Medium", "High", "Extra high", "Max" }) TEST_ASSERT(drawsText(ops, w));
    TEST_ASSERT(s.click("askm_effort_xhigh") && s.ai->chosen.effort == Effort::XHigh);
    TEST_ASSERT(drawsText(s.b.settle(), "Sonnet, Extra high"));

    // Switch to model with only Low and High -> shows "Short, High" (clamped down from XHigh) and menu only lists Low and High
    TEST_ASSERT(s.click("ask_model") && s.click("askm_model_short"));
    TEST_ASSERT(drawsText(s.b.settle(), "Short, High"));
    TEST_ASSERT(s.click("ask_model"));
    TEST_ASSERT(s.b.has("askm_effort_low") && s.b.has("askm_effort_high") && !s.b.has("askm_effort_medium") && !s.b.has("askm_effort_max"));

    // Switch to model without levels -> shows name only, no effort items in menu
    TEST_ASSERT(s.click("askm_model_legacy"));
    ops = s.b.settle();
    TEST_ASSERT(drawsText(ops, "Legacy") && !drawsPart(ops, "Legacy,"));
    TEST_ASSERT(s.click("ask_model") && !s.b.has("askm_effort_low"));
}

// Box 10: One AI at a time (panel + Settings, Cancel keeps everything, Go on proceeds, Disconnect uses ai_->disconnect())
void testDeskpalBoxOneAi() {
    // 1. Panel Change AI with Claude API key connected -> exact wording, Cancel vs Go on, and Disconnect uses ai_->disconnect()
    {
        AskBench s(5844);
        s.ai->setups[0] = {};   // only Claude API key is connected
        s.ai->setups[1].saved = true;
        s.ai->chosen.maker = Maker::Claude;
        s.ai->chosen.way = Way::Key;
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_menu") && s.click("askm_change"));
        const std::string ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "CppDesk uses one AI at a time. When ChatGPT works, your Claude API key is removed from this PC."));
        TEST_ASSERT(s.b.has("ai_switch_cancel") && s.b.has("ai_switch_go"));
        // Cancel: stays on session, nothing removed
        TEST_ASSERT(s.click("ai_switch_cancel") && !s.b.has("ai_switch_go") && s.b.app->activeTabForTest() == ActiveTab::RemoteSession && s.ai->setups[1].saved);
        // Go on: opens Settings for OpenAI
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_change") && s.click("ai_switch_go"));
        TEST_ASSERT(s.b.app->activeTabForTest() == ActiveTab::Settings && s.ai->setups[1].saved);

        // Keyboard: Cancel has focus at first (visible ring), typing/other keys do not leak under modal,
        // Enter activates focused button, Tab and Shift+Tab switch between Cancel and Go on, Esc closes
        s.b.app->switchTabForTest(ActiveTab::RemoteSession);
        s.tick();
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("keep me");
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_change"));
        auto ringAround = [&](const std::string& id, const std::string& frameOps) {
            const UiRect* r = nullptr;
            for (const ClickRegion& c : s.b.app->regionsForTest()) if (c.id == id) r = &c.rect;
            if (!r) return false;
            char buf[96];
            std::snprintf(buf, sizeof(buf), "strokeRoundRect %.2f %.2f %.2f %.2f", r->left - 3.0f, r->top - 3.0f, r->right + 3.0f, r->bottom + 3.0f);
            return frameOps.find(buf) != std::string::npos;
        };
        std::string kops = s.b.settle();
        TEST_ASSERT(ringAround("ai_switch_cancel", kops) && !ringAround("ai_switch_go", kops));
        // Typing and other keys must NOT leak to what is under the modal
        s.type("leaked");
        tourKey(s.b, VK_BACK);
        tourKey(s.b, VK_F1);
        kops = s.b.settle();
        TEST_ASSERT(s.b.has("ai_switch_go") && !s.b.has("help_ask") && !drawsPart(kops, "leaked"));
        // Enter on Cancel (default focus) cancels and leaves underlying draft untouched
        tourKey(s.b, VK_RETURN);
        kops = s.b.settle();
        TEST_ASSERT(!s.b.has("ai_switch_go") && s.b.app->activeTabForTest() == ActiveTab::RemoteSession && drawsPart(kops, "keep me") && !drawsPart(kops, "leaked"));
        // Tab -> Go on, Shift+Tab -> Cancel, Tab -> Go on, Enter -> proceeds to Settings
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_change"));
        tourKey(s.b, VK_TAB);
        kops = s.b.settle();
        TEST_ASSERT(ringAround("ai_switch_go", kops) && !ringAround("ai_switch_cancel", kops));
        s.b.shell.held.insert(VK_SHIFT);
        tourKey(s.b, VK_TAB);
        s.b.shell.held.erase(VK_SHIFT);
        kops = s.b.settle();
        TEST_ASSERT(ringAround("ai_switch_cancel", kops) && !ringAround("ai_switch_go", kops));
        tourKey(s.b, VK_TAB);
        tourKey(s.b, VK_RETURN);
        s.b.settle();
        TEST_ASSERT(!s.b.has("ai_switch_go") && s.b.app->activeTabForTest() == ActiveTab::Settings);
        // Esc closes modal
        s.b.app->switchTabForTest(ActiveTab::RemoteSession);
        s.tick();
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_change"));
        tourKey(s.b, VK_ESCAPE);
        s.b.settle();
        TEST_ASSERT(!s.b.has("ai_switch_go") && s.b.app->activeTabForTest() == ActiveTab::RemoteSession);

        // Disconnect calls ai_->disconnect() (removes everything connected)
        s.ai->offered = true;
        s.ai->chatGpt.state = cppdesk::ai::SignIn::Done;
        s.b.app->switchTabForTest(ActiveTab::RemoteSession);
        s.b.settle();
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_disconnect") && s.click("askm_yes"));
        TEST_ASSERT(!s.ai->setups[0].saved && !s.ai->setups[1].saved && s.ai->chatGpt.state == cppdesk::ai::SignIn::None);
    }

    // 2. Settings > Deskpal: looking at another maker asks nothing; connecting asks before key/sign-in/Claude Code; same maker+way asks nothing
    {
        AskBench s(5845, "home_desks");
        s.b.h = 1200.0f;
        s.ai->setups[0].saved = true;
        s.ai->setups[1] = {};
        s.ai->offered = true;
        s.ai->codeOffered = true;
        s.b.app->openAiSettings();
        s.b.settle();
        // Clicking Claude maker tab only to look asks nothing
        TEST_ASSERT(s.click("sett_ai_claude") && !s.b.has("ai_switch_go"));
        // Clicking key box before typing/pasting asks first!
        TEST_ASSERT(s.click("field_ai_key") && s.b.has("ai_switch_go") && s.b.has("ai_switch_cancel"));
        TEST_ASSERT(drawsText(s.b.settle(), "CppDesk uses one AI at a time. When Claude works, your OpenAI API key is removed from this PC."));
        TEST_ASSERT(s.click("ai_switch_cancel") && !s.b.app->isTextInputFocused());
        TEST_ASSERT(s.click("field_ai_key") && s.click("ai_switch_go") && s.b.app->isTextInputFocused());

        // Clicking Continue with ChatGPT asks first; Cancel starts nothing, Go on starts sign-in
        TEST_ASSERT(s.click("sett_gpt_start") && s.b.has("ai_switch_go") && s.ai->did.empty());
        TEST_ASSERT(drawsText(s.b.settle(), "CppDesk uses one AI at a time. When ChatGPT works, your OpenAI API key is removed from this PC."));
        TEST_ASSERT(s.click("ai_switch_cancel") && s.ai->did.empty());
        TEST_ASSERT(s.click("sett_gpt_start") && s.click("ai_switch_go") && s.ai->did == std::vector<std::string>{ "start" });
        s.ai->cancelSignIn();
        s.b.settle();

        // Clicking Claude Code Check asks first; Cancel checks nothing, Go on checks
        TEST_ASSERT(s.click("sett_code_check") && s.b.has("ai_switch_go") && s.ai->did.back() != "check");
        TEST_ASSERT(drawsText(s.b.settle(), "CppDesk uses one AI at a time. When Claude Code works, your OpenAI API key is removed from this PC."));
        TEST_ASSERT(s.click("ai_switch_cancel") && s.ai->did.back() != "check");
        TEST_ASSERT(s.click("sett_code_check") && s.click("ai_switch_go") && s.ai->did.back() == "check");
        s.ai->stopClaudeCodeCheck();
        s.b.settle();

        // With a key too the question calls the AI ChatGPT; the key itself is OpenAI's
        s.ai->chatGpt = {};
        s.ai->setups[0] = {};
        s.ai->setups[1].saved = true;
        s.ai->chosen = {};
        s.ai->chosen.maker = Maker::Claude;
        s.b.settle();
        TEST_ASSERT(s.click("sett_ai_openai") && s.click("field_ai_key") && drawsText(s.b.settle(), "CppDesk uses one AI at a time. When ChatGPT works, your Claude API key is removed from this PC."));
        TEST_ASSERT(s.click("ai_switch_cancel"));
        s.ai->setups[0].saved = true;
        s.ai->setups[1] = {};
        s.ai->chosen.maker = Maker::OpenAI;
        s.b.settle();

        // Same maker and way (OpenAI key box while only OpenAI key is connected) asks nothing
        TEST_ASSERT(s.click("sett_ai_openai") && s.click("field_ai_key") && !s.b.has("ai_switch_go") && s.b.app->isTextInputFocused());
    }
}

// A crossed-off screen stays away for the questions that wait too, also when "+" adds it again for what is typed next
void testDeskpalCrossedOffQueue() {
    // Goes by itself; Send now after the cross; the cross while Send now stops the answer; with a hidden part
    for (int way = 0; way < 4; ++way) {
        AskBench s(5887);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Running?"));
        if (way == 3) {
            TEST_ASSERT(s.click("ask_open_picture"));
            const UiRect pic = s.b.app->regionRect("ask_pic_canvas").value_or(UiRect{});
            s.b.app->onMouseButton(MouseButtonId::Left, true, pic.left + 10.0f, pic.top + 10.0f);
            s.b.moveTo(pic.centerX(), pic.centerY());
            s.b.app->onMouseButton(MouseButtonId::Left, false, pic.centerX(), pic.centerY());
            s.b.settle();
            TEST_ASSERT(s.b.has("ask_pic_undo") && s.click("ask_pic_done"));
        }
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("Waiting one\r");
        s.type("Waiting two\r");
        if (way == 2) TEST_ASSERT(s.click("queue_now_0"));
        const uint32_t packs = s.b.app->askPacksForTest();
        TEST_ASSERT(s.click("ask_drop_picture") && s.click("ask_plus") && s.click("askm_screen") && s.b.has("ask_drop_picture"));
        if (way == 1) TEST_ASSERT(s.click("queue_now_0"));
        if (way == 0 || way == 3) s.ai->say("", true);   // for Send now the service's Stop has said so already
        for (size_t n = 2; n <= 3; ++n) {   // the first that waited, then the second
            s.tick();
            TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() >= n && !s.b.app->askMakingForTest(); }, 3000));
            if (s.ai->asked.size() != n || s.b.app->askPacksForTest() != packs)
                std::cout << "  crossed off, way " << way << ": asked " << s.ai->asked.size() << " of " << n << ", packed " << s.b.app->askPacksForTest() - packs << std::endl;
            TEST_ASSERT(s.ai->asked.size() == n && s.b.app->askPacksForTest() == packs);
            for (const auto& turn : s.ai->asked.back().turns) TEST_ASSERT(!turn.picture && !turn.mouse && !turn.mark);
            s.ai->say("Done.", true);
        }
        s.tick();
        TEST_ASSERT(s.ask("Typed now?") && s.ai->asked.back().turns.back().picture.has_value());   // added again: for this one
    }
}

// The one-AI question says where an open chat goes, when there is one
void testDeskpalChangeAiSaysChat() {
    const std::string more = "Your open chat goes to the new AI with your next question. Choose New chat first if you do not want that.";
    for (const int chat : { 0, 1, 2 }) {   // none; in this session; at home while it is changed from the session
        AskBench s(5888);
        s.ai->setups[0] = {};
        s.ai->setups[1].saved = true;
        s.ai->chosen.maker = Maker::Claude;
        s.ai->chosen.way = Way::Key;
        if (chat == 2) {
            s.b.app->switchTabForTest(ActiveTab::Dashboard);
            s.tick();
            TEST_ASSERT(s.click("side_deskpal") && s.ask("At home?"));
            s.answer("Yes.");
            s.b.app->switchTabForTest(ActiveTab::RemoteSession);
            s.tick();
        } else {
            TEST_ASSERT(s.click("sess_deskpal"));
            if (chat == 1) {
                TEST_ASSERT(s.ask("Why?"));
                s.answer("Because.");
            }
        }
        TEST_ASSERT(s.click("ask_menu") && s.click("askm_change"));
        const std::string ops = s.b.settle();
        TEST_ASSERT(s.b.has("ai_switch_go") && drawsPart(ops, "is removed from this PC.") && drawsPart(ops, more) == (chat != 0));
    }
}

// Box 11: Sum up this session in maker menu only when talk has an answer, AiAsk::sumUp, no picture, goes into note editor
void testDeskpalBoxSumUp() {
    const QolClipboard clip;
    AskBench s(5846);
    TEST_ASSERT(s.click("sess_deskpal"));
    // No answer yet -> "Sum up this session" is NOT in the maker menu
    TEST_ASSERT(s.click("ask_menu") && !s.b.has("askm_sum_up"));
    tourKey(s.b, VK_ESCAPE);
    s.b.settle();

    // Ask with screen picture and get an answer -> "Sum up this session" IS in the maker menu
    TEST_ASSERT(s.ask("The printer does not print."));
    s.answer("Start the Print Spooler service.");
    TEST_ASSERT(s.click("ask_menu") && s.b.has("askm_sum_up") && drawsText(s.b.settle(), "Sum up this session"));
    TEST_ASSERT(s.click("askm_sum_up"));
    TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().sumUp);
    // No picture goes along in sumUp!
    for (const auto& turn : s.ai->asked.back().turns) {
        TEST_ASSERT(!turn.picture.has_value() && turn.own.empty());
    }
    // Streams into the existing note editor (Problem, Cause, Suggested), editable and copyable
    const std::string summary = "Problem\nThe printer did not print.\n\nCause\nThe Print Spooler was stopped.\n\nSuggested\nStart the service.";
    s.answer(summary);
    std::string ops = s.b.settle();
    TEST_ASSERT(s.b.has("field_ask_note") && drawsPart(ops, "Problem") && drawsPart(ops, "Cause") && drawsPart(ops, "Suggested"));
    s.type(" Done.");
    if (clip.ready) {
        TEST_ASSERT(s.click("ask_note_copy"));
        const std::string copied = ClipboardManager::getClipboardUtf8();
        TEST_ASSERT(drawsPart(copied, "The Print Spooler was stopped.") && copied.ends_with(" Done."));
    }
    TEST_ASSERT(s.click("ask_note_back") && s.b.has("field_ask_question"));
}

// Box 12: closing while maximized or snapped defers widenWindow(-x) until normal again, once, and NOT when user resized narrower
void testDeskpalBoxDeferredWidth() {
    // 1. Maximized -> close -> user resizes narrower (1100 < 1604): must NOT take width off again
    {
        UiBench b(5847, "home_desks");
        b.w = 1220.0f;
        b.settle();
        b.shell.widens = true;
        b.app->togglePanel();
        TEST_ASSERT(b.shell.widened == std::vector<float>{ 384.0f });
        b.w = 1604.0f;   // window grew by 384
        b.settle();
        // Maximize and close panel
        b.w = 1920.0f;
        b.shell.maximized = true;
        b.shell.widens = false;
        b.settle();
        b.app->togglePanel();
        b.settle();
        const size_t atClose = b.shell.widened.size();
        TEST_ASSERT(!b.app->panelOpen() && b.shell.widened.back() == -384.0f);
        // User resizes normal window narrower than the widened size (1100)
        b.w = 1100.0f;
        b.shell.maximized = false;
        b.shell.widens = true;
        b.settle();
        b.app->onTick();
        b.app->onTick();
        TEST_ASSERT(b.shell.widened.size() == atClose);   // did NOT shrink the narrower window!
    }

    // 2. Snapped (960) -> close -> unsnapped back to 1604: gives width back ONCE
    {
        UiBench b(5848, "home_desks");
        b.w = 1220.0f;
        b.settle();
        b.shell.widens = true;
        b.app->togglePanel();
        b.w = 1604.0f;
        b.settle();
        b.w = 960.0f;   // snapped half-screen
        b.shell.widens = false;
        b.settle();
        b.app->togglePanel();
        b.settle();
        const size_t atClose = b.shell.widened.size();
        TEST_ASSERT(b.shell.widened.back() == -384.0f);
        b.app->onTick();
        TEST_ASSERT(b.shell.widened.size() == atClose);   // still snapped
        // Unsnap back to normal widened width (1604)
        b.w = 1604.0f;
        b.shell.widens = true;
        b.settle();
        b.app->onTick();
        TEST_ASSERT(b.shell.widened.size() == atClose + 1 && b.shell.widened.back() == -384.0f);
        b.w = 1220.0f;
        b.settle();
        b.app->onTick();
        TEST_ASSERT(b.shell.widened.size() == atClose + 1);   // given back once only
    }
}

// Box 13: new snapshot states (light & dark), 900x600 largest text, keyboard alone, reduced motion
void testDeskpalBoxSnapshotsAndFits() {
    const auto names = AppUi::snapshotStateNames();
    const char* const added[] = { "deskpal_queue", "deskpal_own_pictures", "deskpal_large_view", "deskpal_next_questions", "deskpal_menu_model", "deskpal_one_ai",
                                  "deskpal_files", "deskpal_files_sent", "deskpal_files_narrow" };
    for (const char* base : added) {
        for (const std::string name : { std::string(base), std::string(base) + "_dark" }) {
            TEST_ASSERT(std::find(names.begin(), names.end(), name) != names.end());
            UiBench b(5849, name);
            const std::string ops = b.settle();
            TEST_ASSERT(b.app->panelOpen());
            if (std::string(base) == "deskpal_queue") TEST_ASSERT(b.has("queue_now_0") && b.has("queue_now_1") && b.has("ask_stop"));
            else if (std::string(base) == "deskpal_own_pictures") TEST_ASSERT(b.has("ask_drop_own_0") && drawsText(ops, "Reading"));
            else if (std::string(base) == "deskpal_files") TEST_ASSERT(b.has("ask_drop_own_6") && drawsText(ops, "router-manual.pdf"));
            else if (std::string(base) == "deskpal_files_sent") TEST_ASSERT(!b.has("ask_drop_own_0") && drawsText(ops, "Only the beginning"));
            else if (std::string(base) == "deskpal_files_narrow") TEST_ASSERT(b.has("ask_drop_own_0") && b.has("ask_drop_own_6"));
            else if (std::string(base) == "deskpal_large_view") TEST_ASSERT(b.has("ask_pic_hide") && b.has("ask_pic_undo") && b.has("ask_pic_done") && drawsText(ops, "Hidden"));
            else if (std::string(base) == "deskpal_next_questions") TEST_ASSERT(b.has("ask_next_0") && b.has("ask_next_1"));
            else if (std::string(base) == "deskpal_menu_model") TEST_ASSERT(b.has("askm_effort_low") && b.has("askm_effort_max"));
            else if (std::string(base) == "deskpal_one_ai") TEST_ASSERT(b.has("ai_switch_cancel") && b.has("ai_switch_go") && drawsPart(ops, "Choose New chat first"));

            // 900x600 with largest text and reduced motion: renders balanced without clipping controls off-screen
            AppSettings set = b.id.settings();
            set.textSize = 3;
            set.reduceMotion = 1;
            b.id.updateSettings(set);
            WideCanvas wide;
            for (int f = 0; f < 4; ++f) b.app->render(wide, 900.0f, 600.0f, 1.0 / 60.0);
            TEST_ASSERT(wide.frameBalanced());
            float minMenuTop = 0.0f;
            for (const ClickRegion& c : b.app->regionsForTest()) {
                if (c.id == "win_close") minMenuTop = c.rect.bottom;
            }
            for (const ClickRegion& c : b.app->regionsForTest()) {
                if (c.id == "askm_menu_absorb") {
                    TEST_ASSERT(c.rect.left >= 0.0f && c.rect.top >= minMenuTop && c.rect.right <= 900.0f && c.rect.bottom <= 600.0f);
                }
                if (c.id.starts_with("queue_") || c.id.starts_with("ask_pic_") || c.id.starts_with("ask_next_") || c.id.starts_with("ai_switch_") || c.id.starts_with("ask_drop_own_") || c.id == "ask_send") {
                    if (c.rect.right < 0.0f) continue;   // scrolled out of view in talk
                    TEST_ASSERT(c.rect.left >= 0.0f && c.rect.top >= 0.0f && c.rect.right <= 900.0f && c.rect.bottom <= 600.0f);
                }
            }
        }
    }
}

// Correction 3: replacing askMaking_ while still running (Send now or second takeAskPicture) must never block the UI thread
void testDeskpalAsyncNoWait() {
    // 1. Send now while a screen picture is being packed
    {
        UiSession s(5850);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();

        std::atomic<int> calls{ 0 };
        std::atomic<bool> started{ false }, finished{ false };
        std::promise<void> gate;
        std::shared_future<void> sf = gate.get_future().share();
        s.b.app->setAskMakingHookForTest([&]() {
            if (calls.fetch_add(1) == 0) {
                started.store(true);
                sf.wait_for(std::chrono::seconds(10));   // until the gate opens, also on a slow PC
                finished.store(true);
            }
        });

        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("First question");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { return started.load(); }, 2000));

        // Queue a second question and press Send now while the first picture is still being made
        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.shell.held = { VK_RETURN };
        s.b.app->onText("Urgent now\r");
        s.b.shell.held.clear();
        s.b.app->onKey({ VK_RETURN, 0, false, false });
        s.b.settle();
        TEST_ASSERT(s.b.has("queue_now_0"));
        TEST_ASSERT(s.b.click("queue_now_0"));
        TEST_ASSERT(!finished.load() && s.b.app->askMakingOldCountForTest() == 1);   // UI thread did NOT wait for the old future!

        gate.set_value();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return finished.load() && s.b.app->askMakingOldCountForTest() == 0 && ai->asked.size() == 1; }, 3000));
        TEST_ASSERT(ai->asked[0].turns.back().question == "Urgent now");
        s.b.app->setAskMakingHookForTest({});
    }

    // 2. Second takeAskPicture while the first is still running
    {
        UiSession s(5851);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();

        std::atomic<int> calls{ 0 };
        std::atomic<bool> started{ false }, finished{ false };
        std::promise<void> gate;
        std::shared_future<void> sf = gate.get_future().share();
        s.b.app->setAskMakingHookForTest([&]() {
            if (calls.fetch_add(1) == 0) {
                started.store(true);
                sf.wait_for(std::chrono::seconds(10));   // until the gate opens, also on a slow PC
                finished.store(true);
            }
        });

        auto pickPart = [&](float x1, float y1, float x2, float y2) {
            if (!addToAsk(s.b, "part")) return false;
            s.b.moveTo(x1, y1);
            s.b.app->onMouseButton(MouseButtonId::Left, true, x1, y1);
            s.b.moveTo(x2, y2);
            s.b.app->onMouseButton(MouseButtonId::Left, false, x2, y2);
            s.b.settle();
            return true;
        };
        TEST_ASSERT(pickPart(150.0f, 220.0f, 350.0f, 360.0f));
        TEST_ASSERT(fixHWait([&] { return started.load(); }, 2000));
        TEST_ASSERT(pickPart(250.0f, 260.0f, 500.0f, 440.0f));
        TEST_ASSERT(!finished.load() && s.b.app->askMakingOldCountForTest() == 1);   // UI thread did NOT wait for the old future!

        gate.set_value();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return finished.load() && s.b.app->askMakingOldCountForTest() == 0 && !s.b.app->askMakingForTest(); }, 3000));
        s.b.app->setAskMakingHookForTest({});
    }
}

// Box 0(a): a send's packing must still finish that send even if a part/picture is taken right after Send,
// or if another talk (home vs session) starts packing while the first send is still packing.
void testDeskpalSendPackingNeverLost() {
    // Case 1: choosing a part right after Send must not abandon the running send
    {
        UiSession s(5852);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();

        std::atomic<int> calls{ 0 };
        std::atomic<bool> sendStarted{ false };
        std::promise<void> gate;
        std::shared_future<void> sf = gate.get_future().share();
        s.b.app->setAskMakingHookForTest([&]() {
            if (calls.fetch_add(1) == 0) {
                sendStarted.store(true);
                sf.wait_for(std::chrono::seconds(5));
            }
        });

        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("First question");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { return sendStarted.load(); }, 2000));

        // Choose a part while the send is still packing
        TEST_ASSERT(addToAsk(s.b, "part"));
        s.b.moveTo(150.0f, 220.0f);
        s.b.app->onMouseButton(MouseButtonId::Left, true, 150.0f, 220.0f);
        s.b.moveTo(350.0f, 360.0f);
        s.b.app->onMouseButton(MouseButtonId::Left, false, 350.0f, 360.0f);
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return calls.load() >= 2; }, 2000));

        gate.set_value();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return ai->asked.size() == 1; }, 3000));
        TEST_ASSERT(ai->asked.size() == 1 && ai->asked[0].turns.back().question == "First question");
        s.b.app->setAskMakingHookForTest({});
    }

    // Case 2: home talk packing (shrinking own pictures) while a session talk sends (and finishes first)
    {
        UiSession s(5853);
        FakeAiService* ai = giveAi(s.b);
        ai->codeOffered = true;
        ai->chosen.maker = ai::Maker::Claude;
        ai->chosen.way = ai::Way::Account;
        ai->chosen.claudeCode = "2.1.354";
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 360, 70, 90, 120), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();

        // Write two large noisy PNGs so home send exceeds Claude Code's 7 MB limit and runs finishOrShrink off-thread
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cppdesk_box0a_5853";
        std::filesystem::create_directories(dir);
        std::vector<std::string> files;
        for (int k = 0; k < 2; ++k) {
            std::vector<uint8_t> noisy(1568u * 1200u * 4u);
            std::mt19937 rng(100u + static_cast<uint32_t>(k));
            for (uint8_t& v : noisy) v = static_cast<uint8_t>(rng());
            const ai::AiPicture p = ai::makePicture(noisy.data(), 1568, 1200, { 0.0f, 0.0f, 1.0f, 1.0f }, 1568);
            const std::filesystem::path fp = dir / ("big_" + std::to_string(k) + ".png");
            std::ofstream out(fp, std::ios::binary);
            out.write(reinterpret_cast<const char*>(p.png.data()), static_cast<std::streamsize>(p.png.size()));
            files.push_back(fp.string());
        }

        // Switch to Home, open Deskpal, drop both large pictures and send
        s.b.app->switchTabForTest(ActiveTab::Dashboard);
        s.b.settle();
        TEST_ASSERT(s.b.click("side_deskpal"));
        s.b.settle();
        s.b.app->onFilesDropped(files, 1100.0f, 400.0f);
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askOwnReadingForTest(); }, 5000));
        s.b.settle();

        std::atomic<int> calls{ 0 };
        std::atomic<bool> homeStarted{ false };
        std::promise<void> gate;
        std::shared_future<void> sf = gate.get_future().share();
        s.b.app->setAskMakingHookForTest([&]() {
            if (calls.fetch_add(1) == 0) {
                homeStarted.store(true);
                sf.wait_for(std::chrono::seconds(5));
            }
        });

        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("Home question");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { return homeStarted.load(); }, 2000));

        // Switch to RemoteSession and send a session question while Home is still packing
        s.b.app->switchTabForTest(ActiveTab::RemoteSession);
        s.b.settle();
        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("Session question");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        s.b.settle();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return ai->asked.size() == 1; }, 3000));
        TEST_ASSERT(ai->asked[0].turns.back().question == "Session question");
        ai->say("Session answer", true);
        s.b.app->onTick();

        // Release Home packing: Home's send must still complete and not hang
        gate.set_value();
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return ai->asked.size() == 2; }, 5000));
        TEST_ASSERT(ai->asked.size() == 2 && ai->asked[1].turns.back().question == "Home question");

        s.b.app->setAskMakingHookForTest({});
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
}

// Box 2: local pointing overlay, coordinate mapping, dismissal rules, security suppression, and capture isolation
void testDeskpalPointOverlay() {
    auto nearRect = [](const UiRect& a, const UiRect& b, float eps = 1.5f) {
        return std::abs(a.left - b.left) <= eps && std::abs(a.top - b.top) <= eps &&
               std::abs(a.right - b.right) <= eps && std::abs(a.bottom - b.bottom) <= eps;
    };

    // 1. Coordinate mapping unit tests: whole screen, chosen part, 4K->2048, zoomed FillAspect
    {
        const UiRect whole{ 0.0f, 0.0f, 1.0f, 1.0f };
        const UiRect canvas{ 100.0f, 50.0f, 900.0f, 500.0f };   // 800x450
        // Whole screen 1920x1080
        const UiRect n1 = mapAiPointToWholeNorm({ 480, 270, 240, 135, "Start" }, 1920, 1080, whole);
        TEST_ASSERT(nearRect(n1, { 0.25f, 0.25f, 0.375f, 0.375f }, 0.001f));
        TEST_ASSERT(nearRect(mapWholeNormToCanvas(n1, canvas), { 300.0f, 162.5f, 400.0f, 218.75f }, 0.5f));

        // Chosen part (0.25..0.75 x 0.2..0.8) sent as 1000x600
        const UiRect part{ 0.25f, 0.20f, 0.75f, 0.80f };
        const UiRect n2 = mapAiPointToWholeNorm({ 200, 100, 100, 60, "OK" }, 1000, 600, part);
        TEST_ASSERT(nearRect(n2, { 0.35f, 0.30f, 0.40f, 0.36f }, 0.001f));
        TEST_ASSERT(nearRect(mapWholeNormToCanvas(n2, canvas), { 380.0f, 185.0f, 420.0f, 212.0f }, 0.5f));

        // 4K (3840x2160) sent as 2048x1152
        const UiRect n3 = mapAiPointToWholeNorm({ 1024, 576, 256, 144, "Button" }, 2048, 1152, whole);
        TEST_ASSERT(nearRect(n3, { 0.5f, 0.5f, 0.625f, 0.625f }, 0.001f));
        TEST_ASSERT(nearRect(mapWholeNormToCanvas(n3, canvas), { 500.0f, 275.0f, 600.0f, 331.25f }, 0.5f));

        // Zoomed/cropped canvas extending past stage
        const UiRect zoomed{ -200.0f, -100.0f, 1400.0f, 800.0f };   // 1600x900
        TEST_ASSERT(nearRect(mapWholeNormToCanvas(n3, zoomed), { 600.0f, 350.0f, 800.0f, 462.5f }, 0.5f));
    }

    // 2. End-to-end mapping: 4K sent as 2048, zoomed FillAspect, 150% text size, chosen part, click-through & dismissals
    {
        UiSession s(5854);
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        // 4K frame (3840x2160) -> makePicture scales to 2048x1152
        s.b.net->injectViewerFrameForTest(flat(3840, 2160, 70, 100, 130), 3840, 2160);
        s.b.app->onFrameReady();
        s.b.settle();
        tourKey(s.b, VK_F8);   // take control so clicks go to host
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();

        TEST_ASSERT(s.b.click("field_ask_question"));
        s.b.app->onText("Where is Start?");
        s.b.settle();
        TEST_ASSERT(s.b.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return ai->asked.size() == 1; }, 4000));
        TEST_ASSERT(ai->asked[0].turns.back().picture && ai->asked[0].turns.back().picture->w == 2048 && ai->asked[0].turns.back().picture->h == 1152);

        // Answer with [point] in 2048x1152 pixels -> {0.5, 0.5, 0.625, 0.625} of whole screen
        ai->say("Choose Start the service.", true, ai::AiFail::None, false, ai::AiPoint{ 1024, 576, 256, 144, "Start the service" });
        s.b.app->onTick();
        std::string ops = s.b.settle();
        const auto got = s.b.app->askPointRectForTest();
        const UiRect rc = s.b.app->renderedCanvasRectForTest();
        const UiRect want = mapWholeNormToCanvas({ 0.5f, 0.5f, 0.625f, 0.625f }, rc);
        TEST_ASSERT(got && nearRect(*got, want, 1.5f));
        TEST_ASSERT(drawsText(ops, "Start the service") && s.b.has("ask_point_0"));

        // Zoomed (FillAspect): maps to zoomed renderedCanvasRect_
        s.b.app->setScaleModeForTest(ScaleMode::FillAspect);
        ops = s.b.settle();
        const auto gotZoom = s.b.app->askPointRectForTest();
        const UiRect rcZoom = s.b.app->renderedCanvasRectForTest();
        TEST_ASSERT(gotZoom && nearRect(*gotZoom, mapWholeNormToCanvas({ 0.5f, 0.5f, 0.625f, 0.625f }, rcZoom), 1.5f));

        // 150% text size (textSize = 3): outline still maps to exact same remote button
        s.b.app->setScaleModeForTest(ScaleMode::FitAspect);
        {
            AppSettings st = s.b.id.settings();
            st.textSize = 3;
            s.b.id.updateSettings(st);
        }
        ops = s.b.settle();
        const auto got150 = s.b.app->askPointRectForTest();
        TEST_ASSERT(got150 && nearRect(*got150, mapWholeNormToCanvas({ 0.5f, 0.5f, 0.625f, 0.625f }, s.b.app->renderedCanvasRectForTest()), 1.5f));
        {
            AppSettings st = s.b.id.settings();
            st.textSize = 1;
            s.b.id.updateSettings(st);
        }
        s.b.settle();

        // Password/code box open (TOTP modal): point is NOT drawn while open, comes back when closed
        s.b.app->setShowTotpModalForTest(true);
        ops = s.b.frame(0.0);
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
        s.b.app->setShowTotpModalForTest(false);
        ops = s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());

        // Esc dismisses overlay; clicking the link under the answer shows it again
        s.b.app->onKey({ VK_ESCAPE, 0, true, false });
        s.b.app->onKey({ VK_ESCAPE, 0, false, false });
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
        TEST_ASSERT(s.b.has("ask_point_0") && s.b.click("ask_point_0"));
        s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());

        // Click on the pointed spot: dismisses overlay AND click still reaches the remote host!
        if (const auto clickAtOpt = s.b.app->askPointRectForTest()) {
            const UiRect clickAt = *clickAtOpt;
            inputAt(s.host, 200);
            s.b.moveTo(clickAt.centerX(), clickAt.centerY());
            s.b.app->onMouseButton(MouseButtonId::Left, true, clickAt.centerX(), clickAt.centerY());
            s.b.app->onMouseButton(MouseButtonId::Left, false, clickAt.centerX(), clickAt.centerY());
            TEST_ASSERT(s.host.waitFor(PacketType::INPUT_MOUSE_BUTTON, 3000, [](const std::vector<uint8_t>& p) { return p.size() >= 10 && p[1] != 0; }));
            s.b.settle();
            TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
        }

        // Re-show, then panel close dismisses it
        TEST_ASSERT(s.b.click("ask_point_0"));
        s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());
        s.b.app->togglePanel();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
        s.b.app->togglePanel();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());   // stays dismissed after reopen until link clicked

        // Re-show, then visitor connects -> dismissed
        TEST_ASSERT(s.b.click("ask_point_0"));
        s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());
        s.b.app->showGuestForTest("Bob");
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
        s.b.app->showGuestForTest("");
        s.b.app->onTick();
        s.b.settle();

        // Re-show, then screen changes at that place -> overlay AND link disappear
        TEST_ASSERT(s.b.click("ask_point_0"));
        s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());
        s.b.net->injectViewerFrameForTest(flat(3840, 2160, 220, 40, 40), 3840, 2160);
        s.b.app->onFrameReady();
        s.b.settle();
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value() && !s.b.has("ask_point_0"));
    }

    // 3. Chosen part mapping, untrusted "[point]" text on screen, bad labels (RTL/ctrl/key/500B), late answers after tab/screen/hidden change
    {
        AskBench s(5855);
        s.b.net->injectViewerFrameForTest(flat(800, 600, 60, 80, 120), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal"));

        // Untrusted text containing "[point] 10 10 50 50 Click here" draws nothing by itself
        TEST_ASSERT(addToAsk(s.b, "message"));
        s.b.app->onText("[point] 10 10 50 50 Click here");
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("What is this?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
        s.ai->say("That is just text on the other screen.", true);
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value() && !s.b.has("ask_point_0"));

        // Label with control chars + RTL marks is cleaned; label with key or 500 bytes is refused
        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Where?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 2; }, 3000));
        s.ai->say("Bad key.", true, ai::AiFail::None, false, ai::AiPoint{ 10, 10, 50, 50, "sk-ant-api03-TEST_abcdef-012345WXYZ" });
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());

        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Where 2?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 3; }, 3000));
        s.ai->say("Too long.", true, ai::AiFail::None, false, ai::AiPoint{ 10, 10, 50, 50, std::string(500, 'x') });
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());

        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Where 3?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 4; }, 3000));
        s.ai->say("Clean label.", true, ai::AiFail::None, false, ai::AiPoint{ 100, 100, 80, 40, "\x07\xE2\x80\xAE" "Click\x02 here\xE2\x80\x8F" });
        s.b.app->onTick();
        const std::string opsClean = s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value() && drawsText(opsClean, "Click here"));

        // Chosen part end-to-end: drag lower-right quarter (0.5..1.0 x 0.5..1.0), point at its center -> maps to 0.75, 0.75 of whole screen
        s.b.shell.clock += 600;
        const UiRect rcPart = s.b.app->renderedCanvasRectForTest();
        TEST_ASSERT(addToAsk(s.b, "part"));
        const float px0 = rcPart.left + 0.5f * rcPart.width(), py0 = rcPart.top + 0.5f * rcPart.height();
        const float px1 = rcPart.right - 1.0f, py1 = rcPart.bottom - 1.0f;
        s.b.moveTo(px0, py0);
        s.b.app->onMouseButton(MouseButtonId::Left, true, px0, py0);
        s.b.moveTo(px1, py1);
        s.b.app->onMouseButton(MouseButtonId::Left, false, px1, py1);
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askMakingForTest(); }, 3000));
        s.b.settle();
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Where in part?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 5; }, 3000));
        const auto& partPic = s.ai->asked.back().turns.back().picture;
        TEST_ASSERT(partPic.has_value() && partPic->w > 0 && partPic->h > 0);
        if (partPic) {
            s.ai->say("In the part.", true, ai::AiFail::None, false, ai::AiPoint{ partPic->w / 4, partPic->h / 4, partPic->w / 2, partPic->h / 2, "Part button" });
            s.b.app->onTick();
            s.b.settle();
            const auto gotPart = s.b.app->askPointRectForTest();
            const UiRect wantPart = mapWholeNormToCanvas({ 0.625f, 0.625f, 0.875f, 0.875f }, s.b.app->renderedCanvasRectForTest());
            TEST_ASSERT(gotPart && nearRect(*gotPart, wantPart, 4.0f));
        }

        // Answer arrives after the screen changed while AI was thinking -> nothing is drawn
        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Wait while screen changes");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 6; }, 3000));
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 200, 20), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        s.ai->say("Late on changed screen.", true, ai::AiFail::None, false, ai::AiPoint{ 100, 100, 80, 40, "Old button" });
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());

        // Answer arrives after a hidden box was drawn over that spot -> nothing is drawn
        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Wait while hidden box drawn");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 7; }, 3000));
        TEST_ASSERT(s.click("ask_open_picture"));
        const auto picRect = s.b.app->regionRect("ask_pic_canvas");
        TEST_ASSERT(picRect.has_value());
        if (picRect) {
            // Hide 0..0.5 on both axes, covering {100, 100, 80, 40} on 800x600
            s.b.app->onMouseButton(MouseButtonId::Left, true, picRect->left + 2.0f, picRect->top + 2.0f);
            s.b.moveTo(picRect->left + picRect->width() * 0.5f, picRect->top + picRect->height() * 0.5f);
            s.b.app->onMouseButton(MouseButtonId::Left, false, picRect->left + picRect->width() * 0.5f, picRect->top + picRect->height() * 0.5f);
            s.b.settle();
        }
        TEST_ASSERT(s.click("ask_pic_done"));
        s.ai->say("Touches hidden.", true, ai::AiFail::None, false, ai::AiPoint{ 100, 100, 80, 40, "Secret" });
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());

        // Answer arrives after tab switched away -> nothing is drawn
        s.b.shell.clock += 600;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Wait while tab changes");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 8; }, 3000));
        s.b.app->switchTabForTest(ActiveTab::Dashboard);
        s.b.settle();
        s.ai->say("Late after tab change.", true, ai::AiFail::None, false, ai::AiPoint{ 500, 400, 80, 40, "Other" });
        s.b.app->onTick();
        s.b.app->switchTabForTest(ActiveTab::RemoteSession);
        s.b.settle();
        TEST_ASSERT(!s.b.app->askPointRectForTest().has_value());
    }

    // 4. Recording and screenshot bytes are identical with and without the pointing outline
    {
        AskBench s(5856);
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cppdesk_point_cap_5856";
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
        s.b.net->fileTransferManager().setReceiveDirectory(dir.string());
        s.b.net->injectViewerFrameForTest(flat(640, 360, 45, 95, 165), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal"));

        auto captureBytes = [&](const std::string& sub) {
            const std::filesystem::path d = dir / sub;
            std::filesystem::create_directories(d);
            s.b.net->fileTransferManager().setReceiveDirectory(d.string());
            // Screenshot via More menu
            TEST_ASSERT(s.click("sess_more"));
            TEST_ASSERT(s.click("sess_screenshot"));
            s.b.settle();
            std::vector<uint8_t> bmp;
            for (const auto& e : std::filesystem::directory_iterator(d)) {
                if (e.path().extension() == ".bmp") {
                    std::ifstream f(e.path(), std::ios::binary);
                    bmp.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                }
            }
            // Recording via More menu
            TEST_ASSERT(s.click("sess_more"));
            TEST_ASSERT(s.click("sess_record"));
            s.b.settle();
            TEST_ASSERT(s.click("sess_more"));
            TEST_ASSERT(s.click("sess_record"));
            s.b.settle();
            std::vector<uint8_t> avi;
            if (std::filesystem::exists(d / "Recordings")) {
                for (const auto& e : std::filesystem::directory_iterator(d / "Recordings")) {
                    if (e.path().extension() == ".avi") {
                        std::ifstream f(e.path(), std::ios::binary);
                        avi.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
                    }
                }
            }
            return std::pair{ bmp, avi };
        };

        const auto [bmpOff, aviOff] = captureBytes("off");
        TEST_ASSERT(!bmpOff.empty() && !aviOff.empty());

        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Point here");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
        s.ai->say("Right there.", true, ai::AiFail::None, false, ai::AiPoint{ 100, 80, 120, 40, "Start" });
        s.b.app->onTick();
        s.b.settle();
        TEST_ASSERT(s.b.app->askPointRectForTest().has_value());

        const auto [bmpOn, aviOn] = captureBytes("on");
        // The pictures themselves: how often one is repeated only says how long the recording happened to run
        auto pictures = [](const std::vector<uint8_t>& avi) {
            const std::string bytes(avi.begin(), avi.end());
            std::vector<std::string> out;
            size_t at = bytes.find("movi");
            if (at == std::string::npos) return out;
            for (at += 4; at + 8 <= bytes.size() && bytes.compare(at, 4, "00dc") == 0;) {
                uint32_t size = 0;
                std::memcpy(&size, bytes.data() + at + 4, 4);
                if (size > 0) out.push_back(bytes.substr(at + 8, size));
                at += 8 + size + (size & 1);
            }
            return out;
        };
        TEST_ASSERT(bmpOn == bmpOff);
        TEST_ASSERT(!pictures(aviOff).empty() && pictures(aviOn) == pictures(aviOff));
        std::filesystem::remove_all(dir, ec);
    }
}

// Box 3: Mark a spot in the large view
void testDeskpalMarkSpot() {
    auto decodeBgra = [](const std::vector<uint8_t>& png, int& w, int& h) {
        std::string why;
        std::vector<uint8_t> px;
        const ai::AiPicture pic = ai::readPicture(png, 4096, why, &px);
        w = pic.w;
        h = pic.h;
        return px;
    };

    AskBench s(5857);
    s.b.net->injectViewerFrameForTest(flat(800, 600, 180, 100, 40), 800, 600);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_open_picture"));
    TEST_ASSERT(s.b.has("ask_pic_hide") && s.b.has("ask_pic_mark") && s.b.has("ask_pic_done") && !s.b.has("ask_pic_undo"));

    const auto picRect = s.b.app->regionRect("ask_pic_canvas");
    TEST_ASSERT(picRect.has_value());
    if (!picRect) return;
    auto dragBox = [&](float u0, float v0, float u1, float v1) {
        const float x0 = picRect->left + u0 * picRect->width(), y0 = picRect->top + v0 * picRect->height();
        const float x1 = picRect->left + u1 * picRect->width(), y1 = picRect->top + v1 * picRect->height();
        s.b.app->onMouseButton(MouseButtonId::Left, true, x0, y0);
        s.b.moveTo(x1, y1);
        s.b.app->onMouseButton(MouseButtonId::Left, false, x1, y1);
        return s.b.settle();
    };

    // Switch to Mark a spot, drag a box, type >200 chars -> capped at 200; Undo removes it
    TEST_ASSERT(s.click("ask_pic_mark"));
    dragBox(0.10f, 0.10f, 0.40f, 0.40f);
    TEST_ASSERT(s.b.has("ask_pic_undo") && s.b.has("field_ask_mark"));
    s.b.app->onText(std::string(240, 'm'));
    s.b.settle();
    TEST_ASSERT(s.click("ask_pic_undo"));
    TEST_ASSERT(!s.b.has("ask_pic_undo") && !s.b.has("field_ask_mark"));

    // Drag first mark, then drag second mark: at most one (second replaces first), type note with API key
    dragBox(0.10f, 0.10f, 0.30f, 0.30f);
    dragBox(0.50f, 0.50f, 0.75f, 0.75f);
    TEST_ASSERT(s.b.has("field_ask_mark"));
    s.b.app->onText("What is sk-ant-api03-TEST_abcdef-012345WXYZ here?");
    std::string ops = s.b.settle();
    TEST_ASSERT(drawsText(ops, "What is sk-ant-api03-TEST_abcdef-012345WXYZ here?"));

    // Overlap with a hidden box: hidden box wins where both lie (drawn after mark, and pixels painted hidden in PNG)
    TEST_ASSERT(s.click("ask_pic_hide"));
    ops = dragBox(0.60f, 0.60f, 0.90f, 0.90f);
    TEST_ASSERT(drawsText(ops, "Hidden"));
    TEST_ASSERT(s.click("ask_pic_done"));

    // Send Q1: marked spot goes in sent picture pixels with key stripped; hidden box pixels are painted warm grey
    TEST_ASSERT(s.click("field_ask_question"));
    s.b.app->onText("Check this");
    TEST_ASSERT(s.click("ask_send"));
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
    const auto& turn1 = s.ai->asked[0].turns.back();
    TEST_ASSERT(turn1.picture.has_value() && turn1.mark.has_value());
    if (turn1.mark) {
        TEST_ASSERT(std::abs(turn1.mark->x - 400) <= 2 && std::abs(turn1.mark->y - 300) <= 2);
        TEST_ASSERT(std::abs(turn1.mark->w - 200) <= 3 && std::abs(turn1.mark->h - 150) <= 3);
        TEST_ASSERT(turn1.mark->label.find("sk-ant-") == std::string::npos && turn1.mark->label.find("[key removed]") != std::string::npos);
        TEST_ASSERT(turn1.mark->label.size() <= 200);
    }
    if (turn1.picture) {
        int pw = 0, ph = 0;
        const auto px = decodeBgra(turn1.picture->png, pw, ph);
        TEST_ASSERT(pw == 800 && ph == 600);
        // Inside overlap (0.70, 0.70 -> 560, 420): hidden box wins -> kHiddenBgr!
        const size_t idx = (static_cast<size_t>(420) * 800 + 560) * 4;
        TEST_ASSERT(px[idx] == ai::kHiddenBgr[0] && px[idx + 1] == ai::kHiddenBgr[1] && px[idx + 2] == ai::kHiddenBgr[2]);
    }
    s.ai->say("Answered.", true);
    s.b.app->onTick();
    s.b.shell.clock += 600;

    // Send Q2: mark was for the next question ONLY (must NOT go again, while hidden box stays frozen)
    TEST_ASSERT(s.click("field_ask_question"));
    s.b.app->onText("Follow up");
    TEST_ASSERT(s.click("ask_send"));
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 2; }, 3000));
    TEST_ASSERT(!s.ai->asked[1].turns.back().mark.has_value());
    for (const auto& t : s.ai->asked[1].turns) TEST_ASSERT(!t.mark.has_value());
}

// A connected session: there the picture for a question is made beside the window, so it can be held
struct SpotSession : UiSession {
    FakeAiService* ai;
    explicit SpotSession(uint64_t instance) : UiSession(instance), ai(giveAi(b)) {
        ai->setups[0].saved = true;
        AskBench::sayAll(b);
        b.settle();
    }
    bool click(const std::string& id) {
        const bool hit = b.click(id);
        b.settle();
        return hit;
    }
    void type(const std::string& text) {
        b.app->onText(text);
        b.settle();
    }
};

// A session with the panel, and marking a spot in its large view
template <class Session>
struct SpotBench {
    Session s;
    explicit SpotBench(uint64_t instance) : s(instance) {}
    UiRect rect(const char* id) { return s.b.app->regionRect(id).value_or(UiRect{}); }
    void frame(uint8_t green) {
        s.b.net->injectViewerFrameForTest(flat(800, 600, 180, green, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
    }
    void drag(const UiRect& on, float u0, float v0, float u1, float v1) {
        const float x0 = on.left + u0 * on.width(), y0 = on.top + v0 * on.height(), x1 = on.left + u1 * on.width(), y1 = on.top + v1 * on.height();
        s.b.app->onMouseButton(MouseButtonId::Left, true, x0, y0);
        s.b.moveTo(x1, y1);
        s.b.app->onMouseButton(MouseButtonId::Left, false, x1, y1);
        s.b.settle();
    }
    void mark(float u0, float v0, float u1, float v1, const char* note = "") {
        TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_mark"));
        drag(rect("ask_pic_canvas"), u0, v0, u1, v1);
        if (*note) s.b.app->onText(note);
        TEST_ASSERT(s.click("ask_pic_done"));
    }
    bool marked() { return drawsPart(s.b.settle(), "spot marked"); }
    bool send(const char* question) {
        TEST_ASSERT(s.click("field_ask_question"));
        if (*question) s.type(question);
        return s.click("ask_send");
    }
    bool sent(size_t n) { return fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() >= n; }, 5000) && s.ai->asked.size() == n; }
    // The last question took the picture it was marked on (green 100, not a newer one) and the spot in its place
    bool took(float u, uint8_t green = 100) {
        const ai::AiTurn& t = s.ai->asked.back().turns.back();
        if (!t.picture || !t.mark) return false;
        std::string why;
        std::vector<uint8_t> px;
        const ai::AiPicture p = ai::readPicture(t.picture->png, 4096, why, &px);
        return px.size() >= 4 && px[1] == green && std::abs(static_cast<float>(t.mark->x) / static_cast<float>(p.w) - u) < 0.02f;
    }
};

// A marked spot is seen at the question, in the sent question and on the waiting card, and it goes on the picture it was marked on
void testDeskpalSpotShown() {
    // The boxes drawn inside r by one command; tail: the pen, to pick them
    const auto inside = [](const std::string& ops, const std::string& command, const UiRect& r, const char* tail = "") {
        std::vector<UiRect> out;
        std::istringstream in(ops);
        for (std::string l; std::getline(in, l);) {
            UiRect b{};
            if (!l.starts_with(command + " ") || l.find(tail) == std::string::npos) continue;
            const char* numbers = l.c_str() + command.size();
            if (std::sscanf(numbers, command == "drawImage" ? "%*d %f %f %f %f" : "%f %f %f %f", &b.left, &b.top, &b.right, &b.bottom) == 4 &&
                b.left >= r.left - 0.1f && b.top >= r.top - 0.1f && b.right <= r.right + 0.1f && b.bottom <= r.bottom + 0.1f)
                out.push_back(b);
        }
        return out;
    };
    const char* const kSpot = "c0.77,0.33,0.18,1.00 w1.50";
    const UiRect all{ 0.0f, 0.0f, 4000.0f, 4000.0f };
    SpotBench<AskBench> m(59501);
    AskBench& s = m.s;
    const auto frame = [&](uint8_t green) { m.frame(green); };
    const auto rect = [&](const char* id) { return m.rect(id); };
    const auto drag = [&](const UiRect& on, float u0, float v0, float u1, float v1) { m.drag(on, u0, v0, u1, v1); };
    const auto mark = [&](float u0, float v0, float u1, float v1, const char* note) { m.mark(u0, v0, u1, v1, note); };
    const auto over = [&](const char* id) {
        const UiRect r = rect(id);
        s.b.moveTo(r.centerX(), r.centerY());
        const std::string ops = s.b.settle();
        s.b.moveTo(1.0f, 1.0f);
        s.b.settle();
        return ops;
    };
    // The chip's picture has the outline at (u, v) of it, seen and inside it
    const auto outlined = [&](float u, float v) {
        const std::string ops = s.b.settle();
        const UiRect chip = rect("ask_open_picture");
        const auto pictures = inside(ops, "drawImage", chip), spots = inside(ops, "strokeRoundRect", chip, kSpot);
        if (pictures.size() != 1 || spots.size() != 1) return false;
        const UiRect &p = pictures[0], &m = spots[0];
        return m.width() >= 5.9f && m.height() >= 4.9f && m.left >= p.left - 0.1f && m.right <= p.right + 0.1f && m.top >= p.top - 0.1f && m.bottom <= p.bottom + 0.1f &&
               std::abs((m.centerX() - p.left) / p.width() - u) < 0.1f && std::abs((m.centerY() - p.top) / p.height() - v) < 0.12f;
    };
    const auto plain = [&] {
        const std::string ops = s.b.settle();
        return !drawsPart(ops, "spot marked") && inside(ops, "strokeRoundRect", rect("ask_open_picture"), kSpot).empty();
    };

    frame(100);
    TEST_ASSERT(s.click("sess_deskpal") && plain());
    mark(0.5f, 0.5f, 0.75f, 0.75f, "what is this");
    TEST_ASSERT(drawsText(s.b.settle(), "Office's screen, spot marked") && outlined(0.625f, 0.625f));
    TEST_ASSERT(drawsText(over("ask_open_picture"), "Your spot: \"what is this\""));
    TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_undo") && s.click("ask_pic_done") && plain());

    mark(0.95f, 0.95f, 0.99f, 0.99f, "");   // tiny, in the corner
    TEST_ASSERT(outlined(0.91f, 0.9f) && drawsText(over("ask_open_picture"), "Your marked spot goes with the question"));
    TEST_ASSERT(s.click("ask_drop_picture") && s.click("ask_plus") && s.click("askm_screen") && plain());

    // A spot that a hidden box covers does not go along, so nothing says it does
    mark(0.3f, 0.3f, 0.4f, 0.4f, "");
    TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_hide"));
    drag(rect("ask_pic_canvas"), 0.2f, 0.2f, 0.5f, 0.5f);
    TEST_ASSERT(s.click("ask_pic_done") && plain());
    TEST_ASSERT(s.click("ask_drop_picture") && s.click("ask_plus") && s.click("askm_screen"));

    // Sent: the picture it was marked on, not the newer one, with the spot's place and words
    mark(0.5f, 0.5f, 0.75f, 0.75f, "what is this");
    frame(220);
    TEST_ASSERT(s.click("field_ask_question"));
    s.type("Why?");
    TEST_ASSERT(s.click("ask_send") && fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
    if (s.ai->asked.size() != 1) return;
    const ai::AiTurn& sent = s.ai->asked[0].turns.back();
    TEST_ASSERT(sent.picture && sent.mark && sent.mark->label == "what is this" && std::abs(sent.mark->x - 400) <= 2 && std::abs(sent.mark->y - 300) <= 2 &&
                std::abs(sent.mark->w - 200) <= 3 && std::abs(sent.mark->h - 150) <= 3);
    if (sent.picture) {
        std::string why;
        std::vector<uint8_t> px;
        ai::readPicture(sent.picture->png, 4096, why, &px);
        TEST_ASSERT(px.size() == 800 * 600 * 4 && px[1] == 100);
    }
    std::string ops = s.tick();
    TEST_ASSERT(!drawsPart(ops, "spot marked") && inside(ops, "strokeRoundRect", all, kSpot).size() == 1);   // in the sent question

    // Waiting: the card shows it too
    mark(0.1f, 0.1f, 0.4f, 0.4f, "");
    TEST_ASSERT(s.click("field_ask_question"));
    s.type("And here?");
    TEST_ASSERT(s.click("ask_send") && s.b.has("queue_screen_0"));
    ops = s.b.settle();
    TEST_ASSERT(inside(ops, "strokeRoundRect", rect("queue_screen_0"), kSpot).size() == 1);
    TEST_ASSERT(drawsPart(over("queue_screen_0"), "with your marked spot"));
    s.ai->say("So.", true);
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 2; }, 3000));
    TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked[1].turns.back().mark);
    s.answer("Done.");

    // A part, and a long name: the words about the spot stay whole, the name is cut
    TEST_ASSERT(s.click("ask_plus") && s.click("askm_part"));
    drag(s.b.app->renderedCanvasRectForTest(), 0.2f, 0.2f, 0.6f, 0.6f);
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askMakingForTest(); }, 3000));
    mark(0.5f, 0.5f, 0.75f, 0.75f, "");
    TEST_ASSERT(drawsText(s.b.settle(), "Part of Office's screen, spot marked") && outlined(0.625f, 0.625f));
    s.b.app->renameTabForTest("A very long name of the computer in the back office upstairs");
    ops = s.b.settle();
    const size_t tail = ops.find("\xE2\x80\xA6's screen, spot marked\n");
    TEST_ASSERT(tail != std::string::npos);
    if (tail != std::string::npos) {
        const size_t from = ops.rfind('\n', tail) + 1;
        TEST_ASSERT(ops.substr(from, tail - from).find("|Part of A very") != std::string::npos);
    }
}

// A marked spot comes back with the question, on the same picture: after no answer, after Edit, after Stop
void testDeskpalSpotComesBack() {
    {   // no answer came
        SpotBench<AskBench> m(59502);
        AskBench& s = m.s;
        m.frame(100);
        TEST_ASSERT(s.click("sess_deskpal"));
        m.mark(0.5f, 0.5f, 0.75f, 0.75f, "what is this");
        m.frame(220);
        TEST_ASSERT(m.send("Why?") && m.sent(1) && !m.marked());
        s.ai->say("", true, AiFail::SendAgain);
        s.tick();
        TEST_ASSERT(m.marked());
        TEST_ASSERT(s.click("ask_open_picture") && s.b.has("field_ask_mark") && drawsPart(s.b.settle(), "what is this") && s.click("ask_pic_undo") && !s.b.has("field_ask_mark") && s.click("ask_pic_done") && !m.marked());
        m.mark(0.5f, 0.5f, 0.75f, 0.75f, "again");
        TEST_ASSERT(m.send("") && m.sent(2) && m.took(0.5f, 220));   // taken off with Undo: that one was a new picture
        s.ai->say("", true, AiFail::NoNetwork);
        s.tick();
        TEST_ASSERT(m.marked() && m.send("") && m.sent(3) && m.took(0.5f, 220));
        s.answer("So.");
        TEST_ASSERT(!m.marked());

        // Taken away with x while it waited for the answer: it stays away
        m.mark(0.5f, 0.5f, 0.75f, 0.75f);
        TEST_ASSERT(m.send("Gone?") && m.sent(4) && s.click("ask_drop_picture"));
        s.ai->say("", true, AiFail::NoNetwork);
        s.tick();
        TEST_ASSERT(!m.marked() && !s.b.has("ask_drop_picture"));
    }
    {   // with a hidden part the picture never leaves the box: Edit puts the spot back onto it
        SpotBench<AskBench> m(59505);
        AskBench& s = m.s;
        m.frame(100);
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_open_picture"));
        m.drag(m.rect("ask_pic_canvas"), 0.05f, 0.05f, 0.2f, 0.2f);
        TEST_ASSERT(s.click("ask_pic_done") && m.send("First?") && m.sent(1));
        m.mark(0.5f, 0.5f, 0.75f, 0.75f);
        TEST_ASSERT(m.send("Marked?") && !m.marked() && s.click("queue_edit_0") && m.marked());
    }
    {   // Edit on the waiting card
        SpotBench<AskBench> m(59503);
        AskBench& s = m.s;
        m.frame(100);
        TEST_ASSERT(s.click("sess_deskpal") && m.send("First?") && m.sent(1));
        m.mark(0.5f, 0.5f, 0.75f, 0.75f, "what is this");
        TEST_ASSERT(m.send("Marked?") && !m.marked() && s.click("queue_edit_0") && m.marked());
        TEST_ASSERT(s.click("ask_open_picture") && s.b.has("field_ask_mark") && drawsPart(s.b.settle(), "what is this") && s.click("ask_pic_done"));
        // Another spot was marked in the meantime: that one stays
        TEST_ASSERT(m.send(""));
        m.mark(0.1f, 0.1f, 0.3f, 0.3f, "mine");
        TEST_ASSERT(s.click("queue_edit_0") && m.marked());
        m.frame(220);
        s.answer("So.");
        TEST_ASSERT(m.send("") && m.sent(2) && s.ai->asked.back().turns.back().mark && s.ai->asked.back().turns.back().mark->label == "mine");
        // Another picture was chosen in the meantime: that one stays
        s.answer("And.");
        TEST_ASSERT(m.send("Third?") && m.sent(3));
        m.mark(0.5f, 0.5f, 0.75f, 0.75f);
        TEST_ASSERT(m.send("Again?") && s.click("ask_open_picture") && s.click("ask_pic_done") && s.click("queue_edit_0") && !m.marked());
    }
    {   // Stop while the picture is made smaller to fit beside large files
        SpotBench<SpotSession> m(59504);
        SpotSession& s = m.s;
        s.ai->codeOffered = true;
        s.ai->chosen.maker = ai::Maker::Claude;
        s.ai->chosen.way = ai::Way::Account;
        s.ai->chosen.claudeCode = "2.1.354";
        m.frame(100);
        TEST_ASSERT(s.click("sess_deskpal"));
        const std::filesystem::path dir = std::filesystem::temp_directory_path() / "cppdesk_spot_59504";
        std::filesystem::create_directories(dir);
        std::vector<std::string> files;
        for (int k = 0; k < 2; ++k) {
            std::vector<uint8_t> noisy(1568u * 1200u * 4u);
            std::mt19937 rng(100u + static_cast<uint32_t>(k));
            for (uint8_t& v : noisy) v = static_cast<uint8_t>(rng());
            const ai::AiPicture p = ai::makePicture(noisy.data(), 1568, 1200, { 0.0f, 0.0f, 1.0f, 1.0f }, 1568);
            const std::filesystem::path fp = dir / ("big_" + std::to_string(k) + ".png");
            std::ofstream(fp, std::ios::binary).write(reinterpret_cast<const char*>(p.png.data()), static_cast<std::streamsize>(p.png.size()));
            files.push_back(fp.string());
        }
        s.b.app->onFilesDropped(files, 1100.0f, 400.0f);
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askOwnReadingForTest(); }, 5000));
        s.b.settle();
        m.mark(0.5f, 0.5f, 0.75f, 0.75f, "what is this");
        std::atomic<bool> go{ false };
        s.b.app->setAskMakingHookForTest([&go] { while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
        TEST_ASSERT(m.send("Stopped?") && s.b.app->askMakingForTest() && !m.marked() && s.click("ask_stop") && m.marked());
        go = true;
        s.b.app->setAskMakingHookForTest({});
        TEST_ASSERT(s.click("ask_open_picture") && s.b.has("field_ask_mark") && s.click("ask_pic_done"));
        m.frame(220);
        TEST_ASSERT(m.send("") && m.sent(1) && s.ai->asked.back().turns.back().question == "Stopped?" && m.took(0.5f));
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
}

// Box 4: dragging the panel's edge (320..560, <=48% window, settings persistence & validation, keyboard +/-16, window width return)
void testDeskpalPanelEdgeDrag() {
    // 1. Settings persistence and broken values (-1, 0, 99999, text, missing) fall back to 384
    {
        for (const char* bad : { "-1", "0", "319", "561", "99999", "wide", "400px", "" }) {
            IdentityManager id(5858);
            std::error_code ec;
            std::filesystem::remove(id.configFilePath(), ec);
            id.loadOrCreate();
            {
                std::ofstream out(id.configFilePath(), std::ios::app);
                out << "deskpal_panel_width=" << bad << "\n";
            }
            IdentityManager reload(5858);
            reload.loadOrCreate();
            TEST_ASSERT(reload.settings().deskpalPanelWidth == 384);
            std::filesystem::remove(id.configFilePath(), ec);
        }
        // Valid values persist across reload
        for (const int good : { 320, 448, 560 }) {
            IdentityManager id(5859);
            std::error_code ec;
            std::filesystem::remove(id.configFilePath(), ec);
            id.loadOrCreate();
            AppSettings s = id.settings();
            s.deskpalPanelWidth = good;
            id.updateSettings(s);
            IdentityManager reload(5859);
            reload.loadOrCreate();
            TEST_ASSERT(reload.settings().deskpalPanelWidth == good);
            std::filesystem::remove(id.configFilePath(), ec);
        }
    }

    // 2. Mouse drag, cursor shape, 320..560 & 48% clamp, keyboard +/-16, and exact window width return after dragging
    {
        UiBench b(5860, "dashboard");
        b.shell.widens = true;
        b.app->togglePanel();
        TEST_ASSERT(b.shell.widened == std::vector<float>{ 384.0f });
        b.settle();
        TEST_ASSERT(b.app->contentWidth() == 896.0f && b.has("deskpal_edge"));

        // Hover edge -> ResizeH cursor
        const auto edge = b.app->regionRect("deskpal_edge");
        TEST_ASSERT(edge.has_value());
        if (!edge) return;
        b.moveTo(edge->centerX(), edge->centerY());
        TEST_ASSERT(b.app->cursorShape() == ui::CursorShape::ResizeH);

        // Drag left to make panel 500 wide (1280 - 780 = 500)
        b.shell.held.insert(VK_LBUTTON);
        b.app->onMouseButton(MouseButtonId::Left, true, edge->centerX(), edge->centerY());
        b.moveTo(780.0f, edge->centerY());
        b.settle();
        TEST_ASSERT(std::abs(b.app->contentWidth() - 780.0f) < 1.0f);
        b.shell.held.erase(VK_LBUTTON);
        b.app->onMouseButton(MouseButtonId::Left, false, 780.0f, edge->centerY());
        b.settle();
        TEST_ASSERT(b.id.settings().deskpalPanelWidth == 500);

        // Drag far left -> clamped to 560 max
        const auto edge2 = b.app->regionRect("deskpal_edge");
        TEST_ASSERT(edge2.has_value());
        if (edge2) {
            b.shell.held.insert(VK_LBUTTON);
            b.app->onMouseButton(MouseButtonId::Left, true, edge2->centerX(), edge2->centerY());
            b.moveTo(200.0f, edge2->centerY());
            b.settle();
            TEST_ASSERT(std::abs(b.app->contentWidth() - (1280.0f - 560.0f)) < 1.0f);
            b.shell.held.erase(VK_LBUTTON);
            b.app->onMouseButton(MouseButtonId::Left, false, 200.0f, edge2->centerY());
            b.settle();
            TEST_ASSERT(b.id.settings().deskpalPanelWidth == 560);
        }

        // Drag far right -> clamped to 320 min
        const auto edge3 = b.app->regionRect("deskpal_edge");
        TEST_ASSERT(edge3.has_value());
        if (edge3) {
            b.shell.held.insert(VK_LBUTTON);
            b.app->onMouseButton(MouseButtonId::Left, true, edge3->centerX(), edge3->centerY());
            b.moveTo(1200.0f, edge3->centerY());
            b.settle();
            TEST_ASSERT(std::abs(b.app->contentWidth() - (1280.0f - 320.0f)) < 1.0f);
            b.shell.held.erase(VK_LBUTTON);
            b.app->onMouseButton(MouseButtonId::Left, false, 1200.0f, edge3->centerY());
            b.settle();
            TEST_ASSERT(b.id.settings().deskpalPanelWidth == 320);
        }

        // Keyboard: focus edge (via Tab or click), Left arrow widens by 16, Right arrow narrows by 16
        b.app->onKey({ VK_LEFT, 0, true, false });
        b.app->onKey({ VK_LEFT, 0, false, false });
        b.settle();
        TEST_ASSERT(b.id.settings().deskpalPanelWidth == 336 && std::abs(b.app->contentWidth() - (1280.0f - 336.0f)) < 1.0f);
        b.app->onKey({ VK_LEFT, 0, true, false });
        b.app->onKey({ VK_LEFT, 0, false, false });
        b.settle();
        TEST_ASSERT(b.id.settings().deskpalPanelWidth == 352);
        b.app->onKey({ VK_RIGHT, 0, true, false });
        b.app->onKey({ VK_RIGHT, 0, false, false });
        b.settle();
        TEST_ASSERT(b.id.settings().deskpalPanelWidth == 336);

        // At most 48% of window width (at 900 wide -> max 432 even if setting is 560)
        {
            AppSettings s = b.id.settings();
            s.deskpalPanelWidth = 560;
            b.id.updateSettings(s);
        }
        b.w = 900.0f;
        b.settle();
        TEST_ASSERT(std::abs(b.app->contentWidth() - (900.0f - 432.0f)) < 1.0f);
        b.w = 1280.0f;
        b.settle();

        // Closing after dragging still gives back the exact width that the window gave on open (384, NOT 560!)
        b.app->togglePanel();
        b.settle();
        TEST_ASSERT(!b.app->panelOpen() && b.shell.widened.back() == -384.0f);

        // Re-opening now asks for the saved width (560) and closing gives back -560
        b.app->togglePanel();
        b.settle();
        TEST_ASSERT(b.app->panelOpen() && b.shell.widened.back() == 560.0f);
        b.app->togglePanel();
        b.settle();
        TEST_ASSERT(!b.app->panelOpen() && b.shell.widened.back() == -560.0f);
    }
}

// Box 5: Claude plan ring & card
void testDeskpalPlanRing() {
    // 1. Local reset time formatting
    {
        std::tm base{};
        base.tm_year = 2026 - 1900; base.tm_mon = 5; base.tm_mday = 15; // Mon Jun 15, 2026
        base.tm_hour = 12; base.tm_min = 0; base.tm_sec = 0; base.tm_isdst = -1;
        const int64_t now = static_cast<int64_t>(std::mktime(&base));
        std::tm sameDay = base; sameDay.tm_hour = 17; sameDay.tm_min = 20; sameDay.tm_isdst = -1;
        const int64_t t1 = static_cast<int64_t>(std::mktime(&sameDay));
        std::tm laterWeek = base; laterWeek.tm_mday = 18; laterWeek.tm_hour = 9; laterWeek.tm_min = 5; laterWeek.tm_isdst = -1;
        const int64_t t2 = static_cast<int64_t>(std::mktime(&laterWeek));
        TEST_ASSERT(formatPlanResetLocal(0, now).empty());
        TEST_ASSERT(formatPlanResetLocal(t1, now) == "New at 17:20");
        const std::string w = formatPlanResetLocal(t2, now);
        TEST_ASSERT(w.find("Thursday") != std::string::npos && w.find("09:05") != std::string::npos);
    }

    // 2. Ring placement ([model] [ring] [Send]), no gap when no numbers, readPlanUsage on open & after answer, red >=80%, card on click/hover
    {
        AskBench s(5861);
        s.ai->codeOffered = true;
        s.ai->chosen.maker = ai::Maker::Claude;
        s.ai->chosen.way = ai::Way::Account;
        s.ai->chosen.claudeCode = "2.1.354";
        TEST_ASSERT(s.ai->planReads == 0);

        // Opening panel triggers readPlanUsage(); with no numbers, no ring and no gap
        TEST_ASSERT(s.click("sess_deskpal"));
        TEST_ASSERT(s.ai->planReads == 1);
        TEST_ASSERT(!s.b.has("ask_plan_ring"));
        const auto modelNoRing = s.b.app->regionRect("ask_model");
        const auto micRect = s.b.app->regionRect("ask_mic"), sendRect = s.b.app->regionRect("ask_send");
        TEST_ASSERT(modelNoRing && micRect && std::abs((micRect->left - modelNoRing->right) - 2.0f) < 1.0f);

        // Provide plan usage (45% 5 hours, 30% Week) -> ring appears between model and Send, NOT red
        std::tm resetTm{};
        resetTm.tm_year = 2026 - 1900; resetTm.tm_mon = 11; resetTm.tm_mday = 27;
        resetTm.tm_hour = 17; resetTm.tm_min = 20; resetTm.tm_sec = 0; resetTm.tm_isdst = -1;
        const int64_t resetTs = static_cast<int64_t>(std::mktime(&resetTm));
        s.ai->plan = ai::AiPlanUsage{ { { "5 hours", 45.0f, resetTs }, { "Week", 30.0f, resetTs + 3 * 86400 } } };
        std::string ops = s.b.settle();
        TEST_ASSERT(s.b.has("ask_plan_ring"));
        const auto modelWithRing = s.b.app->regionRect("ask_model");
        const auto ringRect = s.b.app->regionRect("ask_plan_ring");
        TEST_ASSERT(modelWithRing && ringRect && sendRect);
        if (modelWithRing && ringRect && sendRect) {
            TEST_ASSERT(modelWithRing->right <= ringRect->left + 1.0f && ringRect->right <= sendRect->left + 1.0f);
        }

        // Click ring -> opens card showing "Your Claude plan", both limits, percents, and local reset time
        TEST_ASSERT(s.click("ask_plan_ring"));
        ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "Your Claude plan") && drawsText(ops, "5 hours") && drawsText(ops, "45%") &&
                    drawsText(ops, "Week") && drawsText(ops, "30%") && drawsPart(ops, "17:20"));

        // Esc closes card (even while mouse still rests on ring)
        s.b.app->onKey({ VK_ESCAPE, 0, true, false });
        s.b.app->onKey({ VK_ESCAPE, 0, false, false });
        ops = s.b.settle();
        TEST_ASSERT(!drawsText(ops, "Your Claude plan"));

        // Move away and hover ring again -> opens card on hover too
        if (ringRect) {
            s.b.moveTo(10.0f, 10.0f);
            s.b.settle();
            s.b.moveTo(ringRect->centerX(), ringRect->centerY());
            ops = s.b.settle();
            TEST_ASSERT(drawsText(ops, "Your Claude plan"));
            s.b.moveTo(10.0f, 10.0f);
            ops = s.b.settle();
            TEST_ASSERT(!drawsText(ops, "Your Claude plan"));
        }

        // At 92%: red color (light COL_DANGER_TEXT = rgba(190,55,51) = c0.75,0.22,0.20) is used for ring arc
        s.ai->plan = ai::AiPlanUsage{ { { "5 hours", 92.0f, resetTs }, { "Week", 61.0f, resetTs + 3 * 86400 } } };
        const std::string opsRed = s.b.settle();
        TEST_ASSERT(opsRed.find("c0.75,0.22,0.20") != std::string::npos);

        // Answer finishes cleanly -> triggers readPlanUsage() again
        const int readsBefore = s.ai->planReads;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("Hello");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
        s.ai->say("Hi there.", true);
        s.b.app->onTick();
        TEST_ASSERT(s.ai->planReads == readsBefore + 1);
    }
}

// The microphone: what Windows does before it sends Win+H
void testDeskpalDictationGate() {
    using D = ui::Dictation;
    TEST_ASSERT(ui::dictationGate(std::nullopt, true, false) == D::Started);
    TEST_ASSERT(ui::dictationGate(1u, true, false) == D::Started);
    TEST_ASSERT(ui::dictationGate(0u, true, false) == D::OffOnThisPc);
    TEST_ASSERT(ui::dictationGate(0u, false, true) == D::OffOnThisPc);
    TEST_ASSERT(ui::dictationGate(std::nullopt, false, false) == D::Failed);   // our window is not in front
    TEST_ASSERT(ui::dictationGate(std::nullopt, true, true) == D::Failed);     // a held modifier would make it another shortcut
}

// The button in the send row: [model] [ring] [microphone] [Send]
void testDeskpalMicButton() {
    const auto rect = [](AskBench& s, const char* id) { return s.b.app->regionRect(id).value_or(UiRect{}); };
    {
        AskBench s(5871);   // a system without dictation: no button and no gap
        s.b.shell.dictate = false;
        TEST_ASSERT(s.click("sess_deskpal") && !s.b.has("ask_mic"));
        TEST_ASSERT(std::abs(rect(s, "ask_send").left - rect(s, "ask_model").right - 6.0f) < 0.5f);
    }
    {
        AskBench s(5872);
        TEST_ASSERT(s.click("sess_deskpal") && s.b.has("ask_mic"));
        UiRect mic = rect(s, "ask_mic"), send = rect(s, "ask_send"), model = rect(s, "ask_model");
        TEST_ASSERT(mic.width() == 30.0f && mic.top == send.top && mic.bottom == send.bottom);
        TEST_ASSERT(mic.right == send.left - 4.0f && model.right <= mic.left && mic.left - model.right <= 2.5f);
        s.b.moveTo(mic.centerX(), mic.centerY());
        TEST_ASSERT(drawsText(s.b.settle(), "Speak"));

        s.ai->plan = ai::AiPlanUsage{ { { "5 hours", 45.0f, 0 } } };
        s.b.settle();
        const UiRect ring = rect(s, "ask_plan_ring");
        mic = rect(s, "ask_mic");
        TEST_ASSERT(rect(s, "ask_model").right <= ring.left && ring.right <= mic.left && ring.width() == mic.width() && ring.top == mic.top && ring.bottom == mic.bottom);

        // Pressed with the plan card open: the card closes, the words go into the question box, nothing is sent
        TEST_ASSERT(s.click("ask_plan_ring") && s.b.has("ask_plan_card"));
        TEST_ASSERT(s.click("ask_mic"));
        TEST_ASSERT(s.b.shell.dictations == 1 && !s.b.has("ask_plan_card"));
        s.type("why is it slow");
        TEST_ASSERT(drawsText(s.b.settle(), "why is it slow") && s.ai->asked.empty());

        // A Tab stop between the model and Send; Enter presses it
        std::vector<std::string> stops;
        for (int i = 0; i < 8; ++i) {
            tourKey(s.b, VK_TAB);
            s.b.settle();
            stops.push_back(s.b.app->askFocusForTest());
        }
        const auto at = std::find(stops.begin(), stops.end(), "ask_mic");
        TEST_ASSERT(at != stops.end() && at != stops.begin() && at + 1 != stops.end() && *(at - 1) == "ask_model" && *(at + 1) == "ask_send");        for (int i = 0; i < 16 && s.b.app->askFocusForTest() != "ask_mic"; ++i) { tourKey(s.b, VK_TAB); s.b.settle(); }
        tourKey(s.b, VK_RETURN);
        s.b.settle();
        TEST_ASSERT(s.b.shell.dictations == 2 && s.b.app->askFocusForTest().empty() && s.ai->asked.empty());

        s.b.app->showGuestForTest("Office");   // somebody is connected to this PC
        s.b.settle();
        TEST_ASSERT(!s.b.has("ask_mic"));
    }
    {
        AskBench s(5873, "home_desks");
        s.b.app->togglePanel();
        s.b.settle();
        TEST_ASSERT(s.b.has("ask_mic"));
    }
    {
        AskBench s(5874, "session_view", false);   // the notes before the first question
        TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question"));
        s.type("Hello");
        TEST_ASSERT(s.click("ask_send") && s.b.has("ask_ok"));
    }
}

// Dictation brings line breaks as characters, with no Enter key held: a new line, never a send
void testDeskpalDictatedLines() {
    AskBench s(5875);
    TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question"));
    s.type("hello\rworld\nagain");
    TEST_ASSERT(s.ai->asked.empty());
    s.b.shell.held = { VK_RETURN };
    s.type("\r");
    s.b.shell.held.clear();
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == 1; }, 3000));
    TEST_ASSERT(!s.ai->asked.empty() && s.ai->asked[0].turns.back().question == "hello\nworld\nagain");

    AskBench linux_(5876);   // no dictation there: as it was
    linux_.b.shell.dictate = false;
    TEST_ASSERT(linux_.click("sess_deskpal") && linux_.click("field_ask_question"));
    linux_.type("hi\r");
    TEST_ASSERT(fixHWait([&] { linux_.b.app->onTick(); return linux_.ai->asked.size() == 1; }, 3000));
}

// What is said about it, before the first time and when it does not work
void testDeskpalSpeechNotes() {
    const char* const off = "Voice typing is switched off in the Windows settings of this PC.";
    const auto unsee = [](AskBench& s) {
        AppSettings a = s.b.id.settings();
        a.aiSpeechNoteSeen = false;
        s.b.id.updateSettings(a);
    };
    {
        AskBench s(5877);
        unsee(s);
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_mic"));
        std::string ops = s.b.settle();
        TEST_ASSERT(drawsText(ops, "Good to know") && drawsPart(ops, "may send the sound") && drawsText(ops, "Got it, speak") && drawsText(ops, "Not now"));
        TEST_ASSERT(s.b.shell.dictations == 0 && s.b.has("ask_card"));
        for (const ClickRegion& c : s.b.app->regionsForTest()) {   // the button under it: a click beside
            if (c.id != "ask_mic") continue;
            const float x = c.rect.centerX(), y = c.rect.centerY();
            s.b.app->onMouseButton(MouseButtonId::Left, true, x, y);
            s.b.app->onMouseButton(MouseButtonId::Left, false, x, y);
            break;
        }
        s.b.settle();
        TEST_ASSERT(s.b.shell.dictations == 0 && !s.b.has("ask_speech_go") && s.click("ask_mic"));
        TEST_ASSERT(s.click("ask_speech_later") && s.b.shell.dictations == 0 && !drawsPart(s.b.settle(), "may send the sound") && !s.b.id.settings().aiSpeechNoteSeen);
        TEST_ASSERT(s.click("ask_mic") && s.b.has("ask_speech_go"));   // asked again
        tourKey(s.b, VK_ESCAPE);
        s.b.settle();
        TEST_ASSERT(!s.b.has("ask_speech_go") && s.b.has("ask_mic") && s.b.shell.dictations == 0);
        TEST_ASSERT(s.click("ask_mic") && s.click("ask_speech_go"));
        TEST_ASSERT(s.b.shell.dictations == 1 && !s.b.has("ask_speech_go"));
        s.type("go");
        TEST_ASSERT(drawsText(s.b.settle(), "go"));   // into the question box
        TEST_ASSERT(s.click("ask_mic") && s.b.shell.dictations == 2 && !s.b.has("ask_speech_go"));
        IdentityManager again(5877);
        again.loadOrCreate();
        TEST_ASSERT(again.settings().aiSpeechNoteSeen);
    }
    {
        AskBench s(5878);
        s.b.shell.service = false;   // not the Windows shell: the Mac asks by itself
        unsee(s);
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_mic") && s.b.shell.dictations == 1 && !s.b.has("ask_speech_go"));
        s.b.shell.dictation = ui::Dictation::Failed;
        TEST_ASSERT(s.click("ask_mic") && drawsPart(s.b.settle(), "Couldn't start dictation. Switch it on in System Settings, Keyboard."));
    }
    {
        AskBench s(5879);
        unsee(s);
        s.b.shell.voiceOff = true;   // no note before it, and no key is sent
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_mic"));
        std::string ops = s.b.settle();
        TEST_ASSERT(drawsPart(ops, off) && !drawsPart(ops, "may send the sound") && s.b.shell.dictations == 0);
        tourKey(s.b, VK_SHIFT);   // the next key takes it away
        TEST_ASSERT(!drawsPart(s.b.settle(), off));
        TEST_ASSERT(s.click("ask_mic") && drawsPart(s.b.settle(), off));
        TEST_ASSERT(s.click("field_ask_question") && !drawsPart(s.b.settle(), off));   // or the next click
        s.b.shell.voiceOff = false;
        AppSettings a = s.b.id.settings();
        a.aiSpeechNoteSeen = true;
        s.b.id.updateSettings(a);
        s.b.shell.dictation = ui::Dictation::Failed;
        TEST_ASSERT(s.click("ask_mic") && drawsPart(s.b.settle(), "Couldn't start voice typing."));
        s.b.shell.dictation = ui::Dictation::OffOnThisPc;
        TEST_ASSERT(s.click("ask_mic") && drawsPart(s.b.settle(), off));
    }
}

// In a voice call our microphone is muted first; a click on it in the bar unmutes, as nothing else would
void testDeskpalSpeakInCall() {
    AskBench s(5880, "session_busy");   // the intercom is on, without starting it
    s.b.app->showGuestForTest("");
    s.b.settle();
    TEST_ASSERT(!s.b.net->isVoiceIntercomMicMuted() && s.b.has("sess_mic_live"));
    bool mutedFirst = false;
    s.b.shell.onDictate = [&] { mutedFirst = s.b.net->isVoiceIntercomMicMuted(); };
    TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_mic"));
    TEST_ASSERT(s.b.shell.dictations == 1 && mutedFirst && s.b.net->isVoiceIntercomMicMuted());
    TEST_ASSERT(drawsPart(s.b.settle(), "Your microphone in the call is muted."));
    const auto over = [&] {
        const UiRect r = s.b.app->regionRect("sess_mic_live").value_or(UiRect{});
        s.b.moveTo(r.centerX(), r.centerY());
        return s.b.settle();
    };
    TEST_ASSERT(drawsPart(over(), "Your microphone is muted. Click to unmute."));
    TEST_ASSERT(s.click("sess_mic_live") && !s.b.net->isVoiceIntercomMicMuted() && s.b.has("sess_mic_live"));
    TEST_ASSERT(drawsPart(over(), "Your microphone is on. Click to stop."));

    s.b.net->setVoiceIntercomMicMuted(true);
    s.b.net->stopVoiceIntercom();   // the next call does not start muted
    TEST_ASSERT(!s.b.net->isVoiceIntercomMicMuted());

    AskBench quiet(5881);   // no call: nothing to mute
    TEST_ASSERT(quiet.click("sess_deskpal") && quiet.click("ask_mic") && !quiet.b.net->isVoiceIntercomMicMuted());
    TEST_ASSERT(!drawsPart(quiet.b.settle(), "microphone in the call"));
}

// The place in Help, the pictures of the states, and a long model name in the narrowest panel
void testDeskpalSpeakHelp() {
    for (const char* word : { "speak", "dictate", "dictation", "voice typing", "microphone" }) {
        const auto found = findPlaces(word);
        TEST_ASSERT(std::any_of(found.begin(), found.end(), [](const HelpPlace* p) { return p->id == "speak"; }));
    }
    for (const bool has : { true, false }) {
        AskBench s(5882);
        s.b.shell.dictate = has;
        s.b.app->openHelp();
        s.b.app->onText("dictate");
        s.b.settle();
        TEST_ASSERT(s.b.has("help_show_speak") == has);
        tourKey(s.b, VK_ESCAPE);
        s.b.settle();
        s.b.app->showPlace("speak");
        const std::string ops = s.b.settle();
        TEST_ASSERT(s.b.app->activeTabForTest() == ActiveTab::RemoteSession);   // where it was asked for
        TEST_ASSERT(s.b.app->panelOpen() == has && s.b.has("ask_mic") == has && drawsText(ops, "Speak to Deskpal") == has);
        if (has) TEST_ASSERT(!drawsPart(ops, "Not available") && s.click("ask_mic") && s.b.shell.dictations == 1);
    }
    const auto names = AppUi::snapshotStateNames();
    for (const char* state : { "deskpal_speak_note", "deskpal_speak_note_dark", "deskpal_speak_off", "deskpal_speak_off_dark" }) {
        TEST_ASSERT(std::find(names.begin(), names.end(), state) != names.end());
        UiBench b(5883, state);
        TEST_ASSERT(drawsPart(b.settle(), std::string(state).find("note") != std::string::npos ? "may send the sound" : "switched off in the Windows settings"));
    }
    AskBench s(5884);
    const std::string name = "A very long model name that no row of this width can hold at all";
    s.ai->list = { { "long", name } };
    s.ai->plan = ai::AiPlanUsage{ { { "5 hours", 45.0f, 0 } } };
    AppSettings a = s.b.id.settings();
    a.deskpalPanelWidth = 320;
    s.b.id.updateSettings(a);
    TEST_ASSERT(s.click("sess_deskpal"));
    const std::string ops = s.b.settle();
    TEST_ASSERT(drawsPart(ops, "|A very long") && drawsPart(ops, "\xE2\x80\xA6\n") && !drawsPart(ops, name));
    const UiRect model = s.b.app->regionRect("ask_model").value_or(UiRect{}), ring = s.b.app->regionRect("ask_plan_ring").value_or(UiRect{}),
                 plus = s.b.app->regionRect("ask_plus").value_or(UiRect{});
    TEST_ASSERT(plus.right <= model.left && model.right <= ring.left);
}

// Voice typing types only where the system finds a text caret, so the boxes of the panel give theirs to the shell
void testDeskpalCaret() {
    const auto rect = [](AskBench& s, const char* id) { return s.b.app->regionRect(id).value_or(UiRect{}); };
    const auto inside = [](const std::optional<UiRect>& c, const UiRect& r) { return c && c->left >= r.left && c->right <= r.right && c->top >= r.top && c->bottom <= r.bottom; };
    {
        AskBench s(5885);
        const auto at = [&] { return s.b.shell.caret.value_or(UiRect{}); };
        const auto below = [&] { return at().top - rect(s, "field_ask_question").top; };
        TEST_ASSERT(!s.b.shell.caret);
        TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question") && inside(s.b.shell.caret, rect(s, "field_ask_question")));
        const UiRect empty = at();
        const float first = below();
        s.type("Why");
        TEST_ASSERT(at().left > empty.left && below() == first);
        s.type(std::string(60, 'x'));   // wraps to the next line
        TEST_ASSERT(below() > first);
        s.type(std::string(2000, 'x'));   // more lines than the box shows
        TEST_ASSERT(inside(s.b.shell.caret, rect(s, "field_ask_question")));
        TEST_ASSERT(s.click("ask_plus") && s.click("askm_message") && inside(s.b.shell.caret, rect(s, "field_ask_message")));

        // The remote screen has the keyboard: none. The button gives the box the focus, and the caret is there before the dictation starts.
        s.b.app->onMouseButton(MouseButtonId::Left, true, 300.0f, 200.0f);
        s.b.app->onMouseButton(MouseButtonId::Left, false, 300.0f, 200.0f);
        s.b.settle();
        TEST_ASSERT(!s.b.shell.caret);
        bool there = false;
        s.b.shell.onDictate = [&] { there = inside(s.b.shell.caret, rect(s, "field_ask_question")); };
        TEST_ASSERT(s.click("ask_mic") && s.b.shell.dictations == 1 && there);

        TEST_ASSERT(s.click("ask_close") && !s.b.shell.caret);
        TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question") && s.b.shell.caret.has_value());
        s.b.app->showGuestForTest("Office");   // somebody is connected to this PC
        s.b.settle();
        TEST_ASSERT(!s.b.shell.caret);
    }
    AskBench h(5886, "home_desks");   // a box that is not the panel's, the password one too
    TEST_ASSERT(h.click("field_remote_id") && !h.b.shell.caret);
    h.type("123456789");
    TEST_ASSERT(h.click("field_remote_pw") && !h.b.shell.caret);
}

void testDeskpalCheck();   // deskpal_check_tests.inc
void testDeskpalMix();     // deskpal_mix_tests.inc

void testDeskpal() {
    testDeskpalCheck();
    testDeskpalMix();
    testDeskpalPlace();
    testDeskpalPicture();
    testDeskpalPlusOff();
    testDeskpalButtons();
    testDeskpalGreeting();
    testDeskpalTalks();
    testDeskpalKeys();
    testDeskpalMenus();
    testDeskpalBox();
    testDeskpalFromHelp();
    testDeskpalVisitor();
    testDeskpalSettingsNarrow();
    testDeskpalDetailsAfterTaskManager();
    testDeskpalTourWithAi();
    testDeskpalSnapshots();
    testDeskpalLooks();
    testDeskpalAutoScreen();
    testDeskpalLargeView();
    testDeskpalBoxOwnPictures();
    testDeskpalQueue();
    testDeskpalBoxNextQuestions();
    testDeskpalBoxModelEffort();
    testDeskpalBoxOneAi();
    testDeskpalCrossedOffQueue();
    testDeskpalChangeAiSaysChat();
    testDeskpalBoxSumUp();
    testDeskpalBoxDeferredWidth();
    testDeskpalBoxSnapshotsAndFits();
    testDeskpalAsyncNoWait();
    testDeskpalSendPackingNeverLost();
    testDeskpalPointOverlay();
    testDeskpalMarkSpot();
    testDeskpalSpotShown();
    testDeskpalSpotComesBack();
    testDeskpalPanelEdgeDrag();
    testDeskpalPlanRing();
    testDeskpalDictationGate();
    testDeskpalMicButton();
    testDeskpalDictatedLines();
    testDeskpalSpeechNotes();
    testDeskpalSpeakInCall();
    testDeskpalSpeakHelp();
    testDeskpalCaret();
}
