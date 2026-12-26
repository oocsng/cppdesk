#include "canvas_cairo.hpp"

#include "theme.hpp"
#include "ui_font.hpp"

#include <fontconfig/fontconfig.h>
#include <sys/mman.h>
#include <unistd.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace cppdesk::ui {

namespace {

constexpr float kPi = 3.14159265358979f;

cairo_matrix_t toCairo(const Transform2D& t) {
    cairo_matrix_t m;
    cairo_matrix_init(&m, t.m11, t.m12, t.m21, t.m22, t.dx, t.dy);
    return m;
}

// Angle swept going clockwise on screen (increasing angle, y down) from a0 to a1, in (0, 2pi].
float clockwiseSweep(float a0, float a1) {
    float s = a1 - a0;
    while (s <= 0.0f) s += 2.0f * kPi;
    while (s > 2.0f * kPi) s -= 2.0f * kPi;
    return s;
}

// Fontconfig takes a font by its path only, so the built-in Inter is offered as a file in memory that stays open.
void addBuiltInFont() {
    static const bool added = [] {
        const int fd = memfd_create("InterVariable.ttf", MFD_CLOEXEC);
        size_t done = 0;
        while (fd >= 0 && done < uiFontSize()) {
            const ssize_t n = write(fd, kUiFont + done, uiFontSize() - done);
            if (n <= 0) {
                close(fd);
                return false;
            }
            done += static_cast<size_t>(n);
        }
        const std::string path = "/proc/self/fd/" + std::to_string(fd);
        return fd >= 0 && FcConfigAppFontAddFile(nullptr, reinterpret_cast<const FcChar8*>(path.c_str())) == FcTrue;
    }();
    (void)added;   // without it the next family in the list is used
}

} // namespace

CairoCanvas::CairoCanvas() {
    addBuiltInFont();
    // Then Segoe UI and Consolas, so a Linux box that has them looks like Windows; then close relatives.
    const char* uiFamilies = "Inter Variable,Segoe UI,Inter,Noto Sans,Ubuntu,Cantarell,DejaVu Sans,Sans";
    const char* monoFamilies = "Consolas,DejaVu Sans Mono,Noto Sans Mono,Monospace";
    const theme::type::Style styles[10] = { theme::type::hero, theme::type::heading, theme::type::subheading,
                                            theme::type::body, theme::type::bodyBold, theme::type::caption,
                                            theme::type::mono, theme::type::tooltip, theme::type::title, theme::type::body };
    for (size_t i = 0; i < fonts_.size(); ++i) {
        fonts_[i] = pango_font_description_new();
        const bool mono = i == static_cast<size_t>(FontRole::Mono);
        pango_font_description_set_family(fonts_[i], mono ? monoFamilies : uiFamilies);
        // Fontconfig 2.13 (Ubuntu 22.04) offers a variable font's regular weight only, and thickens it when bold is asked
        // for. So Inter gets its weight from the variation, and never more than semi-bold is asked for.
        pango_font_description_set_weight(fonts_[i], static_cast<PangoWeight>(mono ? styles[i].weight : std::min(styles[i].weight, 600)));
        if (!mono) pango_font_description_set_variations(fonts_[i], ("wght=" + std::to_string(styles[i].weight)).c_str());
        pango_font_description_set_absolute_size(fonts_[i], styles[i].size * PANGO_SCALE);
    }
    measureSurface_ = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, 1, 1);
    measureCr_ = cairo_create(measureSurface_);
}

CairoCanvas::~CairoCanvas() {
    detach();
    for (auto* f : fonts_) pango_font_description_free(f);
    cairo_destroy(measureCr_);
    cairo_surface_destroy(measureSurface_);
}

void CairoCanvas::attach(cairo_surface_t* target, float dpiScale) {
    detach();
    target_ = target;
    scale_ = dpiScale > 0.0f ? dpiScale : 1.0f;
    // Measure at the scale text is drawn at, so hinting matches.
    cairo_identity_matrix(measureCr_);
    cairo_scale(measureCr_, scale_, scale_);
}

