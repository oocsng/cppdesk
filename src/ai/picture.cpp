#include "picture.hpp"
#include "../capture/screen_capture.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <new>
#include <string_view>

#if defined(_WIN32)
#include <windows.h>
#include <objidl.h>
#include <gdiplus.h>
#include <shlwapi.h>
#include <wincodec.h>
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
// A picture of the person's own
constexpr size_t kMaxFile = 30u * 1024 * 1024;
constexpr uint32_t kMaxSide = 16384;
constexpr uint64_t kMaxPixels = 50'000'000;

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

// Only the parts a picture needs: the systems add their own (resolution, colour profile, EXIF). Empty when it does not reach its end.
std::vector<uint8_t> withoutMetadata(const std::vector<uint8_t>& png) {
    if (png.size() < 8) return {};
    std::vector<uint8_t> out(png.begin(), png.begin() + 8);
    for (size_t at = 8; at + 12 <= png.size();) {
        const size_t len = (size_t(png[at]) << 24) | (size_t(png[at + 1]) << 16) | (size_t(png[at + 2]) << 8) | png[at + 3];
        if (len > png.size() - at - 12) return {};
        const std::string_view type(reinterpret_cast<const char*>(&png[at + 4]), 4);
        if (type == "IHDR" || type == "PLTE" || type == "tRNS" || type == "IDAT" || type == "IEND")
            out.insert(out.end(), png.begin() + static_cast<std::ptrdiff_t>(at), png.begin() + static_cast<std::ptrdiff_t>(at + 12 + len));
        if (type == "IEND") return out;
        at += 12 + len;
    }
    return {};
}

#if defined(_WIN32)
// See-through parts are on white, as on a page
void ontoWhite(std::vector<uint8_t>& bgra) {
    for (size_t i = 0; i < bgra.size(); i += 4) {
        const unsigned a = bgra[i + 3];
        for (size_t c = i; c < i + 3; ++c) bgra[c] = static_cast<uint8_t>((bgra[c] * a + 255 * (255 - a) + 127) / 255);
    }
}
#endif

