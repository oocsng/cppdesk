// Small conveniences on Home and in general: keys, copying the ID, the desk dialog, word delete and toasts.
namespace {

void qolKey(UiBench& b, uint16_t vk, std::set<uint16_t> with = {}) {
    b.shell.held = std::move(with);
    b.app->onKey(KeyEvent{ vk, 0, true, false });
    b.app->onKey(KeyEvent{ vk, 0, false, false });
    b.shell.held.clear();
}

size_t qolDesks(UiBench& b) { return b.id.recentSessions().size(); }

std::string qolAlias(UiBench& b, uint64_t desk) {
    for (const auto& e : b.id.recentSessions()) if (e.deskId == desk) return e.alias;
    return "(none)";
}

RecentSessionEntry qolEntry(UiBench& b, uint64_t desk) {
    for (const auto& e : b.id.recentSessions()) if (e.deskId == desk) return e;
    return {};
}

constexpr uint64_t kQolNearby = 555000111;

// A desk seen on this network, not saved
void qolNearby(UiBench& b, const std::string& hostname = "NEW-PC") {
    DiscoveredPeer peer;
    peer.deskId = kQolNearby;
    peer.hostname = hostname;
    peer.ip = "192.0.2.7";
    peer.port = 50990;
    b.net->injectDiscoveredPeerForTest(peer);
    b.settle();
}

// While it lives, copying does not touch what the user has on the clipboard; outside Windows only text can be put back
struct QolClipboard {
#if defined(_WIN32)
    PrivateClipboard own;
    const bool ready = true;
#else
    const std::string was = ClipboardManager::getClipboardUtf8();
    const bool ready = ClipboardManager::setClipboardUtf8(was);   // no display, no clipboard
    ~QolClipboard() { ClipboardManager::setClipboardUtf8(was); }
#endif
};

void testQolCopy() {
    const QolClipboard clipboard;
    UiBench b(5501, "home_desks");
    const std::string id = CryptoUtils::formatDeskId(b.id.recentSessions().front().deskId);
    TEST_ASSERT(b.click("home_row_0", MouseButtonId::Right));
    b.settle();
    TEST_ASSERT(b.has("home_menu_copy"));
    if (clipboard.ready) {
        b.click("home_menu_copy");
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == id && drawsText(b.settle(), "Desk ID copied"));
    } else {
        qolKey(b, VK_ESCAPE);
    }

    b.id.setUnattendedPassword("hunter2-secret");
    b.settle();
    TEST_ASSERT(b.click("desk_block"));
    b.settle();
    TEST_ASSERT(b.has("btn_copy_both"));
    if (clipboard.ready) {
        b.click("btn_copy_both");
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == "Desk ID: " + b.id.formattedDeskId() + "\nSession code: " + b.id.sessionCode() &&
                    drawsText(b.settle(), "Desk ID and code copied"));
    }
    // The smallest window still holds the panel with everything in it open
    b.h = 600.0f;
    b.w = 900.0f;
    b.settle();
    TEST_ASSERT(b.click("btn_set_local_pass"));
    b.settle();
    const auto panel = b.app->regionRect("btn_copy_id");
    TEST_ASSERT(panel && panel->top > 0.0f && b.has("btn_save_local_pass"));
}

