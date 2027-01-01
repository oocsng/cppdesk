// The 1.1.0 look: colours and motion of the shared controls, the sidebar, and where every control went.
namespace {

struct UiBench {
    IdentityManager id;
    std::unique_ptr<NetworkEngine> net;
    FakeShell shell;
    std::unique_ptr<AppUi> app;
    ui::RecordingCanvas rc;
    float w = 1280.0f, h = 800.0f;

    explicit UiBench(uint64_t instance, const std::string& state = "") : id(instance) {
        std::error_code ec;
        std::filesystem::remove(id.configFilePath(), ec);
        id.loadOrCreate();
        net = std::make_unique<NetworkEngine>(id);
        app = std::make_unique<AppUi>(id, *net, shell, "");
        if (!state.empty()) app->applySnapshotState(state);
        settle();
    }
    ~UiBench() {
        app.reset();
        net.reset();
        std::error_code ec;
        std::filesystem::remove(id.configFilePath(), ec);
    }
    std::string frame(double dt = 1.0 / 60.0) {
        app->render(rc, w, h, dt);
        return rc.serialize();
    }
    std::string settle() {
        std::string ops;
        for (int i = 0; i < 90; ++i) ops = frame();
        return ops;
    }
    void moveTo(float x, float y) { app->onMouseMove(x, y); }
    bool click(const std::string& id_, MouseButtonId btn = MouseButtonId::Left) {
        const auto r = app->regionRect(id_);
        if (!r) return false;
        moveTo(r->centerX(), r->centerY());
        app->onMouseButton(btn, true, r->centerX(), r->centerY());
        app->onMouseButton(btn, false, r->centerX(), r->centerY());
        return true;
    }
    bool has(const std::string& id_) const { return app->regionRect(id_).has_value(); }
    bool openSettings() {   // through the user panel, bottom left
        if (!click("user_panel")) return false;
        settle();
        return click("user_settings");
    }
};

bool drawsText(const std::string& ops, const std::string& text) { return ops.find("|" + text + "\n") != std::string::npos; }

// The switch's knob: the last pure white rounded shape inside the row
std::optional<ui::Rect> knobIn(const std::string& ops, const UiRect& row) {
    std::optional<ui::Rect> knob;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        ui::Rect r{};
        if (line.find(" c1.00,1.00,1.00,1.00") == std::string::npos ||
            std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) != 4) continue;
        if (r.top >= row.top && r.bottom <= row.bottom && r.left > row.centerX() && r.right <= row.right) knob = r;
    }
    return knob;
}

void testUiSwitchGlides() {
    UiBench b(5001, "settings_permissions");
    const auto row = b.app->regionRect("sett_def_perm_clip");
    TEST_ASSERT(row.has_value());
    if (!row) return;
    auto centre = [&](const std::string& ops) {
        const auto k = knobIn(ops, *row);
        TEST_ASSERT(k.has_value());
        return k ? (k->left + k->right) * 0.5f : 0.0f;
    };
    const float from = centre(b.settle());
    TEST_ASSERT(b.click("sett_def_perm_clip"));
    // The app was still, so the first frame after the click comes late. It must start the move, not jump into it.
    float at = centre(b.frame(0.128));
    const float to = from < row->right - 20.0f ? from + 16.0f : from - 16.0f;
    TEST_ASSERT(std::fabs(at - from) < 0.10f * std::fabs(to - from));
    std::vector<float> path{ at };
    for (int i = 0; i < 60; ++i) path.push_back(centre(b.frame()));
    const float end = path.back(), travel = end - from;
    TEST_ASSERT(std::fabs(travel) > 10.0f);
    for (size_t i = 1; i < path.size(); ++i) TEST_ASSERT((path[i] - path[i - 1]) * travel >= -0.02f * std::fabs(travel));   // never back
    for (float x : path) TEST_ASSERT((x - end) * travel <= 0.02f * std::fabs(travel));                                       // never past
    const float mid = (path[6] - from) / travel;   // a tenth of a second in: still on its way, as on a Mac
    TEST_ASSERT(mid > 0.25f && mid < 0.80f);
    TEST_ASSERT(std::fabs(path[24] - end) < 0.6f);   // there within 0.4 s

    AppSettings s = b.id.settings();
    s.reduceMotion = 1;
    b.id.updateSettings(s);
    b.settle();
    TEST_ASSERT(b.click("sett_def_perm_clip"));
    TEST_ASSERT(std::fabs(centre(b.frame()) - from) < 0.6f);
}

void testUiSegmentSlides() {
    UiBench b(5002, "settings_appearance");
    // The raised pill under the chosen segment
    auto pill = [&](const std::string& ops) {
        const auto first = b.app->regionRect("sett_motion_System"), last = b.app->regionRect("sett_motion_Off");
        std::optional<ui::Rect> hit;
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            ui::Rect r{};
            if (!first || !last || std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) != 4) continue;
            if (std::fabs(r.top - first->top) < 0.6f && std::fabs(r.right - r.left - first->width()) < 1.0f &&
                line.find(" c1.00,1.00,1.00,1.00") != std::string::npos) hit = r;
        }
        return hit;
    };
    const auto a = pill(b.settle());
    TEST_ASSERT(a.has_value());
    TEST_ASSERT(b.click("sett_motion_Off"));
    b.frame(0.128);
    std::string ops;
    for (int i = 0; i < 5; ++i) ops = b.frame();
    const auto m = pill(ops), z = pill(b.settle());
    const auto target = b.app->regionRect("sett_motion_Off");
    TEST_ASSERT(m && z && target);
    if (a && m && z && target) {
        TEST_ASSERT(m->left > a->left + 4.0f && m->left < z->left - 4.0f);
        TEST_ASSERT(std::fabs(z->left - target->left) < 1.0f);
    }
}

// A menu that is fading away takes no more clicks
void testUiClosingMenuIsDead() {
    UiBench b(5033, "settings_display");
    TEST_ASSERT(b.click("sett_fps_menu"));
    b.settle();
    TEST_ASSERT(b.has("sett_fps_30"));
    b.app->onMouseButton(MouseButtonId::Left, true, 3.0f, 3.0f);   // beside the menu closes it
    b.app->onMouseButton(MouseButtonId::Left, false, 3.0f, 3.0f);
    const std::string ops = b.frame();
    TEST_ASSERT(drawsText(ops, "15 FPS") && !b.has("sett_fps_30") && b.has("sett_fps_menu"));
}

// The text size is saved and used at once, and resetting the settings puts it back
void testUiTextSize() {
    UiBench b(5032, "settings_appearance");
    TEST_ASSERT(b.click("sett_text_Largest"));
    TEST_ASSERT(b.id.settings().textSize == 3 && b.shell.textSizes == 1);
    b.settle();
    TEST_ASSERT(b.click("sett_text_Small"));
    TEST_ASSERT(b.id.settings().textSize == 0 && b.shell.textSizes == 2);
}

// A control without words shows its name after a short rest of the pointer, on every screen
void testUiHoverNames() {
    UiBench b(5003, "settings_permissions");
    const auto row = b.app->regionRect("sett_def_perm_input");
    TEST_ASSERT(row.has_value());
    if (!row) return;
    const std::string help = "Lets the other person use your mouse and keyboard.";
    auto tips = [&](const std::string& ops) { return ops.find(" Tooltip ") != std::string::npos && drawsText(ops, help); };
    b.moveTo(row->centerX(), row->centerY());
    std::string ops;
    for (int i = 0; i < 12; ++i) ops = b.frame();
    TEST_ASSERT(!tips(ops));
    ops = b.settle();
    TEST_ASSERT(tips(ops));
    b.moveTo(2.0f, 799.0f);
    TEST_ASSERT(!tips(b.settle()));

    // A row whose control has its own buttons explains itself on its name, and only there
    UiBench p(5003, "settings_display");
    const std::string about = "Finds this desk's public address.";
    p.app->applySnapshotState("settings_network");
    auto shown = [&](const std::string& ops) { return ops.find(" Tooltip ") != std::string::npos && drawsText(ops, about); };
    TEST_ASSERT(!shown(p.settle()));
    const auto stun = p.app->regionRect("field_stun_srv_sett");
    TEST_ASSERT(stun.has_value());
    if (!stun) return;
    p.moveTo(stun->left - 60.0f, stun->centerY());
    TEST_ASSERT(shown(p.settle()));
    p.moveTo(stun->centerX(), stun->centerY());
    TEST_ASSERT(!shown(p.settle()));
}

// The way out and the live microphone stay in view while someone is connected, however short or full the window is
void testUiSidebarKeepsTheGuest() {
    UiBench b(5004);
    b.w = 900.0f;
    b.h = 600.0f;
    b.app->applySnapshotState("dashboard_mic_on");
    for (uint64_t i = 0; i < 12; ++i) b.id.addOrUpdateRecentSession(555100000 + i, "pc", "", "Desk " + std::to_string(i), "Tag " + std::to_string(i));
    for (ActiveTab tab : { ActiveTab::Dashboard, ActiveTab::Settings }) {
        b.app->switchTabForTest(tab);
        const std::string ops = b.settle();
        TEST_ASSERT(drawsText(ops, "Dana") && drawsText(ops, "123 456 789"));
        TEST_ASSERT(ops.find("|Microphone is on") != std::string::npos);
        for (const char* c : { "perm_host_input", "perm_host_clip", "perm_host_file", "btn_disc_host" }) {
            const auto r = b.app->regionRect(c);
            TEST_ASSERT(r && r->top >= 0.0f && r->bottom <= b.h && r->right <= theme::sidebarWidth);
        }
    }
    // The list above gives way: it scrolls to its last row
    b.app->switchTabForTest(ActiveTab::Dashboard);
    b.settle();
    TEST_ASSERT(!b.has("side_files"));
    b.moveTo(100.0f, 110.0f);
    for (int i = 0; i < 12; ++i) b.app->onWheel(0.0f, -120.0f, 100.0f, 110.0f);
    b.settle();
    TEST_ASSERT(b.has("side_files") && b.has("btn_disc_host") && b.has("user_panel"));
}

