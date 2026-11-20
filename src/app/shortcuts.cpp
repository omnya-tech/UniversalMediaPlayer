#include "app/shortcuts.h"

#include <string_view>

#include "app/settings.h"

namespace ump::shortcuts {
namespace {

struct Shortcut {
    std::string_view id;
    std::string_view combo;
    bool fixed;
};

// بنفس ترتيب SHORTCUTS في core/shortcuts.py.
constexpr Shortcut kShortcuts[] = {
    // التشغيل
    {"play_pause", "Space", true},
    {"stop", "Ctrl+Space", true},
    {"mute", "M", false},
    {"volume_up", "Up", true},
    {"volume_down", "Down", true},
    {"volume_up_big", "Ctrl+Up", true},
    {"volume_down_big", "Ctrl+Down", true},
    {"seek_forward", "Right", true},
    {"seek_back", "Left", true},
    {"seek_percent", "Numpad1..9", true},
    {"seek_start", "Home", true},
    {"seek_end", "End", true},
    {"go_to_time", "Ctrl+G", false},
    {"jump_back", "Ctrl+Z", false},
    {"speed_up", "Alt+Up", true},
    {"speed_down", "Alt+Down", true},
    {"speed_reset", "Alt+KP_0", true},
    {"next_file", "PageDown", true},
    {"previous_file", "PageUp", true},
    {"loop_start", "A", false},
    {"loop_end", "B", false},
    {"loop_clear", "Shift+A", false},
    {"skip_silence", "S", false},
    {"skip_silence_level", "Shift+S", false},
    {"subtitles_toggle", "Ctrl+Shift+T", false},
    {"subtitle_repeat", "Ctrl+T", false},
    {"fullscreen", "F11", true},
    {"exit_fullscreen", "Escape", true},
    // الإعلانات
    {"time_status", "T", false},
    {"remaining", "R", false},
    {"duration", "E", false},
    {"stream_title", "N", false},
    {"toggle_announcements", "Ctrl+Alt+A", false},
    // العلامات
    {"bookmark_add", "Ctrl+B", false},
    {"bookmark_rename", "Ctrl+Alt+B", false},
    {"bookmark_next", "F2", true},
    {"bookmark_previous", "Shift+F2", true},
    {"bookmark_clear", "Ctrl+Shift+B", false},
    {"bookmarks_list", "Ctrl+Shift+L", false},
    // الفصول
    {"chapter_next", "Ctrl+PageDown", true},
    {"chapter_previous", "Ctrl+PageUp", true},
    {"chapter_current", "C", false},
    {"chapters_list", "Ctrl+Shift+C", false},
    // الملفات
    {"open", "Ctrl+O", false},
    {"open_folder", "Ctrl+Shift+O", false},
    {"open_url", "Ctrl+U", false},
    {"playlist", "Ctrl+L", false},
    {"save_playlist", "Ctrl+S", false},
    {"history", "Ctrl+H", false},
    {"exit", "Ctrl+Q", true},
    // الراديو
    {"radio_toggle", "Ctrl+Alt+O", false},
    {"radio", "Ctrl+Shift+U", false},
    {"radio_search", "Ctrl+Alt+F", false},
    {"radio_stop", "Ctrl+Alt+X", false},
    {"radio_copy_link", "Ctrl+Alt+C", false},
    {"favorite_next", "Ctrl+Alt+N", false},
    {"favorite_previous", "Ctrl+Alt+P", false},
    {"timeshift", "Ctrl+Shift+G", false},
    {"radio_record", "Ctrl+Shift+S", false},
    {"save_past", "Ctrl+Alt+S", false},
    {"radio_recordings", "Ctrl+Alt+R", false},
    // الصوت
    {"equalizer", "Ctrl+E", false},
    {"equalizer_next", "Q", false},
    {"equalizer_previous", "Shift+Q", false},
    {"next_audio_device", "Ctrl+Shift+A", false},
    // الأدوات
    {"options", "Ctrl+Shift+P", false},
    {"recorder", "Ctrl+Shift+R", false},
    {"quick_record", "Ctrl+R", false},
    {"media_editor", "Ctrl+Shift+X", false},
    {"user_guide", "F1", true},
    {"export_shortcuts", "Ctrl+Shift+H", false},
    {"diagnostics", "Ctrl+Shift+D", false},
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

}  // namespace ump::shortcuts
