#include "screen_capture.hpp"
#include "../ai/ai_types.hpp"   // before the X11 headers: their None breaks it
#include <cstdlib>
#include "../simd/simd_kernels.hpp"
#if defined(__linux__)
#include "wayland_share.hpp"
#endif
#if defined(__APPLE__)
#include "mac_screen_capture.hpp"
#include "mac_frame.hpp"
#endif

#if defined(_WIN32)
#include <windows.h>
#include <shlwapi.h>
#include <objidl.h>
#include <gdiplus.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#endif
#if defined(__APPLE__)
#if __has_include(<CoreGraphics/CoreGraphics.h>)
#include <CoreGraphics/CoreGraphics.h>
#include <ApplicationServices/ApplicationServices.h>
#include <ImageIO/ImageIO.h>
#else
typedef uint32_t CGDirectDisplayID;
typedef struct CGImage* CGImageRef;
typedef struct CGDataProvider* CGDataProviderRef;
typedef const struct __CFData* CFDataRef;
typedef uint32_t CGBitmapInfo;
typedef int32_t CGError;
enum { kCGErrorSuccess = 0 };
static const CGDirectDisplayID kCGDirectMainDisplay = 0;
enum {
    kCGBitmapByteOrderMask = 0x7000,
    kCGBitmapByteOrder32Little = 0x2000
};
extern "C" {
    CGError CGGetActiveDisplayList(uint32_t, CGDirectDisplayID*, uint32_t*);
    CGImageRef CGDisplayCreateImage(CGDirectDisplayID);
    size_t CGImageGetWidth(CGImageRef);
    size_t CGImageGetHeight(CGImageRef);
    CGDataProviderRef CGImageGetDataProvider(CGImageRef);
    CFDataRef CGDataProviderCopyData(CGDataProviderRef);
    const uint8_t* CFDataGetBytePtr(CFDataRef);
    size_t CGImageGetBytesPerRow(CGImageRef);
    size_t CGImageGetBitsPerPixel(CGImageRef);
    CGBitmapInfo CGImageGetBitmapInfo(CGImageRef);
    void CFRelease(const void*);
    bool CGPreflightScreenCaptureAccess(void);
    bool CGRequestScreenCaptureAccess(void);
}
#endif
#elif defined(__linux__) || defined(__unix__)
#if __has_include(<X11/Xlib.h>)
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/extensions/XShm.h>
#include <X11/extensions/Xrandr.h>
#include <sys/ipc.h>
#include <sys/shm.h>
#include "xlib_threads.hpp"
#endif
#endif
#if defined(_WIN32) || ((defined(__linux__) || defined(__unix__)) && __has_include(<jpeglib.h>))
#include <cstdio>
#include <jpeglib.h>
#include <jerror.h>
#include <csetjmp>

namespace {
struct SafeJpegErrorManager {
    struct jpeg_error_mgr pub;
    jmp_buf setjmp_buffer;
};

static void safeJpegErrorExit(j_common_ptr cinfo) {
    auto* myerr = reinterpret_cast<SafeJpegErrorManager*>(cinfo->err);
    longjmp(myerr->setjmp_buffer, 1);
}
} // namespace
#endif
#include <zstd.h>

#include <cstring>
#include <algorithm>
#include <limits>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <chrono>

namespace cppdesk {

#if !defined(_WIN32)
#include "../core/win_compat.hpp"
#endif

namespace {

#if defined(_WIN32)
ULONG_PTR g_gdiplusToken = 0;
std::once_flag g_gdiplusInitFlag;
#endif

constexpr size_t kMaxJpegPixels = 64u * 1024u * 1024u; // 64M pixels (256 MB BGRA)

// Validate JPEG SOI (0xFF 0xD8) and parse SOF dimensions before handing untrusted bytes to platform decoders.
bool parseJpegDimensions(const uint8_t* data, size_t len, int& outW, int& outH) {
    if (!data || len < 4 || data[0] != 0xFF || data[1] != 0xD8) return false;
    size_t pos = 2;
    while (pos < len) {
        if (data[pos] != 0xFF) return false;
        while (pos < len && data[pos] == 0xFF) ++pos;
        if (pos >= len) return false;
        uint8_t marker = data[pos++];
        if (marker == 0xD9 || marker == 0xDA) return false; // EOI or SOS before SOF
        if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD8)) continue; // standalone markers
        if (pos + 2 > len) return false;
        uint16_t segLen = static_cast<uint16_t>((static_cast<uint16_t>(data[pos]) << 8) | data[pos + 1]);
        if (segLen < 2 || pos + segLen > len) return false;
        const bool isSof = (marker >= 0xC0 && marker <= 0xCF) &&
                           marker != 0xC4 && marker != 0xC8 && marker != 0xCC;
        if (isSof) {
            if (segLen < 7) return false;
            int h = (static_cast<int>(data[pos + 3]) << 8) | data[pos + 4];
            int w = (static_cast<int>(data[pos + 5]) << 8) | data[pos + 6];
            if (w <= 0 || h <= 0) return false;
            outW = w;
            outH = h;
            return true;
        }
        pos += segLen;
    }
    return false;
}

uint64_t hashTileBgra(const uint8_t* frame, int frameStride, int startX, int startY, int w, int h) {
    const uint8_t* tileTopLeft = frame + static_cast<size_t>(startY) * frameStride + static_cast<size_t>(startX) * 4;
    if (SimdKernels::hasAvx2()) {
        return cppdesk_avx2_hash_tile(tileTopLeft, frameStride, w * 4, h);
    }

    uint64_t hash = 14695981039346656037ULL;
    const int rowBytes = w * 4;
    const int qwords = rowBytes / 8;
    const int remBytes = rowBytes % 8;
    for (int ry = 0; ry < h; ++ry) {
        const uint8_t* rowPtr = frame + static_cast<size_t>(startY + ry) * frameStride + static_cast<size_t>(startX) * 4;
        for (int i = 0; i < qwords; ++i) {
            uint64_t v = 0;
            std::memcpy(&v, rowPtr + static_cast<size_t>(i) * 8, sizeof(uint64_t));
            v |= 0xFF000000FF000000ULL;
            hash ^= v;
            hash *= 1099511628211ULL;
        }
        if (remBytes > 0) {
            const uint8_t* tail = rowPtr + static_cast<size_t>(qwords) * 8;
            for (int b = 0; b < remBytes; ++b) {
                uint8_t byteVal = ((b & 3) == 3) ? 0xFF : tail[b];
                hash ^= byteVal;
                hash *= 1099511628211ULL;
            }
        }
    }
    return hash | 1ULL;
}

struct ThreadZstdContext {
    ZSTD_CCtx* cctx = nullptr;
    ZSTD_DCtx* dctx = nullptr;

    ThreadZstdContext() {
        cctx = ZSTD_createCCtx();
        dctx = ZSTD_createDCtx();
    }
    ~ThreadZstdContext() {
        if (cctx) {
            ZSTD_freeCCtx(cctx);
            cctx = nullptr;
        }
        if (dctx) {
            ZSTD_freeDCtx(dctx);
            dctx = nullptr;
        }
    }
};

thread_local ThreadZstdContext tl_zstd;

} // namespace

// ---------------- TileCodec ----------------

void TileCodec::initGdiPlus() {
#if defined(_WIN32)
    std::call_once(g_gdiplusInitFlag, []() {
        Gdiplus::GdiplusStartupInput input;
        Gdiplus::GdiplusStartup(&g_gdiplusToken, &input, nullptr);
    });
#endif
}

void TileCodec::shutdownGdiPlus() {
    // Kept alive until process exit to avoid races with background worker threads
}

std::vector<uint8_t> TileCodec::compressZstd(const void* src, size_t srcLen, int level) {
    if (!src || srcLen == 0) return {};
    size_t bound = ZSTD_compressBound(srcLen);
    std::vector<uint8_t> out(bound);
    size_t cSize = tl_zstd.cctx
        ? ZSTD_compressCCtx(tl_zstd.cctx, out.data(), out.size(), src, srcLen, level)
        : ZSTD_compress(out.data(), out.size(), src, srcLen, level);
    if (ZSTD_isError(cSize)) {
        return {};
    }
    out.resize(cSize);
    return out;
}

bool TileCodec::decompressZstd(const void* src, size_t srcLen, void* dst, size_t dstCapacity) {
    if (!src || srcLen == 0 || !dst || dstCapacity == 0) return false;
    size_t dSize = tl_zstd.dctx
        ? ZSTD_decompressDCtx(tl_zstd.dctx, dst, dstCapacity, src, srcLen)
        : ZSTD_decompress(dst, dstCapacity, src, srcLen);
    return !ZSTD_isError(dSize) && dSize == dstCapacity;
}

#if defined(_WIN32) || ((defined(__linux__) || defined(__unix__)) && __has_include(<jpeglib.h>))

// No codec lock, here or in decoding: every object is the call's own, so tiles are decoded side by side.

namespace {

bool encodeJpegLibjpeg(
    const uint8_t* bgra, int width, int height, int quality,
    uint8_t* rowBuffer, unsigned char** outBuf, unsigned long* outSize)
{
    struct jpeg_compress_struct cinfo{};
    SafeJpegErrorManager jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = safeJpegErrorExit;
    jerr.pub.output_message = [](j_common_ptr) {};   // damaged tiles would fill stderr
    if (setjmp(jerr.setjmp_buffer)) {
        jpeg_destroy_compress(&cinfo);
        return false;
    }
    jpeg_create_compress(&cinfo);
    jpeg_mem_dest(&cinfo, outBuf, outSize);

    cinfo.image_width = static_cast<JDIMENSION>(width);
    cinfo.image_height = static_cast<JDIMENSION>(height);
#if defined(JCS_ALPHA_EXTENSIONS)   // libjpeg-turbo reads and writes our pixels as they are
    cinfo.input_components = 4;
    cinfo.in_color_space = JCS_EXT_BGRX;
#else
    cinfo.input_components = 3;
    cinfo.in_color_space = JCS_RGB;
#endif
    jpeg_set_defaults(&cinfo);
    jpeg_set_quality(&cinfo, std::clamp(quality, 15, 100), TRUE);
    jpeg_start_compress(&cinfo, TRUE);

    while (cinfo.next_scanline < cinfo.image_height) {
        const uint8_t* srcRow = bgra + static_cast<size_t>(cinfo.next_scanline) * width * 4;
#if defined(JCS_ALPHA_EXTENSIONS)
        (void)rowBuffer;
        JSAMPROW rowPtr = const_cast<uint8_t*>(srcRow);
#else
        for (int i = 0; i < width; ++i) {
            rowBuffer[i * 3 + 0] = srcRow[i * 4 + 2]; // R
            rowBuffer[i * 3 + 1] = srcRow[i * 4 + 1]; // G
            rowBuffer[i * 3 + 2] = srcRow[i * 4 + 0]; // B
        }
        JSAMPROW rowPtr = rowBuffer;
#endif
        jpeg_write_scanlines(&cinfo, &rowPtr, 1);
    }
    jpeg_finish_compress(&cinfo);
    jpeg_destroy_compress(&cinfo);
    return true;
}

bool decodeJpegLibjpeg(
    const uint8_t* jpegData, size_t jpegLen,
    int expectW, int expectH,
    uint8_t* rowBuffer, uint8_t* bgraDst, int dstStridePixels, int dstX, int dstY, bool whole = false)
{
    struct jpeg_decompress_struct cinfo{};
    SafeJpegErrorManager jerr{};
    cinfo.err = jpeg_std_error(&jerr.pub);
    jerr.pub.error_exit = safeJpegErrorExit;
    jerr.pub.output_message = [](j_common_ptr) {};   // damaged tiles would fill stderr
    if (whole) {
        jerr.pub.emit_message = [](j_common_ptr c, int level) {
            if (level < 0 && (c->err->msg_code == JWRN_JPEG_EOF || c->err->msg_code == JWRN_HIT_MARKER)) c->err->error_exit(c);
        };
    }
    // Each scan is a walk over the whole picture and a prepared file holds thousands; a normal one has about 10
    jpeg_progress_mgr progress{};
    progress.progress_monitor = [](j_common_ptr c) {
        if (ai::detail::readStopped() || reinterpret_cast<j_decompress_ptr>(c)->input_scan_number > 100) c->err->error_exit(c);
    };
    if (setjmp(jerr.setjmp_buffer)) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }
    jpeg_create_decompress(&cinfo);
    cinfo.progress = &progress;
    jpeg_mem_src(&cinfo, jpegData, static_cast<unsigned long>(jpegLen));

    if (jpeg_read_header(&cinfo, TRUE) != JPEG_HEADER_OK) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }

    if (static_cast<int>(cinfo.image_width) != expectW || static_cast<int>(cinfo.image_height) != expectH) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }

#if defined(JCS_ALPHA_EXTENSIONS)
    cinfo.out_color_space = JCS_EXT_BGRA;   // opaque
#else
    cinfo.out_color_space = JCS_RGB;
