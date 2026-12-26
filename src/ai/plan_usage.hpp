#pragma once

// Reads the Claude plan's usage from one stream-json line of Claude Code's /usage output.

#include "ai_types.hpp"
#include "json_text.hpp"

#include <optional>
#include <string_view>

namespace cppdesk::ai::detail {

std::optional<AiPlanUsage> readPlanUsage(const Json& line);
std::optional<AiPlanUsage> readPlanUsage(std::string_view line);

} // namespace cppdesk::ai::detail
