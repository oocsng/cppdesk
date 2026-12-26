#include "canvas_d2d.hpp"

#include "theme.hpp"
#include "ui_font.hpp"

#include <dwrite_3.h>
#include <string>

namespace cppdesk::ui {

namespace {

D2D1_COLOR_F d2dColor(Color c) {
    return D2D1::ColorF(c.r, c.g, c.b, c.a);
}

D2D1_RECT_F d2dRect(Rect r) {
    return D2D1::RectF(r.left, r.top, r.right, r.bottom);
}

D2D1_MATRIX_3X2_F d2dMatrix(const Transform2D& t) {
    D2D1_MATRIX_3X2_F m;
    m._11 = t.m11;
    m._12 = t.m12;
    m._21 = t.m21;
    m._22 = t.m22;
    m._31 = t.dx;
    m._32 = t.dy;
    return m;
}

std::wstring widen(std::string_view utf8) {
    if (utf8.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), nullptr, 0);
    std::wstring w(static_cast<size_t>(std::max(len, 0)), L'\0');
    if (len > 0) MultiByteToWideChar(CP_UTF8, 0, utf8.data(), static_cast<int>(utf8.size()), w.data(), len);
    return w;
}

template <typename T>
void release(T*& p) {
    if (p) {
        p->Release();
        p = nullptr;
    }
}

struct BuiltInFont {
    IDWriteFontCollection* fonts = nullptr;
    std::wstring family;   // Windows versions name a variable font differently, so it is read back
};

// The built-in Inter, kept until the app ends. Empty before Windows 10 1703, which cannot load a font from memory.
const BuiltInFont& builtInFont(IDWriteFactory* dwrite) {
    static const BuiltInFont* const font = [dwrite] {
        auto* out = new BuiltInFont;
        IDWriteFactory5* factory = nullptr;
        if (FAILED(dwrite->QueryInterface(__uuidof(IDWriteFactory5), reinterpret_cast<void**>(&factory)))) return out;
        IDWriteInMemoryFontFileLoader* loader = nullptr;
        IDWriteFontFile* data = nullptr;
        IDWriteFontSetBuilder1* builder = nullptr;
        IDWriteFontSet* set = nullptr;
        IDWriteFontCollection1* fonts = nullptr;
        IDWriteFontFamily1* family = nullptr;
        IDWriteLocalizedStrings* names = nullptr;
        wchar_t name[128] = {};
        if (SUCCEEDED(factory->CreateInMemoryFontFileLoader(&loader)) && SUCCEEDED(factory->RegisterFontFileLoader(loader)) &&
            SUCCEEDED(loader->CreateInMemoryFontFileReference(factory, kUiFont, static_cast<UINT32>(uiFontSize()), nullptr, &data)) &&
            SUCCEEDED(factory->CreateFontSetBuilder(&builder)) && SUCCEEDED(builder->AddFontFile(data)) &&
            SUCCEEDED(builder->CreateFontSet(&set)) && SUCCEEDED(factory->CreateFontCollectionFromFontSet(set, &fonts)) &&
            SUCCEEDED(fonts->GetFontFamily(0, &family)) && SUCCEEDED(family->GetFamilyNames(&names)) &&
            SUCCEEDED(names->GetString(0, name, 128))) {
            out->family = name;
            out->fonts = fonts;
            fonts = nullptr;
        }
        release(names);
        release(family);
        release(fonts);
        release(set);
        release(builder);
        release(data);
        release(loader);   // the factory keeps it while it is registered
        release(factory);
        return out;
    }();
    return *font;
}

} // namespace