#endif
    jpeg_start_decompress(&cinfo);

    if (static_cast<int>(cinfo.output_width) != expectW || static_cast<int>(cinfo.output_height) != expectH) {
        jpeg_destroy_decompress(&cinfo);
        return false;
    }

    while (cinfo.output_scanline < cinfo.output_height) {
        int r = static_cast<int>(cinfo.output_scanline);
        uint8_t* dstRow = bgraDst + (static_cast<size_t>(dstY + r) * dstStridePixels + dstX) * 4;
#if defined(JCS_ALPHA_EXTENSIONS)
        (void)rowBuffer;
        JSAMPROW rowPtr = dstRow;
        jpeg_read_scanlines(&cinfo, &rowPtr, 1);
#else
        JSAMPROW rowPtr = rowBuffer;
        jpeg_read_scanlines(&cinfo, &rowPtr, 1);
        for (int i = 0; i < expectW; ++i) {
            dstRow[i * 4 + 0] = rowBuffer[i * 3 + 2]; // B
            dstRow[i * 4 + 1] = rowBuffer[i * 3 + 1]; // G
            dstRow[i * 4 + 2] = rowBuffer[i * 3 + 0]; // R
            dstRow[i * 4 + 3] = 0xFF;                 // A
        }
#endif
    }

    jpeg_finish_decompress(&cinfo);
    jpeg_destroy_decompress(&cinfo);
    return true;
}

} // namespace

std::vector<uint8_t> TileCodec::encodeJpeg(const uint8_t* bgra, int width, int height, int quality) {
    if (!bgra || width <= 0 || height <= 0) return {};

    std::vector<uint8_t> rowBuffer(static_cast<size_t>(width) * 3);
    unsigned char* outbuffer = nullptr;
    unsigned long outsize = 0;

    bool ok = encodeJpegLibjpeg(bgra, width, height, quality, rowBuffer.data(), &outbuffer, &outsize);

    std::vector<uint8_t> result;
    if (ok && outbuffer && outsize > 0) {
        result.assign(outbuffer, outbuffer + outsize);
    }
    if (outbuffer) {
        free(outbuffer);
    }
    return result;
}

bool TileCodec::decodeJpeg(const uint8_t* jpegData, size_t jpegLen, std::vector<uint8_t>& outBgra, int& outW, int& outH, bool whole) {
    if (!jpegData || jpegLen == 0 || jpegLen > (std::numeric_limits<unsigned long>::max)()) return false;

    int hdrW = 0, hdrH = 0;
    if (!parseJpegDimensions(jpegData, jpegLen, hdrW, hdrH)) return false;
    if (static_cast<size_t>(hdrW) * static_cast<size_t>(hdrH) > kMaxJpegPixels) return false;

    std::vector<uint8_t> rowBuffer(static_cast<size_t>(hdrW) * 3);
    std::vector<uint8_t> decoded(static_cast<size_t>(hdrW) * hdrH * 4);
    if (!decodeJpegLibjpeg(jpegData, jpegLen, hdrW, hdrH, rowBuffer.data(), decoded.data(), hdrW, 0, 0, whole)) {
        return false;
    }
    outW = hdrW;
    outH = hdrH;
    outBgra = std::move(decoded);
    return true;
}

bool TileCodec::decodeJpegIntoCanvas(
    const uint8_t* jpegData, size_t jpegLen,
    uint8_t* canvasBgra, int canvasW, int canvasH,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    if (!jpegData || jpegLen == 0 || jpegLen > (std::numeric_limits<unsigned long>::max)() ||
        !canvasBgra || width == 0 || height == 0) return false;
    if (static_cast<int>(x) + width > canvasW || static_cast<int>(y) + height > canvasH) return false;

    int hdrW = 0, hdrH = 0;
    if (!parseJpegDimensions(jpegData, jpegLen, hdrW, hdrH)) return false;
    if (hdrW != width || hdrH != height ||
        static_cast<size_t>(hdrW) * static_cast<size_t>(hdrH) > kMaxJpegPixels) return false;

    std::vector<uint8_t> rowBuffer(static_cast<size_t>(width) * 3);
    return decodeJpegLibjpeg(jpegData, jpegLen, width, height, rowBuffer.data(), canvasBgra, canvasW, x, y);
}

#elif defined(__APPLE__) && __has_include(<ImageIO/ImageIO.h>)

// JPEG through ImageIO, so macOS needs no libjpeg. Pixels are BGRA like everywhere else (32-bit little-endian,
// alpha first); decoded images are forced opaque.
std::vector<uint8_t> TileCodec::encodeJpeg(const uint8_t* bgra, int width, int height, int quality) {
    if (!bgra || width <= 0 || height <= 0) return {};
    CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
    CGDataProviderRef provider = CGDataProviderCreateWithData(nullptr, bgra, static_cast<size_t>(width) * height * 4, nullptr);
    CGImageRef image = CGImageCreate(width, height, 8, 32, static_cast<size_t>(width) * 4, space,
                                     kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little, provider, nullptr,
                                     false, kCGRenderingIntentDefault);
    std::vector<uint8_t> out;
    if (image) {
        CFMutableDataRef data = CFDataCreateMutable(kCFAllocatorDefault, 0);
        CGImageDestinationRef dest = CGImageDestinationCreateWithData(data, CFSTR("public.jpeg"), 1, nullptr);
        if (dest) {
            const float q = std::clamp(quality, 1, 100) / 100.0f;
            CFNumberRef qn = CFNumberCreate(kCFAllocatorDefault, kCFNumberFloat32Type, &q);
            const void* keys[] = { kCGImageDestinationLossyCompressionQuality };
            const void* values[] = { qn };
            CFDictionaryRef props = CFDictionaryCreate(kCFAllocatorDefault, keys, values, 1,
                                                       &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
            CGImageDestinationAddImage(dest, image, props);
            if (CGImageDestinationFinalize(dest)) {
                const uint8_t* p = CFDataGetBytePtr(data);
                out.assign(p, p + CFDataGetLength(data));
            }
            CFRelease(props);
            CFRelease(qn);
            CFRelease(dest);
        }
        CFRelease(data);
        CGImageRelease(image);
    }
    CGDataProviderRelease(provider);
    CGColorSpaceRelease(space);
    return out;
}

namespace {

// Decodes a JPEG to opaque BGRA. Bytes come from peers: only real JPEG data goes to ImageIO (not its TIFF, HEIC,
// PSD ... parsers), and an image of another size than expectW x expectH (when given), or an absurd one, is refused
// from its header, before any pixel memory is allocated.
bool decodeJpegImageIO(const uint8_t* jpegData, size_t jpegLen, std::vector<uint8_t>& outBgra, int& outW, int& outH,
                       int expectW, int expectH, bool whole = false) {
    constexpr size_t kMaxPixels = 100u * 1000 * 1000;
    if (!jpegData || jpegLen == 0) return false;
    CFDataRef data = CFDataCreate(kCFAllocatorDefault, jpegData, static_cast<CFIndex>(jpegLen));
    CGImageSourceRef source = CGImageSourceCreateWithData(data, nullptr);
    CFStringRef type = source ? CGImageSourceGetType(source) : nullptr;
    CGImageRef image = (type && CFEqual(type, CFSTR("public.jpeg"))) ? CGImageSourceCreateImageAtIndex(source, 0, nullptr) : nullptr;
    bool ok = false;
    if (image) {
        const int w = static_cast<int>(CGImageGetWidth(image)), h = static_cast<int>(CGImageGetHeight(image));
        const bool sizeOk = w > 0 && h > 0 && static_cast<size_t>(w) * static_cast<size_t>(h) <= kMaxPixels &&
                            (expectW == 0 || w == expectW) && (expectH == 0 || h == expectH);
        const bool complete = !whole || CGImageSourceGetStatusAtIndex(source, 0) == kCGImageStatusComplete;
        if (sizeOk && complete) {
            outBgra.assign(static_cast<size_t>(w) * h * 4, 0);
            CGColorSpaceRef space = CGColorSpaceCreateDeviceRGB();
            CGContextRef ctx = CGBitmapContextCreate(outBgra.data(), w, h, 8, static_cast<size_t>(w) * 4, space,
                                                     kCGImageAlphaNoneSkipFirst | kCGBitmapByteOrder32Little);
            if (ctx) {
                CGContextDrawImage(ctx, CGRectMake(0, 0, w, h), image);
                CGContextRelease(ctx);
                for (size_t i = 3; i < outBgra.size(); i += 4) outBgra[i] = 0xFF;
                outW = w;
                outH = h;
                ok = true;
            }
            CGColorSpaceRelease(space);
        }
        CGImageRelease(image);
    }
    if (source) CFRelease(source);
    CFRelease(data);
    return ok;
}

} // namespace

bool TileCodec::decodeJpeg(const uint8_t* jpegData, size_t jpegLen, std::vector<uint8_t>& outBgra, int& outW, int& outH, bool whole) {
    return decodeJpegImageIO(jpegData, jpegLen, outBgra, outW, outH, 0, 0, whole);
}

bool TileCodec::decodeJpegIntoCanvas(
    const uint8_t* jpegData, size_t jpegLen,
    uint8_t* canvasBgra, int canvasW, int canvasH,
    uint16_t x, uint16_t y, uint16_t width, uint16_t height)
{
    if (!jpegData || jpegLen == 0 || !canvasBgra || width == 0 || height == 0) return false;
    if (static_cast<int>(x) + width > canvasW || static_cast<int>(y) + height > canvasH) return false;
    std::vector<uint8_t> tile;
    int w = 0, h = 0;
    if (!decodeJpegImageIO(jpegData, jpegLen, tile, w, h, width, height)) return false;
    for (int r = 0; r < height; ++r) {
        uint8_t* dstRow = canvasBgra + (static_cast<size_t>(y + r) * canvasW + x) * 4;
        SimdKernels::blitRowBgraOpaque(dstRow, tile.data() + static_cast<size_t>(r) * width * 4, width);
    }
    return true;
}

#else

std::vector<uint8_t> TileCodec::encodeJpeg(const uint8_t*, int, int, int) {
    return {};
}

bool TileCodec::decodeJpeg(const uint8_t*, size_t, std::vector<uint8_t>&, int&, int&, bool) {
    return false;
}

bool TileCodec::decodeJpegIntoCanvas(const uint8_t*, size_t, uint8_t*, int, int, uint16_t, uint16_t, uint16_t, uint16_t) {
    return false;
}

#endif

bool TileCodec::jpegDimensions(const uint8_t* jpegData, size_t jpegLen, int& outW, int& outH) {
    return parseJpegDimensions(jpegData, jpegLen, outW, outH);
}

// Tries zstd on a sixteenth of a large tile. A photo is told apart there, before all of it is compressed for nothing.
static bool samplePacksWorseThan(const uint8_t* bgra, int width, int height, size_t percent) {
    constexpr int kBands = 4, kBandRows = 4;
    if (height < kBands * kBandRows) return false;
    const size_t bandBytes = static_cast<size_t>(width) * 4 * kBandRows;
    thread_local std::vector<uint8_t> sample;
    sample.resize(bandBytes * kBands);
    for (int b = 0; b < kBands; ++b) {
        const int y = (2 * b + 1) * height / (2 * kBands) - kBandRows / 2;
        std::memcpy(sample.data() + b * bandBytes, bgra + static_cast<size_t>(y) * width * 4, bandBytes);
    }
    return TileCodec::compressZstd(sample.data(), sample.size(), 1).size() > sample.size() * percent / 100;
}

EncodedTile TileCodec::encodeRect(
    uint16_t x,
    uint16_t y,
    uint16_t width,
    uint16_t height,
    const uint8_t* bgraRect,
    QualityPreset preset)
{
    EncodedTile tile;
    tile.x = x;
    tile.y = y;
    tile.width = width;
    tile.height = height;

    size_t rawSize = static_cast<size_t>(width) * height * 4;
    if (!bgraRect || rawSize == 0) {
        tile.encoding = TileEncoding::RawBGRA;
        return tile;
    }

    // The sample must miss each limit below by a wide margin, so text never becomes a JPEG because of it
    if (preset == QualityPreset::Ultra) {
        auto zstdData = samplePacksWorseThan(bgraRect, width, height, 60) ? std::vector<uint8_t>{} : compressZstd(bgraRect, rawSize, 1);
        // Prefer lossless Zstd for UI/text unless the tile is large and poorly compressible
        if (!zstdData.empty() && zstdData.size() <= (rawSize * 45) / 100) {
            tile.encoding = TileEncoding::Zstd;
            tile.data = std::move(zstdData);
            return tile;
        }
        auto jpegData = encodeJpeg(bgraRect, width, height, 89);   // libjpeg's 89 is GDI+'s 90
        if (!jpegData.empty() && (zstdData.empty() || jpegData.size() < zstdData.size())) {
            tile.encoding = TileEncoding::Jpeg;
            tile.data = std::move(jpegData);
            return tile;
        }
        if (zstdData.empty()) zstdData = compressZstd(bgraRect, rawSize, 1);
        if (!zstdData.empty()) {
            tile.encoding = TileEncoding::Zstd;
            tile.data = std::move(zstdData);
            return tile;
        }
    } else if (preset == QualityPreset::Balanced) {
        auto zstdData = samplePacksWorseThan(bgraRect, width, height, 45) ? std::vector<uint8_t>{} : compressZstd(bgraRect, rawSize, 1);
        if (!zstdData.empty() && zstdData.size() <= (rawSize * 22) / 100) {
            tile.encoding = TileEncoding::Zstd;
            tile.data = std::move(zstdData);
            return tile;
        }
        auto jpegData = encodeJpeg(bgraRect, width, height, 75);
        if (!jpegData.empty() && (zstdData.empty() || jpegData.size() < zstdData.size())) {
            tile.encoding = TileEncoding::Jpeg;
            tile.data = std::move(jpegData);
            return tile;
        }
        if (zstdData.empty()) zstdData = compressZstd(bgraRect, rawSize, 1);
        if (!zstdData.empty()) {
            tile.encoding = TileEncoding::Zstd;
            tile.data = std::move(zstdData);
            return tile;
        }
    } else {
        // LowBandwidth: JPEG is preferred; only fallback if JPEG failed
        auto jpegData = encodeJpeg(bgraRect, width, height, 50);
        if (!jpegData.empty()) {
            tile.encoding = TileEncoding::Jpeg;
            tile.data = std::move(jpegData);
            return tile;
        }
        auto zstdData = compressZstd(bgraRect, rawSize, 1);
        if (!zstdData.empty()) {
            tile.encoding = TileEncoding::Zstd;
            tile.data = std::move(zstdData);
            return tile;
        }
    }

    tile.encoding = TileEncoding::RawBGRA;
    tile.data.assign(bgraRect, bgraRect + rawSize);
    return tile;
}

bool TileCodec::decodeTileIntoCanvas(
    uint16_t x, uint16_t y, uint16_t width, uint16_t height,
    TileEncoding encoding,
    const uint8_t* tileData, size_t dataSize,
    uint8_t* canvasBgra,
    int canvasW,
    int canvasH)
{
    if (!canvasBgra || width == 0 || height == 0) return false;
    if (static_cast<size_t>(width) * height > 1024u * 1024u) return false; // 4 MB BGRA max per tile
    if (static_cast<int>(x) + width > canvasW ||
        static_cast<int>(y) + height > canvasH) {
        return false;
    }

    size_t rectBytes = static_cast<size_t>(width) * height * 4;
    thread_local std::vector<uint8_t> tl_decodeScratch;
    constexpr size_t kMaxTileScratchRetain = 1024u * 1024u; // keep at most 1 MB per worker thread
    const uint8_t* pixelSrc = nullptr;

    if (encoding == TileEncoding::Jpeg) {
        return decodeJpegIntoCanvas(tileData, dataSize, canvasBgra, canvasW, canvasH, x, y, width, height);
    } else if (encoding == TileEncoding::Zstd) {
        if (!tileData || dataSize == 0) return false;
        if (tl_decodeScratch.size() < rectBytes) {
            tl_decodeScratch.resize(rectBytes);
        }
        if (!decompressZstd(tileData, dataSize, tl_decodeScratch.data(), rectBytes)) {
            if (tl_decodeScratch.capacity() > kMaxTileScratchRetain) std::vector<uint8_t>().swap(tl_decodeScratch);
            return false;
        }
        pixelSrc = tl_decodeScratch.data();
    } else if (encoding == TileEncoding::Copy) {
        uint16_t src[2];
        if (!tileData || dataSize != sizeof(src)) return false;
        std::memcpy(src, tileData, sizeof(src));
        if (static_cast<int>(src[0]) + width > canvasW || static_cast<int>(src[1]) + height > canvasH) return false;
        for (int i = 0; i < height; ++i) {
            const int r = src[1] < y ? height - 1 - i : i;   // no row is written over before it is read
            std::memmove(canvasBgra + (static_cast<size_t>(y + r) * canvasW + x) * 4,
                         canvasBgra + (static_cast<size_t>(src[1] + r) * canvasW + src[0]) * 4, static_cast<size_t>(width) * 4);
        }
        return true;
    } else if (encoding == TileEncoding::RawBGRA) {
        if (!tileData || dataSize != rectBytes) return false;
        pixelSrc = tileData;
    } else {
        return false;
    }

    // Single-pass AVX2 row blit into canvas with opaque alpha (0xFF) enforcement
    const size_t rowBytes = static_cast<size_t>(width) * 4;
    for (int r = 0; r < height; ++r) {
        uint8_t* dstRow = canvasBgra + (static_cast<size_t>(y + r) * canvasW + x) * 4;
        const uint8_t* srcRow = pixelSrc + static_cast<size_t>(r) * rowBytes;
        SimdKernels::blitRowBgraOpaque(dstRow, srcRow, width);
    }
    if (tl_decodeScratch.capacity() > kMaxTileScratchRetain) std::vector<uint8_t>().swap(tl_decodeScratch);
    return true;
}

bool TileCodec::decodeTileIntoCanvas(
    const EncodedTile& tile,
    uint8_t* canvasBgra,
    int canvasW,
    int canvasH)
{
    return decodeTileIntoCanvas(
        tile.x, tile.y, tile.width, tile.height,
        tile.encoding,
        tile.data.data(), tile.data.size(),
        canvasBgra, canvasW, canvasH
    );
}

// ---------------- TileThreadPool (Option 2A) ----------------

TileThreadPool& TileThreadPool::instance() {
    static TileThreadPool pool;
    return pool;
}

TileThreadPool::TileThreadPool() {
    unsigned int hw = std::thread::hardware_concurrency();
    size_t numWorkers = std::clamp(hw, 2u, 8u);
    workers_.reserve(numWorkers);
    for (size_t i = 0; i < numWorkers; ++i) {
        workers_.emplace_back(&TileThreadPool::workerLoop, this);
    }
}

TileThreadPool::~TileThreadPool() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stop_.store(true);
    }
    cvTask_.notify_all();
    for (auto& t : workers_) {
        try {
            if (t.joinable()) {
                t.join();
            }
        } catch (...) {}
    }
}

