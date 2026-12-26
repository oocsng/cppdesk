// The AI helper in the app: its service, Settings > AI helper, and a visitor in the middle. No test asks a maker.
#include "fake_ai_service.hpp"

namespace {

using cppdesk::ai::AiFail;
using cppdesk::ai::Kept;
using cppdesk::ai::Maker;
using cppdesk::ai::Way;

FakeAiService* giveAi(UiBench& b) {
    auto own = std::make_unique<FakeAiService>();
    FakeAiService* ai = own.get();
    b.app->setAiService(std::move(own));
    return ai;
}

void testAiChoicesAreKept() {
    const uint64_t instance = 5601;
    std::error_code ec;
    {
        IdentityManager id(instance);
        std::filesystem::remove(id.configFilePath(), ec);
        id.loadOrCreate();
        AppSettings s = id.settings();
        TEST_ASSERT(s.ai == cppdesk::ai::AiChoice{} && s.aiNotesSeen == 0 && !s.aiPictureNoteSeen && !s.aiPlanSaid);
        s.ai = { Maker::Claude, Way::Account, "model-o\nwelcome_seen=0", "model-c", true, true, true, true, "model-p", "2.1.354", "opus" };
        s.aiNotesSeen = 5;
        s.aiPictureNoteSeen = s.aiPlanSaid = true;
        id.updateSettings(s);
    }
    {
        IdentityManager id(instance);
        id.loadOrCreate();
        const AppSettings s = id.settings();
        TEST_ASSERT(s.ai.maker == Maker::Claude && s.ai.way == Way::Account && s.ai.claudeModel == "model-c" && s.ai.openAiModel.starts_with("model-o"));
        TEST_ASSERT(s.ai.europe && s.ai.openAiKey && s.ai.claudeKey && s.ai.chatGpt && s.ai.planModel == "model-p" && s.ai.claudeCode == "2.1.354" && s.ai.claudeCodeModel == "opus" && s.aiNotesSeen == 5 && s.aiPictureNoteSeen && s.aiPlanSaid);
        id.resetSettingsToDefault();   // the keys are still there, so where they are stays known; what was said is said again
        TEST_ASSERT(id.settings().ai == s.ai && id.settings().aiNotesSeen == 0 && !id.settings().aiPictureNoteSeen && id.settings().aiPlanSaid);
        std::filesystem::remove(id.configFilePath(), ec);
    }
}

void testAiTick() {
    UiBench b(5602, "dashboard_light");
    b.app->onTick();
    TEST_ASSERT(!b.app->aiReady());   // no service
    b.app->openAiSettings();
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Dashboard);
    b.app->switchTabForTest(ActiveTab::Settings);
    b.settle();
    TEST_ASSERT(b.has("sett_page_glide") && !b.has("sett_page_ai"));

    FakeAiService* ai = giveAi(b);
    TEST_ASSERT(!b.app->aiReady());   // no key
    ai->setups[1].saved = true;
    ai->chosen.maker = Maker::Claude;
    ai->chosen.claudeKey = true;
    TEST_ASSERT(b.app->aiReady());
    ai->updates.push_back({});
    b.app->onTick();
    TEST_ASSERT(b.id.settings().ai == ai->chosen && ai->updates.empty());

    // Somebody connects to this PC while a question runs
    cppdesk::ai::AiAsk q;
    q.talk = 7;
    TEST_ASSERT(ai->ask(q));
    b.app->showGuestForTest("Someone");
    TEST_ASSERT(!b.app->aiReady());   // before the next tick too
    b.app->onTick();
    TEST_ASSERT(ai->isBlocked && !ai->busy && ai->updates.empty());
    b.app->showGuestForTest("");
    b.app->onTick();
    TEST_ASSERT(!ai->isBlocked && b.app->aiReady());

    b.app->openAiSettings();
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings && drawsText(b.settle(), "Deskpal"));
}

void testAiNotesSeen() {
    UiBench b(5603, "dashboard_light");
    b.app->setAiNoteSeen(Maker::Claude, Way::Key);
    for (Maker m : { Maker::OpenAI, Maker::Claude })
        for (Way w : { Way::Key, Way::Account }) TEST_ASSERT(b.app->aiNoteSeen(m, w) == (m == Maker::Claude && w == Way::Key));
    b.app->setAiNoteSeen(Maker::OpenAI, Way::Account);
    TEST_ASSERT(b.app->aiNoteSeen(Maker::OpenAI, Way::Account) && b.app->aiNoteSeen(Maker::Claude, Way::Key) && !b.app->aiNoteSeen(Maker::OpenAI, Way::Key));
}

const std::string kClaudeKey = "sk-ant-api03-TEST_abcdef-0123456789", kOpenAiKey = "sk-proj-TESTabcdef0123456789";
const char* const kKeyDots = "\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2\xE2\x80\xA2";