// Whether the packed pixels of a PNG (from withoutMetadata) are as many as its header says. Windows and macOS make the missing ones black
// and say nothing. Only the lengths are followed (RFC 1951), nothing is unpacked.
bool holdsAllPixels(const std::vector<uint8_t>& png, uint32_t w, uint32_t h) {
    const unsigned colours = png[25] == 2 ? 3 : png[25] == 4 ? 2 : png[25] == 6 ? 4 : 1;
    const auto packed = [&](uint64_t pw, uint64_t ph) { return pw && ph ? ph * (1 + (pw * colours * png[24] + 7) / 8) : 0; };
    uint64_t missing = 0;
    if (png[28] == 0) missing = packed(w, h);
    else for (const auto& [x, y, dx, dy] : { std::array<uint32_t, 4>{ 0, 0, 8, 8 }, { 4, 0, 8, 8 }, { 0, 4, 4, 8 }, { 2, 0, 4, 4 }, { 0, 2, 2, 4 }, { 1, 0, 2, 2 }, { 0, 1, 1, 2 } })
        missing += packed((uint64_t(w) + dx - 1 - x) / dx, (uint64_t(h) + dy - 1 - y) / dy);

    std::vector<uint8_t> z;
    for (size_t at = 8; at + 12 <= png.size();) {
        const size_t len = static_cast<size_t>(png[at]) << 24 | static_cast<size_t>(png[at + 1]) << 16 | static_cast<size_t>(png[at + 2]) << 8 | png[at + 3];
        if (std::memcmp(&png[at + 4], "IDAT", 4) == 0) z.insert(z.end(), png.begin() + static_cast<std::ptrdiff_t>(at + 8), png.begin() + static_cast<std::ptrdiff_t>(at + 8 + len));
        at += 12 + len;
    }
    size_t bit = 16;   // after the two bytes of zlib
    bool ok = true;
    const auto bits = [&](unsigned n) {
        unsigned v = 0;
        for (unsigned i = 0; i < n; ++i, ++bit) {
            if (bit / 8 >= z.size()) { ok = false; return 0u; }
            v |= (z[bit / 8] >> (bit % 8) & 1u) << i;
        }
        return v;
    };
    struct Codes { std::array<uint16_t, 16> count{}; std::array<uint16_t, 320> symbol{}; };
    const auto codes = [](const uint8_t* lengths, size_t n) {
        Codes c;
        size_t at = 0;
        for (size_t len = 1; len < 16; ++len)
            for (size_t s = 0; s < n; ++s) if (lengths[s] == len) { ++c.count[len]; c.symbol[at++] = static_cast<uint16_t>(s); }
        return c;
    };
    const auto next = [&](const Codes& c) {
        int code = 0, first = 0, index = 0;
        for (size_t len = 1; len < 16 && ok; ++len) {
            code |= static_cast<int>(bits(1));
            const int count = c.count[len];
            if (code - count < first) return static_cast<unsigned>(c.symbol[static_cast<size_t>(index + code - first)]);
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        ok = false;
        return 0u;
    };
    for (bool last = false; ok && !last && missing > 0 && !detail::readStopped();) {
        last = bits(1) != 0;
        const unsigned kind = bits(2);
        if (kind == 0) {
            bit = (bit + 7) / 8 * 8;
            const unsigned len = bits(16);
            bits(16);
            if (len > z.size() - std::min(z.size(), bit / 8)) return false;
            bit += size_t(len) * 8;
            missing -= std::min<uint64_t>(missing, len);
            continue;
        }
        std::array<uint8_t, 320> lengths{};
        unsigned literals = 288, distances = 30;
        if (kind == 1) {
            std::fill_n(lengths.begin(), 288, uint8_t(8));
            std::fill_n(lengths.begin() + 144, 112, uint8_t(9));
            std::fill_n(lengths.begin() + 256, 24, uint8_t(7));
            std::fill_n(lengths.begin() + 288, 30, uint8_t(5));
        } else if (kind == 2) {
            literals = bits(5) + 257;
            distances = bits(5) + 1;
            const unsigned some = bits(4) + 4;
            constexpr uint8_t kOrder[19] = { 16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15 };
            for (unsigned i = 0; i < some; ++i) lengths[kOrder[i]] = static_cast<uint8_t>(bits(3));
            const Codes c = codes(lengths.data(), 19);
            lengths = {};
            for (unsigned i = 0; ok && i < literals + distances;) {
                const unsigned s = next(c);
                if (s < 16) { lengths[i++] = static_cast<uint8_t>(s); continue; }
                if (s == 16 && i == 0) return false;
                const uint8_t again = s == 16 ? lengths[i - 1] : uint8_t(0);
                unsigned times = s == 16 ? 3 + bits(2) : s == 17 ? 3 + bits(3) : 11 + bits(7);
                if (times > literals + distances - i) return false;
                while (times--) lengths[i++] = again;
            }
        } else return false;
        const Codes lit = codes(lengths.data(), literals), dist = codes(lengths.data() + literals, distances);
        while (ok && missing > 0 && !detail::readStopped()) {
            const unsigned s = next(lit);
            if (s == 256) break;
            unsigned len = 1;
            if (s > 256) {
                const unsigned k = s - 257;
                if (k > 28) return false;
                const unsigned extra = k < 8 || k == 28 ? 0 : k / 4 - 1;
                len = (k == 28 ? 258 : k < 8 ? 3 + k : 3 + ((4 + k % 4) << extra)) + bits(extra);
                const unsigned d = next(dist);
                if (d > 29) return false;
                bits(d < 4 ? 0 : d / 2 - 1);
            }
            if (ok) missing -= std::min<uint64_t>(missing, len);
        }
    }
    return missing == 0;
}

// png has w x h pixels by its header; false when the system's reader does not get all of them
bool decodePng(const std::vector<uint8_t>& png, int w, int h, std::vector<uint8_t>& bgra) {
    bool ok = false;
#if defined(_WIN32)
    TileCodec::initGdiPlus();
    IStream* stream = SHCreateMemStream(png.data(), static_cast<UINT>(png.size()));
    if (!stream) return false;
    {
        Gdiplus::Bitmap bmp(stream);
        if (bmp.GetLastStatus() == Gdiplus::Ok && static_cast<int>(bmp.GetWidth()) == w && static_cast<int>(bmp.GetHeight()) == h) {
            bgra.resize(static_cast<size_t>(w) * h * 4);
            Gdiplus::Rect all(0, 0, w, h);
            Gdiplus::BitmapData to{};
            to.Width = static_cast<UINT>(w);
            to.Height = static_cast<UINT>(h);
            to.Stride = w * 4;
            to.PixelFormat = PixelFormat32bppARGB;
            to.Scan0 = bgra.data();
            ok = bmp.LockBits(&all, Gdiplus::ImageLockModeRead | Gdiplus::ImageLockModeUserInputBuf, PixelFormat32bppARGB, &to) == Gdiplus::Ok;
            if (ok) bmp.UnlockBits(&to);
        }
    }
    stream->Release();
    if (ok) ontoWhite(bgra);
#elif defined(__APPLE__)
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, png.data(), static_cast<CFIndex>(png.size()));
    CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    if (image && static_cast<int>(CGImageGetWidth(image)) == w && static_cast<int>(CGImageGetHeight(image)) == h &&
        CGImageSourceGetStatusAtIndex(source, 0) == kCGImageStatusComplete) {
        bgra.assign(static_cast<size_t>(w) * h * 4, 255);   // white
        CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
        CGContextRef ctx = CGBitmapContextCreate(bgra.data(), static_cast<size_t>(w), static_cast<size_t>(h), 8, static_cast<size_t>(w) * 4, space,
                                                 static_cast<uint32_t>(kCGImageAlphaNoneSkipFirst) | static_cast<uint32_t>(kCGBitmapByteOrder32Little));
        if (ctx) {
            CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
            CGContextRelease(ctx);
            ok = true;
        }
        CGColorSpaceRelease(space);
    }
    if (image) CGImageRelease(image);
    if (source) CFRelease(source);
    CFRelease(data);
#else
    struct From { const std::vector<uint8_t>& png; size_t at; } from{ png, 0 };
    cairo_surface_t* read = cairo_image_surface_create_from_png_stream([](void* f, unsigned char* to, unsigned int n) {
        auto& in = *static_cast<From*>(f);
        if (n > in.png.size() - in.at) return CAIRO_STATUS_READ_ERROR;
        std::memcpy(to, in.png.data() + in.at, n);
        in.at += n;
        return CAIRO_STATUS_SUCCESS;
    }, &from);
    if (cairo_surface_status(read) == CAIRO_STATUS_SUCCESS && cairo_image_surface_get_width(read) == w && cairo_image_surface_get_height(read) == h) {
        bgra.resize(static_cast<size_t>(w) * h * 4);
        cairo_surface_t* s = cairo_image_surface_create_for_data(bgra.data(), CAIRO_FORMAT_RGB24, w, h, w * 4);
        cairo_t* cr = cairo_create(s);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_paint(cr);
        cairo_set_source_surface(cr, read, 0, 0);
        cairo_paint(cr);
        ok = cairo_status(cr) == CAIRO_STATUS_SUCCESS;
        cairo_destroy(cr);
        cairo_surface_destroy(s);
    }
    cairo_surface_destroy(read);
#endif
    return ok;
}

