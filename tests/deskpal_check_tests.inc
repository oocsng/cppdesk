// Deskpal, the findings of the big check (B5 ... C17): one function each.

// The first drawText of exactly these words: where it was asked to stand, and its colour
struct Said { bool found = false; UiRect r{}; float c[4]{}; };
Said saidAt(const std::string& ops, const std::string& words) {
    Said d;
    const size_t at = ops.find("|" + words + "\n");
    if (at == std::string::npos) return d;
    const size_t bol = ops.rfind('\n', at);
    const std::string line = ops.substr(bol == std::string::npos ? 0 : bol + 1, at - (bol == std::string::npos ? 0 : bol + 1));
    char font[16]{}, align[8]{};
    d.found = std::sscanf(line.c_str(), "drawText %f %f %f %f %15s %7s c%f,%f,%f,%f", &d.r.left, &d.r.top, &d.r.right, &d.r.bottom, font, align, &d.c[0], &d.c[1], &d.c[2], &d.c[3]) == 10;
    return d;
}

// What a tooltip says when the pointer rests in the middle of r
std::string tipOver(UiBench& b, const UiRect& r) {
    b.moveTo(r.centerX(), r.centerY());
    return b.settle();
}

// B5: Settings keeps the panel only where 800 are left beside it, whichever way one comes
void testCheckSettingsRoom() {
    for (int way = 0; way < 4; ++way) {
        AskBench s(5901, "home_desks");
        s.b.w = 1100.0f;   // 716 beside the panel
        if (way == 2) s.ai->setups[0].saved = s.ai->setups[1].saved = false;
        s.b.settle();
        TEST_ASSERT(s.click("side_deskpal") && s.b.app->panelOpen() && s.b.app->contentWidth() == 716.0f);
        if (way == 0) {
            s.b.app->switchTabForTest(ActiveTab::Settings);
        } else if (way == 1) {
            s.b.app->showPlace("theme");
        } else if (way == 2) {
            TEST_ASSERT(s.click("ask_connect"));
        } else {
            TEST_ASSERT(s.click("ask_menu") && s.click("askm_settings"));
        }
        s.b.settle();
        TEST_ASSERT(s.b.app->activeTabForTest() == ActiveTab::Settings && !s.b.app->panelOpen());
    }
    UiBench b(5902, "home_desks");
    b.w = 1100.0f;
    b.settle();
    TEST_ASSERT(b.openSettings());
    b.settle();
    TEST_ASSERT(b.click("side_deskpal") && b.app->panelOpen() && b.app->activeTabForTest() == ActiveTab::Dashboard);
}

// B6: no card beside the panel is wider than what is left beside it
void testCheckCardWidths() {
    for (const auto& [state, id] : { std::pair{ "modal_omnibar", "modal_omni_absorb" }, { "modal_run_task", "modal_runtask_absorb" }, { "help", "help_absorb" }, { "modal_address_book", "modal_ab_absorb" },
                                     { "", "modal_sc_absorb" } }) {
        UiBench b(5903, state);
        tourSettings(b.id, [](AppSettings& a) { a.deskpalPanelWidth = 560; });
        b.w = 900.0f;
        b.h = 600.0f;
        b.settle();
        if (!*state) {
            TEST_ASSERT(b.click("user_panel"));
            b.settle();
            TEST_ASSERT(b.click("user_shortcuts"));
        }
        b.app->togglePanel();
        const std::string ops = b.settle();
        if (std::string(state) == "modal_omnibar") {   // its titles are whole in the narrower card too
            const Said title = saidAt(ops, "Ping public DNS (8.8.8.8)");
            TEST_ASSERT(title.found && b.rc.measureTextWidth("Ping public DNS (8.8.8.8)", ui::FontRole::Body) <= title.r.width());
        }
        std::optional<UiRect> card;   // regionRect hides what lies under a shade
        for (const auto& c : b.app->regionsForTest()) if (c.id == id) card = c.rect;
        TEST_ASSERT(b.app->panelOpen() && b.app->contentWidth() == 468.0f && card);
        if (card) TEST_ASSERT(card->left >= 12.0f && card->right <= 456.0f && card->top >= 0.0f && card->bottom <= 600.0f);
        if (!*state && card) {   // the two columns do not lie on each other: each description is under its key
            for (const auto& [key, words] : { std::pair{ "Ctrl + F", "Search" }, { "Esc", "Close a menu or leave full screen" }, { "Ctrl + Alt + Del", "Task manager or lock screen" }, { "Ctrl + Shift + M", "Mute" } }) {
                const Said k = saidAt(ops, key), w = saidAt(ops, words);
                TEST_ASSERT(k.found && w.found && w.r.top >= k.r.bottom - 0.5f && w.r.left == k.r.left && w.r.right <= card->right - 12.0f && w.r.bottom <= card->bottom);
            }
        }
    }
    UiBench full(5904, "");   // where it fits, the shortcuts stay as they were
    TEST_ASSERT(full.click("user_panel"));
    full.settle();
    TEST_ASSERT(full.click("user_shortcuts"));
    const std::string ops = full.settle();
    const Said k = saidAt(ops, "Ctrl + F"), w = saidAt(ops, "Search");
    TEST_ASSERT(full.app->regionRect("modal_sc_absorb")->width() == 868.0f && k.found && w.found && w.r.top == k.r.top && w.r.left > k.r.right);
}

// B7: the drawer beside the panel is wide enough for its words, and a click lands where it is seen
void testCheckDrawerWidth() {
    UiSession s(5905);
    s.b.net->injectViewerFrameForTest(flat(640, 480, 90, 60, 30), 640, 480);
    s.b.app->onFrameReady();
    s.b.settle();
    tourKey(s.b, VK_F8);
    s.b.w = 960.0f;
    s.b.app->togglePanel();
    s.b.settle();
    TEST_ASSERT(s.b.app->contentWidth() == 576.0f && s.b.click("sess_chat"));
    s.b.settle();
    const auto scrim = s.b.app->regionRect("drawer_scrim_dismiss");
    TEST_ASSERT(scrim && scrim->right == 576.0f - 395.0f - 14.0f);
    s.b.w = 1280.0f;   // 896 beside the panel
    s.b.settle();
    const auto at = s.b.app->regionRect("drawer_scrim_dismiss");
    TEST_ASSERT(at.has_value());
    if (!at) return;
    inputAt(s.host, 300);
    s.b.moveTo(at->right + 20.0f, 400.0f);   // in the drawer: the other PC does not get it
    s.b.app->onWheel(0.0f, 120.0f, at->right + 20.0f, 400.0f);
    TEST_ASSERT(!s.host.waitFor(PacketType::INPUT_MOUSE_WHEEL, 500, [](const std::vector<uint8_t>&) { return true; }));
}

// B8, B9: a name that does not fit is left out whole, and a row that does not fit says so with three dots
void testCheckNarrowWords() {
    UiBench b(5906, "home_desks");
    tourSettings(b.id, [](AppSettings& a) { a.deskpalPanelWidth = 320; a.displayName = "Jane"; });
    TEST_ASSERT(b.click("side_deskpal"));
    std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, "How can I help?") && !drawsPart(ops, "How can I help, J"));
    TEST_ASSERT(drawsText(ops, "Let someone in while I am away") && !drawsPart(ops, "Let someone connect"));
    struct Wider : ui::RecordingCanvas {
        float measureTextWidth(std::string_view t, ui::FontRole f) override { return 1.3f * ui::RecordingCanvas::measureTextWidth(t, f); }
    } wide;
    for (int i = 0; i < 90; ++i) b.app->render(wide, b.w, b.h, 1.0 / 60.0);
    ops = wide.serialize();
    const size_t at = ops.find("|Let someone in"), end = ops.find('\n', at);
    TEST_ASSERT(at != std::string::npos);
    if (at == std::string::npos) return;
    const std::string row = ops.substr(at + 1, end - at - 1);
    const Said d = saidAt(ops, row), show = saidAt(ops, "Show me");
    TEST_ASSERT(row.ends_with("\xE2\x80\xA6") && d.found && show.found && wide.measureTextWidth(row, ui::FontRole::Body) <= d.r.width() + 0.5f);
}

