// محرر الوسائط واختصاراته الشبحية والتسجيل السريع في النافذة الرئيسية
// (gui/tools_mixin.py وgui/editor_hotkeys.py وmain_window._on_start_recording_shortcut).

#include <wx/filename.h>

#include "app/logging.h"
#include "app/paths.h"
#include "core/formats.h"
#include "gui/editor_hotkeys.h"
#include "gui/main_window.h"
#include "gui/options_dialog.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

bool sameFile(const std::string& a, const std::string& b) {
    if (a.empty() || b.empty()) {
        return false;
    }
    wxFileName first(wxU8(a));
    wxFileName second(wxU8(b));
    first.MakeAbsolute();
    second.MakeAbsolute();
    return first.GetFullPath().CmpNoCase(second.GetFullPath()) == 0;
}

std::string joinKeys(const std::vector<std::string>& keys) {
    std::string text;
    for (const auto& key : keys) {
        text += (text.empty() ? "" : "، ") + key;
    }
    return text;
}

}  // namespace

void MainWindow::quickRecord() {
    // التسجيل الجاري يتوقف ويُحفظ؛ وإلا يبدأ تسجيل جديد فورًا
    if (recorder_ && recorder_->isRecording()) {
        recorder_->stopAndSave();
        return;
    }
    showRecorder();
    if (recorder_) {
        recorder_->setQuickMode(true);
        recorder_->toggleRecording();
    }
}

std::function<void()> MainWindow::releaseForEdit(const std::string& path) {
    // ويندوز لا يستبدل ملفًا يقفله VLC: يُفلت من المشغّل قبل حفظ بياناته
    // ويعود بعدها من موضعه وبحاله، دون أن تتغير قائمته
    if (currentPath_.empty() || ump::formats::isStreamUrl(currentPath_) || !sameFile(currentPath_, path)) {
        return {};
    }
    const double position = engine_.position();
    const bool wasPlaying = state_ == ump::PlayerState::Playing;
    engine_.close();
    const std::string reopenPath = currentPath_;
    return [this, reopenPath, position, wasPlaying] {
        if (closing_ || currentPath_ != reopenPath) {
            return;
        }
        engine_.open(reopenPath, position);
        if (!wasPlaying) {
            const std::weak_ptr<std::atomic<bool>> alive = alive_;
            wxTheApp->CallAfter([this, alive] {
                wxTimer* timer = new wxTimer();
                timer->Bind(wxEVT_TIMER, [this, alive, timer](wxTimerEvent&) {
                    if (auto flag = alive.lock(); flag && *flag) {
                        engine_.pause();
                    }
                    timer->Stop();
                    wxTheApp->CallAfter([timer] { delete timer; });
                });
                timer->StartOnce(300);
            });
        }
    };
}

MediaEditorFrame* MainWindow::ensureMediaEditor() {
    // الاختصارات الشبحية تنشئه مخفيًّا، والإغلاق يخفيه ولا يهدمه
    if (mediaEditor_) {
        return mediaEditor_;
    }
    MediaEditorFrame::Hooks hooks;
    hooks.announce = [this](const std::string& text) { announce(text, {}, true); };
    hooks.onHotkeysToggled = [this](bool enabled) { setEditorHotkeysEnabled(enabled); };
    // «إعدادات المحرر» تفتح الخيارات على تبويبه
    hooks.openSettings = [this] { showOptions(OptionsDialog::kEditorTab); };
    hooks.releaseElsewhere = [this](const std::string& path) { return releaseForEdit(path); };
    mediaEditor_ = new MediaEditorFrame(i18n_, settings_, std::move(hooks));
    return mediaEditor_;
}

void MainWindow::showMediaEditor() {
    MediaEditorFrame* editor = ensureMediaEditor();
    editor->Show();
    editor->Raise();
}