D2DCanvas::D2DCanvas(ID2D1Factory* d2d, IDWriteFactory* dwrite) : d2d_(d2d), dwrite_(dwrite) {
    if (d2d_) {
        constexpr D2D1_CAP_STYLE cap = D2D1_CAP_STYLE_ROUND;
        d2d_->CreateStrokeStyle(D2D1::StrokeStyleProperties(cap, cap, cap, D2D1_LINE_JOIN_ROUND), nullptr, 0, &round_);
    }
    if (!dwrite_) return;
    const BuiltInFont& inter = builtInFont(dwrite_);
    const wchar_t* const ui = inter.fonts ? inter.family.c_str() : L"Segoe UI";
    struct Spec { const wchar_t* family; theme::type::Style style; float lineHeight; };
    const Spec specs[10] = {
        { ui, theme::type::hero, 0.0f },                  // HeroId
        { ui, theme::type::heading, 0.0f },               // Heading
        { ui, theme::type::subheading, 0.0f },            // Subheading
        { ui, theme::type::body, 0.0f },                  // Body
        { ui, theme::type::bodyBold, 0.0f },              // BodyBold
        { ui, theme::type::caption, 0.0f },               // Small
        { L"Consolas", theme::type::mono, 0.0f },         // Mono
        { ui, theme::type::tooltip, 1.33f },              // Tooltip
        { ui, theme::type::title, 0.0f },                 // Title
        { ui, theme::type::body, 1.45f },                 // Chat
    };
    for (size_t i = 0; i < formats_.size(); ++i) {
        dwrite_->CreateTextFormat(specs[i].family, specs[i].family == ui ? inter.fonts : nullptr, static_cast<DWRITE_FONT_WEIGHT>(specs[i].style.weight),
                                  DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, specs[i].style.size, L"en-us",
                                  &formats_[i]);
        if (formats_[i]) {
            const bool wrap = specs[i].lineHeight > 0.0f;
            formats_[i]->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
            if (wrap && inter.fonts) {   // Inter's own lines are too close together to read as a paragraph
                const float lh = specs[i].lineHeight;
                formats_[i]->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, specs[i].style.size * lh,
                                            specs[i].style.size * (0.865f + (lh - 1.0f) * 0.5f));
            }
        }
    }
    // Every digit as wide as the next, so a changing number does not shift
    if (inter.fonts && SUCCEEDED(dwrite_->CreateTypography(&digits_))) digits_->AddFontFeature({ DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1 });
}

D2DCanvas::~D2DCanvas() {
    detach();
    for (auto& kv : texts_) release(kv.second.text);
    for (auto*& f : formats_) release(f);
    release(digits_);
    release(round_);
}

void D2DCanvas::attach(ID2D1RenderTarget* rt, float /*dpiScale*/) {
    detach();
    rt_ = rt;
    if (rt_) rt_->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush_);
}

void D2DCanvas::detach() {
    if (inFrame_ && rt_) {
        unwindState();
        rt_->EndDraw();
        inFrame_ = false;
    }
    for (auto& kv : images_) release(kv.second.bitmap);
    images_.clear();
    release(brush_);
    rt_ = nullptr;
    transform_ = Transform2D::identity();
    stack_.clear();
}

bool D2DCanvas::consumeRecreateNeeded() {
    bool r = recreateNeeded_;
    recreateNeeded_ = false;
    return r;
}

ID2D1SolidColorBrush* D2DCanvas::brush(Color c) {
    if (brush_) brush_->SetColor(d2dColor(c));
    return brush_;
}

void D2DCanvas::unwindState() {
    while (!stack_.empty()) {
        const Pushed kind = stack_.back();
        stack_.pop_back();
        if (kind == Pushed::Clip) rt_->PopAxisAlignedClip();
        else if (kind == Pushed::Circle) closeCircle();
        else if (kind == Pushed::Opacity) rt_->PopLayer();
    }
}

void D2DCanvas::beginFrame(float, float, Color clear) {
    if (!rt_) return;
    transform_ = Transform2D::identity();
    stack_.clear();
    rt_->BeginDraw();
    inFrame_ = true;
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    rt_->Clear(d2dColor(clear));
}

void D2DCanvas::endFrame() {
    if (!rt_ || !inFrame_) return;
    // A draw function that returned early may have left state pushed; Direct2D requires it popped.
    unwindState();
    rt_->SetTransform(D2D1::Matrix3x2F::Identity());
    HRESULT hr = rt_->EndDraw();
    inFrame_ = false;
    if (hr == D2DERR_RECREATE_TARGET) recreateNeeded_ = true;
    if (++frame_ % 64 == 0) {
        std::erase_if(texts_, [this](auto& kv) {
            const bool old = frame_ - kv.second.usedAt > 64;
            if (old) release(kv.second.text);
            return old;
        });
    }
}