// B12: the card of a waiting question keeps its words short and shows that a picture of the screen goes along
void testCheckQueueCard() {
    {   // where the long words do not fit beside the sign, the short ones stand, whole
        AskBench s(5924);
        tourSettings(s.b.id, [](AppSettings& a) { a.deskpalPanelWidth = 320; });
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("first") && s.click("field_ask_question"));
        s.type("second\r");
        s.b.settle();
        struct Wider : ui::RecordingCanvas {
            float measureTextWidth(std::string_view t, ui::FontRole f) override { return 1.3f * ui::RecordingCanvas::measureTextWidth(t, f); }
        } wide;
        for (int i = 0; i < 90; ++i) s.b.app->render(wide, s.b.w, s.b.h, 1.0 / 60.0);
        const Said rank = saidAt(wide.serialize(), "Next");
        TEST_ASSERT(rank.found && wide.measureTextWidth("Next", ui::FontRole::Small) <= rank.r.width());
    }
    for (const float factor : { 1.1f }) {   // "Next, 1 file" stands whole beside the sign: the buttons give up side room
        AskBench s(5925);
        tourSettings(s.b.id, [](AppSettings& a) { a.deskpalPanelWidth = 320; });
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("first"));
        const std::string note = (std::filesystem::temp_directory_path() / "cppdesk-queue-note.txt").string();
        std::ofstream(note) << "notes";
        s.b.app->onFilesDropped({ note }, s.b.app->contentWidth() + 40.0f, 300.0f);
        for (int i = 0; i < 100; ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); s.tick(); }
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("second\r");
        s.b.settle();
        struct Wider : ui::RecordingCanvas {
            float k = 1.0f;
            float measureTextWidth(std::string_view t, ui::FontRole f) override { return k * ui::RecordingCanvas::measureTextWidth(t, f); }
        } wide;
        wide.k = factor;
        for (int i = 0; i < 90; ++i) s.b.app->render(wide, s.b.w, s.b.h, 1.0 / 60.0);
        const Said rank = saidAt(wide.serialize(), "Next, 1 file");
        TEST_ASSERT(rank.found && wide.measureTextWidth("Next, 1 file", ui::FontRole::Small) <= rank.r.width());
    }
    const std::string fresh = "A new picture of Office's screen goes along", chosen = "The picture you chose goes along", covered = "The picture with your hidden parts goes along";
    const std::string onChip = "A new picture of this screen goes with each question";
    for (int what = 0; what < 4; ++what) {   // the plain screen, a chosen part, a hidden part, no picture
        AskBench s(5907);
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("first"));
        if (what == 1) {
            TEST_ASSERT(addToAsk(s.b, "part"));
            const UiRect stage = s.b.app->renderedCanvasRectForTest();
            s.b.app->onMouseButton(MouseButtonId::Left, true, stage.left + 40.0f, stage.top + 40.0f);
            s.b.moveTo(stage.left + 200.0f, stage.top + 160.0f);
            s.b.app->onMouseButton(MouseButtonId::Left, false, stage.left + 200.0f, stage.top + 160.0f);
            for (int i = 0; i < 100 && s.b.app->askMakingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(20)); s.tick(); }
        } else if (what == 2) {
            TEST_ASSERT(s.click("ask_open_picture"));
            const auto pic = s.b.app->regionRect("ask_pic_canvas");
            TEST_ASSERT(pic.has_value());
            if (!pic) return;
            s.b.app->onMouseButton(MouseButtonId::Left, true, pic->left + 20.0f, pic->top + 20.0f);
            s.b.moveTo(pic->left + 80.0f, pic->top + 60.0f);
            s.b.app->onMouseButton(MouseButtonId::Left, false, pic->left + 80.0f, pic->top + 60.0f);
            s.b.settle();
            TEST_ASSERT(s.click("ask_pic_done"));
        } else if (what == 3) {
            TEST_ASSERT(s.click("ask_drop_picture"));
        }
        const auto chip = s.b.app->regionRect("ask_open_picture");
        if (chip) TEST_ASSERT(drawsPart(tipOver(s.b, *chip), onChip) == (what == 0));
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("second\r");
        std::string ops = s.b.settle();
        TEST_ASSERT(s.b.has("queue_now_0") && drawsText(ops, "Next in queue"));
        const Said rank = saidAt(ops, "Next in queue");
        const auto edit = s.b.app->regionRect("queue_edit_0");
        TEST_ASSERT(rank.found && edit);
        if (!rank.found || !edit) return;
        std::string tips;
        for (float x = rank.r.left; x < edit->left; x += 6.0f) tips += tipOver(s.b, { x, rank.r.top, x, rank.r.bottom });
        TEST_ASSERT(drawsPart(tips, fresh) == (what == 0) && drawsPart(tips, chosen) == (what == 1) && drawsPart(tips, covered) == (what == 2));
    }
}

// C1: 92 percent in the dark theme is in the red that is made for words there
void testCheckPlanRed() {
    UiBench b(5908, "deskpal_plan_92_dark");
    const std::string ops = b.settle();
    const Said d = saidAt(ops, "92%");
    TEST_ASSERT(d.found && std::abs(d.c[1] - 123.0f / 255.0f) < 0.01f);
    size_t red = 0, dim = 0;   // both rings: the card's and the small one in the box
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {
        if (!line.starts_with("strokePath")) continue;
        red += line.find(" c1.00,0.48,0.45,1.00 ") != std::string::npos;
        dim += line.find(" c0.78,0.24,0.23,1.00 ") != std::string::npos;
    }
    TEST_ASSERT(red == 2 && dim == 0);
    updateActivePalette(0.0f);
}

// C2: "Hidden" can be read on the grey of a covered part. C3: red and brown words on the light greys
void testCheckContrast() {
    UiBench b(5909, "deskpal_mark_spot");
    const Said d = saidAt(b.settle(), "Hidden");
    TEST_ASSERT(d.found && contrastRatio(ui::Color{ d.c[0], d.c[1], d.c[2], 1.0f }, rgba(ai::kHiddenBgr[2], ai::kHiddenBgr[1], ai::kHiddenBgr[0])) >= 4.5);
    updateActivePalette(0.0f);   // the finding is about the light theme
    for (const ui::Color bg : { COL_SEC_BTN_BG, COL_BG_SELECTED }) TEST_ASSERT(contrastRatio(COL_DANGER_TEXT, bg) >= 4.5 && contrastRatio(COL_WARNING, bg) >= 4.5);
}

// C5: Done stands at the right edge of its row, in the accent's text colour
void testCheckDone() {
    for (const float width : { 1280.0f, 900.0f }) {
        UiBench b(5910, "deskpal_large_view");
        b.w = width;
        const std::string ops = b.settle();
        const auto done = b.app->regionRect("ask_pic_done");
        const Said d = saidAt(ops, "Done");
        TEST_ASSERT(done && done->right == width - 24.0f && d.found && std::abs(d.c[0] - COL_TEXT_ACCENT.r) < 0.01f && std::abs(d.c[1] - COL_TEXT_ACCENT.g) < 0.01f);
    }
}

// C6: a file's name stops before the cross, and the chips start where the words do. C7: a grey arrow says why
void testCheckChips() {
    UiBench b(5911, "deskpal_files");
    std::string ops = b.settle();
    const Said question = saidAt(ops, "What does the orange light on my router mean?");
    const size_t at = ops.find(".docx\n");
    TEST_ASSERT(question.found && at != std::string::npos);
    if (!question.found || at == std::string::npos) return;
    const size_t bar = ops.rfind('|', at);
    const std::string name = ops.substr(bar + 1, at + 5 - bar - 1);
    const Said file = saidAt(ops, name);
    const auto cross = b.app->regionRect("ask_drop_own_2");
    TEST_ASSERT(file.found && cross && cross->top < file.r.bottom && b.rc.measureTextWidth(name, ui::FontRole::Small) <= cross->left - 8.0f - file.r.left);
    const auto first = b.app->regionRect("ask_drop_own_0");
    TEST_ASSERT(first && first->right - 2.0f - 64.0f == question.r.left);
    const auto send = b.app->regionRect("ask_send");
    TEST_ASSERT(send && drawsPart(tipOver(b, *send), "Still reading a file"));
    AskBench s(5912);
    s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question"));
    s.type("Why?");
    const auto chip = s.b.app->regionRect("ask_open_picture");
    const Said words = saidAt(s.b.settle(), "Why?");
    TEST_ASSERT(chip && words.found && chip->left == words.r.left);
    const auto go = s.b.app->regionRect("ask_send");
    TEST_ASSERT(go && !drawsPart(tipOver(s.b, *go), "Still reading a file"));
}