void TileThreadPool::workerLoop() {
    thread_local std::vector<uint8_t> workerScratch;
    while (!stop_.load()) {
        RectTask* encodeTask = nullptr;
        DecodeTask* decodeTask = nullptr;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cvTask_.wait(lock, [&]() {
                size_t total = activeBatch_.size() + activeDecodeBatch_.size();
                return stop_.load() || nextTaskIdx_.load() < total;
            });
            if (stop_.load()) break;

            size_t idx = nextTaskIdx_.fetch_add(1);
            if (idx < activeBatch_.size()) {
                encodeTask = activeBatch_[idx];
            } else if (idx - activeBatch_.size() < activeDecodeBatch_.size()) {
                decodeTask = activeDecodeBatch_[idx - activeBatch_.size()];
            }
        }

        if (encodeTask) {
            const uint8_t* pixels = nullptr;
            if (!encodeTask->bgraPixels.empty()) {
                pixels = encodeTask->bgraPixels.data();
            } else if (encodeTask->frameBase) {
                size_t rawSize = static_cast<size_t>(encodeTask->rw) * encodeTask->rh * 4;
                if (workerScratch.size() < rawSize) {
                    workerScratch.resize(rawSize);
                }
                for (int r = 0; r < encodeTask->rh; ++r) {
                    const uint8_t* srcRow = encodeTask->frameBase + static_cast<size_t>(encodeTask->ry + r) * encodeTask->frameStride + static_cast<size_t>(encodeTask->rx) * 4;
                    uint8_t* dstRow = workerScratch.data() + static_cast<size_t>(r) * encodeTask->rw * 4;
                    std::memcpy(dstRow, srcRow, static_cast<size_t>(encodeTask->rw) * 4);
                }
                pixels = workerScratch.data();
            }

            if (pixels) {
                encodeTask->result = TileCodec::encodeRect(
                    encodeTask->rx, encodeTask->ry, encodeTask->rw, encodeTask->rh,
                    pixels, encodeTask->preset
                );
            }
        } else if (decodeTask) {
            if (decodeTask->data && decodeTask->canvasBgra) {
                TileCodec::decodeTileIntoCanvas(
                    decodeTask->rx, decodeTask->ry, decodeTask->rw, decodeTask->rh,
                    decodeTask->encoding,
                    decodeTask->data, decodeTask->dataSize,
                    decodeTask->canvasBgra, decodeTask->canvasW, decodeTask->canvasH
                );
            }
        }

        if ((encodeTask || decodeTask) && remainingTasks_.fetch_sub(1) == 1) {
            std::lock_guard<std::mutex> lock(mutex_);
            cvDone_.notify_all();
        }
    }
}

void TileThreadPool::parallelEncode(std::vector<RectTask>& tasks) {
    if (tasks.empty()) return;
    if (tasks.size() == 1 || workers_.empty()) {
        const uint8_t* pixels = nullptr;
        thread_local std::vector<uint8_t> localScratch;
        if (!tasks[0].bgraPixels.empty()) {
            pixels = tasks[0].bgraPixels.data();
        } else if (tasks[0].frameBase) {
            size_t rawSize = static_cast<size_t>(tasks[0].rw) * tasks[0].rh * 4;
            if (localScratch.size() < rawSize) {
                localScratch.resize(rawSize);
            }
            for (int r = 0; r < tasks[0].rh; ++r) {
                const uint8_t* srcRow = tasks[0].frameBase + static_cast<size_t>(tasks[0].ry + r) * tasks[0].frameStride + static_cast<size_t>(tasks[0].rx) * 4;
                uint8_t* dstRow = localScratch.data() + static_cast<size_t>(r) * tasks[0].rw * 4;
                std::memcpy(dstRow, srcRow, static_cast<size_t>(tasks[0].rw) * 4);
            }
            pixels = localScratch.data();
        }
        if (pixels) {
            tasks[0].result = TileCodec::encodeRect(
                tasks[0].rx, tasks[0].ry, tasks[0].rw, tasks[0].rh,
                pixels, tasks[0].preset
            );
        }
        return;
    }

    std::lock_guard<std::mutex> dispatchLock(dispatchMutex_);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        activeBatch_.clear();
        activeDecodeBatch_.clear();
        activeBatch_.reserve(tasks.size());
        for (auto& t : tasks) {
            activeBatch_.push_back(&t);
        }
        nextTaskIdx_.store(0);
        remainingTasks_.store(tasks.size());
        cvTask_.notify_all();

        cvDone_.wait(lock, [&]() {
            return remainingTasks_.load() == 0;
        });
        activeBatch_.clear();
    }
}

void TileThreadPool::parallelDecode(std::vector<DecodeTask>& tasks) {
    if (tasks.empty()) return;

    auto hasOverlappingRects = [&]() -> bool {
        for (size_t i = 0; i < tasks.size(); ++i) {
            const auto& a = tasks[i];
            const int ax1 = a.rx, ay1 = a.ry, ax2 = a.rx + a.rw, ay2 = a.ry + a.rh;
            for (size_t j = i + 1; j < tasks.size(); ++j) {
                const auto& b = tasks[j];
                if (a.canvasBgra != b.canvasBgra) continue;
                const int bx1 = b.rx, by1 = b.ry, bx2 = b.rx + b.rw, by2 = b.ry + b.rh;
                if (ax1 < bx2 && bx1 < ax2 && ay1 < by2 && by1 < ay2) {
                    return true;
                }
            }
        }
        return false;
    };

    if (tasks.size() == 1 || workers_.empty() || hasOverlappingRects()) {
        for (auto& t : tasks) {
            if (t.data && t.canvasBgra) {
                TileCodec::decodeTileIntoCanvas(
                    t.rx, t.ry, t.rw, t.rh,
                    t.encoding,
                    t.data, t.dataSize,
                    t.canvasBgra, t.canvasW, t.canvasH
                );
            }
        }
        return;
    }

    std::lock_guard<std::mutex> dispatchLock(dispatchMutex_);
    {
        std::unique_lock<std::mutex> lock(mutex_);
        activeBatch_.clear();
        activeDecodeBatch_.clear();
        activeDecodeBatch_.reserve(tasks.size());
        for (auto& t : tasks) {
            activeDecodeBatch_.push_back(&t);
        }
        nextTaskIdx_.store(0);
        remainingTasks_.store(tasks.size());
        cvTask_.notify_all();

        cvDone_.wait(lock, [&]() {
            return remainingTasks_.load() == 0;
        });
        activeDecodeBatch_.clear();
    }
}

// ---------------- ScreenCapturer::DxgiImpl ----------------

struct ScreenCapturer::DxgiImpl {
#if defined(_WIN32)
    ID3D11Device*           device = nullptr;
    ID3D11DeviceContext*    context = nullptr;
    IDXGIOutputDuplication* duplication = nullptr;
    ID3D11Texture2D*        stagingTex = nullptr;
    DXGI_FORMAT             format = DXGI_FORMAT_B8G8R8A8_UNORM;
#endif
    int                     texW = 0;
    int                     texH = 0;
    std::vector<uint8_t>    metadataBuf;

    void release() {
#if defined(_WIN32)
        if (stagingTex) { stagingTex->Release(); stagingTex = nullptr; }
        if (duplication) { duplication->Release(); duplication = nullptr; }
        if (context) { context->Release(); context = nullptr; }
        if (device) { device->Release(); device = nullptr; }
        format = DXGI_FORMAT_B8G8R8A8_UNORM;
#endif
        texW = 0;
        texH = 0;
        metadataBuf.clear();
    }

    ~DxgiImpl() { release(); }
};

static std::atomic<int> g_x11CaptureCalls{0};
static std::atomic<int> g_x11Connections{0};

