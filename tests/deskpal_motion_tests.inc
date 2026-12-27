// Deskpal's motion: what moves, where it starts and ends, and that nothing is drawn once it is there.

int motionFrames(UiBench& b) {   // until nothing moves any more
    int n = 0;
    do b.frame(); while (b.app->wantsAnimationFrame() && ++n < 120);
    return n;
}

void testPanelSlides() {   // the window cannot grow frame by frame: the panel comes in and the content gives way
    UiBench b(5901, "dashboard");
    b.app->togglePanel();
    b.frame();
    float was = b.app->contentWidth();
    TEST_ASSERT(was > 1200.0f && was < 1280.0f);
    const auto close = b.app->regionRect("ask_close").value_or(UiRect{});
    TEST_ASSERT(std::abs(close.right - (1266.0f + was - 896.0f)) < 0.01f);   // a click lands where it is seen
    for (int i = 0; i < 16; ++i) {
        b.frame();
        TEST_ASSERT(b.app->contentWidth() <= was);   // in, never past and back
        was = b.app->contentWidth();
    }
    TEST_ASSERT(was < 901.0f);   // about 280 ms: within 5 of 384
    TEST_ASSERT(motionFrames(b) <= 8 && b.app->contentWidth() == 896.0f);
    TEST_ASSERT(!b.app->wantsAnimationFrame());

    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(b.app->contentWidth() < 1000.0f && !b.has("ask_close") && b.has("deskpal_panel"));   // still to be seen, nothing in it acts
    int n = 1;
    while (b.app->contentWidth() < 1276.0f && n < 60) b.frame(), ++n;
    TEST_ASSERT(n <= 14);   // leaving is quicker
    motionFrames(b);
    TEST_ASSERT(!b.has("deskpal_panel") && !b.app->wantsAnimationFrame());

    b.app->togglePanel();   // pressed again half way: it turns around where it is
    for (int i = 0; i < 6; ++i) b.frame();
    const float mid = b.app->contentWidth();
    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(mid > 900.0f && mid < 1200.0f && std::abs(b.app->contentWidth() - mid) < 80.0f);
    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(b.app->contentWidth() < 1200.0f);
    motionFrames(b);
    TEST_ASSERT(b.app->contentWidth() == 896.0f);
}

void testPanelMovesTheWindow() {   // the window's right edge moves with the panel
    UiBench b(5902, "dashboard");
    b.shell.stretches = true;
    b.shell.onStretch = [&](float by) { b.w += by; };
    const auto sum = [&] { float s = 0.0f; for (float by : b.shell.stretched) s += by; return s; };
    b.app->togglePanel();
    const std::string first = b.frame();
    TEST_ASSERT(sum() > 0.0f && sum() < 100.0f && b.app->contentWidth() == 1280.0f && b.shell.widened.empty());
    const size_t at = first.find("How can I help");
    TEST_ASSERT(at != std::string::npos);
    const std::string line = first.substr(first.rfind("drawText", at), first.find('\n', at) - first.rfind("drawText", at));
    for (int i = 0; i < 16; ++i) {
        b.frame();
        TEST_ASSERT(b.app->contentWidth() == 1280.0f);
    }
    motionFrames(b);
    TEST_ASSERT(sum() == 384.0f && b.w == 1664.0f);
    TEST_ASSERT(b.settle().find(line) != std::string::npos);   // laid out as it stays, from the first frame on
    TEST_ASSERT(!b.app->wantsAnimationFrame());

    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(sum() < 384.0f && b.app->contentWidth() == 1280.0f);
    b.app->onTick();   // gives nothing back a second time
    TEST_ASSERT(b.shell.widened.empty());
    motionFrames(b);
    b.app->onTick();
    TEST_ASSERT(sum() == 0.0f && b.w == 1280.0f && b.shell.widened.empty() && !b.has("deskpal_panel"));

    b.app->togglePanel();   // turned around half way, and the width comes out exactly
    for (int i = 0; i < 5; ++i) b.frame();
    b.app->togglePanel();
    for (int i = 0; i < 3; ++i) b.frame();
    TEST_ASSERT(sum() > 0.0f && sum() < 384.0f);
    b.app->togglePanel();
    motionFrames(b);
    TEST_ASSERT(sum() == 384.0f);

    b.shell.stretches = false;   // maximized meanwhile: what was added is given back the old way, later
    b.app->togglePanel();
    b.shell.maximized = true;
    motionFrames(b);
    TEST_ASSERT(!b.app->panelOpen() && b.shell.widened == std::vector<float>{ -384.0f } && b.app->contentWidth() == b.w);
    b.shell.widens = true;
    b.shell.maximized = false;
    b.app->onTick();
    TEST_ASSERT((b.shell.widened == std::vector<float>{ -384.0f, -384.0f }));
}

