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

void testDeskpalMotion() {
    testPanelSlides();
    testPanelMovesTheWindow();
    testPanelReducedMotion();
}
