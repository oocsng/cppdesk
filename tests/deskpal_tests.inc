// Deskpal, the panel beside the content: its place, its buttons, and what a click or a key in it does.

// Whether every control but the panel's and the window's own ends left of the panel
bool staysBeside(const UiBench& b, float edge) {
    for (const ClickRegion& c : b.app->regionsForTest())
        if (!c.id.starts_with("deskpal_") && !c.id.starts_with("ask_") && !c.id.starts_with("field_ask_") && !c.id.starts_with("win_") && c.rect.right > edge + 0.01f) {
            std::cerr << "  " << c.id << " ends at " << c.rect.right << "\n";
            return false;
        }
    return true;
}

void testDeskpalPlace() {
    UiBench b(5801, "dashboard");
    TEST_ASSERT(!b.app->panelOpen() && b.app->contentWidth() == 1280.0f);
    b.shell.widens = true;
    b.app->togglePanel();
    TEST_ASSERT(b.app->panelOpen() && b.shell.widened == std::vector<float>{ 384.0f });
    b.settle();
    TEST_ASSERT(b.app->contentWidth() == 896.0f && staysBeside(b, 896.0f));
    TEST_ASSERT(b.openSettings());
    b.settle();
    TEST_ASSERT(staysBeside(b, 896.0f));
    b.w = 700.0f;   // never more than 48 percent
    b.settle();
    TEST_ASSERT(std::abs(b.app->contentWidth() - 364.0f) < 0.01f);
    b.w = 1280.0f;
    b.settle();

    // Closing gives the width back. Where the window cannot do it now (it was maximized), it is done when it can.
    b.shell.widens = false;
    b.app->togglePanel();
    TEST_ASSERT(!b.app->panelOpen() && b.app->contentWidth() == 1280.0f && b.shell.widened.back() == -384.0f);
    b.shell.widens = true;
    b.app->onTick();
    const size_t calls = b.shell.widened.size();
    TEST_ASSERT(b.shell.widened.back() == -384.0f);
    b.app->onTick();
    TEST_ASSERT(b.shell.widened.size() == calls);
    b.shell.widens = false;   // a window that did not get wider is not made narrower
    b.app->togglePanel();
    b.app->togglePanel();
    TEST_ASSERT(b.shell.widened.size() == calls + 1 && b.shell.widened.back() == 384.0f);

    // The window's own buttons stay in its corner, over the panel; beside them it still drags
    b.shell.ownFrame = true;
    b.app->togglePanel();
    b.settle();
    TEST_ASSERT(b.app->regionRect("win_close") && b.app->regionRect("win_close")->right == 1280.0f && staysBeside(b, 896.0f));
    TEST_ASSERT(b.app->windowAreaAt(1000.0f, 20.0f) == ui::WindowArea::Caption && b.app->windowAreaAt(1270.0f, 20.0f) == ui::WindowArea::Close);
    TEST_ASSERT(b.app->windowAreaAt(1000.0f, 60.0f) == ui::WindowArea::Client);
}

// With the panel open the picture is scaled into what is left, and a click lands where it is seen
void testDeskpalPicture() {
    UiSession s(5802);
    s.b.net->injectViewerFrameForTest(flat(640, 480, 90, 60, 30), 640, 480);
    s.b.app->onFrameReady();
    s.b.settle();
    tourKey(s.b, VK_F8);   // take control: a session with this PC starts as view only
    s.b.app->togglePanel();
    s.b.settle();
    TEST_ASSERT(staysBeside(s.b, 896.0f));
    inputAt(s.host, 300);

    auto button = [&](bool down, float x, float y) {
        s.b.moveTo(x, y);
        s.b.app->onMouseButton(MouseButtonId::Left, down, x, y);
        return s.host.waitFor(PacketType::INPUT_MOUSE_BUTTON, 3000, [&](const std::vector<uint8_t>& p) {
            float at[2]{};
            if (p.size() < 10 || (p[1] != 0) != down) return false;
            std::memcpy(at, p.data() + 2, sizeof(at));
            return !down || (std::abs(at[0] - x / 896.0f) < 0.001f && std::abs(at[1] - (y - 86.0f) / 672.0f) < 0.001f);   // 640x480, 1.4 times as large, in the middle
        });
    };
    TEST_ASSERT(button(true, 895.0f, 400.0f) && button(false, 895.0f, 400.0f));
    TEST_ASSERT(button(true, 448.0f, 100.0f));
    TEST_ASSERT(button(false, 1000.0f, 400.0f));   // let go over the panel: over there it is let go too
    inputAt(s.host, 300);

    for (float x : { 897.0f, 1000.0f, 1279.0f }) {
        s.b.shell.clock += 100;
        s.b.moveTo(x, 700.0f);
        s.b.app->onWheel(0.0f, 120.0f, x, 700.0f);
        for (MouseButtonId btn : { MouseButtonId::Left, MouseButtonId::Right, MouseButtonId::Middle }) {
            s.b.app->onMouseButton(btn, true, x, 700.0f);
            s.b.app->onMouseButton(btn, false, x, 700.0f);
        }
        s.b.settle();
    }
    TEST_ASSERT(inputAt(s.host, 300) == 0);
}

void testDeskpal() {
    testDeskpalPlace();
    testDeskpalPicture();
}