enum class Kind : uint8_t { None, Png, Jpeg, Gif, Bmp, Webp };

Kind kindOf(const std::vector<uint8_t>& file) {
    const auto at = [&](size_t from, std::string_view mark) {
        return file.size() >= from + mark.size() && std::memcmp(file.data() + from, mark.data(), mark.size()) == 0;
    };
    if (at(0, "\x89PNG\r\n\x1A\n")) return Kind::Png;
    if (at(0, "\xFF\xD8\xFF")) return Kind::Jpeg;
    if (at(0, "GIF87a") || at(0, "GIF89a")) return Kind::Gif;
    if (at(0, "RIFF") && at(8, "WEBP")) return Kind::Webp;
    // "BM" alone could begin a text: the two reserved fields are zero, and the header after them has one of the known lengths
    if (at(0, "BM") && at(6, std::string_view("\0\0\0\0", 4)) && file.size() >= 18 && (file[14] == 12 || file[14] == 40 || file[14] == 52 || file[14] == 56 || file[14] == 108 || file[14] == 124)) return Kind::Bmp;
    return Kind::None;
}

// The first picture of a GIF, BMP or WebP file, with what the system has. Its size is looked at before memory is taken for it.
// Null when it worked, else the words for people.
const char* decodeOther(const std::vector<uint8_t>& file, Pixels& out) {
    constexpr const char* kBroken = "This picture cannot be read.";
    constexpr const char* kNoReader = "This kind of picture cannot be read on this system. PNG and JPEG work.";
    const auto tooLarge = [](uint64_t w, uint64_t h) { return w > kMaxSide || h > kMaxSide || w * h > kMaxPixels; };
#if defined(_WIN32)
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const char* why = kBroken;
    IWICImagingFactory* factory = nullptr;
    IStream* stream = SHCreateMemStream(file.data(), static_cast<UINT>(file.size()));
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* bgra = nullptr;
    if (stream && SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)))) {
        const HRESULT made = factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder);
        UINT w = 0, h = 0;
        if (made == WINCODEC_ERR_COMPONENTNOTFOUND && kindOf(file) == Kind::Webp) why = kNoReader;   // a Windows without the codec
        else if (SUCCEEDED(made) && SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(frame->GetSize(&w, &h)) && w > 0 && h > 0) {
            if (tooLarge(w, h)) why = "This picture is too large.";
            else if (SUCCEEDED(factory->CreateFormatConverter(&bgra)) &&
                     SUCCEEDED(bgra->Initialize(frame, GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom))) {
                out.w = static_cast<int>(w);
                out.h = static_cast<int>(h);
                out.bgra.resize(static_cast<size_t>(w) * h * 4);
                if (SUCCEEDED(bgra->CopyPixels(nullptr, w * 4, static_cast<UINT>(out.bgra.size()), out.bgra.data()))) {
                    ontoWhite(out.bgra);
                    why = nullptr;
                }
            }
        }
    } else {
        why = kNoReader;
    }
    for (IUnknown* part : { static_cast<IUnknown*>(bgra), static_cast<IUnknown*>(frame), static_cast<IUnknown*>(decoder), static_cast<IUnknown*>(factory) }) if (part) part->Release();
    if (stream) stream->Release();
    if (SUCCEEDED(com)) CoUninitialize();
    return why;