// C8: in the narrowest session bar the one tab is as wide as the room, its title ends in three dots, and "+" stays beside it
void testCheckNarrowTab() {
    UiBench b(5913, "deskpal_width_560");
    b.w = 900.0f;
    b.h = 600.0f;
    const std::string ops = b.settle();
    const auto plus = b.app->regionRect("tab_plus_btn"), button = b.app->regionRect("sess_deskpal"), tab = b.app->regionRect("sess_sidebar");
    TEST_ASSERT(b.app->contentWidth() == 468.0f && plus && button && tab);
    if (!plus || !button || !tab) return;
    TEST_ASSERT(plus->right <= button->left);
    bool whole = false;
    std::istringstream in(ops);
    for (std::string line; std::getline(in, line);) {   // the tab's own fill ends before "+"
        UiRect r{};
        if (std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f r7.00", &r.left, &r.top, &r.right, &r.bottom) == 4 && r.left == tab->right + 6.0f && r.top == tab->top) whole = r.right <= plus->left;
    }
    TEST_ASSERT(whole && !drawsText(ops, "Office"));

    // At the widths in between too: the whole name or three dots, never a flat cut
    const float name = b.rc.measureTextWidth("Office", ui::FontRole::BodyBold);
    int flat = 0;
    for (float w = 900.0f; w <= 1100.0f; w += 4.0f) {
        b.w = w;
        const Said said = saidAt(b.settle(), "Office");
        if (said.found && said.r.width() < name) ++flat;
    }
    if (flat) std::cout << "  got: cut flat at " << flat << " widths" << std::endl;
    TEST_ASSERT(flat == 0);
    const size_t at = ops.find("\xE2\x80\xA6\n");
    TEST_ASSERT(at != std::string::npos && ops.rfind("|O", at) != std::string::npos);
    UiBench full(5914, "session_view");
    TEST_ASSERT(drawsText(full.settle(), "Office"));
}

// C9: what was used, in words a beginner can read, and what a token is
void testCheckTokens() {
    const std::string what = "Tokens are pieces of words. The maker counts them for the bill.";
    for (const float height : { 800.0f, 830.0f }) {   // the longer head must not push the menu over its own button
        AskBench m(5923, "deskpal_session");
        m.b.h = height;
        m.ai->used = { 12, 46000, 200 };
        m.b.settle();
        TEST_ASSERT(m.click("ask_model"));
        m.b.settle();
        std::optional<UiRect> menu, button;   // both lie under other regions
        for (const auto& c : m.b.app->regionsForTest()) {
            if (c.id == "askm_menu_absorb") menu = c.rect;
            if (c.id == "ask_model") button = c.rect;
        }
        TEST_ASSERT(menu && button && (menu->bottom <= button->top || menu->top >= button->bottom));
    }
    AskBench s(5915);
    s.ai->used = { 12, 46000, 200 };
    TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_model"));
    std::string ops = s.b.settle();
    const std::string head = "12 questions, about 46,000 tokens used since CppDesk was started";
    const Said d = saidAt(ops, head);
    TEST_ASSERT(d.found);
    if (d.found) TEST_ASSERT(drawsPart(tipOver(s.b, d.r), what));
    for (const auto& [in, out, words] : { std::tuple{ 900, 50, "950" }, { 1234, 567, "1,800" }, { 3000000, 4600, "3,005,000" } }) {
        AskBench t(5916, "home_desks");
        t.ai->used = { 1, static_cast<uint64_t>(in), static_cast<uint64_t>(out) };
        TEST_ASSERT(t.click("side_deskpal") && t.click("ask_menu") && t.click("askm_settings"));
        const std::string row = std::string("About ") + words + " tokens used since CppDesk was started";
        const Said at = saidAt(t.b.settle(), row);
        TEST_ASSERT(at.found && drawsText(t.b.settle(), "1 question"));
        if (at.found) TEST_ASSERT(drawsPart(tipOver(t.b, at.r), what));
    }
}

// C10: 34 under the buttons of "Run program", and 2 between the caret and the grey words
void testCheckSmallThings() {
    UiBench b(5917, "modal_run_task");
    std::string ops = b.settle();
    const auto card = b.app->regionRect("modal_runtask_absorb"), run = b.app->regionRect("modal_runtask_run");
    TEST_ASSERT(card && run && card->bottom - run->bottom == 34.0f);
    const auto caretRight = [](const std::string& o, float top, float bottom) {
        std::istringstream in(o);
        float right = -1.0f;
        for (std::string line; std::getline(in, line);) {
            UiRect r{};
            if (std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f r0.75", &r.left, &r.top, &r.right, &r.bottom) == 4 && r.top >= top - 2.0f && r.bottom <= bottom + 2.0f) right = r.right;
        }
        return right;
    };
    TEST_ASSERT(b.click("field_runtask_cmd"));
    ops = b.settle();
    const Said grey = saidAt(ops, "e.g. notepad.exe C:\\notes.txt");
    TEST_ASSERT(grey.found && caretRight(ops, grey.r.top, grey.r.bottom) > 0.0f && grey.r.left - caretRight(ops, grey.r.top, grey.r.bottom) >= 2.0f);
    AskBench s(5918);
    TEST_ASSERT(s.click("sess_deskpal") && s.click("field_ask_question"));
    ops = s.b.settle();
    const Said ask = saidAt(ops, "Ask anything");
    TEST_ASSERT(ask.found && caretRight(ops, ask.r.top, ask.r.top + 30.0f) > 0.0f && ask.r.left - caretRight(ops, ask.r.top, ask.r.top + 30.0f) >= 2.0f);
}

// C11: Group control keeps its title beside the panel; where it is narrow, the switch stands without its words
void testCheckGroupControl() {
    for (const float width : { 960.0f, 1066.0f }) {
        UiBench b(5919, "fleet_grid");
        b.w = width;
        b.h = 600.0f;
        b.settle();
        b.app->togglePanel();
        const std::string ops = b.settle();
        const Said title = saidAt(ops, "Group control");
        TEST_ASSERT(b.app->panelOpen() && title.found && b.rc.measureTextWidth("Group control", ui::FontRole::Heading) <= title.r.width());
        const auto toggle = b.app->regionRect("fleet_type_all");
        TEST_ASSERT(toggle && !drawsText(ops, "Type on all"));
        if (toggle && title.found) TEST_ASSERT(title.r.right <= toggle->left && drawsPart(tipOver(b, *toggle), "Type on all"));
    }
    UiBench wide(5920, "fleet_grid");
    TEST_ASSERT(drawsText(wide.settle(), "Type on all"));
}

// C12: a hidden part is covered in every size of the picture: the one that goes, the large one and the small one
void testCheckHiddenSizes() {
    struct Keeps : ui::RecordingCanvas {
        std::map<uint32_t, std::pair<std::pair<int, int>, std::vector<uint8_t>>> pictures;
        std::pair<int, int> next{};
        ui::ImageId createImage(int w, int h, bool opaque) override {
            next = { w, h };
            return ui::RecordingCanvas::createImage(w, h, opaque);
        }
        void updateImage(ui::ImageId id, const uint8_t* bgra, int pitch, ui::Rect dirty) override {
            if (pitch == next.first * 4) pictures[id.value] = { next, std::vector<uint8_t>(bgra, bgra + static_cast<size_t>(pitch) * next.second) };
            ui::RecordingCanvas::updateImage(id, bgra, pitch, dirty);
        }
    } kept;
    AskBench s(5921);
    constexpr int W = 2560, H = 1440;
    std::vector<uint8_t> frame = flat(W, H, 200, 100, 40);
    const auto draw = [&](int n) { for (int i = 0; i < n; ++i) s.b.app->render(kept, s.b.w, s.b.h, 1.0 / 60.0); };
    s.b.net->injectViewerFrameForTest(frame, W, H);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal") && s.click("ask_open_picture"));
    const auto pic = s.b.app->regionRect("ask_pic_canvas");
    TEST_ASSERT(pic.has_value());
    if (!pic) return;
    // What will be hidden is painted a colour of its own, and the picture is taken again
    const float u0 = 0.30f, v0 = 0.30f, u1 = 0.60f, v1 = 0.55f;
    for (int y = static_cast<int>(v0 * H) + 4; y < static_cast<int>(v1 * H) - 4; ++y) {
        for (int x = static_cast<int>(u0 * W) + 4; x < static_cast<int>(u1 * W) - 4; ++x) {
            uint8_t* p = &frame[(static_cast<size_t>(y) * W + x) * 4];
            p[0] = 0; p[1] = 0; p[2] = 255;
        }
    }
    s.b.net->injectViewerFrameForTest(frame, W, H);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("ask_pic_new"));
    const auto now = s.b.app->regionRect("ask_pic_canvas");
    TEST_ASSERT(now.has_value());
    if (!now) return;
    const auto at = [&](float u, float v) { return std::pair{ now->left + u * now->width(), now->top + v * now->height() }; };
    const auto [x0, y0] = at(u0, v0);
    const auto [x1, y1] = at(u1, v1);
    s.b.app->onMouseButton(MouseButtonId::Left, true, x0, y0);
    s.b.moveTo(x1, y1);
    s.b.app->onMouseButton(MouseButtonId::Left, false, x1, y1);
    draw(60);
    TEST_ASSERT(s.click("ask_pic_done"));
    draw(90);
    int sizes = 0;
    for (const auto& [id, picture] : kept.pictures) {
        const auto& [size, px] = picture;
        const auto& [w, h] = size;
        if (std::max(w, h) != 800 && std::max(w, h) != 264) continue;
        const uint8_t* mid = &px[(static_cast<size_t>(h * 0.425f) * w + static_cast<size_t>(w * 0.45f)) * 4];
        const bool hidden = mid[0] == ai::kHiddenBgr[0] && mid[1] == ai::kHiddenBgr[1] && mid[2] == ai::kHiddenBgr[2];
        if (!hidden) continue;   // the one from before the box
        bool leaks = false;
        for (size_t i = 0; i < px.size(); i += 4) leaks = leaks || (px[i + 2] > 160 && px[i] < 100);
        TEST_ASSERT(!leaks);
        sizes |= std::max(w, h) == 800 ? 1 : 2;
    }
    TEST_ASSERT(sizes == 3);
    TEST_ASSERT(s.click("field_ask_question"));
    s.type("What is this?");
    TEST_ASSERT(s.click("ask_send"));
    for (int i = 0; i < 100 && s.ai->asked.empty(); ++i) s.tick();
    TEST_ASSERT(!s.ai->asked.empty() && s.ai->asked.back().turns.back().picture);
}

// C17: while an answer is written out, the paragraphs that stand are not laid out with the growing last one
void testCheckLongAnswer() {
    struct Lines : ui::RecordingCanvas {   // as tall as its lines, as the real ones
        ui::Point measureTextBlock(std::string_view t, ui::FontRole f, float w) override {
            ui::Point all{};
            for (size_t from = 0; from <= t.size();) {
                const size_t end = std::min(t.find('\n', from), t.size());
                const ui::Point one = ui::RecordingCanvas::measureTextBlock(end == from ? std::string_view(" ") : t.substr(from, end - from), f, w);
                all = { std::max(all.x, one.x), all.y + one.y };
                from = end + 1;
            }
            return all;
        }
        std::vector<std::pair<std::string, UiRect>> chat;
        void drawText(std::string_view t, ui::Rect r, ui::FontRole f, ui::Color c, ui::HAlign h, ui::VAlign v) override {
            if (f == ui::FontRole::Chat) chat.push_back({ std::string(t), { r.left, r.top, r.right, r.bottom } });
            ui::RecordingCanvas::drawText(t, r, f, c, h, v);
        }
    } lines;
    AskBench s(5922);
    TEST_ASSERT(s.click("sess_deskpal") && s.ask("Tell me"));
    const std::string first = "Alpha one two three four five.\n\nBravo one two three four.";
    std::string whole = first + "\n\n";
    for (int i = 0; i < 60; ++i) whole += "charlie ";
    const auto run = [&](int frames) { for (int i = 0; i < frames; ++i) { s.b.app->onTick(); lines.chat.clear(); s.b.app->render(lines, s.b.w, s.b.h, 1.0 / 60.0); } };
    s.ai->say(whole, false);
    bool split = false, together = false;
    for (int i = 0; i < 200; ++i) {
        run(1);
        const UiRect* above = nullptr;
        const UiRect* below = nullptr;
        for (const auto& [t, r] : lines.chat) {
            if (t == first + "\n\n" || t == first + "\n") above = &r;
            if (t.starts_with("charlie")) below = &r;
            if (split && t.starts_with("Alpha") && t.find("charlie") != std::string::npos) together = true;   // the first step may show all at once
        }
        if (above && below) {
            split = true;
            TEST_ASSERT(std::abs(below->top - above->top - lines.measureTextBlock(first + "\n ", ui::FontRole::Chat, below->width()).y) < 0.01f);
        }
    }
    TEST_ASSERT(split && !together);
    s.ai->say("", true);
    run(200);
    bool one = false;
    for (const auto& [t, r] : lines.chat) one = one || (t.starts_with("Alpha") && t.find("charlie") != std::string::npos);
    TEST_ASSERT(one);   // when it is complete it stands as one text again
}

// A refused question keeps its words and files, also when the box holds others by then
void testCheckRefusedFiles() {
    const auto dir = std::filesystem::temp_directory_path();
    const std::string first = (dir / "cppdesk-refused-a.txt").string(), second = (dir / "cppdesk-refused-b.txt").string();
    std::ofstream(first) << "first";
    std::ofstream(second) << "second";
    for (const bool stop : { false, true }) {   // the guard refuses it; Stop takes it back
        UiSession s(5925 + stop);   // a real session: a snapshot state would wait for the packing here
        FakeAiService* ai = giveAi(s.b);
        ai->setups[0].saved = true;
        AskBench::sayAll(s.b);
        s.b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        s.b.app->onFrameReady();
        s.b.settle();
        const auto tick = [&] { s.b.app->onTick(); s.b.settle(); };
        const auto drop = [&](const std::string& path) {
            s.b.app->onFilesDropped({ path }, s.b.app->contentWidth() + 40.0f, 300.0f);
            for (int i = 0; i < 200 && s.b.app->askOwnReadingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); s.b.app->onTick(); }
            tick();
        };
        TEST_ASSERT(s.b.click("sess_deskpal"));
        s.b.settle();
        drop(first);
        std::atomic<bool> go{ false };
        s.b.app->setAskMakingHookForTest([&go] { while (!go) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
        const auto note = [&](const char* text) {   // the message from that PC
            TEST_ASSERT(s.b.click("ask_plus"));
            s.b.settle();
            TEST_ASSERT(s.b.click("askm_message"));
            s.b.settle();
            TEST_ASSERT(s.b.click("field_ask_message"));
            s.b.app->onText(text);
            TEST_ASSERT(s.b.click("field_ask_question"));
        };
        const auto enter = [&](const char* text) {
            s.b.shell.held = { VK_RETURN };
            s.b.app->onText(std::string(text) + "\r");
            s.b.shell.held.clear();
            s.b.app->onKey({ VK_RETURN, 0, false, false });
            s.b.settle();
        };
        note("old note");
        enter("Why?");
        TEST_ASSERT(s.b.app->askMakingForTest());
        drop(second);
        note("new note");
        s.b.app->onText("And how?");
        if (stop) {
            TEST_ASSERT(s.b.click("ask_stop"));
        } else {
            AppSettings st = s.b.id.settings();
            st.aiNoteSeen = false;
            s.b.id.updateSettings(st);
        }
        go = true;
        for (int i = 0; i < 300 && s.b.app->askMakingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); s.b.app->onTick(); }
        tick();
        int files = 0;
        for (const auto& c : s.b.app->regionsForTest()) files += c.id.starts_with("ask_drop_own_");
        TEST_ASSERT(ai->asked.empty() && files == 2);
        AskBench::sayAll(s.b);   // and now it goes
        TEST_ASSERT(s.b.click("field_ask_question"));
        enter("");
        for (int i = 0; i < 300 && s.b.app->askMakingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(10)); s.b.app->onTick(); }
        TEST_ASSERT(ai->asked.size() == 1);
        if (ai->asked.size() != 1) continue;
        const auto& sent = ai->asked.back().turns.back();
        TEST_ASSERT(sent.question == "Why?\nAnd how?" && sent.untrusted.find("old note\nnew note") != std::string::npos);
    }
}

