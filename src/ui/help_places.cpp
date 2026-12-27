#include "help_places.hpp"

#include <algorithm>
#include <cstddef>

namespace cppdesk {

const std::vector<HelpPlace>& helpPlaces() {
    constexpr ActiveTab home = ActiveTab::Dashboard, session = ActiveTab::RemoteSession, sett = ActiveTab::Settings;
    using P = SettingsPage;
    constexpr P none = P::General;
    static const std::vector<HelpPlace> places = {
        // Home and This desk
        { "connect", "Connect to a computer", "Enter its ID here, then press Connect.",
          { "laptop", "remote", "control", "id", "start", "join", "access", "open" }, home, none, "", { "field_remote_id", "btn_connect" }, false },
        { "computers", "Your computers", "The ones you have used, and the ones nearby.",
          { "list", "recent", "history", "saved", "favorite", "address", "book", "desks" }, home, none, "", { "home_list" }, false },
        { "rename", "Rename a computer", "Right-click a computer to rename, tag or remove it.",
          { "name", "tag", "label", "favorite", "note", "delete", "remove" }, home, none, "", { "home_list" }, false },
        { "nearby", "Computers nearby", "Shows the computers on your own network.",
          { "find", "lan", "network", "local", "wifi", "discover" }, home, none, "", { "side_desks_Nearby" }, false },
        { "my_id", "Your ID and code", "Give both to the person who wants to connect to you.",
          { "share", "invite", "number", "address", "session" }, home, none, "This desk", { "btn_copy_id", "btn_copy_code", "btn_copy_both" }, false },
        { "password", "Set a password", "Lets you connect here when nobody is at this computer.",
          { "passcode", "unattended", "pin", "change", "away", "login" }, home, none, "This desk", { "btn_set_local_pass" }, false },
        { "unattended", "Connect while you are away", "Turn this on, then set a password below it.",
          { "unattended", "access", "alone", "nobody" }, home, none, "This desk", { "toggle_unattended" }, false },
        { "recordings", "Watch a recording", "Plays the sessions you have recorded.",
          { "video", "replay", "player", "movie" }, home, none, "", { "side_recordings" }, false },
        { "group", "Control several computers", "Pick the computers, then open them in one grid.",
          { "group", "grid", "many", "multiple", "together", "all" }, home, none, "", { "side_group" }, false },
        { "shortcuts", "Keyboard shortcuts", "Open this menu and choose Keyboard shortcuts.",
          { "keys", "hotkey" }, home, none, "", { "user_panel" }, false },
        { "settings", "Settings", "Open this menu and choose Settings.",
          { "options", "preferences", "configure", "setup", "change" }, home, none, "", { "user_panel" }, false },

        // The panel with files, notes and tools
        { "send_file", "Send a file", "Connect first, then choose files or drop them here.",
          { "transfer", "upload", "share", "photo", "document", "copy", "move", "folder", "drop", "files" }, home, none, "Files", { "drawer_send_file" }, false },
        { "received", "Files you received", "Opens the folder with the files sent to you.",
          { "download", "incoming", "folder", "saved", "transfer" }, home, none, "Files", { "drawer_open_dir" }, false },
        { "browse", "Browse the other computer's files", "Open Explorer to see both computers side by side.",
          { "explorer", "folder", "download", "get", "manager", "copy" }, home, none, "Files", { "drawer_tab_filemgr" }, false },
        { "sync", "Keep two folders the same", "Open Sync, then pick a folder on each computer.",
          { "sync", "synchronize", "backup", "mirror" }, home, none, "Files", { "drawer_tab_sync" }, false },
        { "copied", "Text you copied before", "Open Clipboard to find it again.",
          { "clipboard", "history", "copy", "paste" }, home, none, "Files", { "drawer_tab_hist" }, false },
        { "notes", "Notes about a computer", "Open Notes. Each computer has its own page.",
          { "write", "remember", "scratchpad" }, home, none, "Chat", { "drawer_tab_notes" }, false },
        { "terminal", "Type commands", "Opens a command line on the other computer.",
          { "terminal", "cmd", "powershell", "shell", "console", "prompt", "run" }, home, none, "Tools", { "drawer_tab_term" }, false },
        { "task_manager", "See what is running", "Open Task Manager to see or end programs.",
          { "task", "manager", "process", "program", "memory", "cpu", "kill", "frozen", "stuck" }, home, none, "Tools", { "drawer_tab_diag" }, false },

        // In a session
        { "volume", "Sound and volume", "Change how loud the other computer is, or mute it.",
          { "audio", "hear", "loud", "quiet", "mute", "speaker", "silent", "music" }, session, none, "", { "sess_audio_btn" }, true },
        { "chat", "Chat with the other person", "Open the chat and write a message.",
          { "message", "write", "text", "talk" }, session, none, "", { "sess_chat" }, true },
        { "view_only", "Only watch", "Switches your mouse and keyboard off for that computer.",
          { "view", "control", "mouse", "keyboard", "stop", "input" }, session, none, "", { "sess_input_toggle" }, true },
        { "fullscreen", "Full screen", "Shows only the other computer. Esc brings you back.",
          { "fullscreen", "big", "whole", "maximize", "larger" }, session, none, "", { "sess_fullscreen" }, true },
        { "end", "End a session", "Disconnects you from the other computer.",
          { "disconnect", "stop", "close", "quit", "leave", "exit", "logout", "log", "out" }, session, none, "", { "sess_disconnect" }, true },
        { "second", "Open another connection", "Each computer gets its own tab.",
          { "new", "tab", "second", "add", "connect" }, session, none, "", { "tab_plus_btn" }, true },
        { "fit", "Fit the picture to the window", "Press Scale until the picture suits you.",
          { "scale", "zoom", "stretch", "size", "crop", "small" }, session, none, "More", { "sess_scale" }, true },
        { "monitors", "See the other screen", "For a computer with more than one screen.",
          { "monitor", "display", "second", "switch" }, session, none, "More", { "sess_monitor" }, true },
        { "statistics", "Speed and delay", "Shows the frame rate and the delay on the picture.",
          { "statistics", "fps", "lag", "ping", "latency", "performance" }, session, none, "More", { "sess_hud_btn" }, true },
        { "draw", "Draw on the screen", "Opens a pen. The other person sees what you draw.",
          { "whiteboard", "pen", "mark", "point", "annotate" }, session, none, "More", { "sess_whiteboard_btn" }, true },
        { "ports", "Port forwarding", "Use a service of the other computer on this one.",
          { "tunnel", "ssh", "rdp", "vnc", "web" }, session, none, "More", { "sess_tunnels_btn" }, true },
        { "hide_screen", "Hide the other computer's screen", "People there see a cover instead of your work.",
          { "privacy", "blank", "curtain", "cover" }, session, none, "More", { "sess_privacy" }, true },
        { "intercom", "Talk to the other person", "Turns on your microphone until you press it again.",
          { "voice", "intercom", "microphone", "call", "speak", "phone" }, session, none, "More", { "sess_voice_intercom" }, true },
        { "screenshot", "Take a screenshot", "Saves a picture of the other computer's screen.",
          { "capture", "picture", "photo", "print", "image" }, session, none, "More", { "sess_screenshot" }, true },
        { "record", "Record a session", "Saves a video. Press it again to stop.",
          { "recording", "video", "capture", "film" }, session, none, "More", { "sess_record" }, true },
        { "rewind", "Go back a minute", "Shows again what just happened on the screen.",
          { "rewind", "replay", "missed", "earlier" }, session, none, "More", { "sess_rewind" }, true },
        { "ask_ai", std::string("Ask ") + ai::kDeskpal + " about the other computer", "It sees that screen. Ask what an error means.",
          { "ai", "error", "explain", "question", "assistant" }, session, none, "", { "sess_deskpal" }, true },
        { "own_picture", std::string("Show ") + ai::kDeskpal + " a file or picture", "Press +, or paste or drop it there.",
          { "picture", "photo", "image", "attach", "upload", "paste", "drop", "add", "pc", "pdf", "word", "excel", "document" }, home, none, ai::kDeskpal, { "ask_plus" }, false },
        { "hide_part", "Hide or mark part of the screen", "Click the small picture of the screen.",
          { "hide", "cover", "secret", "private", "mark", "spot", "part", "picture" }, session, none, ai::kDeskpal, { "ask_open_picture" }, true },
        { "queue", "Ask the next question early", "Press Enter while it answers. Send now is faster.",
          { "queue", "send", "now", "wait", "next", "stop" }, home, none, ai::kDeskpal, { "field_ask_question" }, false },
        { "point", std::string(ai::kDeskpal) + " shows where to click", "Ask where. It can point at the place on the screen.",
          { "point", "pointing", "pointer", "click", "show", "arrow" }, session, none, ai::kDeskpal, { "field_ask_question" }, true },
        { "panel_width", std::string("Make ") + ai::kDeskpal + " wider or narrower", "Drag its left edge, or use the arrow keys on it.",
          { "width", "wide", "wider", "narrow", "narrower", "resize", "panel", "drag" }, home, none, ai::kDeskpal, { "deskpal_edge" }, false },
        { "speak", std::string("Speak to ") + ai::kDeskpal, "Press the microphone beside Send, then talk.",
          { "speak", "dictate", "dictation", "voice typing", "microphone" }, home, none, ai::kDeskpal, { "ask_mic" }, false },

        // Settings
        { "profile", "Your name and picture", "Others see both when you connect with them.",
          { "profile", "avatar", "username", "photo" }, sett, P::General, "Profile", { "field_display_name", "sett_profile_pick" }, false },
        { "theme", "Dark or light", "Choose the colors of the window.",
          { "theme", "mode", "black", "white", "night", "color", "colour", "appearance" }, sett, P::General, "Appearance", { "sett_theme_light", "sett_theme_dark" }, false },
        { "text_size", "Text size", "Makes text and buttons bigger or smaller.",
          { "font", "letters", "big", "bigger", "small", "smaller", "large", "read", "zoom" }, sett, P::General, "Appearance", { "sett_text_Small", "sett_text_Medium", "sett_text_Large", "sett_text_Largest" }, false },
        { "motion", "Fewer animations", "Choose On to keep things from moving.",
          { "motion", "reduce", "dizzy" }, sett, P::General, "Appearance", { "sett_motion_System", "sett_motion_On", "sett_motion_Off" }, false },
        { "pointer", "Show the other mouse pointer", "Shows where the pointer is on the other computer.",
          { "cursor", "arrow" }, sett, P::General, "During a session", { "sett_show_cursor" }, false },
        { "notifications", "Notifications", "Choose how you hear that someone wants to connect.",
          { "alert", "sound", "bell", "chime", "flash", "popup" }, sett, P::General, "Notifications", { "sett_taskbar_flash", "sett_notif_sound" }, false },
        { "tray", "Minimize to tray", "Keeps CppDesk running, but out of the way.",
          { "background", "hide", "minimise", "close" }, sett, P::General, "Notifications", { "sett_min_to_tray" }, false },
        { "receive_folder", "Where received files go", "Choose the folder for files sent to you.",
          { "download", "folder", "location", "change", "save" }, sett, P::General, "Data and reset", { "sett_recv_dir_change" }, false },
        { "clear_history", "Clear your history", "Removes the list of computers, with names and tags.",
          { "delete", "forget", "recent", "remove", "privacy" }, sett, P::General, "Data and reset", { "sett_clear_recents" }, false },
        { "reset", "Reset all settings", "Puts every setting back to how it was at first.",
          { "default", "factory", "restore" }, sett, P::General, "Data and reset", { "sett_reset_defaults" }, false },
        { "updates", "Check for updates", "Looks for a new version of CppDesk.",
          { "version", "upgrade", "new", "latest" }, sett, P::General, "About", { "sett_check_updates_top" }, false },
        { "tutorial", "Show the tutorial", "Takes you through CppDesk in about a minute.",
          { "help", "tour", "guide", "learn", "welcome", "beginner" }, sett, P::General, "About", { "sett_show_tutorial" }, false },
        { "quality", "Picture quality and speed", "Choose Low bandwidth when the picture is slow.",
          { "slow", "lag", "laggy", "lagging", "blurry", "sharp", "fps", "smooth", "frame", "rate", "choppy", "bandwidth" }, sett, P::PictureSound, "Picture",
          { "sett_prof_low", "sett_prof_bal", "sett_prof_high", "sett_prof_ultra" }, false },
        { "graphics", "Fix a flickering picture", "Turn Hardware acceleration off if you see glitches.",
          { "gpu", "hardware", "acceleration", "glitch", "black", "screen", "graphics" }, sett, P::PictureSound, "Graphics", { "sett_hw_accel" }, false },
        { "devices", "Speakers and microphone", "Choose which ones CppDesk uses, and test them.",
          { "sound", "audio", "device", "headset", "headphones" }, sett, P::PictureSound, "Sound",
          { "sett_audio_in_dropdown", "sett_mic_test", "sett_audio_out_dropdown", "sett_audio_test_chime" }, false },
        { "permissions", "What visitors may do", "Mouse and keyboard, clipboard and files.",
          { "permission", "allow", "control", "guest", "block", "access", "copy", "paste" }, sett, P::Access, "Incoming connections",
          { "sett_def_perm_input", "sett_def_perm_clip", "sett_def_perm_file" }, false },
        { "auto_accept", "Let people in without asking", "Risky: anyone who can reach this computer gets in.",
          { "accept", "automatically", "approve", "request" }, sett, P::Access, "Incoming connections", { "sett_auto_accept" }, false },
        { "sync_folder", "Shared folder", "Choose the one folder that Sync may change here.",
          { "sync", "synchronize", "backup" }, sett, P::Access, "Incoming connections", { "sett_sync_folder_choose" }, false },
        { "pairing", "Connect without a password", "Paired computers can come back without one.",
          { "pair", "pairing", "trust", "remember" }, sett, P::Access, "Pairing", { "sett_allow_pairing" }, false },
        { "two_factor", "Two-factor sign-in", "Asks for a code from your phone as well.",
          { "2fa", "twofactor", "authenticator", "authentication", "totp", "otp", "security" }, sett, P::Access, "Two-factor authentication", { "sett_totp_enable" }, false },
        { "relay", "Relay server", "For computers outside your network. Then save.",
          { "internet", "stun", "address" }, sett, P::Network, "", { "field_relay_srv_sett", "sett_apply_relay" }, false },
        { "test_connection", "Test your connection", "Checks the relay server and your network.",
          { "internet", "problem", "check", "fail", "trouble", "not", "work", "working" }, sett, P::Network, "", { "sett_ping_btn" }, false },
        { "glide", "Move the mouse to another computer", "Glide: push the pointer past the edge of the screen.",
          { "glide", "pointer", "cursor" }, sett, P::Glide, "", { "sett_page_glide" }, false },
        { "ai_helper", std::string("Set up ") + ai::kDeskpal, "Add your OpenAI or Claude key, so it can answer.",
          { "ai", "openai", "claude", "chatgpt", "gpt", "api", "key", "ai helper", "assistant", "ask", "question" }, sett, P::AiHelper, "", { "sett_page_ai" }, false },
        { "change_ai", "Change AI or sum up a session", "Click the name at the top. Summing up needs an answer.",
          { "change", "switch", "ai", "claude", "openai", "summary", "sum", "new", "chat", "disconnect" }, home, none, ai::kDeskpal, { "ask_menu" }, false },
#ifdef _WIN32   // these settings exist only there
        { "lock", "Lock this computer after a session", "Locks the screen when the other person leaves.",
          { "locked", "disconnect" }, sett, P::Access, "Incoming connections", { "sett_lock_disc" }, false },
        { "cover_text", "Text on the privacy screen", "What people at this computer read during a session.",
          { "message", "cover", "curtain", "blank" }, sett, P::Access, "Privacy screen", { "field_priv_brand", "sett_priv_show_id" }, false },
        { "private_windows", "Hide private windows", "Visitors do not see windows like a password manager.",
          { "sensitive", "secret", "bank", "cover" }, sett, P::Access, "Sensitive windows", { "sett_cloak_enable" }, false },
#endif
    };
    return places;
}

namespace {

// Lower-case words. Only ASCII is folded; other letters stay as they are.
std::vector<std::string> wordsOf(const std::string& text) {
    std::vector<std::string> out(1);
    for (const char c : text) {
        const unsigned char u = static_cast<unsigned char>(c);
        if (u >= 'A' && u <= 'Z') out.back().push_back(static_cast<char>(u + 32));
        else if (u >= 0x80 || (u >= 'a' && u <= 'z') || (u >= '0' && u <= '9')) out.back().push_back(c);
        else if (!out.back().empty()) out.emplace_back();
    }
    if (out.back().empty()) out.pop_back();
    return out;
}

// Words that say nothing about the place
bool filler(const std::string& w) {
    static const char* const words[] = { "a", "an", "the", "to", "my", "your", "i", "me", "you", "is", "are", "it", "of", "on", "in", "at", "for", "and", "or", "how", "do", "does",
                                         "can", "want", "need", "please", "where", "what", "with", "this", "that", "from", "be", "too", "s", "t", "no", "not", "don", "dont", "doesn", "doesnt", "isn", "isnt", "won", "wont", "cant", "work", "working", "computer", "computers", "pc", "cppdesk" };
    return std::find(std::begin(words), std::end(words), w) != std::end(words);
}

// Letters missing, added, wrong or swapped with the next one
size_t typos(const std::string& a, const std::string& b) {
    std::vector<size_t> before(b.size() + 1), last(b.size() + 1), now(b.size() + 1);
    for (size_t j = 0; j <= b.size(); ++j) last[j] = j;
    for (size_t i = 1; i <= a.size(); ++i) {
        now[0] = i;
        for (size_t j = 1; j <= b.size(); ++j) {
            now[j] = std::min({ last[j] + 1, now[j - 1] + 1, last[j - 1] + (a[i - 1] == b[j - 1] ? 0u : 1u) });
            if (i > 1 && j > 1 && a[i - 1] == b[j - 2] && a[i - 2] == b[j - 1]) now[j] = std::min(now[j], before[j - 2] + 1);
        }
        before = last;
        last = now;
    }
    return last[b.size()];
}

int closeness(const std::string& typed, const std::string& word) {
    if (typed == word) return 10;
    if (typed.size() >= 2 && word.starts_with(typed)) return 7;         // still typing
    if (word.size() >= 4 && typed.starts_with(word)) return 7;          // "files" for "file"
    if (typed.size() < 4 || word.size() < 4) return 0;
    return typos(typed, word) <= (typed.size() >= 7 ? 2u : 1u) ? 4 : 0;
}

} // namespace

std::vector<const HelpPlace*> findPlaces(const std::string& query) {
    std::vector<std::string> typed = wordsOf(query);
    if (!std::all_of(typed.begin(), typed.end(), filler)) std::erase_if(typed, filler);
    std::vector<std::pair<int, const HelpPlace*>> hits;
    for (const HelpPlace& p : helpPlaces()) {
        const std::vector<std::string> title = wordsOf(p.title);
        int score = 0;
        for (const std::string& t : typed) {
            int best = 0;
            for (const std::string& w : p.words) best = std::max(best, closeness(t, w));
            for (const std::string& w : title) if (const int c = closeness(t, w)) best = std::max(best, c + 3);
            score += best;
        }
        if (score > 0) hits.emplace_back(score, &p);
    }
    std::stable_sort(hits.begin(), hits.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    std::vector<const HelpPlace*> out;
    // Less than a third as close as the best is noise: "film" for "file"
    for (size_t i = 0; i < hits.size() && i < 6 && hits[i].first * 3 >= hits[0].first; ++i) out.push_back(hits[i].second);
    return out;
}

} // namespace cppdesk