void CairoCanvas::detach() {
    if (cr_) endFrame();
    for (auto& kv : images_) cairo_surface_destroy(kv.second.surface);
    images_.clear();
    target_ = nullptr;
    transform_ = Transform2D::identity();
    stack_.clear();
    around_ = std::vector<uint8_t>();   // = {} would keep the memory
}

void CairoCanvas::beginFrame(float, float, Color clear) {
    if (!target_) return;
    if (cr_) endFrame();
    cr_ = cairo_create(target_);
    transform_ = Transform2D::identity();
    stack_.clear();
    setTransform(transform_);
    cairo_save(cr_);
    cairo_set_operator(cr_, CAIRO_OPERATOR_SOURCE);
    setColor(clear);
    cairo_paint(cr_);
    cairo_restore(cr_);
}

void CairoCanvas::endFrame() {
    if (!cr_) return;
    while (!stack_.empty()) pop(stack_.back().first, stack_.back().second);
    cairo_destroy(cr_);
    cr_ = nullptr;
    cairo_surface_flush(target_);
}

void CairoCanvas::setColor(Color c) {
    cairo_set_source_rgba(cr_, c.r, c.g, c.b, c.a);
}

void CairoCanvas::fillRect(Rect r, Color c) {
    if (!cr_) return;
    cairo_rectangle(cr_, r.left, r.top, r.right - r.left, r.bottom - r.top);
    setColor(c);
    cairo_fill(cr_);
}

void CairoCanvas::roundRectPath(Rect r, float radius) {
    const float w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0.0f || h <= 0.0f) return;
    radius = std::clamp(radius, 0.0f, std::min(w, h) / 2.0f);
    cairo_new_sub_path(cr_);
    cairo_arc(cr_, r.right - radius, r.top + radius, radius, -kPi / 2, 0);
    cairo_arc(cr_, r.right - radius, r.bottom - radius, radius, 0, kPi / 2);
    cairo_arc(cr_, r.left + radius, r.bottom - radius, radius, kPi / 2, kPi);
    cairo_arc(cr_, r.left + radius, r.top + radius, radius, kPi, 3 * kPi / 2);
    cairo_close_path(cr_);
}

void CairoCanvas::fillRoundRect(Rect r, float radius, Color c) {
    if (!cr_) return;
    roundRectPath(r, radius);
    setColor(c);
    cairo_fill(cr_);
}

void CairoCanvas::strokeRoundRect(Rect r, float radius, Color c, float width) {
    if (!cr_) return;
    roundRectPath(r, radius);
    setColor(c);
    cairo_set_line_width(cr_, width);
    cairo_stroke(cr_);
}

void CairoCanvas::fillEllipse(float cx, float cy, float rx, float ry, Color c) {
    if (!cr_ || rx <= 0.0f || ry <= 0.0f) return;
    cairo_save(cr_);
    cairo_translate(cr_, cx, cy);
    cairo_scale(cr_, rx, ry);
    cairo_arc(cr_, 0, 0, 1, 0, 2 * kPi);
    cairo_restore(cr_);
    setColor(c);
    cairo_fill(cr_);
}

void CairoCanvas::strokeEllipse(float cx, float cy, float rx, float ry, Color c, float width) {
    if (!cr_ || rx <= 0.0f || ry <= 0.0f) return;
    cairo_save(cr_);
    cairo_translate(cr_, cx, cy);
    cairo_scale(cr_, rx, ry);
    cairo_arc(cr_, 0, 0, 1, 0, 2 * kPi);
    cairo_restore(cr_);   // the path stays in device space; stroke with an unscaled pen
    setColor(c);
    cairo_set_line_width(cr_, width);
    cairo_stroke(cr_);
}

