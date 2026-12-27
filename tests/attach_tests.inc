// Deskpal: files of the person. What they are is decided by their bytes, and the readers take hostile files.

#include "../src/ai/attach.hpp"
#include "../src/ai/office.hpp"
#include "attach_fixtures.inc"

namespace {

using Bytes = std::vector<uint8_t>;

Bytes bytesOf(std::string_view s) { return { s.begin(), s.end() }; }

ai::Attachment attach(const Bytes& file, const std::string& name = "file", size_t maxPdf = ai::kMaxPdf) { return ai::readAttachment(file, name, maxPdf); }

bool attachHas(const std::string& all, std::string_view part) { return all.find(part) != std::string::npos; }

// A zip that can lie
struct ZipPart {
    std::string name, data;
    uint16_t method = 0, flags = 0;
    int64_t saysSize = -1, saysPacked = -1, at = -1;   // -1: the truth
};

Bytes zipOf(const std::vector<ZipPart>& parts) {
    Bytes out, central;
    const auto put = [](Bytes& to, uint64_t v, int n) { for (int i = 0; i < n; ++i) to.push_back(static_cast<uint8_t>(v >> (8 * i))); };
    for (const ZipPart& p : parts) {
        const size_t at = out.size();
        const uint64_t packed = p.saysPacked < 0 ? p.data.size() : static_cast<uint64_t>(p.saysPacked), size = p.saysSize < 0 ? p.data.size() : static_cast<uint64_t>(p.saysSize);
        put(out, 0x04034B50, 4); put(out, 20, 2); put(out, p.flags, 2); put(out, p.method, 2); put(out, 0, 8); put(out, packed, 4); put(out, size, 4);
        put(out, p.name.size(), 2); put(out, 0, 2);
        out.insert(out.end(), p.name.begin(), p.name.end());
        out.insert(out.end(), p.data.begin(), p.data.end());
        put(central, 0x02014B50, 4); put(central, 20, 2); put(central, 20, 2); put(central, p.flags, 2); put(central, p.method, 2); put(central, 0, 8); put(central, packed, 4); put(central, size, 4);
        put(central, p.name.size(), 2); put(central, 0, 12); put(central, p.at < 0 ? at : static_cast<uint64_t>(p.at), 4);
        central.insert(central.end(), p.name.begin(), p.name.end());
    }
    const size_t start = out.size();
    out.insert(out.end(), central.begin(), central.end());
    put(out, 0x06054B50, 4); put(out, 0, 4); put(out, parts.size(), 2); put(out, parts.size(), 2); put(out, central.size(), 4); put(out, start, 4); put(out, 0, 2);
    return out;
}

std::string wordDoc(const std::string& text) { return "<w:document><w:body><w:p><w:r><w:t>" + text + "</w:t></w:r></w:p></w:body></w:document>"; }

void testAttachInflate() {
    std::string text;
    for (int i = 0; i < 60; ++i) text += "row " + std::to_string(i) + " of the report, value " + std::to_string(i * 7919 % 1000) + "\n";
    const Bytes want = bytesOf(text);
    for (const Bytes* packed : { &kDynamic, &kFixed, &kStored }) {
        Bytes out;
        TEST_ASSERT(ai::detail::inflateRaw(packed->data(), packed->size(), out, want.size()) && out == want);
        TEST_ASSERT(!ai::detail::inflateRaw(packed->data(), packed->size(), out, want.size() - 1) && out.size() < want.size());   // never past the limit
        TEST_ASSERT(!ai::detail::inflateRaw(packed->data(), packed->size() / 2, out, want.size()));
    }
    for (const Bytes& bad : { Bytes{}, Bytes{ 0x07 }, Bytes{ 0x01, 0x05, 0x00, 0x00, 0x00 }, Bytes{ 0x03, 0x02, 0x00, 0x00 } }) {   // no such block; a length that does not match; a copy from before the start
        Bytes out;
        TEST_ASSERT(!ai::detail::inflateRaw(bad.data(), bad.size(), out, 1000));
    }
}

void testAttachOffice() {
    const ai::Attachment word = attach(kDocx, "Printer report.docx");
    TEST_ASSERT(word.why.empty() && word.file.kind == ai::FileKind::Word && word.file.name == "Printer report.docx" && !word.file.pdf && !word.cut);
    TEST_ASSERT(word.file.text == "Printer report\na\tb\nc & <d> \"e\" 'f' AB &boom; &#0; \nName\tState\nSpooler\tstopped since 9\nonce\n");

    const ai::Attachment excel = attach(kXlsx, "costs.xlsx");
    TEST_ASSERT(excel.why.empty() && excel.file.kind == ai::FileKind::Excel);
    TEST_ASSERT(excel.file.text == "Sheet: Costs & more\nItem\tPrice\nToner\t49.9\t\tTRUE\n\tinline\tmade\nSheet: Empty\n");

    const ai::Attachment slides = attach(kPptx, "talk.pptx");
    TEST_ASSERT(slides.why.empty() && slides.file.kind == ai::FileKind::PowerPoint);
    TEST_ASSERT(slides.file.text == "Slide 1:\nFirst\nSlide 2:\nSecond\nPoint two\n");

    TEST_ASSERT(attach(kDocx, "no name says it.zip").file.kind == ai::FileKind::Word);   // the bytes decide
    TEST_ASSERT(attach(zipOf({ { "word/document.xml", wordDoc("stored") } }), "a.docx").file.text == "stored\n");
}

void testAttachBadZips() {
    const auto refused = [](const Bytes& file, const std::string& name, std::string_view words) {
        const ai::Attachment a = attach(file, name);
        if (a.why.empty() || !attachHas(a.why, words) || !attachHas(a.why, name) || !a.file.text.empty()) std::cerr << "  " << name << ": " << a.why << "\n";
        return !a.why.empty() && attachHas(a.why, words) && attachHas(a.why, name) && a.file.text.empty();
    };
    TEST_ASSERT(refused(zipOf({ { "a.txt", "hello" } }), "files.zip", "cannot be added"));
    TEST_ASSERT(refused(zipOf({}), "empty.zip", "cannot be added"));
    for (const size_t keep : { kDocx.size() - 1, kDocx.size() / 2, size_t(40), size_t(4) }) TEST_ASSERT(refused(Bytes(kDocx.begin(), kDocx.begin() + static_cast<std::ptrdiff_t>(keep)), "cut.docx", "cannot be"));

    const std::string doc = wordDoc("x");
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 0, int64_t(doc.size()) + 1 } }), "size.docx", "cannot be read"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 0, int64_t(doc.size()) - 1 } }), "size.docx", "cannot be read"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 0, 5000, 5000 } }), "past.docx", "cannot be read"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 0, -1, -1, 100000 } }), "where.docx", "cannot be read"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 12 } }), "bzip.docx", "cannot be read"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc }, { "word/other.xml", doc, 0, 0, -1, -1, 0 } }), "over.docx", "cannot be read"));   // two names for one place
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 0, 21 * 1024 * 1024 } }), "big.docx", "too large"));
    TEST_ASSERT(refused(zipOf({ { "word/document.xml", std::string(kBomb.begin(), kBomb.end()), 8, 0, (4 << 20) + 11 } }), "bomb.docx", "too large"));
    std::vector<ZipPart> many{ { "word/document.xml", doc } };
    for (int i = 0; i < 2000; ++i) many.push_back({ "n" + std::to_string(i), "" });
    TEST_ASSERT(refused(zipOf(many), "many.docx", "too large"));

    TEST_ASSERT(refused(zipOf({ { "word/document.xml", doc, 0, 1 } }), "locked.docx", "password"));
    const Bytes ole{ 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1, 0, 0, 0, 0, 0, 0, 0, 0 };   // Office's own way of a password, and the old formats
    for (const char* name : { "locked.docx", "locked.XLSX", "locked.pptx" }) TEST_ASSERT(refused(ole, name, "password"));
    for (const char* name : { "old.doc", "old.xls" }) TEST_ASSERT(refused(ole, name, "cannot be added"));
    TEST_ASSERT(refused(zipOf({ { "xl/workbook.xml", "<workbook><sheets><sheet name=\"a\" r:id=\"x\"/></sheets></workbook>" }, { "xl/_rels/workbook.xml.rels", "<Relationships><Relationship Id=\"x\" Target=\"../../secret\"/></Relationships>" } }), "out.xlsx", "cannot be read"));
}