#elif defined(__APPLE__)
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, file.data(), static_cast<CFIndex>(file.size()));
    CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
    CGImageRef image = source ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    const size_t w = image ? CGImageGetWidth(image) : 0, h = image ? CGImageGetHeight(image) : 0;
    if (image) CGImageRelease(image);
    if (source) CFRelease(source);
    CFRelease(data);
    if (w == 0 || h == 0) return kindOf(file) == Kind::Webp ? kNoReader : kBroken;
    if (tooLarge(w, h)) return "This picture is too large.";
    out.w = static_cast<int>(w);
    out.h = static_cast<int>(h);
    return decodePng(file, out.w, out.h, out.bgra) ? nullptr : kBroken;   // ImageIO takes each of them
#else
    (void)file, (void)out, (void)tooLarge, (void)kBroken;
    return kNoReader;
#endif
}

// The orientation in an EXIF block (a small TIFF file), 1 to 8; 1 when it does not say
int orientationIn(const uint8_t* tiff, size_t size) {
    if (size < 8 || (tiff[0] != 'I' && tiff[0] != 'M')) return 1;
    const bool big = tiff[0] == 'M';
    const auto u16 = [&](size_t at) { return static_cast<uint32_t>(big ? tiff[at] << 8 | tiff[at + 1] : tiff[at + 1] << 8 | tiff[at]); };
    const auto u32 = [&](size_t at) { return big ? u16(at) << 16 | u16(at + 2) : u16(at + 2) << 16 | u16(at); };
    size_t at = u32(4);
    if (at > size - 2) return 1;
    size_t entries = u16(at);
    for (at += 2; entries > 0 && at + 12 <= size; --entries, at += 12) {
        if (u16(at) != 0x0112) continue;
        const uint32_t o = u16(at + 8);
        return o >= 1 && o <= 8 ? static_cast<int>(o) : 1;
    }
    return 1;
}