void testUiSidebarNavigates() {
    UiBench b(5005, "home_desks");
    const auto fav = b.app->regionRect("side_desks_Favorites"), all = b.app->regionRect("side_desks_All");
    TEST_ASSERT(fav && all);
    if (!fav || !all) return;
    // The highlight slides from All to Favorites
    auto highlight = [&](const std::string& ops) {
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            ui::Rect r{};
            if (std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) == 4 &&
                line.find(" c0.92,0.92,0.93,1.00") != std::string::npos && r.left == all->left && r.right == all->right) return r.top;
        }
        return -1.0f;
    };
    TEST_ASSERT(std::fabs(highlight(b.frame()) - all->top) < 0.5f);
    TEST_ASSERT(b.click("side_desks_Favorites"));
    b.moveTo(700.0f, 700.0f);
    std::string ops;
    for (int i = 0; i < 5; ++i) ops = b.frame();
    TEST_ASSERT(highlight(ops) > all->top + 3.0f && highlight(ops) < fav->top - 3.0f);
    ops = b.settle();
    TEST_ASSERT(std::fabs(highlight(ops) - fav->top) < 0.5f);
    TEST_ASSERT(b.has("home_row_0") && !b.has("home_row_1"));   // one favorite
    TEST_ASSERT(b.openSettings());
    TEST_ASSERT(!drawsText(b.settle(), "Desk ID or name") && !b.has("btn_connect"));
    TEST_ASSERT(b.click("side_back"));
    b.settle();
    TEST_ASSERT(b.click("side_desks_All"));
    b.settle();
    TEST_ASSERT(b.has("btn_connect") && b.has("home_row_2"));
    TEST_ASSERT(b.click("side_files"));
    b.settle();
    TEST_ASSERT(b.has("drawer_scrim_dismiss"));
}

// ID, code and password moved into a small panel that opens from the block at the bottom of the sidebar
void testUiDeskPopover() {
    UiBench b(5006, "dashboard_light");
    TEST_ASSERT(!b.has("btn_copy_id"));
    TEST_ASSERT(b.click("desk_block"));
    b.settle();
    for (const char* c : { "btn_copy_id", "btn_copy_code", "btn_regen_code", "toggle_unattended", "btn_set_local_pass" }) TEST_ASSERT(b.has(c));
    TEST_ASSERT(b.has("btn_elevate_admin") == !InputInjector::isElevated());
    const std::string code = b.id.sessionCode();
    TEST_ASSERT(b.click("btn_regen_code") && b.id.sessionCode() != code);
    b.settle();
    const bool was = b.id.unattendedEnabled();
    TEST_ASSERT(b.click("toggle_unattended") && b.id.unattendedEnabled() != was);
    b.settle();
    TEST_ASSERT(b.click("btn_set_local_pass"));
    b.settle();
    TEST_ASSERT(b.has("field_local_pass"));
    b.app->onText("hunter2");
    b.settle();
    TEST_ASSERT(b.click("btn_save_local_pass"));
    TEST_ASSERT(drawsText(b.settle(), "Password saved") && b.has("btn_set_local_pass"));
    b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    b.settle();
    TEST_ASSERT(!b.has("btn_copy_id") && b.has("desk_block"));
    b.app->onText("401");   // typing goes to the desk box again
    TEST_ASSERT(b.settle().find("|401") != std::string::npos);
}

// The password box waits until there is something to connect to, and what is typed there is used
void testUiHomePassword() {
    UiBench b(5007, "home_desks");
    AppSettings s = b.id.settings();
    s.relayServer = "127.0.0.1:9";
    b.id.updateSettings(s);
    TEST_ASSERT(b.has("field_remote_id") && !b.has("field_remote_pw"));
    b.app->onText("555");
    b.settle();
    TEST_ASSERT(b.has("field_remote_pw"));
    b.app->onText("\b\b\b");
    b.settle();
    TEST_ASSERT(!b.has("field_remote_pw"));
    TEST_ASSERT(b.click("home_row_1"));
    b.settle();
    TEST_ASSERT(b.click("field_remote_pw"));
    b.app->onText("hunter2");
    b.settle();
    TEST_ASSERT(b.click("home_conn_1"));
    TEST_ASSERT(b.app->sessionTabsForTest().tabCount() == 1);
    for (const auto& tab : b.app->sessionTabsForTest().tabs()) TEST_ASSERT(tab.password == "hunter2");
    b.net->disconnectViewer();
}

void testUiHomeMoreMenu() {
    UiBench b(5008, "dashboard_light");
    TEST_ASSERT(!b.has("dash_fleet") && !b.has("btn_refresh_lan"));
    TEST_ASSERT(b.click("home_more"));
    b.settle();
    TEST_ASSERT(b.has("btn_refresh_lan") && b.click("dash_fleet"));
    const std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, "Open grid (0)") && !b.has("dash_fleet") && !b.has("btn_connect"));
    TEST_ASSERT(b.click("fleet_pick_cancel"));
    b.settle();
    TEST_ASSERT(b.has("btn_connect"));
    b.click("home_more");
    b.settle();
    b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    b.settle();
    TEST_ASSERT(!b.has("btn_refresh_lan"));
}

// Removing a desk lets the ones below glide up into the gap
void testUiRowsGlide() {
    UiBench b(5009, "home_desks");
    const auto one = b.app->regionRect("home_row_1"), two = b.app->regionRect("home_row_2");
    TEST_ASSERT(one && two);
    if (!one || !two) return;
    auto nameTop = [](const std::string& ops) {
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            float l = 0, t = 0;
            if (line.ends_with("|Mum's laptop") && std::sscanf(line.c_str(), "drawText %f %f", &l, &t) == 2 && l > theme::sidebarWidth) return t;
        }
        return -1.0f;
    };
    const float from = nameTop(b.frame());
    b.id.removeRecentSession(555000402);
    std::string ops;
    for (int i = 0; i < 5; ++i) ops = b.frame();
    const float mid = nameTop(ops), to = from - (two->top - one->top);
    TEST_ASSERT(mid < from - 3.0f && mid > to + 3.0f);
    TEST_ASSERT(std::fabs(nameTop(b.settle()) - to) < 0.5f);
}

} // namespace

size_t countOf(const std::string& ops, const std::string& what) {
    size_t n = 0;
    for (size_t p = ops.find(what); p != std::string::npos; p = ops.find(what, p + 1)) ++n;
    return n;
}

// One bar on a session: the everyday controls in it, everything else in the menu, in three groups
void testUiSessionBar() {
    UiBench b(5020, "session_view");
    for (float w : { 1280.0f, 900.0f }) {
        b.w = w;
        b.settle();
        for (const char* id : { "sess_sidebar", "tab_plus_btn", "sess_input_toggle", "sess_audio_btn", "sess_chat", "sess_fullscreen", "sess_more", "sess_disconnect" }) {
            const auto r = b.app->regionRect(id);
            TEST_ASSERT(r.has_value() && r->bottom <= theme::barHeight);
        }
    }
    TEST_ASSERT(b.click("sess_more"));
    std::string ops = b.settle();
    for (const char* id : { "sess_q_low", "sess_q_bal", "sess_q_high", "sess_q_ultra", "sess_scale", "sess_match_res", "sess_hud_btn", "sess_taskmgr", "sess_whiteboard_btn", "sess_tunnels_btn",
                            "sess_voice_intercom", "sess_palette", "sess_screenshot", "sess_record", "sess_rewind" }) TEST_ASSERT(b.has(id));
    TEST_ASSERT(drawsText(ops, "Picture") && drawsText(ops, "Tools") && drawsText(ops, "Capture"));
    TEST_ASSERT(b.click("sess_whiteboard_btn"));   // it runs, the menu closes, and it is ticked next time
    b.settle();
    TEST_ASSERT(!b.has("sess_whiteboard_btn"));
    TEST_ASSERT(b.click("sess_more"));
    const std::string board = b.settle();
    TEST_ASSERT(b.click("sess_whiteboard_btn"));
    b.settle();
    TEST_ASSERT(b.click("sess_more"));
    TEST_ASSERT(countOf(board, "strokePath") > countOf(b.settle(), "strokePath"));
}

// What must never hide in a menu: a running recording, a live microphone, someone on this desk, End, and the tab in use
void testUiSessionBarWhenBusy() {
    UiBench b(5021, "session_busy");   // ten tabs, recording, intercom on, someone connected to this desk
    b.w = 900.0f;
    const std::string ops = b.settle();
    TEST_ASSERT(b.has("sess_rec_timer") && b.has("sess_mic_live") && b.has("sess_disconnect") && b.has("sess_more"));
    TEST_ASSERT(drawsText(ops, "1:15"));
    const auto tab = b.app->regionRect("tab_chip_10"), end = b.app->regionRect("sess_disconnect"), side = b.app->regionRect("sess_sidebar");
    TEST_ASSERT(tab.has_value() && tab->width() >= 89.0f);
    TEST_ASSERT(end && end->right <= 900.0f && tab && tab->right < end->left);
    if (!side) return;
    bool dot = false;   // the sidebar button is marked while someone is connected here
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        float x = 0.0f, y = 0.0f;
        if (std::sscanf(line.c_str(), "fillEllipse %f %f", &x, &y) == 2 && side->contains(x, y)) dot = true;
    }
    TEST_ASSERT(dot);
}

// The sidebar makes room for a session and comes back over the picture when asked
void testUiSessionSidebar() {
    UiBench b(5022, "session_view");
    TEST_ASSERT(!b.has("user_panel"));
    TEST_ASSERT(b.click("sess_sidebar"));
    b.settle();
    TEST_ASSERT(b.has("user_panel"));
    b.moveTo(800.0f, 500.0f);
    b.app->onMouseButton(MouseButtonId::Left, true, 800.0f, 500.0f);
    b.app->onMouseButton(MouseButtonId::Left, false, 800.0f, 500.0f);
    b.settle();
    TEST_ASSERT(!b.has("user_panel"));
    TEST_ASSERT(b.click("sess_sidebar"));
    b.settle();
    TEST_ASSERT(b.openSettings());
    b.settle();
    TEST_ASSERT(b.has("sett_page_general") && !b.has("sess_disconnect"));
    TEST_ASSERT(b.click("side_back"));   // back to where Settings was opened from
    b.settle();
    TEST_ASSERT(b.has("sess_disconnect"));
}

// The picture fills the window below the bar: no margin, frame or shadow
void testUiSessionPicture() {
    UiBench b(5023, "session_view");
    const std::string ops = b.settle();
    const size_t at = ops.rfind("drawImage ");
    TEST_ASSERT(at != std::string::npos);
    if (at == std::string::npos) return;
    int image = 0;
    ui::Rect r{};
    TEST_ASSERT(std::sscanf(ops.c_str() + at, "drawImage %d %f %f %f %f", &image, &r.left, &r.top, &r.right, &r.bottom) == 5);
    TEST_ASSERT(std::fabs(r.left) < 0.6f && std::fabs(r.right - 1280.0f) < 0.6f);
    TEST_ASSERT(r.top >= theme::barHeight && r.bottom <= 800.0f && std::fabs((r.bottom - r.top) - 720.0f) < 0.6f);
}