void testQolHomeKeys() {
    UiBench b(5502, "home_desks");
    const uint64_t first = b.id.recentSessions().front().deskId;
    const size_t all = qolDesks(b);
    // Nothing selected: neither key does anything
    qolKey(b, VK_DELETE);
    qolKey(b, 0x71);
    b.settle();
    TEST_ASSERT(qolDesks(b) == all && !b.has("field_edit_alias"));

    TEST_ASSERT(b.click("home_row_0"));
    b.settle();
    b.app->onText("o");   // text in the search box: Delete is not about the desk
    b.settle();
    qolKey(b, VK_DELETE);
    TEST_ASSERT(qolDesks(b) == all);
    b.app->onText("\b");
    b.settle();
    TEST_ASSERT(b.click("home_more"));
    b.settle();
    qolKey(b, VK_DELETE);   // a menu is open
    TEST_ASSERT(qolDesks(b) == all);
    qolKey(b, VK_ESCAPE);
    b.settle();
    qolKey(b, 0x71);
    qolKey(b, VK_DELETE);   // the dialog is open, though not drawn yet
    TEST_ASSERT(qolDesks(b) == all);
    b.settle();
    TEST_ASSERT(b.has("field_edit_alias"));
    qolKey(b, VK_ESCAPE);
    b.settle();

    b.shell.clock += 1000;   // a second click, not a double one
    TEST_ASSERT(b.click("home_row_0"));
    b.settle();
    TEST_ASSERT(b.click("field_remote_pw"));
    b.app->onText("pw");   // text in the password box
    b.settle();
    qolKey(b, VK_DELETE);
    TEST_ASSERT(qolDesks(b) == all);
    b.app->onText("\x01");
    b.settle();
    b.id.updateRecentSessionMetadata(first, "Office", "Work", "second floor");
    b.settle();
    const RecentSessionEntry before = qolEntry(b, first);
    TEST_ASSERT(before.isFavorite);
    qolKey(b, VK_DELETE);
    qolKey(b, VK_DELETE);   // held: only the one desk
    b.settle();
    TEST_ASSERT(qolDesks(b) == all - 1 && qolAlias(b, first) == "(none)");
    // Neither a click beside Undo nor F5 takes the way back away
    TEST_ASSERT(b.click("toast"));
    b.settle();
    qolKey(b, 0x74);
    TEST_ASSERT(drawsText(b.settle(), "Removed Office"));
    TEST_ASSERT(b.click("toast_action") && qolDesks(b) == all);
    const RecentSessionEntry back = qolEntry(b, first);
    TEST_ASSERT(back.alias == "Office" && back.tag == "Work" && back.notes == "second floor" && back.isFavorite && back.hostname == before.hostname);
    b.settle();

    qolKey(b, 0x74);
    TEST_ASSERT(drawsText(b.settle(), "Looking for desks on this network\xE2\x80\xA6"));

    qolKey(b, VK_ESCAPE);   // leaves the box
    b.app->onText("55");
    TEST_ASSERT(b.settle().find("|55\n") == std::string::npos);
    qolKey(b, 'F', { VK_CONTROL });
    b.app->onText("\x06" "55");   // Windows types character 6 for Ctrl+F
    TEST_ASSERT(b.settle().find("|55\n") != std::string::npos);

    UiBench s(5503, "settings_network");   // not on Home
    qolKey(s, 0x74);
    TEST_ASSERT(!drawsText(s.settle(), "Looking for desks on this network\xE2\x80\xA6"));
}

void testQolDeskDialog() {
    UiBench b(5504, "home_desks");
    const uint64_t first = b.id.recentSessions().front().deskId;
    auto entry = [&] {
        for (const auto& e : b.id.recentSessions()) if (e.deskId == first) return e;
        return RecentSessionEntry{};
    };
    TEST_ASSERT(b.click("home_row_0", MouseButtonId::Right));
    b.settle();
    TEST_ASSERT(b.click("home_menu_edit"));
    b.settle();
    b.app->onText(" 2");
    qolKey(b, VK_TAB);
    b.app->onText("\tX");
    qolKey(b, VK_TAB);
    b.app->onText("\tnote");
    qolKey(b, VK_TAB);
    b.app->onText("\t!");
    qolKey(b, VK_TAB, { VK_SHIFT });
    b.app->onText("\ts");
    b.settle();
    // Enter saves; while it stays down it does not connect to the selected desk
    b.shell.held = { VK_RETURN };
    for (int i = 0; i < 3; ++i) {
        b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
        b.app->onText("\r");
        b.settle();
    }
    b.shell.held.clear();
    b.app->onKey(KeyEvent{ VK_RETURN, 0, false, false });
    TEST_ASSERT(entry().alias == "Office 2!" && entry().tag == "WorkX" && entry().notes == "notes");
    TEST_ASSERT(!b.has("field_edit_alias") && b.app->activeTabForTest() == ActiveTab::Dashboard && b.app->sessionTabsForTest().tabCount() == 0);
    b.app->onText("77");   // typing goes to the search box again
    TEST_ASSERT(b.settle().find("|77\n") != std::string::npos);

    // A desk only seen on this network is kept once it has a name
    UiBench n(5505, "dashboard_light");
    qolNearby(n);
    TEST_ASSERT(n.click("home_row_0"));
    n.settle();
    qolKey(n, 0x71);
    n.settle();
    n.app->onText("Den\r");
    TEST_ASSERT(qolAlias(n, kQolNearby) == "Den");
}

