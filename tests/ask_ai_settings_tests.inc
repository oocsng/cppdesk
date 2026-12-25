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

} // namespace

void testAskAiSettings() {
    std::cout << "[ASK] The AI helper's settings, its key box, and visitors..." << std::endl;
    testAiChoicesAreKept();
    testAiTick();
    testAiNotesSeen();
}
