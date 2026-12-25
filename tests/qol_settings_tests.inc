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

} // namespace

void testQolSettings() {
    std::cout << "[QOL SETTINGS] Settings, recordings and connecting..." << std::endl;
    testSetRecordingPlayer();
    testSetVolume();
}