void testPanelReducedMotion() {
    UiBench b(5903, "dashboard");
    AppSettings s = b.id.settings();
    s.reduceMotion = 1;
    b.id.updateSettings(s);
    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(b.app->contentWidth() == 896.0f);
    b.app->togglePanel();
    b.frame();
    TEST_ASSERT(b.app->contentWidth() == 1280.0f && !b.has("deskpal_panel"));
}

// Where a text is seen: moved by the transform, faded by what is pushed. x, y: the top left of its rect
struct Drawn {
    bool found = false;
    float x = 0.0f, y = 0.0f, a = 0.0f;
    std::string text;
};

Drawn seenAt(const std::string& ops, const std::string& starts) {   // the last one drawn, as it lies on top
    Drawn out;
    float dx = 0.0f, dy = 0.0f;
    std::vector<float> fade{ 1.0f };
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        float m[6];
        if (std::sscanf(line.c_str(), "setTransform %f %f %f %f %f %f", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) == 6) dx = m[4], dy = m[5];
        else if (float o = 0.0f; std::sscanf(line.c_str(), "pushOpacity %f", &o) == 1) fade.push_back(fade.back() * o);
        else if (line == "popOpacity" && fade.size() > 1) fade.pop_back();
        else if (line.starts_with("drawText ")) {
            const size_t bar = line.find('|'), col = line.find(" c");
            if (bar == std::string::npos || line.compare(bar + 1, starts.size(), starts) != 0) continue;
            float l = 0, t = 0, r = 0, b = 0, cr = 0, cg = 0, cb = 0, ca = 0;
            std::sscanf(line.c_str(), "drawText %f %f %f %f", &l, &t, &r, &b);
            std::sscanf(line.c_str() + col, " c%f,%f,%f,%f", &cr, &cg, &cb, &ca);
            out = { true, l + dx, t + dy, ca * fade.back(), line.substr(bar + 1) };
        }
    }
    return out;
}

// A session with the panel open and the keyboard in its box
void openAsking(AskBench& s) {
    TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question"));
}

void testQuestionFloatsUp() {
    AskBench s(5911);
    openAsking(s);
    const std::string q = "Why is the printer stuck?";
    s.type(q);
    const Drawn typed = seenAt(s.b.settle(), q);
    const Drawn hello = seenAt(s.b.settle(), "How can I help");
    TEST_ASSERT(s.b.click("ask_send"));
    std::string ops = s.b.frame();
    Drawn at = seenAt(ops, q);
    TEST_ASSERT(at.found && std::abs(at.y - typed.y) < 60.0f && at.a < 0.6f);   // it starts where the words stood
    const Drawn leaving = seenAt(ops, "How can I help");
    TEST_ASSERT(leaving.found && leaving.a > 0.0f && leaving.a < 1.0f && leaving.y == hello.y);   // the greeting fades meanwhile
    for (int i = 0; i < 30; ++i) {
        const Drawn now = seenAt(s.b.frame(), q);
        TEST_ASSERT(now.found && now.y <= at.y + 0.5f && now.a >= at.a);
        at = now;
    }
    TEST_ASSERT(at.a == 1.0f && at.y < typed.y - 200.0f);
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame());   // waiting for the answer draws nothing
    TEST_ASSERT(!seenAt(s.b.frame(), "How can I help").found);

    // What is above moves up in the same motion, and does not jump
    s.answer("The print service has stopped.");
    s.b.settle();
    const std::string second = "And how do I start it again?";
    s.type(second);
    const float was = seenAt(s.b.settle(), q).y;
    TEST_ASSERT(s.b.click("ask_send"));
    ops = s.b.frame();
    TEST_ASSERT(std::abs(seenAt(ops, q).y - was) < 30.0f);
    for (int i = 0; i < 40; ++i) ops = s.b.frame();
    TEST_ASSERT(seenAt(ops, q).y < was - 40.0f);
}

