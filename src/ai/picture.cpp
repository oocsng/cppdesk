#include "picture.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string_view>

#if defined(_WIN32)
#include "../capture/screen_capture.hpp"
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shlwapi.h>
#elif defined(__APPLE__)
#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#else
#include <cairo.h>
#endif

namespace cppdesk::ai {

namespace {

// Claude takes 10 MB of base64 for a picture
constexpr size_t kMaxPng = 7'000'000;

struct Pixels {
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
};

// Every pixel is the average of all it covers: thin letters stay readable, and nothing shows that was not there
Pixels shrink(const uint8_t* bgra, int stride, int x0, int y0, int cw, int ch, int longSide) {
    const double by = std::min(1.0, static_cast<double>(longSide) / std::max(cw, ch));
    Pixels out;
    out.w = std::max(1, static_cast<int>(std::lround(cw * by)));
    out.h = std::max(1, static_cast<int>(std::lround(ch * by)));
    out.bgra.resize(static_cast<size_t>(out.w) * out.h * 4);
    // Output pixel i covers the source span [i*from, (i+1)*from) in units of 1/to pixel
    auto overlap = [](int64_t i, int64_t p, int64_t from, int64_t to) {
        return static_cast<uint64_t>(std::min((i + 1) * from, (p + 1) * to) - std::max(i * from, p * to));
    };
    for (int oy = 0; oy < out.h; ++oy) {
        const int pyLo = static_cast<int>(int64_t(oy) * ch / out.h), pyHi = static_cast<int>((int64_t(oy + 1) * ch - 1) / out.h);
        for (int ox = 0; ox < out.w; ++ox) {
            const int pxLo = static_cast<int>(int64_t(ox) * cw / out.w), pxHi = static_cast<int>((int64_t(ox + 1) * cw - 1) / out.w);
            uint64_t acc[3] = {}, total = 0;
            for (int py = pyLo; py <= pyHi; ++py) {
                const uint64_t wy = overlap(oy, py, ch, out.h);
                const uint8_t* p = bgra + (static_cast<size_t>(y0 + py) * stride + x0 + pxLo) * 4;
                for (int px = pxLo; px <= pxHi; ++px, p += 4) {
                    const uint64_t weight = wy * overlap(ox, px, cw, out.w);
                    for (int c = 0; c < 3; ++c) acc[c] += weight * p[c];
                    total += weight;
                }
            }
            uint8_t* d = &out.bgra[(static_cast<size_t>(oy) * out.w + ox) * 4];
            for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((acc[c] + total / 2) / total);
            d[3] = 255;
        }
    }
    return out;
}

std::vector<uint8_t> systemPng(Pixels& px) {
    std::vector<uint8_t> out;
#if defined(_WIN32)
    TileCodec::initGdiPlus();
    static const CLSID kPng = { 0x557CF406, 0x1A04, 0x11D3, { 0x9A, 0x73, 0x00, 0x00, 0xF8, 0x1E, 0xF3, 0x2E } };
    IStream* stream = SHCreateMemStream(nullptr, 0);
    if (!stream) return out;
    Gdiplus::Bitmap bmp(px.w, px.h, px.w * 4, PixelFormat32bppARGB, px.bgra.data());
    STATSTG stat{};
    if (bmp.Save(stream, &kPng, nullptr) == Gdiplus::Ok && SUCCEEDED(stream->Stat(&stat, STATFLAG_NONAME))) {
        out.resize(static_cast<size_t>(stat.cbSize.QuadPart));
        ULONG got = 0;
        if (FAILED(stream->Seek({}, STREAM_SEEK_SET, nullptr)) || FAILED(stream->Read(out.data(), static_cast<ULONG>(out.size()), &got)) ||
            got != out.size()) out.clear();
    }
    stream->Release();
#elif defined(__APPLE__)
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(px.bgra.data(), static_cast<size_t>(px.w), static_cast<size_t>(px.h), 8, static_cast<size_t>(px.w) * 4, space,
                                             static_cast<uint32_t>(kCGImageAlphaNoneSkipFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Little));
    CGImageRef image = ctx ? CGBitmapContextCreateImage(ctx) : nullptr;
    CFMutableDataRef data = CFDataCreateMutable(kCFAllocatorDefault, 0);
    CGImageDestinationRef dest = CGImageDestinationCreateWithData(data, CFSTR("public.png"), 1, nullptr);
    if (image && dest) {
        CGImageDestinationAddImage(dest, image, nullptr);
        if (CGImageDestinationFinalize(dest)) out.assign(CFDataGetBytePtr(data), CFDataGetBytePtr(data) + CFDataGetLength(data));
    }
    if (dest) CFRelease(dest);
    CFRelease(data);
    if (image) CGImageRelease(image);
    if (ctx) CGContextRelease(ctx);
    CGColorSpaceRelease(space);
#else
    cairo_surface_t* s = cairo_image_surface_create_for_data(px.bgra.data(), CAIRO_FORMAT_RGB24, px.w, px.h, px.w * 4);
    const auto add = [](void* to, const unsigned char* bytes, unsigned int n) {
        auto& v = *static_cast<std::vector<uint8_t>*>(to);
        v.insert(v.end(), bytes, bytes + n);
        return CAIRO_STATUS_SUCCESS;
    };
    if (cairo_surface_write_to_png_stream(s, add, &out) != CAIRO_STATUS_SUCCESS) out.clear();
    cairo_surface_destroy(s);
#endif
    return out;
}

// Only the parts a picture needs: the systems add their own (resolution, colour profile, EXIF)
std::vector<uint8_t> withoutMetadata(const std::vector<uint8_t>& png) {
    if (png.size() < 8) return {};
    std::vector<uint8_t> out(png.begin(), png.begin() + 8);
    for (size_t at = 8; at + 12 <= png.size();) {
        const size_t len = (size_t(png[at]) << 24) | (size_t(png[at + 1]) << 16) | (size_t(png[at + 2]) << 8) | png[at + 3];
        if (len > png.size() - at - 12) return {};
        const std::string_view type(reinterpret_cast<const char*>(&png[at + 4]), 4);
        if (type == "IHDR" || type == "PLTE" || type == "IDAT" || type == "IEND")
            out.insert(out.end(), png.begin() + static_cast<std::ptrdiff_t>(at), png.begin() + static_cast<std::ptrdiff_t>(at + 12 + len));
        at += 12 + len;
    }
    return out;
}

} // namespace

AiPicture makePicture(const uint8_t* bgra, int w, int h, UiRect partNorm, int longSide, std::vector<uint8_t>* shown) {
    if (!bgra || w <= 0 || h <= 0 || longSide <= 0) return {};
    const auto edge = [](float norm, int size) { return std::clamp(norm, 0.0f, 1.0f) * static_cast<float>(size); };
    const int x0 = std::min(w - 1, static_cast<int>(std::floor(edge(partNorm.left, w)))), y0 = std::min(h - 1, static_cast<int>(std::floor(edge(partNorm.top, h))));
    const int x1 = std::max(x0 + 1, static_cast<int>(std::ceil(edge(partNorm.right, w)))), y1 = std::max(y0 + 1, static_cast<int>(std::ceil(edge(partNorm.bottom, h))));
    for (;; longSide = longSide * 3 / 4) {   // a photo as large as the screen hardly packs
        Pixels px = shrink(bgra, w, x0, y0, x1 - x0, y1 - y0, longSide);
        AiPicture out{ withoutMetadata(systemPng(px)), px.w, px.h };
        if (out.png.size() > kMaxPng) continue;
        if (out.png.empty()) return {};
        if (shown) *shown = std::move(px.bgra);
        return out;
    }
}

bool isBlack(const std::vector<uint8_t>& bgra) {
    size_t lit = 0;
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) lit += std::max({ bgra[i], bgra[i + 1], bgra[i + 2] }) > 40;   // a window the privacy cloak hides is 30
    return lit * 2000 < bgra.size() / 4;   // a few words on a black console are something to see
}

} // namespace cppdesk::ai