// Every step of a connection says what is going on, in words, with a way out
void testUiSessionStates() {
    const std::pair<const char*, const char*> states[] = {
        { "session_waiting", "Waiting for Office" }, { "session_error", "Couldn't connect to Office" }, { "session_reconnecting", "Reconnecting to Office" } };
    for (const auto& [state, words] : states) {
        UiBench b(5024, state);
        TEST_ASSERT(drawsText(b.settle(), words));
        TEST_ASSERT(b.has("sess_state_close"));
    }
    UiBench b(5024, "session_error");
    TEST_ASSERT(drawsText(b.settle(), "Error"));   // the tab says it too, not by colour alone
    TEST_ASSERT(b.click("sess_state_close"));
    b.settle();
    TEST_ASSERT(b.has("user_panel") && !b.has("sess_disconnect"));
}

// Five pages instead of eleven, and every setting is still on one of them
void testUiSettingsPages() {
    UiBench b(5030, "settings_appearance");
    const std::pair<const char*, std::vector<const char*>> pages[] = {
        { "sett_page_general", { "General", "Username", "Theme", "Reduce motion", "Show remote cursor", "Show frame rate in the session bar", "Taskbar alerts",
                                 "Sound alerts", "Check for updates", "Release notes", "GitHub", "License", "Received files", "Clear", "Reset" } },
        { "sett_page_picture", { "Picture and sound", "Connection preset", "Frame rate", "Adjust automatically on slow connections", "Picture quality", "Scaling",
                                 "Hardware acceleration", "Placeholder display", "Microphone", "Test microphone", "Speakers", "Play test sound",
                                 "Default volume", "Mute remote audio by default" } },
        { "sett_page_access", { "Access", "Accept connections automatically", "Allow mouse and keyboard control", "Allow clipboard sharing", "Allow file transfers",
                                "Shared sync folder", "Lock this desk when a session ends", "Allow pairing", "Paired desks", "Desks this one can access",
                                "Require a code for unattended access" } },
        { "sett_page_network", { "Network", "Relay server", "Authentication key", "STUN server", "Test connection", "Save and apply", "Run a relay on this desk" } },
        { "sett_page_glide", { "Glide" } },
    };
    for (const auto& [page, words] : pages) {
        TEST_ASSERT(b.click(page));
        const std::string ops = b.settle();
        for (const char* w : words) {
            if (!drawsText(ops, w)) std::cout << "  missing: " << w << "\n";
            TEST_ASSERT(drawsText(ops, w));
        }
    }
    TEST_ASSERT(b.click("side_back"));
    b.settle();
    TEST_ASSERT(b.has("btn_connect"));
}

// A preset says what it sets, the rows under it follow, and a menu picks one value
void testUiPictureSettings() {
    UiBench b(5035, "settings_display");
    std::string ops = b.settle();
    for (const char* w : { "15 FPS \xC2\xB7 Fast", "30 FPS \xC2\xB7 Balanced", "45 FPS \xC2\xB7 Balanced", "60 FPS \xC2\xB7 High" }) TEST_ASSERT(drawsText(ops, w));
    TEST_ASSERT(b.click("sett_prof_ultra"));
    ops = b.settle();
    TEST_ASSERT(b.id.settings().targetFps == 60 && b.id.settings().defaultQuality == QualityPreset::Ultra && !b.id.settings().adaptiveFps);
    TEST_ASSERT(drawsText(ops, "60 FPS") && drawsText(ops, "Sets the frame rate and picture quality together."));

    TEST_ASSERT(!b.has("sett_fps_30") && b.click("sett_fps_menu"));
    b.settle();
    TEST_ASSERT(b.has("sett_fps_15") && b.has("sett_fps_60") && !b.has("sett_q_fast"));
    TEST_ASSERT(b.click("sett_fps_30"));
    ops = b.settle();
    TEST_ASSERT(b.id.settings().targetFps == 30 && !b.has("sett_fps_30"));
    TEST_ASSERT(drawsText(ops, "Uses the custom settings below."));

    TEST_ASSERT(b.click("sett_scale_menu"));
    b.settle();
    TEST_ASSERT(b.click("sett_sc_str"));
    ops = b.settle();
    TEST_ASSERT(b.id.settings().defaultScaleMode == 1 && drawsText(ops, "Fills the window. The picture may look stretched."));

    // Escape, scrolling and leaving the page all close an open menu
    TEST_ASSERT(b.click("sett_quality_menu"));
    b.settle();
    TEST_ASSERT(b.has("sett_q_fast"));
    b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    b.settle();
    TEST_ASSERT(!b.has("sett_q_fast") && b.has("sett_quality_menu"));
    TEST_ASSERT(b.click("sett_quality_menu"));
    b.app->onWheel(0.0f, -120.0f, 600.0f, 300.0f);
    b.settle();
    TEST_ASSERT(!b.has("sett_q_fast"));
}

// Every block can be reached in the smallest window, and the page scrolls to its very end
void testUiSettingsScroll() {
    const std::pair<const char*, const char*> blocks[] = {
        { "settings_profile", "sett_profile_pick" }, { "settings_appearance", "sett_theme_dark" }, { "settings_system", "sett_notif_sound" }, { "settings_about", "sett_check_updates_top" },
        { "settings_display", "sett_prof_low" }, { "settings_audio", "sett_mic_test" }, { "settings_permissions", "sett_auto_accept" },
        { "settings_2fa", "sett_totp_verify" }, { "settings_network", "sett_apply_relay" } };
    for (const auto& [state, control] : blocks) {
        UiBench b(5031, state);
        b.w = 900.0f;
        b.h = 600.0f;
        b.app->applySnapshotState(state);
        b.settle();
        const auto r = b.app->regionRect(control);
        if (!r) std::cout << "  not in view: " << control << "\n";
        TEST_ASSERT(r && r->top >= 0.0f && r->bottom <= 600.0f && r->left > theme::sidebarWidth && r->right <= 900.0f);
    }
    UiBench b(5032, "settings_appearance");
    b.w = 900.0f;
    b.h = 600.0f;
    b.settle();
    TEST_ASSERT(!b.has("sett_reset_defaults"));
    for (int i = 0; i < 40; ++i) b.app->onWheel(0.0f, -120.0f, 600.0f, 300.0f);
    b.settle();
    TEST_ASSERT(b.has("sett_reset_defaults"));
}

// Text longer than its box shows its beginning until you type in it, then its end
void testUiLongTextInField() {
    UiBench n(5034, "settings_privacy");
    if (!n.has("field_cloak_keywords")) return;   // the block exists only on Windows
    auto textLeft = [&](const std::string& ops) {
        std::istringstream in(ops);
        float l = 9999.0f;
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("drawText ", 0) == 0 && line.find(", Authenticator, ") != std::string::npos) std::istringstream(line.substr(9)) >> l;
        }
        return l;
    };
    const auto r = n.app->regionRect("field_cloak_keywords");
    const float rest = textLeft(n.settle());
    TEST_ASSERT(rest > r->left && rest < r->right);
    TEST_ASSERT(n.click("field_cloak_keywords"));
    TEST_ASSERT(textLeft(n.settle()) < r->left);
}

// Opening the page must not open the microphone, and what weakens security says so without a hover
void testUiSettingsSafety() {
    UiBench b(5033, "settings_audio");
    TEST_ASSERT(b.has("sett_mic_test") && !b.net->isVoiceMonitoring());
    UiBench a(5033, "settings_permissions");
    const std::string ops = a.settle();
    TEST_ASSERT(drawsText(ops, "Anyone who can reach this PC gets in without a password or two-factor code."));
    TEST_ASSERT(drawsText(ops, "Paired desks can connect again without a password. Off by default."));
}

// Full screen: a slim row of icons in the middle, everything else in its menu
void testUiFullScreenBar() {
    UiBench b(5040, "session_fullscreen");
    const char* const icons[] = { "island_mon_btn", "island_qual_btn", "island_admin_btn", "island_audio_btn", "island_chat_btn", "island_more_btn", "island_pin_btn", "island_fs_btn" };
    for (float width : { 1280.0f, 900.0f }) {
        b.w = width;
        b.settle();
        float l = 9999.0f, r = 0.0f;
        for (const char* c : icons) {
            const auto at = b.app->regionRect(c);
            TEST_ASSERT(at && at->width() >= 28.0f && at->height() >= 28.0f && at->top >= 0.0f);
            if (at) { l = std::min(l, at->left); r = std::max(r, at->right); }
        }
        TEST_ASSERT(r - l < 420.0f && l > width * 0.25f && r < width * 0.85f);
    }
    b.w = 1280.0f;
    b.settle();
    TEST_ASSERT(drawsText(b.settle(), "Office"));
    {   // The drawing board and rewind can both be open
        UiBench t(5042, "session_tools");
        TEST_ASSERT(t.click("audio_pop_scrim"));
        t.settle();
        const auto pen = t.app->regionRect("wb_tool_pen"), back = t.app->regionRect("btn_rewind_prev");
        TEST_ASSERT(pen && back && pen->bottom < back->top);
    }
    // Quality: what is in use has the tick, a click picks another
    TEST_ASSERT(b.click("island_qual_btn"));
    b.settle();
    TEST_ASSERT(b.has("drop_q_ultra") && b.has("drop_q_low") && b.has("drop_fps_15"));
    TEST_ASSERT(b.click("drop_q_low"));
    b.settle();
    TEST_ASSERT(b.id.settings().connectionProfile == ConnectionProfile::LowBandwidth && !b.has("drop_q_low"));
    // Display and the other desk's own actions
    TEST_ASSERT(b.click("island_mon_btn"));
    b.settle();
    for (const char* c : { "drop_mon_0", "chip_res_1080p", "chip_res_1440p", "chip_res_4k", "chip_res_fit" }) TEST_ASSERT(b.has(c));
    TEST_ASSERT(b.click("sess_display_menu_scrim"));
    b.settle();
    TEST_ASSERT(b.click("island_admin_btn"));
    b.settle();
    for (const char* c : { "drop_adm_lock", "drop_adm_desktop", "drop_adm_sas", "drop_adm_reboot" }) TEST_ASSERT(b.has(c));
    b.app->onKey(KeyEvent{0x1B, 0, true, false});   // Esc closes the menu, not full screen
    b.settle();
    TEST_ASSERT(!b.has("drop_adm_lock") && b.has("island_fs_btn"));
    // The session's own menu, with what only this bar had
    TEST_ASSERT(b.click("island_more_btn"));
    b.settle();
    for (const char* c : { "sess_hud_btn", "sess_taskmgr", "sess_whiteboard_btn", "sess_tunnels_btn", "sess_palette", "sess_screenshot", "sess_record", "sess_rewind", "island_clip_btn", "island_help_btn" }) TEST_ASSERT(b.has(c));
    const bool clip = b.net->isClipboardSyncEnabled();
    TEST_ASSERT(b.click("island_clip_btn") && b.net->isClipboardSyncEnabled() != clip);
    b.settle();
    // Not pinned: it leaves when the pointer does, and only the middle of the top edge brings it back
    TEST_ASSERT(b.click("island_pin_btn"));
    b.moveTo(640.0f, 500.0f);
    b.settle();
    TEST_ASSERT(!b.has("island_fs_btn"));
    b.moveTo(60.0f, 2.0f);
    b.settle();
    TEST_ASSERT(!b.has("island_fs_btn"));
    b.moveTo(640.0f, 2.0f);
    b.settle();
    TEST_ASSERT(b.has("island_fs_btn"));
    TEST_ASSERT(b.click("island_fs_btn"));
    b.settle();
    TEST_ASSERT(b.has("sess_fullscreen") && !b.has("island_fs_btn"));
}