void testQueueCardBecomesBubble() {
    AskBench s(5912);
    openAsking(s);
    TEST_ASSERT(s.ask("First question"));
    const std::string second = "Is it safe to restart?";
    TEST_ASSERT(s.click("field_ask_question"));
    s.type(second + "\r");
    const Drawn card = seenAt(s.b.settle(), second);
    TEST_ASSERT(card.found && s.b.has("queue_now_0"));
    s.ai->say("Done.", true);
    s.b.app->onTick();
    std::string ops = s.b.frame();
    const Drawn at = seenAt(ops, second);
    TEST_ASSERT(at.found && std::abs(at.y - card.y) < 60.0f && at.a < 1.0f && !s.b.has("queue_now_0"));
    motionFrames(s.b);
    TEST_ASSERT(seenAt(s.b.frame(), second).y < card.y - 100.0f);
}

// 60 words "w00 " ... : what of them is drawn
std::string wordsOf(int from, int to) {
    std::string out;
    for (int i = from; i < to; ++i) out += "w" + std::to_string(100 + i) + " ";
    return out;
}

void testAnswerGrows() {
    AskBench s(5913);
    openAsking(s);
    TEST_ASSERT(s.ask("Tell me much"));
    TEST_ASSERT(seenAt(s.b.settle(), "Looking at").a == 1.0f);
    const std::string all = wordsOf(0, 90);
    s.ai->say(all);
    s.b.app->onTick();
    std::string ops = s.b.frame();
    Drawn at = seenAt(ops, "w100");
    TEST_ASSERT(at.found && at.text.size() < all.size() / 2 && at.a < 1.0f);   // at an even pace, fading in
    const Drawn tag = seenAt(ops, "Looking at");
    TEST_ASSERT(tag.found && tag.a > 0.0f && tag.a < 1.0f);   // one gives way to the other
    int frames = 1;
    size_t shown = at.text.size();
    while (shown < all.size() && frames < 60) {
        at = seenAt(s.b.frame(), "w100");
        TEST_ASSERT(at.text.size() >= shown);
        shown = at.text.size();
        ++frames;
    }
    TEST_ASSERT(shown >= all.size() && frames >= 8 && frames <= 19);   // never more than 300 ms behind
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame() && !s.b.has("ask_copy_0"));
    TEST_ASSERT(!seenAt(s.b.frame(), "Looking at").found);

    s.ai->say(wordsOf(90, 130), true);
    s.b.app->onTick();
    frames = 0;
    while (seenAt(s.b.frame(), "w100").text.size() < all.size() + wordsOf(90, 130).size() && frames < 60) ++frames;
    TEST_ASSERT(frames <= 19);

    // What comes after the answer fades in and rises, one after the other, and acts only once it is seen
    Drawn copy, last;
    int i = 0;
    for (; i < 40 && !copy.found; ++i) ops = s.b.frame(), copy = seenAt(ops, "Copy");
    TEST_ASSERT(copy.found && copy.a < 0.5f && !s.b.has("ask_copy_0"));
    const float first = copy.y;
    for (i = 0; i < 40; ++i) {
        ops = s.b.frame();
        copy = seenAt(ops, "Copy");
        last = seenAt(ops, "AI answers can be wrong");
        TEST_ASSERT(last.a <= copy.a + 0.001f);
    }
    TEST_ASSERT(copy.a == 1.0f && last.a == 1.0f && copy.y < first - 3.0f && s.b.has("ask_copy_0"));
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame());
}