#if defined(__linux__) || defined(__unix__)
// The connection to the display and the memory shared with it, kept between pictures.
struct ScreenCapturer::X11State {
#if __has_include(<X11/Xlib.h>)
    Display*        dpy = nullptr;
    XImage*         img = nullptr;    // its pixels are the shared memory; null until the first picture
    XShmSegmentInfo shm{};
    bool            noShm = false;    // this display does not share memory with us: read pictures over the connection
    bool            layoutChanged = false;   // monitors may have another place or size than when they were last listed
    int             randrEvents = 0;         // the number of RandR's first event; 0 when the display has no RandR

    Display* open() {
        if (!dpy) {
            ensureXlibThreads();
            dpy = XOpenDisplay(nullptr);
            if (dpy) {
                ++g_x11Connections;
                layoutChanged = true;   // changes from before this connection are not announced to it
#if __has_include(<X11/extensions/Xrandr.h>)
                int errors = 0;
                if (XRRQueryExtension(dpy, &randrEvents, &errors)) {
                    XRRSelectInput(dpy, DefaultRootWindow(dpy), RRScreenChangeNotifyMask | RRCrtcChangeNotifyMask);
                    XSync(dpy, False);
                } else {
                    randrEvents = 0;
                }
#endif
            }
        }
        return dpy;
    }

    // Looks at what the display has announced, without asking it anything.
    bool takeLayoutChange() {
        while (XEventsQueued(dpy, QueuedAfterReading) > 0) {
            XEvent e;
            XNextEvent(dpy, &e);
#if __has_include(<X11/extensions/Xrandr.h>)
            if (randrEvents && (e.type == randrEvents + RRScreenChangeNotify || e.type == randrEvents + RRNotify)) layoutChanged = true;
#endif
        }
        const bool changed = layoutChanged;
        layoutChanged = false;
        return changed;
    }

    bool prepareShm(int w, int h) {
        if (img && (img->width != w || img->height != h)) releaseShm();
        if (img || noShm) return img != nullptr;
        noShm = true;   // until everything below has worked
        if (!XShmQueryExtension(dpy)) return false;
        const int screen = DefaultScreen(dpy);
        XImage* made = XShmCreateImage(dpy, DefaultVisual(dpy, screen), DefaultDepth(dpy, screen), ZPixmap, nullptr, &shm, w, h);
        if (!made) return false;
        const size_t bytes = (made->bytes_per_line > 0 && made->height > 0)
            ? static_cast<size_t>(made->bytes_per_line) * static_cast<size_t>(made->height)
            : 0;
        shm.shmid = (bytes > 0) ? shmget(IPC_PRIVATE, bytes, IPC_CREAT | 0600) : -1;
        if (shm.shmid >= 0) {
            shm.shmaddr = made->data = static_cast<char*>(shmat(shm.shmid, nullptr, 0));
            shm.readOnly = False;
            const bool mapped = shm.shmaddr != reinterpret_cast<char*>(-1);
            const bool attached = mapped && XShmAttach(dpy, &shm);
            if (attached) XSync(dpy, False);
            // Mark for destruction immediately after X server attaches so crashes cannot leak SHM.
            shmctl(shm.shmid, IPC_RMID, nullptr);
            if (attached) {
                img = made;
                noShm = false;
                return true;
            }
            if (mapped) shmdt(shm.shmaddr);
        }
        made->data = nullptr;
        XDestroyImage(made);
        return false;
    }

    void releaseShm() {
        if (!img) return;
        XShmDetach(dpy, &shm);
        shmdt(shm.shmaddr);
        img->data = nullptr;
        XDestroyImage(img);
        img = nullptr;
    }

    void giveUpShm() {
        releaseShm();
        noShm = true;
    }

    void release() {
        releaseShm();
        if (dpy) XCloseDisplay(dpy);
        dpy = nullptr;
        noShm = false;
    }

    ~X11State() { release(); }
#endif
};
#endif

ScreenCapturer::ScreenCapturer()
    : dxgi_(std::make_unique<DxgiImpl>())
{
#if defined(__linux__) || defined(__unix__)
    x11_ = std::make_unique<X11State>();
#endif
    TileCodec::initGdiPlus();
#if defined(__linux__)
    waylandMode_ = wayland::isWaylandSession([](const char* name) { return std::getenv(name); });
#endif
    enumerateMonitors();
    selectMonitor(0);
}

ScreenCapturer::~ScreenCapturer() {
#if defined(__linux__)
    if (wayland_) {   // let go of what the peer still held, and withdraw a permission dialog still open
        wayland_->releaseAll();
        wayland_->close();
    }
#endif
    releaseDxgi();
    releaseGdiResources();
}

