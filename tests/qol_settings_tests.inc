// Settings, recordings and connecting: small things that make them quicker to use.
namespace {

void testSetRecordingPlayer() {
    UiBench b(5601);
    QolFolder folder(b, "cppdesk_qol2_player");
    std::filesystem::create_directories(folder.dir);
    const std::string in = (folder.dir / "in.avi").string();
    {
        uint64_t now = 1000;
        SessionRecorder rec;
        TEST_ASSERT(rec.startRecording(in, 16, 16, 30, [&now] { return now; }));
        for (int i = 0; i < 30; ++i) {
            rec.pushFrame(std::vector<uint8_t>(16 * 16 * 4, static_cast<uint8_t>(i * 8)).data(), 16, 16);
            now += 100;
            std::this_thread::sleep_for(std::chrono::milliseconds(3));   // the file is written in the background
        }
        rec.stopRecording();
    }
    b.shell.pickPath = in;
    TEST_ASSERT(b.click("field_remote_id"));
    TEST_ASSERT(b.click("side_recordings"));
    b.settle();
    TEST_ASSERT(b.click("player_open_btn"));
    b.settle();
    unsigned total = 0;
    auto at = [&] {
        const std::string ops = b.frame();
        unsigned cur = 0;
        const size_t p = ops.find("   Frame ");
        if (p == std::string::npos || std::sscanf(ops.c_str() + p, " Frame %u / %u", &cur, &total) != 2) return 0u;
        return cur;
    };
    TEST_ASSERT(at() == 1 && total > 30);
    qolPress(b, VK_RIGHT);
    qolPress(b, VK_RIGHT);
    TEST_ASSERT(at() == 3);
    qolPress(b, VK_LEFT);
    TEST_ASSERT(at() == 2);
    qolPress(b, VK_END);
    TEST_ASSERT(at() == total);
    qolPress(b, VK_RIGHT);
    TEST_ASSERT(at() == total);
    qolPress(b, VK_HOME);
    TEST_ASSERT(at() == 1);

    // Space plays, from the start when it is at the end, and stops. Held down it is one press.
    auto moves = [&] {
        const unsigned was = at();
        return fixHWait([&] { return at() != was; }, 600);
    };
    qolPress(b, VK_END);
    qolPress(b, VK_SPACE);
    b.app->onText(" ");
    TEST_ASSERT(at() < total && moves());
    qolPress(b, VK_SPACE);
    TEST_ASSERT(!moves());
    for (int i = 0; i < 2; ++i) b.app->onKey({ VK_SPACE, 0, true, false });
    b.app->onKey({ VK_SPACE, 0, false, false });
    TEST_ASSERT(moves());
    qolPress(b, VK_SPACE);

    // Not with Ctrl, and not under another dialog
    qolPress(b, VK_HOME);
    qolPress(b, VK_RIGHT, { VK_CONTROL });
    TEST_ASSERT(at() == 1);
    qolPress(b, 'P', { VK_CONTROL, VK_SHIFT });
    b.settle();
    qolPress(b, VK_END);
    TEST_ASSERT(at() == 1);
    qolPress(b, VK_ESCAPE);
    b.settle();
    qolPress(b, VK_RIGHT);
    TEST_ASSERT(at() == 2);

    // Clips and snapshots are named by date and time, none is lost, and the toast opens their folder
#if defined(_WIN32)
    const std::string snapExt = ".png";
#else
    const std::string snapExt = ".bmp";
#endif
    for (const auto& [button, prefix, ext] : { std::tuple{ "player_trim_export", std::string("Clip_"), std::string(".avi") },
                                               std::tuple{ "player_snapshot", std::string("Snapshot_"), snapExt } }) {
        for (int i = 0; i < 3; ++i) TEST_ASSERT(b.click(button));
        std::vector<std::string> made;
        for (const auto& f : folder.files()) if (f.starts_with(prefix)) made.push_back(f);
        TEST_ASSERT(made.size() == 3);
        int y = 0, mo = 0, d = 0, h = 0, mi = 0, se = 0;
        for (const auto& f : made) TEST_ASSERT(std::sscanf(f.c_str() + prefix.size(), "%4d-%2d-%2d_%2d-%2d-%2d", &y, &mo, &d, &h, &mi, &se) == 6 && y >= 2025 && f.ends_with(ext));
        b.settle();
        const size_t opened = b.shell.openedFolders.size();
        TEST_ASSERT(b.click("toast_action"));
        TEST_ASSERT(b.shell.openedFolders.size() == opened + 1 && b.shell.openedFolders.back() == folder.dir);
        b.settle();
    }

    // Nothing was typed in the box behind the player
    b.app->onText("5");
    qolPress(b, VK_ESCAPE);
    TEST_ASSERT(drawsText(b.settle(), "Desk ID or name"));
}

void testSetVolume() {
    UiBench b(5602, "session_view");
    b.net->setAudioVolume(50);
    auto wheel = [&](const char* id, float dy) {
        const auto r = b.app->regionRect(id);
        TEST_ASSERT(r.has_value());
        if (r) b.app->onWheel(0.0f, dy, r->centerX(), r->centerY());
        return b.net->audioVolume();
    };
    TEST_ASSERT(wheel("sess_audio_btn", 120.0f) == 55 && wheel("sess_audio_btn", -120.0f) == 50);
    TEST_ASSERT(wheel("sess_audio_btn", 40.0f) == 50 && wheel("sess_audio_btn", 40.0f) == 50 && wheel("sess_audio_btn", 40.0f) == 55);   // a touchpad sends parts
    TEST_ASSERT(wheel("sess_chat", 120.0f) == 55);
    const auto button = b.app->regionRect("sess_audio_btn");
    TEST_ASSERT(b.click("sess_audio_btn"));
    b.settle();
    TEST_ASSERT(wheel("audio_pop_slider", 240.0f) == 65 && wheel("audio_pop_mute_btn", -120.0f) == 60);
    b.app->onWheel(0.0f, 120.0f, button->centerX(), button->centerY());   // still the sound button, under the open slider's cover
    TEST_ASSERT(b.net->audioVolume() == 65);
    b.net->setAudioMuted(true);
    TEST_ASSERT(wheel("audio_pop_slider", -120.0f) == 60 && b.net->isAudioMuted());
    TEST_ASSERT(wheel("audio_pop_slider", 120.0f) == 65 && !b.net->isAudioMuted());

    // The slider follows the pointer while it is held, also past its ends, and not after
    auto drag = [&](UiBench& u, const char* id, auto value) {
        const auto r = u.app->regionRect(id);
        TEST_ASSERT(r.has_value());
        if (!r) return;
        const float y = r->centerY();
        u.shell.held = { VK_LBUTTON };
        u.moveTo(r->left + 9.0f, y);
        u.app->onMouseButton(MouseButtonId::Left, true, r->left + 9.0f, y);
        u.settle();
        TEST_ASSERT(u.net->audioVolume() <= 2);
        u.moveTo(r->centerX(), y);
        u.settle();
        TEST_ASSERT(std::abs(u.net->audioVolume() - 50) <= 1);
        u.moveTo(r->right + 200.0f, y + 90.0f);
        u.settle();
        TEST_ASSERT(u.net->audioVolume() == 100);
        u.shell.held.clear();
        u.app->onMouseButton(MouseButtonId::Left, false, r->right + 200.0f, y + 90.0f);
        TEST_ASSERT(value() == 100);
        u.moveTo(r->centerX(), y);
        TEST_ASSERT(u.net->audioVolume() == 100);
    };
    drag(b, "audio_pop_slider", [&] { return b.net->audioVolume(); });
    b.settle();
    TEST_ASSERT(b.has("audio_pop_slider"));   // letting go outside does not close it

    UiBench p(5603, "settings_display");
    p.h = 1600.0f;
    p.settle();
    drag(p, "sett_audio_vol_slider", [&] { return static_cast<int>(p.id.settings().defaultAudioVolume); });
    TEST_ASSERT(drawsText(p.settle(), "100%"));
}

// A desk of the test's own that wants a password and, if asked, a code
struct SetLockedHost {
    FixHHost host;
    SetLockedHost(int inst, bool code) : host(inst) {
        host.id.setUnattendedEnabled(true);
        host.id.setUnattendedPassword("Qol-Secret#26");
        if (code) {
            host.id.totpManager().generateNewSecret();
            AppSettings s = host.id.settings();
            s.totpSecret = host.id.totpManager().getSecretBase32();
            s.totpEnabled = true;
            host.id.updateSettings(s);
        }
        TEST_ASSERT(host.net->start());
    }
    ~SetLockedHost() { host.net->stop(); }
    // Types the address and a password on Home. A second tab keeps the failed one on screen.
    bool dial(UiBench& b, const std::string& password, bool secondTab = true) {
        if (secondTab && b.app->sessionTabsForTest().tabCount() == 0) {
            b.app->connectTo("127.0.0.1:1");   // fixed-port-ok: nothing answers there
            TEST_ASSERT(waitFor(b, ViewerConnectionState::Error));
        }
        b.settle();
        if (!b.click("field_remote_id")) return false;
        b.app->onText("\x01" "127.0.0.1:" + std::to_string(host.net->hostListenPort()));
        b.settle();
        if (!b.click("field_remote_pw")) return false;
        b.app->onText(password + "\r");
        return true;
    }
    static bool waitFor(UiBench& b, ViewerConnectionState state) {
        const bool ok = fixHWait([&] { return b.net->viewerStats().state == state; }, 8000);
        b.app->onTick();
        b.settle();
        return ok;
    }
};

// With one tab the app goes back to Home, so the message there has the button
void testSetTryAgainFromHome() {
    {
        SetLockedHost host(5616, true);
        UiBench b(5617);
        b.net->setClipboardSyncEnabled(false);
        TEST_ASSERT(b.net->startViewerOnly() && host.dial(b, "Qol-Secret#26", false));
        const auto& tabs = b.app->sessionTabsForTest();
        for (int i = 0; i < 2; ++i) {   // it can fail, and be tried again, more than once
            TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));
            TEST_ASSERT(b.settle().find(" needs a code\n") != std::string::npos && tabs.tabCount() == 1);   // the session view
            qolPress(b, VK_ESCAPE);
            TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Error));
            TEST_ASSERT(b.has("field_remote_id") && drawsText(b.settle(), "Try again"));
            const auto r = b.app->regionRect("toast_action");
            TEST_ASSERT(b.click("toast_action"));
            b.frame();
            if (r) {   // a double click
                b.app->onMouseButton(MouseButtonId::Left, true, r->centerX(), r->centerY());
                b.app->onMouseButton(MouseButtonId::Left, false, r->centerX(), r->centerY());
            }
        }
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));
        b.net->disconnectViewer();
    }
    SetLockedHost host(5618, false);
    UiBench b(5619);
    TEST_ASSERT(b.net->startViewerOnly() && host.dial(b, "wrong", false));
    TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Error));
    TEST_ASSERT(b.has("field_remote_id") && b.has("toast") && !b.has("toast_action"));
    b.net->disconnectViewer();
}