void testViewFollowsTheEnd() {
    AskBench s(5914);
    openAsking(s);
    TEST_ASSERT(s.ask("A long one"));
    s.ai->say(wordsOf(0, 400));
    s.b.app->onTick();
    motionFrames(s.b);
    const float top = seenAt(s.b.frame(), "A long one").y;   // the question stays at the top
    s.b.moveTo(1100.0f, 300.0f);
    s.ai->say(wordsOf(400, 500));
    s.b.app->onTick();
    motionFrames(s.b);
    TEST_ASSERT(seenAt(s.b.frame(), "A long one").y == top);

    s.b.app->onWheel(0.0f, static_cast<float>(-120 * 100), 1100.0f, 300.0f);   // to the end, by the person
    const float end = seenAt(s.b.settle(), "A long one").y;
    s.ai->say(wordsOf(500, 700));
    s.b.app->onTick();
    float was = end;
    for (int i = 0; i < 60; ++i) {
        const float now = seenAt(s.b.frame(), "A long one").y;
        TEST_ASSERT(now <= was && was - now < 60.0f);   // smoothly
        was = now;
    }
    TEST_ASSERT(was < end - 100.0f);

    s.b.app->onWheel(0.0f, static_cast<float>(120), 1100.0f, 300.0f);   // scrolled up: never moved
    const float kept = seenAt(s.b.settle(), "A long one").y;
    s.ai->say(wordsOf(700, 900), true);
    s.b.app->onTick();
    motionFrames(s.b);
    TEST_ASSERT(seenAt(s.b.frame(), "A long one").y == kept);
}

void testNamesDoNotFlash() {
    AskBench s(5915, "home_desks");
    TEST_ASSERT(s.click("side_deskpal") && s.click("field_ask_question"));
    TEST_ASSERT(s.ask("How do I get a file?"));
    bool bracket = false;
    for (const std::string& piece : { std::string("Open Files and choose [bro"), std::string("wse] there, then ") + wordsOf(0, 30) }) {
        s.ai->say(piece);
        s.b.app->onTick();
        for (int i = 0; i < 30; ++i) bracket = bracket || seenAt(s.b.frame(), "Open Files").text.find('[') != std::string::npos;
    }
    TEST_ASSERT(!bracket && seenAt(s.b.frame(), "Open Files").found);
}

void testTalkReducedMotion() {
    AskBench s(5916);
    AppSettings set = s.b.id.settings();
    set.reduceMotion = 1;
    s.b.id.updateSettings(set);
    openAsking(s);
    s.type("Short");
    TEST_ASSERT(s.b.click("ask_send"));
    s.b.frame();
    const Drawn at = seenAt(s.b.frame(), "Short");
    TEST_ASSERT(at.a == 1.0f && at.y == seenAt(s.b.settle(), "Short").y && !seenAt(s.b.frame(), "How can I help").found);
    s.ai->say(wordsOf(0, 90), true);
    s.b.app->onTick();
    s.b.frame();
    const std::string ops = s.b.frame();
    TEST_ASSERT(seenAt(ops, "w100").text.size() >= wordsOf(0, 90).size() && seenAt(ops, "Copy").a == 1.0f && s.b.has("ask_copy_0"));
}

// The top of the question's box
float boxTop(const std::string& ops) {
    float top = -1.0f;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        float l = 0, t = 0, r = 0, b = 0;
        if (line.find(" r14.00 ") != std::string::npos && std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f", &l, &t, &r, &b) == 4) top = t;
    }
    return top;
}

// The widest picture drawn inside the panel
float picWidth(const std::string& ops) {
    float wide = 0.0f;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        int id = 0;
        float l = 0, t = 0, r = 0, b = 0;
        if (std::sscanf(line.c_str(), "drawImage %d %f %f %f %f", &id, &l, &t, &r, &b) == 5 && l >= 880.0f) wide = std::max(wide, r - l);
    }
    return wide;
}