// A waiting question that cannot go when its turn comes stays, or comes back into the box
void testCheckWaitingNotLost() {
    for (const int how : { 0, 1, 2 }) {   // its turn while the AI is not there; "Send now" likewise; somebody connects
        AskBench s(5932 + how, "home_desks");
        TEST_ASSERT(s.click("side_deskpal") && s.ask("first") && s.click("field_ask_question"));
        s.type("second\r");
        TEST_ASSERT(s.b.has("queue_edit_0"));
        if (how > 0) TEST_ASSERT(s.click("queue_now_0"));
        if (how == 2) s.b.app->showGuestForTest("Visitor");
        else s.ai->setups[0].saved = s.ai->setups[1].saved = false;
        s.ai->say(how == 0 ? "A." : "", true, how == 0 ? ai::AiFail::None : ai::AiFail::Stopped);
        s.tick();
        if (how == 2) s.b.app->showGuestForTest("");
        else s.ai->setups[0].saved = s.ai->setups[1].saved = true;
        std::string ops = s.tick();
        if (how == 2) {   // back in the box
            TEST_ASSERT(s.click("field_ask_question"));
            s.type("\r");
            TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "second");
        } else {
            TEST_ASSERT(s.b.has("queue_edit_0") && drawsText(ops, "second"));
        }
    }
}

// The picture sign on a waiting card is told on hover and is no Tab stop
void testCheckSignNoTabStop() {
    AskBench s(5935);
    s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal") && s.ask("first") && s.click("field_ask_question"));
    s.type("second\r");
    TEST_ASSERT(s.b.has("queue_screen_0"));
    bool sign = false, edit = false;
    for (int i = 0; i < 24; ++i) {
        s.b.app->onKey({ VK_TAB, 0, true, false });
        s.b.app->onKey({ VK_TAB, 0, false, false });
        s.b.settle();
        sign = sign || s.b.app->askFocusForTest().starts_with("queue_screen_");
        edit = edit || s.b.app->askFocusForTest() == "queue_edit_0";
    }
    TEST_ASSERT(edit && !sign);
}

// The large picture is open and a part is hidden: the waiting question waits, says what will go, and takes that
void testCheckWaitsForDone() {
    AskBench s(5928);
    s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal") && s.ask("first") && s.click("field_ask_question"));
    s.type("second\r");
    TEST_ASSERT(s.click("ask_open_picture"));
    const UiRect pic = s.b.app->regionRect("ask_pic_canvas").value_or(UiRect{});
    s.b.app->onMouseButton(MouseButtonId::Left, true, pic.left + 0.25f * pic.width(), pic.top + 0.25f * pic.height());
    s.b.moveTo(pic.left + 0.75f * pic.width(), pic.top + 0.75f * pic.height());
    s.b.app->onMouseButton(MouseButtonId::Left, false, pic.left + 0.75f * pic.width(), pic.top + 0.75f * pic.height());
    s.b.settle();
    TEST_ASSERT(s.click("ask_pic_done"));
    const std::string covered = "The picture with your hidden parts goes along";
    std::string ops = s.b.settle();
    const Said rank = saidAt(ops, "Next in queue");
    const auto edit = s.b.app->regionRect("queue_edit_0");
    TEST_ASSERT(rank.found && edit);
    if (!rank.found || !edit) return;
    std::string tips;
    for (float x = rank.r.left; x < edit->left; x += 6.0f) tips += tipOver(s.b, { x, rank.r.top, x, rank.r.bottom });
    TEST_ASSERT(drawsPart(tips, covered));
    const auto chip = s.b.app->regionRect("ask_open_picture");
    TEST_ASSERT(chip.has_value());
    if (chip) TEST_ASSERT(!drawsPart(tipOver(s.b, *chip), "A new picture of this screen"));   // the box says the same
    TEST_ASSERT(s.click("ask_open_picture"));
    s.ai->say("A.", true);
    s.tick();
    TEST_ASSERT(s.ai->asked.size() == 1);   // the answer ended under the large picture
    TEST_ASSERT(s.click("ask_pic_done"));
    s.tick();
    TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "second");
    if (s.ai->asked.size() != 2) return;
    const auto& sent = s.ai->asked.back().turns.back().picture;
    std::string why;
    std::vector<uint8_t> px;
    TEST_ASSERT(sent.has_value());
    if (!sent) return;
    const ai::AiPicture p = ai::readPicture(sent->png, 4096, why, &px);
    const size_t at = (static_cast<size_t>(p.h / 2) * p.w + p.w / 2) * 4;
    TEST_ASSERT(px.size() > at + 2 && px[at] == ai::kHiddenBgr[0] && px[at + 1] == ai::kHiddenBgr[1] && px[at + 2] == ai::kHiddenBgr[2]);
}

// Settings > Deskpal calls the choice of maker "AI"
void testCheckAiLabel() {
    UiBench b(5929, "settings_claude_code");
    const std::string ops = b.settle();
    TEST_ASSERT(drawsText(ops, "AI") && !drawsText(ops, "Maker"));
}

// A notice stands beside the open drawer, not on it: in the free middle, or above the input row where that is too narrow
void testCheckNoticeBesideDrawer() {
    AskBench s(5930);
    const auto rectOf = [&](const char* id) {   // what lies under something else too
        std::optional<UiRect> r;
        for (const auto& c : s.b.app->regionsForTest()) if (c.id == id) r = c.rect;
        return r;
    };
    const auto f8 = [&] { s.b.app->onKey({ VK_F8, 0, true, false }); s.b.app->onKey({ VK_F8, 0, false, false }); s.b.settle(); };
    f8();
    auto toast = rectOf("toast");
    TEST_ASSERT(toast && std::abs(toast->centerX() - s.b.w * 0.5f) < 1.0f && std::abs(toast->bottom - (s.b.h - 22.0f)) < 1.0f);
    TEST_ASSERT(s.click("sess_chat"));
    f8();
    toast = rectOf("toast");
    const auto drawer = rectOf("drawer_panel_bg");
    TEST_ASSERT(toast && drawer && toast->right <= drawer->left && std::abs(toast->centerX() - drawer->left * 0.5f) < 1.0f);
    s.b.w = 600.0f;
    s.b.settle();
    f8();
    toast = rectOf("toast");
    const auto input = rectOf("field_chat_input");
    TEST_ASSERT(toast && input && toast->bottom <= input->top);
}