void D2DCanvas::fillRect(Rect r, Color c) {
    if (rt_ && brush_) rt_->FillRectangle(d2dRect(r), brush(c));
}

void D2DCanvas::fillRoundRect(Rect r, float radius, Color c) {
    if (rt_ && brush_) rt_->FillRoundedRectangle(D2D1::RoundedRect(d2dRect(r), radius, radius), brush(c));
}

void D2DCanvas::strokeRoundRect(Rect r, float radius, Color c, float width) {
    if (rt_ && brush_) rt_->DrawRoundedRectangle(D2D1::RoundedRect(d2dRect(r), radius, radius), brush(c), width);
}

void D2DCanvas::fillEllipse(float cx, float cy, float rx, float ry, Color c) {
    if (rt_ && brush_) rt_->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush(c));
}

void D2DCanvas::strokeEllipse(float cx, float cy, float rx, float ry, Color c, float width) {
    if (rt_ && brush_) rt_->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rx, ry), brush(c), width);
}

void D2DCanvas::drawLine(float x0, float y0, float x1, float y1, Color c, float width) {
    if (rt_ && brush_) rt_->DrawLine(D2D1::Point2F(x0, y0), D2D1::Point2F(x1, y1), brush(c), width);
}

ID2D1PathGeometry* D2DCanvas::buildGeometry(const Path& p, bool filled) const {
    if (!d2d_ || p.segments().empty()) return nullptr;
    ID2D1PathGeometry* geo = nullptr;
    if (FAILED(d2d_->CreatePathGeometry(&geo)) || !geo) return nullptr;
    ID2D1GeometrySink* sink = nullptr;
    if (FAILED(geo->Open(&sink)) || !sink) {
        geo->Release();
        return nullptr;
    }
    const D2D1_FIGURE_BEGIN begin = filled ? D2D1_FIGURE_BEGIN_FILLED : D2D1_FIGURE_BEGIN_HOLLOW;
    bool open = false;
    for (const auto& s : p.segments()) {
        switch (s.type) {
            case Path::SegmentType::Move:
                if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
                sink->BeginFigure(D2D1::Point2F(s.x, s.y), begin);
                open = true;
                break;
            case Path::SegmentType::Line:
                if (open) sink->AddLine(D2D1::Point2F(s.x, s.y));
                break;
            case Path::SegmentType::Arc:
                if (open) {
                    sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(s.x, s.y), D2D1::SizeF(s.radius, s.radius), 0.0f,
                                                  s.clockwise ? D2D1_SWEEP_DIRECTION_CLOCKWISE
                                                              : D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                                  s.largeArc ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
                }
                break;
            case Path::SegmentType::Close:
                if (open) sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                open = false;
                break;
        }
    }
    if (open) sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    sink->Release();
    return geo;
}

void D2DCanvas::fillPath(const Path& p, Color c) {
    if (!rt_ || !brush_) return;
    if (ID2D1PathGeometry* geo = buildGeometry(p, true)) {
        rt_->FillGeometry(geo, brush(c));
        geo->Release();
    }
}

void D2DCanvas::strokePath(const Path& p, Color c, float width) {
    if (!rt_ || !brush_) return;
    if (ID2D1PathGeometry* geo = buildGeometry(p, false)) {
        rt_->DrawGeometry(geo, brush(c), width, round_);
        geo->Release();
    }
}