void testAttachText() {
    const ai::Attachment plain = attach(bytesOf("\xEF\xBB\xBFline one\r\nZ\xC3\xBCrich\tok\n"), "a.log");
    TEST_ASSERT(plain.why.empty() && plain.file.kind == ai::FileKind::Text && plain.file.text == "line one\nZ\xC3\xBCrich\tok\n");
    TEST_ASSERT(attach({ 0xFF, 0xFE, 'h', 0, 0xFC, 0, 0x3D, 0xD8, 0x00, 0xDE }, "u.txt").file.text == "h\xC3\xBC\xF0\x9F\x98\x80");
    TEST_ASSERT(attach({ 0xFE, 0xFF, 0, 'h', 0, 0xFC }, "u.txt").file.text == "h\xC3\xBC");
    TEST_ASSERT(attach(bytesOf("BMW and GIF8 are words"), "a.bin").file.kind == ai::FileKind::Text);
    for (const Bytes& no : { Bytes{ 'M', 'Z', 0, 1, 2 }, Bytes{ 'a', 0xC0, 0x80 }, Bytes{ 'a', 0xED, 0xA0, 0x80 }, Bytes{ 0xFF, 0xFE, 'h' }, Bytes{ 0xFF, 0xFE, 0x00, 0xD8 }, Bytes{ 'x', 0, 'y' } }) {
        const ai::Attachment a = attach(no, "program.txt");
        TEST_ASSERT(a.why == "program.txt cannot be added. Pictures, PDF, Word, Excel, PowerPoint and text files work." && a.file.text.empty());
    }
    TEST_ASSERT(attach({}, "nothing.txt").why == "nothing.txt is empty.");

    // Keys are taken out, of the name as well
    const std::string key = "sk-ant-api03-AbCdEfGhIjKlMnOpQrStUvWx";
    const ai::Attachment keyed = attach(bytesOf("key = " + key + "\n"), "of " + key + " .env");
    TEST_ASSERT(keyed.keyOut && keyed.file.text == "key = [key removed]\n" && !attachHas(keyed.file.name, "sk-ant-") && !plain.keyOut);

    // At most 100 000 characters of a file, and the beginning stays
    std::string longText;
    for (int i = 0; i < 100001; ++i) longText += "\xC3\xA9";
    const ai::Attachment cut = attach(bytesOf(longText), "long.txt");
    TEST_ASSERT(cut.cut && cut.file.text == longText.substr(0, 200000));
    TEST_ASSERT(!attach(bytesOf(longText.substr(0, 200000)), "long.txt").cut);

    // Of a question's 200 000 each file gets its beginning: nobody is left out
    TEST_ASSERT(ai::textShares({ 10, 20 }, 100) == (std::vector<size_t>{ 10, 20 }));
    TEST_ASSERT(ai::textShares({ 100, 10, 100 }, 90) == (std::vector<size_t>{ 40, 10, 40 }));
    TEST_ASSERT(ai::textShares({ 100000, 100000, 100000 }) == (std::vector<size_t>{ 66666, 66667, 66667 }));
    TEST_ASSERT(ai::textShares({}).empty());
    TEST_ASSERT(ai::textChars("h\xC3\xBC\xF0\x9F\x98\x80") == 3 && ai::firstChars("h\xC3\xBC\xF0\x9F\x98\x80", 2) == "h\xC3\xBC" && ai::firstChars("ab", 9) == "ab");
}

