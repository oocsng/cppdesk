// "Find in CppDesk": the search, the Help panel, and every place it can show.
#include "../src/ui/help_places.hpp"
#include "fake_ai_service.hpp"

namespace {

const char* const kHelpPrompt = "What are you looking for?";
const char* const kHelpNothing = "Nothing found. Try another word, read the guide or ask Deskpal.";

void helpOpen(UiBench& b, const std::string& typed = "") {
    b.app->openHelp();
    b.settle();
    if (!typed.empty()) b.app->onText(typed);
    b.settle();
}

bool placeShown(UiBench& b) { return b.app->tourTarget().width() > 0.0f; }

void testHelpSearch() {
    const struct { const char* typed; const char* first; } cases[] = {
        { "send a file", "send_file" }, { "sned file", "send_file" }, { "transfer", "send_file" }, { "SEND FILES", "send_file" },
        { "password", "password" }, { "passwrod", "password" }, { "dark", "theme" }, { "slow picture", "quality" },
        { "two factor", "two_factor" }, { "2fa", "two_factor" }, { "sound", "volume" }, { "how do I connect to my laptop?", "connect" },
        { "text is too small", "text_size" }, { "sen", "send_file" }, { "other screen", "monitors" }, { "chat", "chat" },
        // Trouble, in the words people have for it
        { "no sound", "volume" }, { "audio not working", "volume" }, { "black screen", "graphics" }, { "screen is black", "graphics" },
        { "delete a computer", "rename" }, { "remove a computer", "rename" }, { "delete history", "clear_history" }, { "cant connect", "connect" }, { "can't connect", "connect" },
        { "where is my id", "my_id" }, { "share a file", "send_file" }, { "change my name", "profile" }, { "not working", "test_connection" },
        { "help", "tutorial" }, { "bigger", "text_size" }, { "laggy", "quality" }, { "lagging", "quality" },
        { "exit", "end" }, { "logout", "end" }, { "log out", "end" }, { "sync", "sync" }, { "shared folder", "sync_folder" }, { "tray", "tray" }, { "api key", "ai_helper" }, { "claude", "ai_helper" },
        { "ask ai", "ask_ai" }, { "deskpal", "ask_ai" }, { "explain an error", "ask_ai" }, { "ask about the other computer", "ask_ai" } };
    for (const auto& c : cases) {
        const auto found = findPlaces(c.typed);
        const bool right = !found.empty() && found.front()->id == c.first;
        if (!right) std::cout << "  \"" << c.typed << "\" finds " << (found.empty() ? "nothing" : found.front()->id) << std::endl;
        TEST_ASSERT(right && found.size() <= 6);
    }
    for (const char* nonsense : { "", "   ", "?!", "qwxzv", "blorptastic", "\xE6\x97\xA5\xE6\x9C\xAC" }) TEST_ASSERT(findPlaces(nonsense).empty());

    auto finds = [](const char* typed, const char* id) {
        const auto found = findPlaces(typed);
        return std::any_of(found.begin(), found.end(), [&](const HelpPlace* p) { return p->id == id; });
    };
    for (const char* trouble : { "no sound", "mouse not working", "audio not working" }) TEST_ASSERT(!finds(trouble, "notes"));
    TEST_ASSERT(!finds("mouse not working", "notifications") && finds("mouse not working", "view_only") && finds("cant connect", "test_connection"));
    TEST_ASSERT(findPlaces("send a file").size() >= 3);
    for (const HelpPlace* p : findPlaces("send a file")) TEST_ASSERT(p->id != "record");   // "film" is only nearly "file"

    TEST_ASSERT(helpPlaces().size() >= 40);
    std::set<std::string> ids, titles;
    for (const HelpPlace& p : helpPlaces()) {
        TEST_ASSERT(ids.insert(p.id).second && titles.insert(p.title).second && !p.how.empty() && !p.regions.empty());
        const auto found = findPlaces(p.title);   // its own name finds it
        TEST_ASSERT(!found.empty() && found.front() == &p);
    }
}

void testHelpPanel() {
    UiBench b(5501, "home_desks");
    TEST_ASSERT(b.click("user_panel") && drawsText(b.settle(), "Help") && b.click("user_help"));
    std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, kHelpPrompt) && drawsText(ops, "Read the guide") && b.shell.openedUrls.empty() && b.app->isTextInputFocused());
    TEST_ASSERT(!drawsText(ops, kHelpNothing) && !drawsText(ops, "Show me"));

    b.app->onText("send a file");
    ops = b.settle();
    const HelpPlace& first = *findPlaces("send a file").front();
    TEST_ASSERT(drawsText(ops, first.title) && drawsText(ops, first.how) && b.has("help_show_send_file"));
    b.app->onText("\x01");
    b.app->onText("qwxzv");
    ops = b.settle();
    TEST_ASSERT(drawsText(ops, kHelpNothing) && !drawsText(ops, "Show me"));
    TEST_ASSERT(b.shell.openedUrls.empty());
    TEST_ASSERT(b.click("help_guide") && b.shell.openedUrls.size() == 1 && !drawsText(b.settle(), kHelpPrompt));

    // It starts empty each time, and closes with its cross, beside it, and with Esc
    for (int way = 0; way < 4; ++way) {
        helpOpen(b);
        TEST_ASSERT(drawsText(b.settle(), kHelpPrompt));
        b.app->onText("dark");
        if (way == 0) TEST_ASSERT(b.click("help_close"));
        else if (way == 1) TEST_ASSERT((b.app->onMouseButton(MouseButtonId::Left, true, 20.0f, 400.0f), true));
        else tourKey(b, way == 2 ? VK_ESCAPE : VK_F1);
        ops = b.settle();
        TEST_ASSERT(!drawsText(ops, "Read the guide") && !b.has("help_close") && b.app->activeTabForTest() == ActiveTab::Dashboard);
        b.app->onMouseButton(MouseButtonId::Left, false, 20.0f, 400.0f);
    }
    TEST_ASSERT(b.shell.openedUrls.size() == 1);
}