// A tile's state that does not fit ends in three dots and is told whole on hover
void testCheckTileState() {
    struct Wider : ui::RecordingCanvas {
        float measureTextWidth(std::string_view t, ui::FontRole f) override { return 3.0f * ui::RecordingCanvas::measureTextWidth(t, f); }
    } wide;
    UiBench b(5931, "fleet_grid");
    const std::string whole = "Failed: Connection timed out";
    TEST_ASSERT(drawsText(b.settle(), whole));
    const auto draw = [&] {
        for (int i = 0; i < 90; ++i) b.app->render(wide, b.w, b.h, 1.0 / 60.0);
        return wide.serialize();
    };
    std::string ops = draw();
    const size_t at = ops.find("|Failed");
    TEST_ASSERT(at != std::string::npos);
    if (at == std::string::npos) return;
    const std::string shown = ops.substr(at + 1, ops.find('\n', at) - at - 1);
    const Said said = saidAt(ops, shown);
    TEST_ASSERT(shown.ends_with("\xE2\x80\xA6") && said.found && wide.measureTextWidth(shown, ui::FontRole::Small) <= said.r.width());
    b.moveTo(said.r.centerX(), said.r.centerY());
    TEST_ASSERT(drawsText(draw(), whole));
}

// The panel on a session with its picture, for the tests of the large view
void checkFrame(AskBench& s) {
    s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal"));
}

ui::Point checkAt(AskBench& s, float u, float v) {
    const UiRect r = s.b.app->regionRect("ask_pic_canvas").value_or(UiRect{});
    return { r.left + u * r.width(), r.top + v * r.height() };
}

void checkDrag(AskBench& s, bool release = true) {
    const ui::Point from = checkAt(s, 0.25f, 0.25f), to = checkAt(s, 0.75f, 0.75f);
    s.b.app->onMouseButton(MouseButtonId::Left, true, from.x, from.y);
    s.b.moveTo(to.x, to.y);
    if (release) s.b.app->onMouseButton(MouseButtonId::Left, false, to.x, to.y);
    s.b.settle();
}

bool checkGrey(const std::optional<ai::AiPicture>& pic) {
    if (!pic) return false;
    std::string why;
    std::vector<uint8_t> px;
    const ai::AiPicture p = ai::readPicture(pic->png, 4096, why, &px);
    const size_t at = (static_cast<size_t>(p.h / 2) * p.w + p.w / 2) * 4;
    return px.size() > at + 2 && px[at] == ai::kHiddenBgr[0] && px[at + 1] == ai::kHiddenBgr[1] && px[at + 2] == ai::kHiddenBgr[2];
}

void checkCtrlEnter(AskBench& s) {
    s.b.shell.held = { VK_CONTROL };
    s.type("\r");
    s.b.shell.held.clear();
}

// A2: what the person sends closes the large picture, and takes what it showed
void testCheckSendClosesPicture() {
    for (int kind = 0; kind < 4; ++kind) {   // nothing marked, a spot, a part, a hidden part
        for (int way = 0; way < 5; ++way) {   // Send, Enter, Ctrl+Enter; Enter and Ctrl+Enter while an answer is written
            AskBench s(6000 + kind * 5 + way);
            checkFrame(s);
            if (way >= 3) TEST_ASSERT(s.ask("first"));
            if (kind == 2) {
                TEST_ASSERT(s.click("ask_plus") && s.click("askm_part"));
                s.b.app->onMouseButton(MouseButtonId::Left, true, 200.0f, 250.0f);
                s.b.moveTo(500.0f, 450.0f);
                s.b.app->onMouseButton(MouseButtonId::Left, false, 500.0f, 450.0f);
                s.b.settle();
            }
            TEST_ASSERT(s.click("field_ask_question"));
            s.type("and this");
            TEST_ASSERT(s.click("ask_open_picture") && s.b.has("ask_pic_done"));
            if (kind == 1) TEST_ASSERT(s.click("ask_pic_mark"));
            if (kind == 1 || kind == 3) checkDrag(s);
            TEST_ASSERT(s.click("field_ask_question") && s.b.has("ask_pic_done"));
            if (way == 0) TEST_ASSERT(s.click("ask_send"));
            else if (way == 1 || way == 3) s.type("\r");
            else checkCtrlEnter(s);
            const bool closed = !s.b.has("ask_pic_done");
            if (!closed) std::cerr << "  got: still open, kind " << kind << " way " << way << "\n";
            TEST_ASSERT(closed);
            if (way == 3) s.ai->say("A.", true);
            if (way == 4) {
                TEST_ASSERT(s.ai->stopped.size() == 1);
                s.ai->say("", true, ai::AiFail::Stopped);
            }
            s.tick();
            const size_t want = way >= 3 ? 2 : 1;
            TEST_ASSERT(s.ai->asked.size() == want);
            if (s.ai->asked.size() != want) continue;
            const auto& sent = s.ai->asked.back().turns.back();
            const bool right = sent.question == "and this" && sent.picture && sent.mark.has_value() == (kind == 1) &&
                               (kind == 2) == (sent.picture->w < 700) && (kind == 3) == checkGrey(sent.picture);
            if (!right) std::cerr << "  got: kind " << kind << " way " << way << "\n";
            TEST_ASSERT(right);
        }
    }
    for (int way = 0; way < 2; ++way) {   // Enter, Ctrl+Enter with a part still being dragged: it goes when that is let go, hidden
        AskBench s(6030 + way);
        checkFrame(s);
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("and this");
        TEST_ASSERT(s.click("ask_open_picture") && s.click("field_ask_question"));
        checkDrag(s, false);
        if (way == 0) s.type("\r");
        else checkCtrlEnter(s);
        TEST_ASSERT(s.ai->asked.empty() && s.b.has("ask_pic_done"));
        const ui::Point to = checkAt(s, 0.75f, 0.75f);
        s.b.app->onMouseButton(MouseButtonId::Left, false, to.x, to.y);
        s.tick();
        TEST_ASSERT(!s.b.has("ask_pic_done") && s.ai->asked.size() == 1);
        if (s.ai->asked.size() == 1) TEST_ASSERT(checkGrey(s.ai->asked.back().turns.back().picture));
    }
    {   // it goes away as with Done: still there, on its way back, in the frame after
        AskBench s(6032);
        checkFrame(s);
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("and this");
        TEST_ASSERT(s.click("ask_open_picture") && s.click("field_ask_question"));
        const float wide = s.b.app->regionRect("ask_pic_canvas").value_or(UiRect{}).width();
        s.b.shell.held = { VK_RETURN };
        s.b.app->onText("\r");
        s.b.shell.held.clear();
        s.b.app->onKey({ VK_RETURN, 0, false, false });
        const std::string ops = s.b.frame();
        bool there = false;
        for (size_t at = ops.find("drawImage "); at != std::string::npos; at = ops.find("drawImage ", at + 1)) {
            std::istringstream line(ops.substr(at + 10, 80));
            float id = 0, l = 0, t = 0, r = 0, b = 0;
            line >> id >> l >> t >> r >> b;
            there = there || (l > 800.0f && r - l > wide * 0.5f && r - l < wide + 1.0f);
        }
        TEST_ASSERT(wide > 100.0f && there);
    }
}

// Waits until the picture of a question has been made
void checkMade(UiSession& s) {
    for (int i = 0; i < 300 && s.b.app->askMakingForTest(); ++i) { std::this_thread::sleep_for(std::chrono::milliseconds(5)); s.b.app->onTick(); }
    s.b.app->onTick();
    s.b.settle();
}

void checkEnter(UiBench& b, const std::string& text) {
    b.shell.held = { VK_RETURN };
    b.app->onText(text + "\r");
    b.shell.held.clear();
    b.app->onKey({ VK_RETURN, 0, false, false });
    b.settle();
}

void checkMessage(UiBench& b, const std::string& text) {   // the message from that PC
    TEST_ASSERT(addToAsk(b, "message") && b.click("field_ask_message"));
    b.app->onText(text);
    TEST_ASSERT(b.click("field_ask_question"));
    b.settle();
}

