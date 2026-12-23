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
    UiBench b(5002, "settings_display");
    // The raised pill under the chosen segment
    auto pill = [&](const std::string& ops) {
        const auto first = b.app->regionRect("sett_sc_fit"), last = b.app->regionRect("sett_sc_orig");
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
    TEST_ASSERT(b.click("sett_sc_orig"));
    b.frame(0.128);
    std::string ops;
    for (int i = 0; i < 5; ++i) ops = b.frame();
    const auto m = pill(ops), z = pill(b.settle());
    const auto target = b.app->regionRect("sett_sc_orig");
    TEST_ASSERT(m && z && target);
    if (a && m && z && target) {
        TEST_ASSERT(m->left > a->left + 4.0f && m->left < z->left - 4.0f);
        TEST_ASSERT(std::fabs(z->left - target->left) < 1.0f);
    }
}

// A control without words shows its name after a short rest of the pointer, on every screen
void testUiHoverNames() {
    UiBench b(5003, "settings_permissions");
    const auto row = b.app->regionRect("sett_auto_accept");
    TEST_ASSERT(row.has_value());
    if (!row) return;
    const std::string help = "Skip the prompt. Anyone with the password or code gets in.";
    auto tips = [&](const std::string& ops) { return ops.find(" Tooltip ") != std::string::npos && drawsText(ops, help); };
    b.moveTo(row->centerX(), row->centerY());
    std::string ops;
    for (int i = 0; i < 12; ++i) ops = b.frame();
    TEST_ASSERT(!tips(ops));
    ops = b.settle();
    TEST_ASSERT(tips(ops));
    b.moveTo(2.0f, 799.0f);
    TEST_ASSERT(!tips(b.settle()));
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
    TEST_ASSERT(!b.has("side_settings"));
    b.moveTo(100.0f, 60.0f);
    for (int i = 0; i < 12; ++i) b.app->onWheel(0.0f, -120.0f, 100.0f, 60.0f);
    b.settle();
    TEST_ASSERT(b.has("side_settings") && b.has("btn_disc_host"));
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
    TEST_ASSERT(b.click("side_settings"));
    TEST_ASSERT(!drawsText(b.settle(), "Desk ID or name") && !b.has("btn_connect"));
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

void testMinimalUi() {
    std::cout << "[MINIMAL UI] The 1.1.0 look..." << std::endl;
    testUiSwitchGlides();
    testUiSegmentSlides();
    testUiHoverNames();
    testUiSidebarKeepsTheGuest();
    testUiSidebarNavigates();
    testUiDeskPopover();
    testUiHomePassword();
    testUiHomeMoreMenu();
    testUiRowsGlide();
}