void testHelpKeys() {
    UiBench b(5502, "dashboard_light");
    for (int held = 0; held < 3; ++held) b.app->onKey(KeyEvent{ VK_F1, 0, true, false });   // held, it opens once
    b.app->onKey(KeyEvent{ VK_F1, 0, false, false });
    TEST_ASSERT(drawsText(b.settle(), "Read the guide"));
    b.app->onText("sound");
    b.settle();
    const auto found = findPlaces("sound");
    TEST_ASSERT(found.size() >= 2);
    tourKey(b, VK_DOWN);
    tourKey(b, VK_UP);
    tourKey(b, VK_UP);   // not before the first
    tourKey(b, VK_TAB);
    for (int held = 0; held < 3; ++held) {   // held, Enter must not press Done as well
        b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
        b.app->onText("\r");
        b.settle();
    }
    TEST_ASSERT(placeShown(b) && drawsText(b.settle(), found[1]->title) && drawsText(b.settle(), "Done"));
    b.app->onKey(KeyEvent{ VK_RETURN, 0, false, false });
    tourKey(b, VK_RETURN);
    TEST_ASSERT(!placeShown(b) && !drawsText(b.settle(), "Done"));

    helpOpen(b, "sound");   // the guide comes after the last one, and "Ask Deskpal" after the guide
    for (int i = 0; i < 10; ++i) tourKey(b, VK_DOWN);
    tourKey(b, VK_UP);
    tourKey(b, VK_RETURN);
    TEST_ASSERT(b.shell.openedUrls.size() == 1 && !placeShown(b));

    // The keys of the app under it do nothing
    b.settle();
    helpOpen(b);
    const ActiveTab tab = b.app->activeTabForTest();
    b.shell.held = { VK_CONTROL, VK_SHIFT };
    tourKey(b, 'P');
    tourKey(b, 'M');
    b.shell.held = { VK_CONTROL };
    tourKey(b, '4');
    b.shell.held.clear();
    tourKey(b, VK_F11);
    TEST_ASSERT(drawsText(b.settle(), kHelpPrompt) && !b.net->isAudioMuted() && !b.shell.fullscreen && b.app->activeTabForTest() == tab);
}

