#include "maker_api.hpp"

#include <algorithm>
#include <iterator>

namespace cppdesk::ai::detail {

namespace {

// From the makers' own pages about effort, reasoning and each model, as of 2026-12-26
struct Family {
    std::vector<std::string_view> models;
    std::vector<Effort> efforts;
};
const std::vector<Family>& families() {
    static const std::vector<Family> all{
        { { "claude-fable-5-2", "claude-fable-5-1", "claude-fable-5", "claude-opus-5-6", "claude-opus-5-5", "claude-opus-5", "claude-opus-4-8", "claude-opus-4-7",
            "claude-sonnet-5-6", "claude-sonnet-5-5", "claude-sonnet-5", "claude-haiku-5-5", "sonnet", "opus", "haiku",   // the last three: Claude Code's names for the newest
            "gpt-6.3-astra", "gpt-6.2-sol", "gpt-6.2-astra", "gpt-6.1-sol", "gpt-6.1-terra", "gpt-6-sol", "gpt-6-luna", "gpt-6-astra", "gpt-5.6-sol", "gpt-5.6-luna", "gpt-5.6-terra" },
          { Effort::Low, Effort::Medium, Effort::High, Effort::XHigh, Effort::Max } },
        { { "claude-opus-4-6", "claude-sonnet-4-6" }, { Effort::Low, Effort::Medium, Effort::High, Effort::Max } },
        { { "claude-opus-4-5" }, { Effort::Low, Effort::Medium, Effort::High } },
        { { "gpt-5.5", "gpt-5.4", "gpt-5.2" }, { Effort::Low, Effort::Medium, Effort::High, Effort::XHigh } },
    };
    return all;
}

} // namespace

std::vector<Effort> effortsOf(std::string_view model) {
    if (const size_t dash = model.rfind('-'); dash != std::string_view::npos && model.size() - dash == 9 && model.find_first_not_of("0123456789", dash + 1) == std::string_view::npos) model = model.substr(0, dash);   // a dated copy
    for (const Family& f : families()) if (std::find(f.models.begin(), f.models.end(), model) != f.models.end()) return f.efforts;
    return {};
}

Effort effortFor(std::string_view model, Effort wanted) {
    const std::vector<Effort> has = effortsOf(model);
    if (has.empty()) return Effort::None;
    const auto above = std::upper_bound(has.begin(), has.end(), wanted);
    return above == has.begin() ? has.front() : *std::prev(above);
}

} // namespace cppdesk::ai::detail