size_t opsCount(const std::string& ops, const std::string& part) {
    size_t n = 0;
    for (size_t at = ops.find(part); at != std::string::npos; at = ops.find(part, at + 1)) ++n;
    return n;
}

void testWhatStripsShowed() {
    // The panel coming in: what is in it is simply there
    AskBench a(5920);
    TEST_ASSERT(a.b.click("sess_deskpal"));
    a.b.frame();
    TEST_ASSERT(seenAt(a.b.frame(), "Office's screen").a == 1.0f);

    // "Looking at" waits for the bubble to arrive, so that they do not cross
    TEST_ASSERT(a.click("field_ask_question"));
    a.type("Why?");
    TEST_ASSERT(a.b.click("ask_send"));
    Drawn tag;
    for (int i = 0; i < 4; ++i) {
        tag = seenAt(a.b.frame(), "Looking at");
        TEST_ASSERT(!tag.found || tag.a == 0.0f);
    }
    TEST_ASSERT(seenAt(a.b.settle(), "Looking at").a == 1.0f);

    // While new words fade in, the lines before them are painted once
    a.ai->say(wordsOf(0, 90));
    a.b.app->onTick();
    bool seen = false, twice = false;
    for (int i = 0; i < 30; ++i) {
        std::istringstream in(a.b.frame());
        float clip = -1.0f;
        bool faded = false, lower = false;
        int drawn = 0;
        for (std::string line; std::getline(in, line);) {
            float l = 0, t = 0, r = 0, b = 0, o = 0;
            if (std::sscanf(line.c_str(), "pushClip %f %f %f %f", &l, &t, &r, &b) == 4) clip = t;
            else if (std::sscanf(line.c_str(), "pushOpacity %f", &o) == 1) faded = o < 1.0f;
            else if (line == "popOpacity") faded = false;
            else if (line.starts_with("drawText ") && line.find("|w100 ") != std::string::npos && std::sscanf(line.c_str(), "drawText %f %f %f %f", &l, &t, &r, &b) == 4) {
                ++drawn;
                if (drawn == 2 && faded) lower = clip > t + 1.0f, seen = true;
            }
        }
        if (drawn == 2 && seen && !lower && i > 6) twice = true;
    }
    TEST_ASSERT(seen && !twice);
}

void testAroundTheBox() {
    AskBench s(5917);
    openAsking(s);
    const float low = boxTop(s.b.settle());
    s.b.app->onText("This is a question that is long enough to need several lines in the box, so that the box grows by them, and then some more words.");
    const float first = boxTop(s.b.frame()), grown = boxTop(s.b.settle());
    TEST_ASSERT(grown < low - 8.0f && first < low && first > grown + 1.0f);   // the box grows smoothly; in the middle, both ways
    TEST_ASSERT(s.b.click("ask_send"));
    s.answer("Done.");
    const float rest = boxTop(s.b.settle());
    s.b.app->onText("And another question that is long enough to need several lines in the box, so that the box grows by them once more.");
    const float tall = boxTop(s.b.settle());
    TEST_ASSERT(tall < rest - 20.0f && s.b.click("ask_send"));
    std::string ops = s.b.frame();
    const size_t during = opsCount(ops, "drawLine ");
    TEST_ASSERT(boxTop(ops) > tall + 1.0f && boxTop(ops) < rest - 1.0f);   // and shrinks
    TEST_ASSERT(boxTop(s.b.settle()) == rest);
    TEST_ASSERT(s.b.has("ask_stop") && during >= opsCount(s.b.settle(), "drawLine ") + 3);   // Send goes as Stop comes

    // Queue cards come, go and close the gap
    TEST_ASSERT(s.click("field_ask_question"));
    s.type("Alpha queued\r");
    s.b.app->onText("Beta queued");
    s.b.shell.held.insert(VK_RETURN);
    s.b.app->onText("\r");
    s.b.shell.held.erase(VK_RETURN);
    s.b.app->onKey({ VK_RETURN, 0, false, false });
    Drawn came = seenAt(s.b.frame(), "Beta queued");
    TEST_ASSERT(came.found && came.a < 1.0f);
    const float alpha = seenAt(s.b.settle(), "Alpha queued").y;
    TEST_ASSERT(s.b.click("queue_remove_1"));
    ops = s.b.frame();
    const Drawn moving = seenAt(ops, "Alpha queued"), going = seenAt(ops, "Beta queued");
    TEST_ASSERT(std::abs(moving.y - alpha) < 30.0f && going.found && going.a < 1.0f && !s.b.has("queue_remove_1"));
    ops = s.b.settle();
    TEST_ASSERT(seenAt(ops, "Alpha queued").y > alpha + 40.0f && !seenAt(ops, "Beta queued").found);

    // A hint comes softly
    TEST_ASSERT(s.click("queue_remove_0") && s.click("field_ask_question"));
    s.b.app->onText(std::string("my key ") + kAskKey);
    s.b.shell.held.insert(VK_RETURN);
    s.b.app->onText("\r");
    s.b.shell.held.erase(VK_RETURN);
    s.b.app->onKey({ VK_RETURN, 0, false, false });
    came = seenAt(s.b.frame(), "A key was taken out");
    TEST_ASSERT(came.found && came.a < 1.0f);
    TEST_ASSERT(seenAt(s.b.settle(), "A key was taken out").a == 1.0f);
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame());
}

