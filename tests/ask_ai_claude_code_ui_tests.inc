// "Run AI assistant on this PC" in Settings and where questions are asked. The service is a fake one; nothing is started.

namespace {

struct CodeBench : AiBench {
    explicit CodeBench(uint64_t instance) : AiBench(instance) {
        ai->codeOffered = true;
        tick();
    }
};

const char* const kCodeRow = "Run AI assistant on this PC";
const char* const kCodeSignOut = "To sign out of your account itself, open Claude Code and type /logout. CppDesk never does that.";

void testCodeHidden() {
    AiBench t(5640);
    TEST_ASSERT(!t.b.has("sett_code_check") && t.tick().find("Claude Code") == std::string::npos && t.tick().find("Claude plan") == std::string::npos);
    t.ai->setups[1].saved = true;
    t.ai->chosen.maker = Maker::Claude;
    t.ai->chosen.way = Way::Account;   // used when it was offered: the key is what is used now, and is shown as that
    t.ai->chosen.claudeCode = "2.1.354";
    t.b.click("sett_ai_claude");
    t.tick();
    TEST_ASSERT(t.b.has("sett_ai_usage") && !t.b.has("sett_code_off") && t.b.app->aiReady());
}

void testCodeCheckAndOff() {
    CodeBench t(5641);
    UiBench& b = t.b;
    std::string ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Do you have a Claude plan?") && drawsText(ops, kCodeRow) && drawsText(ops, "Runs Claude Code on this PC with your own account."));
    // Said before the first start
    for (const char* said : { "sent to Anthropic", "used for training", "kept up to 5 years", "count against", "does not install it", "asks it one short question", "employer", "an API key is the better choice" })
        TEST_ASSERT(ops.find(said) != std::string::npos);
    TEST_ASSERT(b.has("field_ai_key") && b.click("sett_code_check") && t.ai->did == std::vector<std::string>{ "check" });
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "One moment...") && !b.has("sett_code_check") && b.has("sett_code_cancel") && !b.app->aiReady());
    t.ai->tellCode(AiFail::Program, "Claude Code was not found on this PC.");
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Claude Code was not found on this PC.") && b.has("sett_code_check") && !b.app->aiReady());
    TEST_ASSERT(b.click("sett_code_check"));
    t.tick();
    t.ai->tellCode();
    ops = t.tick();
    TEST_ASSERT(ops.find("set up another address or rules in Claude Code") != std::string::npos);   // also while it is on
    TEST_ASSERT(b.click("sett_code_check"));
    t.tick();
    TEST_ASSERT(b.click("sett_code_cancel") && t.ai->did.back() == "stop check");
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "It uses your Claude plan (pro), me@example.com.") && drawsText(ops, kCodeSignOut) && b.app->aiReady() && !b.has("sett_ai_usage"));
    TEST_ASSERT(b.id.settings().ai.claudeCode == "2.1.354" && b.id.settings().ai.way == Way::Account && configText(b.id).find("me@example.com") == std::string::npos);
    TEST_ASSERT(b.click("sett_ai_model"));
    b.settle();
    TEST_ASSERT(b.click("sett_ai_model_model-b") && t.ai->chosen.claudeCodeModel == "model-b" && t.ai->chosen.claudeModel.empty());
    b.settle();

    // Turned off: CppDesk forgets it, and touches nothing of Claude Code
    TEST_ASSERT(b.click("sett_code_off") && t.ai->did.back() == "off");
    ops = t.tick();
    TEST_ASSERT(b.has("sett_code_check") && !b.has("sett_code_off") && !b.app->aiReady() && b.id.settings().ai.claudeCode.empty() && b.id.settings().ai.way == Way::Key && !drawsText(ops, kCodeSignOut));
}

void testCodeOrKey() {
    CodeBench t(5642);
    UiBench& b = t.b;
    t.ai->setups[0].saved = t.ai->setups[1].saved = true;
    t.ai->tellCode();
    t.tick();
    TEST_ASSERT(b.click("sett_ai_claude") && t.ai->chosen.way == Way::Account);
    t.tick();
    TEST_ASSERT(b.click("sett_code_key") && t.ai->chosen.maker == Maker::Claude && t.ai->chosen.way == Way::Key);
    t.tick();
    TEST_ASSERT(b.has("sett_ai_usage") && b.click("sett_code_use") && t.ai->chosen.maker == Maker::Claude && t.ai->chosen.way == Way::Account);
    t.tick();
    // A look at OpenAI and back never ends at the key that costs money
    b.click("sett_ai_openai");
    t.tick();
    TEST_ASSERT(t.ai->chosen.maker == Maker::OpenAI && t.ai->chosen.way == Way::Key && b.click("sett_ai_claude") && t.ai->chosen.maker == Maker::Claude && t.ai->chosen.way == Way::Account);
    // Keys are kept beside it, and the other plan too
    t.ai->offered = true;
    t.ai->chatGpt.state = SignIn::Done;
    AppSettings s = b.id.settings();
    s.aiPlanSaid = true;
    b.id.updateSettings(s);
    t.tick();
    TEST_ASSERT(b.click("sett_gpt_plan") && t.ai->chosen.maker == Maker::OpenAI && t.ai->chosen.way == Way::Account);
    t.tick();
    TEST_ASSERT(b.click("sett_code_use") && t.ai->chosen.maker == Maker::Claude && t.ai->chosen.way == Way::Account);
}

