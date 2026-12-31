// The window that gets wider for the Deskpal panel, and the pictures a person adds to a question.
#include "../src/ui/widen.hpp"

namespace {

using Bytes = std::vector<uint8_t>;

void testWidened() {
    const ui::Rect work{ 0, 0, 1920, 1040 };
    const auto same = [](std::optional<ui::Rect> r, float l, float right) { return r && r->left == l && r->right == right && r->top == 70 && r->bottom == 830; };
    TEST_ASSERT(same(ui::widened({ 100, 70, 1320, 830 }, work, 384), 100, 1704));          // room on the right
    TEST_ASSERT(same(ui::widened({ 600, 70, 1820, 830 }, work, 384), 316, 1920));          // partly: the rest to the left
    TEST_ASSERT(same(ui::widened({ 700, 70, 1920, 830 }, work, 384), 316, 1920));          // at the right edge
    TEST_ASSERT(same(ui::widened({ 200, 70, 1736, 830 }, work, 384), 0, 1920));            // exactly the room there is
    TEST_ASSERT(!ui::widened({ 200, 70, 1737, 830 }, work, 384));                          // one short
    TEST_ASSERT(!ui::widened({ 0, 0, 1920, 1040 }, work, 384));
    TEST_ASSERT(!ui::widened({ 0, 70, 1220, 830 }, { 0, 0, 1000, 700 }, 384));             // the screen is smaller than the window
    TEST_ASSERT(same(ui::widened({ -1300, 70, -80, 830 }, { -1920, 0, 0, 1040 }, 384), -1604, 0));   // a monitor left of the first
    TEST_ASSERT(same(ui::widened({ 45, 70, 1875, 830 }, { 0, 0, 2560, 1400 }, 384 * 1.5f), 45, 2451));   // 150 percent, in pixels
    TEST_ASSERT(same(ui::widened({ -200, 70, 1020, 830 }, work, 384), -200, 1404));        // half off the screen on the left: stays there
    // Narrower: the panel's side goes, never under the least size, and nothing happens at it
    TEST_ASSERT(same(ui::widened({ 316, 70, 1920, 830 }, work, -384, 900), 316, 1536));
    TEST_ASSERT(same(ui::widened({ 100, 70, 1100, 830 }, work, -384, 900), 100, 1000));
    TEST_ASSERT(!ui::widened({ 100, 70, 1000, 830 }, work, -384, 900) && !ui::widened({ 100, 70, 900, 830 }, work, -384, 900));
    TEST_ASSERT(same(ui::widened({ 0, 70, 2500, 830 }, work, -384, 900), 0, 2116));        // also when it is larger than the screen
}

void be32(Bytes& to, uint32_t v) { for (int s = 24; s >= 0; s -= 8) to.push_back(static_cast<uint8_t>(v >> s)); }

void addChunk(Bytes& png, const std::string& type, const Bytes& data) {
    be32(png, static_cast<uint32_t>(data.size()));
    const size_t from = png.size();
    png.insert(png.end(), type.begin(), type.end());
    png.insert(png.end(), data.begin(), data.end());
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = from; i < png.size(); ++i) {
        crc ^= png[i];
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (crc & 1 ? 0xEDB88320u : 0u);
    }
    be32(png, ~crc);
}

