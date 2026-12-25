// "Ask AI" in a session and in Help: the picture, the talk, and what may leave the PC.
#include "../src/ai/picture.hpp"
#if defined(_WIN32)
#include <shlwapi.h>
#include <objidl.h>
#include <gdiplus.h>
#endif

namespace {

// The pixels of a PNG as BGRA, read by the system's own reader; empty where a test has none
std::vector<uint8_t> readPng(const std::vector<uint8_t>& png, int& w, int& h) {
    std::vector<uint8_t> out;
#if defined(_WIN32)
    IStream* stream = SHCreateMemStream(png.data(), static_cast<UINT>(png.size()));
    {
        Gdiplus::Bitmap bmp(stream);
        w = static_cast<int>(bmp.GetWidth());
        h = static_cast<int>(bmp.GetHeight());
        Gdiplus::BitmapData d{};
        Gdiplus::Rect all(0, 0, w, h);
        if (bmp.LockBits(&all, Gdiplus::ImageLockModeRead, PixelFormat32bppARGB, &d) == Gdiplus::Ok) {
            for (int y = 0; y < h; ++y) {
                const auto* row = static_cast<const uint8_t*>(d.Scan0) + static_cast<std::ptrdiff_t>(y) * d.Stride;
                out.insert(out.end(), row, row + static_cast<size_t>(w) * 4);
            }
            bmp.UnlockBits(&d);
        }
    }
    stream->Release();
#else
    (void)png;
    w = h = 0;
#endif
    return out;
}

std::vector<uint8_t> flat(int w, int h, uint8_t b, uint8_t g, uint8_t r) {
    std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
    for (size_t i = 0; i < px.size(); i += 4) { px[i] = b; px[i + 1] = g; px[i + 2] = r; px[i + 3] = 0; }
    return px;
}

void testAskPicture() {
    const UiRect whole{ 0.0f, 0.0f, 1.0f, 1.0f };
    // Four fields of colour; the part is the lower right one
    std::vector<uint8_t> px = flat(400, 200, 10, 20, 30);
    for (int y = 100; y < 200; ++y) for (int x = 200; x < 400; ++x) { uint8_t* p = &px[(size_t(y) * 400 + x) * 4]; p[0] = 200; p[1] = 100; p[2] = 50; }
    std::vector<uint8_t> shown;
    ai::AiPicture pic = ai::makePicture(px.data(), 400, 200, { 0.5f, 0.5f, 1.0f, 1.0f }, 2048, &shown);
    TEST_ASSERT(pic.w == 200 && pic.h == 100 && shown.size() == 200u * 100u * 4u && !pic.png.empty());
    bool same = !shown.empty();
    for (size_t i = 0; i < shown.size(); i += 4) same = same && shown[i] == 200 && shown[i + 1] == 100 && shown[i + 2] == 50 && shown[i + 3] == 255;
    TEST_ASSERT(same);   // nothing of the other fields

    // Never made larger; made smaller by the average, not by leaving pixels out
    pic = ai::makePicture(px.data(), 400, 200, whole, 2048);
    TEST_ASSERT(pic.w == 400 && pic.h == 200);
    std::vector<uint8_t> stripes = flat(4000, 1000, 0, 0, 0);
    for (int y = 0; y < 1000; ++y) for (int x = 0; x < 4000; x += 2) std::memset(&stripes[(size_t(y) * 4000 + x) * 4], 255, 3);
    pic = ai::makePicture(stripes.data(), 4000, 1000, whole, 2000, &shown);
    TEST_ASSERT(pic.w == 2000 && pic.h == 500 && !shown.empty() && std::all_of(shown.begin(), shown.end(), [n = 0](uint8_t v) mutable { return ++n % 4 == 0 ? v == 255 : v == 128; }));

    // What is shown is what is sent, and nothing but the picture is in the file
    std::vector<uint8_t> photo(1500u * 900u * 4u);
    std::mt19937 rng(7);
    for (size_t i = 0; i < photo.size(); ++i) photo[i] = static_cast<uint8_t>(rng());
    pic = ai::makePicture(photo.data(), 1500, 900, whole, 1000, &shown);
    TEST_ASSERT(pic.w == 1000 && pic.h == 600);
#if defined(_WIN32)
    int w = 0, h = 0;
    TEST_ASSERT(readPng(pic.png, w, h) == shown && w == pic.w && h == pic.h);
#endif
    std::set<std::string> chunks;
    for (size_t at = 8; at + 12 <= pic.png.size();) {
        chunks.insert(std::string(reinterpret_cast<const char*>(&pic.png[at + 4]), 4));
        at += 12 + ((size_t(pic.png[at]) << 24) | (size_t(pic.png[at + 1]) << 16) | (size_t(pic.png[at + 2]) << 8) | pic.png[at + 3]);
    }
    TEST_ASSERT((chunks == std::set<std::string>{ "IHDR", "IDAT", "IEND" }));

    // Noise as large as it gets still fits what the makers take
    std::vector<uint8_t> noise(2048u * 2048u * 4u);
    for (size_t i = 0; i < noise.size(); ++i) noise[i] = static_cast<uint8_t>(rng());
    pic = ai::makePicture(noise.data(), 2048, 2048, whole, 2048);
    TEST_ASSERT(!pic.png.empty() && pic.png.size() <= 7'000'000 && pic.w < 2048 && pic.w > 900);

    // Broken input: no picture, or the nearest there is
    TEST_ASSERT(ai::makePicture(nullptr, 10, 10, whole, 2048).png.empty() && ai::makePicture(px.data(), 0, 0, whole, 2048).png.empty());
    pic = ai::makePicture(px.data(), 400, 200, { 1.0f, 1.0f, 1.0f, 1.0f }, 2048);
    TEST_ASSERT(pic.w == 1 && pic.h == 1);
    pic = ai::makePicture(px.data(), 400, 200, { -3.0f, -3.0f, 9.0f, 9.0f }, 2048);
    TEST_ASSERT(pic.w == 400 && pic.h == 200);

    TEST_ASSERT(ai::isBlack(flat(400, 200, 0, 0, 0)) && ai::isBlack(flat(400, 200, 12, 12, 12)) && !ai::isBlack(px));
    std::vector<uint8_t> console = flat(1000, 1000, 0, 0, 0);
    for (int i = 0; i < 2000; ++i) console[static_cast<size_t>(i) * 1700 + 2] = 220;
    TEST_ASSERT(!ai::isBlack(console));
}

} // namespace

void testAskAiPanel() {
    std::cout << "[ASK] Ask AI: the picture, the panel in a session, and Ask in Help..." << std::endl;
    testAskPicture();
}