// A desk that says no before the login: with another version nothing but an update helps
void testSetRefusedEarly() {
    UiBench b(5620);
    TEST_ASSERT(b.net->startViewerOnly());
    for (const auto answer : { AuthResultCode::ProtocolError, AuthResultCode::HostBusy }) {
        FixHListener l;
        FixHWire w;
        b.app->connectTo("127.0.0.1:" + std::to_string(l.port));
        w.sock = l.accept(8000);
        FrameHeader h{};
        std::vector<uint8_t> p;
        TEST_ASSERT(w.readable(5000) && NetworkEngine::recvFrame(w.sock, h, p));
        ByteWriter no;
        no.writeU8(static_cast<uint8_t>(answer));
        no.writeU8(0);
        no.writeString("The desk said no.");
        TEST_ASSERT(NetworkEngine::sendFrame(w.sock, PacketType::AUTH_RESULT, 0, no.buffer().data(), no.buffer().size(), w.mu));
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Error));
        TEST_ASSERT(b.net->viewerStats().statusMessage == "The desk said no.");
        TEST_ASSERT(b.net->viewerStats().retryHelps == (answer == AuthResultCode::HostBusy));
    }
    b.net->disconnectViewer();
}

// The code is on its way when the person presses Esc: the answer no longer lets them in
void testSetCancelWhileChecking() {
    FixHHost me(5621);
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l;
    FixHWire host;
    uint8_t mode = 0;
    std::string digest;
    me.net->connectToRemote("127.0.0.1:" + std::to_string(l.port), "");
    TEST_ASSERT(host.loginAsHost(l.accept(8000), 500000041ULL, AuthResultCode::TotpRequired, mode, digest));
    TEST_ASSERT(fixHWait([&] { return me.net->isWaitingForTotp(); }, 5000));
    me.net->submitViewerTotpCode("123456");
    TEST_ASSERT(host.waitFor(PacketType::TOTP_VERIFY, 5000));
    me.net->cancelViewerTotp();
    ByteWriter yes;
    yes.writeU8(static_cast<uint8_t>(AuthResultCode::Accepted));
    yes.writeU8(PERM_ALL);
    yes.writeString("");
    TEST_ASSERT(host.send(PacketType::AUTH_RESULT, yes.buffer()));
    TEST_ASSERT(fixHWait([&] { return me.net->viewerStats().state == ViewerConnectionState::Error; }, 3000));
    me.net->disconnectViewer();
}

