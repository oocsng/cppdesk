// The other theme spreads as a circle from the control that was clicked.
namespace {

struct Circle { float x = 0.0f, y = 0.0f, r = 0.0f; };

std::optional<Circle> circleIn(const std::string& ops) {
    Circle c;
    const size_t at = ops.find("pushClipCircle ");
    if (at == std::string::npos || std::sscanf(ops.c_str() + at, "pushClipCircle %f %f %f", &c.x, &c.y, &c.r) != 3) return std::nullopt;
    return c;
}

size_t opCount(const std::string& ops, const std::string& op) {
    size_t n = 0;
    for (size_t at = ops.find(op); at != std::string::npos; at = ops.find(op, at + 1)) ++n;
    return n;
}

// The page colour a frame starts with
const char* const kPage[2] = { "beginFrame 1280.00 800.00 c1.00,1.00,1.00,1.00\n", "beginFrame 1280.00 800.00 c0.12,0.12,0.13,1.00\n" };
const char* const kPageInside[2] = { "\nfillRect 0.00 0.00 1280.00 800.00 c1.00,1.00,1.00,1.00\n", "\nfillRect 0.00 0.00 1280.00 800.00 c0.12,0.12,0.13,1.00\n" };

void testCircleSpreads() {
    for (const char* state : { "home_desks", "session_view" }) {
        UiBench b(5520, state);
        for (const int dark : { 1, 0 }) {   // both ways it is the new theme that grows
            const auto btn = b.app->regionRect("btn_theme");
            TEST_ASSERT(btn && b.click("btn_theme"));
            if (!btn) return;
            b.moveTo(640.0f, 4.0f);
            const float corner = std::hypot(btn->centerX(), b.h - btn->centerY());
            float last = 0.0f, lastStep = 1e9f;
            int frames = 0;
            std::string ops, before;
            for (ops = b.frame(); circleIn(ops) && frames < 60; before = ops, ops = b.frame(), ++frames) {
                const Circle c = *circleIn(ops);
                TEST_ASSERT(std::fabs(c.x - btn->centerX()) < 0.02f && std::fabs(c.y - btn->centerY()) < 0.02f);
                TEST_ASSERT(c.r > last && c.r - last <= lastStep + 0.1f);   // fast at first, then slower and slower
                lastStep = c.r - last;
                last = c.r;
                TEST_ASSERT(ops.starts_with(kPage[1 - dark]) && ops.find(kPageInside[dark], ops.find("pushClipCircle ")) != std::string::npos);
                TEST_ASSERT(opCount(ops, "beginFrame ") == 1 && opCount(ops, "endFrame\n") == 1 && b.rc.frameBalanced());
                if (frames == 7) TEST_ASSERT(c.r > corner * 0.5f && c.r < corner * 0.95f);
            }
            TEST_ASSERT(frames >= 21 && frames <= 29);   // a little under half a second
            TEST_ASSERT(last > corner * 0.98f && last <= corner + 0.1f);
            // The last step changes nothing inside: the frame after it is what the circle showed
            TEST_ASSERT(ops.starts_with(kPage[dark]));
            const size_t in = before.find(kPageInside[dark]);
            TEST_ASSERT(in != std::string::npos);
            if (in != std::string::npos) {
                const std::string shown = before.substr(in + std::strlen(kPageInside[dark]));
                TEST_ASSERT(shown == ops.substr(std::strlen(kPage[dark]), ops.size() - std::strlen(kPage[dark]) - std::strlen("endFrame\n")) + "popClip\nendFrame\n");
            }
        }
    }
}

void testCircleTurnsAround() {
    UiBench b(5520, "home_desks");
    auto spread = [&](int frames) {
        std::vector<float> r;
        for (int i = 0; i < frames; ++i) if (const auto c = circleIn(b.frame())) r.push_back(c->r);
        return r;
    };
    TEST_ASSERT(b.click("btn_theme"));
    const auto out = spread(6);
    TEST_ASSERT(out.size() == 6 && b.click("btn_theme") && !b.id.settings().darkTheme);
    const auto back = spread(60);
    TEST_ASSERT(back.size() > 5 && back.size() < 30);
    if (out.size() != 6 || back.empty()) return;
    TEST_ASSERT(std::fabs(back[0] - out[5]) <= out[5] - out[4]);   // from where it is, without a jump
    for (size_t i = 2; i < back.size(); ++i) TEST_ASSERT(back[i] < back[i - 1]);
    TEST_ASSERT(back.back() < 40.0f && b.frame().starts_with(kPage[0]));

    // Twice: it ends up dark after all
    TEST_ASSERT(b.click("btn_theme"));
    spread(5);
    TEST_ASSERT(b.click("btn_theme"));
    spread(5);
    TEST_ASSERT(b.click("btn_theme"));
    TEST_ASSERT(spread(60).size() < 40 && b.frame().starts_with(kPage[1]));
}

void testCircleFromSettings() {
    UiBench b(5520, "settings_appearance");
    TEST_ASSERT(b.click("sett_theme_light") && !circleIn(b.frame()));   // it is light already
    b.settle();
    for (const char* choice : { "sett_theme_dark", "sett_theme_light" }) {
        const auto r = b.app->regionRect(choice);
        TEST_ASSERT(r && b.click(choice));
        const auto c = circleIn(b.frame());
        TEST_ASSERT(c && r && std::fabs(c->x - r->centerX()) < 0.02f && std::fabs(c->y - r->centerY()) < 0.02f);
        TEST_ASSERT(!circleIn(b.settle()));
    }
}

void testThemeStillFades() {
    auto fades = [](UiBench& b, int to) {
        bool between = false;
        for (int i = 0; i < 60; ++i) {
            const std::string ops = b.frame();
            TEST_ASSERT(!circleIn(ops));
            between = between || (!ops.starts_with(kPage[0]) && !ops.starts_with(kPage[1]));
        }
        TEST_ASSERT(between && b.frame().starts_with(kPage[to]));
    };
    auto set = [](UiBench& b, bool dark, uint8_t motion) {
        AppSettings s = b.id.settings();
        s.darkTheme = dark;
        s.reduceMotion = motion;
        b.id.updateSettings(s);
    };
    UiBench b(5520, "home_desks");
    set(b, true, 2);   // no click behind it, as when the settings are reset
    fades(b, 1);
    set(b, true, 1);
    TEST_ASSERT(b.click("btn_theme"));
    fades(b, 0);

    // A reset while the circle spreads turns it around
    set(b, false, 2);
    TEST_ASSERT(b.click("btn_theme") && circleIn(b.frame()));
    set(b, false, 2);
    TEST_ASSERT(!circleIn(b.settle()) && b.frame().starts_with(kPage[0]));

    // A large window that the processor draws fades too
    struct SlowCanvas : ui::RecordingCanvas {
        bool circleIsSlow() const override { return true; }
    } slow;
    auto slowFrame = [&] { b.app->render(slow, b.w, b.h, 1.0 / 60.0); return slow.serialize(); };
    slowFrame();
    TEST_ASSERT(b.click("btn_theme"));
    std::string ops;
    for (int i = 0; i < 5; ++i) ops = slowFrame();
    TEST_ASSERT(!circleIn(ops) && !ops.starts_with(kPage[0]) && !ops.starts_with(kPage[1]));
    TEST_ASSERT(b.settle().starts_with(kPage[1]));
}

// What can be clicked, the tooltips and everything that moves are the same as without the circle
void testCircleChangesNothingElse() {
    for (const char* state : { "home_desks", "session_view", "settings_appearance", "drawer_file_transfer" }) {
        UiBench a(5521, state), c(5522, state);
        for (UiBench* b : { &a, &c }) if (!b->click("side_toggle")) b->click("sess_sidebar");   // the sidebar moves meanwhile
        TEST_ASSERT(a.click("btn_theme"));
        AppSettings s = c.id.settings();
        s.darkTheme = true;
        c.id.updateSettings(s);
        int circles = 0;
        for (int i = 0; i < 40; ++i) {
            if (circleIn(a.frame())) ++circles;
            c.frame();
            const auto &ra = a.app->regionsForTest(), &rc = c.app->regionsForTest();
            TEST_ASSERT(!ra.empty() && std::equal(ra.begin(), ra.end(), rc.begin(), rc.end(), [](const ClickRegion& x, const ClickRegion& y) {
                return x.id == y.id && x.isTextInput == y.isTextInput && x.rect.left == y.rect.left && x.rect.top == y.rect.top &&
                       x.rect.right == y.rect.right && x.rect.bottom == y.rect.bottom;
            }));
            TEST_ASSERT(a.app->tooltipsForTest() == c.app->tooltipsForTest());
        }
        TEST_ASSERT(circles > 15);
    }
}

// The remote picture keeps moving, and each one is taken and uploaded once
void testCirclePictureOnce() {
    UiBench b(5520, "session_view");
    b.net->injectViewerFrameForTest(std::vector<uint8_t>(64 * 64 * 4, 9), 64, 64);
    b.settle();
    TEST_ASSERT(b.click("btn_theme"));
    for (int i = 0; i < 12; ++i) {
        b.net->injectViewerFrameForTest(std::vector<uint8_t>(64 * 64 * 4, static_cast<uint8_t>(i)), 64, 64);
        const std::string ops = b.frame();
        TEST_ASSERT(circleIn(ops) && opCount(ops, "updateImage ") == 1 && opCount(ops, "drawImage ") >= 2);
    }
}

} // namespace

void testThemeCircle() {
    std::cout << "[THEME CIRCLE] The other theme spreads from the click..." << std::endl;
    testCircleSpreads();
    testCircleTurnsAround();
    testCircleFromSettings();
    testThemeStillFades();
    testCircleChangesNothingElse();
    testCirclePictureOnce();
}