void CairoCanvas::drawLine(float x0, float y0, float x1, float y1, Color c, float width) {
    if (!cr_) return;
    cairo_move_to(cr_, x0, y0);
    cairo_line_to(cr_, x1, y1);
    setColor(c);
    cairo_set_line_width(cr_, width);
    cairo_stroke(cr_);
}

void CairoCanvas::buildPath(const Path& p) {
    float curX = 0.0f, curY = 0.0f;
    bool open = false;
    for (const auto& s : p.segments()) {
        switch (s.type) {
            case Path::SegmentType::Move:
                cairo_move_to(cr_, s.x, s.y);
                open = true;
                break;
            case Path::SegmentType::Line:
                if (open) cairo_line_to(cr_, s.x, s.y);
                break;
            case Path::SegmentType::Arc: {
                if (!open) break;
                // Direct2D/SVG endpoint arc (rx = ry, no rotation) -> centre and angles for cairo_arc.
                const float dx = s.x - curX, dy = s.y - curY;
                const float chord = std::sqrt(dx * dx + dy * dy);
                if (chord < 1e-6f) break;
                const float r = std::max(s.radius, chord / 2.0f);
                const float h = std::sqrt(std::max(0.0f, r * r - chord * chord / 4.0f));
                const float mx = (curX + s.x) / 2.0f, my = (curY + s.y) / 2.0f;
                const float nx = -dy / chord, ny = dx / chord;
                float cx = mx + nx * h, cy = my + ny * h;
                auto sweepFrom = [&](float ccx, float ccy) {
                    const float a0 = std::atan2(curY - ccy, curX - ccx), a1 = std::atan2(s.y - ccy, s.x - ccx);
                    return s.clockwise ? clockwiseSweep(a0, a1) : clockwiseSweep(a1, a0);
                };
                if ((sweepFrom(cx, cy) > kPi + 1e-4f) != s.largeArc) {
                    cx = mx - nx * h;
                    cy = my - ny * h;
                }
                const float a0 = std::atan2(curY - cy, curX - cx), a1 = std::atan2(s.y - cy, s.x - cx);
                if (s.clockwise) cairo_arc(cr_, cx, cy, r, a0, a1);
                else cairo_arc_negative(cr_, cx, cy, r, a0, a1);
                break;
            }
            case Path::SegmentType::Close:
                if (open) cairo_close_path(cr_);
                open = false;
                break;
        }
        if (s.type != Path::SegmentType::Close) {
            curX = s.x;
            curY = s.y;
        }
    }
}

void CairoCanvas::fillPath(const Path& p, Color c) {
    if (!cr_ || p.segments().empty()) return;
    buildPath(p);
    setColor(c);
    cairo_fill(cr_);
}

void CairoCanvas::strokePath(const Path& p, Color c, float width) {
    if (!cr_ || p.segments().empty()) return;
    buildPath(p);
    setColor(c);
    cairo_set_line_width(cr_, width);
    cairo_save(cr_);   // the path is not part of what is saved
    cairo_set_line_cap(cr_, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr_, CAIRO_LINE_JOIN_ROUND);
    cairo_stroke(cr_);
    cairo_restore(cr_);
}