// How opaque what is drawn at this place in the list is
float opacityAt(const std::string& ops, size_t at) {
    std::vector<float> stack;
    std::istringstream in(ops.substr(0, at));
    for (std::string line; std::getline(in, line);) {
        float o = 1.0f;
        if (std::sscanf(line.c_str(), "pushOpacity %f", &o) == 1) stack.push_back(o);
        else if (line.rfind("popOpacity", 0) == 0 && !stack.empty()) stack.pop_back();
    }
    float all = 1.0f;
    for (float o : stack) all *= o;
    return all;
}

// A dialog and everything in it fade in together
void testUiDialogFades() {
    UiBench b(5041, "dashboard_light");
    TEST_ASSERT(b.click("user_panel"));
    b.settle();
    TEST_ASSERT(b.click("user_shortcuts"));
    const std::string ops = b.frame();
    const size_t text = ops.rfind("|Keyboard shortcuts");   // the menu with the same words is closing under it
    TEST_ASSERT(text != std::string::npos);
    const float inside = opacityAt(ops, text);
    TEST_ASSERT(inside > 0.0f && inside < 0.9f);
    TEST_ASSERT(drawsText(b.settle(), "Keyboard shortcuts"));
}

// What the final review found: nothing important hidden, nothing clicked or typed into unseen
void testUiReviewFindings() {
    const KeyEvent f11{ 0x7A, 0, true, false };
    {   // A panel in a session leaves the bar free: the recording, the live microphone and End stay in reach
        for (float width : { 1280.0f, 900.0f }) {
            UiBench b(5050, "session_busy");
            b.w = width;
            b.settle();
            TEST_ASSERT(b.click("sess_chat"));
            b.settle();
            for (const char* c : { "drawer_scrim_dismiss", "sess_rec_timer", "sess_mic_live", "sess_disconnect" }) TEST_ASSERT(b.has(c));
        }
    }
    {   // F11 closes what floats, so nothing unseen holds the mouse
        UiBench b(5051, "session_view");
        TEST_ASSERT(b.click("sess_sidebar"));
        b.settle();
        b.app->onKey(f11);
        b.settle();
        b.app->onKey(f11);
        b.settle();
        TEST_ASSERT(b.has("sess_fullscreen") && !b.has("side_scrim") && !b.has("user_panel"));
        UiBench m(5051, "session_fullscreen");
        TEST_ASSERT(m.click("island_qual_btn"));
        m.settle();
        m.app->onKey(f11);
        m.settle();
        m.app->onKey(f11);
        m.settle();
        TEST_ASSERT(m.has("island_qual_btn") && !m.has("drop_q_low"));
    }
    {   // A row scrolled under the header takes no clicks there
        UiBench b(5052, "home_desks");
        b.h = 280.0f;
        b.settle();
        TEST_ASSERT(b.click("home_row_0"));
        b.settle();
        const auto field = b.app->regionRect("btn_connect");
        TEST_ASSERT(field.has_value());
        for (int i = 0; i < 12 && field; ++i) {
            b.app->onWheel(0.0f, -20.0f, 640.0f, 240.0f);
            b.settle();
            TEST_ASSERT(b.has("btn_connect"));
            for (const char* c : { "home_conn_0", "home_more_0" }) {
                const auto r = b.app->regionRect(c);
                TEST_ASSERT(!r || r->top >= field->bottom);
            }
        }
    }
    {   // This desk opens on top of the Files panel
        UiBench b(5053, "dashboard_light");
        TEST_ASSERT(b.click("side_files"));
        b.settle();
        TEST_ASSERT(b.click("desk_block"));
        b.settle();
        TEST_ASSERT(b.has("btn_regen_code") && b.has("btn_copy_id"));
    }
    {   // Full screen hides the sidebar only behind a session
        UiBench b(5054, "home_desks");
        b.app->onKey(f11);
        b.settle();
        TEST_ASSERT(b.has("user_panel") && b.has("desk_block"));
    }
    {   // A name card leaves with the pointer
        UiBench b(5055, "session_view");
        const auto r = b.app->regionRect("sess_fullscreen");
        TEST_ASSERT(r.has_value());
        if (r) b.moveTo(r->centerX(), r->centerY());
        TEST_ASSERT(b.settle().find(" Tooltip ") != std::string::npos);
        b.app->onMouseLeave();
        TEST_ASSERT(b.settle().find(" Tooltip ") == std::string::npos);
    }
    {   // Tab on Home goes between the two boxes you can see
        UiBench b(5056, "home_desks");
        b.id.setUnattendedPassword("keepme");
        TEST_ASSERT(b.click("field_remote_id"));
        b.app->onText("\t");
        b.settle();
        TEST_ASSERT(b.has("field_remote_pw"));
        b.app->onText("\t");
        b.app->onText("401");
        TEST_ASSERT(drawsText(b.settle(), "401"));
        b.app->onText("\b\b\b");
        b.app->applySnapshotState("settings_network");
        b.settle();
        TEST_ASSERT(b.click("field_relay_srv_sett"));
        b.app->onText("\t777");
        b.settle();
        b.app->applySnapshotState("home_desks");
        TEST_ASSERT(!drawsText(b.settle(), "777"));
    }
    {   // Picking the session you are in shows it
        UiBench b(5057, "session_view");
        TEST_ASSERT(b.click("sess_sidebar"));
        b.settle();
        TEST_ASSERT(b.click("side_open_" + std::to_string(b.app->sessionTabsForTest().activeTabId())));
        b.settle();
        TEST_ASSERT(!b.has("side_scrim") && !b.has("user_panel"));
    }
    {   // Closing This desk over a session does not leave typing in Home's box
        UiBench b(5058, "session_view");
        TEST_ASSERT(b.click("sess_sidebar"));
        b.settle();
        TEST_ASSERT(b.click("desk_block"));
        b.settle();
        TEST_ASSERT(b.click("btn_set_local_pass"));
        b.settle();
        b.app->onText("hunter2\r");   // saved: the box closes and lets go of the keyboard
        b.settle();
        TEST_ASSERT(b.has("btn_set_local_pass") && !b.app->isTextInputFocused());
        TEST_ASSERT(b.click("btn_set_local_pass"));
        b.settle();
        b.app->onKey(KeyEvent{ 0x1B, 0x01, true, false });
        b.settle();
        TEST_ASSERT(!b.has("btn_copy_id") && !b.app->isTextInputFocused());
    }
    {   // The longest menu fits a small full screen
        UiBench b(5059, "session_tabs_3");
        b.app->onKey(KeyEvent{ 0x7A, 0, true, false });
        b.w = 960.0f;
        b.h = 540.0f;
        b.settle();
        b.moveTo(480.0f, 2.0f);
        b.settle();
        TEST_ASSERT(b.click("island_more_btn"));
        b.settle();
        const auto r = b.app->regionRect("island_end_btn");
        TEST_ASSERT(r && r->bottom <= 540.0f && r->height() >= 20.0f);
    }
}