// The words of a result are on one line and end before its button; the panel is inside the smallest window
void testHelpPanelFits() {
    UiBench b(5503, "session_view");   // the places of a session's panel are offered only there
    auto ai = std::make_unique<FakeAiService>();
    ai->setups[0].saved = ai->setups[1].saved = true;   // the panel's controls are offered only where somebody answers
    b.app->setAiService(std::move(ai));
    WideCanvas wide;
    b.w = 900.0f;
    b.h = 600.0f;
    for (const HelpPlace& p : helpPlaces()) {
        b.app->openHelp();
        b.app->onText(p.title);
        b.settle();
        const auto row = b.app->regionRect("help_show_" + p.id);
        TEST_ASSERT(row && row->left > 0.0f && row->bottom < b.h - 40.0f);
        if (!row) continue;
        const float room = row->left - (b.w - 600.0f) * 0.5f - 36.0f - 12.0f;
        const bool fits = wide.measureTextWidth(p.how, ui::FontRole::Small) <= room && wide.measureTextWidth(p.title, ui::FontRole::BodyBold) <= room;
        if (!fits) std::cout << "  too long: " << p.id << std::endl;
        TEST_ASSERT(fits);
        tourKey(b, VK_ESCAPE);
        b.settle();
    }
}

// The guard against renamed controls: every place still finds every one of its regions, whole and beside the box
void testHelpPlacesFound() {
    WideCanvas wide;
    for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 1280.0f, 800.0f }, { 2560.0f, 1400.0f } }) {
        for (uint8_t text : { uint8_t(1), uint8_t(3) }) {
            for (const HelpPlace& p : helpPlaces()) {
                const bool live = p.inSession && p.group == "Deskpal";   // a control of the panel in a session: there is no drawing of it
                UiBench b(5504, live ? "session_view" : "dashboard_light");
                tourSettings(b.id, [&](AppSettings& s) { s.textSize = text; });
                auto ai = std::make_unique<FakeAiService>();
                ai->setups[0].saved = ai->setups[1].saved = true;   // the panel's controls are there only where somebody answers
                b.app->setAiService(std::move(ai));
                b.app->showPlace(p.id);
                ui::RecordingCanvas& canvas = text == 3 ? wide : b.rc;
                for (int f = 0; f < 90; ++f) b.app->render(canvas, w, h, 1.0 / 60.0);
                const std::string ops = canvas.serialize();
                bool ok = drawsText(ops, p.title) && drawsText(ops, (p.inSession && !live ? "Connect first. " : "") + p.how) && drawsText(ops, "Done") && !b.has("tour_back") && !b.has("tour_skip") && !tourShown(ops);
                for (const std::string& id : p.regions) {
                    if (id == "home_list") continue;
                    if (id == "deskpal_edge") continue;   // a thin line: the lit box below is what is seen
                    const auto& all = b.app->regionsForTest();
                    ok = ok && std::any_of(all.begin(), all.end(), [&](const ClickRegion& c) {
                        return c.id == id && c.rect.width() > 10.0f && c.rect.height() > 10.0f && c.rect.left >= 0.0f && c.rect.top >= 0.0f && c.rect.right <= w && c.rect.bottom <= h;
                    });
                }
                const UiRect lit = b.app->tourTarget(), box = b.app->tourBoxForTest();
                ok = ok && lit.width() > (p.id == "panel_width" ? 15.0f : 20.0f) && lit.height() > 10.0f && lit.left >= 0.0f && lit.top >= 0.0f && lit.right <= w && lit.bottom <= h;
                ok = ok && box.left >= 8.0f && box.top >= 8.0f && box.right <= w - 8.0f && box.bottom <= h - 8.0f && !overlaps(box, lit);
                if (!ok) std::cout << "  place not found: " << p.id << " at " << w << "x" << h << std::endl;
                TEST_ASSERT(ok);
            }
        }
    }
}