// The link drops while a code is checked, and the next question comes before anything was drawn
void testSetCodeAskedAgainUnseen() {
    UiBench b(5622);
    TEST_ASSERT(b.net->startViewerOnly());
    FixHListener l;
    FixHWire host;
    uint8_t mode = 0;
    std::string digest;
    auto serve = [&](AuthResultCode answer) {
        const uintptr_t s = l.accept(10000);
        return s != ~uintptr_t(0) && host.loginAsHost(s, 500000042ULL, answer, mode, digest);
    };
    b.app->connectTo("127.0.0.1:" + std::to_string(l.port));
    TEST_ASSERT(serve(AuthResultCode::Accepted) && SetLockedHost::waitFor(b, ViewerConnectionState::Connected));
    host.close();
    TEST_ASSERT(serve(AuthResultCode::TotpRequired) && SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));
    b.app->onText("123456");
    TEST_ASSERT(host.waitFor(PacketType::TOTP_VERIFY, 5000));
    host.close();
    TEST_ASSERT(serve(AuthResultCode::TotpRequired) && fixHWait([&] { return b.net->isWaitingForTotp(); }, 5000));
    b.settle();
    b.app->onText("654321");
    TEST_ASSERT(host.waitFor(PacketType::TOTP_VERIFY, 3000));
    const auto left = std::chrono::steady_clock::now();   // that desk answers nothing any more: leaving does not wait for it
    b.net->disconnectViewer();
    TEST_ASSERT(std::chrono::steady_clock::now() - left < std::chrono::seconds(5));
}

