#pragma once

#include <cstddef>

// Inter (assets/fonts/InterVariable.ttf), from ui_font.S.
extern "C" const unsigned char kUiFont[];
extern "C" const unsigned char kUiFontEnd[];

inline std::size_t uiFontSize() { return static_cast<std::size_t>(kUiFontEnd - kUiFont); }