PangoLayout* CairoCanvas::layout(cairo_t* cr, std::string_view utf8, FontRole font) const {
    PangoLayout* l = pango_cairo_create_layout(cr);
    // Metric hinting rounds advances per device pixel, so widths differ between scales; turn it off so a width
    // measured for layout is the width drawn.
    cairo_font_options_t* opts = cairo_font_options_create();
    cairo_font_options_set_hint_metrics(opts, CAIRO_HINT_METRICS_OFF);
    pango_cairo_context_set_font_options(pango_layout_get_context(l), opts);
    cairo_font_options_destroy(opts);
    // Pango also rounds each glyph to whole pixels, which spaces Inter unevenly and can make bold as narrow as regular.
    pango_context_set_round_glyph_positions(pango_layout_get_context(l), FALSE);
    pango_layout_context_changed(l);
    pango_layout_set_font_description(l, fonts_[static_cast<size_t>(font)]);
    PangoAttrList* attrs = pango_attr_list_new();
    for (size_t i = 0; i < utf8.size(); ++i) {   // equal digits, so changing numbers stay put; digits only, as tnum widens hyphens too
        const size_t start = i;
        while (i < utf8.size() && utf8[i] >= '0' && utf8[i] <= '9') ++i;
        if (i == start) continue;
        PangoAttribute* tnum = pango_attr_font_features_new("tnum=1");
        tnum->start_index = static_cast<guint>(start);
        tnum->end_index = static_cast<guint>(i);
        pango_attr_list_insert(attrs, tnum);
    }
    if (fontWraps(font)) {   // wrapped text needs more room between its lines than Inter gives
        const float lh = font == FontRole::Chat ? 1.45f * theme::type::body.size : 1.33f * theme::type::tooltip.size;
        pango_attr_list_insert(attrs, pango_attr_line_height_new_absolute(static_cast<int>(lh * PANGO_SCALE)));
    }
    pango_layout_set_attributes(l, attrs);
    pango_attr_list_unref(attrs);
    pango_layout_set_text(l, utf8.data(), static_cast<int>(utf8.size()));
    return l;
}

void CairoCanvas::drawText(std::string_view utf8, Rect r, FontRole font, Color c, HAlign h, VAlign v) {
    if (!cr_ || utf8.empty()) return;
    const float w = r.right - r.left, hgt = r.bottom - r.top;
    PangoLayout* l = layout(cr_, utf8, font);
    const bool wraps = fontWraps(font);   // only Tooltip and Chat wrap, as on Windows
    if (wraps) {
        pango_layout_set_width(l, static_cast<int>(w * PANGO_SCALE));
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
        pango_layout_set_alignment(l, h == HAlign::Center ? PANGO_ALIGN_CENTER
                                      : h == HAlign::Trailing ? PANGO_ALIGN_RIGHT : PANGO_ALIGN_LEFT);
    }
    PangoRectangle logical;
    pango_layout_get_extents(l, nullptr, &logical);
    const float tw = static_cast<float>(logical.width) / PANGO_SCALE;
    const float th = static_cast<float>(logical.height) / PANGO_SCALE;
    float x = r.left;
    if (!wraps) x += h == HAlign::Center ? (w - tw) / 2.0f : h == HAlign::Trailing ? w - tw : 0.0f;
    const float y = r.top + (v == VAlign::Center ? (hgt - th) / 2.0f : v == VAlign::Bottom ? hgt - th : 0.0f);

    cairo_save(cr_);
    cairo_rectangle(cr_, r.left, r.top, w, hgt);
    cairo_clip(cr_);
    setColor(c);
    cairo_move_to(cr_, x, y);
    pango_cairo_show_layout(cr_, l);
    cairo_new_path(cr_);   // else the pen stays at the word, and the next arc draws a line from it
    cairo_restore(cr_);
    g_object_unref(l);
}

float CairoCanvas::measureTextWidth(std::string_view utf8, FontRole font) {
    if (utf8.empty()) return 0.0f;
    PangoLayout* l = layout(measureCr_, utf8, font);
    PangoRectangle logical;
    pango_layout_get_extents(l, nullptr, &logical);
    g_object_unref(l);
    return static_cast<float>(logical.width) / PANGO_SCALE;
}

Point CairoCanvas::measureTextBlock(std::string_view utf8, FontRole font, float maxWidth) {
    if (utf8.empty()) return Point{};
    PangoLayout* l = layout(measureCr_, utf8, font);
    if (fontWraps(font)) {
        pango_layout_set_width(l, static_cast<int>(maxWidth * PANGO_SCALE));
        pango_layout_set_wrap(l, PANGO_WRAP_WORD_CHAR);
    }
    PangoRectangle logical;
    pango_layout_get_extents(l, nullptr, &logical);
    g_object_unref(l);
    return Point{ static_cast<float>(logical.width) / PANGO_SCALE, static_cast<float>(logical.height) / PANGO_SCALE };
}

