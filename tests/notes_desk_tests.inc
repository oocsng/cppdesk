// Shared notes belong to one desk: another one never sees them, in either direction.
namespace {

// This PC, with the Notes page open. What arrives reaches the panel on the next tick, as it does through the window.
struct NotesBench {
    UiBench b;
    std::mutex m;
    std::vector<ScratchpadUpdatePayload> arrived;
    explicit NotesBench(uint64_t instance) : b(instance, "drawer_notes") {
        b.net->setClipboardSyncEnabled(false);
        b.net->setAutoAcceptIncoming(true);
        b.net->setHostKeySinkForTest([](uint16_t, bool) {});
        b.net->setOnScratchpadUpdateCallback([this](const ScratchpadUpdatePayload& p) {
            std::lock_guard<std::mutex> lk(m);
            arrived.push_back(p);
        });
    }
    ~NotesBench() {
        b.net->setOnScratchpadUpdateCallback(nullptr);
        b.net->disconnectViewer();
        b.net->stop();
    }
    uint64_t id() const { return b.id.deskId(); }
    void tick() {
        b.app->onTick();
        std::vector<ScratchpadUpdatePayload> now;
        { std::lock_guard<std::mutex> lk(m); now.swap(arrived); }
        for (const auto& p : now) b.app->onScratchpadUpdate(p);
        b.frame();
    }
    bool until(const std::function<bool()>& done, int ms = 8000) { return fixHWait([&] { tick(); return done(); }, ms); }
    bool shows(const std::string& text) { tick(); return drawsText(b.settle(), text); }
    void ready() {   // the page open, no question over it
        tick();
        if (drawsText(b.settle(), "Not now")) { qolPress(b, VK_ESCAPE); b.settle(); }
    }
    void type(const std::string& text) {
        ready();
        TEST_ASSERT(b.click("field_scratchpad_text"));
        b.app->onText(text);
        b.settle();
    }
    bool control(FixHHost& h) {   // connects from here
        fixHWait([&] { return !h.net->hostSessionStatus().active; });   // a session that just ended there would make it busy
        b.app->connectTo("127.0.0.1:" + std::to_string(h.net->hostListenPort()));
        const bool ok = until([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected && b.net->viewerStats().remoteDeskId == h.id.deskId(); });
        ready();
        return ok;
    }
    bool letIn(FixHHost& v) {   // connects to here
        v.net->connectToRemote("127.0.0.1:" + std::to_string(b.net->hostListenPort()), "");
        const bool ok = until([&] { return b.net->hostSessionStatus().active && b.net->hostSessionStatus().viewerDeskId == v.id.deskId() &&
                                           v.net->viewerStats().state == ViewerConnectionState::Connected; });
        ready();
        return ok;
    }
    std::string at(FixHHost& h) { return h.net->scratchpadManager(id()).getText(); }   // the notes with this PC, as that desk has them
};

void testNotesDesksControlled() {
    NotesBench n(5560);
    FixHHost a(5561), c(5562);
    TEST_ASSERT(n.b.net->startViewerOnly() && a.net->start() && c.net->start());
    TEST_ASSERT(n.control(a));
    n.type("for A");
    TEST_ASSERT(n.until([&] { return n.at(a) == "for A"; }));
    a.net->sendScratchpadText(n.id(), "for A, seen");
    TEST_ASSERT(n.until([&] { return n.shows("for A, seen"); }));   // also with the cursor in the box

    TEST_ASSERT(n.control(c));
    TEST_ASSERT(!n.shows("for A, seen"));
    n.type("x");
    TEST_ASSERT(n.until([&] { return !n.at(c).empty(); }) && n.at(c) == "x");
    TEST_ASSERT(n.at(a) == "for A, seen");

    // Clear with one desk, Undo with the other
    n.ready();
    TEST_ASSERT(n.b.click("btn_scratch_clear") && n.until([&] { return n.at(c).empty(); }));
    TEST_ASSERT(n.control(a));
    if (n.b.has("toast_action")) n.b.click("toast_action");
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    TEST_ASSERT(n.shows("for A, seen") && n.at(a) == "for A, seen");

    // Written while the line is down, sent once the same desk is back
    n.b.net->disconnectViewer();
    TEST_ASSERT(n.shows("for A, seen"));
    n.type("!");
    TEST_ASSERT(n.control(a) && n.until([&] { return n.at(a) == "for A, seen!"; }));

    // The other side was started again: it gets the notes back before anybody types
    n.b.net->disconnectViewer();
    a.net = std::make_unique<NetworkEngine>(a.id);
    a.net->setClipboardSyncEnabled(false);
    a.net->setAutoAcceptIncoming(true);
    TEST_ASSERT(a.net->start() && n.at(a).empty());
    TEST_ASSERT(n.control(a) && n.until([&] { return n.at(a) == "for A, seen!"; }));
    TEST_ASSERT(n.shows("for A, seen!"));
}

void testNotesDesksControlling() {
    NotesBench n(5563);
    FixHHost v1(5564), v2(5565);
    TEST_ASSERT(n.b.net->start() && v1.net->startViewerOnly() && v2.net->startViewerOnly());
    TEST_ASSERT(n.letIn(v1));
    n.type("for the first");
    TEST_ASSERT(n.until([&] { return n.at(v1) == "for the first"; }));
    v1.net->disconnectViewer();
    TEST_ASSERT(n.until([&] { return !n.b.net->hostSessionStatus().active; }));
    TEST_ASSERT(n.shows("for the first"));   // still there to read

    TEST_ASSERT(n.letIn(v2));
    TEST_ASSERT(!n.shows("for the first") && n.at(v2).empty());
    n.type("y");
    TEST_ASSERT(n.until([&] { return !n.at(v2).empty(); }) && n.at(v2) == "y");
    v2.net->sendScratchpadText(n.id(), "y too");
    TEST_ASSERT(n.until([&] { return n.shows("y too"); }));
    v2.net->disconnectViewer();
    TEST_ASSERT(n.until([&] { return !n.b.net->hostSessionStatus().active; }));

    TEST_ASSERT(n.letIn(v1));
    TEST_ASSERT(n.shows("for the first") && n.at(v1) == "for the first");
}

void testNotesBothDirections() {
    NotesBench n(5566);
    FixHHost a(5567), v(5568);
    TEST_ASSERT(n.b.net->start() && a.net->start() && v.net->startViewerOnly());
    TEST_ASSERT(n.letIn(v) && n.control(a));
    n.type("to A");
    TEST_ASSERT(n.until([&] { return n.at(a) == "to A"; }));
    v.net->sendScratchpadText(n.id(), "from V");
    TEST_ASSERT(fixHWait([&] { std::lock_guard<std::mutex> lk(n.m); return !n.arrived.empty() && n.arrived.back().text == "from V"; }));
    TEST_ASSERT(!n.shows("from V") && n.shows("to A") && n.at(a) == "to A" && n.at(v) == "from V");
    n.type("!");
    TEST_ASSERT(n.until([&] { return n.at(a) == "to A!"; }) && n.at(v) == "from V");

    n.b.net->disconnectViewer();   // the other session is still there
    TEST_ASSERT(n.until([&] { return n.shows("from V"); }));
    n.type("?");
    TEST_ASSERT(n.until([&] { return n.at(v) == "from V?"; }) && n.at(a) == "to A!");
}

// The other side as released until now: one text for every desk, nothing sent at the start, and lower revisions dropped in silence
struct NotesOldDesk {
    FixHWire wire;
    uint32_t revision = 40000;
    std::string text = "with someone else";
    bool gets(const std::string& want, int ms = 6000) {
        return wire.waitFor(PacketType::SCRATCHPAD_UPDATE, ms, [&](const std::vector<uint8_t>& p) {
            ScratchpadUpdatePayload u;
            if (!deserializeScratchpadUpdate(p.data(), p.size(), u) || u.revision < revision || u.revision - revision > 1000000u) return false;
            revision = u.revision;
            text = u.text;
            return text == want;
        });
    }
    void types(const std::string& what) {
        ScratchpadUpdatePayload u;
        u.revision = ++revision;
        u.authorDeskId = 500000022;
        u.text = text = what;
        std::vector<uint8_t> out;
        serializeScratchpadUpdate(u, out);
        TEST_ASSERT(wire.send(PacketType::SCRATCHPAD_UPDATE, out));
    }
};

void testNotesOlderVersion() {
    const std::string hint = "If this does not show there, let them type first";
    {
        NotesBench n(5569);
        TEST_ASSERT(n.b.net->startViewerOnly());
        FixHListener l;
        PairingKey key;
        TEST_ASSERT(key.generate());
        NotesOldDesk old;
        old.wire.hostKey = &key;
        TEST_ASSERT(fixL_ConnectToFake(*n.b.net, l, old.wire));
        n.type("hi");
        TEST_ASSERT(old.gets("hi") && n.shows(hint));
        old.types("hi back");
        TEST_ASSERT(n.until([&] { return n.shows("hi back"); }) && !n.shows(hint));
        n.type("!");
        TEST_ASSERT(old.gets("hi back!"));

        // The line drops and comes back by itself: same desk, same notes, and what was typed meanwhile
        old.wire.close();
        TEST_ASSERT(n.until([&] { return n.b.net->viewerStats().state == ViewerConnectionState::Reconnecting; }));
        n.type("!");
        const uintptr_t again = l.accept(15000);
        uint8_t mode = 0xFF;
        std::string digest;
        TEST_ASSERT(again != ~uintptr_t(0) && old.wire.loginAsHost(again, 500000022ULL, AuthResultCode::Accepted, mode, digest));
        TEST_ASSERT(old.gets("hi back!!") && n.shows("hi back!!"));
    }
    NotesBench n(5570);
    TEST_ASSERT(n.b.net->start());
    NotesOldDesk old;
    TEST_ASSERT(old.wire.loginAsViewer(n.b.net->hostListenPort(), 400000001ULL));
    TEST_ASSERT(n.until([&] { return n.b.net->hostSessionStatus().active; }));
    n.type("hello");
    TEST_ASSERT(old.gets("hello"));
    old.types("hello to you");
    TEST_ASSERT(n.until([&] { return n.shows("hello to you"); }));
}

// Written before any connection: nobody gets that until it is added by hand
void testNotesFromBefore() {
    NotesBench n(5571);
    FixHHost a(5572);
    TEST_ASSERT(n.b.net->startViewerOnly() && a.net->start());
    n.type("private");
    TEST_ASSERT(!n.b.has("btn_scratch_before"));
    TEST_ASSERT(n.control(a) && !n.shows("private"));
    n.type("n");
    TEST_ASSERT(n.until([&] { return !n.at(a).empty(); }) && n.at(a) == "n");
    n.ready();
    TEST_ASSERT(n.b.click("btn_scratch_before") && n.until([&] { return n.at(a) == "n\nprivate"; }));
    n.b.settle();
    TEST_ASSERT(!n.b.has("btn_scratch_before"));
}

// A desk's notes stay away from a host that does not prove the key they were written with
void testNotesOtherKey() {
    PairingKey real, other;
    TEST_ASSERT(real.generate() && other.generate());
    NotesBench n(5573);
    TEST_ASSERT(n.b.net->startViewerOnly());
    auto connect = [&](NotesOldDesk& desk, const PairingKey* key) {
        n.b.net->disconnectViewer();
        FixHListener l;
        desk.wire.hostKey = key;
        const bool ok = fixL_ConnectToFake(*n.b.net, l, desk.wire);
        n.ready();
        return ok;
    };
    auto sentAtLogin = [](NotesOldDesk& desk) {
        ScratchpadUpdatePayload u;
        TEST_ASSERT(desk.wire.waitFor(PacketType::SCRATCHPAD_UPDATE, 6000, [&](const std::vector<uint8_t>& p) { return deserializeScratchpadUpdate(p.data(), p.size(), u); }));
        return u.text;
    };
    {
        NotesOldDesk desk;
        TEST_ASSERT(connect(desk, &real));
        n.type("for one");
        TEST_ASSERT(desk.gets("for one"));
    }
    {
        NotesOldDesk desk;   // the same key again, as after a password or a pairing
        TEST_ASSERT(connect(desk, &real));
        TEST_ASSERT(sentAtLogin(desk) == "for one" && n.shows("for one") && !n.b.has("btn_scratch_before"));
    }
    {
        NotesOldDesk desk;
        TEST_ASSERT(connect(desk, &other));
        TEST_ASSERT(sentAtLogin(desk).empty() && !n.shows("for one") && n.b.has("btn_scratch_before"));
        n.type("x");
        TEST_ASSERT(desk.gets("x"));
    }
    {
        NotesOldDesk desk;   // says the same desk ID, proves nothing
        TEST_ASSERT(connect(desk, nullptr));
        TEST_ASSERT(sentAtLogin(desk).empty() && !n.shows("for one"));
    }
    NotesOldDesk desk;
    TEST_ASSERT(connect(desk, &real));
    TEST_ASSERT(sentAtLogin(desk).empty());
    TEST_ASSERT(n.b.click("btn_scratch_before") && desk.gets("for one\nx") && n.shows("for one"));
    n.b.settle();
    TEST_ASSERT(!n.b.has("btn_scratch_before"));
}

// Written on both sides while the line was down: one text wins, the other one is kept for that desk only
void testNotesBothWrote() {
    NotesBench n(5574);
    FixHHost a(5575), c(5576);
    TEST_ASSERT(n.b.net->startViewerOnly() && a.net->start() && c.net->start());
    TEST_ASSERT(n.control(a));
    n.type("start");
    TEST_ASSERT(n.until([&] { return n.at(a) == "start"; }));
    n.b.net->disconnectViewer();
    TEST_ASSERT(fixHWait([&] { return !a.net->hostSessionStatus().active; }));
    n.type(" mine");
    for (int i = 0; i < 20; ++i) a.net->sendScratchpadText(n.id(), "start theirs");   // more edits, so theirs wins
    TEST_ASSERT(n.control(a) && n.until([&] { return n.shows("start theirs"); }));
    TEST_ASSERT(n.at(a) == "start theirs" && n.b.has("btn_scratch_before"));
    TEST_ASSERT(n.control(c) && !n.b.has("btn_scratch_before"));
    TEST_ASSERT(n.control(a) && n.b.click("btn_scratch_before"));
    TEST_ASSERT(n.until([&] { return n.at(a) == "start theirs\nstart mine"; }));
    n.b.settle();
    TEST_ASSERT(!n.b.has("btn_scratch_before"));

    // An older version there says nothing at the login: its first letter replaces ours
    PairingKey key;
    TEST_ASSERT(key.generate());
    auto connect = [&](NotesOldDesk& old) {
        FixHListener l;
        old.wire.hostKey = &key;
        const bool ok = fixL_ConnectToFake(*n.b.net, l, old.wire);
        n.ready();
        return ok;
    };
    n.b.net->disconnectViewer();
    {
        NotesOldDesk old;
        TEST_ASSERT(connect(old));
        n.type("mine");
        TEST_ASSERT(old.gets("mine"));
        n.b.net->disconnectViewer();
    }
    NotesOldDesk old;
    old.revision = static_cast<uint32_t>(n.b.net->scratchpadManager(500000022ULL).getRevision()) + 100;
    TEST_ASSERT(connect(old));
    old.types("other");
    TEST_ASSERT(n.until([&] { return n.shows("other"); }) && n.b.has("btn_scratch_before"));
}

// Another host logs in under the shown desk's ID, and the panel has not heard of it yet: neither button there may share or lose a text
void testNotesClickAtLogin() {
    PairingKey real, other;
    TEST_ASSERT(real.generate() && other.generate());
    NotesBench n(5577);
    TEST_ASSERT(n.b.net->startViewerOnly());
    n.type("private");
    auto connect = [&](NotesOldDesk& desk, const PairingKey& key) {   // without a tick
        n.b.net->disconnectViewer();
        FixHListener l;
        desk.wire.hostKey = &key;
        return fixL_ConnectToFake(*n.b.net, l, desk.wire);
    };
    {
        NotesOldDesk desk;
        TEST_ASSERT(connect(desk, real));
        n.type("for one");
        TEST_ASSERT(desk.gets("for one") && n.b.has("btn_scratch_before"));
    }
    {
        NotesOldDesk desk;
        TEST_ASSERT(connect(desk, other));
        TEST_ASSERT(n.b.click("btn_scratch_before"));
        n.ready();
        TEST_ASSERT(!n.shows("for one") && n.b.has("btn_scratch_before"));
        TEST_ASSERT(n.b.click("btn_scratch_before") && desk.gets("for one\nprivate"));
        n.b.settle();
        TEST_ASSERT(!n.b.has("btn_scratch_before"));
        TEST_ASSERT(n.b.click("btn_scratch_clear") && desk.gets(""));
        n.b.settle();
    }
    NotesOldDesk desk;
    TEST_ASSERT(connect(desk, real));
    TEST_ASSERT(n.b.click("toast_action"));   // Undo
    TEST_ASSERT(!desk.gets("for one\nprivate", 1500) && n.shows("Notes not restored: the connection changed"));
}

// Typed here while the login packets cross: the other side has refused ours already, and its own text is still kept
void testNotesCrossing() {
    ScratchpadManager pad;
    for (int i = 0; i < 3; ++i) pad.updateLocalText("theirs", 1);
    pad.startSession(100000);
    ScratchpadUpdatePayload u;
    u.revision = 1;
    u.text = "ours";
    TEST_ASSERT(!pad.handleRemoteUpdate(u));
    u.revision = 100001;
    TEST_ASSERT(pad.handleRemoteUpdate(u) && pad.earlier() == "theirs");
}

void testNotesKeptTooLong() {
    ScratchpadManager pad;
    for (char c : { 'a', 'b' }) {
        const uint32_t mine = pad.updateLocalText(std::string(200 * 1024, c), 1).revision;
        pad.startSession(0);
        ScratchpadUpdatePayload u;
        u.revision = mine + 1;
        u.text = "x";
        TEST_ASSERT(pad.handleRemoteUpdate(u) && pad.earlier() == std::string(200 * 1024, c));   // the newest only
    }
}

void testNotesTooLong() {
    ScratchpadManager pad;
    ScratchpadUpdatePayload u;
    u.revision = 1;
    u.text.assign(256 * 1024 + 1, 'a');
    TEST_ASSERT(!pad.handleRemoteUpdate(u) && pad.getText().empty());
    u.text.pop_back();
    TEST_ASSERT(pad.handleRemoteUpdate(u));
}

// Both type at the same moment: both end with the same text
void testNotesSameRevision() {
    ScratchpadManager one, two;
    const auto a = one.updateLocalText("alpha", 1), b = two.updateLocalText("beta", 2);
    one.handleRemoteUpdate(b);
    two.handleRemoteUpdate(a);
    TEST_ASSERT(a.revision == b.revision && one.getText() == two.getText());
}

} // namespace

void testNotesPerDesk() {
    std::cout << "[NOTES] Shared notes belong to one desk..." << std::endl;
    testNotesDesksControlled();
    testNotesDesksControlling();
    testNotesBothDirections();
    testNotesOlderVersion();
    testNotesFromBefore();
    testNotesOtherKey();
    testNotesBothWrote();
    testNotesClickAtLogin();
    testNotesCrossing();
    testNotesKeptTooLong();
    testNotesTooLong();
    testNotesSameRevision();
}