void testSetTryAgain() {
    {
        SetLockedHost host(5604, true);
        UiBench b(5605);
        b.net->setClipboardSyncEnabled(false);
        TEST_ASSERT(b.net->startViewerOnly() && host.dial(b, "Qol-Secret#26"));
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));
        qolPress(b, VK_ESCAPE);   // no code at hand
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Error));
        const auto& tabs = b.app->sessionTabsForTest();
        const uint32_t id = tabs.activeTabId();
        TEST_ASSERT(b.has("sess_state_close") && b.settle().find("Qol-Secret") == std::string::npos);
        const auto r = b.app->regionRect("sess_state_retry");
        TEST_ASSERT(r.has_value());
        for (int i = 0; r && i < 2; ++i) {   // a double click, on the side where Cancel comes next
            b.moveTo(r->right - 8.0f, r->centerY());
            b.app->onMouseButton(MouseButtonId::Left, true, r->right - 8.0f, r->centerY());
            b.app->onMouseButton(MouseButtonId::Left, false, r->right - 8.0f, r->centerY());
            b.frame();
        }
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));   // the password was right again
        TEST_ASSERT(tabs.tabCount() == 2 && tabs.activeTabId() == id);
        b.net->disconnectViewer();
    }
    {   // The same wrong password again would only be wrong again
        SetLockedHost host(5606, false);
        UiBench b(5607);
        TEST_ASSERT(b.net->startViewerOnly() && host.dial(b, "wrong"));
        TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Error));
        TEST_ASSERT(b.has("sess_state_close") && !b.has("sess_state_retry"));
        b.net->disconnectViewer();
    }
    UiBench w(5608, "session_waiting");
    TEST_ASSERT(w.has("sess_state_close") && !w.has("sess_state_retry"));
}