void testCodeVisit() {
    CodeBench t(5643);
    t.ai->tellCode();
    t.b.app->showGuestForTest("Someone");
    t.tick();
    TEST_ASSERT(!t.b.has("sett_code_off") && !t.b.has("sett_code_check"));
    TEST_ASSERT(t.ai->isBlocked && !t.b.app->aiReady());
    t.b.app->showGuestForTest("");
    TEST_ASSERT(drawsText(t.tick(), "Someone controlled this PC. Sign out in Claude Code with /logout and sign in again if you do not trust them."));
    t.ai->setups[0].saved = true;
    TEST_ASSERT(drawsText(t.tick(), "Someone controlled this PC. Replace your AI key and sign out in Claude Code with /logout and sign in again if you do not trust them."));
    // Files are enough to take the sign-in of Claude Code along, but not a key
    const std::string files = "Someone could open files on this PC. Sign out in Claude Code with /logout and sign in again if you do not trust them.";
    const auto visit = [](CodeBench& c, uint8_t permissions) {
        c.b.app->showGuestForTest("Someone", permissions);
        c.tick();
        c.b.app->showGuestForTest("");
        return c.tick();
    };
    CodeBench f(5646);
    f.ai->setups[0].saved = true;
    TEST_ASSERT(!drawsPart(visit(f, PERM_FILE_TRANSFER), "Someone could open"));
    f.ai->tellCode();
    TEST_ASSERT(!drawsPart(visit(f, PERM_CLIPBOARD), "Someone could open"));
    TEST_ASSERT(drawsText(visit(f, PERM_FILE_TRANSFER), files));
    TEST_ASSERT(drawsPart(visit(f, PERM_ALL), "Someone controlled this PC. Replace your AI key and sign out"));
    TEST_ASSERT(drawsPart(visit(f, PERM_FILE_TRANSFER), "Someone controlled this PC. Replace your AI key and sign out"));   // the graver one stays
}

void testCodeAsks() {
    for (const bool help : { false, true }) {
        AskBench s(5644, "session_view", false);
        s.ai->codeOffered = true;
        s.ai->tellCode();
        TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_menu") && drawsText(s.b.settle(), "Using Claude Code with your own account") && !s.b.has("askm_usage"));
        tourKey(s.b, VK_ESCAPE);
        std::string ops = s.tick();
        TEST_ASSERT(help ? askFromHelp(s.b, "why so?") : !s.ask("why so?"));
        TEST_ASSERT(s.ai->asked.empty() && s.b.settle().find("through your own Claude Code.") != std::string::npos);
        TEST_ASSERT(s.click("ask_ok"));
        TEST_ASSERT(s.ai->asked.size() == 1);
        // Another account than before: nothing was sent, and the question is still there to be sent again
        s.ai->say("", true, AiFail::SendAgain);
        ops = s.tick();
        TEST_ASSERT(!s.ai->busy && drawsPart(ops, "Nothing was sent yet") && drawsPart(ops, "why so?"));
        const auto colour = [](const std::string& drawn, const char* words) {   // of the drawText that has them
            const size_t at = drawn.find(words), from = drawn.rfind("drawText", at), c = drawn.find(" c", from);
            return at == std::string::npos ? std::string() : drawn.substr(c, drawn.find(" |", c) - c);
        };
        const std::string calm = colour(ops, "Nothing was sent yet");
        TEST_ASSERT(!s.b.has("ask_sign_in") && !s.b.has("ask_usage"));
        TEST_ASSERT(s.click("ask_send") && s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "why so?");
        s.ai->say("", true, AiFail::Program);
        ops = s.tick();
        TEST_ASSERT(!calm.empty() && !colour(ops, "Claude Code on this PC cannot be used").empty() && colour(ops, "Claude Code on this PC cannot be used") != calm);   // it is no error
        TEST_ASSERT(s.click("ask_settings") && s.b.app->activeTabForTest() == ActiveTab::Settings && s.ai->did.empty());   // no sign-in is started
    }
}

