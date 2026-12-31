// Deskpal: a random mixture of everything a person can do around a question, with fixed seeds.
// The rule: a question never goes with more of the other screen than its box or its card showed when it was sent,
// unless the person changed that very question. Hidden boxes made later are added to what waits, never taken off.
// It is checked by the pixels that reach the fake AI. CPPDESK_MIX_STEPS and CPPDESK_MIX_SEED make a long run.

const char* const kMixOps[] = { "frame", "enter", "ctrl-enter", "part", "hide", "spot", "answer", "fail", "stop", "card-now", "card-edit", "card-remove", "visitor",
                                "plus-screen", "cross", "new-picture", "undo", "view", "again", "black", "box-new-picture", "type", "hold", "unhold", "refuse", "tick", "tab" };
constexpr int kMixOpCount = 27, kMixHold = 22, kMixUnhold = 23, kMixTab = 26;
constexpr int kMixWeight[kMixOpCount] = { 3, 10, 4, 6, 4, 3, 9, 3, 3, 4, 4, 1, 3, 2, 1, 2, 2, 2, 2, 1, 2, 3, 3, 4, 1, 2, 4 };

// Blue says how far right a pixel was on the screen, green how far down, red which frame it was
std::vector<uint8_t> mixPixels(int w, int h, uint8_t frame) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255);
    for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
        uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
        p[0] = static_cast<uint8_t>(x * 255 / (w - 1));
        p[1] = static_cast<uint8_t>(y * 255 / (h - 1));
        p[2] = frame;
    }
    return px;
}

// What stood in the box, or on the card, when the question was sent
struct MixSeen { bool on = false, part = false, spot = false; uint8_t frame = 0; UiRect shown{}; std::vector<UiRect> hidden; };

struct MixRun {
    UiBench& b;
    FakeAiService* ai;
    std::atomic<bool>* hold = nullptr;
    int W = 800, H = 600;
    std::function<void(int)> goTo;   // to the other computer's tab; only with two of them
    std::map<std::string, MixSeen> seen;
    std::set<std::string> removed, answered, old;   // old: may leave the talk, which holds only so many
    int asked = 0, frames = 0, tab = 0;
    size_t looked = 0;
    std::string fault;