void testChipAndLargeView() {
    AskBench s(5918);
    openAsking(s);
    TEST_ASSERT(s.b.has("ask_open_picture") && s.b.click("ask_open_picture"));
    const float opening = picWidth(s.b.frame()), full = picWidth(s.b.settle());
    TEST_ASSERT(full > 250.0f && opening > 0.0f && opening < full - 20.0f);   // out of the small picture
    TEST_ASSERT(s.b.click("ask_pic_done"));
    const float closing = picWidth(s.b.frame());
    TEST_ASSERT(closing > 60.0f && closing < full + 1.0f && !s.b.has("ask_pic_canvas"));   // and back into it
    TEST_ASSERT(picWidth(s.b.settle()) < 60.0f);
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame());

    TEST_ASSERT(s.b.click("ask_drop_picture"));
    const std::string ops = s.b.frame();
    const Drawn gone = seenAt(ops, "Office's screen");
    TEST_ASSERT(gone.found && gone.a > 0.0f && gone.a < 1.0f && picWidth(ops) == 0.0f);   // the picture itself is gone at once
    TEST_ASSERT(!seenAt(s.b.settle(), "Office's screen").found);
}

void testNewPageFades() {
    AskBench s(5919);
    openAsking(s);
    TEST_ASSERT(s.ask("Old question"));
    s.answer("Old answer.");
    TEST_ASSERT(s.click("ask_menu") && s.b.click("askm_new"));
    std::string ops = s.b.frame();
    const Drawn fresh = seenAt(ops, "How can I help");
    TEST_ASSERT(fresh.found && fresh.a < 1.0f && !seenAt(ops, "Old question").found);   // the old one goes at once
    const Drawn there = seenAt(s.b.settle(), "How can I help");
    TEST_ASSERT(there.a == 1.0f && there.y == fresh.y);   // no movement

    s.ai->chosen.maker = cppdesk::ai::Maker::Claude;
    const Drawn other = seenAt(s.b.frame(), "How can I help");
    TEST_ASSERT(other.found && other.a < 1.0f);
    TEST_ASSERT(seenAt(s.b.settle(), "How can I help").a == 1.0f);
    motionFrames(s.b);
    TEST_ASSERT(!s.b.app->wantsAnimationFrame());
}

void testDeskpalMotion() {
    testPanelSlides();
    testPanelMovesTheWindow();
    testPanelReducedMotion();
    testQuestionFloatsUp();
    testQueueCardBecomesBubble();
    testAnswerGrows();
    testViewFollowsTheEnd();
    testNamesDoNotFlash();
    testTalkReducedMotion();
    testWhatStripsShowed();
    testAroundTheBox();
    testChipAndLargeView();
    testNewPageFades();
}