void testUiSmallThings() {
    const KeyEvent esc{ 0x1B, 0x01, true, false };
    {   // Home fades in like Settings
        UiBench b(5060, "home_desks");
        TEST_ASSERT(b.openSettings());
        b.settle();
        TEST_ASSERT(b.click("side_back"));
        const std::string ops = b.frame();
        const size_t title = ops.find(" Title "), row = ops.find("|build-01");
        TEST_ASSERT(title != std::string::npos && row != std::string::npos);
        TEST_ASSERT(opacityAt(ops, title) < 0.9f && opacityAt(ops, row) < 0.9f);
        const std::string rest = b.settle();
        TEST_ASSERT(opacityAt(rest, rest.find(" Title ")) > 0.99f);
    }
    {   // Esc closes what is on top first: the volume, a menu, then rewind and stats
        UiBench b(5061, "session_tools");
        b.app->onKey(esc);
        b.settle();
        TEST_ASSERT(!b.has("audio_pop_slider") && b.has("hud_close_btn") && b.has("btn_rewind_prev"));
        TEST_ASSERT(b.click("island_qual_btn"));
        b.settle();
        b.app->onKey(esc);
        b.settle();
        TEST_ASSERT(!b.has("drop_q_low") && b.has("hud_close_btn") && b.has("btn_rewind_prev"));
        TEST_ASSERT(b.click("island_more_btn"));
        b.settle();
        b.app->onKey(esc);
        b.settle();
        TEST_ASSERT(!b.has("island_help_btn") && b.has("hud_close_btn") && b.has("btn_rewind_prev"));
        b.app->onKey(esc);
        b.app->onKey(esc);
        b.settle();
        TEST_ASSERT(!b.has("hud_close_btn") && !b.has("btn_rewind_prev") && b.has("island_fs_btn"));
    }
    {   // Typing never goes into the chat box once the panel shows another page
        UiBench b(5064, "session_view");
        TEST_ASSERT(b.click("sess_chat"));
        b.app->onText("ab");
        b.settle();
        TEST_ASSERT(b.click("drawer_group_files"));
        b.app->onText("cd");
        b.settle();
        TEST_ASSERT(b.click("drawer_group_chat"));
        b.app->onText("ef");
        TEST_ASSERT(drawsText(b.settle(), "abef"));
    }
    // Text is cut between letters, never inside one
    TEST_ASSERT(AppUi::shorten("Setup.iso", 18) == "Setup.iso");
    TEST_ASSERT(AppUi::shorten("a\xC3\xA9\xC3\xA9\xC3\xA9\xC3\xA9", 7) == "a\xC3\xA9...");
    TEST_ASSERT(AppUi::shorten("\xF0\x9F\x98\x80\xF0\x9F\x98\x80", 7) == "\xF0\x9F\x98\x80...");
    {   // A session that failed says so in the sidebar; one that works says nothing
        UiBench b(5062, "session_error");
        TEST_ASSERT(b.click("sess_sidebar"));
        const std::string ops = b.settle();
        size_t n = 0;
        for (size_t at = 0; (at = ops.find("|Error\n", at)) != std::string::npos; ++at) ++n;
        TEST_ASSERT(n == 2);   // its tab and its row
        UiBench ok(5062, "session_view");
        TEST_ASSERT(ok.click("sess_sidebar"));
        TEST_ASSERT(!drawsText(ok.settle(), "Error") && !drawsText(ok.settle(), "Ended"));
    }
    {   // Clearing the desks and resetting the settings ask first
        UiBench b(5063, "settings_system");
        b.id.addOrUpdateRecentSession(555000401, "OFFICE-PC", "10.0.0.5:9");
        const size_t desks = b.id.recentSessions().size();
        b.h = 1400.0f;
        b.settle();
        TEST_ASSERT(b.click("sett_clear_recents"));
        TEST_ASSERT(b.id.recentSessions().size() == desks);
        b.settle();
        TEST_ASSERT(b.click("sett_ask_no"));
        b.settle();
        TEST_ASSERT(b.has("sett_clear_recents") && b.id.recentSessions().size() == desks);
        TEST_ASSERT(b.click("sett_clear_recents"));
        b.settle();
        b.app->onKey(esc);
        b.settle();
        TEST_ASSERT(!b.has("sett_ask_yes") && b.id.recentSessions().size() == desks);
        TEST_ASSERT(b.click("sett_clear_recents"));
        b.settle();
        TEST_ASSERT(b.click("sett_ask_yes") && b.id.recentSessions().empty());
        b.settle();
        AppSettings s = b.id.settings();
        s.targetFps = 15;
        b.id.updateSettings(s);
        TEST_ASSERT(b.click("sett_reset_defaults") && b.id.settings().targetFps == 15);
        b.settle();
        TEST_ASSERT(b.click("sett_page_access"));   // leaving the page takes the question away
        b.settle();
        TEST_ASSERT(b.click("sett_page_general"));
        b.settle();
        TEST_ASSERT(!b.has("sett_ask_yes") && b.click("sett_reset_defaults"));
        b.settle();
        const int sized = b.shell.textSizes;
        TEST_ASSERT(b.click("sett_ask_yes") && b.id.settings().targetFps != 15);
        TEST_ASSERT(b.shell.textSizes == sized + 1);
    }
}

// Turned off here, the relay must not be back at the next start
void testUiRelaySwitch() {
    UiBench b(5098, "settings_network");
    TEST_ASSERT(!b.id.settings().localRelay && b.click("sett_toggle_relay") && b.id.settings().localRelay && b.net->isLocalRelayRunning());
    b.settle();
    TEST_ASSERT(b.click("sett_toggle_relay") && !b.net->isLocalRelayRunning() && !b.id.settings().localRelay);
    b.settle();
    TEST_ASSERT(b.click("sett_toggle_relay") && b.id.settings().localRelay);
}

// Going back to a tab dials its saved address by itself: only the PC the tab was with may get the login
void testUiTabKeepsItsPc() {
    UiBench b(5210);
    TEST_ASSERT(b.net->startViewerOnly());
    PairingKey real, other, second;
    TEST_ASSERT(real.generate() && other.generate() && second.generate());
    FixHListener la, lb;
    FixHWire ha, hb;
    uint8_t mode = 0xFF;
    std::string digest;
    auto serve = [&](const FixHListener& l, FixHWire& host, const PairingKey& key) {
        mode = 0xFF;
        host.hostKey = &key;
        const uintptr_t s = l.accept(15000);
        return s != ~uintptr_t(0) && host.loginAsHost(s, 500000022ULL, AuthResultCode::Accepted, mode, digest);
    };
    auto connected = [&] { return fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000); };
    auto click = [&](const std::string& region) { b.settle(); return b.click(region); };
    const std::string a = "127.0.0.1:" + std::to_string(la.port), c = "127.0.0.1:" + std::to_string(lb.port);
    b.app->connectTo(a);
    TEST_ASSERT(serve(la, ha, real) && connected());
    b.app->connectTo(c);
    TEST_ASSERT(serve(lb, hb, second) && connected());

    TEST_ASSERT(click("tab_chip_1"));   // switching back
    TEST_ASSERT(!serve(la, ha, other) && mode == 0xFF);
    TEST_ASSERT(click("tab_chip_2"));
    TEST_ASSERT(serve(lb, hb, second) && connected());

    b.settle();
    const auto chip = b.app->regionRect("tab_chip_2");   // closing a tab goes back to its neighbour
    TEST_ASSERT(chip.has_value());
    if (!chip) return;
    b.moveTo(chip->centerX(), chip->centerY());
    TEST_ASSERT(click("tab_close_2"));
    TEST_ASSERT(!serve(la, ha, other) && mode == 0xFF);

    b.app->connectTo(a);   // a connection the user starts takes the reinstalled PC
    TEST_ASSERT(serve(la, ha, other) && connected());
    b.app->onCloseRequested();   // to the tray: the tab keeps its PC
    b.app->connectTo(c);
    TEST_ASSERT(serve(lb, hb, second) && connected());
    TEST_ASSERT(click("tab_chip_1"));
    TEST_ASSERT(!serve(la, ha, real) && mode == 0xFF);
    TEST_ASSERT(click("tab_chip_3"));
    TEST_ASSERT(serve(lb, hb, second) && connected());
    TEST_ASSERT(click("tab_chip_1"));
    TEST_ASSERT(serve(la, ha, other) && connected());
    b.net->disconnectViewer();
}

// A host played by hand, connected to the app, with a screen that says (or not) what that PC can do
struct UiSession {
    UiBench b;
    FixHListener l;
    FixHWire host;
    explicit UiSession(uint64_t instance, std::optional<bool> controlsPc = {}) : b(instance) {
        b.net->setClipboardSyncEnabled(false);
        TEST_ASSERT(b.net->startViewerOnly());
        b.app->connectTo("127.0.0.1:" + std::to_string(l.port));
        serve(controlsPc);
    }
    ~UiSession() { b.net->disconnectViewer(); }
    void serve(std::optional<bool> controlsPc = {}) {
        uint8_t mode = 0;
        std::string digest;
        const uintptr_t s = l.accept(15000);
        TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000023ULL, AuthResultCode::Accepted, mode, digest));
        ByteWriter w;   // VIDEO_CONFIG: a 640x480 screen; 1.0.4 ends here
        w.writeI32(0); w.writeI32(640); w.writeI32(480); w.writeU16(0);
        if (controlsPc) w.writeU8(*controlsPc ? 1 : 0);
        TEST_ASSERT(host.send(PacketType::VIDEO_CONFIG, w.buffer()));
        TEST_ASSERT(fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected &&
                                          b.net->viewerStats().frameWidth == 640; }, 5000));
        b.app->onTick();
        b.settle();
    }
    bool shows(const std::string& words) {
        return fixHWait([&] { b.app->onTick(); return drawsText(b.settle(), words); }, 3000);
    }
    bool asked(bool enable) {
        return host.waitFor(PacketType::PRIVACY_MODE_TOGGLE, 3000, [&](const std::vector<uint8_t>& p) { return !p.empty() && p[0] == (enable ? 1 : 0); });
    }
    void answer(bool on) {
        PrivacyModeConfigPayload a{};
        a.enable = on ? 1 : 0;
        a.acknowledge = 1;
        TEST_ASSERT(host.send(PacketType::PRIVACY_MODE_TOGGLE, &a, sizeof(a)));
    }
    bool toggle() {
        b.settle();
        if (!b.click("sess_more")) return false;
        b.settle();
        return b.click("sess_privacy");
    }
};

// The privacy screen: started from the session menu, and never called on before the host says so
void testUiPrivacyScreen() {
    UiSession s(5220);
    TEST_ASSERT(s.toggle() && s.asked(true));
    const std::string waiting = s.b.settle();
    TEST_ASSERT(!drawsText(waiting, "Privacy screen is on") && !s.b.net->viewerStats().privacyModeEngaged);
    s.answer(false);   // not Windows, or it did not come up
    TEST_ASSERT(s.shows("Couldn't turn on the privacy screen"));
    TEST_ASSERT(s.toggle() && s.asked(true));
    s.answer(true);
    TEST_ASSERT(s.shows("Privacy screen is on"));
    s.answer(false);   // someone at that PC moved the mouse
    TEST_ASSERT(s.shows("Privacy screen is off"));
    TEST_ASSERT(s.toggle() && s.asked(true));   // a host that stays silent
    s.b.shell.clock += 9000;
    TEST_ASSERT(s.shows("The remote desk didn't answer the privacy screen request"));

    // A dropped link ends it on the host, so the new one does not start as "on"
    s.answer(true);
    TEST_ASSERT(s.shows("Privacy screen is on"));
    s.host.close();
    s.serve();
    TEST_ASSERT(!s.b.net->viewerStats().privacyModeEngaged);

    const uint8_t viewOnly = 0;
    TEST_ASSERT(s.host.send(PacketType::PERMISSION_UPDATE, &viewOnly, 1));
    TEST_ASSERT(fixHWait([&] { return (s.b.net->viewerStats().grantedPermissions & PERM_INPUT) == 0; }, 3000));
    TEST_ASSERT(s.toggle() && s.shows("The remote desk doesn't allow mouse and keyboard control"));
    TEST_ASSERT(!s.host.waitFor(PacketType::PRIVACY_MODE_TOGGLE, 300));
}

