#pragma once

// The picture that goes to an AI: cut out and made its final size first, so what is shown is what is sent.

#include "ai_types.hpp"
#include "../ui/ui_platform.hpp"

#include <cstdint>
#include <vector>

namespace cppdesk::ai {

constexpr int kPictureLongSide = 2048;   // both makers take it as it is; a larger one they would shrink themselves

// The part (0 to 1 on both axes) of a BGRA picture, at most longSide pixels long, as a PNG without metadata.
// shown: its pixels as they are in the PNG, for the preview. An empty png: there was no picture.
AiPicture makePicture(const uint8_t* bgra, int w, int h, UiRect partNorm, int longSide, std::vector<uint8_t>* shown = nullptr);

// Nothing to see on it: the screen is off, locked or hidden
bool isBlack(const std::vector<uint8_t>& bgra);

} // namespace cppdesk::ai