std::string configText(const IdentityManager& id) {
    std::ifstream in(id.configFilePath(), std::ios::binary);
    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

// The page, open, with a clipboard of the test's own
struct AiBench {
    PrivateClipboard clipboard;
    UiBench b;
    FakeAiService* ai;
    explicit AiBench(uint64_t instance, Maker maker = Maker::OpenAI) : b(instance, "dashboard_light"), ai(giveAi(b)) {
        b.app->openAiSettings();
        tick();
        if (maker == Maker::Claude) TEST_ASSERT(b.click("sett_ai_claude"));
        tick();
    }
    std::string tick(uint64_t ms = 1000) {
        b.shell.clock += ms;
        b.app->onTick();
        return b.settle();
    }
    std::string paste(const std::string& text) {
        TEST_ASSERT(ClipboardManager::setClipboardUtf8(text));
        b.click("field_ai_key");
        b.app->onText("\x16");
        return b.settle();
    }
};

void testAiKeyBox() {
    AiBench t(5610, Maker::Claude);
    UiBench& b = t.b;
    const std::string key = "sk-ant-api03-TEST_abcdef-012345WXYZ";   // non-hex ending cannot occur by chance in the random identity config
    const std::string copied = "  " + key.substr(0, 20) + "\r\n" + key.substr(20) + " \n";
    std::string ops = t.paste(copied);
    TEST_ASSERT(drawsText(ops, kKeyDots) && ops.find("sk-ant") == std::string::npos && ops.find("WXYZ") == std::string::npos);
    TEST_ASSERT(ClipboardManager::getClipboardUtf8().empty());
    TEST_ASSERT(b.app->keyOffClipboardForTest() == CryptoUtils::sha256Hex(copied));
    TEST_ASSERT(ops.find("Win+V") != std::string::npos);

    // Nothing gets out, and typing does not get in
    b.app->onText("\x03");
    TEST_ASSERT(ClipboardManager::getClipboardUtf8().empty());
    b.app->onText("x");
    TEST_ASSERT(drawsText(b.settle(), kKeyDots));
    TEST_ASSERT(b.click("sett_ai_test"));
    TEST_ASSERT(t.ai->tested == std::vector<std::string>{ key });
    ops = b.settle();
    TEST_ASSERT(drawsText(ops, kKeyDots) && drawsText(ops, "Testing the key..."));   // stays until it is accepted
    TEST_ASSERT(b.click("sett_ai_test") && t.ai->tested.size() == 1);   // a double click

    t.ai->tellTest(Maker::Claude);
    ops = t.tick();
    TEST_ASSERT(!drawsText(ops, kKeyDots) && drawsText(ops, "Key ending in WXYZ") && drawsText(ops, "Key accepted."));
    TEST_ASSERT(ops.find("sk-ant") == std::string::npos && configText(b.id).find("TEST") == std::string::npos && configText(b.id).find("WXYZ") == std::string::npos);

    // A longer key looks the same; Backspace takes all of it, Enter tests it
    TEST_ASSERT(drawsText(t.paste(key + std::string(80, 'Z')), kKeyDots));
    b.app->onText("\b");
    TEST_ASSERT(!drawsText(b.settle(), kKeyDots));
    b.app->onText("\r");
    TEST_ASSERT(t.ai->tested.size() == 1);
    t.paste(key);
    b.app->onText("\r");
    TEST_ASSERT(t.ai->tested.size() == 2);
}

void testAiKeyRefused() {
    AiBench t(5611);
    const struct { Maker maker; std::string text; const char* says; } cases[] = {
        { Maker::OpenAI, kClaudeKey, "This is a Claude key. Choose Claude above and paste it again." },
        { Maker::Claude, kOpenAiKey, "This is an OpenAI key. Choose OpenAI above and paste it again." },
        { Maker::Claude, "sk-ant-admin01-TEST_abcdef-0123456789", "This is an admin key. It can change the whole account. Make a normal API key." },
        { Maker::Claude, "sk-ant-api01-TEST_abcdef-0123456789", "This is an admin key. It can change the whole account. Make a normal API key." },
        { Maker::OpenAI, "sk-admin-TESTabcdef0123456789ABCDEFGHIJ", "This is an admin key. It can change the whole account. Make a normal API key." },
        { Maker::OpenAI, "hello, this is a sentence", "This does not look like an OpenAI key. It starts with sk-" },
        { Maker::Claude, "sk-ant-api03-TEST\xC3\xA9_abcdef-0123456789", "This does not look like a Claude key. It starts with sk-ant-" },
        { Maker::Claude, std::string(100000, 'a'), "This does not look like a Claude key. It starts with sk-ant-" },
        { Maker::OpenAI, " \r\n ", "There is no text on the clipboard. Copy your key first." } };
    for (const auto& c : cases) {
        TEST_ASSERT(t.b.click(c.maker == Maker::Claude ? "sett_ai_claude" : "sett_ai_openai"));
        const std::string ops = t.paste(c.text);
        const bool ok = drawsText(ops, c.says) && !drawsText(ops, kKeyDots) && ops.find("TEST") == std::string::npos;
        if (!ok) std::cout << "  not refused: " << c.says << std::endl;
        TEST_ASSERT(ok);
        t.b.app->onText("\r");
        TEST_ASSERT(t.ai->tested.empty());
        TEST_ASSERT(!looksLikeApiKey(c.text) || t.b.app->keyOffClipboardForTest() == CryptoUtils::sha256Hex(c.text));
    }

    // Also when a break or its length hides the shape of a key: it stays off the sessions until something else is copied
    for (const std::string& text : { "sk-ant-api03-\r\n" + kClaudeKey.substr(13), std::string("sk-admin-TEST1") }) {
        TEST_ASSERT(!looksLikeApiKey(text));
        t.b.click("sett_page_ai");
        t.tick();
        t.b.click("sett_ai_openai");
        t.b.settle();
        TEST_ASSERT(!drawsText(t.paste(text), kKeyDots) && t.b.app->keyOffClipboardForTest() == CryptoUtils::sha256Hex(text));
        t.b.click("sett_page_glide");
        t.tick();
        t.tick();
        TEST_ASSERT(t.b.app->clipboardHeldForTest());
        ClipboardManager::setClipboardUtf8("something else");
        t.tick();
        TEST_ASSERT(!t.b.app->clipboardHeldForTest());
    }
}

// A maker shows a key once, so a test that fails must not cost it
void testAiKeyKeptAfterFailure() {
    AiBench t(5617);
    UiBench& b = t.b;
    t.paste(kOpenAiKey);
    for (const AiFail why : { AiFail::NoNetwork, AiFail::TooFast, AiFail::KeyWrong }) {
        TEST_ASSERT(b.click("sett_ai_test"));
        TEST_ASSERT(drawsText(b.settle(), "Testing the key..."));
        t.ai->tellTest(Maker::OpenAI, why);
        const std::string ops = t.tick();
        TEST_ASSERT(drawsText(ops, kKeyDots) && drawsText(ops, cppdesk::ai::failText(why, Maker::OpenAI)));
    }
    TEST_ASSERT(b.click("sett_ai_europe") && b.click("sett_ai_test") && t.ai->testedEurope);
    TEST_ASSERT(t.ai->tested == std::vector<std::string>(4, kOpenAiKey));
    b.settle();
    // A wrong text on the clipboard does not cost it either
    TEST_ASSERT(drawsText(t.paste("hello, this is a sentence"), kKeyDots));
    t.ai->tellTest(Maker::OpenAI);
    TEST_ASSERT(!drawsText(t.tick(), kKeyDots));   // accepted: the service has it now

    // Another key pasted while the first one is tested is not the one that was accepted
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_test"));
    t.paste(kOpenAiKey + "Second");
    t.ai->tellTest(Maker::OpenAI);
    TEST_ASSERT(drawsText(t.tick(), kKeyDots) && b.click("sett_ai_test") && t.ai->tested.back() == kOpenAiKey + "Second");
    t.ai->tellTest(Maker::OpenAI, AiFail::NoNetwork);
    t.tick();
    b.click("field_ai_key");
    b.app->onText("\b");
    TEST_ASSERT(!drawsText(b.settle(), kKeyDots));

    // A test that could not start keeps it too
    t.paste(kOpenAiKey);
    t.ai->refuseTest = true;
    TEST_ASSERT(b.click("sett_ai_test"));
    const std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, kKeyDots) && drawsText(ops, "The test could not start. Try again in a moment."));
}