// A session, so that the picture is made beside the window; hold keeps it from being done
struct CheckSession : UiSession {
    FakeAiService* ai;
    std::atomic<bool> hold{ false };
    explicit CheckSession(uint64_t instance) : UiSession(instance), ai(giveAi(b)) {
        ai->setups[0].saved = true;
        AskBench::sayAll(b);
        b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        b.app->onFrameReady();
        b.settle();
        TEST_ASSERT(b.click("sess_deskpal"));
        b.settle();
        TEST_ASSERT(b.click("field_ask_question"));
        b.app->setAskMakingHookForTest([this] { while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
    }
};

// B1: Stop holds the second waiting question, also after the large picture was open
void testCheckStopHoldsAfterPicture() {
    CheckSession s(6040);
    checkEnter(s.b, "first");
    checkMade(s);
    checkEnter(s.b, "second");
    checkEnter(s.b, "third");
    TEST_ASSERT(s.ai->asked.size() == 1 && s.b.has("queue_edit_1") && s.b.click("ask_open_picture"));
    s.b.settle();
    s.ai->say("A.", true);
    s.b.app->onTick();
    s.b.settle();
    TEST_ASSERT(s.ai->asked.size() == 1 && s.b.has("ask_pic_done"));   // nothing that goes by itself closes it
    s.hold = true;
    TEST_ASSERT(s.b.click("ask_pic_done"));
    s.b.app->onTick();
    s.b.settle();
    TEST_ASSERT(s.b.app->askMakingForTest() && s.b.click("ask_stop"));
    s.hold = false;
    for (int i = 0; i < 20; ++i) { s.b.shell.clock += 1000; std::this_thread::sleep_for(std::chrono::milliseconds(5)); checkMade(s); }
    TEST_ASSERT(s.ai->asked.size() == 1 && s.b.has("queue_edit_0"));
}

// B3: a long pasted message comes back whole, after Stop and when somebody connects
void testCheckLongMessage() {
    const std::string message(10'000, 'm');
    for (const bool visitor : { false, true }) {
        CheckSession s(6041 + visitor);
        checkMessage(s.b, message);
        s.hold = true;
        checkEnter(s.b, "Why?");
        TEST_ASSERT(s.b.app->askMakingForTest());
        if (visitor) s.b.app->showGuestForTest("Visitor");
        else TEST_ASSERT(s.b.click("ask_stop"));
        s.b.app->onTick();
        s.b.settle();
        if (visitor) s.b.app->showGuestForTest("");
        s.hold = false;
        checkMade(s);
        s.b.shell.clock += 1000;
        TEST_ASSERT(s.ai->asked.empty() && s.b.click("field_ask_question"));
        checkEnter(s.b, "");
        checkMade(s);
        TEST_ASSERT(s.ai->asked.size() == 1 && s.ai->asked.back().turns.back().untrusted.find(message) != std::string::npos);
    }
    {   // Edit on a waiting one while something else is typed: its message comes along
        AskBench s(6049);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("first"));
        checkMessage(s.b, message);
        checkEnter(s.b, "second");
        s.type("typed since");
        TEST_ASSERT(s.click("queue_edit_0"));
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        TEST_ASSERT(s.click("field_ask_question"));
        checkEnter(s.b, "");
        const bool there = s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().untrusted.find(message) != std::string::npos;
        TEST_ASSERT(there);
    }
    {   // one that waits its turn
        AskBench s(6043);
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("first"));
        checkMessage(s.b, message);
        checkEnter(s.b, "second");
        TEST_ASSERT(s.b.has("queue_edit_0"));
        s.b.app->showGuestForTest("Visitor");
        s.tick();
        s.b.app->showGuestForTest("");
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        TEST_ASSERT(s.click("field_ask_question"));
        checkEnter(s.b, "");
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().untrusted.find(message) != std::string::npos);
    }
}

// C5: words joined in the box that do not fit are said so
void testCheckJoinedCut() {
    const std::string said = "The text was too long. Only its beginning is there.";
    for (const bool much : { false, true }) {
        AskBench s(6044 + much, "home_desks");
        TEST_ASSERT(s.click("side_deskpal") && s.ask("first") && s.click("field_ask_question"));
        checkEnter(s.b, std::string(much ? 3000 : 1000, 'a'));
        s.type(std::string(much ? 3000 : 1000, 'b'));
        s.b.app->showGuestForTest("Visitor");
        s.tick();
        s.b.app->showGuestForTest("");
        TEST_ASSERT(drawsPart(s.tick(), said) == much);
    }
}

// C1: "Send now" with five waiting is refused as Enter is. C2: the first line of a waiting card ends in three dots
void testCheckFullQueue() {
    AskBench s(6046, "home_desks");
    TEST_ASSERT(s.click("side_deskpal") && s.ask("first") && s.click("field_ask_question"));
    std::string words;
    for (int i = 0; i < 40; ++i) words += "and so on ";
    checkEnter(s.b, words);
    const std::string ops = s.b.settle();
    const size_t at = ops.find("|and so on and so on");
    TEST_ASSERT(at != std::string::npos);
    if (at == std::string::npos) return;
    const std::string line = ops.substr(at + 1, ops.find('\n', at) - at - 1);
    TEST_ASSERT(line.ends_with("\xE2\x80\xA6") && line.size() < 200);
    for (int i = 0; i < 4; ++i) checkEnter(s.b, "more " + std::to_string(i));
    s.type("one too many");
    checkCtrlEnter(s);
    TEST_ASSERT(s.ai->stopped.empty() && !s.b.has("queue_edit_5") && drawsText(s.b.settle(), "The queue is full.") && drawsText(s.b.settle(), "one too many"));
}

// C3: the first line of the Sync drawer wraps where the drawer is narrow
void testCheckSyncLine() {
    AskBench s(6048, "session_view");
    s.b.w = 420.0f;
    s.b.settle();
    s.b.app->applySnapshotState("drawer_sync");
    const std::string ops = s.b.settle();
    const Said line = saidAt(ops, "Keeps a folder on this desk in sync with one on the remote desk.");
    TEST_ASSERT(line.found && line.r.height() > 24.0f);
}

// ---- Deskpal 22: a chosen part or spot never turns into the whole screen by itself

void checkPick(AskBench& s, float x = 500.0f, float y = 450.0f) {   // "Choose a part of the screen"
    TEST_ASSERT(s.click("ask_plus") && s.click("askm_part"));
    s.b.app->onMouseButton(MouseButtonId::Left, true, 200.0f, 250.0f);
    s.b.moveTo(x, y);
    s.b.app->onMouseButton(MouseButtonId::Left, false, x, y);
    s.b.settle();
}

void checkSay(AskBench& s, const std::string& words) {
    TEST_ASSERT(s.click("field_ask_question"));
    checkEnter(s.b, words);
}

int checkWide(const AskBench& s) {   // of the newest question's picture; 0: none
    const auto& pic = s.ai->asked.back().turns.back().picture;
    return pic ? pic->w : 0;
}

void checkMarkSpot(AskBench& s) {
    TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_mark"));
    checkDrag(s);
}

// A1: a waiting question that goes leaves what was chosen for the next one
void testCheckWaitingLeavesChoice() {
    for (const bool spot : { false, true }) {
        for (int way = 0; way < 3; ++way) {   // by itself; "Send now"; with the large picture and Done
            AskBench s(6100 + way + spot * 3);
            checkFrame(s);
            TEST_ASSERT(s.ask("first"));
            checkSay(s, "second");
            if (spot) checkMarkSpot(s);
            else checkPick(s);
            if (way < 2 && spot) TEST_ASSERT(s.click("ask_pic_done"));
            if (way == 2 && !spot) TEST_ASSERT(s.click("ask_open_picture"));
            if (way == 1) {
                TEST_ASSERT(s.click("queue_now_0"));
                s.ai->say("", true, ai::AiFail::Stopped);
            } else {
                s.ai->say("A.", true);
            }
            s.tick();
            if (way == 2) {
                TEST_ASSERT(s.ai->asked.size() == 1 && s.click("ask_pic_done"));
                s.tick();
            }
            TEST_ASSERT(s.ai->asked.size() == 2 && checkWide(s) == 800 && !s.ai->asked.back().turns.back().mark);
            s.answer("B.");
            checkSay(s, "about this");
            const bool right = s.ai->asked.size() == 3 && (spot ? s.ai->asked.back().turns.back().mark.has_value() : checkWide(s) > 0 && checkWide(s) < 700);
            if (!right) std::cerr << "  got: spot " << spot << " way " << way << " width " << checkWide(s) << "\n";
            TEST_ASSERT(right);
            s.answer("C.");
            checkSay(s, "and now");   // the chip is back at the whole screen
            TEST_ASSERT(s.ai->asked.size() == 4 && checkWide(s) == 800 && !s.ai->asked.back().turns.back().mark);
        }
    }
}

// B1: Enter and "Send now" while the chosen part is still being packed: nothing goes, nothing is lost
void testCheckPartStillPacking() {
    for (const bool sendNow : { false, true }) {
        CheckSession s(6110 + sendNow);
        checkEnter(s.b, "first");
        checkMade(s);
        s.b.app->onText("about this");
        s.b.settle();
        s.hold = true;
        TEST_ASSERT(addToAsk(s.b, "part"));
        const UiRect on = s.b.app->renderedCanvasRectForTest();
        const float x = on.left + on.width() * 0.4f, y = on.top + on.height() * 0.4f;
        s.b.app->onMouseButton(MouseButtonId::Left, true, on.left + on.width() * 0.1f, on.top + on.height() * 0.1f);
        s.b.moveTo(x, y);
        s.b.app->onMouseButton(MouseButtonId::Left, false, x, y);
        s.b.settle();
        TEST_ASSERT(s.b.click("field_ask_question"));
        const auto go = [&] {
            if (!sendNow) return checkEnter(s.b, "");
            s.b.shell.held = { VK_CONTROL, VK_RETURN };
            s.b.app->onText("\r");
            s.b.shell.held.clear();
            s.b.app->onKey({ VK_RETURN, 0, false, false });
            s.b.settle();
        };
        go();
        TEST_ASSERT(s.ai->asked.size() == 1 && s.ai->stopped.empty() && !s.b.has("queue_edit_0") && drawsText(s.b.settle(), "about this"));
        s.hold = false;
        checkMade(s);
        go();
        s.ai->say(sendNow ? "" : "A.", true, sendNow ? ai::AiFail::Stopped : ai::AiFail::None);
        checkMade(s);
        TEST_ASSERT(s.ai->asked.size() == 2);
        if (s.ai->asked.size() != 2) continue;
        const auto& sent = s.ai->asked.back().turns.back();
        TEST_ASSERT(sent.question == "about this" && sent.picture && sent.picture->w < 400);
    }
}