ImageId CairoCanvas::createImage(int width, int height, bool opaque) {
    if (!target_ || width <= 0 || height <= 0) return {};
    cairo_surface_t* s = cairo_image_surface_create(opaque ? CAIRO_FORMAT_RGB24 : CAIRO_FORMAT_ARGB32, width, height);
    if (cairo_surface_status(s) != CAIRO_STATUS_SUCCESS) {
        cairo_surface_destroy(s);
        return {};
    }
    ImageId id{ nextImage_++ };
    images_[id.value] = ImageEntry{ s, width, height };
    return id;
}

void CairoCanvas::updateImage(ImageId id, const uint8_t* bgra, int pitch, Rect dirty) {
    auto it = images_.find(id.value);
    if (it == images_.end() || !bgra || pitch <= 0) return;
    const ImageEntry& e = it->second;
    // Clamp the dirty rectangle to the image so a stale rectangle can never read or write out of bounds.
    const int l = std::clamp(static_cast<int>(dirty.left), 0, e.width);
    const int t = std::clamp(static_cast<int>(dirty.top), 0, e.height);
    const int r = std::clamp(static_cast<int>(std::ceil(dirty.right)), 0, e.width);
    const int b = std::clamp(static_cast<int>(std::ceil(dirty.bottom)), 0, e.height);
    if (r <= l || b <= t) return;
    cairo_surface_flush(e.surface);
    uint8_t* dst = cairo_image_surface_get_data(e.surface);
    const int stride = cairo_image_surface_get_stride(e.surface);
    for (int y = t; y < b; ++y) {
        std::memcpy(dst + static_cast<size_t>(y) * stride + static_cast<size_t>(l) * 4,
                    bgra + static_cast<size_t>(y) * pitch + static_cast<size_t>(l) * 4, static_cast<size_t>(r - l) * 4);
    }
    cairo_surface_mark_dirty_rectangle(e.surface, l, t, r - l, b - t);
}

void CairoCanvas::drawImage(ImageId id, Rect dst, float opacity) {
    auto it = images_.find(id.value);
    if (!cr_ || it == images_.end()) return;
    const ImageEntry& e = it->second;
    const float w = dst.right - dst.left, h = dst.bottom - dst.top;
    if (w <= 0.0f || h <= 0.0f) return;
    cairo_save(cr_);
    cairo_rectangle(cr_, dst.left, dst.top, w, h);
    cairo_clip(cr_);
    cairo_translate(cr_, dst.left, dst.top);
    cairo_scale(cr_, w / e.width, h / e.height);
    cairo_set_source_surface(cr_, e.surface, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr_), CAIRO_FILTER_BILINEAR);
    cairo_pattern_set_extend(cairo_get_source(cr_), CAIRO_EXTEND_PAD);   // no faded edges when scaling
    cairo_paint_with_alpha(cr_, std::clamp(opacity, 0.0f, 1.0f));
    cairo_restore(cr_);
}

void CairoCanvas::destroyImage(ImageId id) {
    auto it = images_.find(id.value);
    if (it == images_.end()) return;
    cairo_surface_destroy(it->second.surface);
    images_.erase(it);
}

void CairoCanvas::pushClip(Rect r) {
    if (!cr_) return;
    cairo_save(cr_);
    cairo_rectangle(cr_, r.left, r.top, r.right - r.left, r.bottom - r.top);
    cairo_clip(cr_);
    stack_.push_back({ Pushed::Clip, 1.0f });
}

void CairoCanvas::pushClipCircle(float cx, float cy, float r) {
    if (!cr_) return;
    // Cutting every shape to a round clip is slow. So the pixels there now are kept, and popClip puts them back around the circle.
    cairo_surface_flush(target_);
    const uint8_t* now = cairo_image_surface_get_data(target_);
    around_.assign(now, now + static_cast<size_t>(cairo_image_surface_get_stride(target_)) * cairo_image_surface_get_height(target_));
    circleX_ = cx * scale_;
    circleY_ = cy * scale_;
    circleR_ = r * scale_;
    stack_.push_back({ Pushed::Circle, 1.0f });
}