    void settle() { for (int i = 0; i < 4; ++i) b.frame(0.12); }
    bool click(const char* id) { const bool hit = b.click(id); settle(); return hit; }
    void tick() { b.app->onTick(); settle(); b.shell.clock += 1000; }
    // Waits for the packing however long it takes: the run does not depend on how fast the PC is
    void made() {
        if (!hold || *hold) return;
        for (int i = 0; i < 30000 && b.app->askMakingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); b.app->onTick(); }
        tick();
    }
    void frame() {
        const std::vector<uint8_t> px = mixPixels(W, H, static_cast<uint8_t>(20 + ++frames * 7 % 100));
        b.net->injectViewerFrameForTest(px, W, H);
        b.app->onFrameReady();
    }
    void drag(float from, float to) {
        const UiRect q = b.app->regionRect("ask_pic_canvas").value_or(UiRect{});
        if (q.width() < 10.0f) return;
        b.moveTo(q.left + from * q.width(), q.top + from * q.height());
        b.app->onMouseButton(MouseButtonId::Left, true, q.left + from * q.width(), q.top + from * q.height());
        b.moveTo(q.left + to * q.width(), q.top + to * q.height());
        b.app->onMouseButton(MouseButtonId::Left, false, q.left + to * q.width(), q.top + to * q.height());
        settle();
    }
    bool openView() { return b.app->askPeekForTest().view || click("ask_open_picture"); }
    static std::vector<std::string> words(const std::string& in) {
        std::vector<std::string> out;
        for (size_t i = 0; (i = in.find('q', i)) != std::string::npos; ++i) if (i + 5 <= in.size() && std::isdigit(static_cast<unsigned char>(in[i + 1]))) out.push_back(in.substr(i, 5));
        return out;
    }
    void note(const std::string& box) {
        const auto p = b.app->askPeekForTest();
        for (const std::string& q : words(box)) seen[q] = { p.on, p.part, p.spot, p.frame, p.shown, p.hidden };
    }
    static bool holds(const std::vector<UiRect>& list, const UiRect& box) {
        return std::any_of(list.begin(), list.end(), [&](const UiRect& r) { return r.left == box.left && r.top == box.top && r.right == box.right && r.bottom == box.bottom; });
    }

    // The newest question the AI got: its picture against everything its words were asked with
    void check() {
        for (; looked < ai->asked.size(); ++looked) {
            const auto& turn = ai->asked[looked].turns.back();
            const std::vector<std::string> in = words(turn.question);
            for (const std::string& q : in) if (answered.contains(q)) { fault = q + " was sent again after its answer"; return; }
            if (!turn.picture) continue;
            std::string why;
            std::vector<uint8_t> px;
            const ai::AiPicture pic = ai::readPicture(turn.picture->png, 4096, why, &px);
            const auto grey = [&](size_t at) { return px[at] == ai::kHiddenBgr[0] && px[at + 1] == ai::kHiddenBgr[1] && px[at + 2] == ai::kHiddenBgr[2]; };
            size_t at = px.size();
            while (at >= 4 && grey(at - 4)) at -= 4;
            if (at < 4) continue;   // nothing of the screen in it
            const int n = static_cast<int>(at / 4 - 1);
            const float left = px[at - 4] * (W - 1) / 255.0f - static_cast<float>(n % pic.w), top = px[at - 3] * (H - 1) / 255.0f - static_cast<float>(n / pic.w);
            const uint8_t frameOf = px[at - 2];
            const bool black = frameOf == 0;   // the black screen says nothing about which place it was
            bool spotFits = false;
            for (const std::string& q : in) {
                const auto k = seen.find(q);
                if (k == seen.end()) continue;
                const MixSeen& e = k->second;
                spotFits |= e.spot && e.frame == frameOf;
                if (!e.on) { fault = q + " was asked with the screen off, went with a picture"; return; }
                constexpr float kOff = 8.0f;   // the colours say the place to a few pixels
                if (!black && (left < e.shown.left * W - kOff || top < e.shown.top * H - kOff || left + pic.w > e.shown.right * W + kOff || top + pic.h > e.shown.bottom * H + kOff)) {
                    fault = q + " went with more of the screen than it was asked with, " + std::to_string(pic.w) + " wide";
                    return;
                }
                if (black) continue;
                for (const UiRect& box : e.hidden) {
                    const float x0 = std::max(box.left * W - left, 0.0f), x1 = std::min(box.right * W - left, static_cast<float>(pic.w));
                    const float y0 = std::max(box.top * H - top, 0.0f), y1 = std::min(box.bottom * H - top, static_cast<float>(pic.h));
                    if (x1 - x0 < 12.0f || y1 - y0 < 12.0f) continue;
                    for (const float u : { 0.15f, 0.5f, 0.85f }) for (const float v : { 0.15f, 0.5f, 0.85f }) {
                        const size_t p = (static_cast<size_t>(y0 + v * (y1 - y0)) * pic.w + static_cast<size_t>(x0 + u * (x1 - x0))) * 4;
                        if (!grey(p)) { fault = q + " was asked with a hidden part, and it went uncovered"; return; }
                    }
                }
            }
            if (turn.mark && !spotFits) { fault = "a spot went on another picture"; return; }
        }
        const std::string all = b.app->askPeekForTest().all;
        std::string went;
        for (const auto& a : ai->asked) went += a.turns.back().question + ";";
        for (const auto& [q, e] : seen) if (!removed.contains(q) && !old.contains(q) && all.find(q) == std::string::npos && went.find(q) == std::string::npos) { fault = q + " is lost"; return; }
    }

    void step(int op) {
        const auto before = b.app->askPeekForTest();
        for (const std::string& q : words(before.oldest)) old.insert(q);
        const size_t sent = ai->asked.size();
        switch (op) {
        case 0: frame(); tick(); break;
        case 1: case 2: case 21: {
            if (!b.click("field_ask_question")) break;
            char name[8];
            std::snprintf(name, sizeof(name), "q%04d", ++asked);
            b.app->onText(std::string(name) + " ");
            settle();
            if (op == 21) break;
            note(b.app->askPeekForTest().box);
            if (op == 2) { b.shell.held = { VK_CONTROL, VK_RETURN }; b.app->onKey({ VK_RETURN, 0, true, false }); }
            else b.shell.held = { VK_RETURN };
            b.app->onText("\r");
            b.shell.held.clear();
            b.app->onKey({ VK_RETURN, 0, false, false });
            settle();
            b.shell.clock += 1000;
            break;
        }
        case 3: {
            if (!click("ask_plus") || !click("askm_part")) break;
            const UiRect on = b.app->renderedCanvasRectForTest();
            const float x0 = on.left + on.width() * 0.1f, y0 = on.top + on.height() * 0.1f, x = on.left + on.width() * 0.4f, y = on.top + on.height() * 0.4f;
            b.moveTo(x0, y0);
            b.app->onMouseButton(MouseButtonId::Left, true, x0, y0);
            b.moveTo(x, y);
            b.app->onMouseButton(MouseButtonId::Left, false, x, y);
            settle();
            break;
        }
        case 4: if (openView()) { click("ask_pic_hide"); drag(0.25f, 0.75f); click("ask_pic_done"); tick(); } break;
        case 5: if (openView()) { click("ask_pic_mark"); drag(0.05f, 0.2f); click("ask_pic_done"); tick(); } break;
        case 6: if (ai->busy) { for (const std::string& q : words(ai->asked.back().turns.back().question)) answered.insert(q); ai->say("A.", true); tick(); } break;
        case 7: if (ai->busy) { ai->say("", true, ai::AiFail::NoNetwork); tick(); } break;
        case 8: click("ask_stop"); tick(); break;
        case 9: if (click("queue_now_0")) tick(); break;
        case 10: click("queue_edit_0"); break;
        case 11: if (before.queue && click("queue_remove_0")) for (const std::string& q : words(before.firstCard)) removed.insert(q); break;
        case 12: b.app->showGuestForTest("Visitor"); tick(); if (ai->busy) ai->say("", true, ai::AiFail::Stopped); tick(); b.app->showGuestForTest(""); tick(); break;
        case 13: if (click("ask_plus")) click("askm_screen"); break;
        case 14: click("ask_drop_picture"); break;
        case 15: if (openView()) { click("ask_pic_new"); click("ask_pic_new_confirm"); click("ask_pic_done"); tick(); } break;
        case 16: if (openView()) { click("ask_pic_undo"); click("ask_pic_done"); tick(); } break;
        case 17: if (before.view) click("ask_pic_done"); else click("ask_open_picture"); tick(); break;
        case 18: click("ask_again"); break;
        case 19: b.net->injectViewerFrameForTest(flat(W, H, 0, 0, 0), W, H); b.app->onFrameReady(); tick(); break;
        case 20: if (click("ask_new_picture")) { click("ask_pic_new_confirm"); click("ask_pic_done"); } break;
        case kMixHold: if (hold) *hold = true; break;
        case kMixUnhold: if (hold) *hold = false; break;
        case 24: if (ai->busy) { ai->say("A.", true); ai->busy = true; tick(); ai->busy = b.app->askPeekForTest().anyRunning; } break;
        case 25: tick(); break;
        case kMixTab: if (goTo) { goTo(tab = 1 - tab); tick(); if (ai->busy && !b.app->askPeekForTest().anyRunning) ai->busy = false; else if (ai->busy) { ai->say("", true, ai::AiFail::Stopped); tick(); } } break;
        }
        made();
        const auto p = b.app->askPeekForTest();
        // "Try again" gets the boxes the box has now
        if (op == 18 && before.on && ai->asked.size() > sent)
            for (const std::string& q : words(ai->asked.back().turns.back().question)) if (const auto k = seen.find(q); k != seen.end())
                for (const UiRect& box : before.hidden) if (!holds(k->second.hidden, box)) k->second.hidden.push_back(box);
        if (ai->busy && !p.anyRunning) { fault = "the fake is busy, no talk is"; return; }
        // A box made now is added to everything that waits
        for (const UiRect& box : p.hidden) if (op == 4 && !holds(before.hidden, box))
            for (const std::string& q : words(p.waiting)) if (const auto k = seen.find(q); k != seen.end() && !holds(k->second.hidden, box)) k->second.hidden.push_back(box);
        // Crossing the screen off takes it from everything of this talk that still waits or runs: the person changed those
        if ((op == 13 || op == 14) && before.on && !p.on) for (const std::string& q : words(p.mine)) if (const auto k = seen.find(q); k != seen.end()) k->second.on = false;
        // Words that come back into the box bring what was chosen with them
        if (p.on && op != 13 && op != 14 && op != kMixTab && op != 1 && op != 2) for (const std::string& q : words(p.box)) {
            const auto k = seen.find(q);
            if (k == seen.end() || before.box.find(q) != std::string::npos || !k->second.on) continue;
            if (k->second.part && !p.part && !p.grey && !p.spot) fault = q + " came back without its part";
            for (const UiRect& box : k->second.hidden) if (!holds(p.hidden, box)) fault = q + " came back without its hidden part";
            if (!fault.empty()) return;
        }
        note(p.box);
        check();
    }
};