// What was said while a test ran does not hide how it ended
void testAiResultShown() {
    AiBench t(5622);
    for (const AiFail end : { AiFail::KeyWrong, AiFail::None }) {
        for (const bool typed : { true, false }) {
            t.paste(kOpenAiKey);
            TEST_ASSERT(t.b.click("sett_ai_test"));
            const char* const note = typed ? "Copy your key and paste it here. It can't be typed." : "This does not look like an OpenAI key. It starts with sk-";
            if (typed) t.b.app->onText("x");
            TEST_ASSERT(drawsText(typed ? t.b.settle() : t.paste("hello, this is a sentence"), note));
            t.ai->tellTest(Maker::OpenAI, end);
            const std::string ops = t.tick();
            TEST_ASSERT(drawsText(ops, t.ai->setups[0].say) && !drawsText(ops, note));
        }
    }

    // Also after leaving the page during the test, and for a removal
    const char* const typed = "Copy your key and paste it here. It can't be typed.";
    auto& setup = t.ai->setups[0];
    t.paste(kOpenAiKey);
    TEST_ASSERT(t.b.click("sett_ai_test") && t.b.click("sett_page_glide"));
    t.tick();
    t.b.click("sett_page_ai");
    t.tick();
    for (const bool removal : { false, true }) {
        if (removal) {
            setup.working = true;
            t.tick();
        }
        t.b.click("field_ai_key");
        t.b.app->onText("x");
        TEST_ASSERT(drawsText(t.tick(), typed));
        if (!removal) t.ai->tellTest(Maker::OpenAI, AiFail::KeyWrong);
        setup.working = false;
        if (removal) setup.say = "Key removed from this PC.";
        const std::string ops = t.tick();
        TEST_ASSERT(drawsText(ops, setup.say) && !drawsText(ops, typed));
    }

    // Another good paste ends the test itself: what is said about that paste stays, also when a list of models comes
    t.paste(kOpenAiKey);
    TEST_ASSERT(t.b.click("sett_ai_test"));
    t.tick();
    t.paste(kOpenAiKey + "Second");
    TEST_ASSERT(t.tick().find("Win+V") != std::string::npos);
    setup.saved = true;
    t.ai->list.resize(1);
    t.tick();
    TEST_ASSERT(t.b.click("sett_ai_model"));
    t.tick();
    setup.working = true;
    t.tick();
    setup.working = false;
    TEST_ASSERT(t.tick().find("Win+V") != std::string::npos);

    // Or when a removal ends that ran during the paste
    AiBench other(5625);   // no list was asked for here
    other.ai->setups[0].working = true;
    other.tick();
    other.paste(kOpenAiKey);
    other.ai->setups[0].working = true;   // the paste ends a test, not a removal
    other.tick();
    other.ai->setups[0].working = false;
    TEST_ASSERT(other.tick().find("Win+V") != std::string::npos);
}

// A key that the person took out of the box while it was tested is not kept, however late the maker says yes
void testAiKeyTakenBack() {
    AiBench t(5623);
    UiBench& b = t.b;
    t.ai->setups[1].saved = true;   // a question runs with the other maker's key, and goes on
    t.ai->chosen.maker = Maker::Claude;
    TEST_ASSERT(t.ai->ask({}));
    auto away = [&] {
        b.click("sett_page_glide");
        t.tick();
        b.click("sett_page_ai");
        t.tick();
    };
    const std::function<void()> ways[] = { [&] { b.click("field_ai_key"); b.app->onText("\b"); }, [&] { b.click("sett_ai_claude"); },
        [&] { t.paste(kOpenAiKey + "Second"); }, [&] { away(); b.click("sett_ai_claude"); } };
    for (const auto& takeBack : ways) {
        b.click("sett_ai_openai");
        b.settle();
        if (b.click("field_ai_key")) {
            b.settle();
            if (b.has("ai_switch_go")) {
                TEST_ASSERT(b.click("ai_switch_cancel") && !b.app->isTextInputFocused());
                b.settle();
                TEST_ASSERT(b.click("field_ai_key"));
                b.settle();
                TEST_ASSERT(b.click("ai_switch_go"));
                b.settle();
            }
        }
        t.paste(kOpenAiKey);
        TEST_ASSERT(b.click("sett_ai_test") && t.ai->setups[0].working);
        b.settle();
        takeBack();
        TEST_ASSERT(b.settle().find("Testing") == std::string::npos && !t.ai->setups[0].working);
        t.ai->tellTest(Maker::OpenAI);
        TEST_ASSERT(!drawsText(t.tick(), "Key ending in 6789") && !t.ai->setups[0].saved && t.ai->chosen.maker == Maker::Claude);
        t.ai->setups[0] = {};
        t.ai->chosen.maker = Maker::Claude;
    }
    TEST_ASSERT(t.ai->busy && t.ai->stopped.empty());

    // Only leaving the page is not taking it back. The switch then shows what goes with the key that was accepted.
    b.click("sett_ai_openai");
    t.ai->setups[0].saved = true;
    t.ai->chosen.maker = Maker::OpenAI;
    t.tick();
    if (b.click("field_ai_key")) {
        b.settle();
        if (b.has("ai_switch_go")) { b.click("ai_switch_go"); b.settle(); }
    }
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_europe") && b.click("sett_ai_test") && t.ai->testedEurope && !t.ai->chosen.europe);
    away();
    t.ai->tellTest(Maker::OpenAI);
    TEST_ASSERT(drawsText(t.tick(), "Key accepted.") && t.ai->chosen.europe);
    TEST_ASSERT(b.click("sett_ai_europe") && !t.ai->chosen.europe);
}