// B2: the part of a waiting question comes back into the box with its words
void testCheckPartComesBack() {
    for (int how = 0; how < 6; ++how) {   // one waiting; two; "Send now"; a part in the box already; screen off; a looked-at picture in the box
        AskBench s(6120 + how);
        checkFrame(s);
        TEST_ASSERT(s.ask("first"));
        checkPick(s, 350.0f, 350.0f);
        checkSay(s, "about this");
        int want = 0;
        if (how == 1) {
            checkPick(s, 500.0f, 450.0f);
            checkSay(s, "and this");
        }
        if (how == 2) TEST_ASSERT(s.click("queue_now_0"));
        if (how == 3) checkPick(s, 500.0f, 450.0f);
        if (how == 4) TEST_ASSERT(s.click("ask_drop_picture"));
        if (how == 5) TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_done"));
        s.b.app->showGuestForTest("Visitor");
        s.tick();
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        s.b.app->showGuestForTest("");
        s.tick();
        checkSay(s, "");
        TEST_ASSERT(s.ai->asked.size() == 2);
        if (s.ai->asked.size() != 2) continue;
        want = checkWide(s);
        const bool right = how == 4 ? want == 0 : how == 3 ? want > 250 && want < 700 : want > 0 && want < 250;
        if (!right) std::cerr << "  got: how " << how << " width " << want << "\n";
        TEST_ASSERT(right && s.ai->asked.back().turns.back().question.find("about this") != std::string::npos);
    }
    {   // Edit on it while something else is written in the box
        AskBench s(6126);
        checkFrame(s);
        TEST_ASSERT(s.ask("first"));
        checkPick(s);
        checkSay(s, "about this");
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("typed since");
        TEST_ASSERT(s.click("queue_edit_0"));
        s.ai->say("A.", true);
        s.tick();
        checkSay(s, "");
        TEST_ASSERT(s.ai->asked.size() == 2 && checkWide(s) > 0 && checkWide(s) < 700);
    }
    {   // its turn comes and nothing may be handed to the AI
        AskBench s(6127);
        checkFrame(s);
        TEST_ASSERT(s.ask("first"));
        checkPick(s);
        checkSay(s, "about this");
        AppSettings st = s.b.id.settings();
        st.aiNoteSeen = false;
        s.b.id.updateSettings(st);
        s.ai->say("A.", true);
        s.tick();
        AskBench::sayAll(s.b);
        TEST_ASSERT(s.ai->asked.size() == 1);
        checkSay(s, "");
        TEST_ASSERT(s.ai->asked.size() == 2 && checkWide(s) > 0 && checkWide(s) < 700);
    }
}

// C1: black screen: the chip shows the sign, not the picture of before
void testCheckBlackChip() {
    AskBench s(6130);
    checkFrame(s);
    TEST_ASSERT(s.ask("first"));
    s.ai->say("A.", true);
    s.tick();
    TEST_ASSERT(s.b.app->askChipPixelForTest() != 0);
    s.b.net->injectViewerFrameForTest(flat(800, 600, 0, 0, 0), 800, 600);
    s.b.app->onFrameReady();
    s.tick();
    s.tick();
    TEST_ASSERT(s.b.app->askChipPixelForTest() == 0);
}

// C2: the screen switched off while a question is being packed
void testCheckScreenOffWhilePacking() {
    CheckSession s(6131);
    s.hold = true;
    checkEnter(s.b, "first");
    TEST_ASSERT(s.b.app->askMakingForTest() && addToAsk(s.b, "screen"));
    s.hold = false;
    checkMade(s);
    TEST_ASSERT(s.ai->asked.size() == 1 && !s.ai->asked.back().turns.back().picture);
    s.ai->say("A.", true);
    checkMade(s);
    s.b.shell.clock += 1000;
    TEST_ASSERT(s.b.click("field_ask_question"));
    checkEnter(s.b, "second");
    checkMade(s);
    TEST_ASSERT(s.ai->asked.size() == 2);
    for (const auto& turn : s.ai->asked.back().turns) TEST_ASSERT(!turn.picture);
}

// C3: a waiting question keeps the picture its spot was marked on, with what was hidden since: the spot never lies on another one
void testCheckSpotOtherPicture() {
    for (int how = 0; how < 3; ++how) {   // hidden since; a new picture and hidden again; hidden then, not any more
        AskBench s(6132 + how);
        checkFrame(s);
        TEST_ASSERT(s.ask("first"));
        if (how > 0) {
            TEST_ASSERT(s.click("ask_open_picture"));
            checkDrag(s);
            TEST_ASSERT(s.click("ask_pic_done"));
        }
        TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_mark"));   // beside the hidden box, or it would win
        const ui::Point from = checkAt(s, 0.05f, 0.05f), to = checkAt(s, 0.2f, 0.2f);
        s.b.app->onMouseButton(MouseButtonId::Left, true, from.x, from.y);
        s.b.moveTo(to.x, to.y);
        s.b.app->onMouseButton(MouseButtonId::Left, false, to.x, to.y);
        s.b.settle();
        TEST_ASSERT(s.click("ask_pic_done"));
        checkSay(s, "look there");
        TEST_ASSERT(s.click("ask_open_picture"));
        if (how == 1) TEST_ASSERT(s.click("ask_pic_new") && s.click("ask_pic_new_confirm"));
        TEST_ASSERT(s.click("ask_pic_hide"));
        if (how == 2) TEST_ASSERT(s.click("ask_pic_undo"));
        else checkDrag(s);
        TEST_ASSERT(s.click("ask_pic_done"));
        const UiRect sign = s.b.app->regionRect("queue_screen_0").value_or(UiRect{});
        s.b.moveTo(sign.centerX(), sign.centerY());
        s.b.shell.clock += 2000;
        TEST_ASSERT(drawsPart(s.b.settle(), "with your marked spot"));
        s.ai->say("A.", true);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && checkWide(s) == 800 && s.ai->asked.back().turns.back().mark && checkGrey(s.ai->asked.back().turns.back().picture));
    }
}

// "New picture" beside "The screen has changed since." asks before it shows hidden parts again, and Enter does not say yes
void testCheckNewPictureAsks() {
    for (int keys = 0; keys < 2; ++keys) {
        AskBench s(6145 + keys);
        checkFrame(s);
        TEST_ASSERT(s.click("ask_open_picture"));
        checkDrag(s);
        TEST_ASSERT(s.click("ask_pic_done"));
        s.tick();
        s.tick();
        s.b.net->injectViewerFrameForTest(flat(800, 600, 20, 200, 90), 800, 600);
        s.b.app->onFrameReady();
        for (int i = 0; i < 4; ++i) s.tick();
        TEST_ASSERT(s.b.has("ask_new_picture"));
        const auto enter = [&] {
            s.b.app->onKey({ VK_RETURN, 0, true, false });
            s.b.app->onKey({ VK_RETURN, 0, false, false });
            s.b.settle();
        };
        if (keys) {
            for (int i = 0; i < 40 && s.b.app->askFocusForTest() != "ask_new_picture"; ++i) tourKey(s.b, VK_TAB);
            TEST_ASSERT(s.b.app->askFocusForTest() == "ask_new_picture");
            enter();
        } else {
            TEST_ASSERT(s.click("ask_new_picture"));
        }
        TEST_ASSERT(drawsText(s.b.settle(), "This shows the hidden parts again.") && s.b.has("ask_pic_new_confirm") && s.b.app->askPeekForTest().grey);
        enter();
        enter();
        TEST_ASSERT(s.b.has("ask_pic_new_confirm") && s.b.app->askPeekForTest().grey);
    }
}

// B1 of the fifth look: a double click on "New picture" beside the box never says yes to its own question
void testCheckDoubleClickNewPicture() {
    uint64_t instance = 6160;
    for (const auto& [w, h] : { std::pair{ 1280.0f, 720.0f }, std::pair{ 1366.0f, 728.0f }, std::pair{ 1280.0f, 800.0f } }) {
        for (int earlier = 0; earlier < 2; ++earlier) {
            AskBench s(instance++);
            s.b.w = w;
            s.b.h = h;
            const auto screen = [&](uint8_t green) {   // 16:9, as most: the large picture is low enough for its row to meet the button
                s.b.net->injectViewerFrameForTest(flat(1920, 1080, 180, green, 40), 1920, 1080);
                s.b.app->onFrameReady();
                s.b.settle();
            };
            checkFrame(s);
            screen(100);
            if (earlier) {
                TEST_ASSERT(s.ask("first"));
                s.answer("A.");
            }
            TEST_ASSERT(s.click("ask_open_picture"));
            checkDrag(s);
            TEST_ASSERT(s.click("ask_pic_done"));
            s.tick();
            s.tick();
            screen(200);
            for (int i = 0; i < 4; ++i) s.tick();
            const auto press = [&](float x, float y) {
                s.b.moveTo(x, y);
                s.b.app->onMouseButton(MouseButtonId::Left, true, x, y);
                s.b.app->onMouseButton(MouseButtonId::Left, false, x, y);
            };
            bool kept = true;
            for (const int ms : { 0, 150, 300, 400, 500 }) {
                for (const float at : { 0.02f, 0.3f, 0.5f, 0.65f, 0.8f, 0.98f }) {
                    const auto r = s.b.app->regionRect("ask_new_picture");
                    TEST_ASSERT(r.has_value());
                    if (!r || !kept) break;
                    const float x = r->left + r->width() * at, y = r->centerY();
                    press(x, y);
                    for (int t = 0; t < ms; t += 20) { s.b.frame(0.02); s.b.shell.clock += 20; }
                    if (ms == 0) s.b.frame(0.0);
                    press(x, y);
                    s.b.settle();
                    kept = s.b.app->askPeekForTest().grey;
                    if (!kept) std::cerr << "  got: yes by itself at " << w << "x" << h << ", " << ms << " ms, " << at << " of the button, earlier " << earlier << "\n";
                    if (s.b.has("ask_pic_new_cancel")) s.click("ask_pic_new_cancel");
                    if (s.b.has("ask_pic_done")) s.click("ask_pic_done");
                    s.b.shell.clock += 2000;
                }
            }
            TEST_ASSERT(kept);
        }
    }
}

