// Tiles of the screen stream: moves (TileEncoding::Copy), and how a tile's encoding is picked

// Looks like lines of text: only a few colours, no two lines alike. `top` is how far the page is scrolled.
std::vector<uint8_t> tilePage(int w, int h, int top) {
    std::vector<uint8_t> f(static_cast<size_t>(w) * h * 4, 255);
    for (int y = 0; y < h; ++y) {
        const int line = (y + top) / 20, row = (y + top) % 20;
        if (row < 4 || row > 15) continue;
        std::mt19937 rng(static_cast<unsigned>(line) * 7919u);
        const int end = 60 + static_cast<int>(rng() % static_cast<unsigned>(w - 60));
        for (int x = 20; x + 8 < end; x += 9) {
            std::mt19937 glyph(rng() % 40u + 99u);
            uint32_t bits = 0;
            for (int i = 4; i <= row; ++i) bits = glyph() & glyph();
            for (int b = 0; b < 8; ++b) {
                if ((bits >> b) & 1) std::memset(&f[(static_cast<size_t>(y) * w + x + b) * 4], 30, 3);
            }
        }
    }
    return f;
}

std::vector<uint8_t> tilePhoto(int w, int h) {
    std::vector<uint8_t> f(static_cast<size_t>(w) * h * 4, 255);
    std::mt19937 rng(5);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            for (int c = 0; c < 3; ++c) {
                const double v = 127 + 60 * std::sin(x * (0.007 + 0.005 * c)) + 50 * std::cos(y * (0.021 - 0.006 * c));
                f[(static_cast<size_t>(y) * w + x) * 4 + c] = static_cast<uint8_t>(std::clamp(static_cast<int>(v) + static_cast<int>(rng() % 13) - 6, 0, 255));
            }
        }
    }
    return f;
}

std::vector<uint8_t> tileCopyFrom(uint16_t x, uint16_t y) {
    ByteWriter w;
    w.writeU16(x);
    w.writeU16(y);
    return w.takeBuffer();
}

// A copy moves pixels right even where it writes over its own source, and one that a peer made up touches nothing
void testCopyTileDecode() {
    std::cout << "[TILES] a copy tile, honest and hostile...\n" << std::flush;
    const int W = 96, H = 80;
    const std::vector<uint8_t> page = tilePhoto(W, H);
    auto decode = [&](std::vector<uint8_t>& canvas, int x, int y, int w, int h, const std::vector<uint8_t>& data) {
        return TileCodec::decodeTileIntoCanvas(static_cast<uint16_t>(x), static_cast<uint16_t>(y), static_cast<uint16_t>(w),
                                               static_cast<uint16_t>(h), TileEncoding::Copy, data.data(), data.size(), canvas.data(), W, H);
    };
    const int moves[][2] = { {0, 7}, {0, -7}, {5, 0}, {-5, 0}, {3, 9}, {-3, 9}, {3, -9}, {-3, -9}, {0, 0} };
    for (const auto& m : moves) {
        std::vector<uint8_t> canvas = page, want = page;
        for (int y = 0; y < 60; ++y) {
            std::memcpy(&want[((y + 10) * W + 10) * 4], &page[((y + 10 + m[1]) * W + 10 + m[0]) * 4], 70 * 4);
        }
        TEST_ASSERT(decode(canvas, 10, 10, 70, 60, tileCopyFrom(static_cast<uint16_t>(10 + m[0]), static_cast<uint16_t>(10 + m[1]))));
        TEST_ASSERT(canvas == want);
    }
    std::vector<uint8_t> canvas = page;
    const uint16_t outside[][2] = { {W - 31, 0}, {0, H - 31}, {W, 0}, {0, H}, {65535, 0}, {0, 65535}, {65535, 65535} };
    for (const auto& s : outside) TEST_ASSERT(!decode(canvas, 0, 0, 32, 32, tileCopyFrom(s[0], s[1])));
    TEST_ASSERT(!decode(canvas, W - 31, 0, 32, 32, tileCopyFrom(0, 0)));
    TEST_ASSERT(!decode(canvas, 0, H - 31, 32, 32, tileCopyFrom(0, 0)));
    TEST_ASSERT(!decode(canvas, 65535, 65535, 65535, 65535, tileCopyFrom(0, 0)));
    TEST_ASSERT(!decode(canvas, 0, 0, 0, 32, tileCopyFrom(4, 4)));
    for (size_t size : {0u, 1u, 3u, 5u, 4096u}) TEST_ASSERT(!decode(canvas, 0, 0, 32, 32, std::vector<uint8_t>(size, 1)));
    TEST_ASSERT(!TileCodec::decodeTileIntoCanvas(0, 0, 32, 32, TileEncoding::Copy, nullptr, 4, canvas.data(), W, H));
    TEST_ASSERT(canvas == page);
}