// Lock, desktop, Ctrl+Alt+Del, restart and the privacy screen: only where the host can, and no result is claimed
void testUiHostCannot() {
    const std::initializer_list<uint16_t> keys = { 'L', 'D', VK_DELETE };
    {
        UiSession s(5221, false);   // a Mac or Linux host
        TEST_ASSERT(s.b.click("sess_more"));
        s.b.settle();
        TEST_ASSERT(s.b.has("sess_record") && !s.b.has("sess_privacy"));
        s.b.app->onKey(KeyEvent{0x1B, 0, true, false});
        s.b.shell.held = { VK_CONTROL, VK_MENU };
        for (uint16_t vk : keys) {
            s.b.shell.clock += 10000;   // the last toast is gone
            s.b.app->onKey(KeyEvent{vk, 0, true, false});
            TEST_ASSERT(drawsText(s.b.settle(), "Only available when the remote desk runs Windows"));
        }
        TEST_ASSERT(!s.host.waitFor(PacketType::SYSTEM_ACTION, 300));
        s.b.shell.held.clear();
        s.b.app->onKey(KeyEvent{0x7A, 0, true, false});   // F11
        s.b.moveTo(640.0f, 2.0f);
        s.b.settle();
        TEST_ASSERT(s.b.has("island_fs_btn") && !s.b.has("island_admin_btn"));
    }
    for (const std::optional<bool> says : { std::optional<bool>(true), std::optional<bool>() }) {   // Windows, and 1.0.4
        UiSession s(5222, says);
        const std::pair<uint16_t, const char*> sent[] = { { 'L', "Lock command sent" }, { 'D', "Show desktop command sent" }, { VK_DELETE, "Ctrl+Alt+Del sent" } };
        s.b.shell.held = { VK_CONTROL, VK_MENU };
        for (const auto& [vk, words] : sent) {
            s.b.app->onKey(KeyEvent{vk, 0, true, false});
            TEST_ASSERT(drawsText(s.b.settle(), words));
            TEST_ASSERT(s.host.waitFor(PacketType::SYSTEM_ACTION, 3000));
        }
        s.b.shell.held.clear();
        s.b.app->onKey(KeyEvent{0x7A, 0, true, false});
        s.b.moveTo(640.0f, 2.0f);
        s.b.settle();
        s.b.shell.clock += 10000;   // the last toast is gone
        TEST_ASSERT(s.b.click("island_admin_btn"));
        s.b.settle();
        TEST_ASSERT(s.b.has("drop_adm_reboot") && s.b.click("drop_adm_lock"));
        TEST_ASSERT(drawsText(s.b.settle(), "Lock command sent"));
    }
}

// "Lock computer when session ends" is offered only where it does something
void testUiSessionLockSetting() {
    UiBench b(5223, "settings_permissions");
    TEST_ASSERT(b.has("sett_lock_disc"));
    b.shell.sessionLock = false;
    const std::string ops = b.settle();
    TEST_ASSERT(b.has("sett_def_perm_file") && !b.has("sett_lock_disc") && !drawsText(ops, "Lock this desk when a session ends"));
}

// While you control the other PC, it gets the shortcuts CppDesk otherwise keeps. Only keys and the bar are used here:
// a pointer over the picture would move the host's real cursor.
void testUiShortcutsGoRemote() {
    std::mutex m;
    std::vector<std::pair<uint16_t, bool>> keys;   // what the other PC got
    auto saw = [&](uint16_t vk, bool down) {
        std::lock_guard<std::mutex> lk(m);
        return std::find(keys.begin(), keys.end(), std::make_pair(vk, down)) != keys.end();
    };
    auto sink = [&](uint16_t vk, bool down) { std::lock_guard<std::mutex> lk(m); keys.emplace_back(vk, down); };
    FixHHost host(4996), watched(4997);
    AppSettings watchOnly = watched.id.settings();   // read when the host starts
    watchOnly.defaultPermissions = static_cast<uint8_t>(PERM_ALL & ~PERM_INPUT);
    watched.id.updateSettings(watchOnly);
    for (FixHHost* h : { &host, &watched }) {
        h->net->setHostKeySinkForTest(sink);
        TEST_ASSERT(h->net->start());
    }
    UiBench b(5224);
    b.net->setClipboardSyncEnabled(false);
    TEST_ASSERT(b.net->startViewerOnly());
    auto connect = [&](const FixHHost& h) {
        b.app->connectTo("127.0.0.1:" + std::to_string(h.net->hostListenPort()));
        TEST_ASSERT(fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000));
        b.settle();
    };
    auto press = [&](uint16_t vk, std::vector<uint16_t> mods = {}) {
        { std::lock_guard<std::mutex> lk(m); keys.clear(); }
        for (uint16_t mod : mods) { b.shell.held.insert(mod); b.app->onKey({ mod, 0, true, false }); }
        b.app->onKey({ vk, 0, true, false });
        b.app->onKey({ vk, 0, false, false });
        for (uint16_t mod : mods) { b.shell.held.erase(mod); b.app->onKey({ mod, 0, false, false }); }
        b.settle();
    };
    auto arrived = [&](uint16_t vk) { return fixHWait([&] { return saw(vk, true) && saw(vk, false); }, 10000); };   // the host reads the first one when its screen capture runs
    auto tabs = [&] { return b.app->sessionTabsForTest().tabCount(); };
    // F11 is CppDesk's own: full screen and back
    auto f11IsLocal = [&] {
        press(VK_F11);
        const bool on = b.shell.fullscreen;
        if (on) press(VK_F11);
        return on && !b.shell.fullscreen;
    };

    connect(host);
    const std::vector<std::pair<uint16_t, std::vector<uint16_t>>> shortcuts = {
        { 'W', { VK_CONTROL } }, { 'T', { VK_CONTROL } }, { VK_TAB, { VK_CONTROL } }, { VK_TAB, { VK_CONTROL, VK_SHIFT } },
        { '1', { VK_CONTROL } }, { '4', { VK_CONTROL } }, { '9', { VK_CONTROL } }, { VK_F1, {} }, { VK_F11, {} },
        { 'P', { VK_CONTROL, VK_SHIFT } }, { 'M', { VK_CONTROL, VK_SHIFT } }, { 'O', { VK_CONTROL, VK_SHIFT } } };
    for (const auto& [vk, mods] : shortcuts) {
        press(vk, mods);
        const bool there = arrived(vk);
        if (!there) std::cout << "  key " << vk << " did not arrive" << std::endl;
        TEST_ASSERT(there);
    }
    TEST_ASSERT(tabs() == 1 && b.has("sess_disconnect") && !b.shell.fullscreen && !b.net->isAudioMuted());
    TEST_ASSERT(!drawsText(b.settle(), "Keyboard shortcuts") && !drawsText(b.settle(), "Read the guide") && !b.app->isTextInputFocused());

    // Ctrl+Alt+Enter is the way in and out of full screen
    press(VK_RETURN, { VK_CONTROL, VK_MENU });
    TEST_ASSERT(b.shell.fullscreen && !saw(VK_RETURN, true));
    press(VK_RETURN, { VK_CONTROL, VK_MENU });
    TEST_ASSERT(!b.shell.fullscreen);

    // AltGr is Ctrl+Alt to Windows: it types a letter (Polish l with a stroke, German braces), it is not a shortcut
    for (uint16_t vk : { uint16_t('L'), uint16_t('7') }) {
        press(vk, { VK_CONTROL, VK_MENU, VK_RMENU });
        TEST_ASSERT(arrived(vk));
    }

    // A menu, the drawing board, a dialog, view only: the shortcuts are CppDesk's again
    TEST_ASSERT(b.click("sess_more"));
    b.settle();
    press('M', { VK_CONTROL, VK_SHIFT });
    TEST_ASSERT(b.net->isAudioMuted() && !saw('M', true));
    press(VK_ESCAPE);
    for (const char* item : { "sess_whiteboard_btn", "sess_tunnels_btn" }) {
        TEST_ASSERT(b.click("sess_more"));
        b.settle();
        TEST_ASSERT(b.click(item));
        b.settle();
        TEST_ASSERT(f11IsLocal());
        if (std::string(item) == "sess_tunnels_btn") { press(VK_ESCAPE); continue; }
        TEST_ASSERT(b.click("sess_more"));
        b.settle();
        TEST_ASSERT(b.click(item));
        b.settle();
    }
    press(VK_F11);
    TEST_ASSERT(arrived(VK_F11) && !b.shell.fullscreen);
    press(VK_F8);
    TEST_ASSERT(f11IsLocal());
    press(VK_F8);
    TEST_ASSERT(b.click("sess_chat"));   // the chat box has the keyboard
    b.settle();
    TEST_ASSERT(f11IsLocal());
    press('W', { VK_CONTROL });
    TEST_ASSERT(tabs() == 0 && !saw('W', true));

    connect(watched);   // the other PC only lets us watch
    TEST_ASSERT(f11IsLocal());
    b.net->disconnectViewer();
}

// What lost its shortcut is still there for the mouse, in a window and in full screen
void testUiShortcutsByMouse() {
    {
        UiBench b(5225, "session_view");
        TEST_ASSERT(b.click("sess_more"));
        b.settle();
        TEST_ASSERT(b.click("island_help_btn"));
        TEST_ASSERT(drawsText(b.settle(), "Ctrl + Alt + Enter"));
    }
    UiBench b(5226, "session_tabs_3");
    b.app->onKey({ VK_F11, 0, true, false });
    b.settle();
    auto menu = [&] {
        b.shell.clock += 4000;   // a toast over the menu takes the click, so let the last one go
        b.moveTo(640.0f, 2.0f);
        b.settle();
        const bool open = b.click("island_more_btn");
        b.settle();
        return open;
    };
    b.moveTo(640.0f, 2.0f);
    b.settle();
    const auto fs = b.app->regionRect("island_fs_btn");
    TEST_ASSERT(fs.has_value());
    if (fs) b.moveTo(fs->centerX(), fs->centerY());
    TEST_ASSERT(drawsText(b.settle(), "Leave full screen (Ctrl+Alt+Enter)"));
    auto& tabs = b.app->sessionTabsForTest();
    const uint32_t was = tabs.activeTabId();
    TEST_ASSERT(menu() && b.click("island_next_btn"));
    TEST_ASSERT(tabs.activeTabId() != was);
    TEST_ASSERT(menu() && b.click("island_end_btn"));
    TEST_ASSERT(tabs.tabCount() == 2);
    b.settle();
    TEST_ASSERT(menu() && b.click("island_new_btn"));
    b.settle();
    TEST_ASSERT(!b.has("island_fs_btn") && b.has("btn_connect"));
}

