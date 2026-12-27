// Settings > AI helper > "Continue with ChatGPT". The service is a fake one; no browser is opened.

namespace {

using cppdesk::ai::SignIn;

struct AccountBench : AiBench {
    explicit AccountBench(uint64_t instance, bool planSaid = true) : AiBench(instance) {
        AppSettings s = b.id.settings();
        s.aiPlanSaid = planSaid;
        b.id.updateSettings(s);
        ai->offered = true;
        tick();
    }
};

void testAccountHidden() {
    AiBench t(5630);
    const std::string off = t.tick();
    TEST_ASSERT(!t.b.has("sett_gpt_start") && off.find("your ChatGPT plan") == std::string::npos && off.find("with ChatGPT") == std::string::npos);   // the plan way is not offered: not a word of it
    t.ai->setups[0].saved = true;
    t.ai->chosen.way = Way::Account;   // chosen when it was offered: the key is what is used now, and is shown as that
    t.tick();
    TEST_ASSERT(t.b.has("sett_ai_usage"));
    t.ai->setups[0].saved = false;
    t.ai->chosen.way = Way::Key;
    t.ai->offered = true;
    t.tick();
    TEST_ASSERT(t.b.has("sett_gpt_start") && t.b.has("field_ai_key"));
    TEST_ASSERT(t.b.click("sett_ai_claude"));
    t.tick();
    TEST_ASSERT(t.b.has("sett_gpt_start"));   // a plan is no matter of whose keys are looked at
}

void testAccountSignIn() {
    AccountBench t(5631);
    UiBench& b = t.b;
    std::string ops = t.tick();
    for (const char* said : { "sent to OpenAI under your ChatGPT plan", "used for training", "count against your plan", "To stop, sign out here" })
        TEST_ASSERT(ops.find(said) != std::string::npos);   // before anything is sent
    TEST_ASSERT(b.click("sett_gpt_start") && t.ai->did == std::vector<std::string>{ "start" } && b.shell.openedUrls == std::vector<std::string>{ "http://127.0.0.1:1/start/TEST" });
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Go on in your browser") && ops.find("127.0.0.1") == std::string::npos && !b.has("sett_gpt_start"));
    TEST_ASSERT(b.click("sett_gpt_cancel") && t.ai->did.back() == "cancel");
    t.tick();
    TEST_ASSERT(b.click("sett_gpt_other") && t.ai->did.back() == "start another" && b.shell.openedUrls.size() == 2);

    // Nothing is used before "Is this you?" has its answer
    t.ai->chatGpt.state = SignIn::IsThisYou;
    t.ai->chatGpt.who = "someone@example.com";
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Is this you?") && drawsText(ops, "someone@example.com") && t.ai->chosen.way == Way::Key && !b.app->aiReady());
    TEST_ASSERT(b.click("sett_gpt_no") && t.ai->did.back() == "no");
    t.tick();
    TEST_ASSERT(b.click("sett_gpt_start"));
    t.ai->chatGpt.state = SignIn::IsThisYou;
    t.ai->chatGpt.who = "me@example.com";
    t.tick();
    TEST_ASSERT(b.click("sett_gpt_yes") && t.ai->did.back() == "yes");
    ops = t.tick();
    TEST_ASSERT(drawsText(ops, "Signed in to ChatGPT") && drawsText(ops, "me@example.com") && drawsText(ops, "Using your ChatGPT plan") && b.app->aiReady());
    TEST_ASSERT(b.click("sett_gpt_usage") && b.shell.openedUrls.back() == "https://chatgpt.com/settings/usage");
    TEST_ASSERT(b.id.settings().ai.way == Way::Account && configText(b.id).find("me@example.com") == std::string::npos);

    // Signing out asks first
    b.settle();
    TEST_ASSERT(b.click("sett_gpt_out") && t.ai->did.back() == "yes");
    b.settle();
    TEST_ASSERT(b.click("sett_ask_yes") && t.ai->did.back() == "out");
    t.ai->chatGpt.say = "OpenAI did not confirm it.";
    TEST_ASSERT(drawsText(t.tick(), "OpenAI did not confirm it.") && b.has("sett_gpt_start"));
}

void testAccountOrKey() {
    AccountBench t(5632);
    UiBench& b = t.b;
    t.ai->setups[0].saved = t.ai->setups[1].saved = true;
    t.ai->chatGpt.state = SignIn::Done;
    t.ai->chatGpt.who = "me@example.com";
    t.ai->chosen.way = Way::Account;
    t.tick();
    // One list of models: the plan's
    TEST_ASSERT(b.click("sett_ai_model"));
    b.settle();
    TEST_ASSERT(b.click("sett_ai_model_model-b") && t.ai->chosen.planModel == "model-b" && t.ai->chosen.openAiModel.empty() && !b.has("sett_ai_usage"));
    b.settle();
    TEST_ASSERT(b.click("sett_gpt_key") && t.ai->chosen.way == Way::Key);
    t.tick();
    TEST_ASSERT(b.has("sett_ai_usage") && t.ai->chosen.openAiModel.empty() && b.click("sett_gpt_plan") && t.ai->chosen.way == Way::Account);
    t.tick();
    // A look at Claude and back never ends at the key that costs money
    TEST_ASSERT(b.click("sett_ai_claude") && t.ai->chosen.maker == Maker::Claude && t.ai->chosen.way == Way::Key);
    t.tick();
    TEST_ASSERT(b.click("sett_ai_openai") && t.ai->chosen.maker == Maker::OpenAI && t.ai->chosen.way == Way::Account);
}

void testAccountVisit() {
    const std::string words = "Someone controlled this PC. Sign out of ChatGPT if you do not trust them.";
    AccountBench t(5633);
    t.ai->chatGpt.state = SignIn::Done;
    t.ai->chosen.way = Way::Account;
    t.b.app->showGuestForTest("Someone");
    TEST_ASSERT(!drawsText(t.tick(), words) && !t.b.has("sett_gpt_out") && !t.b.has("sett_gpt_start") && t.ai->isBlocked);
    t.b.app->showGuestForTest("");
    TEST_ASSERT(drawsText(t.tick(), words));
    t.ai->setups[0].saved = true;
    TEST_ASSERT(drawsText(t.tick(), "Someone controlled this PC. Replace your AI key and sign out of ChatGPT if you do not trust them."));
}

// OpenAI asks for it: once, after the first sign-in
void testAccountPlanSaid() {
    const std::string title = "You're using your ChatGPT plan";
    for (const char* way : { "gpt_plan_ok", "gpt_plan_scrim", "Esc" }) {
        AccountBench t(5635, false);
        UiBench& b = t.b;
        TEST_ASSERT(!drawsText(t.tick(), title));
        t.ai->chatGpt.state = SignIn::IsThisYou;
        TEST_ASSERT(!drawsText(t.tick(), title) && b.click("sett_gpt_yes"));
        std::string ops = t.tick();
        TEST_ASSERT(drawsText(ops, title) && drawsText(ops, "What you ask Deskpal now uses your ChatGPT plan.") && b.has("gpt_plan_ok") && ops.find("ChatGPT settings") != std::string::npos && wordsFit(ops) && !b.id.settings().aiPlanSaid);
        // Not for a visitor, who cannot take it away either
        b.app->showGuestForTest("Someone");
        TEST_ASSERT(!drawsText(b.frame(), title) && !b.has("gpt_plan_ok"));
        b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
        TEST_ASSERT(!drawsText(t.tick(), title) && !b.id.settings().aiPlanSaid);
        b.app->showGuestForTest("");
        b.app->openAiSettings();
        TEST_ASSERT(drawsText(t.tick(), title));
        if (way == std::string("Esc")) b.app->onKey(KeyEvent{ VK_ESCAPE, 0x01, true, false });
        else if (way == std::string("gpt_plan_ok")) TEST_ASSERT(b.click(way));
        else {   // beside the window
            b.app->onMouseButton(MouseButtonId::Left, true, 640.0f, 780.0f);
            b.app->onMouseButton(MouseButtonId::Left, false, 640.0f, 780.0f);
        }
        TEST_ASSERT(!drawsText(t.tick(), title) && !b.has("gpt_plan_ok") && b.id.settings().aiPlanSaid && b.has("sett_gpt_out"));
        // Not again after the next sign-in, nor after a reset of the settings
        b.id.resetSettingsToDefault();
        t.ai->signOut();
        t.tick();
        t.ai->chatGpt.state = SignIn::IsThisYou;
        t.tick();
        TEST_ASSERT(b.click("sett_gpt_yes") && !drawsText(t.tick(), title) && t.ai->chosen.way == Way::Account);
    }
}

// Copy and paste is paused while the page is open. The sign-in goes through the browser and does not need the clipboard,
// also when the page is left meanwhile.
void testAccountClipboard() {
    LoginDesk d;
    AccountBench t(5637);
    UiBench& b = t.b;
    auto* const ai = d.ai.get();
    b.app->setAiService(std::move(d.ai));
    TEST_ASSERT(ClipboardManager::setClipboardUtf8("MINE"));
    t.tick();
    const auto is = [&](SignIn state) { return aiWait([&] { return ai->account().state == state && !ai->account().working; }); };
    for (const bool left : { false, true }) {
        TEST_ASSERT(ClipboardManager::syncPaused() && b.click("sett_gpt_start"));
        const std::string start = b.shell.openedUrls.back();
        t.tick();
        if (left) {
            b.app->switchTabForTest(ActiveTab::Dashboard);
            t.tick();
        }
        TEST_ASSERT(ClipboardManager::syncPaused() != left && ai->account().state == SignIn::Browser);
        TEST_ASSERT(d.back(start).starts_with("HTTP/1.1 200") && is(SignIn::IsThisYou));
        t.tick();
        TEST_ASSERT(ClipboardManager::syncPaused() != left && !b.app->aiReady());
        b.app->openAiSettings();
        TEST_ASSERT(drawsText(t.tick(), "Is this you?") && ClipboardManager::syncPaused() && ClipboardManager::getClipboardUtf8() == "MINE");
        TEST_ASSERT(b.click(left ? "sett_gpt_yes" : "sett_gpt_no") && is(left ? SignIn::Done : SignIn::None));
        t.tick();
    }
    TEST_ASSERT(b.app->aiReady());
    b.app->setAiService(nullptr);
}

#if defined(_WIN32)
// The login cannot be deleted: what the page then says to do has to work, with the page's own buttons
void testAccountCannotRemove() {
    LoginDesk d;
    AccountBench t(5636);
    UiBench& b = t.b;
    TEST_ASSERT(d.whole());
    const auto give = [&](std::unique_ptr<cppdesk::ai::AiService> service) {   // a start of CppDesk
        auto* const ai = service.get();
        b.app->setAiService(std::move(service));
        TEST_ASSERT(aiWait([&] { return !ai->account().working; }));
        t.tick();
        return ai;
    };
    const auto signOut = [&](cppdesk::ai::AiService* ai) {
        TEST_ASSERT(b.click("sett_gpt_out"));
        b.settle();
        TEST_ASSERT(b.click("sett_ask_yes") && aiWait([&] { return !ai->account().working; }));
        return t.tick();
    };
    {
        const HeldLogin held(d, FILE_SHARE_READ | FILE_SHARE_WRITE);
        const std::string ops = signOut(give(std::move(d.ai)));
        TEST_ASSERT(ops.find("Restart CppDesk and sign out again.") != std::string::npos && !b.has("sett_gpt_out") && b.id.settings().ai.chatGpt);
    }
    auto* const again = give(d.copy(b.id.settings().ai));
    TEST_ASSERT(b.has("sett_gpt_out"));
    TEST_ASSERT(signOut(again).find("Signed out.") != std::string::npos && d.saved().empty() && !b.id.settings().ai.chatGpt);
    b.app->setAiService(nullptr);
}
#endif

// Every state in the smallest windows with the largest text
void testAccountFits() {
    WideCanvas wide;
    AccountBench t(5634);
    for (const SignIn state : { SignIn::None, SignIn::Browser, SignIn::IsThisYou, SignIn::Done }) {
        t.ai->chatGpt.state = state;
        t.ai->chatGpt.who = "a.long.name.of.somebody@a-long-company-name.example.com";
        t.ai->chatGpt.say = "This is another ChatGPT account than last time, so it was not used. To change it, choose Use another account.";
        t.ai->setups[0].saved = state == SignIn::Done;
        t.ai->chosen.way = state == SignIn::Done ? Way::Account : Way::Key;
        for (const auto& [w, h] : { std::pair{ 900.0f, 600.0f }, { 640.0f, 420.0f } }) {
            for (int f = 0; f < 90; ++f) t.b.app->render(wide, w, h, 1.0 / 60.0);
            for (const ClickRegion& c : t.b.app->regionsForTest())
                if (c.id.starts_with("sett_gpt_") && c.rect.right > 0.0f) TEST_ASSERT(c.rect.left > 0.0f && c.rect.right <= w - 16.0f);
        }
        t.b.w = 900.0f;
        t.b.h = 600.0f;
        t.ai->chatGpt.who = "me@example.com";
        TEST_ASSERT(wordsFit(t.tick()));
    }
}

} // namespace

void testAskAiAccount() {
    std::cout << "[ASK] Continue with ChatGPT in Settings..." << std::endl;
    testAccountHidden();
    testAccountSignIn();
    testAccountOrKey();
    testAccountVisit();
    testAccountPlanSaid();
    testAccountClipboard();
#if defined(_WIN32)
    testAccountCannotRemove();
#endif
    testAccountFits();
}
