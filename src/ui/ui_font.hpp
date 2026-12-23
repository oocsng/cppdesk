#pragma once

#include <cstddef>

// Inter (assets/fonts/InterVariable.ttf), from ui_font.S. The Mac app uses the system font instead.
extern "C" const unsigned char kUiFont[];
extern "C" const unsigned char kUiFontEnd[];

inline std::size_t uiFontSize() { return static_cast<std::size_t>(kUiFontEnd - kUiFont); }