// A virtual display with a picture we draw, captured as a host does, and what its viewer then shows
struct TileStream {
    int w, h;
    uint32_t id = 0;
    ScreenCapturer capturer;
    std::vector<uint8_t> shown;
    size_t bytes = 0;
    int copies = 0;
    bool keyframe = false;
    TileStream(int width, int height) : w(width), h(height) {
        TEST_ASSERT(VirtualDisplayManager::instance().createVirtualDisplay(static_cast<uint32_t>(w), static_cast<uint32_t>(h), 60, false, &id));
        select();
    }
    ~TileStream() { VirtualDisplayManager::instance().destroyVirtualDisplay(id); }
    void select() {
        for (const auto& m : capturer.enumerateMonitors()) {
            if (m.isVirtual && m.virtualId == id) TEST_ASSERT(capturer.selectMonitor(m.index));
        }
        shown.assign(static_cast<size_t>(w) * h * 4, 0);
    }
    // True when the viewer ends up with exactly this picture
    bool send(const std::vector<uint8_t>& picture, bool refresh = false) {
        std::vector<EncodedTile> tiles;
        CursorState cursor;
        if (!VirtualDisplayManager::instance().drawForTest(id, picture) ||
            !capturer.captureDirtyTiles(refresh, QualityPreset::Ultra, tiles, keyframe, cursor)) return false;
        bytes = 0;
        copies = 0;
        bool ok = true, pixels = false;
        for (const auto& t : tiles) {
            if (t.encoding == TileEncoding::Copy) { ++copies; ok = ok && !pixels; }
            else pixels = true;
            bytes += sizeof(TileHeader) + t.data.size();
            ok = ok && TileCodec::decodeTileIntoCanvas(t, shown.data(), w, h);
        }
        return ok && shown == picture;
    }
};