void testAttachNamesAndLimits() {
    TEST_ASSERT(ai::cleanName("C:\\Users\\sam\\Documents\\tax.pdf") == "tax.pdf" && ai::cleanName("/home/sam/a.txt") == "a.txt");
    TEST_ASSERT(ai::cleanName("a\nb\x01\x7F\xE2\x80\xAE" "c.txt") == "abc.txt");
    TEST_ASSERT(ai::cleanName("") == "file" && ai::cleanName("dir/") == "file");
    const std::string longName = ai::cleanName(std::string(300, 'n') + ".docx");
    TEST_ASSERT(ai::textChars(longName) == 120 && longName.ends_with(".docx"));

    Bytes pdf = bytesOf("%PDF-1.7\n...");
    const ai::Attachment a = attach(pdf, "a.bin");
    TEST_ASSERT(a.why.empty() && a.file.kind == ai::FileKind::Pdf && a.file.pdf && *a.file.pdf == pdf && a.file.text.empty());
    pdf.resize(ai::kMaxPdf + 1, ' ');
    TEST_ASSERT(attach(pdf, "big.pdf").why == "big.pdf is too large. A PDF can be at most 20 MB.");
    TEST_ASSERT(attach(Bytes(pdf.begin(), pdf.begin() + 7'000'001), "code.pdf", ai::kMaxPictureBytesOfClaudeCode).why == "code.pdf is too large. Claude Code takes a PDF of at most 7 MB.");
    TEST_ASSERT(attach(Bytes(ai::kMaxFile + 1, 'a'), "huge.txt").why == "huge.txt is too large. A file can be at most 30 MB.");
}