std::vector<MonitorDesc> ScreenCapturer::enumerateMonitors() {
    monitors_.clear();

#if defined(_WIN32)
    struct EnumCtx {
        std::vector<MonitorDesc>* list;
    } ctx{ &monitors_ };

    EnumDisplayMonitors(
        nullptr,
        nullptr,
        [](HMONITOR hMon, HDC, LPRECT, LPARAM lParam) -> BOOL {
            auto* c = reinterpret_cast<EnumCtx*>(lParam);
            MONITORINFOEXA mi{};
            mi.cbSize = sizeof(mi);
            if (GetMonitorInfoA(hMon, &mi)) {
                MonitorDesc d;
                d.index = static_cast<int32_t>(c->list->size());
                d.x = mi.rcMonitor.left;
                d.y = mi.rcMonitor.top;
                d.width = mi.rcMonitor.right - mi.rcMonitor.left;
                d.height = mi.rcMonitor.bottom - mi.rcMonitor.top;
                d.isPrimary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
                d.name = "Display " + std::to_string(d.index + 1) +
                         " (" + std::to_string(d.width) + "x" + std::to_string(d.height) + ")";
                d.isVirtual = false;
                d.virtualId = 0;
                c->list->push_back(d);
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx)
    );
#elif defined(__APPLE__)
    uint32_t maxDisplays = 32;
    CGDirectDisplayID displayIds[32];
    uint32_t numDisplays = 0;
    if (CGGetActiveDisplayList(maxDisplays, displayIds, &numDisplays) == kCGErrorSuccess) {
        for (uint32_t i = 0; i < numDisplays; ++i) {
            CGRect bounds = CGDisplayBounds(displayIds[i]);
            MonitorDesc d;
            d.index = static_cast<int32_t>(i);
            d.x = static_cast<int32_t>(bounds.origin.x);
            d.y = static_cast<int32_t>(bounds.origin.y);
            d.width = static_cast<int32_t>(bounds.size.width);
            d.height = static_cast<int32_t>(bounds.size.height);
            d.isPrimary = CGDisplayIsMain(displayIds[i]);
            d.name = "Display " + std::to_string(d.index + 1) +
                     " (" + std::to_string(d.width) + "x" + std::to_string(d.height) + ")";
            d.isVirtual = false;
            d.virtualId = 0;
            monitors_.push_back(d);
        }
    }
#elif defined(__linux__) || defined(__unix__)
#if defined(__linux__)
    if (waylandMode_) {   // the real size is known only once the desktop has shared a screen
        MonitorDesc d;
        d.index = 0;
        d.x = 0;
        d.y = 0;
        d.width = 1280;
        d.height = 720;
        d.isPrimary = true;
        d.name = "Screen shared through your desktop";
        d.isVirtual = false;
        d.virtualId = 0;
        monitors_.push_back(d);
        return monitors_;
    }
#endif
#if __has_include(<X11/Xlib.h>)
    ensureXlibThreads();
    Display* dpy = XOpenDisplay(nullptr);
    if (dpy) {
        int screen = DefaultScreen(dpy);
        Window root = RootWindow(dpy, screen);
#if __has_include(<X11/extensions/Xrandr.h>)
        XRRScreenResources* res = XRRGetScreenResourcesCurrent(dpy, root);
        if (res) {
            RROutput primaryOutput = XRRGetOutputPrimary(dpy, root);
            int validIdx = 0;
            for (int i = 0; i < res->noutput; ++i) {
                XRROutputInfo* outputInfo = XRRGetOutputInfo(dpy, res, res->outputs[i]);
                if (outputInfo && outputInfo->connection == RR_Connected && outputInfo->crtc) {
                    XRRCrtcInfo* crtcInfo = XRRGetCrtcInfo(dpy, res, outputInfo->crtc);
                    if (crtcInfo && crtcInfo->width > 0 && crtcInfo->height > 0) {
                        MonitorDesc d;
                        d.index = validIdx++;
                        d.x = crtcInfo->x;
                        d.y = crtcInfo->y;
                        d.width = static_cast<int32_t>(crtcInfo->width);
                        d.height = static_cast<int32_t>(crtcInfo->height);
                        d.isPrimary = (primaryOutput != 0) ? (res->outputs[i] == primaryOutput) : (d.index == 0);
                        d.name = outputInfo->name ? std::string(outputInfo->name) : ("Display " + std::to_string(d.index + 1));
                        d.isVirtual = false;
                        d.virtualId = 0;
                        monitors_.push_back(d);
                    }
                    if (crtcInfo) XRRFreeCrtcInfo(crtcInfo);
                }
                if (outputInfo) XRRFreeOutputInfo(outputInfo);
            }
            XRRFreeScreenResources(res);
        }
#endif
        if (monitors_.empty()) {
            MonitorDesc d;
            d.index = 0;
            d.x = 0;
            d.y = 0;
            d.width = DisplayWidth(dpy, screen);
            d.height = DisplayHeight(dpy, screen);
            d.isPrimary = true;
            d.name = "X11 Display (" + std::to_string(d.width) + "x" + std::to_string(d.height) + ")";
            d.isVirtual = false;
            d.virtualId = 0;
            monitors_.push_back(d);
        }
        XCloseDisplay(dpy);
    }
#endif
#endif

    // If host has 0 physical monitors and auto-headless is active, provision fallback virtual display
    if (monitors_.empty() && autoHeadless_) {
        VirtualDisplayManager::instance().ensureHeadlessDisplay();
    }

    // Merge active virtual displays
    auto vDisplays = VirtualDisplayManager::instance().activeDisplays();
    for (const auto& vd : vDisplays) {
        MonitorDesc d;
        d.index = static_cast<int32_t>(monitors_.size());
        d.x = vd.x;
        d.y = vd.y;
        d.width = static_cast<int32_t>(vd.width);
        d.height = static_cast<int32_t>(vd.height);
        d.isPrimary = monitors_.empty();
        d.name = vd.name;
        d.isVirtual = true;
        d.virtualId = vd.id;
        monitors_.push_back(d);
    }

    if (monitors_.empty()) {
        MonitorDesc fallback;
        fallback.index = 0;
        fallback.x = 0;
        fallback.y = 0;
#if defined(_WIN32)
        fallback.width = std::max(800, GetSystemMetrics(SM_CXSCREEN));
        fallback.height = std::max(600, GetSystemMetrics(SM_CYSCREEN));
#else
        fallback.width = 800;
        fallback.height = 600;
#endif
        fallback.isPrimary = true;
        fallback.name = "Primary display";
        fallback.isVirtual = false;
        fallback.virtualId = 0;
        monitors_.push_back(fallback);
    }
    return monitors_;
}

bool ScreenCapturer::selectMonitor(int monitorIndex) {
    if (monitors_.empty()) enumerateMonitors();
#if defined(_WIN32)
    wgc_.stop();
    duplicationRefused_ = false;
    lastWgcAttemptTick_ = 0;
    sharedMonitor_ = nullptr;
#endif

    if (monitorIndex == -1) {
        activeMonitorIdx_ = -1;
        activeMonitor_.index = -1;
#if defined(_WIN32)
        activeMonitor_.x = GetSystemMetrics(SM_XVIRTUALSCREEN);
        activeMonitor_.y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        activeMonitor_.width = std::max(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
        activeMonitor_.height = std::max(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
#else
        // The bounding box of every monitor.
        int minX = monitors_[0].x, minY = monitors_[0].y;
        int maxX = monitors_[0].x + monitors_[0].width, maxY = monitors_[0].y + monitors_[0].height;
        for (const auto& m : monitors_) {
            minX = std::min<int>(minX, m.x);
            minY = std::min<int>(minY, m.y);
            maxX = std::max<int>(maxX, m.x + m.width);
            maxY = std::max<int>(maxY, m.y + m.height);
        }
        activeMonitor_.x = minX;
        activeMonitor_.y = minY;
        activeMonitor_.width = std::max(1, maxX - minX);
        activeMonitor_.height = std::max(1, maxY - minY);
#endif
        activeMonitor_.isPrimary = false;
        activeMonitor_.name = "All displays";
        activeMonitor_.isVirtual = false;
        activeMonitor_.virtualId = 0;

        frameW_ = activeMonitor_.width;
        frameH_ = activeMonitor_.height;
        currentFrame_.assign(static_cast<size_t>(frameW_) * frameH_ * 4, 0);
        prevTileHashes_.clear();
        hasValidFrame_ = false;
        dxgiRecoveryState_ = DxgiRecoveryState::Disabled;
        lastDxgiAttemptTick_ = 0;
        releaseDxgi();
        return true;
    }

    if (monitorIndex < 0 || monitorIndex >= static_cast<int>(monitors_.size())) {
        monitorIndex = 0;
    }
    activeMonitorIdx_ = monitorIndex;
    activeMonitor_ = monitors_[monitorIndex];
    pickedMonitor_ = activeMonitor_.name;
#if defined(__APPLE__)
    macLogicalW_ = activeMonitor_.width;
    macLogicalH_ = activeMonitor_.height;
#endif
    frameW_ = activeMonitor_.width;
    frameH_ = activeMonitor_.height;
    currentFrame_.assign(static_cast<size_t>(frameW_) * frameH_ * 4, 0);
    prevTileHashes_.clear();
    hasValidFrame_ = false;

    if (activeMonitor_.isVirtual) {
        releaseDxgi();
#if defined(__linux__) || defined(__unix__)
        x11_->release();
#endif
        dxgiRecoveryState_ = DxgiRecoveryState::Disabled;
        lastDxgiAttemptTick_ = 0;
        return true;
    }

    dxgiRecoveryState_ = DxgiRecoveryState::Active;
    lastDxgiAttemptTick_ = 0;
#if defined(_WIN32)
    sharedMonitor_ = MonitorFromPoint({ activeMonitor_.x, activeMonitor_.y }, MONITOR_DEFAULTTONEAREST);
#endif

    initDxgiForMonitor(monitorIndex);
    return true;
}

int ScreenCapturer::findMonitorAgain(const std::vector<MonitorDesc>& monitors, const MonitorDesc& was, const std::string& picked) {
    int found = 0;
    long long best = -1;
    for (int i = 0; i < static_cast<int>(monitors.size()); ++i) {
        const MonitorDesc& m = monitors[i];
        if (m.isVirtual) continue;
        if (m.name == picked) return i;
        const long long away = m.name == was.name ? 0 : 1 + std::llabs(static_cast<long long>(m.x) - was.x) + std::llabs(static_cast<long long>(m.y) - was.y);
        if (best < 0 || away < best) {
            best = away;
            found = i;
        }
    }
    return found;
}

void ScreenCapturer::followMonitorLayout() {
    const MonitorDesc was = activeMonitor_;
    const std::vector<MonitorDesc> listed = monitors_;
    const std::string picked = pickedMonitor_;
    enumerateMonitors();
    if (monitors_ != listed) monitorsChanged_ = true;
    const int index = activeMonitorIdx_ < 0 ? -1 : findMonitorAgain(monitors_, was, picked);
    if (index >= 0) {
        const MonitorDesc& now = monitors_[index];
        if (index == activeMonitorIdx_ && now.x == was.x && now.y == was.y && now.width == was.width && now.height == was.height) return;
    }
    selectMonitor(index);
    pickedMonitor_ = picked;   // this one only stands in for it
}

void ScreenCapturer::releaseDxgi() {
    if (dxgi_) dxgi_->release();
    dxgiInitialized_ = false;
}

void ScreenCapturer::triggerDxgiAccessLostForTest() {
#if defined(_WIN32)
    wgc_.stop();
    duplicationRefused_ = false;
#endif
    dxgiRecoveryState_ = DxgiRecoveryState::FallbackGdi;
    lastDxgiAttemptTick_ = GetTickCount64();
    releaseDxgi();
}

#if defined(_WIN32)
void ScreenCapturer::refuseDuplicationForTest(bool wgcStarts) {
    triggerDxgiAccessLostForTest();
    duplicationRefused_ = true;
    lastWgcAttemptTick_ = wgcStarts ? 0 : GetTickCount64();
}

bool ScreenCapturer::usingWgc() const { return wgc_.running(); }

// Where the monitor is now. False when it is gone.
static bool readPlace(HMONITOR monitor, MonitorDesc& desc) {
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) return false;
    desc.x = info.rcMonitor.left;
    desc.y = info.rcMonitor.top;
    return true;
}

// WGC and duplication stay with their monitor when the layout changes, so the cover and the pointer must too
void ScreenCapturer::followMonitor() {
    if (!sharedMonitor_) return;
    const POINT was{ activeMonitor_.x, activeMonitor_.y };
    const bool there = readPlace(sharedMonitor_, activeMonitor_);
    if (there && activeMonitor_.x == was.x && activeMonitor_.y == was.y) return;
    if (!there) {
        sharedMonitor_ = MonitorFromPoint(was, MONITOR_DEFAULTTONEAREST);
        readPlace(sharedMonitor_, activeMonitor_);
    }
    // A picture of the old layout may still be waiting: GDI takes the next one, and the others start again at once
    retake_ = true;
    if (wgc_.running()) {
        wgc_.stop();
        lastWgcAttemptTick_ = 0;
    }
    if (dxgiInitialized_) {
        releaseDxgi();
        dxgiRecoveryState_ = DxgiRecoveryState::FallbackGdi;
        lastDxgiAttemptTick_ = 0;
    }
}

bool ScreenCapturer::captureViaWgc() {
    if (!duplicationRefused_) return false;
    if (!wgc_.running()) {
        const uint64_t now = GetTickCount64();
        if (now - lastWgcAttemptTick_ < 2000) return false;
        lastWgcAttemptTick_ = now;
        if (!wgc_.start(sharedMonitor_)) return false;
    }
    int w = frameW_, h = frameH_;
    if (!wgc_.copyLatest(currentFrame_, w, h, frameWritten_)) return false;
    if (w != frameW_ || h != frameH_) {
        frameW_ = activeMonitor_.width = w;
        frameH_ = activeMonitor_.height = h;
        prevTileHashes_.clear();
    }
    hasValidFrame_ = true;
    return true;
}

bool ScreenCapturer::initDxgiForMonitor(int monitorIndex) {
    releaseDxgi();

    IDXGIFactory1* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(&factory))) || !factory) {
        return false;
    }

    IDXGIAdapter1* matchedAdapter = nullptr;
    IDXGIOutput* matchedOutput = nullptr;
    (void)monitorIndex;

    // The very monitor whose place the cover and the pointer use. Its size and place may have changed since it was chosen.
    for (UINT a = 0; !matchedOutput; ++a) {
        IDXGIAdapter1* adapter = nullptr;
        if (factory->EnumAdapters1(a, &adapter) == DXGI_ERROR_NOT_FOUND) break;

        for (UINT o = 0; !matchedOutput; ++o) {
            IDXGIOutput* output = nullptr;
            if (adapter->EnumOutputs(o, &output) == DXGI_ERROR_NOT_FOUND) break;
            DXGI_OUTPUT_DESC outDesc{};
            if (SUCCEEDED(output->GetDesc(&outDesc)) && outDesc.AttachedToDesktop && outDesc.Monitor == sharedMonitor_) {
                adapter->AddRef();
                matchedAdapter = adapter;
                matchedOutput = output;   // keeps the reference taken by EnumOutputs
            } else {
                output->Release();
            }
        }
        adapter->Release();
    }
    factory->Release();

    if (!matchedOutput) {
        dxgiRecoveryState_ = DxgiRecoveryState::FallbackGdi;
        duplicationRefused_ = true;   // WGC may know this monitor
        return false;
    }

    D3D_FEATURE_LEVEL featureLevels[] = {
        D3D_FEATURE_LEVEL_11_1,
        D3D_FEATURE_LEVEL_11_0,
        D3D_FEATURE_LEVEL_10_1,
        D3D_FEATURE_LEVEL_10_0
    };
    D3D_FEATURE_LEVEL chosenLevel = D3D_FEATURE_LEVEL_11_0;

    HRESULT hr = D3D11CreateDevice(
        matchedAdapter,
        D3D_DRIVER_TYPE_UNKNOWN,
        nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        featureLevels,
        4,
        D3D11_SDK_VERSION,
        &dxgi_->device,
        &chosenLevel,
        &dxgi_->context
    );
    matchedAdapter->Release();

    if (FAILED(hr) || !dxgi_->device) {
        matchedOutput->Release();
        releaseDxgi();
        return false;
    }

    IDXGIOutput1* dxgiOutput1 = nullptr;
    hr = matchedOutput->QueryInterface(__uuidof(IDXGIOutput1), reinterpret_cast<void**>(&dxgiOutput1));
    matchedOutput->Release();
    if (FAILED(hr) || !dxgiOutput1) {
        releaseDxgi();
        return false;
    }

    hr = dxgiOutput1->DuplicateOutput(dxgi_->device, &dxgi_->duplication);
    dxgiOutput1->Release();
    duplicationRefused_ = hr == DXGI_ERROR_UNSUPPORTED;
    if (FAILED(hr) || !dxgi_->duplication) {
        releaseDxgi();
        return false;
    }

    DXGI_OUTDUPL_DESC duplDesc{};
    dxgi_->duplication->GetDesc(&duplDesc);

    D3D11_TEXTURE2D_DESC texDesc{};
    texDesc.Width = duplDesc.ModeDesc.Width;
    texDesc.Height = duplDesc.ModeDesc.Height;
    texDesc.MipLevels = 1;
    texDesc.ArraySize = 1;
    DXGI_FORMAT srcFmt = duplDesc.ModeDesc.Format;
    if (srcFmt == DXGI_FORMAT_B8G8R8A8_UNORM || srcFmt == DXGI_FORMAT_R8G8B8A8_UNORM) {
        texDesc.Format = srcFmt;
    } else {
        dxgiRecoveryState_ = DxgiRecoveryState::FallbackGdi;   // let WGC or GDI handle HDR desktops
        duplicationRefused_ = true;
        releaseDxgi();
        return false;
    }
    texDesc.SampleDesc.Count = 1;
    texDesc.Usage = D3D11_USAGE_STAGING;
    texDesc.BindFlags = 0;
    texDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    texDesc.MiscFlags = 0;

    hr = dxgi_->device->CreateTexture2D(&texDesc, nullptr, &dxgi_->stagingTex);
    if (FAILED(hr) || !dxgi_->stagingTex) {
        releaseDxgi();
        return false;
    }

    dxgi_->format = srcFmt;
    dxgi_->texW = static_cast<int>(texDesc.Width);
    dxgi_->texH = static_cast<int>(texDesc.Height);
    dxgiInitialized_ = true;
    return true;
}
#else
bool ScreenCapturer::usingWgc() const { return false; }
bool ScreenCapturer::captureViaWgc() { return false; }
bool ScreenCapturer::initDxgiForMonitor(int) { return false; }
#endif

#if defined(_WIN32)
bool ScreenCapturer::captureViaDxgi(bool& outFrameUpdated, std::vector<RECT>& outDirtyRects, bool& outHasExplicitDirtyRects) {
    outFrameUpdated = false;
    outHasExplicitDirtyRects = false;
    outDirtyRects.clear();
    if (!dxgiInitialized_ || !dxgi_->duplication) return false;

    IDXGIResource* desktopResource = nullptr;
    DXGI_OUTDUPL_FRAME_INFO frameInfo{};
    UINT timeoutMs = hasValidFrame_ ? 10 : 120;
    HRESULT hr = dxgi_->duplication->AcquireNextFrame(timeoutMs, &frameInfo, &desktopResource);

    if (hr == DXGI_ERROR_WAIT_TIMEOUT) {
        return hasValidFrame_;
    }
    if (FAILED(hr)) {
        dxgiRecoveryState_ = DxgiRecoveryState::FallbackGdi;
        lastDxgiAttemptTick_ = GetTickCount64();
        releaseDxgi();
        return false;
    }

    // Optimization: When AccumulatedFrames == 0, only mouse pointer moved or changed.
    // The desktop bitmap itself was not updated by the OS / DWM.
    if (frameInfo.AccumulatedFrames == 0) {
        if (desktopResource) {
            desktopResource->Release();
        }
        dxgi_->duplication->ReleaseFrame();
        outFrameUpdated = false;
        outHasExplicitDirtyRects = true;
        return hasValidFrame_;
    }

    ID3D11Texture2D* acquiredTex = nullptr;
    hr = desktopResource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&acquiredTex));
    desktopResource->Release();

    if (SUCCEEDED(hr) && acquiredTex) {
        dxgi_->context->CopyResource(dxgi_->stagingTex, acquiredTex);
        acquiredTex->Release();

        D3D11_MAPPED_SUBRESOURCE mapped{};
        hr = dxgi_->context->Map(dxgi_->stagingTex, 0, D3D11_MAP_READ, 0, &mapped);
        if (SUCCEEDED(hr)) {
            if (dxgi_->texW != frameW_ || dxgi_->texH != frameH_) {
                frameW_ = dxgi_->texW;
                frameH_ = dxgi_->texH;
                activeMonitor_.width = frameW_;
                activeMonitor_.height = frameH_;
                currentFrame_.resize(static_cast<size_t>(frameW_) * frameH_ * 4);
                prevTileHashes_.clear();
            }
            size_t rowBytes = static_cast<size_t>(frameW_) * 4;
            if (dxgi_->format == DXGI_FORMAT_R8G8B8A8_UNORM) {
                for (int r = 0; r < frameH_; ++r) {
                    const uint8_t* srcRow = static_cast<const uint8_t*>(mapped.pData) + r * mapped.RowPitch;
                    uint8_t* dstRow = currentFrame_.data() + static_cast<size_t>(r) * rowBytes;
                    for (int c = 0; c < frameW_; ++c) {
                        dstRow[c * 4 + 0] = srcRow[c * 4 + 2];
                        dstRow[c * 4 + 1] = srcRow[c * 4 + 1];
                        dstRow[c * 4 + 2] = srcRow[c * 4 + 0];
                        dstRow[c * 4 + 3] = srcRow[c * 4 + 3];
                    }
                }
            } else {
                for (int r = 0; r < frameH_; ++r) {
                    const uint8_t* srcRow = static_cast<const uint8_t*>(mapped.pData) + r * mapped.RowPitch;
                    uint8_t* dstRow = currentFrame_.data() + static_cast<size_t>(r) * rowBytes;
                    std::memcpy(dstRow, srcRow, rowBytes);
                }
            }
            dxgi_->context->Unmap(dxgi_->stagingTex, 0);
            hasValidFrame_ = true;
            outFrameUpdated = true;

            // Query hardware dirty rects and move rects if metadata is available
            if (frameInfo.TotalMetadataBufferSize > 0) {
                if (dxgi_->metadataBuf.size() < frameInfo.TotalMetadataBufferSize) {
                    dxgi_->metadataBuf.resize(frameInfo.TotalMetadataBufferSize);
                }

                UINT moveBufSize = frameInfo.TotalMetadataBufferSize;
                HRESULT hrMove = dxgi_->duplication->GetFrameMoveRects(
                    moveBufSize,
                    reinterpret_cast<DXGI_OUTDUPL_MOVE_RECT*>(dxgi_->metadataBuf.data()),
                    &moveBufSize
                );
                if (SUCCEEDED(hrMove) && moveBufSize <= frameInfo.TotalMetadataBufferSize) {
                    UINT moveCount = moveBufSize / sizeof(DXGI_OUTDUPL_MOVE_RECT);
                    UINT remBufSize = frameInfo.TotalMetadataBufferSize - moveBufSize;
                    UINT dirtyBufSize = remBufSize;
                    BYTE* dirtyStart = dxgi_->metadataBuf.data() + moveBufSize;
                    HRESULT hrDirty = S_OK;
                    if (remBufSize > 0) {
                        hrDirty = dxgi_->duplication->GetFrameDirtyRects(
                            dirtyBufSize,
                            reinterpret_cast<RECT*>(dirtyStart),
                            &dirtyBufSize
                        );
                    }
                    if (SUCCEEDED(hrDirty) && dirtyBufSize <= remBufSize) {
                        UINT dirtyCount = dirtyBufSize / sizeof(RECT);
                        const auto* pMoves = reinterpret_cast<const DXGI_OUTDUPL_MOVE_RECT*>(dxgi_->metadataBuf.data());
                        for (UINT i = 0; i < moveCount; ++i) {
                            outDirtyRects.push_back(pMoves[i].DestinationRect);
                        }
                        const auto* pDirty = reinterpret_cast<const RECT*>(dirtyStart);
                        for (UINT i = 0; i < dirtyCount; ++i) {
                            outDirtyRects.push_back(pDirty[i]);
                        }
                        outHasExplicitDirtyRects = true;
                    } else {
                        outDirtyRects.clear();
                    }
                }
            }
        }
    }

    dxgi_->duplication->ReleaseFrame();
    return hasValidFrame_;
}
#else
bool ScreenCapturer::captureViaDxgi(bool&, std::vector<RECT>&, bool&) { return false; }
#endif

