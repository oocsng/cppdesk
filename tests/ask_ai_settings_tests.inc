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
        TEST_ASSERT(s.ai == cppdesk::ai::AiChoice{} && s.aiNotesSeen == 0 && !s.aiPictureNoteSeen);
        s.ai = { Maker::Claude, Way::Account, "model-o\nwelcome_seen=0", "model-c", true, true, true };
        s.aiNotesSeen = 5;
        s.aiPictureNoteSeen = true;
        id.updateSettings(s);
    }
    {
        IdentityManager id(instance);
        id.loadOrCreate();
        const AppSettings s = id.settings();
        TEST_ASSERT(s.ai.maker == Maker::Claude && s.ai.way == Way::Account && s.ai.claudeModel == "model-c" && s.ai.openAiModel.starts_with("model-o"));
        TEST_ASSERT(s.ai.europe && s.ai.openAiKey && s.ai.claudeKey && s.aiNotesSeen == 5 && s.aiPictureNoteSeen);
        id.resetSettingsToDefault();   // the keys are still there, so where they are stays known; what was said is said again
        TEST_ASSERT(id.settings().ai == s.ai && id.settings().aiNotesSeen == 0 && !id.settings().aiPictureNoteSeen);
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
    TEST_ASSERT(b.app->activeTabForTest() == ActiveTab::Settings && drawsText(b.settle(), "AI helper"));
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
    const std::string copied = "  " + kClaudeKey.substr(0, 20) + "\r\n" + kClaudeKey.substr(20) + " \n";
    std::string ops = t.paste(copied);
    TEST_ASSERT(drawsText(ops, kKeyDots) && ops.find("sk-ant") == std::string::npos && ops.find("6789") == std::string::npos);
    TEST_ASSERT(ClipboardManager::getClipboardUtf8().empty());
    TEST_ASSERT(b.app->keyOffClipboardForTest() == CryptoUtils::sha256Hex(copied));
    TEST_ASSERT(ops.find("Win+V") != std::string::npos);

    // Nothing gets out, and typing does not get in
    b.app->onText("\x03");
    TEST_ASSERT(ClipboardManager::getClipboardUtf8().empty());
    b.app->onText("x");
    TEST_ASSERT(drawsText(b.settle(), kKeyDots));
    TEST_ASSERT(b.click("sett_ai_test"));
    TEST_ASSERT(t.ai->tested == std::vector<std::string>{ kClaudeKey });
    ops = b.settle();
    TEST_ASSERT(!drawsText(ops, kKeyDots) && drawsText(ops, "Testing the key..."));
    TEST_ASSERT(b.click("sett_ai_test") && t.ai->tested.size() == 1);   // a double click

    t.ai->tellTest(Maker::Claude);
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Key ending in 6789") && ops.find("Key accepted.") != std::string::npos);
    TEST_ASSERT(ops.find("sk-ant") == std::string::npos && configText(b.id).find("TEST") == std::string::npos && configText(b.id).find("6789") == std::string::npos);

    // A longer key looks the same; Backspace takes all of it, Enter tests it
    TEST_ASSERT(drawsText(t.paste(kClaudeKey + std::string(80, 'Z')), kKeyDots));
    b.app->onText("\b");
    TEST_ASSERT(!drawsText(b.settle(), kKeyDots));
    b.app->onText("\r");
    TEST_ASSERT(t.ai->tested.size() == 1);
    t.paste(kClaudeKey);
    b.app->onText("\r");
    TEST_ASSERT(t.ai->tested.size() == 2);
}

void testAiKeyRefused() {
    AiBench t(5611);
    const struct { Maker maker; std::string text; const char* says; } cases[] = {
        { Maker::OpenAI, kClaudeKey, "This is a Claude key. Choose Claude above and paste it again." },
        { Maker::Claude, kOpenAiKey, "This is an OpenAI key. Choose OpenAI above and paste it again." },
        { Maker::Claude, "sk-ant-admin01-TEST_abcdef-0123456789", "This is an admin key. It can change the whole account. Make a normal API key." },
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
}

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
        TEST_ASSERT(!drawsText(t.tick(), words));
        t.b.app->showGuestForTest("");
        return drawsText(t.tick(), words);
    };
    TEST_ASSERT(!visit(PERM_ALL, false));   // no key to replace
    t.ai->setups[0].saved = true;
    TEST_ASSERT(!visit(PERM_CLIPBOARD, false) && !visit(PERM_ALL, true));
    t.b.app->switchTabForTest(ActiveTab::Dashboard);
    TEST_ASSERT(visit(PERM_ALL, false));
    TEST_ASSERT(drawsText(t.tick(3600000), words));   // whoever comes back to the PC later still sees it
    TEST_ASSERT(t.b.click("ai_visit_open"));
    TEST_ASSERT(!drawsText(t.tick(), words) && t.b.has("field_ai_key"));
    TEST_ASSERT(visit(PERM_INPUT, false) && t.b.click("ai_visit_close") && !drawsText(t.tick(), words));
}

void testAiSetupShown() {
    AiBench t(5615);
    UiBench& b = t.b;
    TEST_ASSERT(b.has("sett_ai_europe") && !b.has("sett_ai_model") && !b.has("sett_ai_remove"));
    TEST_ASSERT(b.click("sett_ai_get") && b.shell.openedUrls.back() == "https://platform.openai.com/api-keys");
    TEST_ASSERT(b.click("sett_ai_europe"));
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_test") && t.ai->chosen.europe);
    t.ai->tellTest(Maker::OpenAI, AiFail::KeyWrong);
    TEST_ASSERT(drawsText(t.tick(), cppdesk::ai::failText(AiFail::KeyWrong, Maker::OpenAI)));
    t.paste(kOpenAiKey);
    TEST_ASSERT(b.click("sett_ai_test"));

    const std::pair<Kept, const char*> kept[] = { { Kept::Sealed, "Kept on this PC, locked to your Windows account." }, { Kept::Keyring, "Kept in this system's keyring." },
        { Kept::UntilClose, "Kept only until you close CppDesk. This PC has no safe place for it." }, { Kept::OldKeyLeft, "Kept only until you close CppDesk. It could not be saved." } };
    for (const auto& [where, says] : kept) {
        t.ai->tellTest(Maker::OpenAI, AiFail::None, where);
        const std::string ops = t.tick();
        TEST_ASSERT(drawsText(ops, says) && (ops.find("the old one is back") != std::string::npos) == (where == Kept::OldKeyLeft));
    }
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
    t.ai->list.push_back({ "model-b", "Model B" });
    b.settle();
    TEST_ASSERT(b.click("sett_ai_model_model-b") && t.ai->chosen.openAiModel == "model-b" && t.ai->chosen.maker == Maker::OpenAI);

    // Looking at the other maker changes nothing until it has a key
    b.settle();
    TEST_ASSERT(b.click("sett_ai_claude"));
    TEST_ASSERT(t.ai->chosen.maker == Maker::OpenAI);
    b.settle();
    TEST_ASSERT(!b.has("sett_ai_europe") && !b.has("sett_ai_remove"));
    t.ai->setups[1].saved = true;
    TEST_ASSERT(b.click("sett_ai_openai") && b.click("sett_ai_claude") && t.ai->chosen.maker == Maker::Claude);

    // Removing asks first, and says what the service says
    b.settle();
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
    testAiHoldsClipboard();
    testAiPageDuringVisit();
    testAiVisitCard();
    testAiSetupShown();
    testAiPageFits();
}
