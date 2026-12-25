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

} // namespace

void testQolSettings() {
    std::cout << "[QOL SETTINGS] Settings, recordings and connecting..." << std::endl;
    testSetRecordingPlayer();
}