void testAttachPictures() {
    std::vector<const Bytes*> read;
#if defined(_WIN32) || defined(__APPLE__)
    read = { &kGif, &kBmp, &kWebp };
#else
    for (const Bytes* no : { &kGif, &kBmp, &kWebp }) TEST_ASSERT(attach(*no, "p").why == "This kind of picture cannot be read on this system. PNG and JPEG work.");
#endif
    for (const Bytes* file : read) {
        std::vector<uint8_t> shown;
        const ai::Attachment a = ai::readAttachment(*file, "p.png", ai::kMaxPdf, &shown);
#if defined(_WIN32)
        if (file == &kWebp && !a.why.empty()) continue;   // a Windows without the WebP codec
#endif
        TEST_ASSERT(a.why.empty() && a.file.kind == ai::FileKind::Picture && a.picture.w == 48 && a.picture.h == 32 && a.picture.png.size() > 8 && a.picture.png[1] == 'P');
        TEST_ASSERT(shown.size() == 48u * 32u * 4u && shown[2] > 180 && shown[1] < 70 && shown[0] < 40);   // BGRA: the red it was
        TEST_ASSERT(!attach(Bytes(file->begin(), file->begin() + 20), "cut").why.empty());
    }
}

} // namespace

ai::AiFile aiText(const std::string& name, const std::string& text) { return { ai::FileKind::Text, name, text }; }
ai::AiFile aiPdf(const std::string& name, size_t size) {
    std::vector<uint8_t> bytes(size, ' ');
    std::memcpy(bytes.data(), "%PDF-1.4", std::min<size_t>(size, 8));
    return { ai::FileKind::Pdf, name, "", std::make_shared<const std::vector<uint8_t>>(std::move(bytes)) };
}

