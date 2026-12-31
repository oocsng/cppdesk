#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace cppdesk::ai {

// A JSON value from a maker. Asking for what is not there gives an empty value, so a reader needs no checks in between.
struct Json {
    enum class Kind : uint8_t { Null, Bool, Number, Text, List, Object };

    Kind kind = Kind::Null;
    bool yes = false;
    double number = 0;
    std::string text;
    std::vector<std::string> names;   // Object: names[i] belongs to items[i]
    std::vector<Json> items;

    const Json& at(std::string_view name) const;
    uint32_t count() const;   // a number of tokens; 0 for anything else
};

// Nothing for text that is not JSON as a whole, is nested too deeply or has too many values
std::optional<Json> readJson(std::string_view text);

void wipeJson(Json& json);   // for an answer that holds a login

std::string jsonText(std::string_view utf8);   // with its quotes

bool validUtf8(std::string_view text);

// Valid UTF-8 without control, hidden and direction-changing characters, at most maxBytes long. Line breaks and tabs stay.
std::string cleanText(std::string_view text, size_t maxBytes);

} // namespace cppdesk::ai