// ends: its end mark is there, so the file was not cut off
int jpegOrientation(const std::vector<uint8_t>& file, bool& ends) {
    int orientation = 0;   // the first EXIF block counts: some programs put another one behind the camera's
    ends = false;
    for (size_t at = 2; at + 4 <= file.size() && file[at] == 0xFF;) {
        const uint8_t marker = file[at + 1];
        if (marker == 0xFF) { ++at; continue; }
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) { at += 2; continue; }
        if (marker == 0xDA) {   // the pixels: from here on FF D9 is nothing but the end
            constexpr uint8_t kEnd[] = { 0xFF, 0xD9 };
            ends = std::search(file.begin() + static_cast<std::ptrdiff_t>(at), file.end(), std::begin(kEnd), std::end(kEnd)) != file.end();
            break;
        }
        const size_t len = static_cast<size_t>(file[at + 2]) << 8 | file[at + 3];
        if (len < 2 || len > file.size() - at - 2) break;
        if (marker == 0xE1 && orientation == 0 && len > 8 && std::memcmp(&file[at + 4], "Exif\0", 6) == 0) orientation = orientationIn(&file[at + 10], len - 8);
        at += 2 + len;
    }
    return std::max(orientation, 1);
}

// Turned upright by its EXIF orientation
Pixels upright(Pixels px, int orientation) {
    if (orientation == 1) return px;
    const bool turned = orientation >= 5;
    Pixels out;
    out.w = turned ? px.h : px.w;
    out.h = turned ? px.w : px.h;
    out.bgra.resize(px.bgra.size());
    const bool fromRight = orientation == 2 || orientation == 3 || orientation == 7 || orientation == 8;
    const bool fromBottom = orientation == 3 || orientation == 4 || orientation == 6 || orientation == 7;
    for (int y = 0; y < out.h; ++y) {
        for (int x = 0; x < out.w; ++x) {
            const int col = turned ? y : x, row = turned ? x : y;
            const size_t sx = static_cast<size_t>(fromRight ? px.w - 1 - col : col), sy = static_cast<size_t>(fromBottom ? px.h - 1 - row : row);
            std::memcpy(&out.bgra[(static_cast<size_t>(y) * out.w + x) * 4], &px.bgra[(sy * px.w + sx) * 4], 4);
        }
    }
    return out;
}

} // namespace