// The same with the real service, and a maker of the test's own that answers when the key is already gone from the box
void testAiKeyTakenBackReal() {
    for (const bool otherMaker : { false, true }) {
        std::atomic<bool> release{ false };
        std::atomic<int> answered{ 0 };
        AiServer server([&](socket_t s) {
            aiWait([&] { return release.load(); });
            aiSay(s, "HTTP/1.1 200 OK\r\nContent-Length: 11\r\n\r\n{\"data\":[]}");
            ++answered;
        });
        cppdesk::ai::setTestServer(server.at.port);
        AiFolder keys;
        {
            const PrivateClipboard clipboard;
            UiBench b(5624, "dashboard_light");
            auto own = cppdesk::ai::systemAiService({}, keys.path);
            cppdesk::ai::AiService* const ai = own.get();
            b.app->setAiService(std::move(own));
            auto tick = [&] {
                b.shell.clock += 1000;
                b.app->onTick();
                return b.settle();
            };
            auto test = [&](const std::string& key) {
                TEST_ASSERT(ClipboardManager::setClipboardUtf8(key));
                b.click("field_ai_key");
                b.app->onText("\x16");
                b.settle();
                TEST_ASSERT(b.click("sett_ai_test") && ai->setup(Maker::OpenAI).working);
                b.settle();
            };
            b.app->openAiSettings();
            tick();
            test(kOpenAiKey);
            TEST_ASSERT(aiWait([&] { return server.seen().size() == 1; }));
            if (otherMaker) TEST_ASSERT(b.click("sett_ai_claude"));
            else b.app->onText("\b");
            TEST_ASSERT(!ai->setup(Maker::OpenAI).working);
            release = true;
            TEST_ASSERT(aiWait([&] { return answered.load() == 1; }));
            tick();
            if (otherMaker) TEST_ASSERT(b.click("sett_ai_openai"));
            tick();
            // The next key has its turn after the first one, so what the late answer does is done by then
            test(kOpenAiKey + "Second");
            const bool second = aiWait([&] { return !ai->setup(Maker::OpenAI).working && answered.load() == 2; });
            const auto s = ai->setup(Maker::OpenAI);
            TEST_ASSERT(second && s.saved && s.keyEnd == "cond" && aiLoads(keys.path, "openai-key", kOpenAiKey + "Second"));
            TEST_ASSERT(drawsText(tick(), "Key ending in cond"));

            // And one that is taken back leaves the one from before in its place
            release = false;
            test(kOpenAiKey + "Third");
            TEST_ASSERT(aiWait([&] { return server.seen().size() == 3; }));
            b.app->onText("\b");
            release = true;
            TEST_ASSERT(aiWait([&] { return answered.load() == 3; }));
            TEST_ASSERT(drawsText(tick(), "Key ending in cond") && ai->ready() && aiLoads(keys.path, "openai-key", kOpenAiKey + "Second"));
        }
        cppdesk::ai::setTestServer(0);
        cppdesk::ai::SecretStore(keys.path).remove("openai-key");
    }
}

// The tray, the taskbar and a visitor count as leaving the page
void testAiPageLeft() {
    AiBench t(5618);
    TEST_ASSERT(drawsText(t.b.settle(), "Copy and paste between computers is off while this page is open."));
    auto left = [&](const std::function<void(bool)>& leave) {
        TEST_ASSERT(t.b.app->clipboardHeldForTest() && drawsText(t.paste(kOpenAiKey), kKeyDots));
        leave(true);
        t.tick();
        TEST_ASSERT(!t.b.app->clipboardHeldForTest());
        leave(false);
        TEST_ASSERT(!drawsText(t.tick(), kKeyDots) && t.b.app->clipboardHeldForTest() && t.b.app->isTextInputFocused());
    };
    left([&](bool go) { t.b.shell.presence = go ? ui::WindowPresence::Hidden : ui::WindowPresence::Shown; });
    left([&](bool go) { t.b.shell.presence = go ? ui::WindowPresence::Minimized : ui::WindowPresence::Shown; });
    left([&](bool go) { t.b.app->showGuestForTest(go ? "Someone" : ""); });

    // But a key that is still on the clipboard is held back from the visitor
    t.paste(kClaudeKey);
    t.b.app->showGuestForTest("Someone");
    t.tick();
    TEST_ASSERT(t.b.app->clipboardHeldForTest());
}

// While the page is open nothing copied is sent and nothing that arrives is placed; what was copied then stays here
void testAiPageStopsSessions() {
    AiBench t(5627);
    FixHHost me(4985);
    me.net->setClipboardSyncEnabled(true);
    TEST_ASSERT(me.net->start());
    FixHWire viewer;
    TEST_ASSERT(viewer.loginAsViewer(me.net->hostListenPort()));
    auto quiet = [&] { return !viewer.waitFor(PacketType::CLIPBOARD_TEXT, 1800); };
    auto sent = [&](const std::string& text) {
        return fixICopyText(text) && viewer.waitFor(PacketType::CLIPBOARD_TEXT, 4000, [&](const std::vector<uint8_t>& p) { return ByteReader(p).readString() == text; });
    };
    ByteWriter theirs;
    theirs.writeString("from the other computer");

    TEST_ASSERT(fixICopyText("copied on the page") && viewer.send(PacketType::CLIPBOARD_TEXT, theirs.buffer()));
    TEST_ASSERT(quiet() && ClipboardManager::getClipboardUtf8() == "copied on the page");
    TEST_ASSERT(t.b.click("sett_page_glide"));
    t.tick();
    TEST_ASSERT(quiet() && sent("copied after it"));
    TEST_ASSERT(viewer.send(PacketType::CLIPBOARD_TEXT, theirs.buffer()));
    TEST_ASSERT(fixIWait([] { return ClipboardManager::getClipboardUtf8() == "from the other computer"; }, 4000));

    // A key that was pasted stays here, also when the page is left at once and it is copied again
    TEST_ASSERT(t.b.click("sett_page_ai"));
    t.tick();
    t.paste(kOpenAiKey);
    TEST_ASSERT(t.b.click("sett_page_glide"));
    t.tick();
    TEST_ASSERT(quiet() && fixICopyText(kOpenAiKey) && quiet() && !askAiKept(me.net->clipboardManager(), kOpenAiKey));
    viewer.close();
    me.net->stop();
}

// Also a key without the usual shape of one, with or without the line end that was copied with it
void testAiPastedKeyBlocked() {
    const std::string plain = "sk-test-only-small-words-here";
    AiBench t(5628);
    ClipboardManager& clip = t.b.net->clipboardManager();
    TEST_ASSERT(!looksLikeApiKey(plain));
    clip.history().addItem(plain, false);   // copied in a session, before the page was opened
    TEST_ASSERT(askAiKept(clip, plain));
    TEST_ASSERT(drawsText(t.paste(plain + "\r\n"), kKeyDots) && !askAiKept(clip, plain));
    TEST_ASSERT(t.b.click("sett_page_glide"));
    t.tick();
    TEST_ASSERT(askAiPolled(clip).empty());
    for (const std::string& text : { plain + "\r\n", plain }) {
        TEST_ASSERT(fixICopyText(text) && askAiPolled(clip).empty() && clip.takeTextNotSent() == TextNotSent::Key && !askAiKept(clip, text));
    }
    TEST_ASSERT(fixICopyText("something else") && askAiPolled(clip) == "something else");
}

