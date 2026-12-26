#pragma once

// An AiService that asks nobody: a test sets what it should answer and looks at what it was given.

#include "../src/ai/ai_service.hpp"

#include <utility>

struct FakeAiService : cppdesk::ai::AiService {
    using Maker = cppdesk::ai::Maker;

    cppdesk::ai::AiChoice chosen;
    cppdesk::ai::AiSetup setups[2];             // by Maker
    bool usable[2] = { true, true };            // false with saved: a key is kept, but it cannot be asked with
    std::vector<cppdesk::ai::AiModel> list{ { "model-a", "Model A" }, { "model-b", "Model B" } };
    std::vector<cppdesk::ai::AiUpdate> updates;   // what the next takeUpdates() hands out
    cppdesk::ai::AiUsage used;
    std::optional<cppdesk::ai::AiPlanUsage> plan;
    int planReads = 0;

    std::vector<cppdesk::ai::AiAsk> asked;
    std::vector<std::string> tested;            // the keys given to testKey()
    std::vector<uint64_t> stopped;
    bool busy = false;                          // a question runs; ends with say(..., done)
    bool said = false;                          // some of its answer has come
    bool refuseTest = false;                    // testKey() cannot start
    bool testedEurope = false;                  // given with the last of them
    bool testStopped[2] = {};                   // by stopTest(): what the maker says after it is not heard
    int listed = 0;                             // calls of listModels()
    uint64_t talk = 0;
    bool isBlocked = false;
    bool offered = false;                       // "Continue with ChatGPT"
    cppdesk::ai::AiAccount chatGpt;
    std::vector<std::string> did;               // of the account: "start", "start another", "cancel", "yes", "no", "out"; "check", "off"
    bool codeOffered = false;                   // "Run AI assistant on this PC"
    cppdesk::ai::AiClaudeCode code;             // its state, but on follows the choice

    // An answer arrives
    void say(std::string text, bool done = false, cppdesk::ai::AiFail fail = cppdesk::ai::AiFail::None, bool unfinished = false,
             std::optional<cppdesk::ai::AiPoint> point = std::nullopt) {
        cppdesk::ai::AiUpdate u;
        u.talk = talk;
        u.moreText = std::move(text);
        u.done = done;
        u.fail = fail;
        u.unfinished = unfinished;
        u.point = std::move(point);
        u.say = cppdesk::ai::failText(fail, chosen.maker);
        if (!u.moreText.empty()) said = true;
        if (done) busy = false;
        updates.push_back(std::move(u));
    }
    // The key test ends
    void tellTest(Maker m, cppdesk::ai::AiFail fail = cppdesk::ai::AiFail::None, cppdesk::ai::Kept kept = cppdesk::ai::Kept::Sealed) {
        if (testStopped[static_cast<int>(m)]) return;
        auto& s = setups[static_cast<int>(m)];
        s.working = false;
        s.fail = fail;
        s.say = cppdesk::ai::failText(fail, m);
        if (fail != cppdesk::ai::AiFail::None) return;
        s.saved = usable[static_cast<int>(m)] = true;
        s.kept = kept;
        s.say = "Key accepted.";   // the words of the real one
        if (kept == cppdesk::ai::Kept::UntilClose) s.say += " There is no safe place for it on this PC, so it is gone when CppDesk closes.";
        if (kept == cppdesk::ai::Kept::OldKeyLeft) s.say += " It could not be saved and is gone when CppDesk closes. An older key may still be saved on this PC and is then used again after a restart: use Remove.";
        if (m == Maker::OpenAI) chosen.europe = testedEurope;
        const std::string& key = tested.back();
        s.keyEnd = key.substr(key.size() < 4 ? 0 : key.size() - 4);
        chosen.maker = m;
    }