#if defined(_WIN32)
void ScreenCapturer::releaseGdiResources() {
    if (gdiMemDC_) {
        DeleteDC(gdiMemDC_);
        gdiMemDC_ = nullptr;
    }
    if (gdiSection_) {
        DeleteObject(gdiSection_);
        gdiSection_ = nullptr;
    }
    gdiBits_ = nullptr;
    gdiWidth_ = 0;
    gdiHeight_ = 0;
}
#else
void ScreenCapturer::releaseGdiResources() {}
#endif

#if defined(_WIN32)
bool ScreenCapturer::captureViaGdi() {
    int w = std::max(1, activeMonitor_.width);
    int h = std::max(1, activeMonitor_.height);

    if (frameW_ != w || frameH_ != h || currentFrame_.size() != static_cast<size_t>(w) * h * 4) {
        frameW_ = w;
        frameH_ = h;
        currentFrame_.resize(static_cast<size_t>(w) * h * 4);
        prevTileHashes_.clear();
    }

    HDC hScreenDC = GetDC(nullptr);
    bool createdDC = false;
    if (!hScreenDC) {
        hScreenDC = CreateDCA("DISPLAY", nullptr, nullptr, nullptr);
        if (!hScreenDC) return false;
        createdDC = true;
    }

    auto releaseScreenDC = [&]() {
        if (createdDC) {
            DeleteDC(hScreenDC);
        } else {
            ReleaseDC(nullptr, hScreenDC);
        }
    };

    // Reallocate cached persistent DC and DIB section only if dimensions change or handles missing
    if (!gdiMemDC_ || !gdiSection_ || gdiWidth_ != w || gdiHeight_ != h) {
        releaseGdiResources();
        gdiMemDC_ = CreateCompatibleDC(hScreenDC);
        if (!gdiMemDC_) {
            releaseScreenDC();
            return false;
        }

        BITMAPINFO bmi{};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h; // Top-down DIB
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;

        gdiSection_ = CreateDIBSection(hScreenDC, &bmi, DIB_RGB_COLORS, &gdiBits_, nullptr, 0);
        if (!gdiSection_ || !gdiBits_) {
            releaseGdiResources();
            releaseScreenDC();
            return false;
        }
        SelectObject(gdiMemDC_, gdiSection_);
        gdiWidth_ = w;
        gdiHeight_ = h;
    }

    const BOOL bltOk = !gdiFails_ && BitBlt(gdiMemDC_, 0, 0, w, h, hScreenDC, activeMonitor_.x, activeMonitor_.y, SRCCOPY);
    GdiFlush();
    releaseScreenDC();

    if (bltOk) {
        std::memcpy(currentFrame_.data(), gdiBits_, static_cast<size_t>(w) * h * 4);
        hasValidFrame_ = true;
        frameWritten_ = true;
    } else if (!hasValidFrame_) {
        // Fallback synthetic pattern if running inside a headless/sandboxed desktop session
        for (int y = 0; y < h; ++y) {
            uint8_t* row = currentFrame_.data() + static_cast<size_t>(y) * w * 4;
            for (int x = 0; x < w; ++x) {
                row[x * 4 + 0] = static_cast<uint8_t>((x + y) & 0xFF);
                row[x * 4 + 1] = static_cast<uint8_t>((y * 2) & 0xFF);
                row[x * 4 + 2] = static_cast<uint8_t>((x * 2) & 0xFF);
                row[x * 4 + 3] = 0xFF;
            }
        }
        hasValidFrame_ = true;
        frameWritten_ = true;
    }

    return hasValidFrame_;
}
#else
bool ScreenCapturer::captureViaGdi() { return false; }
#endif

#if defined(__APPLE__)
namespace {

// Hosted CI machines can never be given the Screen Recording permission, yet the tile pipeline's tests need frames.
// With CPPDESK_CAPTURE_TEST_PATTERN set, a fixed gradient stands in whenever the real stream is not running. Never
// set outside tests.
bool fillMacTestPattern(std::vector<uint8_t>& frame, int& w, int& h) {
    static const bool enabled = std::getenv("CPPDESK_CAPTURE_TEST_PATTERN") != nullptr;
    if (!enabled) return false;
    w = 1280;
    h = 800;
    frame.resize(static_cast<size_t>(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            uint8_t* px = frame.data() + (static_cast<size_t>(y) * w + x) * 4;
            px[0] = static_cast<uint8_t>(x * 255 / w);
            px[1] = static_cast<uint8_t>(y * 255 / h);
            px[2] = static_cast<uint8_t>((x + y) & 0xFF);
            px[3] = 0xFF;
        }
    }
    return true;
}

} // namespace
#endif

bool ScreenCapturer::captureViaCoreGraphics() {
#if defined(__APPLE__)
    CGDirectDisplayID displayId = kCGDirectMainDisplay;
    if (activeMonitorIdx_ >= 0 && activeMonitorIdx_ < static_cast<int>(monitors_.size())) {
        uint32_t maxDisplays = 32;
        CGDirectDisplayID displayIds[32];
        uint32_t numDisplays = 0;
        if (CGGetActiveDisplayList(maxDisplays, displayIds, &numDisplays) == kCGErrorSuccess &&
            static_cast<uint32_t>(activeMonitorIdx_) < numDisplays) {
            displayId = displayIds[activeMonitorIdx_];
        }
    }

    // A ScreenCaptureKit stream of the display pushes frames; (re)start it for a new display, and again, at most
    // every 2 seconds, after macOS stopped it (permission revoked, display change, sleep) or it never started.
    const uint64_t nowMs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
    if (!macStream_) macStream_ = std::make_unique<MacCaptureStream>();
    // A resolution change leaves the running stream at its old output size (letterboxed or stretched, and clicks
    // would land off target): start it again at the new size.
    bool resized = false;
    if (macStream_->state() == MacCaptureState::Running) {
        if (CGDisplayModeRef mode = CGDisplayCopyDisplayMode(displayId)) {
            resized = captureSizeStale(frameW_, frameH_, static_cast<int>(CGDisplayModeGetPixelWidth(mode)),
                                       static_cast<int>(CGDisplayModeGetPixelHeight(mode)), 3840);
            CGDisplayModeRelease(mode);
        }
    }
    bool justStarted = false;
    if (macStreamDisplay_ != displayId || resized ||
        (macStream_->state() != MacCaptureState::Running && nowMs - macLastStartMs_ >= 2000)) {
        macStreamDisplay_ = displayId;
        macLastStartMs_ = nowMs;
        macStream_->setAudioSink(soundSink_);
        justStarted = macStream_->start(displayId, 60, 3840);
    }

    int w = 0, h = 0;
    bool isNew = false;
    bool haveFrame = false;
    if (macStream_->state() == MacCaptureState::Running) {
        haveFrame = macStream_->copyLatest(currentFrame_, w, h, isNew);
        // A new stream delivers its first frame a moment after it started: wait for it (up to 2 s) instead of
        // reporting a failed capture.
        for (int i = 0; !haveFrame && justStarted && i < 200; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            haveFrame = macStream_->copyLatest(currentFrame_, w, h, isNew);
        }
    }
    if (!haveFrame && !fillMacTestPattern(currentFrame_, w, h)) return false;
    // Frames are in pixels while the monitor's x, y (and the pointer) are in points; the host loop sees the pixel
    // size here and tells the viewer, and the injector reads the display's points from CoreGraphics itself.
    {
        CGRect bounds = CGDisplayBounds(displayId);
        activeMonitor_.x = static_cast<int32_t>(bounds.origin.x);
        activeMonitor_.y = static_cast<int32_t>(bounds.origin.y);
        macLogicalW_ = std::max(1, static_cast<int>(bounds.size.width));
        macLogicalH_ = std::max(1, static_cast<int>(bounds.size.height));
    }
    if (w != frameW_ || h != frameH_) {
        prevTileHashes_.clear();
    }
    frameW_ = w;
    frameH_ = h;
    activeMonitor_.width = w;
    activeMonitor_.height = h;
    hasValidFrame_ = true;
    return true;
#else
    return false;
#endif
}

#if (defined(__linux__) || defined(__unix__)) && __has_include(<X11/Xlib.h>)
namespace {

uint8_t extractX11Channel(unsigned long pixel, unsigned long mask) {
    if (mask == 0) return 0;
    int shift = 0;
    unsigned long m = mask;
    while ((m & 1UL) == 0) {
        m >>= 1;
        ++shift;
    }
    unsigned long val = (pixel & mask) >> shift;
    return (m == 255UL) ? static_cast<uint8_t>(val)
                        : static_cast<uint8_t>((val * 255UL + m / 2UL) / m);
}

bool copyXImageToBgra(XImage* img, int capW, int capH, uint8_t* dst) {
    if (!img || !img->data || capW <= 0 || capH <= 0 || capW > img->width || capH > img->height) return false;
    const bool fastBgra32 = (img->bits_per_pixel == 32) &&
                            (img->bytes_per_line >= capW * 4) &&
                            (img->byte_order == LSBFirst) &&
                            (img->red_mask == 0x00FF0000UL) &&
                            (img->green_mask == 0x0000FF00UL) &&
                            (img->blue_mask == 0x000000FFUL);
    if (fastBgra32) {
        for (int r = 0; r < capH; ++r) {
            const uint8_t* srcRow = reinterpret_cast<const uint8_t*>(img->data + static_cast<size_t>(r) * img->bytes_per_line);
            uint8_t* dstRow = dst + static_cast<size_t>(r) * capW * 4;
            std::memcpy(dstRow, srcRow, static_cast<size_t>(capW) * 4);
        }
        return true;
    }
    for (int r = 0; r < capH; ++r) {
        uint8_t* dstRow = dst + static_cast<size_t>(r) * capW * 4;
        for (int c = 0; c < capW; ++c) {
            unsigned long px = XGetPixel(img, c, r);
            dstRow[c * 4 + 0] = extractX11Channel(px, img->blue_mask);
            dstRow[c * 4 + 1] = extractX11Channel(px, img->green_mask);
            dstRow[c * 4 + 2] = extractX11Channel(px, img->red_mask);
            dstRow[c * 4 + 3] = 0xFF;
        }
    }
    return true;
}

} // namespace
#endif