// What is new in Deskpal is found, is offered only where its control is, and the old words still find Deskpal
void testHelpDeskpalPlaces() {
    const auto finds = [](const char* typed, const char* id) {
        const auto found = findPlaces(typed);
        return std::any_of(found.begin(), found.end(), [&](const HelpPlace* p) { return p->id == id; });
    };
    const struct { const char* typed; const char* id; } cases[] = {
        { "paste a picture", "own_picture" }, { "picture from my pc", "own_picture" }, { "attach a file", "own_picture" }, { "add a pdf", "own_picture" }, { "word document", "own_picture" }, { "hide a part", "hide_part" }, { "mark a spot", "hide_part" },
        { "queue", "queue" }, { "send now", "queue" }, { "change ai", "change_ai" }, { "sum up", "change_ai" }, { "new chat", "change_ai" },
        { "point", "point" }, { "wider", "panel_width" }, { "speak", "speak" } };
    for (const auto& c : cases) {
        const bool right = finds(c.typed, c.id);
        if (!right) std::cout << "  \"" << c.typed << "\" does not find " << c.id << std::endl;
        TEST_ASSERT(right);
    }
    for (const char* word : { "ask", "ai", "assistant", "chatgpt", "claude" }) TEST_ASSERT(finds(word, "ai_helper") || finds(word, "ask_ai"));

    const auto offers = [](UiBench& b, const char* typed, const char* id) {
        helpOpen(b, typed);
        const bool has = b.has(std::string("help_show_") + id);
        tourKey(b, VK_ESCAPE);
        b.settle();
        return has;
    };
    for (const bool set : { false, true }) {
        for (const char* state : { "dashboard_light", "session_view" }) {
            UiBench b(5520, state);
            auto ai = std::make_unique<FakeAiService>();
            ai->setups[0].saved = ai->setups[1].saved = set;
            b.app->setAiService(std::move(ai));
            b.settle();
            const bool live = state == std::string("session_view");
            TEST_ASSERT(offers(b, "paste a picture", "own_picture") == set && offers(b, "queue", "queue") == set && offers(b, "change ai", "change_ai") == set);
            TEST_ASSERT(offers(b, "hide a part", "hide_part") == (set && live) && offers(b, "point", "point") == (set && live));
            TEST_ASSERT(offers(b, "wider", "panel_width"));   // the panel is there without an AI
        }
    }
    {   // without a service there is no panel
        UiBench b(5521, "dashboard_light");
        TEST_ASSERT(!offers(b, "wider", "panel_width") && !offers(b, "queue", "queue"));
    }
    {   // crossed off, the small picture is gone, and nothing is there to light
        UiBench b(5522, "session_view");
        auto ai = std::make_unique<FakeAiService>();
        ai->setups[0].saved = true;
        b.app->setAiService(std::move(ai));
        b.settle();
        TEST_ASSERT(b.click("sess_deskpal"));
        b.settle();
        TEST_ASSERT(b.click("ask_drop_picture"));
        b.settle();
        TEST_ASSERT(!offers(b, "hide a part", "hide_part"));
    }
}

// Done leaves the view where it is; the sample of a session goes, a real one stays
void testHelpStaysThere() {
    {
        UiBench b(5505, "sidebar_collapsed");
        b.app->showPlace("theme");
        b.settle();
        TEST_ASSERT(b.click("tour_next") && !placeShown(b));
        b.settle();
        TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings && b.has("sett_theme_dark") && b.id.settings().sidebarCollapsed);
        b.app->showPlace("password");   // in the sidebar, which has to be there
        b.settle();
        TEST_ASSERT(b.click("tour_next"));
        b.settle();
        TEST_ASSERT(b.has("btn_set_local_pass"));
        b.app->showPlace("send_file");
        b.settle();
        TEST_ASSERT(b.click("tour_next"));
        b.settle();
        TEST_ASSERT(b.has("drawer_send_file") && !b.has("btn_set_local_pass"));
        b.app->showPlace("no such place");
        TEST_ASSERT(!placeShown(b) && b.has("drawer_send_file"));
    }
    {   // no session: the sample, and then the page from before
        UiBench b(5505, "settings_appearance");
        b.app->showPlace("screenshot");
        TEST_ASSERT(drawsText(b.settle(), "Sample computer") && !b.has("sess_screenshot") && b.click("tour_next"));
        const std::string ops = b.settle();
        TEST_ASSERT(!drawsText(ops, "Sample computer") && b.app->activeTabForTest() == ActiveTab::Settings && b.app->sessionTabsForTest().tabCount() == 0);
    }
    {   // a session is open: the real one, with its menu left open, also out of full screen
        for (const char* state : { "session_view", "session_fullscreen" }) {
            UiBench b(5505, state);
            b.app->showPlace("screenshot");
            const std::string ops = b.settle();
            TEST_ASSERT(!drawsText(ops, "Sample computer") && b.app->activeTabForTest() == ActiveTab::RemoteSession && placeShown(b));
            TEST_ASSERT(b.click("tour_next"));
            b.settle();
            TEST_ASSERT(b.has("sess_screenshot") && b.app->sessionTabsForTest().tabCount() == 1);
        }
    }
}