void CairoCanvas::closeCircle() {
    cairo_surface_flush(target_);
    const int w = cairo_image_surface_get_width(target_), stride = cairo_image_surface_get_stride(target_);
    // Half the width of a circle of radius r in the pixel row dy from its middle
    auto half = [](float r, float dy) { return std::sqrt(std::max(0.0f, r * std::fabs(r) - dy * dy)); };
    for (int y = 0; y < cairo_image_surface_get_height(target_); ++y) {
        uint8_t* row = cairo_image_surface_get_data(target_) + static_cast<size_t>(y) * stride;
        const uint8_t* old = around_.data() + static_cast<size_t>(y) * stride;
        const float dy = static_cast<float>(y) + 0.5f - circleY_, outer = half(circleR_ + 1.0f, dy), inner = half(circleR_ - 1.0f, dy);
        auto column = [&](float x) { return std::clamp(static_cast<int>(std::floor(x)), 0, w); };
        const int l = column(circleX_ - outer), r = std::max(l, column(circleX_ + outer + 1.0f));
        std::memcpy(row, old, static_cast<size_t>(l) * 4);
        std::memcpy(row + static_cast<size_t>(r) * 4, old + static_cast<size_t>(r) * 4, static_cast<size_t>(w - r) * 4);
        for (int x = l; x < r; ++x) {
            const float dx = static_cast<float>(x) + 0.5f - circleX_;
            if (std::fabs(dx) < inner) {   // all new: on to the right edge
                x = std::max(x, column(circleX_ + inner - 1.0f));
                continue;
            }
            const float in = std::clamp(circleR_ - std::hypot(dx, dy) + 0.5f, 0.0f, 1.0f);
            for (int c = x * 4; c < x * 4 + 4; ++c) row[c] = static_cast<uint8_t>(std::lround(old[c] + (row[c] - old[c]) * in));
        }
    }
    cairo_surface_mark_dirty(target_);
}

bool CairoCanvas::circleIsSlow() const {
    return target_ && static_cast<size_t>(cairo_image_surface_get_width(target_)) * cairo_image_surface_get_height(target_) > kSlowCirclePixels;
}

void CairoCanvas::popClip() {
    if (!cr_ || stack_.empty() || stack_.back().first == Pushed::Opacity) return;
    pop(stack_.back().first, 1.0f);
}

void CairoCanvas::pushOpacity(float opacity) {
    if (!cr_) return;
    cairo_push_group(cr_);
    stack_.push_back({ Pushed::Opacity, std::clamp(opacity, 0.0f, 1.0f) });
}

void CairoCanvas::popOpacity() {
    if (!cr_ || stack_.empty() || stack_.back().first != Pushed::Opacity) return;
    pop(Pushed::Opacity, stack_.back().second);
}

void CairoCanvas::pop(Pushed kind, float opacity) {
    // cairo_restore and cairo_pop_group also restore the matrix; Direct2D keeps the transform, so put it back.
    cairo_matrix_t m;
    cairo_get_matrix(cr_, &m);
    if (kind == Pushed::Clip) {
        cairo_restore(cr_);
    } else if (kind == Pushed::Circle) {
        closeCircle();
    } else {
        cairo_pop_group_to_source(cr_);
        cairo_paint_with_alpha(cr_, opacity);
    }
    cairo_set_matrix(cr_, &m);
    stack_.pop_back();
}

void CairoCanvas::setTransform(const Transform2D& t) {
    transform_ = t;
    if (!cr_) return;
    cairo_matrix_t m = toCairo(t), base, result;
    cairo_matrix_init_scale(&base, scale_, scale_);
    cairo_matrix_multiply(&result, &m, &base);   // t first, then the DPI scale
    cairo_set_matrix(cr_, &result);
}

} // namespace cppdesk::ui