void testAttachSending() {
    using namespace ai::detail;
    using ai::AiFail;
    const std::string key = "sk-ant-" "api03-abcdefghijklmnopqrstuvwxyz0123456789";
    const std::string fileJson = "{\"from\":\"a file the person added\",\"name\":\"notes.txt\",\"text\":\"my key: [key removed]\"}";
    ai::AiAsk a = aiQuestion("What is in them?");
    a.turns.back().own = { ownPicture("one") };
    a.turns.back().files = { aiText("C:\\x\\notes.txt", "my key: " + key), aiPdf("a.pdf", 8) };
    for (const AiMaker m : { AiMaker::OpenAI, AiMaker::Claude }) for (const ai::Way way : { ai::Way::Key, ai::Way::Account }) {
        if (m == AiMaker::Claude && way == ai::Way::Account) continue;
        const std::string text = makerApi(m, way).askRequest(a, "m", false, Effort::Low).body;
        const auto b = ai::readJson(text);
        TEST_ASSERT(b.has_value() && !attachHas(text, key) && b->at(m == AiMaker::OpenAI ? "instructions" : "system").text.find("file that the person added") != std::string::npos);
        const auto& blocks = ownMessage(*b, m).items;
        TEST_ASSERT(blocks.size() == 4);
        if (blocks.size() != 4) continue;
        if (m == AiMaker::Claude)
            TEST_ASSERT(blocks[0].at("type").text == "document" && blocks[0].at("title").text == "a.pdf" && blocks[0].at("source").at("type").text == "base64" &&
                        blocks[0].at("source").at("media_type").text == "application/pdf" && blocks[0].at("source").at("data").text == "JVBERi0xLjQ=");
        else
            TEST_ASSERT(blocks[0].at("type").text == "input_file" && blocks[0].at("filename").text == "a.pdf" && blocks[0].at("file_data").text == "data:application/pdf;base64,JVBERi0xLjQ=");
        TEST_ASSERT(blocks[1].at("text").text == fileJson && blocks[3].at("text").text == "What is in them?" && attachHas(blocks[2].at("type").text, "image"));
    }
    // Only the newest question with files or pictures sends them again, and a note of the talk sends none
    ai::AiAsk talk = a;
    talk.turns.insert(talk.turns.begin(), { "Before?", "", std::nullopt, "Before." });
    talk.turns[0].files = { aiText("old.txt", "old words") };
    auto sent = sentTurns(talk);
    TEST_ASSERT(sent.size() == 2 && sent[0].files.empty() && sent[0].question == "Before?\n[earlier file]" && sent[1].files.size() == 1 && sent[1].pdfs.size() == 1);
    talk.turns.back().own.clear();
    talk.turns.back().files.clear();
    sent = sentTurns(talk);
    TEST_ASSERT(sent.size() == 2 && sent[0].files.size() == 1 && attachHas(sent[0].files[0], "old words"));
    talk.sumUp = true;
    talk.turns.back().answer = "Yes.";
    sent = sentTurns(talk);
    TEST_ASSERT(sent.size() == 2 && sent[0].files.empty() && sent[1].files.empty() && sent[1].pdfs.empty());
    // All text of a question together
    ai::AiAsk longOnes = aiQuestion("?");
    longOnes.turns.back().files = { aiText("a", std::string(150000, 'a')), aiText("b", std::string(150000, 'b')), aiText("c", "short") };
    sent = sentTurns(longOnes);
    TEST_ASSERT(sent.back().files.size() == 3 && ai::readJson(sent.back().files[0])->at("text").text.size() == 99997 &&
                ai::readJson(sent.back().files[1])->at("text").text.size() == 99998 && ai::readJson(sent.back().files[2])->at("text").text == "short");
    // The byte budget counts the PDFs, and there are at most 10 attachments
    ai::AiAsk big = aiQuestion("?");
    big.turns.back().files = { aiPdf("a.pdf", 8'000'000), aiPdf("b.pdf", 8'000'000) };
    TEST_ASSERT(!tooManyPictures(big));
    big.turns.back().own = { ownPicture("x") };
    TEST_ASSERT(tooManyPictures(big));
    big.turns.back().own.clear();
    big.turns.back().files.assign(ai::kMaxAttachments, aiText("a", "x"));
    TEST_ASSERT(!tooManyPictures(big));
    big.turns.back().own = { ownPicture("x") };
    TEST_ASSERT(tooManyPictures(big));
    {   // Claude Code: in the person's own message, as their pictures; what it cannot read gets a plain line
        CodeDesk d;
        TEST_ASSERT(d.turnOn().on);
        TEST_ASSERT(d.ask(a).fail == AiFail::None);
        const auto mine = d.sent().back().at("message").at("content").items;
        TEST_ASSERT(mine.size() == 4 && mine[0].at("type").text == "document" && mine[0].at("source").at("data").text == "JVBERi0xLjQ=" && mine[1].at("text").text == fileJson && mine[3].at("text").text == "What is in them?");
        TEST_ASSERT(d.sent().back().at("origin").at("kind").text == "human");
        d.play({ { "assistant", R"({"type":"assistant","error":"invalid_request","message":{"content":[]}})" } });
        const auto no = d.ask(a);
        TEST_ASSERT(no.fail == AiFail::NotAccepted && no.say == "Claude Code could not read this PDF.");
        ai::AiAsk plain = aiQuestion("?");
        TEST_ASSERT(d.ask(plain).say != "Claude Code could not read this PDF.");
    }
    {   // The page limit of the maker is a plain line
        std::string code;
        const auto body = ai::readJson(R"({"type":"error","error":{"type":"invalid_request_error","message":"A maximum of 100 PDF pages may be provided."}})");
        TEST_ASSERT(makerApi(AiMaker::Claude).readError(400, *body, code) == AiFail::NotAccepted && code == "pdf");
        TEST_ASSERT(ai::failText(AiFail::NotAccepted, AiMaker::Claude, 0, code) == "The AI could not read this PDF. It may have more than 100 pages, have a password or be damaged.");
    }
}