void testSetForgetAsks() {
    UiBench b(5609, "settings_permissions_paired");
    b.h = 2000.0f;
    b.settle();
    TEST_ASSERT(!b.id.pairedHosts().empty());
    if (b.id.pairedHosts().empty()) return;
    const uint64_t desk = b.id.pairedHosts().front().deskId;
    const std::string forget = "forget_host_" + std::to_string(desk);
    auto paired = [&] {
        const auto all = b.id.pairedHosts();
        return std::any_of(all.begin(), all.end(), [&](const PairedPeer& p) { return p.deskId == desk; });
    };
    TEST_ASSERT(b.click(forget) && paired());
    b.settle();
    TEST_ASSERT(!b.has(forget) && b.click("sett_ask_no"));
    b.settle();
    TEST_ASSERT(paired() && b.click(forget));
    b.settle();
    TEST_ASSERT(b.click("sett_ask_yes") && !paired());
    b.settle();
    TEST_ASSERT(!b.has("sett_ask_yes"));
}

void testSetTwoFactorAsks() {
    UiBench b(5610, "settings_2fa");
    b.h = 2000.0f;
    b.settle();
    TEST_ASSERT(b.click("sett_totp_regen"));   // off: a new key takes nothing away
    b.settle();
    TEST_ASSERT(!b.has("sett_ask_yes"));
    auto change = [&](auto how) { AppSettings s = b.id.settings(); how(s); b.id.updateSettings(s); };
    auto on = [&] { return b.id.settings().totpEnabled; };
    change([](AppSettings& s) { s.totpEnabled = true; });
    b.settle();
    const std::string key = b.id.settings().totpSecret;
    for (const char* id : { "sett_totp_enable", "sett_totp_regen" }) {
        TEST_ASSERT(b.click(id) && on() && b.id.settings().totpSecret == key);
        b.settle();
        TEST_ASSERT(b.click("sett_ask_no") && on());
        b.settle();
        TEST_ASSERT(b.click(id) && on());
        b.settle();
        TEST_ASSERT(b.click("sett_ask_yes") && !on());
        TEST_ASSERT((b.id.settings().totpSecret == key) == (std::string(id) == "sett_totp_enable"));
        change([&](AppSettings& s) { s.totpEnabled = true; s.totpSecret = key; });
        b.settle();
        TEST_ASSERT(!b.has("sett_ask_yes"));
    }
}