// The selection stays on the desk when the list changes under it
void testQolSelection() {
    {   // naming a nearby desk moves it up
        UiBench b(5513, "home_desks");
        const size_t all = qolDesks(b);
        qolNearby(b);
        TEST_ASSERT(b.click("home_row_3"));
        b.settle();
        qolKey(b, 0x71);
        b.settle();
        b.app->onText("Den\r");
        b.settle();
        TEST_ASSERT(qolDesks(b) == all + 1 && qolAlias(b, kQolNearby) == "Den");
        qolKey(b, VK_DELETE);
        TEST_ASSERT(qolDesks(b) == all && qolAlias(b, kQolNearby) == "(none)");
    }
    {   // typing hides the selected desk: nothing is selected
        UiBench b(5514, "home_desks");
        TEST_ASSERT(b.click("home_row_0"));
        b.settle();
        b.app->onText("mum");
        TEST_ASSERT(b.settle().find("|Mum's laptop\n") != std::string::npos);
        qolKey(b, 0x71);
        b.settle();
        TEST_ASSERT(!b.has("field_edit_alias"));
    }
    for (const bool enter : { true, false }) {   // another desk moves up between the click and Enter, or a second click
        UiBench b(5515, "home_desks");
        AppSettings s = b.id.settings();
        s.relayServer = "127.0.0.1:9";
        b.id.updateSettings(s);
        const uint64_t build = b.id.recentSessions()[1].deskId, mum = b.id.recentSessions()[2].deskId;
        TEST_ASSERT(b.click("home_row_1"));
        b.settle();
        b.id.addOrUpdateRecentSession(mum, "mums-laptop", "");
        b.settle();
        const auto& tabs = b.app->sessionTabsForTest();
        if (enter) {
            b.app->onText("\r");
            TEST_ASSERT(tabs.tabCount() == 1 && tabs.tabs().front().targetInput == CryptoUtils::formatDeskId(build));
        } else {
            TEST_ASSERT(b.click("home_row_1") && tabs.tabCount() == 0);
            b.settle();
            TEST_ASSERT(b.click("home_row_1") && tabs.tabCount() == 1);   // a real double click still connects
        }
        b.net->disconnectViewer();
    }
}

// "Desk saved" is true, and no other desk pays for it
void testQolDeskSaved() {
    {   // the nearby desk leaves the list while its name is typed
        UiBench b(5516, "home_desks");
        qolNearby(b);
        b.app->onText("new-pc");
        b.settle();
        TEST_ASSERT(b.click("home_row_0"));
        b.settle();
        qolKey(b, 0x71);
        qolNearby(b, "OTHER");   // the search no longer finds it
        TEST_ASSERT(!b.has("home_row_0"));
        b.app->onText("Den\r");
        TEST_ASSERT(qolAlias(b, kQolNearby) == "Den" && qolEntry(b, kQolNearby).hostname == "NEW-PC");
    }
    {   // a saved desk is dropped while its dialog is open
        UiBench b(5517, "home_desks");
        const uint64_t first = b.id.recentSessions().front().deskId;
        TEST_ASSERT(b.click("home_row_0"));
        b.settle();
        qolKey(b, 0x71);
        b.id.removeRecentSession(first);
        b.settle();
        b.app->onText(" 2\r");
        TEST_ASSERT(qolAlias(b, first) == "Office 2" && qolEntry(b, first).tag == "Work");
    }
    for (const bool favorite : { false, true }) {   // a saved desk once had the address the nearby one has now
        UiBench b(5518, "dashboard_light");
        b.id.addOrUpdateRecentSession(555000222, "OLD-PC", "192.0.2.7:50990", "Old", "", "keep me");
        qolNearby(b);
        TEST_ASSERT(b.click("home_row_1", MouseButtonId::Right));
        b.settle();
        TEST_ASSERT(b.click(favorite ? "home_menu_fav" : "home_menu_edit"));
        b.settle();
        if (!favorite) b.app->onText("Den\r");
        TEST_ASSERT(qolDesks(b) == 2 && qolEntry(b, 555000222).notes == "keep me" && qolEntry(b, kQolNearby).notes.empty());
        TEST_ASSERT(favorite ? qolEntry(b, kQolNearby).isFavorite : qolAlias(b, kQolNearby) == "Den");
    }
}

void testQolWordDelete() {
    UiBench b(5506, "home_desks");
    auto after = [&](const std::string& typed) {
        b.app->onText("\x01" + typed);
        b.app->onText("\x7f");
        b.app->onText("|");   // marks the end, so an empty box shows too
        const std::string ops = b.settle();
        const size_t end = ops.find("|\n");
        const size_t line = ops.rfind('\n', end) + 1;
        return end == std::string::npos ? "(none)" : ops.substr(ops.find('|', line) + 1, end - ops.find('|', line) - 1);
    };
    TEST_ASSERT(after("office pc") == "office ");
    TEST_ASSERT(after("office pc  ") == "office ");
    TEST_ASSERT(after("C:\\Users\\sam") == "C:\\Users\\");
    TEST_ASSERT(after("caf\xC3\xA9 \xC3\xA9t\xC3\xA9") == "caf\xC3\xA9 ");
    TEST_ASSERT(after("office") == "" && after("") == "");
    // A password box empties, so the dots do not show where its words end
    b.app->onText("\x01");
    b.app->onText("x");
    b.settle();
    TEST_ASSERT(b.click("field_remote_pw"));
    b.app->onText("two words");
    TEST_ASSERT(b.settle().find("\xE2\x80\xA2") != std::string::npos);
    b.app->onText("\x7f");
    TEST_ASSERT(b.settle().find("\xE2\x80\xA2") == std::string::npos);
}