void D2DCanvas::drawText(std::string_view utf8, Rect r, FontRole font, Color c, HAlign h, VAlign v) {
    if (!rt_ || !brush_) return;
    if (IDWriteTextLayout* text = layout(utf8, font, r.width(), r.height(), h, v)) {
        rt_->DrawTextLayout(D2D1::Point2F(r.left, r.top), text, brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
}

IDWriteTextLayout* D2DCanvas::layout(std::string_view utf8, FontRole font, float width, float height, HAlign h, VAlign v) {
    if (!dwrite_ || !format(font) || utf8.empty()) return nullptr;
    const struct { float w, h; int32_t font, ha, va; } how{ width, height, static_cast<int32_t>(font), static_cast<int32_t>(h), static_cast<int32_t>(v) };
    std::string key(reinterpret_cast<const char*>(&how), sizeof(how));
    key += utf8;
    if (const auto it = texts_.find(key); it != texts_.end()) {
        it->second.usedAt = frame_;
        return it->second.text;
    }
    const std::wstring w = widen(utf8);
    IDWriteTextLayout* text = nullptr;
    if (FAILED(dwrite_->CreateTextLayout(w.c_str(), static_cast<UINT32>(w.size()), format(font), width, height, &text))) return nullptr;
    for (UINT32 i = 0; digits_ && i < w.size(); ++i) {   // digits only: the feature widens hyphens and brackets too
        const UINT32 start = i;
        while (i < w.size() && w[i] >= L'0' && w[i] <= L'9') ++i;
        if (i > start) text->SetTypography(digits_, { start, i - start });
    }
    text->SetTextAlignment(h == HAlign::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
                           : h == HAlign::Trailing ? DWRITE_TEXT_ALIGNMENT_TRAILING
                           : DWRITE_TEXT_ALIGNMENT_LEADING);
    text->SetParagraphAlignment(v == VAlign::Top ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR
                                : v == VAlign::Bottom ? DWRITE_PARAGRAPH_ALIGNMENT_FAR
                                : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    texts_.emplace(std::move(key), TextEntry{ text, frame_ });
    return text;
}

float D2DCanvas::measureTextWidth(std::string_view utf8, FontRole font) {
    IDWriteTextLayout* text = layout(utf8, font, 100000.0f, 1000.0f);
    if (!text) return 0.0f;
    DWRITE_TEXT_METRICS m{};
    text->GetMetrics(&m);
    return m.widthIncludingTrailingWhitespace;
}

Point D2DCanvas::measureTextBlock(std::string_view utf8, FontRole font, float maxWidth) {
    IDWriteTextLayout* text = layout(utf8, font, maxWidth, 1000.0f);
    if (!text) return Point{};
    DWRITE_TEXT_METRICS m{};
    text->GetMetrics(&m);
    return Point{ m.width, m.height };
}

ImageId D2DCanvas::createImage(int width, int height, bool opaque) {
    if (!rt_ || width <= 0 || height <= 0) return {};
    ImageEntry e;
    D2D1_BITMAP_PROPERTIES props =
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,
                                                 opaque ? D2D1_ALPHA_MODE_IGNORE : D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(rt_->CreateBitmap(D2D1::SizeU(width, height), props, &e.bitmap)) || !e.bitmap) return {};
    e.width = width;
    e.height = height;
    ImageId id{ nextImage_++ };
    images_[id.value] = e;
    return id;
}

void D2DCanvas::updateImage(ImageId id, const uint8_t* bgra, int pitch, Rect dirty) {
    auto it = images_.find(id.value);
    if (it == images_.end() || !bgra || pitch <= 0) return;
    const ImageEntry& e = it->second;
    // Clamp the dirty rectangle to the bitmap so a stale rectangle can never read or write out of bounds.
    UINT32 l = static_cast<UINT32>(std::clamp(static_cast<int>(dirty.left), 0, e.width));
    UINT32 t = static_cast<UINT32>(std::clamp(static_cast<int>(dirty.top), 0, e.height));
    UINT32 r = static_cast<UINT32>(std::clamp(static_cast<int>(std::ceil(dirty.right)), 0, e.width));
    UINT32 b = static_cast<UINT32>(std::clamp(static_cast<int>(std::ceil(dirty.bottom)), 0, e.height));
    if (r <= l || b <= t) return;
    D2D1_RECT_U dst = D2D1::RectU(l, t, r, b);
    const uint8_t* src = bgra + static_cast<size_t>(t) * pitch + static_cast<size_t>(l) * 4;
    e.bitmap->CopyFromMemory(&dst, src, static_cast<UINT32>(pitch));
}

void D2DCanvas::drawImage(ImageId id, Rect dst, float opacity) {
    auto it = images_.find(id.value);
    if (!rt_ || it == images_.end()) return;
    rt_->DrawBitmap(it->second.bitmap, d2dRect(dst), opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
}

void D2DCanvas::destroyImage(ImageId id) {
    auto it = images_.find(id.value);
    if (it == images_.end()) return;
    release(it->second.bitmap);
    images_.erase(it);
}

void D2DCanvas::pushClip(Rect r) {
    if (!rt_) return;
    rt_->PushAxisAlignedClip(d2dRect(r), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    stack_.push_back(Pushed::Clip);
}

// A layer cut to a circle would lose the ClearType of the text in it. So what is there now is kept, the drawing goes
// straight to the target, and popClip puts the kept picture back around the circle.
void D2DCanvas::pushClipCircle(float cx, float cy, float r) {
    if (!rt_) return;
    D2D1_BITMAP_PROPERTIES props = D2D1::BitmapProperties(rt_->GetPixelFormat());
    rt_->GetDpi(&props.dpiX, &props.dpiY);
    if (SUCCEEDED(rt_->CreateBitmap(rt_->GetPixelSize(), props, &around_)) && SUCCEEDED(around_->CopyFromRenderTarget(nullptr, rt_, nullptr))) {
        circle_ = D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r);
        stack_.push_back(Pushed::Circle);
    } else {
        release(around_);
        pushClip({ 0.0f, 0.0f, 0.0f, 0.0f });   // rather nothing than everything
    }
}

void D2DCanvas::closeCircle() {
    const D2D1_SIZE_F size = rt_->GetSize();
    ID2D1RectangleGeometry* all = nullptr;
    ID2D1EllipseGeometry* circle = nullptr;
    ID2D1GeometryGroup* outside = nullptr;
    ID2D1BitmapBrush* kept = nullptr;
    d2d_->CreateRectangleGeometry(D2D1::RectF(0.0f, 0.0f, size.width, size.height), &all);
    d2d_->CreateEllipseGeometry(circle_, &circle);
    ID2D1Geometry* parts[2] = { all, circle };
    if (all && circle && SUCCEEDED(d2d_->CreateGeometryGroup(D2D1_FILL_MODE_ALTERNATE, parts, 2, &outside)) &&
        SUCCEEDED(rt_->CreateBitmapBrush(around_, &kept))) {
        rt_->SetTransform(D2D1::Matrix3x2F::Identity());
        rt_->FillGeometry(outside, kept);
        rt_->SetTransform(d2dMatrix(transform_));
    }
    release(kept);
    release(outside);
    release(circle);
    release(all);
    release(around_);
}

bool D2DCanvas::circleIsSlow() const {
    if (!rt_) return false;
    const D2D1_SIZE_U px = rt_->GetPixelSize();
    return static_cast<size_t>(px.width) * px.height > kSlowCirclePixels && !rt_->IsSupported(D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_HARDWARE));
}

void D2DCanvas::popClip() {
    if (!rt_ || stack_.empty() || (stack_.back() != Pushed::Clip && stack_.back() != Pushed::Circle)) return;
    if (stack_.back() == Pushed::Clip) rt_->PopAxisAlignedClip();
    else closeCircle();
    stack_.pop_back();
}

void D2DCanvas::pushOpacity(float opacity) {
    if (!rt_) return;
    ID2D1Layer* layer = nullptr;
    if (FAILED(rt_->CreateLayer(nullptr, &layer)) || !layer) {
        stack_.push_back(Pushed::OpacityNoop);
        return;
    }
    rt_->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                         D2D1::IdentityMatrix(), std::clamp(opacity, 0.0f, 1.0f)),
                   layer);
    layer->Release();   // the render target holds its own reference while the layer is pushed
    stack_.push_back(Pushed::Opacity);
}

void D2DCanvas::popOpacity() {
    if (!rt_ || stack_.empty()) return;
    if (stack_.back() == Pushed::Opacity) {
        rt_->PopLayer();
        stack_.pop_back();
    } else if (stack_.back() == Pushed::OpacityNoop) {
        stack_.pop_back();
    }
}

void D2DCanvas::setTransform(const Transform2D& t) {
    transform_ = t;
    if (rt_) rt_->SetTransform(d2dMatrix(t));
}

} // namespace cppdesk::ui
