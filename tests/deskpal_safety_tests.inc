// Deskpal safety: fixes from the big check before 1.3.0. Uses the desks and fakes of the files before it.

namespace {

std::string safetyFile(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    return { std::istreambuf_iterator<char>(in), {} };
}

long long safetyMs(const std::function<void()>& work) {
    const auto from = std::chrono::steady_clock::now();
    work();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - from).count();
}

// A1: build.ps1 builds the Windows release, CMakeLists.txt everything else
void testSafetyBuildList() {
#if defined(CPPDESK_SOURCE_DIR)
    const std::filesystem::path root = CPPDESK_SOURCE_DIR;
    const std::string cmake = safetyFile(root / "CMakeLists.txt"), ps = safetyFile(root / "build.ps1");
    size_t listed = 0;
    const auto block = [&](size_t at) {   // the sources from there to the closing bracket
        const size_t end = cmake.find(')', at);
        for (size_t from = cmake.find("src/", at); from < end; from = cmake.find("src/", from + 1)) {
            const std::string name = cmake.substr(from, cmake.find_first_of(" \r\n)", from) - from);
            const bool there = ps.find("\"" + name + "\"") != std::string::npos;
            if (!there) std::cerr << "  got: build.ps1 does not build " << name << "\n";
            TEST_ASSERT(there);
            ++listed;
        }
    };
    block(cmake.find("set(CORE_SOURCES"));
    const size_t windows = cmake.find("if(WIN32)"), others = cmake.find("find_library(LIB_ZSTD", windows);
    for (size_t at = cmake.find("list(APPEND CORE_SOURCES", windows); at < others; at = cmake.find("list(APPEND CORE_SOURCES", at + 1)) block(at);
    TEST_ASSERT(listed > 70);
#endif
}

// Deflate blocks of nothing, ten bits each: the packed bytes are read and nothing comes out of them
Bytes emptyBlocks(size_t bytes) {
    Bytes out;
    while (out.size() < bytes) out.insert(out.end(), { 0x02, 0x08, 0x20, 0x80, 0x00 });
    out.insert(out.end(), { 0x03, 0x00 });
    return out;
}

// One deflate block: head, then unit again and again up to about total bytes (copies from one unit back), then tail. Printable ASCII only.
ZipPart packedRepeat(const std::string& name, const std::string& head, const std::string& unit, size_t total, const std::string& tail) {
    std::string out;
    uint32_t held = 0;
    int count = 0;
    const auto bits = [&](uint32_t v, int n) {
        held |= v << count;
        for (count += n; count >= 8; count -= 8, held >>= 8) out.push_back(static_cast<char>(held));
    };
    const auto code = [&](uint32_t c, int n) { for (int i = n - 1; i >= 0; --i) bits(c >> i & 1, 1); };
    const auto literals = [&](const std::string& s) { for (const char c : s) code(0x30 + static_cast<unsigned char>(c), 8); };
    const size_t back = unit.size(), copies = total / 258;
    unsigned d = 0;
    const auto more = [](unsigned c) { return c < 4 ? 0u : c / 2 - 1; };
    const auto base = [&](unsigned c) { return c < 4 ? 1 + c : 1 + ((2 + c % 2) << more(c)); };
    while (d < 29 && base(d + 1) <= back) ++d;
    bits(3, 3);   // the last block, with the fixed codes
    literals(head);
    literals(unit);
    for (size_t i = 0; i < copies; ++i) {
        code(0xC5, 8);   // 258 bytes
        code(d, 5);
        bits(static_cast<uint32_t>(back - base(d)), static_cast<int>(more(d)));
    }
    literals(tail);
    code(0, 7);
    bits(0, 7);
    return { name, out, 8, 0, static_cast<int64_t>(head.size() + back + copies * 258 + tail.size()) };
}

