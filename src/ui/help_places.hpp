#pragma once

// "Find in CppDesk": the places a person looks for, and the search over them. No AI, and nothing leaves the PC.

#include "app_ui.hpp"

#include <string>
#include <vector>

namespace cppdesk {

struct HelpPlace {
    std::string              id;
    std::string              title;
    std::string              how;       // what to do there, one short line
    std::vector<std::string> words;     // what else people call it
    ActiveTab                tab;       // where it is, unless it is in a session or in the panel
    SettingsPage             page;      // where tab is Settings
    std::string              group;     // Settings: the group to scroll to. Elsewhere what has to be open for it: "This desk",
                                        // the "More" menu of a session, or "Files", "Chat" or "Tools" of the panel
    std::vector<std::string> regions;   // the click areas it lights up, as in TourStep
    bool                     inSession;
};

const std::vector<HelpPlace>& helpPlaces();
std::vector<const HelpPlace*> findPlaces(const std::string& query);   // best first, at most 6

} // namespace cppdesk