std::vector<std::string> MainWindow::registerEditorHotkeys() {
    // مفتاح التشغيل والإيقاف مسجّل دائمًا، والبقية فقط وهي مفعّلة
    const bool enabled = settings_.flag("enable_editor_hotkeys", true);
    const auto mapping = ump::editor_hotkeys::current(settings_);
    std::vector<std::string> failed;
    for (const auto& action : ump::editor_hotkeys::actions()) {
        if (action != "toggle" && !enabled) {
            continue;
        }
        const int id = ump::editor_hotkeys::idFor(action);
        if (editorHotkeyIds_.count(id)) {
            continue;
        }
        const auto& combo = mapping.at(action);
        if (RegisterHotKey(id, ump::editor_hotkeys::modifierFlags(combo.first),
                           ump::editor_hotkeys::keyCode(combo.second))) {
            editorHotkeyIds_.insert(id);
        } else {
            failed.push_back(ump::editor_hotkeys::comboText(combo));
        }
    }
    if (!failed.empty()) {
        // برنامج آخر حجز التركيبة
        ump::logging::warning("اختصارات المحرر محجوزة: " + joinKeys(failed));
    }
    return failed;
}

void MainWindow::unregisterEditorHotkeys(bool keepToggle) {
    const int toggle = ump::editor_hotkeys::idFor("toggle");
    for (auto it = editorHotkeyIds_.begin(); it != editorHotkeyIds_.end();) {
        if (keepToggle && *it == toggle) {
            ++it;
            continue;
        }
        UnregisterHotKey(*it);
        it = editorHotkeyIds_.erase(it);
    }
}

void MainWindow::refreshEditorHotkeysUi() {
    const bool enabled = settings_.flag("enable_editor_hotkeys", true);
    if (editorHotkeysItem_) {
        editorHotkeysItem_->SetItemLabel(wxU8(i18n_.format(
            "menu_editor_hotkeys",
            {{"keys", ump::editor_hotkeys::comboText(ump::editor_hotkeys::current(settings_).at("toggle"))}})));
        editorHotkeysItem_->Check(enabled);
    }
    if (mediaEditor_) {
        mediaEditor_->setHotkeysCheckbox(enabled);
    }
}

void MainWindow::setEditorHotkeysEnabled(bool enabled) {
    // من القائمة، أو خانة المحرر، أو مفتاح التشغيل والإيقاف
    settings_.setFlag("enable_editor_hotkeys", enabled);
    settings_.save();
    std::vector<std::string> failed;
    if (enabled) {
        failed = registerEditorHotkeys();
    } else {
        unregisterEditorHotkeys(true);
    }
    refreshEditorHotkeysUi();
    std::string message = enabled ? i18n_.t("ghost_on")
                                  : i18n_.format("ghost_off", {{"keys", ump::editor_hotkeys::comboText(
                                                                            ump::editor_hotkeys::current(settings_).at("toggle"))}});
    if (!failed.empty()) {
        message += " " + i18n_.format("ghost_failed", {{"keys", joinKeys(failed)}});
    }
    announce(message, {}, true);
}