void testSetNetworkPage() {
    UiBench b(5611, "settings_network");
    auto unsaved = [&] { return drawsText(b.settle(), "Not saved yet"); };
    TEST_ASSERT(!unsaved());
    TEST_ASSERT(b.click("field_stun_srv_sett"));
    b.app->onText("x");
    TEST_ASSERT(unsaved());
    b.app->onText("\b");
    TEST_ASSERT(!unsaved());
    TEST_ASSERT(b.click("sett_pre_lan") && unsaved());

    // Enter in any of the boxes saves the whole page, as the button does
    TEST_ASSERT(b.click("field_stun_srv_sett"));
    b.app->onText("\x01stun.test:1\r");
    TEST_ASSERT(b.id.settings().stunServer == "stun.test:1" && b.id.settings().relayMode == 2 && !unsaved());
    TEST_ASSERT(b.click("field_relay_key_sett"));
    b.app->onText("\x01" "key-1\r");
    TEST_ASSERT(b.id.settings().relayAuthKey == "key-1" && !unsaved());
    b.app->onText("2");
    TEST_ASSERT(b.click("field_relay_srv_sett"));
    b.app->onText("\x01" "10.0.0.9:50999\r");
    TEST_ASSERT(b.id.settings().relayServer == "10.0.0.9:50999" && b.id.settings().relayAuthKey == "key-12" && !unsaved());
    b.app->onText("\x01\r");
    TEST_ASSERT(b.id.settings().relayServer.empty() && !unsaved());
    b.shell.held.insert(VK_RETURN);   // held down it saves, and reconnects, once
    b.app->onText("a\r");
    TEST_ASSERT(!unsaved());
    b.app->onText("b\r");
    TEST_ASSERT(unsaved());
}

void testSetWindowTitles() {
    UiBench b(5612, "settings_privacy");
    b.h = 2000.0f;
    b.settle();
    TEST_ASSERT(b.click("field_cloak_keywords"));
    b.app->onText("\x01vault, bank\r");
    TEST_ASSERT(b.id.settings().privacyCloakKeywords == "vault, bank" && drawsText(b.settle(), "Window titles saved"));
}

void testSetCodeSendsItself() {
    const QolClipboard clipboard;   // before the login begins, which waits only so long
    SetLockedHost host(5613, true);
    UiBench b(5614);
    b.net->setClipboardSyncEnabled(false);
    TEST_ASSERT(b.net->startViewerOnly() && host.dial(b, "Qol-Secret#26"));
    TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::WaitingTotp));
    const std::string right = host.host.id.totpManager().generateCode();
    int wrong = 0;
    for (const char* code : { "111111", "222222" }) {
        if (right == code) continue;
        ++wrong;
        b.app->onText(std::string(code, 5));
        b.settle();
        TEST_ASSERT(b.net->viewerStats().statusMessage != "Checking the code...");
        b.app->onText(code + 5);
        b.app->onText("\r");   // out of habit: sent once all the same
        TEST_ASSERT(fixHWait([&] { return b.net->viewerStats().statusMessage.starts_with("Incorrect"); }, 5000));
        const std::string ops = b.settle();
        TEST_ASSERT(drawsText(ops, "000000") && !drawsText(ops, code) && drawsText(ops, "Incorrect code. Try again."));   // an empty box
        b.app->onText("\r");
        TEST_ASSERT(drawsText(b.settle(), "Incorrect code. Try again."));
    }
    TEST_ASSERT(wrong > 0);
    ClipboardManager::setClipboardUtf8(right.substr(0, 3) + " " + right.substr(3));
    b.app->onText("\x16");
    TEST_ASSERT(SetLockedHost::waitFor(b, ViewerConnectionState::Connected));   // three tries are all it allows
    b.net->disconnectViewer();
}

void testSetGroupCount() {
    for (const float w : { 1280.0f, 900.0f }) {
        UiBench b(5615, "fleet_grid");
        b.w = w;
        TEST_ASSERT(drawsText(b.settle(), "2 of 4 live"));
    }
}

} // namespace

void testQolSettings() {
    std::cout << "[QOL SETTINGS] Settings, recordings and connecting..." << std::endl;
    testSetRecordingPlayer();
    testSetVolume();
    testSetTryAgain();
    testSetTryAgainFromHome();
    testSetRefusedEarly();
    testSetCancelWhileChecking();
    testSetCodeAskedAgainUnseen();
    testSetForgetAsks();
    testSetTwoFactorAsks();
    testSetNetworkPage();
    testSetWindowTitles();
    testSetCodeSendsItself();
    testSetGroupCount();
}