// The person clicks the lit control themselves, also without Done first; the rest of the window is out of reach
void testHelpClickThrough() {
    UiBench b(5506, "dashboard_light");
    b.app->showPlace("theme");
    b.settle();
    TEST_ASSERT(!b.click("sett_text_Large") && !b.click("side_back") && placeShown(b));
    b.moveTo(300.0f, 20.0f);
    b.frame();
    TEST_ASSERT(b.app->cursorShape() == ui::CursorShape::Arrow);
    TEST_ASSERT(b.click("sett_theme_dark") && b.id.settings().darkTheme && !placeShown(b));
    b.settle();
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings);

    b.app->showPlace("end");   // a drawing: nothing behind it
    b.settle();
    TEST_ASSERT(!b.has("sess_disconnect") && placeShown(b));
}

// Something that needs an answer comes first; a session in either direction does not end it
void testHelpWaits() {
    UiBench b(5507, "dashboard_light");
    helpOpen(b, "dark");
    b.app->askToConnect("123456789");
    std::string ops = b.frame();
    TEST_ASSERT(!drawsText(ops, "Read the guide") && drawsText(b.settle(), "Connect to 123 456 789?") && b.has("link_connect_cancel"));
    b.app->openHelp();
    b.app->showPlace("theme");
    tourKey(b, VK_F1);
    TEST_ASSERT(!drawsText(b.settle(), "Read the guide") && !placeShown(b) && b.app->activeTabForTest() == ActiveTab::Dashboard);
    b.click("link_connect_cancel");
    b.settle();
    b.app->showPlace("theme");
    b.settle();
    b.app->askToConnect("123456789");
    b.frame();
    TEST_ASSERT(!placeShown(b) && drawsText(b.settle(), "Connect to 123 456 789?"));
    b.click("link_connect_cancel");
    b.settle();

    b.app->showGuestForTest("Dana");
    helpOpen(b, "dark");
    TEST_ASSERT(b.click("help_show_theme"));
    b.settle();
    TEST_ASSERT(placeShown(b));
}

// What the box asks for works at the first try, with the box still there
void testHelpDoesWhatItSays() {
    {
        UiBench b(5509, "home_desks");
        b.app->showPlace("rename");
        b.settle();
        const UiRect list = b.app->tourTarget();
        b.app->onMouseButton(MouseButtonId::Right, true, list.centerX(), list.top + 34.0f);
        b.app->onMouseButton(MouseButtonId::Right, false, list.centerX(), list.top + 34.0f);
        b.settle();
        TEST_ASSERT(b.has("home_menu_edit") && !placeShown(b));
    }
    UiBench b(5509, "dashboard_light");
    b.app->showPlace("send_file");
    b.settle();
    b.app->onFilesDropped({ "C:/nothing.txt" }, 900.0f, 300.0f);
    TEST_ASSERT(drawsText(b.settle(), "Connect to a remote desk first") && !placeShown(b) && b.has("drawer_send_file"));
    UiBench sample(5510, "dashboard_light");   // nobody to send it to
    sample.app->showPlace("chat");
    sample.settle();
    sample.app->onFilesDropped({ "C:/nothing.txt" }, 600.0f, 300.0f);
    TEST_ASSERT(!drawsText(sample.settle(), "Connect to a remote desk first") && placeShown(sample));
}