#if defined(_WIN32)
// Text that waits because another program had the clipboard open is not written over a key
void testAiWaitingTextSparesKey() {
    AiBench t(5629);
    ClipboardManager& clip = t.b.net->clipboardManager();
    auto show = [&](const char* page) {
        TEST_ASSERT(t.b.click(page));
        t.tick();
    };
    show("sett_page_glide");
    askAiPolled(clip);
    for (const bool pasted : { false, true }) {
        TEST_ASSERT(fixICopyText(kOpenAiKey));
        askAiPolled(clip);
        askAiWhileHeld([&] { clip.applyRemoteClipboard("waits for the clipboard"); });
        show("sett_page_ai");
        TEST_ASSERT(askAiPolled(clip).empty() && ClipboardManager::getClipboardUtf8() == kOpenAiKey);
        if (pasted) {
            t.b.click("field_ai_key");
            t.b.app->onText("\x16");
            TEST_ASSERT(drawsText(t.b.settle(), kKeyDots));
        }
        // Left while yet another program has it open: that it cannot be read does not mean that the key is gone
        if (pasted) show("sett_page_glide");
        else askAiWhileHeld([&] { show("sett_page_glide"); });
        TEST_ASSERT(ClipboardManager::syncPaused() != pasted);
        for (int i = 0; i < 3; ++i) TEST_ASSERT(askAiPolled(clip).empty());
        TEST_ASSERT(ClipboardManager::getClipboardUtf8() == (pasted ? "" : kOpenAiKey));
    }
}
#endif

// The sessions go on however the page is left
void testAiPauseEnds() {
    {
        AiBench t(5630);
        auto left = [&](const std::function<void(bool)>& leave) {
            TEST_ASSERT(ClipboardManager::syncPaused());
            leave(true);
            t.tick();
            TEST_ASSERT(!ClipboardManager::syncPaused());
            leave(false);
            t.tick();
        };
        left([&](bool go) { t.b.click(go ? "sett_page_glide" : "sett_page_ai"); });
        left([&](bool go) { t.b.app->switchTabForTest(go ? ActiveTab::Dashboard : ActiveTab::Settings); });
        left([&](bool go) { t.b.shell.presence = go ? ui::WindowPresence::Hidden : ui::WindowPresence::Shown; });
        left([&](bool go) { t.b.app->showGuestForTest(go ? "Someone" : "", PERM_CLIPBOARD); });
        TEST_ASSERT(ClipboardManager::syncPaused());
    }
    TEST_ASSERT(!ClipboardManager::syncPaused());   // closed
}

// While the service does something else than a test, the page does not speak of one
void testAiServiceBusy() {
    AiBench t(5619);
    t.ai->setups[0].saved = t.ai->setups[0].working = true;   // loading, or taking a key out of the keyring
    std::string ops = t.tick();
    TEST_ASSERT(drawsText(ops, "One moment...") && ops.find("Testing") == std::string::npos);
    t.ai->setups[0].working = false;

    // Remove: what the service says about it is not hidden by a note about the last paste
    t.paste(kOpenAiKey);
    TEST_ASSERT(t.b.click("sett_ai_remove"));
    t.b.settle();
    TEST_ASSERT(t.b.click("sett_ask_yes"));
    t.ai->setups[0].say = "It could not be checked.";
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "It could not be checked.") && ops.find("Win+V") == std::string::npos);
}

// A key is kept, but cannot be read, or could not be taken out of its place
void testAiKeyKeptNotUsable() {
    AiBench t(5620);
    t.ai->setups[0].saved = true;
    t.ai->usable[0] = false;
    t.ai->setups[0].say = "The saved key cannot be read. Paste it again, or use Remove.";
    std::string ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Saved key") && drawsText(ops, "Kept on this PC, but CppDesk can't use it.") && drawsText(ops, t.ai->setups[0].say));
    TEST_ASSERT(t.b.has("sett_ai_remove") && !t.b.has("sett_ai_model") && !t.b.has("sett_ai_usage"));

    // Looking at such a key does not take the good one out of use
    t.ai->usable[0] = true;
    t.ai->setups[1].saved = true;
    t.ai->usable[1] = false;
    t.tick();
    TEST_ASSERT(t.b.click("sett_ai_claude") && t.ai->chosen.maker == Maker::OpenAI);
}

// Resetting keeps the keys, and the question before it says so when there is one
void testAiResetSaysKeysStay() {
    AiBench t(5667);
    t.b.h = 1400.0f;
    TEST_ASSERT(t.b.click("sett_page_general"));
    for (const int saved : { -1, 0, 1 }) {
        for (int i : { 0, 1 }) t.ai->setups[i].saved = i == saved;
        t.tick();
        TEST_ASSERT(t.b.click("sett_reset_defaults"));
        const std::string ops = t.b.settle();
        TEST_ASSERT(drawsText(ops, saved < 0 ? "You can't undo this." : "You can't undo this. Saved AI keys are not removed."));
        TEST_ASSERT(t.b.click("sett_ask_no"));
        t.b.settle();
    }
}

struct Redirect {
    std::streambuf *out, *err, *clog;
    explicit Redirect(std::streambuf* to) : out(std::cout.rdbuf(to)), err(std::cerr.rdbuf(to)), clog(std::clog.rdbuf(to)) {}
    ~Redirect() { std::cout.rdbuf(out); std::cerr.rdbuf(err); std::clog.rdbuf(clog); }
};

// The whole way of a key, and every place it could turn up in
void testAiKeyNowhere() {
    std::ostringstream log;
    std::string drawn, files;
    bool gotKey = false;
    {
        const Redirect redirect(log.rdbuf());
        AiBench t(5621);
        auto look = [&](const std::string& ops) {
            drawn += ops;
            files += configText(t.b.id);
        };
        look(t.paste(kClaudeKey));   // refused
        look(t.paste(kOpenAiKey));
        for (int i = 0; i < 30; ++i) look(t.b.frame());
        for (const AiFail why : { AiFail::NoNetwork, AiFail::KeyWrong, AiFail::None }) {
            t.b.click("sett_ai_test");
            look(t.b.settle());
            t.ai->tellTest(Maker::OpenAI, why);
            look(t.tick());
        }
        gotKey = t.ai->tested == std::vector<std::string>(3, kOpenAiKey) && t.ai->setups[0].saved;
        t.b.click("sett_ai_europe");
        look(t.paste(kOpenAiKey));
        t.b.app->showGuestForTest("Someone");
        look(t.tick());
        t.b.app->showGuestForTest("");
        look(t.tick());
        t.b.click("sett_page_glide");
        look(t.tick());
    }
    TEST_ASSERT(gotKey && drawn.find("Key ending in 6789") != std::string::npos && files.find("ai_openai_model") != std::string::npos);
    for (const std::string* place : { &drawn, &files }) TEST_ASSERT(place->find("TEST") == std::string::npos && place->find("sk-proj-") == std::string::npos);
    TEST_ASSERT(log.str().find("TESTabcdef") == std::string::npos && log.str().find("TEST_abcdef") == std::string::npos && log.str().find("sk-") == std::string::npos);
}