// A PNG of rows as they are given (without the filter byte). type: 0 grey, 2 RGB, 3 palette, 6 RGBA
Bytes testPng(uint32_t w, uint32_t h, uint8_t depth, uint8_t type, const std::vector<Bytes>& rows,
              const std::vector<std::pair<std::string, Bytes>>& more = {}) {
    Bytes png{ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' }, head, z{ 0x78, 0x01 };
    be32(head, w);
    be32(head, h);
    head.insert(head.end(), { depth, type, 0, 0, 0 });
    addChunk(png, "IHDR", head);
    for (const auto& [name, data] : more) addChunk(png, name, data);
    uint32_t a = 1, b = 0;
    for (size_t i = 0; i < rows.size(); ++i) {   // each row a stored block
        const uint16_t n = static_cast<uint16_t>(rows[i].size() + 1), not_n = static_cast<uint16_t>(~n);
        z.insert(z.end(), { static_cast<uint8_t>(i + 1 == rows.size()), static_cast<uint8_t>(n), static_cast<uint8_t>(n >> 8),
                            static_cast<uint8_t>(not_n), static_cast<uint8_t>(not_n >> 8), 0 });
        z.insert(z.end(), rows[i].begin(), rows[i].end());
        b = (b + a) % 65521;
        for (uint8_t v : rows[i]) { a = (a + v) % 65521; b = (b + a) % 65521; }
    }
    be32(z, (b << 16) | a);
    addChunk(png, "IDAT", z);
    addChunk(png, "IEND", {});
    return png;
}

// EXIF with the orientation and a place, put into a JPEG
Bytes withExif(const Bytes& jpeg, uint16_t orientation, bool bigEndian = false) {
    Bytes t;
    const auto u16 = [&](uint16_t v) {
        if (bigEndian) t.insert(t.end(), { static_cast<uint8_t>(v >> 8), static_cast<uint8_t>(v) });
        else t.insert(t.end(), { static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8) });
    };
    const auto u32 = [&](uint32_t v) { bigEndian ? (u16(static_cast<uint16_t>(v >> 16)), u16(static_cast<uint16_t>(v))) : (u16(static_cast<uint16_t>(v)), u16(static_cast<uint16_t>(v >> 16))); };
    const std::string place = "GPSPLACE-52.5";
    t.assign(2, bigEndian ? 'M' : 'I');
    u16(42); u32(8);
    u16(3);
    u16(0x010F); u16(2); u32(4); u32(0x00414141);                  // the camera's maker, "AAA"
    u16(0x0112); u16(3); u32(1); u16(orientation); u16(0);
    u16(0x8825); u16(4); u32(1); u32(50);                           // where the place is
    u32(0);
    u16(1);
    u16(0x001D); u16(2); u32(static_cast<uint32_t>(place.size())); u32(68);
    u32(0);
    t.insert(t.end(), place.begin(), place.end());
    Bytes out{ 0xFF, 0xD8, 0xFF, 0xE1 };
    const size_t len = t.size() + 8;
    out.insert(out.end(), { static_cast<uint8_t>(len >> 8), static_cast<uint8_t>(len), 'E', 'x', 'i', 'f', 0, 0 });
    out.insert(out.end(), t.begin(), t.end());
    out.insert(out.end(), jpeg.begin() + 2, jpeg.end());
    return out;
}

// What the PNG that goes out really holds, as BGRA. macOS: the test has no reader, so what is shown has to do.
Bytes sentPixels(const ai::AiPicture& pic, [[maybe_unused]] const Bytes& shown) {
#if defined(_WIN32)
    int w = 0, h = 0;
    return readPng(pic.png, w, h);
#elif defined(__linux__)
    struct From { const Bytes& png; size_t at = 0; } from{ pic.png };
    cairo_surface_t* s = cairo_image_surface_create_from_png_stream([](void* f, unsigned char* to, unsigned n) {
        auto& in = *static_cast<From*>(f);
        if (n > in.png.size() - in.at) return CAIRO_STATUS_READ_ERROR;
        std::memcpy(to, in.png.data() + in.at, n);
        in.at += n;
        return CAIRO_STATUS_SUCCESS;
    }, &from);
    Bytes out;
    if (cairo_surface_status(s) == CAIRO_STATUS_SUCCESS) {
        const int w = cairo_image_surface_get_width(s), h = cairo_image_surface_get_height(s), stride = cairo_image_surface_get_stride(s);
        for (int y = 0; y < h; ++y) out.insert(out.end(), cairo_image_surface_get_data(s) + y * stride, cairo_image_surface_get_data(s) + y * stride + w * 4);
        for (size_t i = 3; i < out.size(); i += 4) out[i] = 255;
    }
    cairo_surface_destroy(s);
    return out;
#else
    return shown;
#endif
}

bool near3(const uint8_t* p, int b, int g, int r, int by = 12) { return std::abs(p[0] - b) <= by && std::abs(p[1] - g) <= by && std::abs(p[2] - r) <= by; }