    bool ready() const override {
        if (way() == cppdesk::ai::Way::Account) return chosen.maker == Maker::Claude || chatGpt.state == cppdesk::ai::SignIn::Done;
        return setups[static_cast<int>(chosen.maker)].saved && usable[static_cast<int>(chosen.maker)];
    }
    cppdesk::ai::AiChoice choice() const override { return chosen; }
    void choose(const cppdesk::ai::AiChoice& c) override { chosen = c; }
    bool testKey(Maker m, cppdesk::ai::Secret key, bool europe) override {
        auto& s = setups[static_cast<int>(m)];
        if (isBlocked || s.working || refuseTest) return false;
        tested.emplace_back(key.view());
        testedEurope = europe;
        testStopped[static_cast<int>(m)] = false;
        s.working = true;
        s.fail = cppdesk::ai::AiFail::None;
        s.say.clear();
        return true;
    }
    void stopTest(Maker m) override {
        auto& s = setups[static_cast<int>(m)];
        testStopped[static_cast<int>(m)] = s.working;
        s.working = false;
    }
    bool listModels() override {
        if (isBlocked || !ready()) return false;
        ++listed;
        return true;
    }
    cppdesk::ai::AiSetup setup(Maker m) const override { return setups[static_cast<int>(m)]; }
    void removeAccount(Maker m) override { setups[static_cast<int>(m)] = {}; }
    bool connected(Maker m, cppdesk::ai::Way w) const override {
        if (w == cppdesk::ai::Way::Key) return setups[static_cast<int>(m)].saved;
        return m == Maker::Claude ? codeOffered && !chosen.claudeCode.empty() : chatGpt.state == cppdesk::ai::SignIn::Done;
    }
    void disconnect() override {
        for (auto& s : setups) s = {};
        if (connected(Maker::OpenAI, cppdesk::ai::Way::Account)) signOut();
        if (connected(Maker::Claude, cppdesk::ai::Way::Account)) claudeCodeOff();
    }
    bool signInOffered() const override { return offered; }
    std::string startSignIn(bool another) override {
        did.push_back(another ? "start another" : "start");
        if (!offered || isBlocked) return "";
        chatGpt = {};
        chatGpt.state = cppdesk::ai::SignIn::Browser;
        return "http://127.0.0.1:1/start/TEST";
    }
    void cancelSignIn() override { did.push_back("cancel"); chatGpt = {}; }
    void answerIsThisYou(bool yes) override {
        did.push_back(yes ? "yes" : "no");
        chatGpt.state = yes ? cppdesk::ai::SignIn::Done : cppdesk::ai::SignIn::None;
        if (yes) chosen.way = cppdesk::ai::Way::Account;
    }
    cppdesk::ai::AiAccount account() const override { return chatGpt; }
    void signOut() override { did.push_back("out"); chatGpt = {}; }
    bool claudeCodeOffered() const override { return codeOffered; }
    bool checkClaudeCode() override {
        did.push_back("check");
        if (!codeOffered || isBlocked || code.working) return false;
        code = {};
        code.working = true;
        return true;
    }
    void stopClaudeCodeCheck() override {
        did.push_back("stop check");
        code.working = false;
        code.who = chosen.claudeCode.empty() ? "" : "your Claude plan (pro), me@example.com";
    }
    void claudeCodeOff() override {
        did.push_back("off");
        code = {};
        chosen.claudeCode.clear();
        if (chosen.maker == Maker::Claude) chosen.way = cppdesk::ai::Way::Key;
    }
    cppdesk::ai::AiClaudeCode claudeCode() const override {
        cppdesk::ai::AiClaudeCode c = code;
        c.on = codeOffered && !chosen.claudeCode.empty();
        return c;
    }
    // The check ends
    void tellCode(cppdesk::ai::AiFail fail = cppdesk::ai::AiFail::None, std::string say = "It works. Claude Code answers your questions now.") {
        code.working = false;
        code.fail = fail;
        code.say = std::move(say);
        if (fail != cppdesk::ai::AiFail::None) return;
        code.who = "your Claude plan (pro), me@example.com";
        chosen.claudeCode = "2.1.354";
        chosen.maker = Maker::Claude;
        chosen.way = cppdesk::ai::Way::Account;
    }
    std::vector<cppdesk::ai::AiModel> models() const override { return list; }
    bool ask(cppdesk::ai::AiAsk a) override {
        if (busy || isBlocked || !ready()) return false;
        busy = true;
        said = false;
        talk = a.talk;
        asked.push_back(std::move(a));
        return true;
    }
    void stop(uint64_t t) override {
        stopped.push_back(t);
        if (busy && t == talk) say("", true, cppdesk::ai::AiFail::Stopped, said);
    }
    void stopAll() override { stop(talk); }
    std::vector<cppdesk::ai::AiUpdate> takeUpdates() override { return std::exchange(updates, {}); }
    cppdesk::ai::AiUsage usage() const override { return used; }
    std::optional<cppdesk::ai::AiPlanUsage> planUsage() const override { return plan; }
    void readPlanUsage() override { ++planReads; }
    void block(bool b) override {
        isBlocked = b;
        if (b) stopAll();
    }
    bool blocked() const override { return isBlocked; }
};