// The same with the real service and HTTPS client, and a maker that says the key back in its answers and errors
void testAiKeyNowhereReal() {
    const auto holdsPart = [](const std::string& bytes, const std::string& key) {   // 12 characters of it are enough
        for (size_t at = key.find("TEST"); at + 12 <= key.size(); ++at) if (aiHoldsKey(bytes, key.substr(at, 12))) return true;
        return false;
    };
    TEST_ASSERT(holdsPart("..." + kOpenAiKey.substr(kOpenAiKey.size() - 12), kOpenAiKey) && !holdsPart("sk-proj-", kOpenAiKey));
    for (const Maker maker : { Maker::OpenAI, Maker::Claude }) {
        const bool claude = maker == Maker::Claude;
        const std::string key = claude ? kClaudeKey : kOpenAiKey;
        std::atomic<bool> refuse{ false };
        AiServer* at = nullptr;
        AiServer server([&](socket_t s) {
            const auto whole = [&](const std::string& status, const std::string& body) {
                aiSay(s, "HTTP/1.1 " + status + "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body);
            };
            if (refuse) whole("401 Unauthorized\r\nX-Key: " + key, "{\"error\":{\"type\":\"" + key + "\",\"code\":\"" + key + "\",\"message\":\"Wrong key: " + key + "\"}}");
            else if (at->seen().back().starts_with("GET")) whole("200 OK", "{\"data\":[]}");
            else aiSay(s, kAiStream + aiChunk(aiPiece(maker, "It is " + key + " or " + key.substr(0, 20))) + aiChunk(aiPiece(maker, key.substr(20) + " there")) + aiChunk(aiEnd(maker)) + "0\r\n\r\n");
        });
        at = &server;
        cppdesk::ai::setTestServer(server.at.port);
        AiFolder keys;
        std::ostringstream log;
        std::string found;   // drawn, the settings, the answers and what is said about them
        bool worked = false, sealed = false;
        {
            const Redirect redirect(log.rdbuf());
            const PrivateClipboard clipboard;
            UiBench b(5629, "dashboard_light");
            auto own = cppdesk::ai::systemAiService({}, keys.path);
            cppdesk::ai::AiService* const ai = own.get();
            b.app->setAiService(std::move(own));
            const auto look = [&] {
                b.shell.clock += 1000;
                b.app->onTick();
                found += b.settle() + configText(b.id) + ai->setup(maker).say;
            };
            const auto test = [&] {
                if (!ClipboardManager::setClipboardUtf8(key)) return false;
                b.click("field_ai_key");
                b.app->onText("\x16");
                look();
                const bool done = b.click("sett_ai_test") && aiWait([&] { return !ai->setup(maker).working; });
                look();
                return done;
            };
            const auto ask = [&](AiFail want) {
                cppdesk::ai::AiAsk a = aiQuestion("What is this?", cppdesk::ai::Subject::OtherComputer);
                a.turns.back().picture = cppdesk::ai::AiPicture{ { 'p', 'n', 'g' }, 1, 1 };
                bool done = false;
                if (!ai->ask(std::move(a))) return false;
                return aiWait([&] {
                    for (const auto& u : ai->takeUpdates()) {
                        found += u.moreText + u.say;
                        done = u.done && u.fail == want;
                    }
                    return done;
                });
            };
            b.app->openAiSettings();
            look();
            if (claude) b.click("sett_ai_claude");
            look();
            worked = test() && ai->setup(maker).saved && ask(AiFail::None);
            refuse = true;
            worked = worked && ask(AiFail::KeyWrong) && test() && ai->setup(maker).fail == AiFail::KeyWrong && ai->setup(maker).saved;
            b.id.resetSettingsToDefault();
            look();
            for (const auto& f : keys.files()) {
                sealed = true;
                found += aiFileText(f);
            }
            ai->removeAccount(maker);
            worked = worked && aiWait([&] { return !ai->setup(maker).working; }) && !ai->setup(maker).saved;
            look();
        }
        cppdesk::ai::setTestServer(0);
        TEST_ASSERT(worked && server.seen().size() == 4 && found.find("[key removed]") != std::string::npos);
#if defined(_WIN32)
        TEST_ASSERT(sealed);
#else
        TEST_ASSERT(!sealed);   // without a keyring it is only in memory
#endif
        TEST_ASSERT(!holdsPart(found, key) && !holdsPart(log.str(), key));
        for (const std::string& r : server.seen()) {   // in its header, once, and nowhere else
            const std::string bearer = "Bearer " + key;
            const size_t is = r.find(bearer);
            TEST_ASSERT(is != std::string::npos && !holdsPart(r.substr(0, is) + r.substr(is + bearer.size()), key));
        }
    }
}

#if defined(_WIN32)
// Another program that has the clipboard open, until this ends. Needs a PrivateClipboard.
struct ClipboardHog {
    const HDESK desk = CreateDesktopW(L"cppdesk_test", nullptr, nullptr, 0, GENERIC_ALL, nullptr);   // for a window beside the user's
    std::promise<bool> held;
    std::promise<void> release;
    std::thread holder;
    ClipboardHog() {
        holder = std::thread([this] {
            SetThreadDesktop(desk);
            const HWND w = CreateWindowW(L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
            const bool open = w && OpenClipboard(w);
            held.set_value(open);
            release.get_future().wait();
            if (open) CloseClipboard();
            if (w) DestroyWindow(w);
        });
        TEST_ASSERT(desk && held.get_future().get());
    }
    ~ClipboardHog() {
        release.set_value();
        holder.join();
        CloseDesktop(desk);
    }
};

// Another program has the clipboard open: the page must not say that the key is gone from it
void testAiClipboardBusy() {
    const PrivateClipboard clipboard;
    TEST_ASSERT(ClipboardManager::setClipboardUtf8(kOpenAiKey));
    {
        const ClipboardHog hog;
        TEST_ASSERT(!AppUi::takeOffClipboardForTest(kOpenAiKey));
    }
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == kOpenAiKey);
    TEST_ASSERT(AppUi::takeOffClipboardForTest(kOpenAiKey) && ClipboardManager::getClipboardUtf8().empty());
    ClipboardManager::setClipboardUtf8("something newer");
    TEST_ASSERT(AppUi::takeOffClipboardForTest(kOpenAiKey) && ClipboardManager::getClipboardUtf8() == "something newer");
}
#elif defined(__linux__)
// Another program that owns the clipboard and never answers, until this ends
struct ClipboardHog {
    Display* const peer = XOpenDisplay(nullptr);
    ClipboardHog() {
        XSetSelectionOwner(peer, XInternAtom(peer, "CLIPBOARD", 0), XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0), CurrentTime);
        XSync(peer, 0);
    }
    ~ClipboardHog() { XCloseDisplay(peer); }
};
#endif