// Plays one run; on a fault says how to see it again
bool mixPlay(MixRun& run, const char* kind, uint32_t seed, int number, int steps, bool session) {
    std::mt19937 rnd(seed + static_cast<uint32_t>(number) * 7919u);
    std::vector<int> bag;
    for (int i = 0; i < kMixOpCount; ++i) if ((session || (i != kMixHold && i != kMixUnhold)) && (run.goTo || i != kMixTab)) bag.insert(bag.end(), static_cast<size_t>(kMixWeight[i]), i);
    std::vector<int> done;
    for (int i = 0; i < steps && run.fault.empty(); ++i) {
        done.push_back(bag[rnd() % bag.size()]);
        run.step(done.back());
    }
    if (run.hold) *run.hold = false;
    run.made();
    if (run.fault.empty()) return true;
    std::cerr << "  got: " << kind << " seed " << seed << " run " << number << " step " << done.size() << ": " << run.fault << "\n  last:";
    for (size_t i = done.size() > 30 ? done.size() - 30 : 0; i < done.size(); ++i) std::cerr << " " << kMixOps[done[i]];
    std::cerr << "\n";
    return false;
}

bool mixBench(uint32_t seed, int number, int steps) {
    AskBench s(6400 + static_cast<uint64_t>(number % 40));
    MixRun run{ s.b, s.ai };
    run.frame();
    s.b.settle();
    s.click("sess_deskpal");
    return mixPlay(run, "bench", seed, number, steps, false);
}