void testScrollSendsMoves() {
    std::cout << "[TILES] a scrolled page is moved, not sent again...\n" << std::flush;
    const int W = 1000, H = 700;   // the last row and column of tiles are cut off
    TileStream s(W, H);
    TEST_ASSERT(s.send(tilePage(W, H, 2000)) && s.keyframe && s.copies == 0);
    const size_t whole = s.bytes;
    int top = 2000;
    for (int by : {48, 48, 3, 131, -48, -7, -200, 64, -64, 400}) {
        top += by;
        TEST_ASSERT(s.send(tilePage(W, H, top)) && !s.keyframe && s.copies > 0);
        if (std::abs(by) <= 64) TEST_ASSERT(s.bytes * 3 < whole);
    }
    TEST_ASSERT(s.send(tilePage(W, H, top)) && s.bytes == 0);   // nothing changed

    // A bar that stays, over a page that scrolls
    auto withBar = [&](int at) {
        auto f = tilePage(W, H, at);
        std::memset(f.data(), 90, static_cast<size_t>(W) * 70 * 4);
        for (size_t i = 3; i < static_cast<size_t>(W) * 70 * 4; i += 4) f[i] = 255;
        return f;
    };
    TEST_ASSERT(s.send(withBar(top)));
    TEST_ASSERT(s.send(withBar(top + 33)) && s.copies > 0);
    TEST_ASSERT(s.send(withBar(top - 20)) && s.copies > 0);

    // A window dragged over a still page, in every direction
    const auto window = tilePage(500, 400, 9000);
    auto withWindow = [&](int x, int y) {
        auto f = tilePage(W, H, 2000);
        for (int r = 0; r < 400; ++r) std::memcpy(&f[(static_cast<size_t>(y + r) * W + x) * 4], &window[static_cast<size_t>(r) * 500 * 4], 500 * 4);
        return f;
    };
    int x = 200, y = 150;
    TEST_ASSERT(s.send(withWindow(x, y)));
    const int drags[][2] = { {17, 9}, {-17, 9}, {17, -9}, {-17, -9}, {30, 0}, {-30, 0}, {64, 64}, {-64, -64} };
    for (const auto& d : drags) {
        x += d[0];
        y += d[1];
        TEST_ASSERT(s.send(withWindow(x, y)) && s.copies > 0);
    }

    // The viewer may have nothing to copy from: a full refresh, another screen, another size
    TEST_ASSERT(s.send(tilePage(W, H, 3000)));
    TEST_ASSERT(s.send(tilePage(W, H, 3048), true) && s.keyframe && s.copies == 0);
    TEST_ASSERT(s.send(tilePage(W, H, 3096)) && s.copies > 0);
    s.select();
    TEST_ASSERT(s.send(tilePage(W, H, 3144)) && s.keyframe && s.copies == 0);
    s.w = 980;   // as many tiles as before
    s.h = 690;
    s.shown.assign(static_cast<size_t>(s.w) * s.h * 4, 0);
    TEST_ASSERT(VirtualDisplayManager::instance().setVirtualDisplayMode(s.id, 980, 690, 60));
    TEST_ASSERT(s.send(tilePage(980, 690, 3192)) && s.keyframe && s.copies == 0);
}

// The viewer moves what it shows before it draws the frame's other tiles, whatever their order, and refuses a made-up move
void testViewerAppliesCopiesFirst() {
    std::cout << "[TILES] the viewer applies moves first...\n" << std::flush;
    const int W = 128, H = 128;
    FixHHost me(4994);
    TEST_ASSERT(me.net->startViewerOnly());
    FixHListener l;
    FixHWire host;
    TEST_ASSERT(fixL_ConnectToFake(*me.net, l, host));
    struct Tile { uint16_t x, y, w, h; TileEncoding encoding; std::vector<uint8_t> data; };
    auto send = [&](const std::vector<Tile>& tiles) {
        ByteWriter w;
        w.writeU16(W);
        w.writeU16(H);
        w.writeU16(static_cast<uint16_t>(tiles.size()));
        for (const auto& t : tiles) {
            const TileHeader th{ t.x, t.y, t.w, t.h, static_cast<uint8_t>(t.encoding), static_cast<uint32_t>(t.data.size()) };
            w.writeBytes(&th, sizeof(th));
            w.writeBytes(t.data.data(), t.data.size());
        }
        TEST_ASSERT(host.send(PacketType::VIDEO_FRAME_TILES, w.buffer()));
    };
    const std::vector<uint8_t> before = tilePhoto(W, H), fresh(static_cast<size_t>(W) * 64 * 4, 255);
    std::vector<uint8_t> want = before;
    std::memcpy(want.data(), &before[static_cast<size_t>(W) * 64 * 4], static_cast<size_t>(W) * 64 * 4);
    std::memcpy(&want[static_cast<size_t>(W) * 64 * 4], fresh.data(), fresh.size());
    send({ {0, 0, W, H, TileEncoding::RawBGRA, before} });
    send({ {0, 64, W, 64, TileEncoding::RawBGRA, fresh}, {0, 0, W, 64, TileEncoding::Copy, tileCopyFrom(0, 64)} });
    send({ {0, 0, 64, 64, TileEncoding::Copy, tileCopyFrom(65, 0)}, {0, 0, 64, 64, TileEncoding::Copy, tileCopyFrom(65535, 65535)},
           {0, 0, 64, 64, TileEncoding::Copy, {1, 0, 1}} });
    std::vector<uint8_t> got;
    int w = 0, h = 0;
    uint64_t seq = 0;
    CursorState cursor;
    TEST_ASSERT(fixHWait([&] { me.net->copyLatestViewerFrame(seq, got, w, h, cursor); return seq >= 3; }));
    TEST_ASSERT(got == want);
    me.net->disconnectViewer();
}