// All of it at once: a key, a long mail address, two addresses and credits
const char* const kCodeLongWho = "an API key that is paid for every question (ANTHROPIC_API_KEY), a.long.name.of.somebody@a-long-company-name.example.com, with another address set: "
                                 "gateway.a-long-company-name.example.com:8443, bedrock-gateway.a-long-company-name.example.com:8443, with paid credits after its limit";

// The words before the second Send, in the narrow panel: beside nothing, and all of them can be read by scrolling
void testCodeAgainFits() {
    const std::string say = cppdesk::ai::sendAgainText(kCodeLongWho);
    struct Place { UiRect words, view; };
    const auto find = [&](const std::string& ops) {
        Place p{};
        UiRect clip{};
        std::istringstream in(ops);
        for (std::string line; std::getline(in, line);) {
            if (line.starts_with("pushClip")) std::sscanf(line.c_str(), "pushClip %f %f %f %f", &clip.left, &clip.top, &clip.right, &clip.bottom);
            if (!line.ends_with("|" + say) || std::sscanf(line.c_str(), "drawText %f %f %f %f", &p.words.left, &p.words.top, &p.words.right, &p.words.bottom) != 4) continue;
            p.view = clip;
            break;
        }
        return p;
    };
    for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 1280.0f, 800.0f } }) {
        for (const bool full : { false, true }) {   // full: with a picture and an earlier answer, which leave the least room
            AskBench s(5647);
            s.ai->codeOffered = true;
            s.ai->tellCode();
            AppSettings set = s.b.id.settings();
            set.textSize = 3;
            s.b.id.updateSettings(set);
            WideCanvas wide;
            const auto draw = [&] {
                s.b.app->onTick();
                for (int f = 0; f < 90; ++f) s.b.app->render(wide, w, h, 1.0 / 60.0);
                s.b.shell.clock += 1000;   // nobody presses the next thing at once
                return find(wide.serialize());
            };
            TEST_ASSERT(s.click("sess_deskpal"));
            if (full) {
                TEST_ASSERT(s.ask("And before?"));
                s.ai->say(longText(), true);
                draw();
                TEST_ASSERT(addToAsk(s.b, "screen"));
            }
            TEST_ASSERT(s.ask("why so?"));
            s.ai->say("", true, AiFail::SendAgain);
            s.ai->updates.back().say = say;
            draw();
            Place p = draw();
            const float high = wide.measureTextBlock(say, ui::FontRole::Tooltip, p.words.width()).y;
            TEST_ASSERT(p.words.width() > 100.0f && p.words.left >= p.view.left && p.words.right <= p.view.right && p.view.left >= 0.0f && p.view.right <= w && p.words.height() >= high);
            TEST_ASSERT(p.words.top >= p.view.top - 0.5f && p.view.height() > 40.0f && p.view.bottom <= h);   // whose account it is stands where one looks
            const auto send = s.b.app->regionRect("ask_send");
            TEST_ASSERT(send && send->left >= 0.0f && send->right <= w && send->top >= p.view.bottom - 0.5f && send->bottom <= h);
            for (int i = 0; i < 40; ++i) s.b.app->onWheel(0.0f, -120.0f, (p.view.left + p.view.right) * 0.5f, (p.view.top + p.view.bottom) * 0.5f);
            p = draw();
            TEST_ASSERT(p.words.top + high <= p.view.bottom + 1.0f);
        }
    }
}

void testCodeFits() {
    WideCanvas wide;
    CodeBench t(5645);
    AppSettings set = t.b.id.settings();
    set.textSize = 3;
    t.b.id.updateSettings(set);
    for (const int state : { 0, 1, 2, 3 }) {
        if (state == 1) t.ai->checkClaudeCode();
        if (state == 2) t.ai->tellCode(AiFail::Program, "The Claude Code on this PC is not the program from Anthropic, or CppDesk cannot tell, so it was not started.");
        if (state == 3) t.ai->tellCode();
        t.ai->code.who = kCodeLongWho;
        t.ai->setups[1].saved = state == 3;
        for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 640.0f, 420.0f } }) {
            for (int f = 0; f < 90; ++f) t.b.app->render(wide, w, h, 1.0 / 60.0);
            for (const ClickRegion& c : t.b.app->regionsForTest())
                if (c.id.starts_with("sett_code_") && c.rect.right > 0.0f) TEST_ASSERT(c.rect.left > 0.0f && c.rect.right <= w - 16.0f);
        }
        t.b.w = 900.0f;
        t.b.h = 600.0f;
        TEST_ASSERT(wordsFit(t.tick()));
    }
}

} // namespace

void testAskAiClaudeCodeUi() {
    std::cout << "[ASK] Run AI assistant on this PC, in the app..." << std::endl;
    testCodeHidden();
    testCodeCheckAndOff();
    testCodeOrKey();
    testCodeVisit();
    testCodeAsks();
    testCodeFits();
    testCodeAgainFits();
}