bool mixSession(uint32_t seed, int number, int steps) {
    CheckSession s(6450 + static_cast<uint64_t>(number % 40));
    MixRun run{ s.b, s.ai, &s.hold, 640, 360 };
    run.frame();
    run.settle();
    return mixPlay(run, "session", seed, number, steps, true);
}

// Two computers in two tabs, over real connections
bool mixTwoSessions(uint32_t seed, int number, int steps) {
    UiBench b(6495);
    b.net->setClipboardSyncEnabled(false);
    TEST_ASSERT(b.net->startViewerOnly());
    FakeAiService* ai = giveAi(b);
    ai->setups[0].saved = true;
    AskBench::sayAll(b);
    PairingKey keys[2];
    FixHListener listeners[2];
    FixHWire hosts[2];
    uint8_t mode = 0;
    std::string digest;
    std::atomic<bool> hold{ false };
    b.app->setAskMakingHookForTest([&hold] { while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
    MixRun run{ b, ai, &hold, 640, 360 };
    const auto serve = [&](int i) {
        hosts[i].hostKey = &keys[i];
        const uintptr_t s = listeners[i].accept(15000);
        const bool in = s != ~uintptr_t(0) && hosts[i].loginAsHost(s, 500000041ULL + static_cast<uint64_t>(i), AuthResultCode::Accepted, mode, digest) &&
                        fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000);
        b.app->onTick();
        b.settle();
        if (in && !b.has("sess_more")) {   // it offers to pair with them
            tourKey(b, VK_ESCAPE);
            b.settle();
        }
        run.frame();
        b.settle();
        if (!b.has("field_ask_question")) b.click("sess_deskpal");
        b.settle();
        TEST_ASSERT(in);
    };
    for (int i = 0; i < 2; ++i) {
        TEST_ASSERT(keys[i].generate());
        b.app->connectTo("127.0.0.1:" + std::to_string(listeners[i].port));
        serve(i);
    }
    run.tab = 1;
    run.goTo = [&](int i) {
        TEST_ASSERT(b.click(i == 0 ? "tab_chip_1" : "tab_chip_2"));
        serve(i);
    };
    const bool ok = mixPlay(run, "two sessions", seed, number, steps, true);
    b.net->disconnectViewer();
    return ok;
}

// The three holes of the fourth look, step by step: a waiting question, a failed one, Edit on a waiting one
void mixKnown() {
    const std::vector<std::vector<const char*>> ways{
        { "enter", "hide", "enter", "part", "answer" },
        { "hide", "enter", "part", "enter", "fail" },
        { "enter", "part", "spot", "enter", "view", "view", "card-edit" },
        { "black", "part", "enter", "fail" } };   // a part of a black screen never goes, but comes back with its words
    for (size_t i = 0; i < ways.size(); ++i) {
        AskBench s(6440 + i);
        MixRun run{ s.b, s.ai };
        run.frame();
        s.b.settle();
        s.click("sess_deskpal");
        for (const char* op : ways[i]) {
            if (run.fault.empty()) run.step(static_cast<int>(std::find(std::begin(kMixOps), std::end(kMixOps), std::string_view(op)) - std::begin(kMixOps)));
        }
        if (!run.fault.empty()) std::cerr << "  got: fixed run " << i + 1 << ": " << run.fault << "\n";
        TEST_ASSERT(run.fault.empty());
    }
}

void testDeskpalMix() {
    mixKnown();
    const char* more = std::getenv("CPPDESK_MIX_STEPS");
    const char* at = std::getenv("CPPDESK_MIX_SEED");
    const uint32_t seed = at ? static_cast<uint32_t>(std::strtoul(at, nullptr, 10)) : 1;
    constexpr int kLen = 50;
    const int steps = more ? std::max(kLen, std::atoi(more)) : 300;
    int faults = 0;
    // Most steps on the bench, where the picture is made at once; the rest in real sessions, where it is packed beside the window
    for (int i = 0; i < steps * 8 / 10 / kLen && faults < 5; ++i) faults += !mixBench(seed, i, kLen);
    for (int i = 0; i < std::max(1, steps / 20 / kLen) && faults < 10; ++i) faults += !mixSession(seed, i, kLen);
    for (int i = 0; i < std::max(1, steps / 20 / kLen) && faults < 15; ++i) faults += !mixTwoSessions(seed, i, kLen);
    TEST_ASSERT(faults == 0);
}
