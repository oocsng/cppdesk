// Files, chat and tools in the side panel: small things that make them quicker to use.
namespace {

std::string qolUtf8(const std::filesystem::path& p) {
    const std::u8string s = p.u8string();
    return { s.begin(), s.end() };
}

// A folder of the test's own: "sub" with inner.txt, and f00.txt to f29.txt
struct QolTree {
    std::filesystem::path dir;
    explicit QolTree(const std::string& name) : dir(std::filesystem::temp_directory_path() / name) {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir / "sub", ec);
        add("sub/inner.txt");
        for (int i = 0; i < 30; ++i) add(std::string(i < 10 ? "f0" : "f") + std::to_string(i) + ".txt");
    }
    ~QolTree() {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
    void add(const std::string& name) const { std::ofstream(dir / name) << "x"; }
};

// Types the folder into the path box of a side: l is this desk, r the remote one
void qolGoTo(UiBench& b, const std::string& side, const std::filesystem::path& dir) {
    TEST_ASSERT(b.click("fm_" + side + "_path"));
    b.app->onText("\x01" + qolUtf8(dir) + "\r");
    b.settle();
}

bool qolTwice(UiBench& b, const std::string& id) {
    b.shell.clock += 1000;   // not a double click with the one before
    return b.click(id) && b.click(id);
}

void testQolExplorerKeys() {
    UiBench b(5541, "drawer_file_transfer");
    const QolTree t("cppdesk_qol_tree");
    TEST_ASSERT(b.click("drawer_tab_filemgr"));
    b.settle();
    qolGoTo(b, "l", t.dir);
    auto selected = [&](const std::string& name) { return b.settle().find("|" + name + "  ") != std::string::npos; };   // the line under the list
    qolKey(b, VK_DOWN);   // the path box has the cursor
    qolKey(b, VK_DELETE);
    TEST_ASSERT(drawsText(b.settle(), "31 items") && !b.has("modal_fileaction_confirm"));

    TEST_ASSERT(b.click("fm_l_row_2"));
    TEST_ASSERT(selected("f00.txt"));
    qolKey(b, VK_DOWN);
    TEST_ASSERT(selected("f01.txt"));
    qolKey(b, VK_UP);
    TEST_ASSERT(selected("f00.txt"));
    TEST_ASSERT(!b.has("fm_l_row_31"));
    qolKey(b, VK_END);
    TEST_ASSERT(selected("f29.txt") && b.has("fm_l_row_31"));
    qolKey(b, VK_DOWN);
    TEST_ASSERT(selected("f29.txt"));
    qolKey(b, VK_HOME);
    b.settle();
    TEST_ASSERT(b.has("fm_l_row_0"));
    qolKey(b, VK_DOWN);
    qolKey(b, VK_RETURN);   // the folder "sub"
    TEST_ASSERT(drawsText(b.settle(), "inner.txt"));
    qolKey(b, VK_BACK);
    TEST_ASSERT(drawsText(b.settle(), "31 items"));
    t.add("new.txt");
    qolKey(b, VK_F5);
    TEST_ASSERT(drawsText(b.settle(), "32 items"));

    b.shell.clock += 1000;
    TEST_ASSERT(b.click("fm_l_row_2"));
    qolKey(b, VK_F2);
    b.settle();
    TEST_ASSERT(b.has("field_fileaction_rename"));
    qolKey(b, VK_ESCAPE);
    b.settle();
    qolKey(b, VK_DELETE);
    qolKey(b, VK_RETURN);   // asked, though not drawn yet
    TEST_ASSERT(drawsText(b.settle(), "Permanently delete \"f00.txt\" from this desk?") && std::filesystem::exists(t.dir / "f00.txt"));
    TEST_ASSERT(!drawsText(b.settle(), "Couldn't send f00.txt"));
    qolKey(b, VK_ESCAPE);
    b.settle();

    // Enter sends the file, once however long it is held; without a session it says that it couldn't
    b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
    TEST_ASSERT(drawsText(b.settle(), "Couldn't send f00.txt") && b.click("toast"));
    b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
    TEST_ASSERT(!drawsText(b.settle(), "Couldn't send f00.txt"));
    b.app->onKey(KeyEvent{ VK_RETURN, 0, false, false });

    const QolClipboard clipboard;
    if (clipboard.ready) {
        qolKey(b, 'C', { VK_CONTROL });
        TEST_ASSERT(drawsText(b.settle(), "Path copied") && ClipboardManager::getClipboardUtf8() == qolUtf8(t.dir / "f00.txt"));
    }
}

void testQolFilesInSession() {
    QolSession s(5542, 5543);
    UiBench& b = s.b;
    const QolTree t("cppdesk_qol_tree2");
    const auto there = s.host.dir / "got";
    s.host.net->fileTransferManager().setReceiveDirectory(there.string());

    const std::time_t before = std::time(nullptr);
    TEST_ASSERT(b.net->sendChatMessage("what time is it"));
    TEST_ASSERT(b.click("sess_chat"));
    const std::string chat = b.settle();
    auto clock = [](std::time_t at) {
        std::ostringstream out;
        out << std::put_time(std::localtime(&at), "%H:%M");
        return out.str();
    };
    TEST_ASSERT(drawsText(chat, clock(before)) || drawsText(chat, clock(std::time(nullptr))));

    TEST_ASSERT(b.click("drawer_group_files"));
    b.settle();
    TEST_ASSERT(b.click("drawer_tab_filemgr"));
    b.settle();
    qolGoTo(b, "l", t.dir);
    TEST_ASSERT(qolTwice(b, "fm_l_row_2") && b.click("fm_l_row_2"));   // a third click does not send it again
    TEST_ASSERT(drawsText(b.settle(), "Uploading f00.txt"));
    TEST_ASSERT(fixHWait([&] { return std::filesystem::exists(there / "f00.txt"); }, 8000));
    TEST_ASSERT(b.net->fileTransferManager().snapshotTransfers().size() == 1);

    qolGoTo(b, "r", t.dir);
    TEST_ASSERT(fixHWait([&] { b.app->onTick(); b.frame(); return b.has("fm_r_row_3"); }, 8000));
    TEST_ASSERT(qolTwice(b, "fm_r_row_3"));
    TEST_ASSERT(drawsText(b.settle(), "Requested f01.txt. Progress is in the Files tab."));
    TEST_ASSERT(fixHWait([&] {   // asked for once; the test's own engine takes no files, so the other side tells
        const auto sent = s.host.net->fileTransferManager().snapshotTransfers();
        return std::count_if(sent.begin(), sent.end(), [](const FileTransferItem& it) { return it.isOutgoing && it.fileName == "f01.txt"; }) == 1;
    }, 8000));
}

void testQolTransferList() {
    UiBench b(5544, "drawer_file_transfer");
    const QolFolder folder(b, "cppdesk_qol_list");
    auto& mgr = b.net->fileTransferManager();
    const auto send = [](PacketType, const std::vector<uint8_t>&) { return true; };
    mgr.handleFileOffer(100, 0, "done.txt", {}, send, SessionTarget::Viewer);
    mgr.handleFileComplete(100, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855", send, SessionTarget::Viewer);   // of nothing
    for (uint32_t i = 1; i <= 25; ++i) mgr.handleFileOffer(i, 100, "file" + std::to_string(i) + ".bin", {}, send, SessionTarget::Viewer);   // from the 11th on refused
    auto wheel = [&](float dy, int times) {
        for (int i = 0; i < times; ++i) { b.app->onWheel(0.0f, dy, b.w - 100.0f, 500.0f); b.frame(); }
        return b.settle();
    };
    TEST_ASSERT(drawsText(b.settle(), "file25.bin") && !b.has("xfer_cancel_1"));
    TEST_ASSERT(drawsText(wheel(-120.0f, 40), "file1.bin"));
    std::error_code ec;
    TEST_ASSERT(b.click("xfer_show_100") && b.shell.openedFolders.size() == 1 && std::filesystem::equivalent(b.shell.openedFolders[0], folder.dir, ec));
    TEST_ASSERT(b.click("xfer_cancel_2"));
    for (const auto& it : mgr.snapshotTransfers())
        if (it.transferId <= 10) TEST_ASSERT((it.status == TransferStatus::InProgress) == (it.transferId != 2));
    TEST_ASSERT(drawsText(wheel(120.0f, 3), "file4.bin") && drawsText(wheel(120.0f, 40), "file25.bin"));
    TEST_ASSERT(!b.has("xfer_show_25"));   // refused, so there is nothing to show
}

void testQolNotes() {
    UiBench b(5545, "drawer_notes");
    auto& pad = b.net->scratchpadManager();
    auto theyType = [&](const std::string& text) {
        ScratchpadUpdatePayload p;
        p.revision = static_cast<uint32_t>(pad.getRevision() + 1);
        p.text = text;
        TEST_ASSERT(pad.handleRemoteUpdate(p));
        b.app->onScratchpadUpdate(p);
        b.settle();
    };
    TEST_ASSERT(b.click("field_scratchpad_text"));
    b.app->onText("our notes");
    b.settle();
    {
        const QolClipboard clipboard;
        TEST_ASSERT(b.click("btn_scratch_copy"));
        if (clipboard.ready) TEST_ASSERT(drawsText(b.settle(), "Notes copied") && ClipboardManager::getClipboardUtf8() == "our notes");
    }
    TEST_ASSERT(b.click("btn_scratch_clear") && pad.getText().empty());
    TEST_ASSERT(drawsText(b.settle(), "Notes cleared"));
    TEST_ASSERT(b.click("toast_action") && pad.getText() == "our notes" && drawsText(b.settle(), "our notes"));

    b.click("btn_scratch_clear");
    b.settle();
    theyType("theirs");
    TEST_ASSERT(b.click("toast_action") && pad.getText() == "our notes\ntheirs");
    b.settle();
    b.click("btn_scratch_clear");
    b.settle();
    theyType("our notes\ntheirs and more");   // typed before the Clear arrived there
    TEST_ASSERT(b.click("toast_action") && pad.getText() == "our notes\ntheirs and more");
    b.settle();
    theyType("ok");
    b.click("btn_scratch_clear");
    b.settle();
    theyType("looks good");   // has "ok" in it, but not the note
    TEST_ASSERT(b.click("toast_action") && pad.getText() == "ok\nlooks good");
}

// Someone else took control of this desk between Clear and Undo: they do not get the notes
void testQolNotesOtherDesk() {
    UiBench b(5549, "drawer_notes");
    b.net->setClipboardSyncEnabled(false);
    b.net->setAutoAcceptIncoming(true);
    b.net->setHostKeySinkForTest([](uint16_t, bool) {});
    TEST_ASSERT(b.net->start());
    TEST_ASSERT(b.click("field_scratchpad_text"));
    b.app->onText("for the first helper");
    b.settle();
    TEST_ASSERT(b.click("btn_scratch_clear"));
    b.settle();
    FixHHost other(5550);
    TEST_ASSERT(other.net->startViewerOnly());
    other.net->connectToRemote("127.0.0.1:" + std::to_string(b.net->hostListenPort()), "");
    TEST_ASSERT(fixHWait([&] { return b.net->hostSessionStatus().active; }, 8000));
    b.app->onTick();
    b.frame();
    TEST_ASSERT(b.click("toast_action") && b.net->scratchpadManager().getText().empty());
    TEST_ASSERT(drawsText(b.settle(), "Notes not restored: the connection changed"));
    other.net->disconnectViewer();
    b.net->stop();
}

// Nothing of the desk before is shown, or acted on, once another one is connected
void testQolOtherDesk() {
    QolSession s(5552, 5553, true);
    UiBench& b = s.b;
    const QolTree t("cppdesk_qol_tree3");
    auto tickUntil = [&](const std::function<bool()>& done) { return fixHWait([&] { b.app->onTick(); b.frame(); return done(); }, 10000); };
    auto connected = [&](FixHHost& h) {
        b.app->connectTo("127.0.0.1:" + std::to_string(h.net->hostListenPort()));
        return tickUntil([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected && b.net->viewerStats().remoteDeskId == h.id.deskId(); });
    };
    TEST_ASSERT(b.click("sess_chat"));
    b.settle();
    TEST_ASSERT(b.click("drawer_group_files"));
    b.settle();
    TEST_ASSERT(b.click("drawer_tab_filemgr"));
    b.settle();
    qolGoTo(b, "l", t.dir);
    qolGoTo(b, "r", t.dir);
    TEST_ASSERT(tickUntil([&] { return b.has("fm_r_row_3"); }));

    // Ctrl goes down on the picture and up after a click in the Explorer: the other PC lets go of it
    b.app->switchTabForTest(ActiveTab::Dashboard);
    b.app->switchTabForTest(ActiveTab::RemoteSession);
    b.settle();
    b.shell.held.insert(VK_CONTROL);
    b.app->onKey({ VK_CONTROL, 0, true, false });
    TEST_ASSERT(fixHWait([&] { return s.saw(VK_CONTROL, true); }, 3000));
    const int before = s.releases;
    TEST_ASSERT(b.click("fm_l_row_2"));
    b.shell.held.clear();
    b.app->onKey({ VK_CONTROL, 0, false, false });
    TEST_ASSERT(fixHWait([&] { return s.releases > before; }, 3000));

    TEST_ASSERT(b.click("fm_r_row_3"));
    qolKey(b, VK_DELETE);
    TEST_ASSERT(drawsText(b.settle(), "Permanently delete \"f01.txt\" from the remote desk?"));
    SystemDiagnosticsPayload d;
    d.processes = { { 4000000, 9000000, "old.exe" } };
    b.net->injectDiagnosticsForTest(d);
    FixHHost other(5554);
    TEST_ASSERT(other.net->start() && connected(other));
    b.settle();
    TEST_ASSERT(!b.has("modal_fileaction_confirm") && b.net->latestDiagnostics().processes.empty());
    TEST_ASSERT(tickUntil([&] { return b.has("fm_r_row_0"); }));   // asked again, from the top
    TEST_ASSERT(!b.has("fm_r_row_31") && !drawsText(b.settle(), "Permanently delete \"f01.txt\" from the remote desk?"));
    TEST_ASSERT(b.has("fm_l_row_2") && b.settle().find("|f00.txt\n") != std::string::npos);   // this desk's side stays
    if (drawsText(b.settle(), "Not now")) { qolPress(b, VK_ESCAPE); b.settle(); }

    // Closed during the change of desk, the panel asks for its page once it opens again
    b.click("drawer_close");
    b.settle();
    TEST_ASSERT(connected(s.host));
    if (drawsText(b.settle(), "Not now")) { qolPress(b, VK_ESCAPE); b.settle(); }
    TEST_ASSERT(b.click("sess_sidebar"));
    b.settle();
    TEST_ASSERT(b.click("side_files"));
    TEST_ASSERT(tickUntil([&] { return b.has("fm_r_row_0"); }));
    b.click("side_scrim");
    b.settle();
    const bool there = connected(other), listed = there && tickUntil([&] { return b.has("fm_r_row_0"); });
    if (!listed) {
        const auto now = b.net->viewerStats();
        std::cerr << "  got: " << (there ? "connected" : "not connected") << ", state " << static_cast<int>(now.state) << " \"" << now.statusMessage << "\", page:\n" << b.settle() << "\n";
    }
    TEST_ASSERT(listed);
    other.net->stop();   // it ends by itself
    TEST_ASSERT(tickUntil([&] { return !b.has("fm_r_row_0"); }));
}

void testQolClipboardCards() {
    UiBench b(5546, "drawer_file_transfer");
    auto& history = b.net->clipboardManager().history();
    history.addItem("first text", true);
    history.addItem("second text", false);
    TEST_ASSERT(b.click("drawer_tab_hist"));
    b.settle();
    const QolClipboard clipboard;
    TEST_ASSERT(b.click("clip_card_1"));
    if (clipboard.ready) TEST_ASSERT(drawsText(b.settle(), "Copied to clipboard") && ClipboardManager::getClipboardUtf8() == "first text");
    b.app->onText("zzz");
    const std::string none = b.settle();
    TEST_ASSERT(drawsText(none, "Nothing matches") && !drawsText(none, "Text you copy during a session appears here."));
    b.app->onText("\x01");
    b.settle();
    TEST_ASSERT(b.click("clip_del_1") && history.items().size() == 1);
    history.clear();
    b.app->onText("zzz");
    TEST_ASSERT(drawsText(b.settle(), "Text you copy during a session appears here."));
}

void testQolEndAsks() {
    UiBench b(5547, "drawer_file_transfer");
    auto running = [&](std::vector<ProcessTelemetryItem> list) {
        SystemDiagnosticsPayload d;
        d.processes = std::move(list);
        b.net->injectDiagnosticsForTest(d);
        return b.settle();
    };
    running({ { 100, 9000000, "alpha.exe" }, { 200, 5000000, "beta.exe" } });
    TEST_ASSERT(b.click("drawer_group_tools"));
    b.settle();
    TEST_ASSERT(b.click("drawer_tab_diag"));
    b.settle();
    const auto end = b.app->regionRect("proc_kill_100");
    TEST_ASSERT(b.click("proc_kill_100"));
    const std::string asked = b.settle();
    TEST_ASSERT(drawsText(asked, "End alpha.exe?") && !drawsText(asked, "Ending alpha.exe (PID 100)..."));
    const auto no = b.app->regionRect("proc_end_no");
    TEST_ASSERT(end && no && no->contains(end->centerX(), end->centerY()));   // a double click on End ends nothing
    TEST_ASSERT(b.click("proc_end_no"));
    TEST_ASSERT(!drawsText(b.settle(), "End alpha.exe?") && b.has("proc_kill_100"));

    b.click("proc_kill_100");
    TEST_ASSERT(!drawsText(running({ { 100, 9000000, "other.exe" } }), "End other.exe?") && !b.has("proc_end_yes"));   // the number went to another program
    TEST_ASSERT(drawsText(running({ { 100, 1000000, "alpha.exe" }, { 200, 5000000, "beta.exe" } }), "End alpha.exe?"));   // now the second row
    TEST_ASSERT(b.click("proc_end_yes"));
    TEST_ASSERT(drawsText(b.settle(), "Ending alpha.exe (PID 100)...") && !b.has("proc_end_yes"));
    b.click("proc_kill_200");
    b.settle();
    qolKey(b, VK_ESCAPE);   // answers the question, the panel stays
    b.settle();
    TEST_ASSERT(b.has("proc_kill_200") && !b.has("proc_end_yes"));
}

void testQolPortForwarding() {
    UiBench b(5548, "session_tabs_3");
    TEST_ASSERT(b.click("sess_more"));
    b.settle();
    TEST_ASSERT(b.click("sess_tunnels_btn"));
    b.settle();
    TEST_ASSERT(b.click("field_fwd_local"));
    b.app->onText("\x01" "8080");
    qolKey(b, VK_TAB);
    b.app->onText("\t\x01" "80");
    qolKey(b, VK_TAB);
    b.app->onText("\t\x01" "Web");
    qolKey(b, VK_TAB, { VK_SHIFT });
    b.app->onText("\t" "81");   // 8081: back in the second box
    b.shell.held = { VK_RETURN };
    for (int i = 0; i < 3; ++i) {   // held
        b.app->onKey(KeyEvent{ VK_RETURN, 0, true, false });
        b.app->onText("\r");
    }
    b.shell.held.clear();
    b.app->onKey(KeyEvent{ VK_RETURN, 0, false, false });
    const auto rules = b.net->portForwardRules();
    TEST_ASSERT(rules.size() == 1 && rules[0].localPort == 8080 && rules[0].targetPort == 8081 && rules[0].description == "Web");
    const std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, "Rule added: 8080 -> 8081") && drawsText(ops, "Remote port") && drawsText(ops, "Description (optional)"));
    b.app->onText("9090");   // the cursor is in the first box again
    TEST_ASSERT(b.settle().find("|9090") != std::string::npos);
    const QolClipboard clipboard;
    TEST_ASSERT(!rules.empty() && b.click("rule_copy_" + std::to_string(rules[0].ruleId)));
    if (clipboard.ready) TEST_ASSERT(drawsText(b.settle(), "Address copied") && ClipboardManager::getClipboardUtf8() == "127.0.0.1:8080");
}

} // namespace

void testQolFiles() {
    std::cout << "[QOL FILES] Explorer, transfers, chat, notes, clipboard, task manager, port forwarding..." << std::endl;
    testQolExplorerKeys();
    testQolFilesInSession();
    testQolTransferList();
    testQolNotes();
    testQolNotesOtherDesk();
    testQolOtherDesk();
    testQolClipboardCards();
    testQolEndAsks();
    testQolPortForwarding();
}