// B2 of the fifth look: "Try again" paints what was hidden since on its picture too
void testCheckTryAgainHidden() {
    // 0 whole screen, 1 a part, 2 a part with a spot, 3 nothing hidden since, 4 screen crossed off
    for (int how = 0; how < 5; ++how) {
        AskBench s(6170 + how);
        checkFrame(s);
        if (how == 1 || how == 2) checkPick(s, 350.0f, 350.0f);
        if (how == 2) {
            TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_mark"));
            checkDrag(s);
            TEST_ASSERT(s.click("ask_pic_done"));
        }
        TEST_ASSERT(s.ask("why?"));
        const ai::AiPicture first = *s.ai->asked.back().turns.back().picture;
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.app->onText("x");   // so that the failed question stays in the talk
        s.ai->say("", true, ai::AiFail::NoNetwork);
        s.tick();
        if (how != 3) {
            TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_hide"));
            checkDrag(s);
            TEST_ASSERT(s.click("ask_pic_done"));
        }
        if (how == 4) TEST_ASSERT(s.click("ask_drop_picture"));
        TEST_ASSERT(s.click("ask_again") && s.ai->asked.size() == 2);
        if (s.ai->asked.size() != 2) continue;
        const auto& sent = s.ai->asked.back().turns.back();
        const bool right = how == 4 ? !sent.picture
                         : how == 3 ? sent.picture && sent.picture->png == first.png
                                    : sent.picture && sent.picture->w == first.w && checkGrey(sent.picture) && sent.mark.has_value() == (how == 2);
        if (!right) std::cerr << "  got: try again, how " << how << "\n";
        TEST_ASSERT(right);
    }
}

// C2: Send does not look ready while the part is packed, also while an answer is written
void testCheckSendWhilePacking() {
    CheckSession s(6147);
    const auto paint = [&] {   // of the Send button
        const std::string ops = s.b.settle();
        const UiRect at = s.b.app->regionRect("ask_send").value_or(UiRect{});
        std::istringstream lines(ops);
        for (std::string line; std::getline(lines, line);) {
            float l = 0, t = 0, r = 0, b = 0, radius = 0;
            int end = 0;
            if (std::sscanf(line.c_str(), "fillRoundRect %f %f %f %f r%f%n", &l, &t, &r, &b, &radius, &end) == 5 && std::fabs(l - at.left) < 1.0f && std::fabs(t - at.top) < 1.0f && std::fabs(r - at.right) < 1.0f) return line.substr(static_cast<size_t>(end));
        }
        return std::string();
    };
    const std::string greyed = paint();
    checkEnter(s.b, "first");
    checkMade(s);
    s.b.app->onText("about this");
    s.b.settle();
    const std::string ready = paint();
    TEST_ASSERT(!greyed.empty() && !ready.empty() && ready != greyed);
    s.hold = true;
    TEST_ASSERT(addToAsk(s.b, "part"));
    const UiRect on = s.b.app->renderedCanvasRectForTest();
    s.b.app->onMouseButton(MouseButtonId::Left, true, on.left + on.width() * 0.1f, on.top + on.height() * 0.1f);
    s.b.moveTo(on.left + on.width() * 0.4f, on.top + on.height() * 0.4f);
    s.b.app->onMouseButton(MouseButtonId::Left, false, on.left + on.width() * 0.4f, on.top + on.height() * 0.4f);
    s.b.settle();
    TEST_ASSERT(s.b.app->askMakingForTest() && paint() == greyed);
    s.hold = false;
    checkMade(s);
    TEST_ASSERT(paint() == ready);
}

// PRIVACY.md: a waiting question never loses a grey box, and a box painted later covers it too
void testCheckWaitingKeepsBoxes() {
    for (int before = 0; before < 2; ++before) {   // hidden before the question waits, or after
        for (int then = 0; then < 4; ++then) {     // nothing, a part for the next one, New picture, Undo
            AskBench s(6148 + before * 4 + then);
            checkFrame(s);
            TEST_ASSERT(s.ask("first"));
            const auto hide = [&] {
                TEST_ASSERT(s.click("ask_open_picture"));
                checkDrag(s);
                TEST_ASSERT(s.click("ask_pic_done"));
            };
            if (before) hide();
            checkSay(s, "second");
            if (!before) hide();
            if (then == 1) checkPick(s);
            if (then == 2) TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_new") && s.click("ask_pic_new_confirm") && s.click("ask_pic_done"));
            if (then == 3) TEST_ASSERT(s.click("ask_open_picture") && s.click("ask_pic_undo") && s.click("ask_pic_done"));
            s.ai->say("A.", true);
            s.tick();
            const bool right = s.ai->asked.size() == 2 && checkWide(s) == 800 && checkGrey(s.ai->asked.back().turns.back().picture);
            if (!right) std::cerr << "  got: before " << before << " then " << then << "\n";
            TEST_ASSERT(right);
        }
    }
    AskBench s(6156);   // a part waits, then a box on the whole picture: the part stays one
    checkFrame(s);
    TEST_ASSERT(s.ask("first"));
    checkPick(s, 350.0f, 350.0f);
    checkSay(s, "second");
    TEST_ASSERT(s.click("ask_open_picture"));
    checkDrag(s);
    TEST_ASSERT(s.click("ask_pic_done"));
    s.ai->say("A.", true);
    s.tick();
    TEST_ASSERT(s.ai->asked.size() == 2 && checkWide(s) < 700);
}

// Another tab is in use while the part is being packed, and a part is chosen there too
void testCheckPartOtherTab() {
    UiBench b(6140);
    b.net->setClipboardSyncEnabled(false);
    TEST_ASSERT(b.net->startViewerOnly());
    FakeAiService* ai = giveAi(b);
    ai->setups[0].saved = true;
    AskBench::sayAll(b);
    PairingKey first, second;
    TEST_ASSERT(first.generate() && second.generate());
    FixHListener la, lb;
    FixHWire ha, hb;
    uint8_t mode = 0;
    std::string digest;
    const auto serve = [&](const FixHListener& l, FixHWire& host, const PairingKey& key) {
        host.hostKey = &key;
        const uintptr_t s = l.accept(15000);
        const bool in = s != ~uintptr_t(0) && host.loginAsHost(s, &l == &la ? 500000041ULL : 500000042ULL, AuthResultCode::Accepted, mode, digest) &&
                        fixHWait([&] { return b.net->viewerStats().state == ViewerConnectionState::Connected; }, 5000);
        b.app->onTick();
        b.settle();
        if (in && !b.has("sess_more")) {   // it offers to pair with them
            tourKey(b, VK_ESCAPE);
            b.settle();
        }
        b.net->injectViewerFrameForTest(flat(640, 360, 80, 110, 140), 640, 360);
        b.app->onFrameReady();
        b.settle();
        if (!b.has("field_ask_question")) b.click("sess_deskpal");
        b.settle();
        return in;
    };
    std::atomic<bool> hold{ false };
    b.app->setAskMakingHookForTest([&hold] { while (hold) std::this_thread::sleep_for(std::chrono::milliseconds(2)); });
    const auto pick = [&] {
        TEST_ASSERT(addToAsk(b, "part"));
        const UiRect on = b.app->renderedCanvasRectForTest();
        const float x = on.left + on.width() * 0.4f, y = on.top + on.height() * 0.4f;
        b.app->onMouseButton(MouseButtonId::Left, true, on.left + on.width() * 0.1f, on.top + on.height() * 0.1f);
        b.moveTo(x, y);
        b.app->onMouseButton(MouseButtonId::Left, false, x, y);
        b.settle();
    };
    const auto made = [&] {
        TEST_ASSERT(fixHWait([&] { b.app->onTick(); return !b.app->askMakingForTest(); }, 3000));
        b.app->onTick();
        b.settle();
    };
    const auto send = [&](const char* words) {
        const size_t before = ai->asked.size();
        b.click("field_ask_question");
        b.shell.clock += 1000;
        checkEnter(b, words);
        made();
        const bool part = ai->asked.size() == before + 1 && ai->asked.back().turns.back().picture && ai->asked.back().turns.back().picture->w < 400;
        ai->say("A.", true);
        b.app->onTick();
        b.settle();
        return part;
    };
    b.app->connectTo("127.0.0.1:" + std::to_string(la.port));
    TEST_ASSERT(serve(la, ha, first));
    b.app->connectTo("127.0.0.1:" + std::to_string(lb.port));
    TEST_ASSERT(serve(lb, hb, second));
    TEST_ASSERT(b.click("tab_chip_1"));
    TEST_ASSERT(serve(la, ha, first));
    hold = true;
    pick();
    TEST_ASSERT(b.app->askMakingForTest() && b.click("tab_chip_2"));
    TEST_ASSERT(serve(lb, hb, second));
    pick();
    hold = false;
    made();
    TEST_ASSERT(send("about B"));
    TEST_ASSERT(b.click("tab_chip_1"));
    TEST_ASSERT(serve(la, ha, first));
    TEST_ASSERT(send("about A"));
    b.net->disconnectViewer();
}

void testDeskpalCheck() {
    testCheckNewPictureAsks();
    testCheckSendWhilePacking();
    testCheckDoubleClickNewPicture();
    testCheckTryAgainHidden();
    testCheckWaitingKeepsBoxes();
        testCheckWaitingLeavesChoice();
        testCheckPartStillPacking();
        testCheckPartComesBack();
        testCheckBlackChip();
        testCheckScreenOffWhilePacking();
        testCheckSpotOtherPicture();
        testCheckPartOtherTab();
        testCheckSettingsRoom();
        testCheckCardWidths();
        testCheckDrawerWidth();
        testCheckNarrowWords();
        testCheckQueueCard();
        testCheckPlanRed();
        testCheckContrast();
        testCheckDone();
        testCheckChips();
        testCheckNarrowTab();
        testCheckTokens();
        testCheckSmallThings();
        testCheckGroupControl();
        testCheckHiddenSizes();
        testCheckLongAnswer();
        testCheckRefusedFiles();
        testCheckWaitsForDone();
        testCheckAiLabel();
        testCheckNoticeBesideDrawer();
        testCheckTileState();
    testCheckWaitingNotLost();
    testCheckSignNoTabStop();
    testCheckSendClosesPicture();
    testCheckStopHoldsAfterPicture();
    testCheckLongMessage();
    testCheckJoinedCut();
    testCheckFullQueue();
    testCheckSyncLine();
}
