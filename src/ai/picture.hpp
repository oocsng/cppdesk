#pragma once

// The picture that goes to an AI: cut out and made its final size first, so what is shown is what is sent.

#include "ai_types.hpp"
#include "../ui/ui_platform.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace cppdesk::ai {

constexpr int kPictureLongSide = 2048;   // both makers take it as it is; a larger one they would shrink themselves
constexpr int kOwnPictureLongSide = 1568;
constexpr int kMinShrinkSide = 640;
constexpr uint8_t kHiddenBgr[3] = { 0x7E, 0x86, 0x8C };   // the warm grey of a hidden part

// The part (0 to 1 on both axes) of a BGRA picture, at most longSide pixels long, as a PNG without metadata.
// shown: its pixels as they are in the PNG, for the preview. An empty png: there was no picture.
// hidden: parts that must not be seen, painted over before it is packed. Measured as partNorm is: on the whole picture, not on the part.
AiPicture makePicture(const uint8_t* bgra, int w, int h, UiRect partNorm, int longSide, std::vector<uint8_t>* shown = nullptr,
                      const std::vector<UiRect>& hidden = {});

// Whether the bytes begin as a PNG, JPEG, GIF, BMP or WebP file does
bool looksLikePicture(const std::vector<uint8_t>& file);

// A picture of the person's own. file: the bytes of a PNG, JPEG, GIF (its first picture), BMP or WebP, as far as this system reads them; nothing of it but the pixels, turned upright, gets into the
// result. why: for people, set when the result is empty.
AiPicture readPicture(const std::vector<uint8_t>& file, int longSide, std::string& why, std::vector<uint8_t>* shown = nullptr);

// Before sending: shrinks the largest own picture (3/4 of its long side) until the total fits maxBytes,
// then the other screen's picture, never under 640 pixels. Returns true when they fit.
bool fitPictures(std::optional<AiPicture>& screen, std::vector<AiPicture>& own, size_t maxBytes);

// A smaller copy of shown, for the previews: it is painted already, and nothing is packed
std::vector<uint8_t> smaller(const std::vector<uint8_t>& shown, int w, int h, int longSide, int& outW, int& outH);

// A rough small copy of a whole frame from a few of its pixels, cheap enough to follow the screen
std::vector<uint8_t> glance(const uint8_t* bgra, int w, int h, int longSide, int& outW, int& outH);

// Nothing to see on it: the screen is off, locked or hidden
bool isBlack(const std::vector<uint8_t>& bgra);

} // namespace cppdesk::ai