// The fuzzer's wrapper has to reach the readers, or it fuzzes nothing
void testAttachFuzzWrapper() {
    const std::string body = "<w:p><w:t>reached</w:t></w:p>";
    const auto got = ai::readOffice(officeAround(reinterpret_cast<const uint8_t*>(body.data()), body.size(), 0), 100);
    TEST_ASSERT(got.fail == ai::OfficeFail::None && got.text == "reached\n");
}

// The panel: every kind goes in, a refused one says what works, and the chips stay usable
void testAttachUi() {
    namespace fs = std::filesystem;
    const fs::path dir = fs::temp_directory_path() / "cppdesk_test_attach";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir / "folder", ec);
    const auto put = [&](const std::string& name, const Bytes& bytes) {
        std::ofstream(dir / name, std::ios::binary | std::ios::trunc).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        return (dir / name).string();
    };
    const auto png = ai::makePicture(Bytes(120 * 80 * 4, 200).data(), 120, 80, { 0, 0, 1, 1 }, 120).png;
    Bytes pdfBytes = bytesOf("%PDF-1.4\n");
    pdfBytes.resize(1'200'000, ' ');
    const std::string notes = put("notes.txt", bytesOf("twelve bytes")), report = put("report.pdf", pdfBytes), photo = put("photo.png", png),
                      zip = put("files.zip", zipOf({ { "a.txt", "x" } })), keyed = put("env.txt", bytesOf("sk-ant-" "api03-abcdefghijklmnopqrstuvwxyz0123456789"));

    {   // "+": several at once; chips; what is sent; the talk; the queue and Edit
        AskBench h(5861, "home_desks");
        TEST_ASSERT(h.click("side_deskpal") && h.b.has("ask_plus"));
        h.b.shell.pickPaths = { notes, report, photo };
        TEST_ASSERT(h.click("ask_plus") && drawsText(h.b.settle(), "Files or pictures") && h.click("askm_own"));
        std::string ops = h.b.settle();
        TEST_ASSERT(h.b.has("ask_drop_own_0") && h.b.has("ask_drop_own_1") && h.b.has("ask_drop_own_2") && !h.b.has("ask_drop_own_3"));
        TEST_ASSERT(drawsText(ops, "notes.txt") && drawsText(ops, "Text, 12 bytes") && drawsText(ops, "report.pdf") && drawsText(ops, "PDF, 1.2 MB"));
        TEST_ASSERT(h.ask("What is in them?") && h.ai->asked.size() == 1);
        const ai::AiTurn& sent = h.ai->asked.back().turns.back();
        TEST_ASSERT(sent.own.size() == 1 && sent.files.size() == 2 && sent.files[0].name == "notes.txt" && sent.files[0].text == "twelve bytes" && sent.files[1].pdf && sent.files[1].pdf->size() == pdfBytes.size());
        ops = h.b.settle();
        TEST_ASSERT(drawsText(ops, "notes.txt") && drawsText(ops, "PDF, 1.2 MB") && !h.b.has("ask_drop_own_0"));
        // While it is answered, the next question waits with its file
        h.b.app->onFilesDropped({ notes }, h.b.app->contentWidth() + 40.0f, 300.0f);
        h.b.settle();
        TEST_ASSERT(h.click("field_ask_question"));
        h.type("And this one?\r");
        TEST_ASSERT(h.b.has("queue_edit_0") && drawsText(h.b.settle(), "Next in queue, 1 attachment"));
        TEST_ASSERT(h.click("queue_edit_0") && h.b.has("ask_drop_own_0"));
        h.answer("Done.");
        // A newer question without files: the older ones go again from the talk; with files of its own, only those
        TEST_ASSERT(h.ask("Again?") && h.ai->asked.back().turns.back().files.size() == 1);
        TEST_ASSERT(h.ai->asked.back().turns.front().files.empty() && attachHas(h.ai->asked.back().turns.front().question, "[earlier file]"));
    }
    {   // Refused ones say what works; a renamed text file is a text file; keys are taken out
        AskBench h(5862, "home_desks");
        TEST_ASSERT(h.click("side_deskpal"));
        const auto drop = [&](const std::vector<std::string>& paths) {
            h.b.app->onFilesDropped(paths, h.b.app->contentWidth() + 40.0f, 300.0f);
            return h.b.settle();
        };
        std::string ops = drop({ zip });
        TEST_ASSERT(!h.b.has("ask_drop_own_0") && attachHas(ops, "files.zip cannot be added."));
        ops = drop({ (dir / "folder").string() });
        TEST_ASSERT(!h.b.has("ask_drop_own_0") && attachHas(ops, "folder cannot be added."));
        ops = drop({ keyed });
        TEST_ASSERT(h.b.has("ask_drop_own_0") && drawsText(ops, "A key was taken out of the text."));
        TEST_ASSERT(h.click("ask_drop_own_0") && !h.b.has("ask_drop_own_0"));
        // Copied files are pasted as files, and the clipboard itself is not touched
        TEST_ASSERT(h.click("field_ask_question"));
        h.b.shell.clipFiles = { notes, report };
        h.type("\x16");
        TEST_ASSERT(h.b.has("ask_drop_own_1") && !h.b.has("ask_drop_own_2"));
        // At most 10, of them at most 4 pictures
        ops = drop({ photo, photo, photo, photo, photo });
        TEST_ASSERT(h.b.has("ask_drop_own_5") && !h.b.has("ask_drop_own_6") && attachHas(ops, "At most 4 pictures."));
        ops = drop({ notes, notes, notes, notes, notes });
        TEST_ASSERT(attachHas(ops, "At most 10 attachments."));
    }
    {   // Narrow panel: the chips wrap into rows that scroll, and Tab reaches every cross
        AskBench h(5863, "home_desks");
        AppSettings s = h.b.id.settings();
        s.deskpalPanelWidth = 320;
        h.b.id.updateSettings(s);
        TEST_ASSERT(h.click("side_deskpal"));
        h.b.app->onFilesDropped(std::vector<std::string>(10, notes), h.b.app->contentWidth() + 40.0f, 300.0f);
        h.b.settle();
        TEST_ASSERT(h.click("field_ask_question"));
        std::set<std::string> reached;
        for (int i = 0; i < 40; ++i) {
            h.b.app->onKey({ VK_TAB, 0, true, false });
            h.b.app->onKey({ VK_TAB, 0, false, false });
            const std::string ops = h.b.settle();
            for (int n = 0; n < 10; ++n) {   // drawn in view, not only known to Tab
                const auto r = h.b.app->regionRect("ask_drop_own_" + std::to_string(n));
                if (r && r->left >= 0.0f) reached.insert(std::to_string(n));
            }
        }
        if (reached.size() != 10) for (const std::string& n : reached) std::cerr << "  got: reached " << n << "\n";
        TEST_ASSERT(reached.size() == 10);
    }
    fs::remove_all(dir, ec);
}

void testDeskpalSafety();   // deskpal_safety_tests.inc

void testDeskpalFiles() {
    testAttachFuzzWrapper();
    testAttachSending();
    testAttachUi();
    testAttachInflate();
    testAttachOffice();
    testAttachBadZips();
    testAttachText();
    testAttachNamesAndLimits();
    testAttachPictures();
    testDeskpalSafety();
}
