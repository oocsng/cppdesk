#pragma once

// The guided tour: what each step says, and what it lights up.

#include "app_ui.hpp"

#include <string>
#include <vector>

namespace cppdesk {

struct TourStep {
    const char*              title;
    const char*              text;
    ActiveTab                tab;       // RemoteSession: the sample session
    SettingsPage             page;      // where tab is Settings
    std::vector<std::string> regions;   // the click areas it explains, "home_list" or "stage"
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
        { "Meet Deskpal", "Your helper. Ask how something works in CppDesk, or what a message means.",
          ActiveTab::Dashboard, SettingsPage::General, { "side_deskpal" } },
        { "Remote screen", "This is a sample. In a real session, your mouse and keyboard work on the other computer.",
          ActiveTab::RemoteSession, SettingsPage::General, { "stage" } },
        { "Deskpal in a session", "Here it sees the other screen. Ask \"What does this mean?\" Nothing is sent before you press Send.",
          ActiveTab::RemoteSession, SettingsPage::General, { "sess_deskpal" } },
        { "Sound and chat", "Change the volume, or send a message.",
          ActiveTab::RemoteSession, SettingsPage::General, { "sess_audio_btn", "sess_chat" } },
        { "More", "Record, take a screenshot, draw on the screen, and more.",
          ActiveTab::RemoteSession, SettingsPage::General, { "sess_more", "sess_more_menu_absorb" } },
        { "End", "Finish the session here.",
          ActiveTab::RemoteSession, SettingsPage::General, { "sess_disconnect" } },
        { "Picture and sound", "Choose the quality. Very high runs at 60 FPS.",
          ActiveTab::Settings, SettingsPage::PictureSound, { "sett_prof_low", "sett_prof_bal", "sett_prof_high", "sett_prof_ultra" } },
        { "Access", "Choose what visitors may do. Set a password from This desk, at the bottom left. Replay this tour from Settings > General.",
          ActiveTab::Settings, SettingsPage::Access, { "sett_auto_accept", "sett_def_perm_input", "sett_def_perm_clip", "sett_def_perm_file" } },
    };
    return steps;
}

} // namespace cppdesk