// The wider built-in font in a narrow window, and hint text on the surfaces that are always dark
void testUiWiderFont() {
    // The drawText call for these words: where, and in what colour
    auto textOf = [](const std::string& ops, const std::string& words) {
        std::pair<ui::Rect, ui::Color> t{};
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            if (line.rfind("drawText ", 0) != 0 || !line.ends_with("|" + words)) continue;
            std::sscanf(line.c_str(), "drawText %f %f %f %f", &t.first.left, &t.first.top, &t.first.right, &t.first.bottom);
            std::sscanf(line.c_str() + line.find(" c") + 2, "%f,%f,%f", &t.second.r, &t.second.g, &t.second.b);
        }
        return t;
    };

    UiBench files(5070, "drawer_file_manager");
    TEST_ASSERT(drawsText(files.settle(), "Type a path, press Enter"));
    files.w = 900.0f;
    files.h = 600.0f;
    TEST_ASSERT(drawsText(files.settle(), "Type a path"));

    UiBench picture(5071, "settings_display");
    picture.w = 900.0f;
    picture.h = 600.0f;
    const std::string cards = picture.settle();
    const auto name = textOf(cards, "Low bandwidth").first;
    const auto card = picture.app->regionRect("sett_prof_low");
    float bars = 1e9f;   // the leftmost signal bar beside the name
    std::istringstream in(cards);
    for (std::string line; std::getline(in, line);) {
        ui::Rect r{};
        if (std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) == 4 && card &&
            r.right - r.left < 3.5f && r.left > card->centerX() && card->contains(r.left, r.top)) bars = std::min(bars, r.left);
    }
    TEST_ASSERT(bars - name.left >= 105.0f && bars < 1e9f);   // Inter draws the name 97 wide, plus room to breathe

    UiBench mac(5072, "dashboard_mac_permissions");
    const std::string perms = mac.settle();
    const auto label = textOf(perms, "Screen Recording").first;
    const auto allow = mac.app->regionRect("btn_perm_screen");
    TEST_ASSERT(allow && allow->left - label.left >= 123.0f);   // 115 of words, plus room to breathe

    // Hint text on the dark console and player is readable in the light theme (WCAG AA)
    auto luminance = [](const ui::Color& c) {
        auto lin = [](float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); };
        return 0.2126f * lin(c.r) + 0.7152f * lin(c.g) + 0.0722f * lin(c.b);
    };
    for (const auto& [state, words] : { std::pair<const char*, const char*>{ "drawer_terminal", "Run a command on the remote desk." },
                                        std::pair<const char*, const char*>{ "modal_recording_player", "Open a recording to play it or save a clip." } }) {
        UiBench b(5073, state);
        const auto hint = textOf(b.settle(), words).second;
        TEST_ASSERT((luminance(hint) + 0.05f) / (luminance(ui::Color{ 28 / 255.0f, 28 / 255.0f, 30 / 255.0f, 1.0f }) + 0.05f) >= 4.5f);
    }
}

// Twice a second a picture is kept for rewind. Packing it must not hold up the window.
void testUiRewindKeepsPicturesAside() {
    UiBench b(5074, "session_view");
    const int w = 3840, h = 3840;   // square, so an old picture is easy to tell from a wide one
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>((i * 7) ^ (i >> 9));
    TEST_ASSERT(fixHWait([&] { return b.app->rewindPicturesForTest() == 1; }));   // the picture it opened with
    bool aside = false;   // a frame came back before its picture was kept
    for (size_t i = 1; i <= 4; ++i) {
        b.net->injectViewerFrameForTest(px, w, h);
        b.shell.clock += 1000;
        b.frame();
        aside = aside || b.app->rewindPicturesForTest() <= i;
        TEST_ASSERT(fixHWait([&] { return b.app->rewindPicturesForTest() == i + 1; }, 10000));
    }
    TEST_ASSERT(aside);

    auto pictureWidth = [&] {
        float width = 0.0f;
        std::istringstream in(b.settle());
        for (std::string line; std::getline(in, line);) {
            ui::Rect r{};
            if (std::sscanf(line.c_str(), "drawImage %*d %f %f %f %f", &r.left, &r.top, &r.right, &r.bottom) == 4) width = std::max(width, r.right - r.left);
        }
        return width;
    };
    auto oneSecondBack = [&] {
        b.app->applySnapshotState("session_tools");   // a new 16:9 picture, with rewind open
        b.settle();
        TEST_ASSERT(b.click("audio_pop_scrim"));
        b.settle();
        TEST_ASSERT(b.click("btn_rewind_prev"));
        return pictureWidth();
    };
    TEST_ASSERT(std::fabs(oneSecondBack() - b.h) < 2.0f);   // the kept square picture is there

    // Ended while a picture is still being packed: the next session must not show it
    b.app->applySnapshotState("session_view");
    b.net->injectViewerFrameForTest(px, w, h);
    b.shell.clock += 1000;
    b.frame();
    b.app->onCloseRequested();
    TEST_ASSERT(oneSecondBack() > b.h + 100.0f);
}

// Pointing straight at where Connect or the dots show up: they appear once and stay. They used to blink on and off for good
void testUiRowButtonsStay() {
    UiBench b(5070, "home_desks");
    const auto row = b.app->regionRect("home_row_1");
    TEST_ASSERT(row.has_value());
    if (!row) return;
    for (const char* id : { "home_conn_1", "home_more_1" }) {
        b.moveTo(row->left + 40.0f, row->centerY());
        b.settle();
        const auto r = b.app->regionRect(id);
        TEST_ASSERT(r.has_value());
        if (!r) return;
        b.moveTo(2.0f, 2.0f);
        b.settle();
        b.moveTo(r->centerX(), r->centerY());
        int changes = 0;
        bool shown = b.has(id);
        for (int i = 0; i < 90; ++i) {
            b.frame();
            if (b.has(id) != shown) {
                shown = !shown;
                ++changes;
            }
        }
        TEST_ASSERT(shown && changes == 1);
    }
}

// Bottom left: who you are, and a menu with your profile, Settings, the shortcuts, updates and help
void testUiUserPanel() {
    UiBench b(5071, "home_desks");
    const auto row = b.app->regionRect("user_panel"), desk = b.app->regionRect("desk_block");
    TEST_ASSERT(row && desk && row->top >= desk->bottom && row->bottom <= b.h && row->right <= theme::sidebarWidth);
    TEST_ASSERT(drawsText(b.frame(), "Jane") && !b.has("side_settings"));
    const char* const items[] = { "user_profile", "user_settings", "user_shortcuts", "user_updates", "user_help" };
    auto open = [&]() {
        TEST_ASSERT(b.click("user_panel"));
        b.settle();
    };
    open();
    for (const char* c : items) TEST_ASSERT(b.has(c));
    b.app->onKey(KeyEvent{ 0x1B, 0x01, true, false });
    b.settle();
    for (const char* c : items) TEST_ASSERT(!b.has(c));
    open();
    TEST_ASSERT(b.click("user_help") && drawsText(b.settle(), "Read the guide") && b.shell.openedUrls.empty());
    TEST_ASSERT(b.click("help_close"));
    b.settle();
    open();
    TEST_ASSERT(b.click("user_updates") && b.shell.updateChecks == 1);
    b.settle();
    open();
    TEST_ASSERT(b.click("user_shortcuts"));
    TEST_ASSERT(drawsText(b.settle(), "Keyboard shortcuts"));
    TEST_ASSERT(b.click("modal_sc_close"));
    b.settle();
    open();
    TEST_ASSERT(b.click("user_profile"));   // straight into the name
    b.settle();
    b.app->onText("t");
    TEST_ASSERT(drawsText(b.settle(), "Janet") && b.has("side_back"));
}

// One click between light and dark, in the top right corner of every page
void testUiThemeButton() {
    for (const char* state : { "home_desks", "settings_network", "session_view" }) {
        UiBench b(5072, state);
        const auto r = b.app->regionRect("btn_theme");
        TEST_ASSERT(r && r->bottom <= theme::barHeight && r->right > b.w - 16.0f);
        const bool dark = b.id.settings().darkTheme;
        TEST_ASSERT(b.click("btn_theme") && b.id.settings().darkTheme != dark);
        b.settle();
        TEST_ASSERT(b.click("btn_theme") && b.id.settings().darkTheme == dark);
    }
    UiBench b(5072, "session_view");
    const auto end = b.app->regionRect("sess_disconnect"), r = b.app->regionRect("btn_theme");
    TEST_ASSERT(end && r && end->right <= r->left);
}

// The left panel folds away and stays away, but never hides someone who is on this desk
void testUiSidebarCollapses() {
    UiBench b(5073, "home_desks");
    const auto before = b.app->regionRect("side_toggle"), field = b.app->regionRect("field_remote_id");
    TEST_ASSERT(before && field && b.click("side_toggle"));
    b.settle();
    TEST_ASSERT(!b.has("desk_block") && !b.has("user_panel") && b.id.settings().sidebarCollapsed);
    const auto after = b.app->regionRect("side_toggle"), wide = b.app->regionRect("field_remote_id");
    TEST_ASSERT(before && after && before->left == after->left && before->top == after->top);   // the button stays under the pointer
    TEST_ASSERT(field && wide && wide->left < field->left);
    {
        IdentityManager again(5073);
        again.loadOrCreate();
        TEST_ASSERT(again.settings().sidebarCollapsed);
    }
    b.app->switchTabForTest(ActiveTab::Settings);   // the pages of Settings live in the panel
    b.settle();
    TEST_ASSERT(b.has("side_back") && b.has("sett_page_network"));
    TEST_ASSERT(b.click("side_back"));
    b.settle();
    TEST_ASSERT(!b.has("desk_block"));
    TEST_ASSERT(b.click("side_toggle"));
    b.settle();
    TEST_ASSERT(b.has("desk_block") && !b.id.settings().sidebarCollapsed);

    UiBench g(5074, "dashboard_mic_on");
    TEST_ASSERT(g.click("side_toggle"));   // folding it on purpose is allowed; the button says someone is here
    const std::string ops = g.settle();
    const auto btn = g.app->regionRect("side_toggle");
    TEST_ASSERT(btn && !g.has("btn_disc_host"));
    bool dot = false;
    std::istringstream in(ops);
    for (std::string line; btn && std::getline(in, line);) {
        float x = 0.0f, y = 0.0f;
        if (std::sscanf(line.c_str(), "fillEllipse %f %f", &x, &y) == 2 && btn->contains(x, y)) dot = true;
    }
    TEST_ASSERT(dot);
    UiBench n(5075, "home_desks");
    TEST_ASSERT(n.click("side_toggle"));
    n.settle();
    TEST_ASSERT(!n.has("desk_block"));
    n.app->showGuestForTest("Dana");   // someone connects: the panel opens by itself
    n.settle();
    TEST_ASSERT(n.has("btn_disc_host"));
}

