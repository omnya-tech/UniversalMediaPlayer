#include "app/shortcuts.h"

#include <string_view>

#include "app/i18n.h"
#include "app/settings.h"

namespace ump::shortcuts {
namespace {

struct Shortcut {
    std::string_view id;
    std::string_view labelKey;
    std::string_view combo;
    bool fixed;
};

// بنفس ترتيب SHORTCUTS في core/shortcuts.py.
constexpr Shortcut kShortcuts[] = {
    {"play_pause", "sc_play_pause", "Space", true},
    {"stop", "sc_stop", "Ctrl+Space", true},
    {"mute", "btn_mute", "M", false},
    {"volume_up", "sc_volume_up", "Up", true},
    {"volume_down", "sc_volume_down", "Down", true},
    {"volume_up_big", "sc_volume_up_big", "Ctrl+Up", true},
    {"volume_down_big", "sc_volume_down_big", "Ctrl+Down", true},
    {"seek_forward", "sc_seek_forward", "Right", true},
    {"seek_back", "sc_seek_back", "Left", true},
    {"seek_percent", "sc_seek_percent", "Numpad1..9", true},
    {"seek_start", "sc_seek_start", "Home", true},
    {"seek_end", "sc_seek_end", "End", true},
    {"go_to_time", "menu_go_to_time", "Ctrl+G", false},
    {"jump_back", "menu_jump_back", "Ctrl+Z", false},
    {"speed_up", "menu_speed_increase", "Alt+Up", true},
    {"speed_down", "menu_speed_decrease", "Alt+Down", true},
    {"speed_reset", "menu_speed_reset", "Alt+KP_0", true},
    {"next_file", "menu_next_file", "PageDown", true},
    {"previous_file", "menu_previous_file", "PageUp", true},
    {"loop_start", "menu_loop_start", "A", false},
    {"loop_end", "menu_loop_end", "B", false},
    {"loop_clear", "menu_loop_clear", "Shift+A", false},
    {"skip_silence", "menu_skip_silence", "S", false},
    {"skip_silence_level", "menu_skip_silence_level", "Shift+S", false},
    {"subtitles_toggle", "menu_read_subtitles", "Ctrl+Shift+T", false},
    {"subtitle_repeat", "menu_repeat_subtitle", "Ctrl+T", false},
    {"fullscreen", "sc_fullscreen", "F11", true},
    {"exit_fullscreen", "sc_exit_fullscreen", "Escape", true},
    {"time_status", "menu_time_status", "T", false},
    {"remaining", "menu_announce_remaining", "R", false},
    {"duration", "menu_announce_duration", "E", false},
    {"stream_title", "menu_stream_title", "N", false},
    {"toggle_announcements", "menu_toggle_accessibility", "Ctrl+Alt+A", false},
    {"bookmark_add", "menu_bookmark_add", "Ctrl+B", false},
    {"bookmark_rename", "sc_bookmark_rename", "Ctrl+Alt+B", false},
    {"bookmark_next", "menu_bookmark_next", "F2", true},
    {"bookmark_previous", "menu_bookmark_previous", "Shift+F2", true},
    {"bookmark_clear", "menu_bookmark_clear", "Ctrl+Shift+B", false},
    {"bookmarks_list", "menu_bookmarks_list", "Ctrl+Shift+L", false},
    {"chapter_next", "menu_chapter_next", "Ctrl+PageDown", true},
    {"chapter_previous", "menu_chapter_previous", "Ctrl+PageUp", true},
    {"chapter_current", "menu_chapter_current", "C", false},
    {"chapters_list", "menu_chapters_list", "Ctrl+Shift+C", false},
    {"open", "menu_open", "Ctrl+O", false},
    {"open_folder", "menu_open_folder", "Ctrl+Shift+O", false},
    {"open_url", "menu_open_url", "Ctrl+U", false},
    {"playlist", "menu_playlist", "Ctrl+L", false},
    {"save_playlist", "menu_save_playlist", "Ctrl+S", false},
    {"history", "menu_history", "Ctrl+H", false},
    {"exit", "menu_exit", "Ctrl+Q", true},
    {"radio_toggle", "menu_radio_enabled", "Ctrl+Alt+O", false},
    {"radio", "menu_radio_directory", "Ctrl+Shift+U", false},
    {"radio_search", "menu_radio_search", "Ctrl+Alt+F", false},
    {"radio_stop", "menu_radio_stop", "Ctrl+Alt+X", false},
    {"radio_copy_link", "menu_radio_copy_link", "Ctrl+Alt+C", false},
    // Ctrl+Alt+N اختصار NVDA نفسه في سطح المكتب: ويندوز يأخذه فيعيد تشغيل NVDA
    {"favorite_next", "menu_favorite_next", "Ctrl+Alt+PageDown", false},
    {"favorite_previous", "menu_favorite_previous", "Ctrl+Alt+PageUp", false},
    // المفضلة السريعة: المحطة الأولى إلى التاسعة في المفضلة
    {"favorite_1", "menu_favorite_1", "Ctrl+Alt+1", false},
    {"favorite_2", "menu_favorite_2", "Ctrl+Alt+2", false},
    {"favorite_3", "menu_favorite_3", "Ctrl+Alt+3", false},
    {"favorite_4", "menu_favorite_4", "Ctrl+Alt+4", false},
    {"favorite_5", "menu_favorite_5", "Ctrl+Alt+5", false},
    {"favorite_6", "menu_favorite_6", "Ctrl+Alt+6", false},
    {"favorite_7", "menu_favorite_7", "Ctrl+Alt+7", false},
    {"favorite_8", "menu_favorite_8", "Ctrl+Alt+8", false},
    {"favorite_9", "menu_favorite_9", "Ctrl+Alt+9", false},
    {"timeshift", "menu_timeshift", "Ctrl+Shift+G", false},
    {"radio_record", "menu_radio_record", "Ctrl+Shift+S", false},
    {"save_past", "menu_save_past", "Ctrl+Alt+S", false},
    {"go_live", "menu_go_live", "Ctrl+Alt+L", false},
    {"radio_recordings", "menu_radio_recordings", "Ctrl+Alt+R", false},
    {"sleep_timer", "menu_sleep_timer", "Ctrl+Alt+T", false},
    {"equalizer", "menu_equalizer", "Ctrl+E", false},
    {"equalizer_next", "menu_equalizer_next", "Q", false},
    {"equalizer_previous", "menu_equalizer_previous", "Shift+Q", false},
    {"next_audio_device", "menu_next_audio_device", "Ctrl+Shift+A", false},
    {"options", "menu_options", "Ctrl+Shift+P", false},
    {"recorder", "menu_recorder", "Ctrl+Shift+R", false},
    {"quick_record", "sc_quick_record", "Ctrl+R", false},
    {"media_editor", "menu_media_editor", "Ctrl+Shift+X", false},
    {"user_guide", "menu_user_guide", "F1", true},
    {"export_shortcuts", "menu_export_shortcuts_doc", "Ctrl+Shift+H", false},
    {"diagnostics", "sc_diagnostics", "Ctrl+Shift+D", false},
};

const Shortcut* find(const std::string& id) {
    for (const auto& shortcut : kShortcuts) {
        if (shortcut.id == id) {
            return &shortcut;
        }
    }
    return nullptr;
}

}  // namespace

std::string current(const std::string& id, const Settings& settings) {
    const Shortcut* shortcut = find(id);
    if (!shortcut) {
        return {};
    }
    if (!shortcut->fixed) {
        std::string custom = settings.customShortcut(id);
        if (!custom.empty()) {
            return custom;
        }
    }
    return std::string(shortcut->combo);
}

bool isSingleKey(const std::string& combo) {
    // "M" أو "7": بلا "+" وحرف واحد.
    return combo.size() == 1;
}

std::string forMenu(const std::string& id, const Settings& settings) {
    std::string combo = current(id, settings);
    if (isSingleKey(combo) && !settings.singleLetterShortcuts()) {
        return {};
    }
    return combo;
}

std::vector<Info> all() {
    std::vector<Info> result;
    for (const auto& shortcut : kShortcuts) {
        result.push_back({std::string(shortcut.id), std::string(shortcut.labelKey),
                          std::string(shortcut.combo), shortcut.fixed});
    }
    return result;
}

std::string display(const std::string& combo, const I18n& i18n) {
    // «Ctrl + Shift + U»، والأسهم بلغة البرنامج («السهم العلوي»).
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const auto plus = combo.find('+', start);
        parts.push_back(combo.substr(start, plus == std::string::npos ? std::string::npos : plus - start));
        if (plus == std::string::npos) {
            break;
        }
        start = plus + 1;
    }
    std::string& key = parts.back();
    static const std::pair<const char*, const char*> spoken[] = {
        {"Up", "key_up"},     {"Down", "key_down"},       {"Left", "key_left"},
        {"Right", "key_right"}, {"Space", "key_space"},   {"KP_0", "key_numpad0"},
        {"Numpad1..9", "key_numpad_digits"},
    };
    bool replaced = false;
    for (const auto& [name, textKey] : spoken) {
        if (key == name) {
            key = i18n.t(textKey);
            replaced = true;
        }
    }
    if (!replaced && key == "PageUp") key = "Page Up";
    if (!replaced && key == "PageDown") key = "Page Down";
    std::string text;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (parts[i].empty()) {
            continue;
        }
        if (!text.empty()) {
            text += " + ";
        }
        text += parts[i];
    }
    return text;
}

}  // namespace ump::shortcuts
