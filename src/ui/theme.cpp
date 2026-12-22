#include "theme.hpp"

#include <cmath>
#include <utility>

namespace cppdesk {

ui::Color COL_BG_MAIN{};
ui::Color COL_BG_NAV{};
ui::Color COL_BG_CARD{};
ui::Color COL_BG_SUBTLE{};
ui::Color COL_BG_CARD_ALT{};
ui::Color COL_BG_RAISED{};
ui::Color COL_BG_SELECTED{};
ui::Color COL_BG_INPUT{};
ui::Color COL_BG_INPUT_FOCUS{};
ui::Color COL_BORDER{};
ui::Color COL_BORDER_ALT{};
ui::Color COL_BORDER_FOCUS{};
ui::Color COL_PRIMARY_ACCENT{};
ui::Color COL_PRIMARY_ACCENT_HV{};
ui::Color COL_SEC_BTN_BG{};
ui::Color COL_SEC_BTN_HV{};
ui::Color COL_SUCCESS{};
ui::Color COL_WARNING{};
ui::Color COL_DANGER{};
ui::Color COL_DANGER_HV{};
ui::Color COL_DANGER_TEXT{};
ui::Color COL_TEXT_PRIMARY{};
ui::Color COL_TEXT_SECONDARY{};
ui::Color COL_TEXT_MUTED{};
ui::Color COL_TEXT_ACCENT{};
ui::Color COL_TEXT_ON_ACCENT{};
ui::Color COL_STAGE_BG{};
ui::Color COL_HUD_BG{};
ui::Color COL_HUD_TEXT{};
ui::Color COL_HUD_TEXT_SECONDARY{};
ui::Color COL_HUD_TEXT_MUTED{};
ui::Color COL_HUD_TEXT_ACCENT{};
ui::Color COL_RAIL_BG{};
ui::Color COL_RAIL_TEXT{};
ui::Color COL_RAIL_TEXT_ACTIVE{};

namespace {

// Fills that carry white labels are the same in both themes; colours used as text get a brighter dark twin.
const PaletteToken kTokens[] = {
    { "COL_BG_MAIN",            &COL_BG_MAIN,            rgba(255, 255, 255),      rgba(30, 30, 32) },
    { "COL_BG_NAV",             &COL_BG_NAV,             rgba(245, 245, 246),      rgba(40, 40, 43) },
    { "COL_BG_CARD",            &COL_BG_CARD,            rgba(255, 255, 255),      rgba(44, 44, 47) },
    { "COL_BG_SUBTLE",          &COL_BG_SUBTLE,          rgba(245, 245, 246),      rgba(40, 40, 43) },
    { "COL_BG_CARD_ALT",        &COL_BG_CARD_ALT,        rgba(250, 250, 251),      rgba(50, 50, 54) },
    { "COL_BG_RAISED",          &COL_BG_RAISED,          rgba(255, 255, 255),      rgba(74, 74, 80) },
    { "COL_BG_SELECTED",        &COL_BG_SELECTED,        rgba(235, 235, 237),      rgba(58, 58, 62) },
    { "COL_BG_INPUT",           &COL_BG_INPUT,           rgba(242, 242, 243),      rgba(44, 44, 47) },
    { "COL_BG_INPUT_FOCUS",     &COL_BG_INPUT_FOCUS,     rgba(255, 255, 255),      rgba(44, 44, 47) },
    { "COL_BORDER",             &COL_BORDER,             rgba(232, 232, 234),      rgba(56, 56, 60) },
    { "COL_BORDER_ALT",         &COL_BORDER_ALT,         rgba(214, 214, 218),      rgba(72, 72, 78) },
    { "COL_BORDER_FOCUS",       &COL_BORDER_FOCUS,       rgba(196, 84, 46),        rgba(196, 84, 46) },
    { "COL_PRIMARY_ACCENT",     &COL_PRIMARY_ACCENT,     rgba(196, 84, 46),        rgba(196, 84, 46) },
    { "COL_PRIMARY_ACCENT_HV",  &COL_PRIMARY_ACCENT_HV,  rgba(173, 71, 37),        rgba(173, 71, 37) },
    { "COL_SEC_BTN_BG",         &COL_SEC_BTN_BG,         rgba(240, 240, 241),      rgba(50, 50, 54) },
    { "COL_SEC_BTN_HV",         &COL_SEC_BTN_HV,         rgba(230, 230, 232),      rgba(62, 62, 67) },
    { "COL_SUCCESS",            &COL_SUCCESS,            rgba(46, 125, 96),        rgba(76, 195, 138) },
    { "COL_WARNING",            &COL_WARNING,            rgba(168, 92, 18),        rgba(232, 150, 64) },
    { "COL_DANGER",             &COL_DANGER,             rgba(199, 62, 58),        rgba(199, 62, 58) },
    { "COL_DANGER_HV",          &COL_DANGER_HV,          rgba(173, 50, 47),        rgba(173, 50, 47) },
    { "COL_DANGER_TEXT",        &COL_DANGER_TEXT,        rgba(199, 62, 58),        rgba(255, 123, 116) },
    { "COL_TEXT_PRIMARY",       &COL_TEXT_PRIMARY,       rgba(29, 29, 31),         rgba(245, 245, 247) },
    { "COL_TEXT_SECONDARY",     &COL_TEXT_SECONDARY,     rgba(88, 88, 93),         rgba(180, 180, 186) },
    { "COL_TEXT_MUTED",         &COL_TEXT_MUTED,         rgba(99, 99, 104),        rgba(170, 170, 176) },
    { "COL_TEXT_ACCENT",        &COL_TEXT_ACCENT,        rgba(168, 66, 31),        rgba(240, 147, 108) },
    { "COL_TEXT_ON_ACCENT",     &COL_TEXT_ON_ACCENT,     rgba(255, 255, 255),      rgba(255, 255, 255) },
    { "COL_STAGE_BG",           &COL_STAGE_BG,           rgba(236, 236, 238),      rgba(20, 20, 22) },
    { "COL_HUD_BG",             &COL_HUD_BG,             rgba(28, 28, 30, 0.94f),  rgba(28, 28, 30, 0.94f) },
    { "COL_HUD_TEXT",           &COL_HUD_TEXT,           rgba(245, 245, 247),      rgba(245, 245, 247) },
    { "COL_HUD_TEXT_SECONDARY", &COL_HUD_TEXT_SECONDARY, rgba(180, 180, 186),      rgba(180, 180, 186) },
    { "COL_HUD_TEXT_MUTED",     &COL_HUD_TEXT_MUTED,     rgba(170, 170, 176),      rgba(170, 170, 176) },
    { "COL_HUD_TEXT_ACCENT",    &COL_HUD_TEXT_ACCENT,    rgba(240, 147, 108),      rgba(240, 147, 108) },
    { "COL_RAIL_BG",            &COL_RAIL_BG,            rgba(43, 36, 31),         rgba(20, 18, 16) },
    { "COL_RAIL_TEXT",          &COL_RAIL_TEXT,          rgba(201, 190, 177),      rgba(184, 176, 165) },
    { "COL_RAIL_TEXT_ACTIVE",   &COL_RAIL_TEXT_ACTIVE,   rgba(255, 250, 244),      rgba(255, 250, 244) },
};

// Live tokens hold light values from startup, before any window calls updateActivePalette.
// Must stay below kTokens: initialization order within a translation unit follows definition order.
const bool kPaletteInitialized = (updateActivePalette(0.0f), true);

} // namespace

void updateActivePalette(float darkT) {
    darkT = std::clamp(darkT, 0.0f, 1.0f);
    for (const auto& tok : kTokens) {
        *tok.live = lerpColor(tok.light, tok.dark, darkT);
    }
}

std::span<const PaletteToken> paletteTokens() {
    return kTokens;
}

namespace {
double relativeLuminance(const ui::Color& c) {
    auto lin = [](float v) {
        return v <= 0.03928f ? v / 12.92 : std::pow((v + 0.055) / 1.055, 2.4);
    };
    return 0.2126 * lin(c.r) + 0.7152 * lin(c.g) + 0.0722 * lin(c.b);
}
} // namespace

double contrastRatio(const ui::Color& a, const ui::Color& b) {
    double la = relativeLuminance(a);
    double lb = relativeLuminance(b);
    if (la < lb) std::swap(la, lb);
    return (la + 0.05) / (lb + 0.05);
}

} // namespace cppdesk