AiPicture makePicture(const uint8_t* bgra, int w, int h, UiRect partNorm, int longSide, std::vector<uint8_t>* shown, const std::vector<UiRect>& hidden) {
    if (!bgra || w <= 0 || h <= 0 || longSide <= 0) return {};
    const auto edge = [](float norm, int size) { return std::clamp(norm, 0.0f, 1.0f) * static_cast<float>(size); };
    const int x0 = std::min(w - 1, static_cast<int>(std::floor(edge(partNorm.left, w)))), y0 = std::min(h - 1, static_cast<int>(std::floor(edge(partNorm.top, h))));
    const int x1 = std::max(x0 + 1, static_cast<int>(std::ceil(edge(partNorm.right, w)))), y1 = std::max(y0 + 1, static_cast<int>(std::ceil(edge(partNorm.bottom, h))));
    for (;; longSide = longSide * 3 / 4) {   // a photo as large as the screen hardly packs
        Pixels px = shrink(bgra, w, x0, y0, x1 - x0, y1 - y0, longSide);
        for (const UiRect& box : hidden) {   // after shrinking, and every pixel it only touches as well: nothing of it is mixed in at an edge
            const auto line = [](double norm, int size, int from, int span, int to) { return std::clamp((norm * size - from) * to / span, 0.0, static_cast<double>(to)); };
            const int left = static_cast<int>(std::floor(line(std::min(box.left, box.right), w, x0, x1 - x0, px.w)));
            const int right = static_cast<int>(std::ceil(line(std::max(box.left, box.right), w, x0, x1 - x0, px.w)));
            const int top = static_cast<int>(std::floor(line(std::min(box.top, box.bottom), h, y0, y1 - y0, px.h)));
            const int bottom = static_cast<int>(std::ceil(line(std::max(box.top, box.bottom), h, y0, y1 - y0, px.h)));
            for (int y = top; y < bottom; ++y)
                for (int x = left; x < right; ++x) std::memcpy(&px.bgra[(static_cast<size_t>(y) * px.w + x) * 4], kHiddenBgr, 3);
        }
        AiPicture out{ withoutMetadata(systemPng(px)), px.w, px.h };
        if (out.png.size() > kMaxPng) continue;
        if (out.png.empty()) return {};
        if (shown) *shown = std::move(px.bgra);
        return out;
    }
}

std::vector<uint8_t> smaller(const std::vector<uint8_t>& shown, int w, int h, int longSide, int& outW, int& outH) {
    Pixels px;
    if (!shown.empty()) px = shrink(shown.data(), w, 0, 0, w, h, longSide);
    outW = px.w;
    outH = px.h;
    return std::move(px.bgra);
}

std::vector<uint8_t> glance(const uint8_t* bgra, int w, int h, int longSide, int& outW, int& outH) {
    const double by = std::min(1.0, static_cast<double>(longSide) / std::max(w, h));
    outW = std::max(1, static_cast<int>(std::lround(w * by)));
    outH = std::max(1, static_cast<int>(std::lround(h * by)));
    std::vector<uint8_t> out(static_cast<size_t>(outW) * outH * 4);
    uint8_t* d = out.data();
    for (int oy = 0; oy < outH; ++oy) {
        const int top = oy * h / outH, ch = (oy + 1) * h / outH - top, ny = std::min(2, ch);
        for (int ox = 0; ox < outW; ++ox, d += 4) {
            const int left = ox * w / outW, cw = (ox + 1) * w / outW - left, nx = std::min(2, cw);
            uint32_t sum[3] = {};
            for (int j = 0; j < ny; ++j) {
                const uint8_t* row = bgra + static_cast<size_t>(top + (2 * j + 1) * ch / (2 * ny)) * w * 4;
                for (int i = 0; i < nx; ++i) {
                    const uint8_t* p = row + static_cast<size_t>(left + (2 * i + 1) * cw / (2 * nx)) * 4;
                    for (int c = 0; c < 3; ++c) sum[c] += p[c];
                }
            }
            for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((sum[c] + nx * ny / 2) / (nx * ny));
            d[3] = 255;
        }
    }
    return out;
}

bool looksLikePicture(const std::vector<uint8_t>& file) { return kindOf(file) != Kind::None; }