#if defined(_WIN32) || defined(__linux__)
// A program that hangs has the clipboard, and each look waits for it: after a few they are rare. A key may be there, so the pause stays.
void testAiClipboardHung() {
#if defined(__linux__)
    if (Display* const x = XOpenDisplay(nullptr)) XCloseDisplay(x);
    else return;
#endif
    AiBench t(5619);
    TEST_ASSERT(ClipboardManager::setClipboardUtf8("not a key"));
    {
        const ClipboardHog hog;
        TEST_ASSERT(t.b.click("sett_page_glide"));
        for (int i = 0; i < 7; ++i) {
            t.tick();
            TEST_ASSERT(t.b.app->clipboardHeldForTest());
        }
    }
    TEST_ASSERT(ClipboardManager::setClipboardUtf8("something else"));
    t.tick();
    TEST_ASSERT(t.b.app->clipboardHeldForTest());   // not looked at yet
    t.tick(10000);
    TEST_ASSERT(!t.b.app->clipboardHeldForTest());
}
#endif

// Copied text stays here while the page is open, and until no key is left on the clipboard
void testAiHoldsClipboard() {
    AiBench t(5612);
    TEST_ASSERT(t.b.app->clipboardHeldForTest());
    t.paste(kClaudeKey);   // refused, so it is still there
    TEST_ASSERT(ClipboardManager::getClipboardUtf8() == kClaudeKey);
    TEST_ASSERT(t.b.click("sett_page_glide"));
    t.tick();
    t.tick();
    TEST_ASSERT(t.b.app->clipboardHeldForTest());
    ClipboardManager::setClipboardUtf8("something else");
    t.tick();
    TEST_ASSERT(!t.b.app->clipboardHeldForTest());

    // What was pasted and not tested is gone with the page
    TEST_ASSERT(t.b.click("sett_page_ai"));
    t.tick();
    TEST_ASSERT(t.b.app->clipboardHeldForTest() && drawsText(t.paste(kOpenAiKey), kKeyDots));
    TEST_ASSERT(t.b.click("sett_page_glide"));
    t.tick();
    TEST_ASSERT(!t.b.app->clipboardHeldForTest() && !t.b.app->isTextInputFocused());
    TEST_ASSERT(t.b.click("sett_page_ai"));
    const std::string ops = t.tick();
    TEST_ASSERT(!drawsText(ops, kKeyDots) && ops.find("Win+V") == std::string::npos);
}

void testAiPageDuringVisit() {
    AiBench t(5613);
    t.paste(kOpenAiKey);
    t.b.app->showGuestForTest("Someone");
    const std::string first = t.b.frame();   // before the next tick too
    TEST_ASSERT(drawsText(first, "Not available while someone is connected to this PC") && !drawsText(first, kKeyDots) && !t.b.has("field_ai_key"));
    t.b.app->onText("\r");
    TEST_ASSERT(t.ai->tested.empty());
    t.tick();
    TEST_ASSERT(t.ai->isBlocked && !t.b.has("sett_ai_test"));
    t.b.app->showGuestForTest("");
    const std::string ops = t.tick();
    TEST_ASSERT(!t.ai->isBlocked && t.b.has("field_ai_key") && !drawsText(ops, kKeyDots));   // the key was forgotten
}

void testAiVisitCard() {
    const std::string words = "Someone controlled this PC. Replace your AI key if you do not trust them.";
    AiBench t(5614);
    auto visit = [&](uint8_t permissions, bool paired) {
        t.b.app->showGuestForTest("Someone", permissions, paired);
        TEST_ASSERT(!drawsText(t.tick(), words) && !t.b.has("ai_visit_close"));   // nor one from an earlier visit
        t.b.app->showGuestForTest("");
        return drawsText(t.tick(), words);
    };
    TEST_ASSERT(!visit(PERM_ALL, false));   // no key to replace
    t.ai->setups[0].saved = true;
    TEST_ASSERT(!visit(PERM_CLIPBOARD, false) && !visit(PERM_ALL, true));
    t.b.app->switchTabForTest(ActiveTab::Dashboard);
    TEST_ASSERT(visit(PERM_ALL, false));
    TEST_ASSERT(drawsText(t.tick(3600000), words));   // whoever comes back to the PC later still sees it
    TEST_ASSERT(visit(PERM_ALL, true));   // a later visitor neither sees it nor takes it away
    TEST_ASSERT(t.b.click("ai_visit_open"));
    TEST_ASSERT(!drawsText(t.tick(), words) && t.b.has("field_ai_key"));
    TEST_ASSERT(visit(PERM_INPUT, false) && t.b.click("ai_visit_close") && !drawsText(t.tick(), words));
}

