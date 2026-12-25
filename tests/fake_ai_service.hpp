#pragma once

// An AiService that asks nobody: a test sets what it should answer and looks at what it was given.

#include "../src/ai/ai_service.hpp"

#include <utility>

struct FakeAiService : cppdesk::ai::AiService {
    using Maker = cppdesk::ai::Maker;

    cppdesk::ai::AiChoice chosen;
    cppdesk::ai::AiSetup setups[2];             // by Maker
    std::vector<cppdesk::ai::AiModel> list{ { "model-a", "Model A" }, { "model-b", "Model B" } };
    std::vector<cppdesk::ai::AiUpdate> updates;   // what the next takeUpdates() hands out
    cppdesk::ai::AiUsage used;

    std::vector<cppdesk::ai::AiAsk> asked;
    std::vector<std::string> tested;            // the keys given to testKey()
    std::vector<uint64_t> stopped;
    bool busy = false;                          // a question runs; ends with say(..., done)
    bool said = false;                          // some of its answer has come
    int listed = 0;                             // calls of listModels()
    uint64_t talk = 0;
    bool isBlocked = false;

    // An answer arrives
    void say(std::string text, bool done = false, cppdesk::ai::AiFail fail = cppdesk::ai::AiFail::None, bool unfinished = false) {
        cppdesk::ai::AiUpdate u;
        u.talk = talk;
        u.moreText = std::move(text);
        u.done = done;
        u.fail = fail;
        u.unfinished = unfinished;
        u.say = cppdesk::ai::failText(fail, chosen.maker);
        if (!u.moreText.empty()) said = true;
        if (done) busy = false;
        updates.push_back(std::move(u));
    }
    // The key test ends
    void tellTest(Maker m, cppdesk::ai::AiFail fail = cppdesk::ai::AiFail::None, cppdesk::ai::Kept kept = cppdesk::ai::Kept::Sealed) {
        auto& s = setups[static_cast<int>(m)];
        s.working = false;
        s.fail = fail;
        s.say = cppdesk::ai::failText(fail, m);
        if (fail != cppdesk::ai::AiFail::None) return;
        s.saved = true;
        s.kept = kept;
        const std::string& key = tested.back();
        s.keyEnd = key.substr(key.size() < 4 ? 0 : key.size() - 4);
        chosen.maker = m;
    }

    bool ready() const override { return setups[static_cast<int>(chosen.maker)].saved; }
    cppdesk::ai::AiChoice choice() const override { return chosen; }
    void choose(const cppdesk::ai::AiChoice& c) override { chosen = c; }
    bool testKey(Maker m, cppdesk::ai::Secret key, bool europe) override {
        auto& s = setups[static_cast<int>(m)];
        if (isBlocked || s.working) return false;
        tested.emplace_back(key.view());
        if (m == Maker::OpenAI) chosen.europe = europe;
        s.working = true;
        return true;
    }
    bool listModels() override {
        if (isBlocked || !ready()) return false;
        ++listed;
        return true;
    }
    cppdesk::ai::AiSetup setup(Maker m) const override { return setups[static_cast<int>(m)]; }
    void removeAccount(Maker m) override { setups[static_cast<int>(m)] = {}; }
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
    void block(bool b) override {
        isBlocked = b;
        if (b) stopAll();
    }
    bool blocked() const override { return isBlocked; }
};