bool MainWindow::onEditorHotkey(int hotkeyId) {
    const std::string action = ump::editor_hotkeys::actionFor(hotkeyId);
    if (action.empty()) {
        return false;
    }
    if (action == "toggle") {
        setEditorHotkeysEnabled(!settings_.flag("enable_editor_hotkeys", true));
        return true;
    }
    if (action == "open") {
        showMediaEditor();
        return true;
    }
    MediaEditorFrame* editor = ensureMediaEditor();
    if (action == "status") {
        announce(editor->ghostStatus(), {}, true);
        return true;
    }
    if (action == "run") {
        announce(editor->ghostRun(), {}, true);
        return true;
    }
    if (action == "cancel") {
        announce(editor->ghostCancel(), {}, true);
        return true;
    }
    if (action == "undo") {
        announce(editor->ghostUndoSegment(), {}, true);
        return true;
    }
    // الاختصارات تعمل على ما يُسمع في المحرر (محركه هو)، لا على المشغّل
    const std::string path = editor->player().currentPath();
    const auto position = path.empty() ? std::nullopt : editor->player().position();
    if (path.empty() || !position) {
        announce(i18n_.t("ghost_no_file"), {}, true);
        return true;
    }
    std::string message;
    if (action == "split") {
        message = editor->ghostSetSplit(path, *position);
    } else if (action == "start") {
        message = editor->ghostSegmentStart(path, *position);
    } else if (action == "end") {
        message = editor->ghostSegmentEnd(path, *position);
    } else if (action == "split_many") {
        message = editor->ghostAddToList(media_editor_ui::kSplitMany, path);
    } else {
        message = editor->ghostAddToList(media_editor_ui::kMerge, path);
    }
    announce(message, {}, true);
    return true;
}

void MainWindow::showOptions(int tab) {
    const std::string oldSkipLevel = skipLevelName();
    bool languageChanged = false;
    bool shortcutsChanged = false;
    bool themeChanged = false;
    bool radio = radioEnabled();
    {
        OptionsDialog dialog(this, i18n_, settings_, [this] { return showRadioSettings(); });
        if (tab >= 0) {
            dialog.selectTab(tab);
        }
        if (dialog.ShowModal() != wxID_OK) {
            SetFocus();
            return;
        }
        languageChanged = dialog.applyToSettings();
        shortcutsChanged = dialog.shortcutsChanged();
        themeChanged = dialog.themeChanged();
        radio = dialog.radioEnabled();
    }
    // اللغة أو الاختصارات تغيّرت: القوائم تُبنى من جديد بنصوصها، بعد انتهاء
    // حدث القائمة الذي فتح النافذة (البناء يهدم القائمة الحالية)
    if (languageChanged || shortcutsChanged) {
        i18n_.setLanguage(settings_.language());
        const std::weak_ptr<std::atomic<bool>> alive = alive_;
        CallAfter([this, alive] {
            if (auto flag = alive.lock(); flag && *flag) {
                buildMenu();
                updateWindowTitle();
            }
        });
    }
    // تشغيل الراديو أو إيقافه له أثر فوري (المحطة والتسجيلات)
    setRadioEnabled(radio, false);
    // مستوى تخطي السكوت الجديد يُطبَّق على الملف المفتوح
    if (settings_.flag("skip_silence", false) && skipLevelName() != oldSkipLevel && !currentPath_.empty()) {
        const std::string path = currentPath_;
        stopSilenceAnalysis();
        analyzeSilences(path);
    }
    unregisterGlobalMediaKeys();
    registerGlobalMediaKeys();
    seekSlider_->SetHelpText(wxU8(seekHelpText()));
    // التنقل بين ملفات المجلد قد تغيّر: اختصاره في القائمة يتبعه
    if (!languageChanged && !shortcutsChanged) {
        const std::weak_ptr<std::atomic<bool>> alive = alive_;
        CallAfter([this, alive] {
            if (auto flag = alive.lock(); flag && *flag) {
                buildMenu();
            }
        });
    }
    unregisterEditorHotkeys(false);
    const auto failed = registerEditorHotkeys();
    refreshEditorHotkeysUi();
    if (mediaEditor_) {
        mediaEditor_->applySettings();
    }
    std::string message = i18n_.t("options_saved_announcement");
    if (!failed.empty()) {
        message += " " + i18n_.format("ghost_failed", {{"keys", joinKeys(failed)}});
    }
    announce(message, {}, true);
    if (themeChanged) {
        // الوضع الداكن في ويندوز لا يتغير والنوافذ مفتوحة
        wxMessageBox(wxU8(i18n_.t("options_theme_restart")), wxU8(i18n_.t("options_dialog_title")), wxICON_INFORMATION, this);
    }
    SetFocus();
}