void testReadPicture() {
    std::string why;
    Bytes shown;
    const auto refused = [&](const Bytes& file, const char* words) {
        why.clear();
        const ai::AiPicture pic = ai::readPicture(file, ai::kOwnPictureLongSide, why);
        if (why != words) std::cerr << "  why: \"" << why << "\"\n";
        return pic.png.empty() && why == words;
    };
    const char* const kNot = "This is not a PNG or JPEG picture.";
    const char* const kLarge = "This picture is too large.";
    const char* const kBroken = "This picture cannot be read.";

    // Every orientation: the corners of the stored picture land where EXIF says its first row and its first column are
    Bytes px = flat(96, 64, 200, 200, 200);
    const auto field = [&](int x0, int y0, uint8_t b, uint8_t g, uint8_t r) {
        for (int y = y0; y < y0 + 32; ++y) for (int x = x0; x < x0 + 48; ++x) { uint8_t* p = &px[(size_t(y) * 96 + x) * 4]; p[0] = b; p[1] = g; p[2] = r; }
    };
    field(0, 0, 0, 0, 255);      // first row, first column: red
    field(48, 0, 0, 255, 0);     // first row, last column: green
    field(0, 32, 255, 0, 0);     // last row, first column: blue
    const Bytes jpeg = TileCodec::encodeJpeg(px.data(), 96, 64, 95);
    const char sides[9][3] = { "TL", "TL", "TR", "BR", "BL", "LT", "RT", "RB", "LB" };   // first row, first column
    const auto other = [](char s) { return s == 'T' ? 'B' : s == 'B' ? 'T' : s == 'L' ? 'R' : 'L'; };
    for (int o = 0; o <= 9; ++o) {   // 0 and 9 do not exist: as it is
        const char row = o <= 8 ? sides[o][0] : 'T', col = o <= 8 ? sides[o][1] : 'L';
        const ai::AiPicture pic = ai::readPicture(withExif(jpeg, static_cast<uint16_t>(o), o % 2 == 0), ai::kOwnPictureLongSide, why, &shown);
        const bool turned = o >= 5 && o <= 8;
        const Bytes sent = sentPixels(pic, shown);
        const bool sizes = pic.w == (turned ? 64 : 96) && pic.h == (turned ? 96 : 64) && sent == shown && sent.size() == 96u * 64u * 4u;
        TEST_ASSERT(sizes);
        if (!sizes) continue;
        const auto at = [&](char a, char b) {
            const bool right = a == 'R' || b == 'R', bottom = a == 'B' || b == 'B';
            return &sent[(size_t(bottom ? pic.h - 9 : 8) * pic.w + (right ? pic.w - 9 : 8)) * 4];
        };
        TEST_ASSERT(near3(at(row, col), 0, 0, 255) && near3(at(row, other(col)), 0, 255, 0) && near3(at(other(row), col), 255, 0, 0) &&
                    near3(at(other(row), other(col)), 200, 200, 200));
        TEST_ASSERT(std::search(pic.png.begin(), pic.png.end(), std::begin("GPSPLACE"), std::end("GPSPLACE") - 1) == pic.png.end());
    }
    TEST_ASSERT(std::string(reinterpret_cast<const char*>(withExif(jpeg, 1).data()), 200).find("GPSPLACE") != std::string::npos);   // it was there

    // Made smaller, never larger; turned as well
    const Bytes large = flat(2400, 1200, 10, 200, 90);
    const Bytes largeJpeg = TileCodec::encodeJpeg(large.data(), 2400, 1200, 90);
    ai::AiPicture pic = ai::readPicture(withExif(largeJpeg, 6), ai::kOwnPictureLongSide, why, &shown);
    TEST_ASSERT(pic.w == 784 && pic.h == 1568 && shown.size() == 784u * 1568u * 4u && near3(shown.data(), 10, 200, 90, 4));

    // PNG: see-through parts are on white, words in it are gone
    const Bytes rgba{ 255, 0, 0, 255,   255, 0, 0, 0,   0, 0, 0, 128 };
    const std::vector<std::pair<std::string, Bytes>> words{ { "tEXt", { 'C', 0, 'G', 'P', 'S', 'P', 'L', 'A', 'C', 'E' } }, { "gAMA", { 0, 0, 0x27, 0x10 } } };
    pic = ai::readPicture(testPng(3, 1, 8, 6, { rgba }, words), ai::kOwnPictureLongSide, why, &shown);
    TEST_ASSERT(pic.w == 3 && pic.h == 1 && shown.size() == 12 && near3(&shown[0], 0, 0, 255, 0) && near3(&shown[4], 255, 255, 255, 0) && near3(&shown[8], 127, 127, 127, 1));
    TEST_ASSERT(sentPixels(pic, shown) == shown && !shown.empty());
    TEST_ASSERT(std::search(pic.png.begin(), pic.png.end(), std::begin("GPSPLACE"), std::end("GPSPLACE") - 1) == pic.png.end());
    // A palette with a see-through colour, and 16 bits for a colour
    pic = ai::readPicture(testPng(2, 1, 8, 3, { { 0, 1 } }, { { "PLTE", { 10, 20, 30, 40, 50, 60 } }, { "tRNS", { 0 } } }), 1568, why, &shown);
    TEST_ASSERT(shown.size() == 8 && near3(&shown[0], 255, 255, 255, 0) && near3(&shown[4], 60, 50, 40, 0));
    shown.clear();
    pic = ai::readPicture(testPng(1, 1, 16, 2, { { 0x80, 0x80, 0x40, 0x40, 0xC0, 0xC0 } }), 1568, why, &shown);
    TEST_ASSERT(shown.size() == 4 && near3(&shown[0], 0xC0, 0x40, 0x80, 1));
    // Bytes after the end do not matter: a clipboard rounds the size up, phones put a film there
    Bytes tail = testPng(3, 1, 8, 6, { rgba });
    tail.resize(tail.size() + 100);
    TEST_ASSERT(!ai::readPicture(tail, 1568, why).png.empty());
    tail = jpeg;
    tail.resize(tail.size() + 100);
    TEST_ASSERT(!ai::readPicture(tail, 1568, why).png.empty());

    // Only by its first bytes
    TEST_ASSERT(refused({}, kNot) && refused(Bytes(5000, 'x'), kNot));
#if defined(__linux__)   // cairo and libjpeg read no GIF
    TEST_ASSERT(refused({ 'G', 'I', 'F', '8', '9', 'a' }, "This kind of picture cannot be read on this system. PNG and JPEG work."));
#else
    TEST_ASSERT(refused({ 'G', 'I', 'F', '8', '9', 'a' }, kBroken));
#endif
    TEST_ASSERT(refused({ 0xFF, 0xD8, 0xFF }, kBroken) && refused({ 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n' }, kBroken));

    // Looked at in the header, before anything is made for it
    const int before = g_oversizedAllocs.load();
    TEST_ASSERT(refused(testPng(1, 30000, 8, 0, { { 0 } }), kLarge));
    TEST_ASSERT(refused(testPng(16385, 1, 8, 0, { { 0 } }), kLarge) && refused(testPng(8000, 6251, 8, 0, { { 0 } }), kLarge));
    TEST_ASSERT(refused(testPng(0x7FFFFFFF, 0x7FFFFFFF, 8, 0, { { 0 } }), kLarge) && refused(testPng(0xFFFFFFFF, 1, 8, 0, { { 0 } }), kLarge));
    TEST_ASSERT(refused(testPng(0, 5, 8, 0, { { 0 } }), kBroken));
    Bytes heavy = jpeg;
    heavy.resize(30u * 1024u * 1024u + 1u);
    TEST_ASSERT(refused(heavy, kLarge));
    const auto claims = [&](int w, int h) {
        Bytes out = jpeg;
        for (size_t i = 0; i + 8 < out.size(); ++i) {
            if (out[i] != 0xFF || out[i + 1] != 0xC0) continue;
            out[i + 5] = static_cast<uint8_t>(h >> 8); out[i + 6] = static_cast<uint8_t>(h); out[i + 7] = static_cast<uint8_t>(w >> 8); out[i + 8] = static_cast<uint8_t>(w);
            break;
        }
        return out;
    };
    TEST_ASSERT(refused(claims(1, 30000), kLarge) && refused(claims(65535, 65535), kLarge));

    // More pixels promised than there are; cut off anywhere
#if defined(__APPLE__)   // ImageIO fills up what is missing, and does not say so
    TEST_ASSERT(ai::readPicture(claims(96, 640), 1568, why, &shown).h == 640 && shown.size() == 96u * 640u * 4u);
#else
    TEST_ASSERT(refused(claims(4000, 3000), kBroken) && refused(claims(96, 640), kBroken));
#endif
    TEST_ASSERT(refused(testPng(4000, 3000, 8, 0, { Bytes(4000, 7) }), kBroken));
    // The same with a PNG as the systems pack it: one row more in the header than there is
    Bytes noise(64 * 48 * 4);
    std::mt19937 grain(5);
    for (uint8_t& v : noise) v = static_cast<uint8_t>(grain() % 40);
    for (const Bytes& drawn : { px, noise }) {
        const int dw = drawn.size() == px.size() ? 96 : 64;
        const Bytes whole = ai::makePicture(drawn.data(), dw, dw == 96 ? 64 : 48, { 0, 0, 1, 1 }, 96).png;
        TEST_ASSERT(!ai::readPicture(whole, 1568, why).png.empty());
        Bytes head(whole.begin() + 16, whole.begin() + 29), lie(whole.begin(), whole.begin() + 8);
        ++head[7];
        addChunk(lie, "IHDR", head);
        lie.insert(lie.end(), whole.begin() + 33, whole.end());
        TEST_ASSERT(refused(lie, kBroken));
    }
    const Bytes good = testPng(40, 40, 8, 2, std::vector<Bytes>(40, Bytes(120, 99)));
    TEST_ASSERT(!ai::readPicture(good, 1568, why).png.empty());
    bool all = true;
    for (size_t n = 8; n < good.size(); n += 37) all = all && refused(Bytes(good.begin(), good.begin() + static_cast<std::ptrdiff_t>(n)), kBroken);
    for (size_t n = 3; n + 2 < jpeg.size(); n += 29) all = all && refused(Bytes(jpeg.begin(), jpeg.begin() + static_cast<std::ptrdiff_t>(n)), kBroken);
    TEST_ASSERT(all);

    // Anything at all in it: words or a picture, no crash
    std::mt19937 rng(11);
    bool answered = true;
    for (int i = 0; i < 600; ++i) {
        Bytes file = i % 2 ? withExif(jpeg, static_cast<uint16_t>(i % 9)) : good;
        const size_t span = i % 4 < 2 ? std::min<size_t>(file.size(), 260) : file.size();
        for (int k = 0; k < 1 + i % 5; ++k) file[2 + rng() % (span - 2)] = static_cast<uint8_t>(rng());
        why.clear();
        const ai::AiPicture any = ai::readPicture(file, 64, why);
        answered = answered && any.png.empty() == !why.empty() && any.w <= 64 && any.h <= 64;
    }
    TEST_ASSERT(answered);
    TEST_ASSERT(g_oversizedAllocs.load() == before);
}

void testHiddenParts() {
    const UiRect whole{ 0.0f, 0.0f, 1.0f, 1.0f };
    const auto isHidden = [](const uint8_t* p) { return p[0] == ai::kHiddenBgr[0] && p[1] == ai::kHiddenBgr[1] && p[2] == ai::kHiddenBgr[2]; };
    // Red where it is hidden, black elsewhere: nothing red may be left, also not mixed in at an edge
    const int W = 3000, H = 2000;
    const auto left = [&](UiRect part, const std::vector<UiRect>& boxes, int longSide, size_t& painted) {
        Bytes px = flat(W, H, 0, 0, 0);
        for (const UiRect& b : boxes) {
            const int x0 = static_cast<int>(std::min(b.left, b.right) * W + 0.5f), x1 = static_cast<int>(std::max(b.left, b.right) * W + 0.5f);
            const int y0 = static_cast<int>(std::min(b.top, b.bottom) * H + 0.5f), y1 = static_cast<int>(std::max(b.top, b.bottom) * H + 0.5f);
            for (int y = std::max(0, y0); y < std::min(H, y1); ++y) for (int x = std::max(0, x0); x < std::min(W, x1); ++x) px[(size_t(y) * W + x) * 4 + 2] = 255;
        }
        Bytes shown;
        const ai::AiPicture pic = ai::makePicture(px.data(), W, H, part, longSide, &shown, boxes);
        const Bytes sent = sentPixels(pic, shown);
        TEST_ASSERT(sent == shown && !sent.empty());
        size_t bad = 0;
        painted = 0;
        for (size_t i = 0; i + 3 < sent.size(); i += 4) {
            if (isHidden(&sent[i])) ++painted;
            else if (sent[i] || sent[i + 1] || sent[i + 2]) ++bad;
        }
        return bad;
    };
    size_t painted = 0;
    TEST_ASSERT(left(whole, { { 0.1f, 0.1f, 0.2f, 0.3f } }, 3000, painted) == 0 && painted >= 300u * 400u && painted <= 302u * 402u);
    TEST_ASSERT(left(whole, { { 0.1237f, 0.2341f, 0.3713f, 0.5557f } }, 1568, painted) == 0 && painted > 0);
    TEST_ASSERT(left(whole, { { 0.1237f, 0.2341f, 0.1243f, 0.2347f }, { 0.9f, 0.9f, 1.0f, 1.0f } }, 701, painted) == 0 && painted > 0);
    TEST_ASSERT(left(whole, { { 0.3713f, 0.5557f, 0.1237f, 0.2341f } }, 1000, painted) == 0 && painted > 0);      // dragged up and to the left
    TEST_ASSERT(left(whole, { { -0.5f, -0.5f, 0.05f, 2.0f } }, 1000, painted) == 0 && painted > 0);               // dragged over the edge
    // Of a part: the boxes stay where they are on the whole picture
    TEST_ASSERT(left({ 0.5f, 0.5f, 1.0f, 1.0f }, { { 0.45f, 0.45f, 0.6f, 0.6f } }, 1500, painted) == 0 && painted >= 300u * 200u && painted <= 302u * 202u);
    TEST_ASSERT(left({ 0.5f, 0.5f, 1.0f, 1.0f }, { { 0.1f, 0.1f, 0.2f, 0.2f } }, 1500, painted) == 0 && painted == 0);
}

void testFitPictures() {
    auto noisyPic = [](int w, int h, uint32_t seed) {
        std::vector<uint8_t> px(static_cast<size_t>(w) * static_cast<size_t>(h) * 4u);
        std::mt19937 rng(seed);
        for (size_t i = 0; i < px.size(); ++i) px[i] = static_cast<uint8_t>(rng());
        return ai::makePicture(px.data(), w, h, { 0.0f, 0.0f, 1.0f, 1.0f }, std::max(w, h));
    };

    // 1. Largest own picture shrinks first (3/4 of long side); screen stays full size when shrinking own is enough
    {
        std::optional<ai::AiPicture> screen = noisyPic(1000, 800, 1);
        std::vector<ai::AiPicture> own = { noisyPic(1200, 900, 2), noisyPic(640, 480, 3) };
        const size_t screenOrig = screen->png.size();
        const size_t cap = screenOrig + own[1].png.size() + own[0].png.size() * 7 / 10;
        TEST_ASSERT(ai::fitPictures(screen, own, cap));
        TEST_ASSERT(screen->w == 1000 && screen->png.size() == screenOrig);   // screen untouched
        TEST_ASSERT(own[0].w == 900 && own[1].w == 640);                       // 1200 * 3 / 4 = 900
        TEST_ASSERT(screen->png.size() + own[0].png.size() + own[1].png.size() <= cap);
    }

    // 2. When shrinking own to 640 is not enough, screen shrinks next, never under 640
    {
        std::optional<ai::AiPicture> screen = noisyPic(1200, 900, 4);
        std::vector<ai::AiPicture> own = { noisyPic(900, 600, 5) };
        const size_t cap = 1000;   // impossibly small: both hit 640 floor and fitPictures returns false
        TEST_ASSERT(!ai::fitPictures(screen, own, cap));
        TEST_ASSERT(own[0].w == 640 && screen->w == 640);
    }
}

#if defined(_WIN32)
void putOnClipboard(UINT format, const void* data, size_t size) {
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, size);
    std::memcpy(GlobalLock(h), data, size);
    GlobalUnlock(h);
    TEST_ASSERT(SetClipboardData(format, h) != nullptr);
}

void testClipboardPicture() {
    const PrivateClipboard clipboard;
    const auto copy = [](const std::function<void()>& put) {
        TEST_ASSERT(OpenClipboard(nullptr) && EmptyClipboard());
        put();
        CloseClipboard();
    };
    copy([] {});
    TEST_ASSERT(ClipboardManager::getClipboardPicture().empty());
    copy([] { putOnClipboard(CF_UNICODETEXT, L"words", 12); });
    TEST_ASSERT(ClipboardManager::getClipboardPicture().empty());

    const Bytes png = testPng(2, 1, 8, 6, { { 1, 2, 3, 0, 4, 5, 6, 255 } });
    copy([&] { putOnClipboard(CF_UNICODETEXT, L"words", 12); putOnClipboard(RegisterClipboardFormatW(L"PNG"), png.data(), png.size()); });
    const Bytes got = ClipboardManager::getClipboardPicture();
    TEST_ASSERT(got.size() >= png.size() && std::equal(png.begin(), png.end(), got.begin()));

    // Over 31 MB: refused before copying
    {
        Bytes huge(31u * 1024u * 1024u + 64u, 0);
        std::memcpy(huge.data(), png.data(), png.size());
        copy([&] { putOnClipboard(RegisterClipboardFormatW(L"PNG"), huge.data(), huge.size()); });
        TEST_ASSERT(ClipboardManager::getClipboardPicture().empty());
    }

    // A bitmap: 24 bits, from the bottom up, rows filled to four bytes; then one with the see-through byte left at 0, as many programs do
    std::string why;
    Bytes shown, dib(sizeof(BITMAPINFOHEADER));
    BITMAPINFOHEADER head{};
    head.biSize = sizeof(head);
    head.biWidth = 3; head.biHeight = 2; head.biPlanes = 1; head.biBitCount = 24;
    std::memcpy(dib.data(), &head, sizeof(head));
    const Bytes bottom{ 1, 1, 1, 2, 2, 2, 3, 3, 3, 0, 0, 0 }, top{ 10, 20, 30, 40, 50, 60, 70, 80, 90, 0, 0, 0 };
    dib.insert(dib.end(), bottom.begin(), bottom.end());
    dib.insert(dib.end(), top.begin(), top.end());
    copy([&] { putOnClipboard(CF_DIB, dib.data(), dib.size()); });
    ai::AiPicture pic = ai::readPicture(ClipboardManager::getClipboardPicture(), 1568, why, &shown);
    TEST_ASSERT(pic.w == 3 && pic.h == 2 && shown.size() == 24 && near3(&shown[0], 10, 20, 30, 0) && near3(&shown[8], 70, 80, 90, 0) && near3(&shown[12], 1, 1, 1, 0));

    BITMAPV5HEADER v5{};
    v5.bV5Size = sizeof(v5);
    v5.bV5Width = 1; v5.bV5Height = -2; v5.bV5Planes = 1; v5.bV5BitCount = 32;
    v5.bV5Compression = BI_BITFIELDS;
    v5.bV5RedMask = 0xFF0000; v5.bV5GreenMask = 0xFF00; v5.bV5BlueMask = 0xFF;
    v5.bV5CSType = 0x73524742;   // sRGB
    dib.assign(sizeof(v5), 0);
    std::memcpy(dib.data(), &v5, sizeof(v5));
    dib.insert(dib.end(), { 11, 22, 33, 0, 44, 55, 66, 0 });
    copy([&] { putOnClipboard(CF_DIBV5, dib.data(), dib.size()); });
    shown.clear();
    pic = ai::readPicture(ClipboardManager::getClipboardPicture(), 1568, why, &shown);
    TEST_ASSERT(pic.w == 1 && pic.h == 2 && shown.size() == 8 && near3(&shown[0], 11, 22, 33, 0) && near3(&shown[4], 44, 55, 66, 0));
}
#elif defined(__linux__)
void testClipboardPicture() {
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    TEST_ASSERT(ClipboardManager::setClipboardUtf8("words"));
    TEST_ASSERT(ClipboardManager::getClipboardPicture().empty());   // CppDesk's own text is no picture

    // Another app offers a picture; one that is too much for one piece arrives in several (6 MB, as a large screenshot has)
    const Window pw = XCreateSimpleWindow(peer, DefaultRootWindow(peer), 0, 0, 1, 1, 0, 0, 0);
    const Atom clip = XInternAtom(peer, "CLIPBOARD", False), incr = XInternAtom(peer, "INCR", False);
    const Atom types[2] = { XInternAtom(peer, "image/png", False), XInternAtom(peer, "image/jpeg", False) };
    const auto offer = [&](int type, const Bytes& picture) {
        XSetSelectionOwner(peer, clip, pw, CurrentTime);
        XSync(peer, False);
        std::atomic<bool> stop{false};
        std::thread app([&] {
            Window to = 0;
            Atom prop = 0;
            size_t sent = 0;
            while (!stop.load()) {
                if (!XPending(peer)) { std::this_thread::sleep_for(std::chrono::milliseconds(1)); continue; }
                XEvent ev;
                XNextEvent(peer, &ev);
                if (ev.type == PropertyNotify && ev.xproperty.window == to && ev.xproperty.atom == prop && ev.xproperty.state == PropertyDelete) {
                    const size_t n = std::min<size_t>(200000, picture.size() - sent);
                    XChangeProperty(peer, to, prop, types[type], 8, PropModeReplace, picture.data() + sent, static_cast<int>(n));
                    sent += n;
                    if (n == 0) to = 0;
                    XFlush(peer);
                }
                if (ev.type != SelectionRequest) continue;
                const XSelectionRequestEvent& req = ev.xselectionrequest;
                XEvent reply{};
                reply.xselection.type = SelectionNotify;
                reply.xselection.requestor = req.requestor;
                reply.xselection.selection = req.selection;
                reply.xselection.target = req.target;
                reply.xselection.time = req.time;
                if (type >= 0 && req.target == types[type]) {
                    reply.xselection.property = req.property;
                    if (picture.size() < 100000) {
                        XChangeProperty(peer, req.requestor, req.property, req.target, 8, PropModeReplace, picture.data(), static_cast<int>(picture.size()));
                    } else {
                        const long size = static_cast<long>(picture.size());
                        XSelectInput(peer, req.requestor, PropertyChangeMask);
                        XChangeProperty(peer, req.requestor, req.property, incr, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&size), 1);
                        to = req.requestor; prop = req.property; sent = 0;
                    }
                }
                XSendEvent(peer, req.requestor, False, NoEventMask, &reply);
                XFlush(peer);
            }
        });
        const Bytes got = ClipboardManager::getClipboardPicture();
        stop = true;
        app.join();
        return got;
    };
    const Bytes png = testPng(2, 1, 8, 6, { { 1, 2, 3, 0, 4, 5, 6, 255 } });
    TEST_ASSERT(offer(0, png) == png);
    Bytes large(6'000'000);
    for (size_t i = 0; i < large.size(); ++i) large[i] = static_cast<uint8_t>(i * 7 + i / 251);
    TEST_ASSERT(offer(0, large) == large);
    TEST_ASSERT(offer(1, png) == png);         // only a JPEG
    TEST_ASSERT(offer(-1, png).empty());       // something else
    XCloseDisplay(peer);
}

void testWidenLinuxWindow() {
    Display* peer = XOpenDisplay(nullptr);
    if (!peer) {
        std::cout << "  SKIP: no X display\n";
        return;
    }
    IdentityManager id(4391);
    std::error_code ec;
    std::filesystem::remove(id.configFilePath(), ec);
    id.loadOrCreate();
    NetworkEngine net(id);
    {
        CppDeskWindow w(id, net);
        TEST_ASSERT(w.create());
        const Window win = w.nativeWindow(), root = DefaultRootWindow(peer);
        pump(w, 200);
        const auto is = [&](int x, int width) {
            pump(w, 60);
            XWindowAttributes a{};
            int rx = 0, ry = 0;
            Window child = 0;
            XGetWindowAttributes(peer, win, &a);
            XTranslateCoordinates(peer, win, root, 0, 0, &rx, &ry, &child);
            if (rx != x || a.width != width || ry != 70 || a.height != 760) std::cerr << "  window: " << rx << "," << ry << " " << a.width << "x" << a.height << "\n";
            return rx == x && a.width == width && ry == 70 && a.height == 760;
        };
        const auto place = [&](int x, unsigned width) {
            XMoveResizeWindow(peer, win, x, 70, width, 760);
            XSync(peer, False);
            pump(w, 60);
        };
        ui::PlatformShell& shell = w.shell();
        const int by = static_cast<int>(std::lround(384 * shell.dpiScale())), least = static_cast<int>(900 * shell.dpiScale());
        TEST_ASSERT(DisplayWidth(peer, DefaultScreen(peer)) == 1920);
        place(100, 1220);
        TEST_ASSERT(shell.widenWindow(384) && is(100, 1220 + by));
        TEST_ASSERT(!shell.widenWindow(384) && is(100, 1220 + by));            // no room for a second one
        TEST_ASSERT(shell.widenWindow(-384) && is(100, 1220));
        place(600, 1220);
        TEST_ASSERT(shell.widenWindow(384) && is(700 - by, 1220 + by));             // moves left first
        place(316, 1100);                                                 // the person made it smaller meanwhile
        TEST_ASSERT(shell.widenWindow(-384) && is(316, least));             // the least size
        TEST_ASSERT(!shell.widenWindow(-384) && is(316, least));
        TEST_ASSERT(!shell.widenWindow(0) && is(316, least));

        // A panel of the desktop on the right side is kept free
        const Atom area = XInternAtom(peer, "_NET_WORKAREA", False);
        const long room[4] = { 0, 0, 1800, 1080 };
        XChangeProperty(peer, root, area, XA_CARDINAL, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(room), 4);
        place(600, 1200);
        TEST_ASSERT(shell.widenWindow(384) && is(600 - by, 1200 + by));
        XDeleteProperty(peer, root, area);

        const Atom state = XInternAtom(peer, "_NET_WM_STATE", False);
        place(100, 1220);
        for (const char* name : { "_NET_WM_STATE_FULLSCREEN", "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_MAXIMIZED_VERT" }) {
            const Atom on = XInternAtom(peer, name, False);
            XChangeProperty(peer, win, state, XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(&on), 1);
            XSync(peer, False);
            TEST_ASSERT(!shell.widenWindow(384) && !shell.widenWindow(-100) && is(100, 1220));
        }
        XDeleteProperty(peer, win, state);

        // A tiling window manager that does not give the size: false, and nothing has changed
        XSelectInput(peer, root, SubstructureRedirectMask);
        XSync(peer, False);
        TEST_ASSERT(!shell.widenWindow(384) && is(100, 1220));
        XSelectInput(peer, root, NoEventMask);
        XSync(peer, False);
        TEST_ASSERT(shell.widenWindow(384) && is(100, 1220 + by));
        w.close();
    }
    XCloseDisplay(peer);
    std::filesystem::remove(id.configFilePath(), ec);
}
#endif

} // namespace

void testDeskpalWindow() {
    std::cout << "[TEST] Deskpal: the window gets wider, pictures of the person's own...\n";
    testWidened();
    testReadPicture();
    testHiddenParts();
    testFitPictures();
#if defined(_WIN32) || defined(__linux__)
    testClipboardPicture();
#endif
#if defined(__linux__)
    testWidenLinuxWindow();
#endif
}