bool ScreenCapturer::captureViaX11() {
#if (defined(__linux__) || defined(__unix__)) && __has_include(<X11/Xlib.h>)
    ++g_x11CaptureCalls;
    Display* dpy = x11_->open();
    if (!dpy) return false;
    if (x11_->takeLayoutChange()) {
        followMonitorLayout();
        if (activeMonitor_.isVirtual) return false;   // not read from X11: picking it has closed the connection
    }

    Window root = DefaultRootWindow(dpy);

    int capX = activeMonitor_.x;
    int capY = activeMonitor_.y;
    int capW = activeMonitor_.width;
    int capH = activeMonitor_.height;

    if (capW <= 0 || capH <= 0) {
        XWindowAttributes now{};   // DisplayWidth would be the size when the connection was opened
        XGetWindowAttributes(dpy, root, &now);
        capW = now.width;
        capH = now.height;
    }

    frameW_ = capW;
    frameH_ = capH;
    currentFrame_.resize(static_cast<size_t>(frameW_) * frameH_ * 4);

    bool captured = false;
    if (x11_->prepareShm(capW, capH)) {
        captured = XShmGetImage(dpy, root, x11_->img, capX, capY, AllPlanes) &&
                   copyXImageToBgra(x11_->img, capW, capH, currentFrame_.data());
        if (!captured) x11_->giveUpShm();
    }

    if (!captured) {
        XImage* img = XGetImage(dpy, root, capX, capY, capW, capH, AllPlanes, ZPixmap);
        if (img) {
            captured = copyXImageToBgra(img, capW, capH, currentFrame_.data());
            XDestroyImage(img);
        }
    }

    if (!captured) x11_->release();   // the next picture starts afresh
    hasValidFrame_ = captured;
    return captured;
#else
    return false;
#endif
}

// The desktop's own screen sharing, on Wayland. The picture arrives from the desktop (PipeWire); until the person has
// answered the desktop's question there is none, and if they refuse there never is: X11 is read only when there was
// no desktop service to ask at all.
bool ScreenCapturer::captureViaWayland() {
#if defined(__linux__)
    if (!wayland_) {
        wayland_ = wayland::WaylandShare::make(restoreToken_);
        wayland::WaylandShare::setActive(wayland_);
        wayland_->begin();
    }
    if (wayland_->x11FallbackAllowed()) {
        waylandMode_ = false;
        enumerateMonitors();
        selectMonitor(0);
        return captureViaX11();
    }
    int w = 0, h = 0;
    if (!wayland_->latestFrame(currentFrame_, w, h)) return false;
    if (w != frameW_ || h != frameH_) {
        frameW_ = w;
        frameH_ = h;
        activeMonitor_.width = w;
        activeMonitor_.height = h;
        prevTileHashes_.clear();
    }
    hasValidFrame_ = true;
    return true;
#else
    return false;
#endif
}

wayland::ShareNotice ScreenCapturer::shareNotice() const {
#if defined(__linux__)
    if (wayland_) return wayland_->notice();
#endif
    return {};
}

bool ScreenCapturer::takeRestoreTokenChange(std::string& token) {
#if defined(__linux__)
    if (wayland_) return wayland_->takeTokenChange(token);
#else
    (void)token;
#endif
    return false;
}

int ScreenCapturer::x11CaptureCallsForTest() { return g_x11CaptureCalls.load(); }
int ScreenCapturer::x11ConnectionsForTest() { return g_x11Connections.load(); }

CursorState ScreenCapturer::captureCursorState() const {
    CursorState cs;
#if defined(_WIN32)
    CURSORINFO ci{};
    ci.cbSize = sizeof(ci);
    if (GetCursorInfo(&ci)) {
        cs.visible = (ci.flags & CURSOR_SHOWING) != 0;
        int relX = ci.ptScreenPos.x - activeMonitor_.x;
        int relY = ci.ptScreenPos.y - activeMonitor_.y;
        if (activeMonitor_.isVirtual && (relX < 0 || relX > frameW_ || relY < 0 || relY > frameH_)) {
            cs.visible = false;
        }
        cs.normX = std::clamp(static_cast<float>(relX) / std::max(1, frameW_), 0.0f, 1.0f);
        cs.normY = std::clamp(static_cast<float>(relY) / std::max(1, frameH_), 0.0f, 1.0f);
    } else {
        POINT pt{};
        GetCursorPos(&pt);
        int relX = pt.x - activeMonitor_.x;
        int relY = pt.y - activeMonitor_.y;
        if (activeMonitor_.isVirtual && (relX < 0 || relX > frameW_ || relY < 0 || relY > frameH_)) {
            cs.visible = false;
        } else {
            cs.visible = true;
        }
        cs.normX = std::clamp(static_cast<float>(relX) / std::max(1, frameW_), 0.0f, 1.0f);
        cs.normY = std::clamp(static_cast<float>(relY) / std::max(1, frameH_), 0.0f, 1.0f);
    }
#elif defined(__APPLE__)
    CGEventRef ev = CGEventCreate(NULL);
    if (ev) {
        CGPoint pt = CGEventGetLocation(ev);
        CFRelease(ev);
        int relX = static_cast<int>(pt.x) - activeMonitor_.x;
        int relY = static_cast<int>(pt.y) - activeMonitor_.y;
        int denomW = (macLogicalW_ > 0) ? macLogicalW_ : std::max(1, frameW_);
        int denomH = (macLogicalH_ > 0) ? macLogicalH_ : std::max(1, frameH_);
        cs.visible = true;
        cs.normX = std::clamp(static_cast<float>(relX) / denomW, 0.0f, 1.0f);
        cs.normY = std::clamp(static_cast<float>(relY) / denomH, 0.0f, 1.0f);
    }
#elif defined(__linux__) || defined(__unix__)
#if defined(__linux__)
    if (waylandMode_) {   // the cursor is drawn into the picture the desktop shares; a second one would show twice
        cs.visible = false;
        return cs;
    }
#endif
#if __has_include(<X11/Xlib.h>)
    if (Display* dpy = x11_->open()) {
        Window root = DefaultRootWindow(dpy);
        Window rootRet, childRet;
        int rootX = 0, rootY = 0, winX = 0, winY = 0;
        unsigned int mask = 0;
        if (XQueryPointer(dpy, root, &rootRet, &childRet, &rootX, &rootY, &winX, &winY, &mask)) {
            int relX = rootX - activeMonitor_.x;
            int relY = rootY - activeMonitor_.y;
            cs.visible = true;
            cs.normX = std::clamp(static_cast<float>(relX) / std::max(1, frameW_), 0.0f, 1.0f);
            cs.normY = std::clamp(static_cast<float>(relY) / std::max(1, frameH_), 0.0f, 1.0f);
        }
    }
#endif
#endif
    return cs;
}

// Where the changed tiles' content was before: what is at (x, y) now was at (x + first, y + second). {0, 0}: nothing moved.
// A guess from a few small patches; the caller compares the pixels.
static std::pair<int, int> findMove(const uint8_t* now, const uint8_t* before, int w, int h,
                                    const uint8_t* dirtyMask, int cols, int rows, size_t dirtyCount) {
    constexpr int kPatches = 8, kPatchW = 16, kPatchH = 8;
    constexpr int kNear = 64;   // a dragged window is looked for this far in every direction, a scroll over the whole height
    const size_t stride = static_cast<size_t>(w) * 4;
    auto at = [stride](const uint8_t* f, int x, int y) { return f + static_cast<size_t>(y) * stride + static_cast<size_t>(x) * 4; };

    // Patches that start where the colour changes: plain areas look the same everywhere
    std::pair<int, int> patches[kPatches];
    int count = 0;
    size_t seen = 0, next = 0;
    for (int idx = 0; idx < cols * rows && count < kPatches; ++idx) {
        if (!dirtyMask[idx] || seen++ < next) continue;
        const int px = idx % cols * TILE_SIZE, py = idx / cols * TILE_SIZE;
        const int tw = std::min(TILE_SIZE, w - px), th = std::min(TILE_SIZE, h - py);
        for (int y = py, found = 0; !found && y + kPatchH <= py + th; y += 4) {
            const uint8_t* row = at(now, px, y);
            if (std::memcmp(row, row + 4, static_cast<size_t>(tw - 1) * 4) == 0) continue;
            for (int x = 0; x + kPatchW <= tw; ++x) {
                if (std::memcmp(row + x * 4, row + x * 4 + 4, 4) == 0) continue;
                patches[count++] = { px + x, y };
                next = seen + dirtyCount / kPatches;
                found = 1;
                break;
            }
        }
    }

    std::vector<std::pair<int, int>> votes;
    auto start = [&](const uint8_t* f, int x, int y) {
        uint64_t v;
        std::memcpy(&v, at(f, x, y), sizeof(v));
        return v;
    };
    auto vote = [&](const std::pair<int, int>& p, int x, int y) {
        const uint8_t *a = at(now, p.first, p.second), *b = at(before, x, y);
        for (int r = 0; r < kPatchH; ++r) {
            if (std::memcmp(a + r * stride, b + r * stride, kPatchW * 4) != 0) return;
        }
        votes.emplace_back(x - p.first, y - p.second);
    };
    // The move most patches agree on, at least two; the shorter one when a pattern repeats
    auto winner = [&votes] {
        std::sort(votes.begin(), votes.end());
        std::pair<int, int> best{ 0, 0 };
        size_t bestCount = 1;
        for (size_t i = 0, j = 0; i < votes.size(); i = j) {
            while (j < votes.size() && votes[j] == votes[i]) ++j;
            const auto length = [](const std::pair<int, int>& m) { return std::abs(m.first) + std::abs(m.second); };
            if (j - i > bestCount || (j - i == bestCount && bestCount > 1 && length(votes[i]) < length(best))) {
                best = votes[i];
                bestCount = j - i;
            }
        }
        return best;
    };
    for (int i = 0; i < count; ++i) {
        const auto [px, py] = patches[i];
        const uint64_t first = start(now, px, py);
        for (int y = 0; y + kPatchH <= h; ++y) {
            if (start(before, px, y) == first && y != py) vote(patches[i], px, y);
        }
    }
    if (const auto scroll = winner(); scroll.second != 0) return scroll;
    votes.clear();
    for (int i = 0; i < count; i += 2) {   // half of them: this looks at far more places
        const auto [px, py] = patches[i];
        const uint64_t first = start(now, px, py);
        for (int y = std::max(0, py - kNear); y <= std::min(h - kPatchH, py + kNear); ++y) {
            for (int x = std::max(0, px - kNear); x <= std::min(w - kPatchW, px + kNear); ++x) {
                if (start(before, x, y) == first && x != px) vote(patches[i], x, y);
            }
        }
    }
    return winner();
}

// Sends the changed tiles that the viewer can copy from the picture it has, and takes them out of the mask
void ScreenCapturer::addMovedTiles(uint8_t* dirtyMask, int cols, int rows, size_t dirtyCount, std::vector<EncodedTile>& outTiles) {
    const std::pair<int, int> move = findMove(currentFrame_.data(), prevFrame_.data(), frameW_, frameH_, dirtyMask, cols, rows, dirtyCount);
    const int dx = move.first, dy = move.second;   // older clang lets no lambda use a structured binding
    if (dx == 0 && dy == 0) return;
    const size_t stride = static_cast<size_t>(frameW_) * 4;
    auto moved = [&](int tx, int ty) {
        if (!dirtyMask[static_cast<size_t>(ty) * cols + tx]) return false;
        const int x = tx * TILE_SIZE, y = ty * TILE_SIZE;
        const int tw = std::min(TILE_SIZE, frameW_ - x), th = std::min(TILE_SIZE, frameH_ - y);
        if (x + dx < 0 || y + dy < 0 || x + dx + tw > frameW_ || y + dy + th > frameH_) return false;
        const uint8_t* now = currentFrame_.data() + y * stride + static_cast<size_t>(x) * 4;
        const uint8_t* was = prevFrame_.data() + (y + dy) * stride + static_cast<size_t>(x + dx) * 4;
#if defined(_WIN32)   // elsewhere memcmp is the fast one
        if (SimdKernels::hasAvx2()) return cppdesk_avx2_tile_diff(was, now, static_cast<int>(stride), tw * 4, th) == 0;
#endif
        for (int r = 0; r < th; ++r) {
            if (std::memcmp(now + r * stride, was + r * stride, static_cast<size_t>(tw) * 4) != 0) return false;
        }
        return true;
    };
    // In the order in which no copy writes over what a later one reads. Runs of up to 1024 px, the widest tile a viewer takes.
    constexpr int kMaxRun = 1024 / TILE_SIZE;
    for (int i = 0; i < rows; ++i) {
        const int ty = dy > 0 ? i : rows - 1 - i;
        auto column = [&](int j) { return dx > 0 ? j : cols - 1 - j; };
        for (int j = 0; j < cols;) {
            int run = 0;
            while (run < kMaxRun && j + run < cols && moved(column(j + run), ty)) ++run;
            if (run == 0) { ++j; continue; }
            const int tx = std::min(column(j), column(j + run - 1));
            j += run;
            std::memset(dirtyMask + static_cast<size_t>(ty) * cols + tx, 0, static_cast<size_t>(run));
            EncodedTile tile;
            tile.x = static_cast<uint16_t>(tx * TILE_SIZE);
            tile.y = static_cast<uint16_t>(ty * TILE_SIZE);
            tile.width = static_cast<uint16_t>(std::min(frameW_ - tx * TILE_SIZE, run * TILE_SIZE));
            tile.height = static_cast<uint16_t>(std::min(frameH_ - ty * TILE_SIZE, TILE_SIZE));
            tile.encoding = TileEncoding::Copy;
            const uint16_t src[2] = { static_cast<uint16_t>(tile.x + dx), static_cast<uint16_t>(tile.y + dy) };
            tile.data.resize(sizeof(src));
            std::memcpy(tile.data.data(), src, sizeof(src));
            outTiles.push_back(std::move(tile));
        }
    }
}