AiPicture readPicture(const std::vector<uint8_t>& file, int longSide, std::string& why, std::vector<uint8_t>* shown) {
    const Kind kind = kindOf(file);
    const bool png = kind == Kind::Png;
    const auto refuse = [&](const char* words) { why = words; return AiPicture{}; };
    if (kind == Kind::None) return refuse("This is not a PNG or JPEG picture.");
    if (file.size() > kMaxFile) return refuse("This picture is too large.");
    constexpr const char* kBroken = "This picture cannot be read.";
    const auto made = [&](Pixels px) {
        AiPicture out = makePicture(px.bgra.data(), px.w, px.h, { 0.0f, 0.0f, 1.0f, 1.0f }, longSide, shown);
        return out.png.empty() ? refuse(kBroken) : out;
    };
    if (!png && kind != Kind::Jpeg) {
        try {
            Pixels all;
            if (const char* bad = decodeOther(file, all)) return refuse(bad);
            return made(shrink(all.bgra.data(), all.w, 0, 0, all.w, all.h, longSide));
        } catch (const std::bad_alloc&) {
            return refuse("This picture is too large.");
        }
    }

    // The size it says it has, before any memory is taken for it
    uint32_t w = 0, h = 0;
    if (png) {
        if (file.size() < 33 || std::memcmp(&file[8], "\0\0\0\rIHDR", 8) != 0) return refuse(kBroken);
        const auto u32 = [&](size_t at) { return uint32_t(file[at]) << 24 | uint32_t(file[at + 1]) << 16 | uint32_t(file[at + 2]) << 8 | file[at + 3]; };
        w = u32(16);
        h = u32(20);
    } else if (int jw = 0, jh = 0; TileCodec::jpegDimensions(file.data(), file.size(), jw, jh)) {
        w = static_cast<uint32_t>(jw);
        h = static_cast<uint32_t>(jh);
    }
    if (w == 0 || h == 0) return refuse(kBroken);
    if (w > kMaxSide || h > kMaxSide || uint64_t(w) * h > kMaxPixels) return refuse("This picture is too large.");

    try {
        int orientation = 1, iw = static_cast<int>(w), ih = static_cast<int>(h);
        std::vector<uint8_t> all;
        if (png) {
            const std::vector<uint8_t> plain = withoutMetadata(file);
            if (plain.empty() || !holdsAllPixels(plain, w, h) || !decodePng(plain, iw, ih, all)) return refuse(kBroken);
        } else {
            bool ends = false;
            orientation = jpegOrientation(file, ends);
            if (!ends || !TileCodec::decodeJpeg(file.data(), file.size(), all, iw, ih, true)) return refuse(kBroken);
        }
        Pixels px = shrink(all.data(), iw, 0, 0, iw, ih, longSide);
        all = {};
        return made(upright(std::move(px), orientation));
    } catch (const std::bad_alloc&) {   // up to 200 MB for the pixels: a PC that is short of memory may not have them
        return refuse("This picture is too large.");
    }
}

bool isBlack(const std::vector<uint8_t>& bgra) {
    size_t lit = 0;
    for (size_t i = 0; i + 3 < bgra.size(); i += 4) lit += std::max({ bgra[i], bgra[i + 1], bgra[i + 2] }) > 40;   // a window the privacy cloak hides is 30
    return lit * 2000 < bgra.size() / 4;   // a few words on a black console are something to see
}

bool fitPictures(std::optional<AiPicture>& screen, std::vector<AiPicture>& own, size_t maxBytes) {
    auto total = [&] {
        size_t n = screen ? screen->png.size() : 0;
        for (const AiPicture& p : own) n += p.png.size();
        return n;
    };
    auto shrinkOne = [](AiPicture& p) -> bool {
        const int side = std::max(p.w, p.h);
        if (side <= kMinShrinkSide || p.png.empty()) return false;
        const int nextSide = std::max(kMinShrinkSide, side * 3 / 4);
        if (nextSide >= side) return false;
        std::vector<uint8_t> bgra;
        if (!decodePng(p.png, p.w, p.h, bgra)) return false;
        AiPicture smaller = makePicture(bgra.data(), p.w, p.h, { 0.0f, 0.0f, 1.0f, 1.0f }, nextSide);
        if (smaller.png.empty()) return false;
        p = std::move(smaller);
        return true;
    };
    while (total() > maxBytes) {
        AiPicture* best = nullptr;
        for (AiPicture& p : own) {
            if (std::max(p.w, p.h) > kMinShrinkSide && (!best || p.png.size() > best->png.size())) best = &p;
        }
        if (best) {
            if (!shrinkOne(*best)) break;
            continue;
        }
        if (screen && std::max(screen->w, screen->h) > kMinShrinkSide) {
            if (!shrinkOne(*screen)) break;
            continue;
        }
        break;
    }
    return total() <= maxBytes;
}

} // namespace cppdesk::ai