// Whether a tile goes out as text (lossless) or as a photo is the same as when both are tried on all of it
void testTileEncodingChoice() {
    std::cout << "[TILES] text stays sharp, photos stay small...\n" << std::flush;
    const int W = 512, H = 256;
    const auto text = tilePage(W, H, 0), photo = tilePhoto(W, H);
    auto mixed = [&](int photoCols, int photoRows) {
        auto f = text;
        for (int y = 0; y < photoRows; ++y) std::memcpy(&f[static_cast<size_t>(y) * W * 4], &photo[static_cast<size_t>(y) * W * 4], static_cast<size_t>(photoCols) * 4);
        return f;
    };
    std::vector<std::vector<uint8_t>> pictures = { text, photo };
    for (int part : {1, 2, 3, 4, 6, 7}) {
        pictures.push_back(mixed(W * part / 8, H));
        pictures.push_back(mixed(W, H * part / 8));
    }
    for (const auto& p : pictures) {
        const size_t zstd = TileCodec::compressZstd(p.data(), p.size(), 1).size();
        for (const auto& [preset, percent, quality] : { std::tuple(QualityPreset::Ultra, 45, 89), std::tuple(QualityPreset::Balanced, 22, 75) }) {
            const size_t jpeg = TileCodec::encodeJpeg(p.data(), W, H, quality).size();
            const bool lossless = zstd <= p.size() * static_cast<size_t>(percent) / 100 || zstd <= jpeg;
            const EncodedTile t = TileCodec::encodeRect(0, 0, W, H, p.data(), preset);
            TEST_ASSERT(t.encoding == (lossless ? TileEncoding::Zstd : TileEncoding::Jpeg));
            TEST_ASSERT(t.data.size() == (lossless ? zstd : jpeg));
        }
    }
    TEST_ASSERT(TileCodec::encodeRect(0, 0, W, H, text.data(), QualityPreset::Balanced).encoding == TileEncoding::Zstd);
    TEST_ASSERT(TileCodec::encodeRect(0, 0, W, H, photo.data(), QualityPreset::Ultra).encoding == TileEncoding::Jpeg);
}

// Channels keep their places through a JPEG, the padding byte does not matter, and what comes back is opaque
void testJpegColours() {
    std::cout << "[TILES] JPEG colours...\n" << std::flush;
    std::vector<uint8_t> px(70 * 50 * 4), out;
    for (size_t i = 0; i < px.size(); i += 4) { px[i] = 20; px[i + 1] = 120; px[i + 2] = 230; px[i + 3] = static_cast<uint8_t>(i); }
    const auto jpeg = TileCodec::encodeJpeg(px.data(), 70, 50, 90);
    int w = 0, h = 0, wrong = 0;
    TEST_ASSERT(TileCodec::decodeJpeg(jpeg.data(), jpeg.size(), out, w, h) && w == 70 && h == 50);
    std::vector<uint8_t> canvas(px.size(), 0);
    TEST_ASSERT(TileCodec::decodeJpegIntoCanvas(jpeg.data(), jpeg.size(), canvas.data(), 70, 50, 0, 0, 70, 50));
    for (const auto* p : { &out, &canvas }) {
        for (size_t i = 0; i < p->size(); i += 4) {
            wrong += std::abs((*p)[i] - 20) > 4 || std::abs((*p)[i + 1] - 120) > 4 || std::abs((*p)[i + 2] - 230) > 4 || (*p)[i + 3] != 255;
        }
    }
    TEST_ASSERT(wrong == 0);
}

void testTiles() {
    testCopyTileDecode();
    testScrollSendsMoves();
    testViewerAppliesCopiesFirst();
    testTileEncodingChoice();
    testJpegColours();
}
