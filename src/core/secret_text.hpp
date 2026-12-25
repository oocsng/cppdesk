#pragma once

#include <string>
#include <string_view>

namespace cppdesk {

// True when a word in the text has the shape of an API key (OpenAI, Claude, Google, xAI, GitHub).
bool looksLikeApiKey(std::string_view text);
// The text with every such word replaced by "[key removed]".
std::string withoutKeys(std::string text);

} // namespace cppdesk