void testQolToasts() {
    const std::string looking = "Looking for desks on this network\xE2\x80\xA6";
    UiBench b(5507, "home_desks");
    qolKey(b, 0x74);
    TEST_ASSERT(drawsText(b.settle(), looking) && b.click("toast"));
    TEST_ASSERT(!drawsText(b.settle(), looking) && !b.has("toast"));
    qolKey(b, 0x74);
    b.settle();
    b.shell.clock += 2000;
    qolKey(b, 0x74);   // F5 held, or pressed again: its toast is still up, so nothing starts over
    b.shell.clock += 1500;
    TEST_ASSERT(!drawsText(b.settle(), looking));
    qolKey(b, 0x74);
    TEST_ASSERT(drawsText(b.settle(), looking));
    b.shell.clock += 3500;
    b.settle();

    TEST_ASSERT(b.click("desk_block"));
    b.settle();
    TEST_ASSERT(b.click("btn_set_local_pass"));
    b.settle();
    TEST_ASSERT(b.click("btn_save_local_pass"));
    b.settle();
    b.shell.clock += 4500;
    TEST_ASSERT(drawsText(b.settle(), "Enter a password first"));
    b.shell.clock += 1000;
    TEST_ASSERT(!drawsText(b.settle(), "Enter a password first"));
}

// Every row of the shortcuts window is inside it, and it is inside the smallest window (900 x 600)
void testQolShortcutsWindow() {
    UiBench b(5508, "dashboard_light");
    b.w = 900.0f;
    b.h = 600.0f;
    TEST_ASSERT(b.click("user_panel"));
    b.settle();
    TEST_ASSERT(b.click("user_shortcuts"));
    const std::string ops = b.settle();
    const auto close = b.app->regionRect("modal_sc_close");
    TEST_ASSERT(close && close->top >= 0.0f && close->right <= b.w);
    const struct { const char* key; const char* what; } rows[] = {
        { "F2", "Rename & tags" }, { "F5", "Look for desks on this network" },
        { "Ctrl + F", "Search" }, { "Ctrl + Backspace", "Delete the last word" },
        { "Space", "Play or pause a recording" }, { "Ctrl + Alt + S", "Screenshot" }, { "Ctrl + Alt + C", "Chat" } };
    for (const auto& r : rows) TEST_ASSERT(drawsText(ops, r.key) && drawsText(ops, r.what));
    TEST_ASSERT((drawsText(ops, "Delete") || drawsText(ops, "Fn + Delete")) && drawsText(ops, "Remove the selected desk"));   // the second on a Mac
    // From the title on, every text is on screen and fits its place
    std::istringstream in(ops.substr(std::min(ops.size(), ops.find("|Keyboard shortcuts\n"))));
    int seen = 0;
    for (std::string line; std::getline(in, line);) {
        float l = 0, t = 0, r = 0, bottom = 0;
        if (std::sscanf(line.c_str(), "drawText %f %f %f %f", &l, &t, &r, &bottom) != 4) continue;
        ++seen;
        const std::string text = line.substr(line.find('|') + 1);
        TEST_ASSERT(l >= 0.0f && t >= 0.0f && r <= b.w && bottom <= b.h);
        if (line.find(" Body ") != std::string::npos) TEST_ASSERT(b.rc.measureTextWidth(text, ui::FontRole::Body) <= r - l);
    }
    TEST_ASSERT(seen >= 38);
    std::string line;
    float lastRow = 0.0f, hint = 0.0f;   // the hint is below the longer column
    for (std::istringstream all(ops); std::getline(all, line);) {
        float l = 0, t = 0, r = 0, bottom = 0;
        if (std::sscanf(line.c_str(), "drawText %f %f %f %f", &l, &t, &r, &bottom) != 4) continue;
        if (line.ends_with("|Close a menu or leave full screen")) lastRow = bottom;
        if (line.ends_with("to show the session bar.")) hint = t;
    }
    TEST_ASSERT(lastRow > 0.0f && hint >= lastRow);
}

} // namespace

void testQolHome() {
    std::cout << "[QOL] Home keys, copying the ID, the desk dialog, word delete, toasts, shortcuts window..." << std::endl;
    testQolCopy();
    testQolHomeKeys();
    testQolDeskDialog();
    testQolSelection();
    testQolDeskSaved();
    testQolWordDelete();
    testQolToasts();
    testQolShortcutsWindow();
}