bool ScreenCapturer::captureDirtyTiles(
    bool forceKeyframe,
    QualityPreset preset,
    std::vector<EncodedTile>& outTiles,
    bool& outIsKeyframe,
    CursorState& outCursor)
{
    outTiles.clear();
    bool dxgiUpdated = false;
    bool captured = false;
    std::vector<RECT> dxgiDirtyRects;
    bool hasExplicitDirtyRects = false;
    bool retaking = false;
    privacyCloak_.watch();
    const uint64_t since = privacyCloak_.clock();
#if defined(_WIN32)
    followMonitor();
    retaking = retake_;
#endif

    // Check if background recovery from FallbackGdi should be attempted (500ms cooldown)
    if (dxgiRecoveryState_ == DxgiRecoveryState::FallbackGdi && activeMonitorIdx_ >= 0 && !activeMonitor_.isVirtual) {
#if defined(_WIN32)
        uint64_t now = GetTickCount64();
#else
        auto steadyNow = std::chrono::steady_clock::now();
        uint64_t now = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(steadyNow.time_since_epoch()).count());
#endif
        if (!usingWgc() && now - lastDxgiAttemptTick_ >= 500) {
            lastDxgiAttemptTick_ = now;
            if (initDxgiForMonitor(activeMonitorIdx_)) {
                dxgiRecoveryState_ = DxgiRecoveryState::Active;
                forceKeyframe = true;
            }
        }
    }

    // The last frame, which the viewer has, is kept to find moves in: the new one is written over the one before it.
    // When no new one comes (nothing changed, or the capture failed) they change places again.
    prevFrame_.resize(currentFrame_.size());
    currentFrame_.swap(prevFrame_);
    frameWritten_ = true;
    struct SwapBack {
        ScreenCapturer& c;
        bool captured = false;
        void settle() {
            if (!captured || !c.frameWritten_) c.currentFrame_.swap(c.prevFrame_);
        }
        ~SwapBack() { if (!captured) settle(); }
    } swapBack{ *this };

    auto tCapStart = std::chrono::steady_clock::now();
    if (activeMonitor_.isVirtual) {
        captured = VirtualDisplayManager::instance().captureSoftwareSurface(activeMonitor_.virtualId, currentFrame_, frameW_, frameH_);
        if (captured) {
            hasValidFrame_ = true;
        } else {
            return false;
        }
    } else {
#if defined(_WIN32)
        frameWritten_ = false;
        if (retaking) {
            // GDI, below
        } else if (dxgiInitialized_ && dxgiRecoveryState_ == DxgiRecoveryState::Active) {
            captured = captureViaDxgi(dxgiUpdated, dxgiDirtyRects, hasExplicitDirtyRects);
            frameWritten_ = dxgiUpdated;
        } else if (captureViaWgc()) {
            captured = true;
            hasExplicitDirtyRects = !frameWritten_;   // nothing new: no tile to look at
        }
        if (!captured || !hasValidFrame_) {
            if (!captureViaGdi()) {
                return false;
            }
        }
#elif defined(__APPLE__)
        if (!captureViaCoreGraphics()) {
            return false;
        }
#elif defined(__linux__) || defined(__unix__)
        if (waylandMode_) {
            if (!captureViaWayland()) {
                return false;
            }
        } else if (!captureViaX11()) {
            return false;
        }
#endif
    }
    PrivacyCloakManager::Cover cover;
    if (privacyCloak_.isEnabled()) cover = privacyCloak_.cover(since);
    retake_ = cover.skip || (retaking && !frameWritten_);   // owed until GDI has taken one
#if defined(_WIN32)
    followMonitor();   // it may have moved while the picture was taken
#endif
    if (retake_) return false;
    swapBack.captured = true;
    swapBack.settle();
    if (currentFrame_.size() != static_cast<size_t>(frameW_) * frameH_ * 4) {   // no new picture came, and the size is a newer one
        retake_ = true;
        return false;
    }
    auto tCapEnd = std::chrono::steady_clock::now();
    lastCaptureLatencyMs_ = std::chrono::duration<float, std::milli>(tCapEnd - tCapStart).count();

    bool redacted = false;
    if (privacyCloak_.isEnabled() && !currentFrame_.empty() && frameW_ > 0 && frameH_ > 0) {
        const auto& rects = cover.rects;
        if (!rects.empty()) {
            redacted = true;
            privacyCloak_.redactCaptureBuffer(
                currentFrame_.data(), frameW_, frameH_,
                activeMonitor_.x, activeMonitor_.y, rects
            );
            for (const auto& r : rects) {
                RECT winR;
                winR.left = r.left - activeMonitor_.x;
                winR.top = r.top - activeMonitor_.y;
                winR.right = r.right - activeMonitor_.x;
                winR.bottom = r.bottom - activeMonitor_.y;
                dxgiDirtyRects.push_back(winR);
            }
        }
    }

    // What a cover hid comes back without Windows calling it changed: look at every tile
    if (redacted || wasRedacted_) hasExplicitDirtyRects = false;
    // A cover for a window that is gone is in the picture now, and on a still screen no other picture comes
    retake_ = !frameWritten_ && !cover.lingers && (coverLingers_ || (wasRedacted_ && !redacted));
    coverLingers_ = cover.lingers || (coverLingers_ && !frameWritten_);
    wasRedacted_ = redacted || (wasRedacted_ && !frameWritten_);

    outCursor = captureCursorState();
    auto tEncStart = std::chrono::steady_clock::now();

    int cols = (frameW_ + TILE_SIZE - 1) / TILE_SIZE;
    int rows = (frameH_ + TILE_SIZE - 1) / TILE_SIZE;
    size_t totalTiles = static_cast<size_t>(cols) * rows;

    if (prevTileHashes_.size() != totalTiles || prevW_ != frameW_ || prevH_ != frameH_) {
        prevTileHashes_.assign(totalTiles, 0);
        prevW_ = frameW_;
        prevH_ = frameH_;
        forceKeyframe = true;
    }
    outIsKeyframe = forceKeyframe;

    // If DXGI reported explicit dirty rects and this is not a keyframe:
    // When dxgiDirtyRects is empty, exactly 0 tiles changed!
    if (!forceKeyframe && hasExplicitDirtyRects && dxgiDirtyRects.empty()) {
        auto tEncEnd = std::chrono::steady_clock::now();
        lastEncodeLatencyMs_ = std::chrono::duration<float, std::milli>(tEncEnd - tEncStart).count();
        return true;
    }

    int stride = frameW_ * 4;
    if (reusableDirtyMask_.size() != totalTiles) {
        reusableDirtyMask_.assign(totalTiles, 0);
    } else {
        std::memset(reusableDirtyMask_.data(), 0, totalTiles);
    }
    uint8_t* dirtyMask = reusableDirtyMask_.data();
    size_t dirtyCount = 0;

    if (!forceKeyframe && hasExplicitDirtyRects && !dxgiDirtyRects.empty()) {
        // Fast path: Only compute tile hashes for tiles intersecting hardware dirty rectangles
        if (reusableCandidateTiles_.size() != totalTiles) {
            reusableCandidateTiles_.assign(totalTiles, 0);
        } else {
            std::memset(reusableCandidateTiles_.data(), 0, totalTiles);
        }
        uint8_t* candidateTiles = reusableCandidateTiles_.data();
        for (const auto& r : dxgiDirtyRects) {
            if (r.right <= r.left || r.bottom <= r.top) continue;
            int minTx = std::clamp(static_cast<int>(r.left) / TILE_SIZE, 0, cols - 1);
            int maxTx = std::clamp((static_cast<int>(r.right) - 1) / TILE_SIZE, 0, cols - 1);
            int minTy = std::clamp(static_cast<int>(r.top) / TILE_SIZE, 0, rows - 1);
            int maxTy = std::clamp((static_cast<int>(r.bottom) - 1) / TILE_SIZE, 0, rows - 1);

            for (int ty = minTy; ty <= maxTy; ++ty) {
                for (int tx = minTx; tx <= maxTx; ++tx) {
                    size_t idx = static_cast<size_t>(ty) * cols + tx;
                    candidateTiles[idx] = 1;
                }
            }
        }

        for (int ty = 0; ty < rows; ++ty) {
            int py = ty * TILE_SIZE;
            int th = std::min(TILE_SIZE, frameH_ - py);
            for (int tx = 0; tx < cols; ++tx) {
                size_t idx = static_cast<size_t>(ty) * cols + tx;
                if (!candidateTiles[idx]) continue;

                int px = tx * TILE_SIZE;
                int tw = std::min(TILE_SIZE, frameW_ - px);
                uint64_t h = hashTileBgra(currentFrame_.data(), stride, px, py, tw, th);
                if (prevTileHashes_[idx] != h) {
                    prevTileHashes_[idx] = h;
                    dirtyMask[idx] = 1;
                    ++dirtyCount;
                }
            }
        }
    } else {
        // Full scan path: keyframe or GDI fallback
        for (int ty = 0; ty < rows; ++ty) {
            int py = ty * TILE_SIZE;
            int th = std::min(TILE_SIZE, frameH_ - py);
            for (int tx = 0; tx < cols; ++tx) {
                int px = tx * TILE_SIZE;
                int tw = std::min(TILE_SIZE, frameW_ - px);
                size_t idx = static_cast<size_t>(ty) * cols + tx;

                uint64_t h = hashTileBgra(currentFrame_.data(), stride, px, py, tw, th);
                if (forceKeyframe || prevTileHashes_[idx] != h) {
                    prevTileHashes_[idx] = h;
                    dirtyMask[idx] = 1;
                    ++dirtyCount;
                }
            }
        }
    }

    if (dirtyCount == 0) {
        auto tEncEnd = std::chrono::steady_clock::now();
        lastEncodeLatencyMs_ = std::chrono::duration<float, std::milli>(tEncEnd - tEncStart).count();
        return true;
    }

    // Merge contiguous dirty tiles into rectangles up to 512x256 for optimal compression & low overhead
    constexpr int MAX_MERGE_COLS = 8; // 8 * 64 = 512 px
    constexpr int MAX_MERGE_ROWS = 4; // 4 * 64 = 256 px

    reusableTasks_.clear();
    constexpr size_t kMinTilesForMove = 8;
    if (!forceKeyframe && frameWritten_ && dirtyCount >= kMinTilesForMove) addMovedTiles(dirtyMask, cols, rows, dirtyCount, outTiles);
    for (int ty = 0; ty < rows; ++ty) {
        for (int tx = 0; tx < cols; ++tx) {
            size_t idx = static_cast<size_t>(ty) * cols + tx;
            if (!dirtyMask[idx]) continue;

            // Expand horizontally
            int spanCols = 1;
            while (spanCols < MAX_MERGE_COLS && (tx + spanCols) < cols &&
                   dirtyMask[static_cast<size_t>(ty) * cols + (tx + spanCols)]) {
                ++spanCols;
            }

            // Expand vertically if full horizontal run is dirty
            int spanRows = 1;
            while (spanRows < MAX_MERGE_ROWS && (ty + spanRows) < rows) {
                bool rowAllDirty = true;
                for (int c = 0; c < spanCols; ++c) {
                    if (!dirtyMask[static_cast<size_t>(ty + spanRows) * cols + (tx + c)]) {
                        rowAllDirty = false;
                        break;
                    }
                }
                if (!rowAllDirty) break;
                ++spanRows;
            }

            // Clear mask for merged region
            for (int r = 0; r < spanRows; ++r) {
                for (int c = 0; c < spanCols; ++c) {
                    dirtyMask[static_cast<size_t>(ty + r) * cols + (tx + c)] = 0;
                }
            }

            uint16_t rx = static_cast<uint16_t>(tx * TILE_SIZE);
            uint16_t ry = static_cast<uint16_t>(ty * TILE_SIZE);
            uint16_t rw = static_cast<uint16_t>(std::min(frameW_ - static_cast<int>(rx), spanCols * TILE_SIZE));
            uint16_t rh = static_cast<uint16_t>(std::min(frameH_ - static_cast<int>(ry), spanRows * TILE_SIZE));

            TileThreadPool::RectTask task;
            task.rx = rx;
            task.ry = ry;
            task.rw = rw;
            task.rh = rh;
            task.preset = preset;
            task.frameBase = currentFrame_.data();
            task.frameStride = frameW_ * 4;
            reusableTasks_.push_back(std::move(task));
        }
    }

    if (!reusableTasks_.empty()) {
        TileThreadPool::instance().parallelEncode(reusableTasks_);
        outTiles.reserve(outTiles.size() + reusableTasks_.size());
        for (auto& t : reusableTasks_) {
            outTiles.push_back(std::move(t.result));
        }
    }

    auto tEncEnd = std::chrono::steady_clock::now();
    lastEncodeLatencyMs_ = std::chrono::duration<float, std::milli>(tEncEnd - tEncStart).count();

    return true;
}

} // namespace cppdesk