// A2: what a prepared Office file of 300 KB can ask of the reader
void testSafetyOfficeTime() {
    const auto times = [](const std::string& value, size_t n) {
        std::string out;
        out.reserve(value.size() * n);
        for (size_t i = 0; i < n; ++i) out += value;
        return out;
    };
    const auto excel = [](const std::string& sheets, const std::string& rels, const std::string& shared, const std::string& sheet) {
        return zipOf({ { "xl/workbook.xml", "<workbook><sheets>" + sheets + "</sheets></workbook>" }, { "xl/_rels/workbook.xml.rels", "<Relationships>" + rels + "</Relationships>" },
                       { "xl/sharedStrings.xml", "<sst>" + shared + "</sst>" }, { "xl/worksheets/s.xml", "<worksheet>" + sheet + "</worksheet>" } });
    };
    const std::string one = "<sheet name=\"a\" r:id=\"r1\"/>", toSheet = "<Relationship Id=\"r1\" Target=\"worksheets/s.xml\"/>", cell = "<c t=\"s\"><v>0</v></c>";
    std::string rels;
    for (int i = 2; rels.size() < 300'000; ++i) rels += "<Relationship Id=\"r" + std::to_string(i) + "\" Target=\"worksheets/s.xml\"/>";
    // Deflated, a long shared string and very many rows that never close fit into a few KB
    const Bytes longRows = zipOf({ { "xl/workbook.xml", "<workbook><sheets>" + one + "</sheets></workbook>" }, { "xl/_rels/workbook.xml.rels", "<Relationships>" + toSheet + "</Relationships>" },
                                   packedRepeat("xl/sharedStrings.xml", "<sst><si><t>", "y", 400'000, "</t></si></sst>"),
                                   packedRepeat("xl/worksheets/s.xml", "<worksheet>", "<row>" + cell, 1'000'000, "</worksheet>") });
    // C4: one very long row is taken up to the limit and told as cut, not left out without a word
    const Bytes wide = excel(one, toSheet, "<si><t>before</t></si><si><t>" + std::string(600'000, 'y') + "</t></si>", "<row>" + cell + "</row><row><c t=\"s\"><v>1</v></c></row>");
    const ai::Attachment row = attach(wide, "wide.xlsx");
    TEST_ASSERT(row.why.empty() && row.cut && row.file.text.find("yyyy") != std::string::npos);
    Bytes empties = emptyBlocks(10'000);
    std::vector<ZipPart> again = { { "xl/workbook.xml", "<workbook><sheets>" + times(one, 2000) + "</sheets></workbook>" },
                                   { "xl/_rels/workbook.xml.rels", "<Relationships>" + toSheet + "</Relationships>" },
                                   { "xl/worksheets/s.xml", std::string(empties.begin(), empties.end()), 8, 0, 0 } };
    const std::pair<const char*, Bytes> files[] = {
        { "attributes without a space", excel("<sheet " + times("a=\"\"", 75'000) + "/>", toSheet, "", "") },
        { "many shared strings", excel(one, toSheet, times("<si><t>ab</t></si>", 16'000), "<row>" + times(cell, 500) + "</row>") },
        { "many relationships", excel(one, toSheet + rels, "", "<row>" + cell + "</row>") },
        { "a long string in rows that never close", longRows },
        { "one sheet listed many times", zipOf(again) },
        { "many ampersands", zipOf({ { "word/document.xml", wordDoc(std::string(300'000, '&')) } }) },
        { "tags that never close", zipOf({ { "word/document.xml", "<w:p>" + times("<!--x", 60'000) } }) },
        { "text full of almost keys", bytesOf(times("sk-", 100'000)) },
        { "a key, a full stop and a long word", bytesOf("sk-ant-" "api03-abcdefghijklmnopqrstuvwxyz." + std::string(300'000, 'a')) },
    };
    for (const auto& [what, bytes] : files) {
        const long long ms = safetyMs([&] { attach(bytes, "file.xlsx"); });
        if (ms >= 200) std::cerr << "  got: " << what << " took " << ms << " ms\n";
        TEST_ASSERT(ms < 200);
    }
}

// A grey progressive JPEG of side x side pixels in `scans` scans: the first gives every block its value, each other one
// says in a few bytes "nothing more for the whole picture", and costs the reader a walk over all of it
Bytes scanJpeg(int side, int scans) {
    Bytes j = { 0xFF, 0xD8, 0xFF, 0xDB, 0x00, 0x43, 0x00 };
    j.insert(j.end(), 64, 1);
    const uint8_t hi = static_cast<uint8_t>(side >> 8), lo = static_cast<uint8_t>(side);
    j.insert(j.end(), { 0xFF, 0xC2, 0x00, 0x0B, 8, hi, lo, hi, lo, 1, 1, 0x11, 0 });
    for (const auto& [kind, symbol] : { std::pair<uint8_t, uint8_t>{ 0x00, 0x00 }, { 0x10, 0xE0 } }) {   // one code, "0"
        j.insert(j.end(), { 0xFF, 0xC4, 0x00, 0x14, kind, 1 });
        j.insert(j.end(), 15, 0);
        j.push_back(symbol);
    }
    const size_t blocks = static_cast<size_t>((side + 7) / 8) * static_cast<size_t>((side + 7) / 8);
    j.insert(j.end(), { 0xFF, 0xDA, 0x00, 0x08, 1, 1, 0x00, 0, 0, 0 });
    j.insert(j.end(), (blocks + 7) / 8, 0);
    for (int i = 1; i < scans; ++i) {
        j.insert(j.end(), { 0xFF, 0xDA, 0x00, 0x08, 1, 1, 0x00, 1, 63, 0 });
        j.insert(j.end(), ((blocks / 16384 + 1) * 15 + 7) / 8, 0);
    }
    j.insert(j.end(), { 0xFF, 0xD9 });
    return j;
}

// A1: a JPEG of thousands of scans is not read to its end; a normal one (about 10) is
void testSafetyJpegScans() {
#if !defined(__APPLE__)   // ImageIO reads them there
    const auto reads = [](const Bytes& f, bool whole) {
        Bytes px;
        int w = 0, h = 0;
        return TileCodec::decodeJpeg(f.data(), f.size(), px, w, h, whole) && w > 0;
    };
    TEST_ASSERT(reads(scanJpeg(512, 10), true) && reads(scanJpeg(512, 100), true) && reads(scanJpeg(512, 100), false));
    TEST_ASSERT(!reads(scanJpeg(512, 101), true) && !reads(scanJpeg(512, 101), false));
    const Bytes many = scanJpeg(7000, 1600);
    std::string why;
    bool refused = false;
    const long long ms = safetyMs([&] { refused = ai::readPicture(many, ai::kOwnPictureLongSide, why).png.empty(); });
    if (ms >= 1000) std::cerr << "  got: " << ms << " ms\n";
    TEST_ASSERT(refused && why == "This picture cannot be read." && ms < 1000);
    const Bytes px = flat(96, 64, 200, 100, 40);
    TEST_ASSERT(reads(TileCodec::encodeJpeg(px.data(), 96, 64, 90), true));
#endif
}

// C13: a chip taken away and CppDesk closing end a long reading
void testSafetyStopReading() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cppdesk_test_stop";
    fs::create_directories(dir);
    const Bytes empties = emptyBlocks(6'000'000);
    Bytes png = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' };
    const auto chunk = [&](const char* type, const Bytes& data) {
        for (int i = 3; i >= 0; --i) png.push_back(static_cast<uint8_t>(data.size() >> (8 * i)));
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), data.begin(), data.end());
        png.insert(png.end(), 4, 0);   // its checksum is not looked at
    };
    chunk("IHDR", { 0, 0, 0, 64, 0, 0, 0, 64, 8, 2, 0, 0, 0 });
    Bytes idat = { 0x78, 0x01 };
    idat.insert(idat.end(), empties.begin(), empties.end());
    chunk("IDAT", idat);
    chunk("IEND", {});
    const auto put = [&](const std::string& name, const Bytes& bytes) {
        std::ofstream(dir / name, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return (dir / name).string();
    };
    const std::string picture = put("slow.png", png), word = put("slow.docx", zipOf({ { "word/document.xml", std::string(empties.begin(), empties.end()), 8, 0, 1 } }));
    uint64_t instance = 5920;
    std::vector<std::string> slow{ picture, word };
#if !defined(__APPLE__)
    slow.push_back(put("slow.jpg", scanJpeg(7000, 1600)));
    instance = 6100;
#endif
    for (const std::string& path : slow) {
        for (const bool close : { false, true }) {
            AskBench h(instance++, "");   // not a still picture: it reads beside the window, as it does for people
            TEST_ASSERT(h.click("side_deskpal"));
            h.b.app->onFilesDropped({ path }, h.b.app->contentWidth() + 40.0f, 300.0f);
            h.b.settle();
            TEST_ASSERT(h.b.has("ask_drop_own_0") && h.b.app->askOwnReadingForTest());
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const long long ms = safetyMs([&] {
                if (close) h.b.app.reset();
                else {
                    h.click("ask_drop_own_0");
                    fixHWait([&] { h.b.app->onTick(); return !h.b.app->askOwnReadingForTest(); }, 30'000);
                }
            });
#if defined(__SANITIZE_ADDRESS__)
            constexpr int kSlower = 5;
#else
            constexpr int kSlower = 1;
#endif
            const long long most = (close || path.ends_with(".jpg") ? 300 : 1000) * kSlower;
            if (ms >= most) std::cerr << "  got: " << (close ? "closing" : "taking the chip away") << " took " << ms << " ms\n";
            TEST_ASSERT(ms < most);
        }
    }
    std::error_code ec;
    fs::remove_all(dir, ec);
}

// B2: a PDF of 16 MB goes with the question and the picture of the other screen; more does not, and the file is named
void testSafetyPdfSize() {
    namespace fs = std::filesystem;
    Bytes pdf = bytesOf("%PDF-1.4\n");
    pdf.resize(16'000'000, ' ');
    TEST_ASSERT(attach(pdf, "a.pdf").why.empty());
    pdf.push_back(' ');
    TEST_ASSERT(attach(pdf, "a.pdf").why == "a.pdf is too large. A PDF can be at most 16 MB.");
    pdf.pop_back();

    const auto file = [](const std::string& name, size_t size) {
        ai::AiFile f;
        f.kind = ai::FileKind::Pdf;
        f.name = name;
        f.pdf = std::make_shared<const Bytes>(size, uint8_t(' '));
        return f;
    };
    AiDesk d;
    TEST_ASSERT(d.addKey(AiMaker::Claude, kAiKey));
    const auto say = [&](ai::AiAsk a) {
        d.got.clear();
        d.answer({ 200, { aiPiece(AiMaker::Claude, "Yes."), aiEnd(AiMaker::Claude) }, {}, {}, false });
        return d.ai->ask(std::move(a)) && d.done() ? std::pair{ d.got.back().fail, d.got.back().say } : std::pair{ ai::AiFail::Broken, std::string("no answer") };
    };
    ai::AiAsk a = aiQuestion("?");
    a.turns.back().picture = ai::AiPicture{ Bytes(1'500'000), 640, 640 };
    a.turns.back().files = { file("a.pdf", 16'000'000) };
    TEST_ASSERT(say(a).first == ai::AiFail::None);
    a.turns.back().files = { file("small.pdf", 8'000'000), file("big.pdf", 10'000'000) };
    TEST_ASSERT(say(a) == std::pair(ai::AiFail::TooLong, std::string("big.pdf is too big to go with the rest, so nothing was sent. Take it away.")));
    ai::AiAsk later = a;   // the same files, from the question before
    later.turns.back().answer = "Yes.";
    later.turns.push_back(aiQuestion("And?").turns.back());
    TEST_ASSERT(say(later) == std::pair(ai::AiFail::TooLong, std::string("big.pdf is too big to go with the rest, so nothing was sent. Start a new chat to leave it out.")));

    // From the panel, with a screen that hardly packs: the picture gives way, also with the question after
    const fs::path path = fs::temp_directory_path() / "cppdesk_test_big.pdf";
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(pdf.data()), static_cast<std::streamsize>(pdf.size()));
    AskBench s(5926);
    Bytes noise(1920u * 1080u * 4u);
    uint32_t x = 1;
    for (uint8_t& b : noise) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        b = static_cast<uint8_t>(x);
    }
    s.b.net->injectViewerFrameForTest(noise, 1920, 1080);
    s.b.app->onFrameReady();
    s.b.settle();
    TEST_ASSERT(s.click("sess_deskpal"));
    s.b.app->onFilesDropped({ path.string() }, s.b.app->contentWidth() + 40.0f, 300.0f);
    TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return !s.b.app->askOwnReadingForTest(); }, 5000));
    for (const size_t n : { size_t(1), size_t(2) }) {
        TEST_ASSERT(s.click("field_ask_question"));
        s.type("What is in it?");
        TEST_ASSERT(s.click("ask_send"));
        TEST_ASSERT(fixHWait([&] { s.b.app->onTick(); return s.ai->asked.size() == n; }, 20'000));
        if (s.ai->asked.size() != n) break;
        const ai::AiAsk& sent = s.ai->asked.back();
        TEST_ASSERT(sent.turns.back().picture && !ai::detail::tooManyPictures(sent, ai::maxPictureBytes(Maker::OpenAI, Way::Key)));
        s.answer("Yes.");
    }
    std::error_code ec;
    fs::remove(path, ec);
}

// C14: no picture is over what Claude takes for one
void testSafetyPictureSize() {
    Bytes noise(2048u * 2048u * 4u);
    uint32_t x = 1;
    for (uint8_t& b : noise) {
        x ^= x << 13, x ^= x >> 17, x ^= x << 5;
        b = static_cast<uint8_t>(x);
    }
    const ai::AiPicture p = ai::makePicture(noise.data(), 2048, 2048, { 0, 0, 1, 1 }, 2048);
    TEST_ASSERT(!p.png.empty() && p.png.size() <= 7'400'000);
}

// A3: while the large picture is open, no question leaves by itself, and "Send now" only with exactly the picture shown
void testSafetyLargeView() {
    const auto grey = [](const std::optional<ai::AiPicture>& pic) {
        if (!pic) return false;
        std::string why;
        Bytes px;
        const ai::AiPicture p = ai::readPicture(pic->png, 4096, why, &px);
        const size_t at = (static_cast<size_t>(p.h / 2) * p.w + p.w / 2) * 4;
        return px.size() > at + 2 && px[at] == ai::kHiddenBgr[0] && px[at + 1] == ai::kHiddenBgr[1] && px[at + 2] == ai::kHiddenBgr[2];
    };
    const auto open = [](AskBench& s) {
        s.b.net->injectViewerFrameForTest(flat(800, 600, 200, 100, 40), 800, 600);
        s.b.app->onFrameReady();
        s.b.settle();
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Running?") && s.click("field_ask_question"));
        s.type("Second\r");
        TEST_ASSERT(s.b.has("queue_edit_0"));
    };
    const auto at = [](AskBench& s, float u, float v) {
        const UiRect r = s.b.app->regionRect("ask_pic_canvas").value_or(UiRect{});
        return ui::Point{ r.left + u * r.width(), r.top + v * r.height() };
    };
    const auto down = [&](AskBench& s) {
        const ui::Point from = at(s, 0.25f, 0.25f), to = at(s, 0.75f, 0.75f);
        s.b.app->onMouseButton(MouseButtonId::Left, true, from.x, from.y);
        s.b.moveTo(to.x, to.y);
    };
    const auto up = [&](AskBench& s) {
        const ui::Point to = at(s, 0.75f, 0.75f);
        s.b.app->onMouseButton(MouseButtonId::Left, false, to.x, to.y);
    };
    // The four moments: nothing hidden yet; the box being dragged; let go and not drawn; finished
    for (int moment = 0; moment < 4; ++moment) {
        AskBench s(5930 + moment);
        open(s);
        TEST_ASSERT(s.click("ask_open_picture") && s.b.has("ask_pic_done"));
        if (moment >= 1) down(s);
        if (moment >= 1) s.b.settle();
        if (moment >= 2) up(s);
        if (moment == 3) s.b.settle();
        s.ai->say("A.", true);
        s.b.app->onTick();
        TEST_ASSERT(s.ai->asked.size() == 1);
        if (s.ai->asked.size() != 1) continue;
        if (moment == 1) up(s);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 1 && s.click("ask_pic_done"));
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Second");
        TEST_ASSERT(moment == 0 ? s.ai->asked.back().turns.back().picture.has_value() : grey(s.ai->asked.back().turns.back().picture));
    }
    {   // "Send now" from the box closes the picture and goes, also with nothing hidden
        AskBench s(5934);
        open(s);
        TEST_ASSERT(s.click("ask_open_picture") && s.click("field_ask_question"));
        s.b.shell.held = { VK_CONTROL };
        s.type("Third\r");
        s.b.shell.held.clear();
        TEST_ASSERT(s.ai->stopped.size() == 1 && !s.b.has("ask_pic_done"));
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Third" && s.ai->asked.back().turns.back().picture.has_value());
    }
    {   // with a part hidden it is exactly the one shown, and goes
        AskBench s(5935);
        open(s);
        TEST_ASSERT(s.click("ask_open_picture"));
        down(s);
        up(s);
        s.b.settle();
        TEST_ASSERT(s.click("field_ask_question"));
        s.b.shell.held = { VK_CONTROL };
        s.type("Third\r");
        s.b.shell.held.clear();
        TEST_ASSERT(s.ai->stopped.size() == 1);
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Third" && grey(s.ai->asked.back().turns.back().picture));
    }
    {   // "Send now" pressed before the picture was opened, the answer stops after
        AskBench s(5936);
        open(s);
        TEST_ASSERT(s.click("queue_now_0") && s.ai->stopped.size() == 1 && s.click("ask_open_picture"));
        s.ai->say("", true, ai::AiFail::Stopped);
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 1 && s.click("ask_pic_done"));
        s.tick();
        TEST_ASSERT(s.ai->asked.size() == 2 && s.ai->asked.back().turns.back().question == "Second");
    }
}

// C15: somebody connects while a question with a file waits
void testSafetyQueuedFiles() {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "cppdesk_test_queued.txt";
    std::ofstream(path, std::ios::binary | std::ios::trunc) << "twelve bytes";
    for (const bool full : { false, true }) {
        AskBench h(5940 + full, "home_desks");
        TEST_ASSERT(h.click("side_deskpal") && h.ask("Running?"));
        const auto drop = [&](size_t n) {
            h.b.app->onFilesDropped(std::vector<std::string>(n, path.string()), h.b.app->contentWidth() + 40.0f, 300.0f);
            h.b.settle();
        };
        drop(1);
        TEST_ASSERT(h.click("field_ask_question"));
        h.type("And this?\r");
        TEST_ASSERT(h.b.has("queue_edit_0"));
        if (full) drop(10);
        h.b.app->showGuestForTest("Visitor");
        h.tick();
        h.b.app->showGuestForTest("");
        const std::string ops = h.tick();
        TEST_ASSERT(h.b.has(full ? "ask_drop_own_9" : "ask_drop_own_0") && !h.b.has("queue_edit_0"));   // ten: the box shows the last
        TEST_ASSERT(drawsPart(ops, "Add your files again.") == full);
    }
    std::error_code ec;
    fs::remove(path, ec);
}

// B1: the whole panel takes a drop, also its top strip and while it moves
void testSafetyDrop() {
    namespace fs = std::filesystem;
    const fs::path path = fs::temp_directory_path() / "cppdesk_test_drop.txt";
    std::ofstream(path, std::ios::binary | std::ios::trunc) << "twelve bytes";
    UiSession s(5944);
    FakeAiService* ai = giveAi(s.b);
    ai->setups[0].saved = true;
    AskBench::sayAll(s.b);
    s.b.settle();
    const auto offered = [&] { return s.host.waitFor(PacketType::FILE_OFFER, 500, [](const std::vector<uint8_t>&) { return true; }); };
    const auto chips = [&] {
        fixHWait([&] { s.b.app->onTick(); return !s.b.app->askOwnReadingForTest(); }, 3000);
        s.b.settle();
        int n = 0;
        while (s.b.has("ask_drop_own_" + std::to_string(n))) ++n;
        return n;
    };
    TEST_ASSERT(s.b.click("sess_deskpal"));
    s.b.frame();   // hardly begun to open
    const float final = s.b.w - 300.0f;
    TEST_ASSERT(s.b.app->contentWidth() > final);
    s.b.app->onFilesDropped({ path.string() }, final, 10.0f);
    TEST_ASSERT(!offered() && chips() == 1);
    s.b.app->onFilesDropped({ path.string() }, final, 10.0f);
    s.b.app->onFilesDropped({ path.string() }, final, 40.0f);
    TEST_ASSERT(!offered() && chips() == 3);
    TEST_ASSERT(s.b.click("sess_deskpal"));
    s.b.frame();   // hardly begun to close: what is still to be seen of it
    TEST_ASSERT(s.b.app->contentWidth() < s.b.w - 100.0f);
    s.b.app->onFilesDropped({ path.string() }, s.b.w - 20.0f, 10.0f);
    TEST_ASSERT(!offered());
    s.b.settle();
    s.b.app->onFilesDropped({ path.string() }, final, 300.0f);   // closed: the other computer, as ever
    TEST_ASSERT(offered());
    std::error_code ec;
    fs::remove(path, ec);
}

// B4: a talk of one AI does not go to another without a word, also after Disconnect
void testSafetyOtherAi() {
    for (const bool other : { false, true }) {
        AskBench s(5945 + other);
        s.ai->setups[1] = {};
        TEST_ASSERT(s.click("sess_deskpal") && s.ask("Secret?"));
        s.answer("A.");
        s.ai->disconnect();
        s.tick();
        TEST_ASSERT(s.click(other ? "ask_pick_claude" : "ask_pick_openai") && s.click("ask_connect"));
        TEST_ASSERT(s.b.has("ai_switch_go") == other);
        if (other) TEST_ASSERT(drawsPart(s.b.settle(), "Your open chat goes to the new AI") && !drawsPart(s.b.settle(), "removed from this PC"));
    }
}

// A dictated line break never sends a chat message or runs a command
void testSafetyDictation() {
    UiSession s(5947);
    const auto any = [](const std::vector<uint8_t>&) { return true; };
    const auto lineBreaks = [&](PacketType type) {
        s.b.app->onText("dir");
        s.b.app->onText("\n");
        s.b.app->onText("\r");
        TEST_ASSERT(!s.host.waitFor(type, 500, any));
        s.b.shell.held = { VK_RETURN };
        s.b.app->onText("\r");
        s.b.shell.held.clear();
        TEST_ASSERT(s.host.waitFor(type, 3000, any));
    };
    TEST_ASSERT(s.b.click("sess_chat"));
    s.b.settle();
    TEST_ASSERT(s.b.click("field_chat_input"));
    lineBreaks(PacketType::CHAT_MESSAGE);
    TEST_ASSERT(s.b.click("drawer_group_tools"));
    s.b.settle();
    TEST_ASSERT(s.b.click("drawer_tab_term"));
    s.b.settle();
    TEST_ASSERT(s.b.click("field_term_input"));
    lineBreaks(PacketType::TERMINAL_DATA);
}

// Full screen: the pill that says the microphone is off turns it on
void testSafetyFullScreenMic() {
    AskBench s(5948, "session_busy");   // the intercom is on
    TEST_ASSERT(s.click("sess_fullscreen"));
    s.b.net->setVoiceIntercomMicMuted(true);
    s.b.settle();
    const UiRect r = s.b.app->regionRect("icom_pill_mic").value_or(UiRect{});
    s.b.moveTo(r.centerX(), r.centerY());
    TEST_ASSERT(drawsPart(s.b.settle(), "Turn the microphone on"));
    TEST_ASSERT(s.click("icom_pill_mic") && !s.b.net->isVoiceIntercomMicMuted() && !s.b.has("icom_pill_mic"));
    s.b.net->stopVoiceIntercom();
}

// C7: "Got it, send" while a dropped file is still being read says so
void testSafetyCardWhileReading() {
    const auto path = std::filesystem::temp_directory_path() / "cppdesk_test_card.docx";
    const Bytes empties = emptyBlocks(6'000'000);
    const Bytes word = zipOf({ { "word/document.xml", std::string(empties.begin(), empties.end()), 8, 0, 1 } });
    std::ofstream(path, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(word.data()), static_cast<std::streamsize>(word.size()));
    {
        AskBench s(6047, "", false);   // nothing agreed yet; it reads beside the window
        TEST_ASSERT(s.click("side_deskpal") && s.click("field_ask_question"));
        checkEnter(s.b, "What is in it?");
        TEST_ASSERT(s.b.has("ask_ok"));
        s.b.app->onFilesDropped({ path.string() }, s.b.app->contentWidth() + 40.0f, 300.0f);
        s.b.settle();
        s.b.shell.clock += 1000;
        TEST_ASSERT(s.b.app->askOwnReadingForTest() && s.click("ask_ok"));
        TEST_ASSERT(s.ai->asked.empty() && drawsText(s.b.settle(), "Still reading a file"));
    }
    std::error_code ec;
    std::filesystem::remove(path, ec);
}

}   // namespace

void testDeskpalSafety() {
    testSafetyBuildList();
    testSafetyOfficeTime();
    testSafetyJpegScans();
    testSafetyStopReading();
    testSafetyPdfSize();
    testSafetyPictureSize();
    testSafetyLargeView();
    testSafetyQueuedFiles();
    testSafetyDrop();
    testSafetyOtherAi();
    testSafetyDictation();
    testSafetyFullScreenMic();
    testSafetyCardWhileReading();
}