// Somebody who only asked for help never loses a recording or a group by it
void testHelpEndsNothing() {
    const struct { const char* state; const char* why; ActiveTab tab; const char* here; } cases[] = {
        { "session_busy", "Showing it would end your recording.", ActiveTab::RemoteSession, "screenshot" },
        { "fleet_grid", "Showing it would close the group.", ActiveTab::Fleet, "send_file" } };
    for (const auto& c : cases) {
        UiBench b(5511, c.state);
        for (const char* away : { "theme", "connect" }) {
            helpOpen(b, findPlaces(away).front()->title);
            const std::string ops = b.settle();
            TEST_ASSERT(drawsText(ops, c.why) && !b.has(std::string("help_show_") + away));
            tourKey(b, VK_RETURN);
            b.app->showPlace(away);
            TEST_ASSERT(drawsText(b.settle(), kHelpPrompt) || drawsText(b.settle(), "Read the guide"));
            TEST_ASSERT(!placeShown(b) && b.app->activeTabForTest() == c.tab);
            tourKey(b, VK_ESCAPE);
            b.settle();
        }
        helpOpen(b, findPlaces(c.here).front()->title);
        TEST_ASSERT(b.click("help_show_" + std::string(c.here)));
        b.settle();
        TEST_ASSERT(placeShown(b) && b.app->activeTabForTest() == c.tab && b.click("tour_next"));
        b.settle();
        helpOpen(b, "dark");
        TEST_ASSERT(drawsText(b.settle(), c.why));   // it is still there
    }
}

// In a real session, whose other computer has one screen and cannot be covered: every place is lit, or says why not
void testHelpInRealSession() {
    UiSession s(5512, false);
    auto ai = std::make_unique<FakeAiService>();
    ai->setups[0].saved = true;
    s.b.app->setAiService(std::move(ai));
    for (const HelpPlace& p : helpPlaces()) {
        if (!p.inSession && p.id != "tutorial") continue;
        s.b.app->showPlace(p.id);
        const std::string ops = s.b.settle();
        const bool missing = p.id == "monitors" || p.id == "hide_screen" || p.id == "tutorial";
        const bool ok = placeShown(s.b) != missing && drawsText(ops, missing ? p.how + " Not available right now." : p.how) && !drawsText(ops, "Sample computer");
        if (!ok) std::cout << "  in a session: " << p.id << std::endl;
        TEST_ASSERT(ok);
        TEST_ASSERT(s.b.click("tour_next"));
        TEST_ASSERT(drawsText(s.b.frame(), missing ? p.how + " Not available right now." : p.how));   // the words stay while it fades
        s.b.settle();
    }
}

// The window still moves by its top edge, and Ctrl+Alt+F1 is not for this app
void testHelpWindowAndKeys() {
    UiBench b(5513, "dashboard_light");
    b.app->showPlace("theme");
    b.settle();
    TEST_ASSERT(b.app->windowAreaAt(600.0f, 10.0f) == ui::WindowArea::Caption);
    tourKey(b, VK_ESCAPE);
    b.settle();
    b.shell.held = { VK_CONTROL, VK_MENU };
    tourKey(b, VK_F1);
    TEST_ASSERT(!drawsText(b.settle(), "Read the guide"));
}

// With Reduce motion the panel and the box are simply there
void testHelpReducedMotion() {
    UiBench b(5508, "dashboard_light");
    tourSettings(b.id, [](AppSettings& s) { s.reduceMotion = 1; });
    b.settle();
    b.app->openHelp();
    b.frame();
    TEST_ASSERT(b.frame().find("setTransform 0.9") == std::string::npos);
    b.app->onText("dark");
    b.frame();
    const auto row = b.app->regionRect("help_show_theme");
    TEST_ASSERT(row.has_value());
    b.settle();
    TEST_ASSERT(row && b.app->regionRect("help_show_theme") && std::fabs(b.app->regionRect("help_show_theme")->top - row->top) < 0.5f);
}

} // namespace

void testAskAiHelp() {
    std::cout << "[ASK] Find in CppDesk: search, the Help panel, showing a place..." << std::endl;
    testHelpSearch();
    testHelpPanel();
    testHelpKeys();
    testHelpPanelFits();
    testHelpPlacesFound();
    testHelpDeskpalPlaces();
    testHelpStaysThere();
    testHelpClickThrough();
    testHelpWaits();
    testHelpDoesWhatItSays();
    testHelpEndsNothing();
    testHelpInRealSession();
    testHelpWindowAndKeys();
    testHelpReducedMotion();
}
