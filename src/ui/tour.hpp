#pragma once

// The guided tour: what each step says, and what it lights up.

#include "app_ui.hpp"

#include <string>
#include <vector>

namespace cppdesk {

struct TourStep {
    const char*              title;
    const char*              text;
    ActiveTab                tab;
    SettingsPage             page;      // where tab is Settings
    std::vector<std::string> regions;   // the click areas it explains, or "home_list"
};

inline const std::vector<TourStep>& tourSteps() {
    static const std::vector<TourStep> steps = {
        { "This desk", "This is your ID and code. Share them to let someone control this computer.",
          ActiveTab::Dashboard, SettingsPage::General, { "desk_block" } },
        { "Connect", "To control another computer, enter its ID and press Connect.",
          ActiveTab::Dashboard, SettingsPage::General, { "field_remote_id", "btn_connect" } },
        { "Desk list", "Computers you've used or that are nearby appear here.",
          ActiveTab::Dashboard, SettingsPage::General, { "home_list" } },
        { "Tools", "Files, recordings, and controlling several computers together.",
          ActiveTab::Dashboard, SettingsPage::General, { "side_files", "side_recordings", "side_group" } },
        { "Picture and sound", "Choose the quality. Very high runs at 60 FPS.",
          ActiveTab::Settings, SettingsPage::PictureSound, { "sett_prof_low", "sett_prof_bal", "sett_prof_high", "sett_prof_ultra" } },
        { "Access", "Set a password and choose what visitors may do. Replay this tour from Settings > General.",
          ActiveTab::Settings, SettingsPage::Access, { "sett_auto_accept", "sett_def_perm_input", "sett_def_perm_clip", "sett_def_perm_file" } },
    };
    return steps;
}

} // namespace cppdesk
