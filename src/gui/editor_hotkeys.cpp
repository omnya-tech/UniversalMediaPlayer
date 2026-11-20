#include "gui/editor_hotkeys.h"

#include <wx/defs.h>

#include "app/i18n.h"
#include "app/settings.h"

namespace ump::editor_hotkeys {

const std::vector<ModifierChoice>& modifierChoices() {
    // كلها مفتاحان مساعدان على الأقل: مساعد واحد يخطف اختصارات شائعة
    static const std::vector<ModifierChoice> choices = {
        {"ctrl+alt+shift", wxMOD_CONTROL | wxMOD_ALT | wxMOD_SHIFT, "Ctrl+Alt+Shift"},
        {"ctrl+alt", wxMOD_CONTROL | wxMOD_ALT, "Ctrl+Alt"},
        {"ctrl+shift", wxMOD_CONTROL | wxMOD_SHIFT, "Ctrl+Shift"},
        {"alt+shift", wxMOD_ALT | wxMOD_SHIFT, "Alt+Shift"},
        {"ctrl+win", wxMOD_CONTROL | wxMOD_WIN, "Ctrl+Win"},
        {"alt+win", wxMOD_ALT | wxMOD_WIN, "Alt+Win"},
    };
    return choices;
}

const std::vector<std::pair<std::string, int>>& keyChoices() {
    static const std::vector<std::pair<std::string, int>> keys = [] {
        std::vector<std::pair<std::string, int>> list;
        for (char c = 'A'; c <= 'Z'; ++c) {
            list.emplace_back(std::string(1, c), c);
        }
        for (char d = '0'; d <= '9'; ++d) {
            list.emplace_back(std::string(1, d), d);
        }
        for (int n = 1; n <= 12; ++n) {
            list.emplace_back("F" + std::to_string(n), WXK_F1 + n - 1);
        }
        list.insert(list.end(), {{"Enter", WXK_RETURN},
                                 {"Space", WXK_SPACE},
                                 {"Backspace", WXK_BACK},
                                 {"Insert", WXK_INSERT},
                                 {"Delete", WXK_DELETE},
                                 {"Home", WXK_HOME},
                                 {"End", WXK_END},
                                 {"PageUp", WXK_PAGEUP},
                                 {"PageDown", WXK_PAGEDOWN}});
        return list;
    }();
    return keys;
}

namespace {
const std::vector<std::pair<std::string, Combo>>& defaults() {
    static const std::vector<std::pair<std::string, Combo>> list = {
        {"toggle", {"ctrl+alt+shift", "G"}},     {"open", {"ctrl+alt+shift", "O"}},
        {"split", {"ctrl+alt+shift", "S"}},      {"start", {"ctrl+alt+shift", "B"}},
        {"end", {"ctrl+alt+shift", "E"}},        {"undo", {"ctrl+alt+shift", "Z"}},
        {"split_many", {"ctrl+alt+shift", "L"}}, {"merge", {"ctrl+alt+shift", "M"}},
        {"status", {"ctrl+alt+shift", "I"}},     {"run", {"ctrl+alt+shift", "Enter"}},
        {"cancel", {"ctrl+alt+shift", "C"}},
    };
    return list;
}
}  // namespace

const std::vector<std::string>& actions() {
    static const std::vector<std::string> list = [] {
        std::vector<std::string> names;
        for (const auto& [action, combo] : defaults()) {
            names.push_back(action);
        }
        return names;
    }();
    return list;
}

Combo defaultCombo(const std::string& action) {
    for (const auto& [name, combo] : defaults()) {
        if (name == action) {
            return combo;
        }
    }
    return {"ctrl+alt+shift", "G"};
}

int idFor(const std::string& action) {
    const auto& list = actions();
    for (std::size_t i = 0; i < list.size(); ++i) {
        if (list[i] == action) {
            return kIdBase + static_cast<int>(i);
        }
    }
    return -1;
}

std::string actionFor(int hotkeyId) {
    const int index = hotkeyId - kIdBase;
    const auto& list = actions();
    return index >= 0 && index < static_cast<int>(list.size()) ? list[static_cast<std::size_t>(index)] : std::string();
}

int modifierFlags(const std::string& name) {
    for (const auto& choice : modifierChoices()) {
        if (name == choice.name) {
            return choice.flags;
        }
    }
    return -1;
}

int keyCode(const std::string& name) {
    for (const auto& [key, code] : keyChoices()) {
        if (key == name) {
            return code;
        }
    }
    return -1;
}

std::map<std::string, Combo> current(const Settings& settings) {
    std::map<std::string, Combo> mapping;
    for (const auto& action : actions()) {
        Combo combo = defaultCombo(action);
        const auto value = settings.jsonValue(("editor_hotkey_" + action).c_str());
        if (value.is_array() && value.size() == 2 && value[0].is_string() && value[1].is_string()) {
            Combo saved{value[0].get<std::string>(), value[1].get<std::string>()};
            if (modifierFlags(saved.first) >= 0 && keyCode(saved.second) >= 0) {
                combo = saved;
            }
        }
        mapping[action] = combo;
    }
    return mapping;
}

std::string comboText(const Combo& combo) {
    for (const auto& choice : modifierChoices()) {
        if (combo.first == choice.name) {
            return std::string(choice.label) + "+" + combo.second;
        }
    }
    return combo.first + "+" + combo.second;
}

std::vector<std::pair<std::string, std::string>> findDuplicates(const std::map<std::string, Combo>& mapping) {
    std::map<Combo, std::string> seen;
    std::vector<std::pair<std::string, std::string>> duplicates;
    for (const auto& action : actions()) {
        const Combo& combo = mapping.at(action);
        const auto found = seen.find(combo);
        if (found != seen.end()) {
            duplicates.emplace_back(found->second, action);
        } else {
            seen[combo] = action;
        }
    }
    return duplicates;
}

std::string helpText(const I18n& i18n, const std::map<std::string, Combo>& mapping) {
    std::string text;
    for (const auto& action : actions()) {
        if (!text.empty()) {
            text += "\n";
        }
        const auto found = mapping.find(action);
        const Combo combo = found == mapping.end() ? defaultCombo(action) : found->second;
        text += i18n.format("ghost_help_line", {{"keys", comboText(combo)}, {"action", i18n.t("ghost_action_" + action)}});
    }
    return text;
}

}  // namespace ump::editor_hotkeys