// Without a title bar the top of the window drags it, and its three buttons sit in the corner over everything
void testUiOwnFrame() {
    using ui::WindowArea;
    auto areaOf = [](UiBench& b, const char* id) {
        const auto r = b.app->regionRect(id);
        return r ? b.app->windowAreaAt(r->centerX(), r->centerY()) : WindowArea::Client;
    };
    for (const char* state : { "home_desks", "settings_network", "session_view", "modal_address_book", "modal_totp" }) {
        UiBench b(5076);
        b.shell.ownFrame = true;
        b.app->applySnapshotState(state);
        b.w = 900.0f;
        b.settle();
        TEST_ASSERT(areaOf(b, "win_min") == WindowArea::Minimize && areaOf(b, "win_max") == WindowArea::Maximize && areaOf(b, "win_close") == WindowArea::Close);
        const auto close = b.app->regionRect("win_close");
        TEST_ASSERT(close && close->right == b.w && close->top == 0.0f && close->width() >= 44.0f);
        TEST_ASSERT(b.app->windowAreaAt(450.0f, 400.0f) == WindowArea::Client);
    }
    UiBench b(5077);
    b.shell.ownFrame = true;
    b.app->applySnapshotState("home_desks");
    b.settle();
    TEST_ASSERT(b.app->windowAreaAt(640.0f, 12.0f) == WindowArea::Caption && b.app->windowAreaAt(120.0f, 12.0f) == WindowArea::Caption);
    TEST_ASSERT(areaOf(b, "btn_theme") == WindowArea::Client && areaOf(b, "side_toggle") == WindowArea::Client);
    const auto theme = b.app->regionRect("btn_theme"), min = b.app->regionRect("win_min");
    TEST_ASSERT(theme && min && theme->right <= min->left);
    TEST_ASSERT(b.click("user_panel"));   // an open menu closes on a click up there first
    b.settle();
    TEST_ASSERT(b.app->windowAreaAt(640.0f, 12.0f) == WindowArea::Client);
    b.app->applySnapshotState("modal_address_book");
    b.settle();
    TEST_ASSERT(b.app->windowAreaAt(300.0f, 12.0f) == WindowArea::Caption);   // a dialog does not pin the window
    b.app->applySnapshotState("session_fullscreen");
    b.settle();
    TEST_ASSERT(!b.has("win_close") && b.app->windowAreaAt(300.0f, 12.0f) == WindowArea::Client);
    UiBench other(5077, "home_desks");   // a system title bar: no second set of buttons
    TEST_ASSERT(!other.has("win_close") && other.has("btn_theme"));
}

// A still window is not drawn over and over: the caret and the dot get a few frames a second, a window behind others one,
// and a connected session where nothing happens no more than that. What moves gets every tick.
void testUiStillWindowRests() {
    auto redrawsPerSecond = [](UiBench& b) {
        b.app->onTick();
        b.settle();
        b.shell.redraws = 0;
        for (int i = 0; i < 200; ++i) {   // two seconds
            b.shell.clock += 10;
            b.app->onTick();
        }
        return b.shell.redraws / 2;
    };
    UiBench home(5078, "home_desks");
    const int still = redrawsPerSecond(home);
    TEST_ASSERT(still >= 6 && still <= 9);
    home.shell.foreground = false;
    TEST_ASSERT(redrawsPerSecond(home) == 1);

    UiSession s(5079);
    s.b.shell.clock += 10000;   // the greeting is gone
    TEST_ASSERT(redrawsPerSecond(s.b) <= 9);
    s.b.net->whiteboardManager().setLaserPointer(0.5f, 0.5f);   // it fades by itself
    s.b.shell.redraws = 0;
    s.b.app->onTick();
    TEST_ASSERT(s.b.shell.redraws >= 1);
    s.host.close();   // reconnecting: the ring turns
    TEST_ASSERT(fixHWait([&] { return s.b.net->viewerStats().state != ViewerConnectionState::Connected; }, 5000));
    s.b.app->onTick();
    s.b.shell.redraws = 0;
    for (int i = 0; i < 10; ++i) s.b.app->onTick();
    TEST_ASSERT(s.b.shell.redraws >= 10);
}

// A wrong two-factor code says so in the dialog instead of just waiting for another
void testUiWrongTwoFactorCode() {
    UiBench b(5080);
    FixHListener l;
    FixHWire host;
    TEST_ASSERT(b.net->startViewerOnly());
    b.app->connectTo("127.0.0.1:" + std::to_string(l.port));
    uint8_t mode = 0;
    std::string digest;
    const uintptr_t s = l.accept(15000);
    TEST_ASSERT(s != ~uintptr_t(0) && host.loginAsHost(s, 500000026ULL, AuthResultCode::TotpInvalid, mode, digest));
    TEST_ASSERT(fixHWait([&] { return b.net->isWaitingForTotp(); }, 5000));
    TEST_ASSERT(fixHWait([&] { b.app->onTick(); 
        const std::string f = b.settle();
        const size_t dialog = f.find("Enter the verification code");   // the page behind it says so too, dimmed
        return dialog != std::string::npos && f.find("Incorrect code. Try again.", dialog) != std::string::npos; }, 3000));
    b.net->disconnectViewer();
}

// Files has company: what else works without a session is one click away, and only the row that is open is lit
void testUiToolsGroup() {
    UiBench b(5081, "home_desks");
    TEST_ASSERT(drawsText(b.settle(), "Tools"));
    TEST_ASSERT(b.click("side_recordings"));
    TEST_ASSERT(drawsText(b.settle(), "Open a recording to play it or save a clip."));
    b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    b.settle();

    auto litRow = [&b](const char* id) {   // the sliding highlight covers this row
        const auto r = b.app->regionRect(id);
        std::istringstream in(b.settle());
        float l = 0, t = 0;
        for (std::string line; r && std::getline(in, line);)
            if (std::sscanf(line.c_str(), "fillRoundRect %f %f", &l, &t) == 2 && l == 10.0f && std::abs(t - r->top) < 0.6f) return true;
        return false;
    };
    TEST_ASSERT(litRow("side_desks_All") && !litRow("side_group"));
    TEST_ASSERT(b.click("user_panel"));
    b.settle();
    TEST_ASSERT(b.click("user_settings"));
    b.settle();
    TEST_ASSERT(b.click("side_back"));
    b.settle();
    TEST_ASSERT(b.click("side_group"));
    TEST_ASSERT(drawsText(b.settle(), "Select paired desks on this network to control them together."));
    TEST_ASSERT(litRow("side_group") && !litRow("side_desks_All"));
    TEST_ASSERT(b.click("side_desks_All"));
    TEST_ASSERT(litRow("side_desks_All") && !litRow("side_group"));
}

// A release can say in its notes which version is the oldest still allowed
void testUiMandatoryUpdate() {
    using U = AutoUpdater;
    const std::string line = "Text\n<!-- cppdesk-required: 1.1.4 -->\nMore";
    TEST_ASSERT(U::mustUpdate(line, "1.1.3", "1.1.4") && U::mustUpdate(line, "1.1.2", "1.2.0"));   // also when a later release repeats it
    TEST_ASSERT(!U::mustUpdate(line, "1.1.4", "1.2.0"));                                            // new enough
    TEST_ASSERT(!U::mustUpdate(line, "1.1.2", "1.1.3"));                                            // no release to go to
    TEST_ASSERT(U::mustUpdate("<!-- cppdesk-required: 1.1.4 -->\r\nText", "1.1.3", "1.1.4"));
    // The title of somebody's pull request ends up in generated notes: only a line of its own counts
    TEST_ASSERT(!U::mustUpdate("* fix <!-- cppdesk-required: 1.1.4 --> by x", "1.1.3", "1.1.4"));
    for (const char* bad : { "", "Text", "<!-- cppdesk-required:", "<!-- cppdesk-required: -->", "<!-- cppdesk-required: soon -->" })
        TEST_ASSERT(!U::mustUpdate(bad, "1.1.3", "1.1.4"));

    UiBench b(5082, "home_desks");
    UpdateInfo info;
    info.success = info.checkSucceeded = info.updateRequired = true;
    info.latestVersion = "9.9.9";
    info.directDownloadUrl = "https://github.com/oocsng/cppdesk/releases/download/v9.9.9/CppDesk.exe";
    b.app->onUpdateCheckDone(info, false);
    b.app->onTick();
    TEST_ASSERT(!drawsText(b.settle(), "Update required"));   // an ordinary release stays advice

    // A session is not cut off: the lock comes when it ends
    FixHListener peer;
    TEST_ASSERT(b.net->startViewerOnly() && b.net->connectToRemote("127.0.0.1:" + std::to_string(peer.port), ""));
    info.mandatory = true;
    b.app->onUpdateCheckDone(info, false);
    b.app->onTick();
    TEST_ASSERT(!drawsText(b.settle(), "Update required"));
    b.net->disconnectViewer();
    TEST_ASSERT(fixHWait([&] { return !b.net->isViewerActive(); }, 5000));
    b.app->onTick();
    const std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, "Update required") && drawsText(ops, "Download and update") && drawsText(ops, "Exit CppDesk"));
    b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
    b.click("side_files");
    TEST_ASSERT(drawsText(b.settle(), "Update required") && !drawsText(b.settle(), "Choose files\xE2\x80\xA6"));
    TEST_ASSERT(b.click("update_modal_download"));
    TEST_ASSERT(b.shell.updateDownloads.size() == 1);
}

void testMinimalUi() {
    std::cout << "[MINIMAL UI] The 1.1.0 look..." << std::endl;
    testUiSwitchGlides();
    testUiSegmentSlides();
    testUiTextSize();
    testUiClosingMenuIsDead();
    testUiHoverNames();
    testUiSidebarKeepsTheGuest();
    testUiSidebarNavigates();
    testUiDeskPopover();
    testUiHomePassword();
    testUiHomeMoreMenu();
    testUiRowsGlide();
    testUiSessionBar();
    testUiSessionBarWhenBusy();
    testUiSessionSidebar();
    testUiSessionPicture();
    testUiSessionStates();
    testUiSettingsPages();
    testUiPictureSettings();
    testUiSettingsScroll();
    testUiSettingsSafety();
    testUiLongTextInField();
    testUiFullScreenBar();
    testUiDialogFades();
    testUiReviewFindings();
    testUiSmallThings();
    testUiRelaySwitch();
    testUiTabKeepsItsPc();
    testUiPrivacyScreen();
    testUiHostCannot();
    testUiSessionLockSetting();
    testUiShortcutsGoRemote();
    testUiShortcutsByMouse();
    testUiWiderFont();
    testUiRewindKeepsPicturesAside();
    testUiRowButtonsStay();
    testUiUserPanel();
    testUiThemeButton();
    testUiSidebarCollapses();
    testUiOwnFrame();
    testUiStillWindowRests();
    testUiWrongTwoFactorCode();
    testUiToolsGroup();
    testUiMandatoryUpdate();
}