void testAiSetupShown() {
    AiBench t(5615);
    UiBench& b = t.b;
    TEST_ASSERT(b.has("sett_ai_europe") && !b.has("sett_ai_model") && !b.has("sett_ai_remove"));
    TEST_ASSERT(b.click("sett_ai_get") && b.shell.openedUrls.back() == "https://platform.openai.com/api-keys");
    TEST_ASSERT(b.app->regionRect("sett_ai_get")->bottom < b.app->regionRect("field_ai_key")->top);   // first a key, then the box for it
    TEST_ASSERT(drawsText(b.settle(), "Make a key only for CppDesk, with a small spending limit and an end date."));
    TEST_ASSERT(b.click("sett_ai_europe"));
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_test") && t.ai->testedEurope);
    t.ai->tellTest(Maker::OpenAI, AiFail::KeyWrong);
    TEST_ASSERT(drawsText(t.tick(), cppdesk::ai::failText(AiFail::KeyWrong, Maker::OpenAI)));
    TEST_ASSERT(b.click("sett_ai_test"));

    const std::pair<Kept, const char*> kept[] = { { Kept::Sealed, "Kept on this PC, locked to your Windows account." }, { Kept::Keyring, "Kept in this system's keyring." },
        { Kept::UntilClose, "Kept only until you close CppDesk. This PC has no safe place for it." }, { Kept::OldKeyLeft, "Kept until you close CppDesk. Another key may still be saved: use Remove." } };
    for (const auto& [where, says] : kept) {
        t.ai->tellTest(Maker::OpenAI, AiFail::None, where);
        const std::string ops = t.tick();
        TEST_ASSERT(drawsText(ops, says) && drawsText(ops, t.ai->setups[0].say) && ops.find("paste this one again") == std::string::npos);
        TEST_ASSERT(drawsText(ops, "The test only lists models, so it can't tell if there is credit."));
    }
    TEST_ASSERT(drawsText(b.settle(), "Set a limit there, or delete a key for good.") && t.ai->chosen.europe);
    TEST_ASSERT(b.app->regionRect("sett_ai_get")->top > b.app->regionRect("field_ai_key")->bottom);

    // Europe for a new key does not touch the one in use; without a new one it is about the one in use
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_europe") && t.ai->chosen.europe);
    b.click("field_ai_key");
    b.app->onText("\b");
    b.settle();
    TEST_ASSERT(b.click("sett_ai_europe") && !t.ai->chosen.europe);
    b.settle();
    t.ai->used = { 3, 1234, 567 };
    TEST_ASSERT(drawsText(t.tick(), "3 questions since CppDesk was started") && drawsText(b.settle(), "1234 tokens sent, 567 received"));
    TEST_ASSERT(b.click("sett_ai_usage") && b.shell.openedUrls.back() == "https://platform.openai.com/usage");

    // The list of models is asked for when somebody opens it, once
    t.ai->list.resize(1);
    t.tick();
    TEST_ASSERT(t.ai->listed == 0 && b.click("sett_ai_model"));
    t.tick();
    t.tick();
    TEST_ASSERT(t.ai->listed == 1);
    // Why the list did not come stands at the menu, not at the key box, and opening the menu again asks again
    t.ai->setups[0].fail = AiFail::NoNetwork;
    t.ai->setups[0].say = cppdesk::ai::failText(AiFail::NoNetwork, Maker::OpenAI);
    tourKey(b, VK_ESCAPE);
    const std::string failed = t.tick();
    const size_t why = failed.find("|" + t.ai->setups[0].say + "\n");
    TEST_ASSERT(why != std::string::npos && why > failed.find("|Which one answers.") && !b.has("sett_ai_model_model-a"));
    TEST_ASSERT(b.click("sett_ai_model"));
    t.tick();
    t.tick();
    TEST_ASSERT(t.ai->listed == 2);
    t.ai->setups[0].fail = AiFail::None;
    t.ai->setups[0].say.clear();
    t.ai->list.push_back({ "model-b", "Model B" });
    b.settle();
    TEST_ASSERT(b.click("sett_ai_model_model-b") && t.ai->chosen.openAiModel == "model-b" && t.ai->chosen.maker == Maker::OpenAI);

    // Looking at the other maker changes nothing until it has a key
    b.settle();
    TEST_ASSERT(b.click("sett_ai_claude"));
    TEST_ASSERT(t.ai->chosen.maker == Maker::OpenAI);
    b.settle();
    TEST_ASSERT(!b.has("sett_ai_europe") && !b.has("sett_ai_remove"));
    // Anthropic has no limit for one key, only for a workspace
    TEST_ASSERT(drawsText(b.settle(), "Make a key only for CppDesk, with an end date, in a workspace with a small spending limit."));
    TEST_ASSERT(b.click("sett_ai_get") && b.shell.openedUrls.back() == "https://platform.claude.com/keys/api-keys");
    t.ai->setups[1].saved = true;
    TEST_ASSERT(b.click("sett_ai_openai") && b.click("sett_ai_claude") && t.ai->chosen.maker == Maker::Claude);

    const std::string claude = b.settle();
    TEST_ASSERT(drawsText(claude, "See when it ends, or delete a key for good.") && claude.find("Set a limit there") == std::string::npos);
    TEST_ASSERT(b.click("sett_ai_usage") && b.shell.openedUrls.back() == "https://platform.claude.com/spending/api-usage");

    // Removing asks first, and says what the service says
    TEST_ASSERT(b.click("sett_ai_remove"));
    b.settle();
    TEST_ASSERT(t.ai->setups[1].saved && b.click("sett_ask_yes") && !t.ai->setups[1].saved);
    t.ai->setups[1].say = "It could not be checked.";
    TEST_ASSERT(drawsText(t.tick(), "It could not be checked."));
    TEST_ASSERT(drawsText(b.settle(), "CppDesk is not made or approved by OpenAI or Anthropic."));
}

// Only the tooltip font wraps: words in any other one end inside their box
bool wordsFit(const std::string& ops) {
    ui::RecordingCanvas measure;
    bool fit = true;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        float l = 0.0f, t = 0.0f, r = 0.0f, b = 0.0f;
        char font[16] = {};
        if (std::sscanf(line.c_str(), "drawText %f %f %f %f %15s", &l, &t, &r, &b, font) != 5 || l < 230.0f) continue;   // the sidebar is not this page's
        const std::string role = font, text = line.substr(line.find('|') + 1);
        if (role != "Small" && role != "Body") continue;
        if (measure.measureTextWidth(text, role == "Small" ? ui::FontRole::Small : ui::FontRole::Body) <= r - l + 1.0f) continue;
        std::cout << "  too long: " << text << std::endl;
        fit = false;
    }
    return fit;
}

// In the smallest window with the largest text nothing leaves the page, and every control can be scrolled to
void testAiPageFits() {
    WideCanvas wide;
    AiBench t(5616);
    t.ai->setups[0] = { true, false, Kept::OldKeyLeft, "6789", AiFail::KeyNoRight, cppdesk::ai::failText(AiFail::KeyNoRight, Maker::OpenAI) };
    for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 640.0f, 420.0f } }) {
        for (int f = 0; f < 90; ++f) t.b.app->render(wide, w, h, 1.0 / 60.0);
        float left = 1.0e6f, right = 0.0f;
        for (const ClickRegion& c : t.b.app->regionsForTest()) {
            if (!c.id.starts_with("sett_ai_") && c.id != "field_ai_key") continue;
            if (c.rect.right < 0.0f) continue;   // scrolled out
            left = std::min(left, c.rect.left);
            right = std::max(right, c.rect.right);
        }
        TEST_ASSERT(left > 0.0f && right > left && right <= w - 16.0f);
    }

    t.b.w = 900.0f;
    t.b.h = 600.0f;
    TEST_ASSERT(wordsFit(t.b.settle()));
    t.b.app->showGuestForTest("Someone");
    t.tick();
    t.b.app->showGuestForTest("");
    TEST_ASSERT(wordsFit(t.tick()));   // with the card
}

} // namespace

void testAskAiSettings() {
    std::cout << "[ASK] The AI helper's settings, its key box, and visitors..." << std::endl;
    testAiChoicesAreKept();
    testAiTick();
    testAiNotesSeen();
    testAiKeyBox();
    testAiKeyRefused();
    testAiKeyKeptAfterFailure();
    testAiResultShown();
    testAiKeyTakenBack();
    testAiKeyTakenBackReal();
    testAiHoldsClipboard();
#if defined(_WIN32) || defined(__linux__)
    testAiClipboardHung();
#endif
    testAiPageLeft();
    testAiPageStopsSessions();
    testAiPastedKeyBlocked();
#if defined(_WIN32)
    testAiWaitingTextSparesKey();
#endif
    testAiPauseEnds();
    testAiServiceBusy();
    testAiKeyKeptNotUsable();
    testAiResetSaysKeysStay();
    testAiKeyNowhere();
    testAiKeyNowhereReal();
#if defined(_WIN32)
    testAiClipboardBusy();
#endif
    testAiPageDuringVisit();
    testAiVisitCard();
    testAiSetupShown();
    testAiPageFits();
}
