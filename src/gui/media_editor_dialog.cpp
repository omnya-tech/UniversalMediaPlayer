#include "gui/media_editor_dialog.h"

#include <windows.h>
#include <mmsystem.h>
#include <wx/choicdlg.h>
#include <wx/filename.h>
#include <wx/gauge.h>
#include <wx/notebook.h>
#include <wx/simplebook.h>
#include <wx/dirdlg.h>

#include <algorithm>
#include <cmath>

#include "app/output_folders.h"
#include "app/paths.h"
#include "app/shortcuts.h"
#include "core/media_analysis.h"
#include "core/media_editor.h"
#include "core/time_input.h"
#include "gui/editor_hotkeys.h"
#include "gui/player_icons.h"

namespace {

namespace fs = std::filesystem;
using namespace media_editor_ui;

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

// اختيارات التقسيم التلقائي وحذف السكوت وتحسين الصوت (core/silence.py وcore/audio_enhance.py)
const std::vector<std::string> kAutoSplitModes = {"equal", "silence", "near_silence"};
const std::vector<int> kPartMinutes = {1, 2, 3, 5, 10, 15, 20, 30, 45, 60};
const std::vector<double> kMinSilenceSeconds = {0.5, 1, 2, 3, 5};
const std::vector<int> kPaddingMilliseconds = {100, 200, 300, 500};
const std::vector<std::optional<double>> kSilenceThresholds = {std::nullopt, -50.0, -40.0, -30.0};
const std::vector<std::string> kCleanLevels = {"off", "clean", "denoise"};
// من خفض 20 ديسيبل إلى رفع 20 بخطوة 2
const std::vector<int> kGainSteps = {-20, -18, -16, -14, -12, -10, -8, -6, -4, -2, 0,
                                     2,   4,   6,   8,   10,  12,  14,  16,  18,  20};
const std::vector<int> kFadeSeconds = {0, 1, 2, 3, 5, 10};
const std::vector<std::string> kChapterModes = {"split", "from_bookmarks"};
// الترقيق والتضخيم بأنصاف درجات (12 نصف درجة = ديوان)
const std::vector<int> kPitchSteps = {-12, -11, -10, -9, -8, -7, -6, -5, -4, -3, -2, -1, 0,
                                      1,   2,   3,   4,  5,  6,  7,  8,  9,  10, 11, 12};
const std::vector<std::string> kSaveLocations = {"editor", "source", "custom", "ask"};
constexpr double kPreviewSeconds = 10.0;
// «سماع ما حول نقطة القص»: ثوانٍ قبلها وبعدها
constexpr double kAroundSplit = 3.0;

std::string baseName(const std::string& path) {
    return path.empty() ? std::string() : ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).filename());
}

bool exists(const std::string& path) {
    std::error_code error;
    return fs::exists(ump::paths::pathFromUtf8(path), error);
}

// (المسار بلا امتداد، الامتداد)
std::pair<std::string, std::string> splitExtension(const std::string& path) {
    const fs::path p = ump::paths::pathFromUtf8(path);
    const std::string ext = ump::paths::pathToUtf8(p.extension());
    return {path.substr(0, path.size() - ext.size()), ext};
}

// مسار غير مستخدم: (2) و(3)... قبل الامتداد.
std::string uniquePath(const std::string& path) {
    if (!exists(path)) {
        return path;
    }
    const auto [base, ext] = splitExtension(path);
    for (int counter = 2;; ++counter) {
        const std::string candidate = base + " (" + std::to_string(counter) + ")" + ext;
        if (!exists(candidate)) {
            return candidate;
        }
    }
}

std::string joinFolder(const std::optional<fs::path>& folder, const std::string& base) {
    if (!folder) {
        return base;
    }
    return ump::paths::pathToUtf8(*folder / ump::paths::pathFromUtf8(base).filename());
}

// أسماء أجزاء بالترقيم نفسه، ورقم تمييز واحد للمجموعة كلها لو وُجد اسم.
std::vector<std::string> partPaths(const ump::I18n& i18n, const std::string& path, int count, int width,
                                   const std::optional<fs::path>& folder) {
    auto [base, ext] = splitExtension(path);
    base = joinFolder(folder, base);
    std::vector<std::string> names;
    for (int n = 1; n <= count; ++n) {
        std::string number = std::to_string(n);
        if (static_cast<int>(number.size()) < width) {
            number.insert(0, static_cast<std::size_t>(width) - number.size(), '0');
        }
        names.push_back(base + " - " + i18n.format("editor_part_name", {{"number", number}}));
    }
    for (int counter = 1;; ++counter) {
        const std::string suffix = counter == 1 ? std::string() : " (" + std::to_string(counter) + ")";
        std::vector<std::string> candidates;
        bool taken = false;
        for (const auto& name : names) {
            candidates.push_back(name + suffix + ext);
            taken = taken || exists(candidates.back());
        }
        if (!taken) {
            return candidates;
        }
    }
}

std::vector<std::string> autoSplitPaths(const ump::I18n& i18n, const std::string& path, int count,
                                        const std::optional<fs::path>& folder) {
    return partPaths(i18n, path, count, std::max(2, static_cast<int>(std::to_string(count).size())), folder);
}

std::pair<std::string, std::string> splitOutputPaths(const ump::I18n& i18n, const std::string& path,
                                                     const std::optional<fs::path>& folder) {
    const auto paths = partPaths(i18n, path, 2, 1, folder);
    return {paths[0], paths[1]};
}

void playChime(bool error) {
    PlaySoundW(error ? L"SystemExclamation" : L"SystemAsterisk", nullptr, SND_ALIAS | SND_ASYNC);
}

std::vector<fs::path> toPaths(const std::vector<std::string>& paths) {
    std::vector<fs::path> result;
    for (const auto& path : paths) {
        result.push_back(ump::paths::pathFromUtf8(path));
    }
    return result;
}

}  // namespace

// ===================================================================== الحقول

std::optional<double> media_editor_ui::TimeField::value() {
    const auto parsed = ump::time_input::parse(toU8(text->GetValue()));
    if (!parsed) {
        dialog->showError(dialog->i18n().format("editor_err_time", {{"field", label}}));
        text->SetFocus();
    }
    return parsed;
}

void media_editor_ui::SingleFile::setPath(const std::string& value) {
    path = value;
    text->SetValue(wxU8(dialog->durationText(value)));
    if (onChange) {
        onChange();
    }
}

int media_editor_ui::FileList::add(const std::vector<std::string>& files) {
    int added = 0;
    for (const auto& path : files) {
        if (std::find(paths.begin(), paths.end(), path) == paths.end()) {
            paths.push_back(path);
            listbox->Append(wxU8(baseName(path)));
            ++added;
        }
    }
    wxArrayInt selections;
    if (added && listbox->GetSelections(selections) == 0) {
        listbox->SetSelection(static_cast<int>(paths.size()) - added);
    }
    return added;
}

void media_editor_ui::FileList::setMain(const std::string& previous, const std::string& path) {
    if (path.empty() || path == previous) {
        return;
    }
    const auto old = std::find(paths.begin(), paths.end(), previous);
    const auto present = std::find(paths.begin(), paths.end(), path);
    if (present != paths.end()) {
        // في القائمة أصلًا: يبقى في مكانه، والسابق يخرج إن كان هناك
        if (!previous.empty() && old != paths.end()) {
            const int index = static_cast<int>(old - paths.begin());
            paths.erase(old);
            listbox->Delete(static_cast<unsigned>(index));
        }
        return;
    }
    if (!previous.empty() && old != paths.end()) {
        const int index = static_cast<int>(old - paths.begin());
        *old = path;
        listbox->SetString(static_cast<unsigned>(index), wxU8(baseName(path)));
        return;
    }
    paths.insert(paths.begin(), path);
    listbox->Insert(wxU8(baseName(path)), 0);
    wxArrayInt selections;
    if (listbox->GetSelections(selections) == 0) {
        listbox->SetSelection(0);
    }
}

void media_editor_ui::FileList::remove() {
    wxArrayInt selections;
    listbox->GetSelections(selections);
    if (selections.IsEmpty()) {
        return;
    }
    std::vector<int> selected(selections.begin(), selections.end());
    std::sort(selected.rbegin(), selected.rend());
    for (const int index : selected) {
        paths.erase(paths.begin() + index);
        listbox->Delete(static_cast<unsigned>(index));
    }
    if (!paths.empty()) {
        listbox->SetSelection(std::min(selected.back(), static_cast<int>(paths.size()) - 1));
    }
    const auto& i18n = dialog->i18n();
    dialog->announce(i18n.format("editor_files_removed",
                                 {{"files", i18n.countPhrase("count_files", static_cast<long long>(selected.size()))}}));
}

void media_editor_ui::FileList::clearAll() {
    paths.clear();
    listbox->Clear();
    dialog->announce(dialog->i18n().t("editor_list_cleared"));
}

void media_editor_ui::FileList::move(int step) {
    wxArrayInt selections;
    if (listbox->GetSelections(selections) != 1) {
        return;
    }
    const int index = selections[0];
    const int target = index + step;
    if (target < 0 || target >= static_cast<int>(paths.size())) {
        return;
    }
    std::swap(paths[static_cast<std::size_t>(index)], paths[static_cast<std::size_t>(target)]);
    listbox->SetString(static_cast<unsigned>(index), wxU8(baseName(paths[static_cast<std::size_t>(index)])));
    listbox->SetString(static_cast<unsigned>(target), wxU8(baseName(paths[static_cast<std::size_t>(target)])));
    listbox->SetSelection(wxNOT_FOUND);
    listbox->SetSelection(target);
    listbox->SetFocus();
    dialog->announce(dialog->i18n().format(
        "editor_moved", {{"name", baseName(paths[static_cast<std::size_t>(target)])}, {"position", std::to_string(target + 1)}}));
}

// ===================================================================== النافذة

MediaEditorFrame::MediaEditorFrame(const ump::I18n& i18n, ump::Settings& settings, Hooks hooks)
    : wxFrame(nullptr, wxID_ANY, wxU8(i18n.t("editor_title")), wxDefaultPosition, wxSize(700, 640)),
      i18n_(i18n),
      settings_(settings),
      hooks_(std::move(hooks)) {
    std::weak_ptr<bool> alive = alive_;
    player_ = std::make_unique<EditorPlayer>(
        settings_, i18n_,
        [this, alive](const std::string& text) {
            if (auto flag = alive.lock(); flag && *flag) {
                announce(text);
            }
        },
        [this, alive](bool playing) {
            if (auto flag = alive.lock(); flag && *flag) {
                setPlaying(playing);
            }
        },
        hooks_.releaseElsewhere);
    SetIcon(wxIcon(wxT("IDI_APP_ICON"), wxBITMAP_TYPE_ICO_RESOURCE));
    buildUi();
    Bind(wxEVT_CHAR_HOOK, &MediaEditorFrame::onPlayerKey, this);
    livePitchTimer_.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { applyLivePitch(); });
    livePitchTimer_.Start(250);
    // Ctrl+Enter مسرّع: وإلا ضغط الزر الذي عليه التركيز قبل أن يصل إلى onPlayerKey
    const int runId = wxWindow::NewControlId();
    wxAcceleratorEntry run[2];
    run[0].Set(wxACCEL_CTRL, WXK_RETURN, runId);
    run[1].Set(wxACCEL_CTRL, WXK_NUMPAD_ENTER, runId);
    SetAcceleratorTable(wxAcceleratorTable(2, run));
    Bind(wxEVT_MENU, [this](wxCommandEvent&) { start(); }, runId);
    Bind(wxEVT_CLOSE_WINDOW, &MediaEditorFrame::onClose, this);
}

MediaEditorFrame::~MediaEditorFrame() {
    *alive_ = false;
    cancel_ = true;
    if (worker_.joinable()) {
        worker_.join();
    }
    if (player_) {
        player_->close();
    }
}

void MediaEditorFrame::announce(const std::string& text) {
    if (hooks_.announce && !text.empty()) {
        hooks_.announce(text);
    }
}

void MediaEditorFrame::showError(const std::string& text) {
    playChime(true);
    wxMessageBox(wxU8(text), wxU8(i18n_.t("title_error")), wxICON_ERROR, this);
}

std::string MediaEditorFrame::durationText(const std::string& path) {
    const std::string name = baseName(path);
    const fs::path file = ump::paths::pathFromUtf8(path);
    std::error_code error;
    const auto stamp = fs::last_write_time(file, error);
    const auto key = std::make_pair(path, error ? 0LL : static_cast<long long>(stamp.time_since_epoch().count()));
    auto found = durations_.find(key);
    if (found == durations_.end()) {
        try {
            found = durations_.emplace(key, ump::editor::duration(file, i18n_)).first;
        } catch (const std::exception&) {
            return name;
        }
    }
    return i18n_.format("editor_file_with_duration",
                        {{"name", name}, {"duration", ump::time_input::formatPrecise(found->second)}});
}

void MediaEditorFrame::timeField(wxWindow* page, wxBoxSizer* sizer, const std::string& label, TimeField& field,
                                 std::function<std::string()> fileGetter) {
    field.dialog = this;
    field.label = label;
    field.fileGetter = std::move(fileGetter);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    // العنوان قبل الخانة: قارئ الشاشة يسمّي الخانة بالنص الذي يسبقها
    auto* caption = new wxStaticText(page, wxID_ANY, wxU8(label));
    field.text = new wxTextCtrl(page, wxID_ANY, wxString(), wxDefaultPosition, wxSize(120, -1));
    field.text->SetName(wxU8(label));
    field.text->SetHint(wxU8(i18n_.t("editor_time_hint")));
    registerTimeField(&field);
    auto* positionButton = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_use_position")));
    positionButton->SetName(wxU8(i18n_.t("editor_use_position") + " - " + label));
    positionButton->Bind(wxEVT_BUTTON, [this, &field](wxCommandEvent&) {
        const auto position = playerPosition();
        if (!position) {
            announce(i18n_.t("editor_no_position"));
            return;
        }
        const std::string value = ump::time_input::formatPrecise(*position);
        field.text->SetValue(wxU8(value));
        announce(i18n_.format("editor_position_set", {{"time", value}}));
    });
    row->Add(caption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    row->Add(field.text, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    row->Add(positionButton, 0, wxALIGN_CENTER_VERTICAL);
    if (field.fileGetter) {
        auto* bookmarkButton = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_from_bookmark")));
        bookmarkButton->SetName(wxU8(i18n_.t("editor_from_bookmark") + " - " + label));
        bookmarkButton->Bind(wxEVT_BUTTON, [this, &field](wxCommandEvent&) {
            const auto seconds = chooseBookmark(field.fileGetter(), field.label);
            if (!seconds) {
                return;
            }
            const std::string value = ump::time_input::formatPrecise(*seconds);
            field.text->SetValue(wxU8(value));
            field.text->SetFocus();
            announce(i18n_.format("editor_position_set", {{"time", value}}));
        });
        row->Add(bookmarkButton, 0, wxALIGN_CENTER_VERTICAL | wxLEFT, 8);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
}

void MediaEditorFrame::singleFile(wxWindow* page, wxBoxSizer*, SingleFile& field, std::function<void()> onChange) {
    // ملف الصفحة من الخانة الواحدة فوق التبويبات (setSharedFile): هنا قيمته وحدها
    field.dialog = this;
    field.onChange = std::move(onChange);
    field.text = new wxTextCtrl(page, wxID_ANY, wxU8(i18n_.t("editor_no_file")), wxDefaultPosition, wxDefaultSize,
                                wxTE_READONLY);
    field.text->Hide();
}

void MediaEditorFrame::setSharedFile(const std::string& path) {
    for (auto& [page, field] : singleFiles_) {
        field->setPath(path);
    }
    // وهو أول ملف في الدمج وفي تقسيم عدة ملفات
    splitManyList_.setMain(sharedPath_, path);
    mergeList_.setMain(sharedPath_, path);
    sharedPath_ = path;
    sharedText_->SetValue(wxU8(durationText(path)));
}

void MediaEditorFrame::syncSharedFile() {
    // في الدمج وتقسيم عدة ملفات الخانة هي الملف الأول في القائمة
    const int page = currentPage();
    const char* key = page == kMerge       ? "editor_file_label_merge"
                      : page == kSplitMany ? "editor_file_label_split_many"
                                           : "editor_file_label";
    const wxString label = wxU8(i18n_.t(key));
    if (sharedLabel_->GetLabel() != label) {
        sharedLabel_->SetLabel(label);
        sharedText_->SetName(label);
        sharedLabel_->GetParent()->Layout();
    }
}

void MediaEditorFrame::fileList(wxWindow* page, wxBoxSizer* sizer, const std::string& label, bool ordered,
                                FileList& list) {
    list.dialog = this;
    sizer->Add(new wxStaticText(page, wxID_ANY, wxU8(label)), 0, wxLEFT | wxRIGHT | wxTOP, 12);
    list.listbox = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(-1, 140), 0, nullptr, wxLB_EXTENDED);
    list.listbox->SetName(wxU8(label));
    sizer->Add(list.listbox, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    std::vector<std::pair<const char*, std::function<void()>>> buttons = {
        {"editor_add_files",
         [this, &list] {
             const auto paths = askOpenFiles(true);
             std::vector<std::string> fresh;
             for (const auto& path : paths) {
                 if (std::find(list.paths.begin(), list.paths.end(), path) == list.paths.end()) {
                     fresh.push_back(path);
                 }
             }
             const int added = list.add(paths);
             if (added) {
                 announce(i18n_.format("editor_files_added", {{"files", i18n_.countPhrase("count_files", added)}}));
                 playAdded(fresh.front());
             }
         }},
        {"editor_remove", [&list] { list.remove(); }}};
    if (ordered) {
        buttons.push_back({"editor_move_up", [&list] { list.move(-1); }});
        buttons.push_back({"editor_move_down", [&list] { list.move(1); }});
    }
    buttons.push_back({"editor_clear", [&list] { list.clearAll(); }});
    for (auto& [key, handler] : buttons) {
        auto* button = new wxButton(page, wxID_ANY, wxU8(i18n_.t(key)));
        button->Bind(wxEVT_BUTTON, [handler](wxCommandEvent&) { handler(); });
        row->Add(button, 0, wxRIGHT, 8);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
}

wxChoice* MediaEditorFrame::choiceRow(wxWindow* page, wxBoxSizer* sizer, const std::string& labelKey,
                                      const std::vector<std::string>& labels, int selection) {
    // العنوان أولًا ليسمّي قارئ الشاشة القائمة
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    auto* caption = new wxStaticText(page, wxID_ANY, wxU8(i18n_.t(labelKey)));
    wxArrayString items;
    for (const auto& label : labels) {
        items.Add(wxU8(label));
    }
    auto* choice = new wxChoice(page, wxID_ANY, wxDefaultPosition, wxDefaultSize, items);
    choice->SetName(wxU8(i18n_.t(labelKey)));
    choice->SetSelection(selection);
    row->Add(caption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    row->Add(choice, 0, wxALIGN_CENTER_VERTICAL);
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    return choice;
}

std::string MediaEditorFrame::secondsLabel(double seconds) const {
    if (seconds == 0.5) {
        return i18n_.t("editor_half_second");
    }
    return i18n_.countPhrase("count_seconds", static_cast<long long>(seconds));
}

void MediaEditorFrame::silenceChoices(wxWindow* page, wxBoxSizer* sizer, const std::string& minSilenceKey,
                                      wxChoice*& threshold, wxChoice*& minSilence) {
    std::vector<std::string> thresholds;
    for (const auto& db : kSilenceThresholds) {
        thresholds.push_back(i18n_.t(db ? "editor_threshold_" + std::to_string(static_cast<int>(std::abs(*db)))
                                        : std::string("editor_threshold_auto")));
    }
    threshold = choiceRow(page, sizer, "editor_threshold_label", thresholds, 0);
    std::vector<std::string> mins;
    for (const double seconds : kMinSilenceSeconds) {
        mins.push_back(secondsLabel(seconds));
    }
    minSilence = choiceRow(page, sizer, minSilenceKey, mins, 1);
}

wxPanel* MediaEditorFrame::pageWithDescription(const std::string& description, wxBoxSizer*& sizer) {
    auto* page = new wxPanel(pageParent_);
    sizer = new wxBoxSizer(wxVERTICAL);
    page->SetSizer(sizer);
    auto* text = new wxStaticText(page, wxID_ANY, wxU8(description));
    text->Wrap(560);
    sizer->Add(text, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    return page;
}

std::string MediaEditorFrame::bookmarkKey() const {
    return ump::shortcuts::display(ump::shortcuts::current("bookmark_add", settings_), i18n_);
}

void MediaEditorFrame::buildUi() {
    auto* panel = new wxPanel(this);
    auto* outer = new wxBoxSizer(wxVERTICAL);

    // الملف الواحد فوق التبويبات: كل عملية على ملف تعمل عليه
    auto* fileRow = new wxBoxSizer(wxHORIZONTAL);
    sharedLabel_ = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("editor_file_label")));
    fileRow->Add(sharedLabel_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    sharedText_ = new wxTextCtrl(panel, wxID_ANY, wxU8(i18n_.t("editor_no_file")), wxDefaultPosition, wxDefaultSize,
                                 wxTE_READONLY);
    sharedText_->SetName(wxU8(i18n_.t("editor_file_label")));
    sharedButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("editor_choose_file")));
    sharedButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        const auto paths = askOpenFiles(false);
        if (!paths.empty()) {
            setSharedFile(paths[0]);
            announce(toU8(sharedText_->GetValue()));
            playAdded(paths[0]);
        }
    });
    fileRow->Add(sharedText_, 1, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    fileRow->Add(sharedButton_, 0, wxALIGN_CENTER_VERTICAL);
    outer->Add(fileRow, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);

    // أربعة تبويبات، وفي كل منها قائمة «العملية» تختار صفحتها
    notebook_ = new wxNotebook(panel, wxID_ANY);
    notebook_->SetName(wxU8(i18n_.t("editor_mode_label")));
    using Builder = wxPanel* (MediaEditorFrame::*)();
    const std::map<int, Builder> builders = {
        {kSplit, &MediaEditorFrame::buildSplitPage},       {kSplitMany, &MediaEditorFrame::buildSplitManyPage},
        {kSegments, &MediaEditorFrame::buildSegmentsPage}, {kMerge, &MediaEditorFrame::buildMergePage},
        {kAutoSplit, &MediaEditorFrame::buildAutoSplitPage}, {kSilence, &MediaEditorFrame::buildSilencePage},
        {kTags, &MediaEditorFrame::buildTagsPage},         {kEnhance, &MediaEditorFrame::buildEnhancePage},
        {kCutOut, &MediaEditorFrame::buildCutOutPage},     {kChapters, &MediaEditorFrame::buildChaptersPage},
        {kExtract, &MediaEditorFrame::buildExtractPage},
    };
    tabPages_ = {{kSplit, kSplitMany, kSegments, kAutoSplit, kCutOut}, {kMerge}, {kEnhance, kSilence},
                 {kTags, kChapters, kExtract}};
    const char* tabTitles[] = {"editor_tab_cut", "editor_tab_merge", "editor_tab_audio", "editor_tab_file"};
    for (std::size_t tab = 0; tab < tabPages_.size(); ++tab) {
        auto* tabPanel = new wxPanel(notebook_);
        auto* tabSizer = new wxBoxSizer(wxVERTICAL);
        wxChoice* operations = nullptr;
        if (tabPages_[tab].size() > 1) {
            wxArrayString names;
            for (const int page : tabPages_[tab]) {
                names.Add(wxU8(pageTitle(page)));
            }
            auto* row = new wxBoxSizer(wxHORIZONTAL);
            auto* caption = new wxStaticText(tabPanel, wxID_ANY, wxU8(i18n_.t("editor_operation_label")));
            operations = new wxChoice(tabPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, names);
            operations->SetName(wxU8(i18n_.t("editor_operation_label")));
            row->Add(caption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
            row->Add(operations, 0, wxALIGN_CENTER_VERTICAL);
            // قائمة العملية أول ما يصل إليه Tab في التبويب
            tabSizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
            operations->Bind(wxEVT_CHOICE, [this, tab](wxCommandEvent&) { onOperationChosen(static_cast<int>(tab)); });
        }
        if (tab == 0) {
            // طريقة قص الفيديو تخص القص وحده: الصوت يُقص بدقة دائمًا
            auto* modeRow = new wxBoxSizer(wxHORIZONTAL);
            wxArrayString modes;
            modes.Add(wxU8(i18n_.t("editor_video_mode_fast")));
            modes.Add(wxU8(i18n_.t("editor_video_mode_precise")));
            auto* modeCaption = new wxStaticText(tabPanel, wxID_ANY, wxU8(i18n_.t("editor_video_mode_label")));
            videoMode_ = new wxChoice(tabPanel, wxID_ANY, wxDefaultPosition, wxDefaultSize, modes);
            videoMode_->SetName(wxU8(i18n_.t("editor_video_mode_label")));
            videoMode_->SetSelection(settings_.flag("editor_video_precise", false) ? 1 : 0);
            videoMode_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
                settings_.setFlag("editor_video_precise", precise());
                settings_.save();
            });
            modeRow->Add(modeCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
            modeRow->Add(videoMode_, 0, wxALIGN_CENTER_VERTICAL);
            tabSizer->Add(modeRow, 0, wxLEFT | wxRIGHT | wxTOP, 12);
        }
        auto* book = new wxSimplebook(tabPanel, wxID_ANY);
        pageParent_ = book;
        for (const int page : tabPages_[tab]) {
            book->AddPage((this->*builders.at(page))(), wxU8(pageTitle(page)));
        }
        tabSizer->Add(book, 1, wxEXPAND | wxALL, 4);
        tabPanel->SetSizer(tabSizer);
        notebook_->AddPage(tabPanel, wxU8(i18n_.t(tabTitles[tab])));
        books_.push_back(book);
        operationChoices_.push_back(operations);
        // آخر عملية اختارها المستخدم في هذا التبويب
        const int last = static_cast<int>(settings_.number(("editor_last_operation_" + std::to_string(tab)).c_str(), 0));
        if (last > 0 && last < static_cast<int>(tabPages_[tab].size())) {
            book->SetSelection(static_cast<size_t>(last));
        }
        if (operations) {
            operations->SetSelection(static_cast<int>(book->GetSelection()));
        }
    }
    pageParent_ = nullptr;
    notebook_->Bind(wxEVT_NOTEBOOK_PAGE_CHANGED, [this](wxBookCtrlEvent& event) {
        updateRunLabel();
        syncSharedFile();
        event.Skip();
    });
    singleFiles_ = {{kSplit, &splitFile_},     {kSegments, &segmentsFile_}, {kAutoSplit, &autoFile_},
                    {kSilence, &silenceFile_}, {kTags, &tagsFile_},         {kEnhance, &enhanceFile_},
                    {kCutOut, &cutOutFile_},   {kChapters, &chaptersFile_}, {kExtract, &extractFile_}};
    syncSharedFile();
    outer->Add(notebook_, 1, wxEXPAND | wxALL, 8);
    auto* marksHint = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("editor_marks_hint")));
    outer->Add(marksHint, 0, wxLEFT | wxRIGHT, 12);

    // صف التشغيل من اليسار لليمين حتى في العربية: الاتجاه للزمن لا للقراءة
    outer->Add(new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("editor_player_label"))), 0, wxLEFT | wxRIGHT, 12);
    const bool rtl = GetLayoutDirection() == wxLayout_RightToLeft;
    auto* playerPanel = new wxPanel(panel);
    playerPanel->SetLayoutDirection(wxLayout_LeftToRight);
    auto* playerRow = new wxBoxSizer(wxHORIZONTAL);
    playerPanel->SetSizer(playerRow);
    iconScale_ = GetContentScaleFactor() > 0 ? GetContentScaleFactor() : 1.0;
    const std::tuple<const char*, int, std::function<void()>> buttons[] = {
        {"editor_seek_back", 0, [this] { playerSeek(-1); }},
        {"editor_play_pause", 1, [this] { playerToggle(); }},
        {"editor_seek_forward", 2, [this] { playerSeek(1); }},
    };
    for (const auto& [key, kind, handler] : buttons) {
        auto* button = new wxButton(playerPanel, wxID_ANY, wxU8(i18n_.t(key)));
        if (rtl) {
            button->SetLayoutDirection(wxLayout_RightToLeft);
        }
        button->SetBitmap(playerIcon(button, true, kind));
        button->Bind(wxEVT_BUTTON, [handler](wxCommandEvent&) { handler(); });
        playerRow->Add(button, 0, wxRIGHT, 8);
        if (kind == 1) {
            playerPlayButton_ = button;
        }
    }
    outer->Add(playerPanel, 0, wxALL, 12);

    progressLabel_ = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("editor_progress_idle")));
    outer->Add(progressLabel_, 0, wxLEFT | wxRIGHT, 12);
    progressGauge_ = new wxGauge(panel, wxID_ANY, 100);
    progressGauge_->SetName(wxU8(i18n_.t("editor_progress_label")));
    outer->Add(progressGauge_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);

    auto* actionRow = new wxBoxSizer(wxHORIZONTAL);
    startButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("editor_start")));
    cancelButton_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("editor_cancel")));
    cancelButton_->Disable();
    auto* closeButton = new wxButton(panel, wxID_CLOSE, wxU8(i18n_.t("editor_close")));
    startButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { start(); });
    cancelButton_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { cancel(); });
    closeButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { Close(); });
    for (auto* button : {startButton_, cancelButton_, closeButton}) {
        actionRow->Add(button, 0, wxRIGHT, 8);
    }
    outer->Add(actionRow, 0, wxALIGN_RIGHT | wxALL, 12);

    // مكان الحفظ لكل العمليات
    auto* saveRow = new wxBoxSizer(wxHORIZONTAL);
    wxArrayString locations;
    for (const auto& location : kSaveLocations) {
        locations.Add(wxU8(i18n_.t("editor_save_" + location)));
    }
    auto* saveCaption = new wxStaticText(panel, wxID_ANY, wxU8(i18n_.t("editor_save_location_label")));
    saveLocation_ = new wxChoice(panel, wxID_ANY, wxDefaultPosition, wxDefaultSize, locations);
    saveLocation_->SetName(wxU8(i18n_.t("editor_save_location_label")));
    const auto savedLocation = std::find(kSaveLocations.begin(), kSaveLocations.end(),
                                         settings_.text("editor_save_location", "editor"));
    saveLocation_->SetSelection(savedLocation == kSaveLocations.end() ? 0
                                                                      : static_cast<int>(savedLocation - kSaveLocations.begin()));
    saveLocation_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) {
        settings_.setText("editor_save_location", saveLocation());
        settings_.save();
        refreshSaveLocation();
        if (saveLocation() == "custom" && settings_.text("editor_save_folder", "").empty()) {
            saveBrowse_->SetFocus();
        }
    });
    saveBrowse_ = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("editor_save_browse")));
    saveBrowse_->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) {
        wxDirDialog dialog(this, wxU8(i18n_.t("editor_save_ask_title")), wxU8(settings_.text("editor_save_folder", "")),
                           wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        settings_.setText("editor_save_folder", toU8(dialog.GetPath()));
        settings_.save();
        refreshSaveLocation();
        announce(i18n_.format("editor_save_folder_set", {{"folder", toU8(dialog.GetPath())}}));
    });
    saveRow->Add(saveCaption, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    saveRow->Add(saveLocation_, 0, wxALIGN_CENTER_VERTICAL | wxRIGHT, 8);
    saveRow->Add(saveBrowse_, 0, wxALIGN_CENTER_VERTICAL);
    outer->Add(saveRow, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    refreshSaveLocation();

    // الاختصارات الشبحية في زر واحد: تفعيلها وقائمتها وتغييرها
    hotkeysEnabled_ = settings_.flag("enable_editor_hotkeys", true);
    auto* ghostButton = new wxButton(panel, wxID_ANY, wxU8(i18n_.t("editor_ghost_button")));
    ghostButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { showGhostShortcuts(); });
    outer->Add(ghostButton, 0, wxALL, 12);

    panel->SetSizer(outer);
    auto* frameSizer = new wxBoxSizer(wxVERTICAL);
    frameSizer->Add(panel, 1, wxEXPAND);
    SetSizer(frameSizer);
    updateRunLabel();
}

// ---------------------------------------------------------------- الصفحات

wxPanel* MediaEditorFrame::buildSplitPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_split_description"), sizer);
    singleFile(page, sizer, splitFile_);
    timeField(page, sizer, i18n_.t("editor_split_at"), splitTime_, [this] { return splitFile_.path; });
    auto* listen = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_listen_split")));
    listen->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playerListen(); });
    sizer->Add(listen, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    return page;
}

wxPanel* MediaEditorFrame::buildSplitManyPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_split_many_description"), sizer);
    fileList(page, sizer, i18n_.t("editor_files_label"), false, splitManyList_);
    timeField(page, sizer, i18n_.t("editor_split_at"), splitManyTime_);
    return page;
}

wxPanel* MediaEditorFrame::buildSegmentsPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_segments_description"), sizer);
    singleFile(page, sizer, segmentsFile_, [this] { clearSegments(); });
    const auto file = [this] { return segmentsFile_.path; };
    timeField(page, sizer, i18n_.t("editor_segment_start"), segmentStart_, file);
    timeField(page, sizer, i18n_.t("editor_segment_end"), segmentEnd_, file);
    auto* addRow = new wxBoxSizer(wxHORIZONTAL);
    auto* addButton = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_add_segment")));
    addButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { addSegment(); });
    addRow->Add(addButton, 0, wxRIGHT, 8);
    // كل علامتين متتاليتين مقطع
    auto* pairsButton = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_segments_from_bookmarks")));
    pairsButton->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { segmentsFromBookmarks(); });
    addRow->Add(pairsButton);
    auto* listen = new wxButton(page, wxID_ANY, wxU8(i18n_.t("editor_listen_segment")));
    listen->Bind(wxEVT_BUTTON, [this](wxCommandEvent&) { playerListen(); });
    addRow->Add(listen, 0, wxLEFT, 8);
    sizer->Add(addRow, 0, wxLEFT | wxRIGHT | wxTOP, 12);

    sizer->Add(new wxStaticText(page, wxID_ANY, wxU8(i18n_.t("editor_segments_label"))), 0, wxLEFT | wxRIGHT | wxTOP, 12);
    segmentsList_ = new wxListBox(page, wxID_ANY, wxDefaultPosition, wxSize(-1, 110));
    segmentsList_->SetName(wxU8(i18n_.t("editor_segments_label")));
    sizer->Add(segmentsList_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    const std::pair<const char*, std::function<void()>> buttons[] = {
        {"editor_remove", [this] { removeSegment(); }},
        {"editor_move_up", [this] { moveSegment(-1); }},
        {"editor_move_down", [this] { moveSegment(1); }},
    };
    for (const auto& [key, handler] : buttons) {
        auto* button = new wxButton(page, wxID_ANY, wxU8(i18n_.t(key)));
        button->Bind(wxEVT_BUTTON, [handler](wxCommandEvent&) { handler(); });
        row->Add(button, 0, wxRIGHT, 8);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    return page;
}

wxPanel* MediaEditorFrame::buildMergePage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_merge_description"), sizer);
    fileList(page, sizer, i18n_.t("editor_merge_order_label"), true, mergeList_);
    return page;
}

wxPanel* MediaEditorFrame::buildAutoSplitPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_auto_split_description"), sizer);
    singleFile(page, sizer, autoFile_);
    std::vector<std::string> modes;
    for (const auto& mode : kAutoSplitModes) {
        modes.push_back(i18n_.t("editor_auto_mode_" + mode));
    }
    autoMode_ = choiceRow(page, sizer, "editor_auto_mode_label", modes, 0);
    autoMode_->Bind(wxEVT_CHOICE, [this](wxCommandEvent&) { refreshAutoSplit(); });
    std::vector<std::string> lengths;
    for (const int minutes : kPartMinutes) {
        lengths.push_back(i18n_.countPhrase("count_minutes", minutes));
    }
    autoPartLength_ = choiceRow(page, sizer, "editor_part_length_label", lengths, 4);
    silenceChoices(page, sizer, "editor_min_silence_label", autoThreshold_, autoMinSilence_);
    refreshAutoSplit();
    return page;
}

void MediaEditorFrame::refreshAutoSplit() {
    // ما لا تحتاجه الطريقة المختارة يُعطَّل
    const std::string& mode = kAutoSplitModes[static_cast<std::size_t>(std::max(0, autoMode_->GetSelection()))];
    autoPartLength_->Enable(mode != "silence");
    autoThreshold_->Enable(mode != "equal");
    autoMinSilence_->Enable(mode != "equal");
}

wxPanel* MediaEditorFrame::buildSilencePage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_silence_description"), sizer);
    singleFile(page, sizer, silenceFile_);
    silenceChoices(page, sizer, "editor_min_silence_removed_label", silenceThreshold_, silenceMin_);
    std::vector<std::string> paddings;
    for (const int ms : kPaddingMilliseconds) {
        paddings.push_back(i18n_.format("editor_milliseconds", {{"count", std::to_string(ms)}}));
    }
    silencePadding_ = choiceRow(page, sizer, "editor_padding_label", paddings, 1);
    return page;
}

wxPanel* MediaEditorFrame::buildEnhancePage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_enhance_description"), sizer);
    singleFile(page, sizer, enhanceFile_);
    std::vector<std::string> cleans;
    for (const auto& level : kCleanLevels) {
        cleans.push_back(i18n_.t("editor_enhance_clean_" + level));
    }
    enhanceClean_ = choiceRow(page, sizer, "editor_enhance_clean_label", cleans, 0);
    enhanceLevel_ = new wxCheckBox(page, wxID_ANY, wxU8(i18n_.t("editor_enhance_level")));
    sizer->Add(enhanceLevel_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    enhanceNormalize_ = new wxCheckBox(page, wxID_ANY, wxU8(i18n_.t("editor_enhance_normalize")));
    sizer->Add(enhanceNormalize_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    std::vector<std::string> gains;
    for (const int db : kGainSteps) {
        gains.push_back(!db ? i18n_.t("editor_gain_none")
                            : i18n_.format(db > 0 ? "editor_gain_up" : "editor_gain_down",
                                           {{"db", std::to_string(std::abs(db))}}));
    }
    enhanceGain_ = choiceRow(page, sizer, "editor_enhance_gain_label", gains, 10);
    enhanceGain_->Bind(wxEVT_CHOICE, [this](wxCommandEvent& event) {
        applyLivePitch();
        event.Skip();
    });
    std::vector<std::string> fades;
    for (const int seconds : kFadeSeconds) {
        fades.push_back(!seconds ? i18n_.t("editor_fade_none") : i18n_.countPhrase("count_seconds", seconds));
    }
    enhanceFadeIn_ = choiceRow(page, sizer, "editor_enhance_fade_in_label", fades, 0);
    enhanceFadeOut_ = choiceRow(page, sizer, "editor_enhance_fade_out_label", fades, 0);
    std::vector<std::string> pitches;
    for (const int step : kPitchSteps) {
        pitches.push_back(step == 0 ? i18n_.t("editor_pitch_none")
                                    : i18n_.format(step > 0 ? "editor_pitch_up" : "editor_pitch_down",
                                                   {{"count", std::to_string(std::abs(step))}}));
    }
    enhancePitch_ = choiceRow(page, sizer, "editor_pitch_label", pitches, 12);
    enhanceFormants_ = new wxCheckBox(page, wxID_ANY, wxU8(i18n_.t("editor_pitch_keep_formants")));
    enhanceFormants_->SetValue(settings_.flag("editor_keep_formants", true));
    enhanceFormants_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        settings_.setFlag("editor_keep_formants", enhanceFormants_->GetValue());
        settings_.save();
    });
    sizer->Add(enhanceFormants_, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    auto* liveHint = new wxStaticText(page, wxID_ANY, wxU8(i18n_.t("editor_pitch_live_hint")));
    liveHint->Wrap(560);
    sizer->Add(liveHint, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    // تغيير الدرجة أو الطابع يُسمع في الحال
    enhancePitch_->Bind(wxEVT_CHOICE, [this](wxCommandEvent& event) {
        applyLivePitch();
        event.Skip();
    });
    enhanceFormants_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent& event) {
        applyLivePitch();
        event.Skip();
    });
    return page;
}

wxPanel* MediaEditorFrame::buildCutOutPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_cut_out_description"), sizer);
    singleFile(page, sizer, cutOutFile_);
    const auto file = [this] { return cutOutFile_.path; };
    timeField(page, sizer, i18n_.t("editor_cut_out_from"), cutOutStart_, file);
    timeField(page, sizer, i18n_.t("editor_cut_out_to"), cutOutEnd_, file);
    return page;
}

wxPanel* MediaEditorFrame::buildChaptersPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.format("editor_chapters_description", {{"shortcut", bookmarkKey()}}), sizer);
    singleFile(page, sizer, chaptersFile_, [this] { refreshChaptersInfo(); });
    std::vector<std::string> modes;
    for (const auto& mode : kChapterModes) {
        modes.push_back(i18n_.t("editor_chapters_mode_" + mode));
    }
    chaptersMode_ = choiceRow(page, sizer, "editor_chapters_mode_label", modes, 0);
    chaptersMode_->Bind(wxEVT_CHOICE, [this](wxCommandEvent& event) {
        updateRunLabel();
        event.Skip();
    });
    sizer->Add(new wxStaticText(page, wxID_ANY, wxU8(i18n_.t("editor_chapters_info_label"))), 0,
               wxLEFT | wxRIGHT | wxTOP, 12);
    chaptersInfo_ = new wxTextCtrl(page, wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
    chaptersInfo_->SetName(wxU8(i18n_.t("editor_chapters_info_label")));
    sizer->Add(chaptersInfo_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    refreshChaptersInfo();
    return page;
}

void MediaEditorFrame::refreshChaptersInfo() {
    // ما في الملف من فصول وما عليه من علامات، قبل أن يختار المستخدم
    if (!chaptersInfo_) {
        return;
    }
    const std::string& path = chaptersFile_.path;
    if (path.empty()) {
        chaptersInfo_->SetValue(wxU8(i18n_.t("editor_no_file")));
        return;
    }
    const auto chapters = ump::editor::readChapters(ump::paths::pathFromUtf8(path));
    const auto marks = settings_.bookmarks(path);
    chaptersInfo_->SetValue(wxU8(i18n_.format(
        "editor_chapters_info",
        {{"chapters", i18n_.countPhrase("count_chapters", static_cast<long long>(chapters.size()))},
         {"bookmarks", i18n_.countPhrase("count_bookmarks", static_cast<long long>(marks.size()))}})));
}

wxPanel* MediaEditorFrame::buildExtractPage() {
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_extract_description"), sizer);
    singleFile(page, sizer, extractFile_);
    return page;
}

wxPanel* MediaEditorFrame::buildTagsPage() {
    // خانات كتابة لأن البيانات نص حر؛ الغلاف لا يتغير إلا عند «ابدأ»
    wxBoxSizer* sizer = nullptr;
    auto* page = pageWithDescription(i18n_.t("editor_tags_description"), sizer);
    singleFile(page, sizer, tagsFile_, [this] { loadTags(); });
    auto* grid = new wxFlexGridSizer(2, 6, 8);
    grid->AddGrowableCol(1);
    for (const auto& field : ump::editor::tagFields()) {
        const std::string label = i18n_.t("tags_field_" + field);
        auto* caption = new wxStaticText(page, wxID_ANY, wxU8(label));
        auto* text = new wxTextCtrl(page, wxID_ANY);
        text->SetName(wxU8(label));
        grid->Add(caption, 0, wxALIGN_CENTER_VERTICAL);
        grid->Add(text, 0, wxEXPAND);
        tagFields_[field] = text;
    }
    sizer->Add(grid, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    sizer->Add(new wxStaticText(page, wxID_ANY, wxU8(i18n_.t("tags_cover_label"))), 0, wxLEFT | wxRIGHT | wxTOP, 12);
    coverStatus_ = new wxTextCtrl(page, wxID_ANY, wxString(), wxDefaultPosition, wxDefaultSize, wxTE_READONLY);
    coverStatus_->SetName(wxU8(i18n_.t("tags_cover_label")));
    sizer->Add(coverStatus_, 0, wxEXPAND | wxLEFT | wxRIGHT | wxTOP, 12);
    auto* row = new wxBoxSizer(wxHORIZONTAL);
    const std::pair<const char*, std::function<void()>> buttons[] = {
        {"tags_cover_choose",
         [this] {
             wxFileDialog dialog(this, wxU8(i18n_.t("tags_cover_choose")), wxString(), wxString(),
                                 wxU8(i18n_.t("tags_image_wildcard")), wxFD_OPEN | wxFD_FILE_MUST_EXIST);
             if (dialog.ShowModal() == wxID_CANCEL) {
                 return;
             }
             coverAction_ = toU8(dialog.GetPath());
             refreshCoverStatus();
             announce(toU8(coverStatus_->GetValue()));
         }},
        {"tags_cover_remove",
         [this] {
             // إزالة غلاف مختار ولم يُحفظ تعني الرجوع لما في الملف
             coverAction_ = (!coverAction_.empty() && !fileHasCover_) ? std::string() : std::string("remove");
             refreshCoverStatus();
             announce(toU8(coverStatus_->GetValue()));
         }},
        {"tags_cover_save",
         [this] {
             const std::string stem = ump::paths::pathToUtf8(ump::paths::pathFromUtf8(tagsFile_.path).stem());
             wxFileDialog dialog(this, wxU8(i18n_.t("tags_cover_save")), wxString(), wxU8(stem + ".jpg"),
                                 wxU8(i18n_.t("tags_image_wildcard")), wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
             if (dialog.ShowModal() == wxID_CANCEL) {
                 return;
             }
             const std::string target = toU8(dialog.GetPath());
             try {
                 ump::editor::saveCover(ump::paths::pathFromUtf8(tagsFile_.path), ump::paths::pathFromUtf8(target),
                                        i18n_);
             } catch (const std::exception& error) {
                 showError(error.what());
                 return;
             }
             announce(i18n_.format("tags_cover_saved", {{"name", baseName(target)}}));
         }},
    };
    for (const auto& [key, handler] : buttons) {
        auto* button = new wxButton(page, wxID_ANY, wxU8(i18n_.t(key)));
        button->Bind(wxEVT_BUTTON, [handler](wxCommandEvent&) { handler(); });
        row->Add(button, 0, wxRIGHT, 8);
        coverButtons_.push_back(button);
    }
    sizer->Add(row, 0, wxLEFT | wxRIGHT | wxTOP, 12);
    refreshCoverStatus();
    return page;
}

void MediaEditorFrame::loadTags() {
    coverAction_.clear();
    // لا رسالة خطأ عند التحميل: السبب يظهر في سطر حالة الغلاف
    std::string error;
    ump::editor::Tags tags;
    try {
        tags = ump::editor::readTags(ump::paths::pathFromUtf8(tagsFile_.path), i18n_);
    } catch (const std::exception& failure) {
        error = failure.what();
    }
    fileHasCover_ = tags.hasCover;
    for (const auto& [field, text] : tagFields_) {
        const auto found = tags.values.find(field);
        text->SetValue(found == tags.values.end() ? wxString() : wxU8(found->second));
    }
    refreshCoverStatus();
    if (!error.empty()) {
        coverStatus_->SetValue(wxU8(error));
    }
}

void MediaEditorFrame::refreshCoverStatus() {
    if (!coverStatus_ || coverButtons_.size() < 3) {
        return;
    }
    const std::string& path = tagsFile_.path;
    const bool allowed = !path.empty() && ump::editor::supportsCover(ump::paths::pathFromUtf8(path));
    std::string text;
    if (path.empty()) {
        text = i18n_.t("editor_no_file");
    } else if (!allowed) {
        text = i18n_.t("tags_cover_unsupported");
    } else if (coverAction_ == "remove") {
        text = i18n_.t("tags_cover_will_remove");
    } else if (!coverAction_.empty()) {
        text = i18n_.format("tags_cover_will_set", {{"name", baseName(coverAction_)}});
    } else {
        text = i18n_.t(fileHasCover_ ? "tags_cover_present" : "tags_cover_none");
    }
    coverStatus_->SetValue(wxU8(text));
    coverButtons_[0]->Enable(allowed);
    coverButtons_[1]->Enable(allowed && (fileHasCover_ || !coverAction_.empty()));
    coverButtons_[2]->Enable(!path.empty() && fileHasCover_ && coverAction_.empty());
}

// ---------------------------------------------------------------- أدوات مشتركة

// ---------------------------------------------------------------- التبويبات والعمليات

std::string MediaEditorFrame::pageTitle(int page) const {
    static const std::map<int, const char*> keys = {
        {kSplit, "editor_page_split"},         {kSplitMany, "editor_page_split_many"}, {kSegments, "editor_page_segments"},
        {kMerge, "editor_page_merge"},         {kAutoSplit, "editor_page_auto_split"}, {kSilence, "editor_page_silence"},
        {kTags, "editor_page_tags"},           {kEnhance, "editor_op_enhance"},        {kCutOut, "editor_page_cut_out"},
        {kChapters, "editor_page_chapters"},   {kExtract, "editor_page_extract"},
    };
    return i18n_.t(keys.at(page));
}

int MediaEditorFrame::currentPage() const {
    const int tab = notebook_ ? notebook_->GetSelection() : 0;
    if (tab < 0 || tab >= static_cast<int>(books_.size())) {
        return kSplit;
    }
    const int index = books_[static_cast<std::size_t>(tab)]->GetSelection();
    const auto& pages = tabPages_[static_cast<std::size_t>(tab)];
    return pages[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(pages.size()) - 1))];
}

void MediaEditorFrame::selectPage(int page) {
    for (std::size_t tab = 0; tab < tabPages_.size(); ++tab) {
        const auto& pages = tabPages_[tab];
        const auto found = std::find(pages.begin(), pages.end(), page);
        if (found == pages.end()) {
            continue;
        }
        const auto index = static_cast<size_t>(found - pages.begin());
        if (static_cast<size_t>(notebook_->GetSelection()) != tab) {
            notebook_->SetSelection(tab);
        }
        books_[tab]->SetSelection(index);
        if (operationChoices_[tab]) {
            operationChoices_[tab]->SetSelection(static_cast<int>(index));
        }
        updateRunLabel();
        return;
    }
}

void MediaEditorFrame::onOperationChosen(int tab) {
    const int index = operationChoices_[static_cast<std::size_t>(tab)]->GetSelection();
    if (index < 0) {
        return;
    }
    // التركيز يبقى في قائمة العملية: تبديل الصفحة ينقله إليها وإلا
    wxChoice* choice = operationChoices_[static_cast<std::size_t>(tab)];
    books_[static_cast<std::size_t>(tab)]->ChangeSelection(static_cast<size_t>(index));
    choice->SetFocus();
    CallAfter([choice] { choice->SetFocus(); });
    settings_.setNumber(("editor_last_operation_" + std::to_string(tab)).c_str(), index);
    settings_.save();
    updateRunLabel();
    syncSharedFile();
}

void MediaEditorFrame::updateRunLabel() {
    // زر التنفيذ باسم العملية: «قص الملف»، «دمج الملفات»...
    static const std::map<int, const char*> keys = {
        {kSplit, "editor_run_split"},     {kSplitMany, "editor_run_split_many"}, {kSegments, "editor_run_segments"},
        {kMerge, "editor_run_merge"},     {kAutoSplit, "editor_run_auto_split"}, {kSilence, "editor_run_silence"},
        {kTags, "editor_run_tags"},       {kEnhance, "editor_run_enhance"},      {kCutOut, "editor_run_cut_out"},
        {kExtract, "editor_run_extract"},
    };
    if (!startButton_) {
        return;
    }
    const int page = currentPage();
    std::string action;
    if (page == kChapters) {
        const bool split = !chaptersMode_ || chaptersMode_->GetSelection() <= 0;
        action = i18n_.t(split ? "editor_run_chapters_split" : "editor_run_chapters_marks");
    } else {
        action = i18n_.t(keys.at(page));
    }
    const wxString label = wxU8(i18n_.format("editor_run_with_key", {{"action", action}}));
    if (startButton_->GetLabel() != label) {
        startButton_->SetLabel(label);
        startButton_->GetParent()->Layout();
    }
}

// ---------------------------------------------------------------- [ و]

std::optional<double> MediaEditorFrame::markPosition() {
    // موضع مشغّل المحرر في ملف الصفحة نفسه
    const std::string path = pageFile();
    const auto position = player_->position();
    if (path.empty() || !position || !sameFile(player_->currentPath(), path)) {
        announce(i18n_.t("editor_mark_no_position"));
        return std::nullopt;
    }
    return position;
}

void MediaEditorFrame::setMark(TimeField& field, double seconds) {
    const std::string time = ump::time_input::formatPrecise(seconds);
    field.text->SetValue(wxU8(time));
    announce(i18n_.format("editor_mark_set", {{"field", field.label}, {"time", time}}));
}

void MediaEditorFrame::markStart() {
    const int page = currentPage();
    TimeField* field = page == kSplit       ? &splitTime_
                       : page == kSplitMany ? &splitManyTime_
                       : page == kSegments  ? &segmentStart_
                       : page == kCutOut    ? &cutOutStart_
                                            : nullptr;
    if (!field) {
        announce(i18n_.t("editor_mark_none"));
        return;
    }
    if (const auto position = markPosition()) {
        setMark(*field, *position);
        if (page == kSegments) {
            segmentEnd_.clear();
        }
    }
}

void MediaEditorFrame::markEnd() {
    const int page = currentPage();
    if (page == kSplit || page == kSplitMany) {
        announce(i18n_.format("editor_mark_single", {{"key", "["}}));
        return;
    }
    if (page != kSegments && page != kCutOut) {
        announce(i18n_.t("editor_mark_none"));
        return;
    }
    TimeField& start = page == kSegments ? segmentStart_ : cutOutStart_;
    TimeField& end = page == kSegments ? segmentEnd_ : cutOutEnd_;
    if (start.text->GetValue().Strip(wxString::both).empty()) {
        announce(i18n_.format("editor_mark_need_start", {{"key", "["}}));
        return;
    }
    const auto position = markPosition();
    if (!position) {
        return;
    }
    const auto from = ump::time_input::parse(toU8(start.text->GetValue()));
    if (from && *position <= *from) {
        announce(i18n_.t(page == kSegments ? "editor_err_segment" : "editor_err_order"));
        return;
    }
    if (page == kSegments) {
        // النهاية تضيف المقطع: «أُضيف المقطع 3: من ... إلى ...»
        end.text->SetValue(wxU8(ump::time_input::formatPrecise(*position)));
        addSegment(false);
    } else {
        setMark(end, *position);
    }
}

// ---------------------------------------------------------------- العينة

ump::editor::EnhanceOptions MediaEditorFrame::enhanceOptions() const {
    ump::editor::EnhanceOptions options;
    options.clean = kCleanLevels[static_cast<std::size_t>(std::max(0, enhanceClean_->GetSelection()))];
    options.level = enhanceLevel_->GetValue();
    options.normalize = enhanceNormalize_->GetValue();
    options.gainDb = kGainSteps[static_cast<std::size_t>(std::max(0, enhanceGain_->GetSelection()))];
    options.fadeIn = kFadeSeconds[static_cast<std::size_t>(std::max(0, enhanceFadeIn_->GetSelection()))];
    options.fadeOut = kFadeSeconds[static_cast<std::size_t>(std::max(0, enhanceFadeOut_->GetSelection()))];
    options.pitchSemitones = kPitchSteps[static_cast<std::size_t>(std::max(0, enhancePitch_->GetSelection()))];
    options.keepFormants = enhanceFormants_->GetValue();
    return options;
}

void MediaEditorFrame::applyLivePitch() {
    // الطبقة على ما يُسمع في صفحة التحسين وحدها، ولملف الصفحة نفسه
    double semitones = 0;
    double gain = 0;
    bool keep = true;
    if (enhancePitch_ && enhanceFormants_ && enhanceGain_) {
        keep = enhanceFormants_->GetValue();
        if (currentPage() == kEnhance && !enhanceFile_.path.empty() && sameFile(player_->currentPath(), enhanceFile_.path)) {
            semitones = kPitchSteps[static_cast<std::size_t>(std::max(0, enhancePitch_->GetSelection()))];
            gain = kGainSteps[static_cast<std::size_t>(std::max(0, enhanceGain_->GetSelection()))];
        }
    }
    player_->setLivePitch(semitones, keep);
    player_->setLiveGain(gain);
}

// ---------------------------------------------------------------- مكان الحفظ والاختصارات الشبحية

std::string MediaEditorFrame::saveLocation() const {
    const int index = saveLocation_ ? saveLocation_->GetSelection() : 0;
    return kSaveLocations[static_cast<std::size_t>(std::clamp(index, 0, static_cast<int>(kSaveLocations.size()) - 1))];
}

void MediaEditorFrame::refreshSaveLocation() {
    // زر اختيار المجلد لـ «مجلد أختاره» وحده، وتلميحه المجلد المختار
    const bool custom = saveLocation() == "custom";
    saveBrowse_->Enable(custom);
    const std::string folder = settings_.text("editor_save_folder", "");
    saveLocation_->SetToolTip(custom && !folder.empty() ? wxU8(folder) : wxString());
}

void MediaEditorFrame::showGhostShortcuts() {
    wxDialog dialog(this, wxID_ANY, wxU8(i18n_.t("options_editor_hotkeys_section")), wxDefaultPosition, wxDefaultSize,
                    wxDEFAULT_DIALOG_STYLE | wxRESIZE_BORDER);
    auto* sizer = new wxBoxSizer(wxVERTICAL);
    hotkeysCheckbox_ = new wxCheckBox(&dialog, wxID_ANY,
                                      wxU8(i18n_.format("editor_hotkeys_checkbox", {{"keys", hotkeyText("toggle")}})));
    hotkeysCheckbox_->SetValue(hotkeysEnabled_);
    hotkeysCheckbox_->Bind(wxEVT_CHECKBOX, [this](wxCommandEvent&) {
        if (hooks_.onHotkeysToggled) {
            hooks_.onHotkeysToggled(hotkeysCheckbox_->GetValue());
        }
    });
    sizer->Add(hotkeysCheckbox_, 0, wxALL, 12);
    sizer->Add(new wxStaticText(&dialog, wxID_ANY, wxU8(i18n_.t("editor_ghost_list_label"))), 0, wxLEFT | wxRIGHT, 12);
    auto* list = new wxTextCtrl(&dialog, wxID_ANY,
                                wxU8(ump::editor_hotkeys::helpText(i18n_, ump::editor_hotkeys::current(settings_))),
                                wxDefaultPosition, FromDIP(wxSize(520, 240)), wxTE_MULTILINE | wxTE_READONLY);
    list->SetName(wxU8(i18n_.t("editor_ghost_list_label")));
    sizer->Add(list, 1, wxEXPAND | wxALL, 12);
    auto* buttons = new wxBoxSizer(wxHORIZONTAL);
    if (hooks_.openSettings) {
        auto* change = new wxButton(&dialog, wxID_ANY, wxU8(i18n_.t("editor_ghost_change")));
        change->Bind(wxEVT_BUTTON, [this, &dialog](wxCommandEvent&) {
            dialog.EndModal(wxID_CANCEL);
            CallAfter([this] { hooks_.openSettings(); });
        });
        buttons->Add(change, 0, wxRIGHT, 8);
    }
    buttons->Add(new wxButton(&dialog, wxID_CANCEL, wxU8(i18n_.t("btn_close"))));
    sizer->Add(buttons, 0, wxALIGN_RIGHT | wxALL, 12);
    dialog.SetSizerAndFit(sizer);
    dialog.CentreOnParent();
    hotkeysCheckbox_->SetFocus();
    dialog.ShowModal();
    hotkeysCheckbox_ = nullptr;
}

bool MediaEditorFrame::sameFile(const std::string& a, const std::string& b) const {
    return !a.empty() && !b.empty() && wxU8(a).CmpNoCase(wxU8(b)) == 0;
}

std::string MediaEditorFrame::hotkeyText(const std::string& action) const {
    return ump::editor_hotkeys::comboText(ump::editor_hotkeys::current(settings_).at(action));
}

std::optional<double> MediaEditorFrame::playerPosition() {
    // موضع محرك المحرر لو ملفه هو ملف الصفحة
    const std::string& path = player_->currentPath();
    const auto position = player_->position();
    if (path.empty() || !position) {
        return std::nullopt;
    }
    const int page = currentPage();
    const std::string* expected = page == kSplit ? &splitFile_.path : page == kSegments ? &segmentsFile_.path : nullptr;
    if (expected && !expected->empty() && !sameFile(*expected, path)) {
        return std::nullopt;
    }
    return position;
}

std::optional<std::vector<ump::Bookmark>> MediaEditorFrame::bookmarksFor(const std::string& path) {
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    auto entries = settings_.bookmarks(path);
    if (entries.empty()) {
        wxMessageBox(wxU8(i18n_.format("editor_no_bookmarks", {{"shortcut", bookmarkKey()}})), wxU8(i18n_.t("editor_title")),
                     wxICON_INFORMATION, this);
        return std::nullopt;
    }
    return entries;
}

std::optional<double> MediaEditorFrame::chooseBookmark(const std::string& path, const std::string& label) {
    const auto entries = bookmarksFor(path);
    if (!entries) {
        return std::nullopt;
    }
    wxArrayString items;
    for (const auto& entry : *entries) {
        const std::string time = ump::time_input::formatPrecise(entry.at);
        items.Add(wxU8(entry.name.empty() ? i18n_.format("editor_bookmark_unnamed", {{"time", time}})
                                          : i18n_.format("editor_bookmark_named", {{"name", entry.name}, {"time", time}})));
    }
    wxSingleChoiceDialog dialog(this, wxU8(i18n_.format("editor_choose_bookmark", {{"field", label}})),
                                wxU8(i18n_.t("editor_from_bookmark")), items);
    if (dialog.ShowModal() != wxID_OK) {
        return std::nullopt;
    }
    return (*entries)[static_cast<std::size_t>(dialog.GetSelection())].at;
}

void MediaEditorFrame::segmentsFromBookmarks() {
    const auto entries = bookmarksFor(segmentsFile_.path);
    if (!entries) {
        return;
    }
    std::vector<double> points;
    for (const auto& entry : *entries) {
        points.push_back(entry.at);
    }
    std::vector<std::pair<double, double>> pairs;
    for (std::size_t i = 0; i + 1 < points.size(); i += 2) {
        if (points[i + 1] > points[i]) {
            pairs.emplace_back(points[i], points[i + 1]);
        }
    }
    if (pairs.empty()) {
        showError(i18n_.t("editor_err_one_bookmark"));
        return;
    }
    segments_.insert(segments_.end(), pairs.begin(), pairs.end());
    refreshSegments(static_cast<int>(segments_.size()) - 1);
    std::string message = i18n_.format(
        "editor_segments_added_from_bookmarks",
        {{"segments", i18n_.countPhrase("count_segments", static_cast<long long>(pairs.size()))},
         {"total", std::to_string(segments_.size())}});
    // علامة أخيرة بلا شريك لا تُهمل بصمت
    if (points.size() % 2) {
        message += " " + i18n_.format("editor_bookmark_left_over", {{"time", ump::time_input::formatPrecise(points.back())}});
    }
    announce(message);
    segmentsList_->SetFocus();
}

std::vector<std::string> MediaEditorFrame::askOpenFiles(bool multiple) {
    wxFileDialog dialog(this, wxU8(i18n_.t("editor_choose_file")), wxString(), wxString(),
                        wxU8(i18n_.t("dialog_open_wildcard")),
                        wxFD_OPEN | wxFD_FILE_MUST_EXIST | (multiple ? wxFD_MULTIPLE : 0));
    if (dialog.ShowModal() == wxID_CANCEL) {
        return {};
    }
    wxArrayString paths;
    dialog.GetPaths(paths);
    std::vector<std::string> result;
    for (const auto& path : paths) {
        result.push_back(toU8(path));
    }
    return result;
}

std::optional<std::string> MediaEditorFrame::askSavePath(const std::string& suggested) {
    const fs::path path = ump::paths::pathFromUtf8(suggested);
    const std::string ext = ump::paths::pathToUtf8(path.extension());
    wxString upper = wxU8(ext.size() > 1 ? ext.substr(1) : ext).Upper();
    wxFileDialog dialog(this, wxU8(i18n_.t("editor_save_as")), wxU8(ump::paths::pathToUtf8(path.parent_path())),
                        wxU8(ump::paths::pathToUtf8(path.filename())), upper + "|*" + wxU8(ext),
                        wxFD_SAVE | wxFD_OVERWRITE_PROMPT);
    if (dialog.ShowModal() == wxID_CANCEL) {
        return std::nullopt;
    }
    std::string chosen = toU8(dialog.GetPath());
    // الناتج بصيغة الأصل دائمًا، فالامتداد يُفرض
    if (wxU8(ump::paths::pathToUtf8(ump::paths::pathFromUtf8(chosen).extension())).CmpNoCase(wxU8(ext)) != 0) {
        chosen += ext;
    }
    return chosen;
}

void MediaEditorFrame::loadFile(const std::string& path) {
    // الملف في كل الصفحات، كأن المستخدم اختاره فيها
    setSharedFile(path);
}

// ---------------------------------------------------------------- الاستماع

std::string MediaEditorFrame::pageFile() {
    const int page = currentPage();
    const auto found = singleFiles_.find(page);
    if (found != singleFiles_.end()) {
        return found->second->path;
    }
    const FileList& list = page == kSplitMany ? splitManyList_ : mergeList_;
    wxArrayInt selections;
    if (list.listbox->GetSelections(selections) > 0) {
        return list.paths[static_cast<std::size_t>(selections[0])];
    }
    return {};
}

bool MediaEditorFrame::playerReady(std::optional<double> seekTo) {
    const std::string path = pageFile();
    if (path.empty()) {
        announce(i18n_.t("editor_err_choose_file"));
        return false;
    }
    if (player_->isLoading()) {
        announce(i18n_.t("editor_player_loading"));
        return false;
    }
    if (sameFile(player_->currentPath(), path)) {
        return true;
    }
    player_->open(path, seekTo);
    announce(i18n_.format("editor_player_opening", {{"name", baseName(path)}}));
    return false;
}

void MediaEditorFrame::playAdded(const std::string& path) {
    // الملف المختار يشتغل فورًا ليسمعه ويحدد أوقاته
    if (player_->isLoading()) {
        return;
    }
    if (!sameFile(player_->currentPath(), path)) {
        player_->open(path);
    }
}

wxBitmap MediaEditorFrame::playerIcon(wxButton* button, bool play, int kind) {
    const wxColour fg = button->GetForegroundColour().IsOk() ? button->GetForegroundColour()
                                                              : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
    wxBitmap bitmap = kind == 0   ? player_icons::rewind(18, iconScale_, fg)
                      : kind == 2 ? player_icons::forward(18, iconScale_, fg)
                      : play      ? player_icons::play(18, iconScale_, fg)
                                  : player_icons::pause(18, iconScale_, fg);
    // ويندوز يقلب الصور في الأزرار العربية: تُقلب هنا مسبقًا لتظهر صحيحة
    if (button->GetLayoutDirection() == wxLayout_RightToLeft) {
        bitmap = wxBitmap(bitmap.ConvertToImage().Mirror());
    }
    return bitmap;
}

void MediaEditorFrame::setPlaying(bool playing) {
    if (playerPlayButton_) {
        playerPlayButton_->SetBitmap(playerIcon(playerPlayButton_, !playing, 1));
    }
}

void MediaEditorFrame::playerToggle() {
    if (playerReady()) {
        player_->togglePlayPause();
    }
}

void MediaEditorFrame::playerSeek(int direction, const std::string& kind) {
    if (!playerReady()) {
        return;
    }
    const double position = player_->seekRelative(direction * player_->seekStep(kind));
    announce(i18n_.format("editor_player_at", {{"time", ump::time_input::formatPrecise(position)}}));
}

void MediaEditorFrame::playerGotoField() {
    // Ctrl+G في خانة وقت: يسمع من الوقت المكتوب فيها
    wxWindow* focused = wxWindow::FindFocus();
    TimeField* field = nullptr;
    for (auto* candidate : timeFields_) {
        if (candidate->text == focused) {
            field = candidate;
        }
    }
    if (!field || field->text->GetValue().Strip(wxString::both).empty()) {
        announce(i18n_.t("editor_player_goto_hint"));
        return;
    }
    const auto seconds = field->value();
    if (!seconds) {
        return;
    }
    const std::string time = ump::time_input::formatPrecise(*seconds);
    if (!playerReady(*seconds)) {
        return;
    }
    if (!player_->seekTo(*seconds)) {
        announce(i18n_.format("editor_player_past_end", {{"time", time}}));
        return;
    }
    announce(i18n_.format("editor_player_from", {{"time", time}}));
}

std::optional<std::pair<double, double>> MediaEditorFrame::listenRange() {
    const int page = currentPage();
    if (page == kSplit) {
        if (splitTime_.text->GetValue().Strip(wxString::both).empty()) {
            showError(i18n_.format("editor_err_time", {{"field", splitTime_.label}}));
            splitTime_.text->SetFocus();
            return std::nullopt;
        }
        const auto at = splitTime_.value();
        if (!at) {
            return std::nullopt;
        }
        return std::make_pair(std::max(0.0, *at - kAroundSplit), *at + kAroundSplit);
    }
    if (page != kSegments) {
        announce(i18n_.t("editor_listen_hint"));
        return std::nullopt;
    }
    // المقطع المحدد في القائمة وهو فيها، وإلا ما في خانتي البداية والنهاية
    const int index = segmentsList_->GetSelection();
    if (wxWindow::FindFocus() == segmentsList_ && index != wxNOT_FOUND) {
        return segments_[static_cast<std::size_t>(index)];
    }
    const auto start = segmentStart_.value();
    if (!start) {
        return std::nullopt;
    }
    const auto end = segmentEnd_.value();
    if (!end) {
        return std::nullopt;
    }
    if (*end <= *start) {
        showError(i18n_.t("editor_err_segment"));
        segmentEnd_.text->SetFocus();
        return std::nullopt;
    }
    return std::make_pair(*start, *end);
}

void MediaEditorFrame::playerListen() {
    const auto range = listenRange();
    if (!range) {
        return;
    }
    const auto [start, end] = *range;
    const std::string path = pageFile();
    if (path.empty()) {
        announce(i18n_.t("editor_err_choose_file"));
        return;
    }
    if (player_->isLoading()) {
        announce(i18n_.t("editor_player_loading"));
        return;
    }
    const std::string text = i18n_.format("editor_listening", {{"start", ump::time_input::formatPrecise(start)},
                                                               {"end", ump::time_input::formatPrecise(end)}});
    if (!sameFile(player_->currentPath(), path)) {
        player_->open(path, start, std::make_pair(start, end));
    } else if (!player_->playRange(start, end)) {
        announce(i18n_.format("editor_player_past_end", {{"time", ump::time_input::formatPrecise(start)}}));
        return;
    }
    announce(text);
}

void MediaEditorFrame::onPlayerKey(wxKeyEvent& event) {
    const int key = event.GetKeyCode();
    const bool ctrl = event.ControlDown();
    const bool alt = event.AltDown();
    const bool shift = event.ShiftDown();
    const int raw = static_cast<int>(event.GetRawKeyCode());
    if (key == WXK_ESCAPE && !ctrl && !alt && !shift) {
        Close();
    } else if (ctrl && !alt && !shift && (key == WXK_RETURN || key == WXK_NUMPAD_ENTER)) {
        start();
    } else if (ctrl && !alt && !shift && key >= '1' && key <= '4') {
        notebook_->SetSelection(static_cast<size_t>(key - '1'));
        notebook_->SetFocus();
    } else if (!ctrl && !alt && !shift && (raw == VK_OEM_4 || raw == VK_OEM_6)) {
        // [ و] (ج ود في الكيبورد العربي): في خانة تُكتب فيها الحروف يُكتب الحرف
        auto* text = dynamic_cast<wxTextCtrl*>(wxWindow::FindFocus());
        const bool timeField = std::any_of(timeFields_.begin(), timeFields_.end(),
                                           [&](const TimeField* field) { return field->text == text; });
        if (text && text->IsEditable() && !timeField) {
            event.Skip();
        } else if (raw == VK_OEM_4) {
            markStart();
        } else {
            markEnd();
        }
    } else if (ctrl && !alt && !shift && key == 'P') {
        playerToggle();
    } else if (ctrl && !alt && !shift && key == 'G') {
        playerGotoField();
    } else if (ctrl && !alt && !shift && key == 'L') {
        playerListen();
    } else if (alt && !ctrl && !shift && (key == WXK_LEFT || key == WXK_RIGHT)) {
        playerSeek(key == WXK_RIGHT ? 1 : -1);
    } else if (alt && !ctrl && !shift && (key == WXK_PAGEUP || key == WXK_PAGEDOWN)) {
        // بمقدار Ctrl مع السهم في المشغّل
        playerSeek(key == WXK_PAGEDOWN ? 1 : -1, "ctrl");
    } else {
        event.Skip();
    }
}

// ---------------------------------------------------------------- المقاطع

std::string MediaEditorFrame::segmentText(int number, double start, double end) const {
    return i18n_.format("editor_segment_item", {{"number", std::to_string(number)},
                                                {"start", ump::time_input::formatPrecise(start)},
                                                {"end", ump::time_input::formatPrecise(end)}});
}

void MediaEditorFrame::refreshSegments(std::optional<int> select) {
    wxArrayString items;
    for (std::size_t i = 0; i < segments_.size(); ++i) {
        items.Add(wxU8(segmentText(static_cast<int>(i) + 1, segments_[i].first, segments_[i].second)));
    }
    segmentsList_->Set(items);
    if (select && !segments_.empty() && *select >= 0) {
        segmentsList_->SetSelection(*select);
    }
}

void MediaEditorFrame::clearSegments() {
    segments_.clear();
    if (segmentsList_) {
        refreshSegments();
    }
}

void MediaEditorFrame::addSegment(bool refocus) {
    if (segmentsFile_.path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return;
    }
    const auto start = segmentStart_.value();
    if (!start) {
        return;
    }
    const auto end = segmentEnd_.value();
    if (!end) {
        return;
    }
    if (*end <= *start) {
        showError(i18n_.t("editor_err_segment"));
        segmentEnd_.text->SetFocus();
        return;
    }
    segments_.emplace_back(*start, *end);
    refreshSegments(static_cast<int>(segments_.size()) - 1);
    segmentStart_.clear();
    segmentEnd_.clear();
    announce(i18n_.format("editor_segment_added", {{"count", std::to_string(segments_.size())},
                                                   {"start", ump::time_input::formatPrecise(*start)},
                                                   {"end", ump::time_input::formatPrecise(*end)}}));
    if (refocus) {
        segmentStart_.text->SetFocus();
    }
}

void MediaEditorFrame::removeSegment() {
    const int index = segmentsList_->GetSelection();
    if (index == wxNOT_FOUND) {
        return;
    }
    segments_.erase(segments_.begin() + index);
    refreshSegments(std::min(index, static_cast<int>(segments_.size()) - 1));
    announce(i18n_.t("editor_segment_removed"));
}

void MediaEditorFrame::moveSegment(int step) {
    const int index = segmentsList_->GetSelection();
    const int target = index + step;
    if (index == wxNOT_FOUND || target < 0 || target >= static_cast<int>(segments_.size())) {
        return;
    }
    std::swap(segments_[static_cast<std::size_t>(index)], segments_[static_cast<std::size_t>(target)]);
    refreshSegments(target);
    segmentsList_->SetFocus();
    announce(toU8(segmentsList_->GetString(static_cast<unsigned>(target))));
}

// ---------------------------------------------------------------- التنفيذ

std::optional<fs::path> MediaEditorFrame::outputFolderFor(const std::string& path, bool audioResult) {
    // ما اختاره المستخدم في «مكان الحفظ»، وإلا مجلد محرر الوسائط
    const std::string location = saveLocation();
    std::error_code exists;
    if (location == "ask" && askedFolder_) {
        return askedFolder_;
    }
    if (location == "source") {
        return ump::paths::pathFromUtf8(path).parent_path();
    }
    if (location == "custom") {
        const fs::path folder = ump::paths::pathFromUtf8(settings_.text("editor_save_folder", ""));
        if (!folder.empty() && fs::is_directory(folder, exists)) {
            return folder;
        }
    }
    // مجلد محرر الوسائط: «صوت» أو «فيديو» حسب الناتج
    try {
        const bool video = !audioResult && ump::editor::hasVideo(ump::paths::pathFromUtf8(path), i18n_);
        fs::path folder = ump::defaultOutputFolder(settings_, video ? "editor_video" : "editor_audio");
        std::error_code error;
        fs::create_directories(folder, error);
        return folder;
    } catch (const std::exception&) {
        return std::nullopt;
    }
}

std::pair<std::string, std::string> MediaEditorFrame::outputBase(const std::string& path) {
    auto [base, ext] = splitExtension(path);
    return {joinFolder(outputFolderFor(path), base), ext};
}

bool MediaEditorFrame::precise() const { return videoMode_->GetSelection() == 1; }

void MediaEditorFrame::addNote(const std::string& note) {
    std::lock_guard<std::mutex> lock(notesMutex_);
    notes_.push_back(note);
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::collectJobs() {
    const auto& i18n = i18n_;
    const int page = currentPage();
    const bool exact = precise();

    if (page == kSplit) {
        const std::string path = splitFile_.path;
        if (path.empty()) {
            showError(i18n.t("editor_err_choose_file"));
            return std::nullopt;
        }
        const auto at = splitTime_.value();
        if (!at) {
            return std::nullopt;
        }
        const auto [first, second] = splitOutputPaths(i18n, path, outputFolderFor(path));
        const double wanted = *at;
        Job job = [this, path, wanted, first, second, exact](const std::atomic<bool>& cancel,
                                                              const std::function<void(double)>& progress) {
            const double point = ump::editor::splitFile(ump::paths::pathFromUtf8(path), wanted,
                                                        ump::paths::pathFromUtf8(first),
                                                        ump::paths::pathFromUtf8(second), cancel, progress, i18n_, exact);
            // القص السريع للفيديو يقع على إطار مفتاحي؛ المستخدم يعرف أين بالظبط
            if (std::abs(point - wanted) >= 0.05) {
                addNote(i18n_.format("editor_split_moved", {{"time", ump::time_input::formatPrecise(point)}}));
            }
        };
        return std::vector<NamedJob>{{baseName(path), job}};
    }

    if (page == kSplitMany) {
        const auto paths = splitManyList_.paths;
        if (paths.empty()) {
            showError(i18n.t("editor_err_no_files"));
            return std::nullopt;
        }
        const auto at = splitManyTime_.value();
        if (!at) {
            return std::nullopt;
        }
        std::vector<NamedJob> jobs;
        for (const auto& path : paths) {
            const auto folder = outputFolderFor(path);
            const double wanted = *at;
            jobs.push_back({baseName(path), [this, path, folder, wanted, exact](const std::atomic<bool>& cancel,
                                                                                 const std::function<void(double)>& progress) {
                                const auto [first, second] = splitOutputPaths(i18n_, path, folder);
                                ump::editor::splitFile(ump::paths::pathFromUtf8(path), wanted,
                                                       ump::paths::pathFromUtf8(first), ump::paths::pathFromUtf8(second),
                                                       cancel, progress, i18n_, exact);
                            }});
        }
        return jobs;
    }

    if (page == kSegments) {
        const std::string path = segmentsFile_.path;
        if (path.empty()) {
            showError(i18n.t("editor_err_choose_file"));
            return std::nullopt;
        }
        if (segments_.empty()) {
            showError(i18n.t("editor_err_no_segments"));
            return std::nullopt;
        }
        const auto [base, ext] = outputBase(path);
        const std::optional<std::string> output = uniquePath(base + " - " + i18n.t("editor_segments_name") + ext);
        const auto segments = segments_;
        const std::string target = *output;
        return std::vector<NamedJob>{
            {baseName(target), [this, path, segments, target, exact](const std::atomic<bool>& cancel,
                                                                     const std::function<void(double)>& progress) {
                 ump::editor::extractSegments(ump::paths::pathFromUtf8(path), segments, ump::paths::pathFromUtf8(target),
                                              cancel, progress, i18n_, exact);
                 addNote(i18n_.format("editor_extract_done", {{"name", baseName(target)}}));
             }}};
    }

    switch (page) {
        case kAutoSplit:
            return autoSplitJobs();
        case kSilence:
            return silenceJobs();
        case kTags:
            return tagsJobs();
        case kEnhance:
            return enhanceJobs();
        case kCutOut:
            return cutOutJobs();
        case kChapters:
            return chaptersJobs();
        case kExtract:
            return extractJobs();
        default:
            break;
    }

    const auto paths = mergeList_.paths;
    if (paths.size() < 2) {
        showError(i18n.t("editor_err_merge_count"));
        return std::nullopt;
    }
    const auto [base, ext] = outputBase(paths.front());
    const std::optional<std::string> output = uniquePath(base + " - " + i18n.t("editor_merged_name") + ext);
    for (const auto& path : paths) {
        if (sameFile(path, *output)) {
            showError(i18n.t("editor_err_overwrite_source"));
            return std::nullopt;
        }
    }
    const std::string target = *output;
    return std::vector<NamedJob>{
        {baseName(target), [this, paths, target](const std::atomic<bool>& cancel,
                                                 const std::function<void(double)>& progress) {
             ump::editor::mergeFiles(toPaths(paths), ump::paths::pathFromUtf8(target), cancel, progress, i18n_);
             addNote(i18n_.format("editor_extract_done", {{"name", baseName(target)}}));
         }}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::autoSplitJobs() {
    const std::string path = autoFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    const std::string mode = kAutoSplitModes[static_cast<std::size_t>(autoMode_->GetSelection())];
    const double partSeconds = kPartMinutes[static_cast<std::size_t>(autoPartLength_->GetSelection())] * 60.0;
    const auto threshold = kSilenceThresholds[static_cast<std::size_t>(autoThreshold_->GetSelection())];
    const double minSilence = kMinSilenceSeconds[static_cast<std::size_t>(autoMinSilence_->GetSelection())];
    const bool exact = precise();
    const auto folder = outputFolderFor(path);
    Job job = [this, path, mode, partSeconds, threshold, minSilence, exact, folder](
                  const std::atomic<bool>& cancel, const std::function<void(double)>& progress) {
        const fs::path file = ump::paths::pathFromUtf8(path);
        const double total = ump::editor::duration(file, i18n_);
        std::vector<double> points;
        std::function<void(double)> writeProgress = progress;
        if (mode == "equal") {
            points = ump::editor::equalPoints(total, partSeconds);
        } else {
            // التحليل ثلث التقدم والكتابة الباقي
            const auto silences = ump::analysis::findSilencesWith(file, threshold, minSilence, 6.0, cancel, {},
                                                                  [&](double f) { progress(f * 0.3); });
            if (cancel) {
                throw ump::editor::Cancelled();
            }
            points = mode == "silence" ? ump::editor::silencePoints(silences)
                                       : ump::editor::pointsNearSilence(total, silences, partSeconds);
            writeProgress = [progress](double f) { progress(0.3 + f * 0.7); };
        }
        if (points.empty()) {
            throw ump::editor::Error(i18n_.t("editor_err_no_split_points"));
        }
        const auto outputs = autoSplitPaths(i18n_, path, static_cast<int>(points.size()) + 1, folder);
        const auto actual =
            ump::editor::splitIntoParts(file, points, toPaths(outputs), cancel, writeProgress, i18n_, exact);
        addNote(i18n_.format("editor_parts_done", {{"count", std::to_string(actual.size() + 1)}}));
    };
    return std::vector<NamedJob>{{baseName(path), job}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::silenceJobs() {
    const std::string path = silenceFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    const auto threshold = kSilenceThresholds[static_cast<std::size_t>(silenceThreshold_->GetSelection())];
    const double minSilence = kMinSilenceSeconds[static_cast<std::size_t>(silenceMin_->GetSelection())];
    const double padding = kPaddingMilliseconds[static_cast<std::size_t>(silencePadding_->GetSelection())] / 1000.0;
    const bool exact = precise();
    const auto [base, ext] = outputBase(path);
    const std::string output = uniquePath(base + " - " + i18n_.t("editor_silence_name") + ext);
    Job job = [this, path, output, threshold, minSilence, padding, exact](const std::atomic<bool>& cancel,
                                                                          const std::function<void(double)>& progress) {
        const auto [before, after] =
            ump::editor::removeSilence(ump::paths::pathFromUtf8(path), ump::paths::pathFromUtf8(output), threshold,
                                       minSilence, padding, cancel, progress, i18n_, exact);
        addNote(i18n_.format("editor_silence_done", {{"before", ump::time_input::formatPrecise(before)},
                                                     {"after", ump::time_input::formatPrecise(after)}}));
    };
    return std::vector<NamedJob>{{baseName(output), job}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::tagsJobs() {
    const std::string path = tagsFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    std::map<std::string, std::string> values;
    for (const auto& [field, text] : tagFields_) {
        values[field] = toU8(text->GetValue());
    }
    const std::string cover = coverAction_.empty() ? std::string("keep") : coverAction_;
    // VLC يقفل الملف فلا يُستبدل: يُفلَت قبل الكتابة ويعود بعدها من موضعه
    auto resume = player_->release(path);
    std::weak_ptr<bool> alive = alive_;
    Job job = [this, path, values, cover, resume, alive](const std::atomic<bool>& cancel,
                                                         const std::function<void(double)>&) {
        const auto restore = [this, path, resume, alive](bool reload) {
            wxTheApp->CallAfter([this, path, resume, alive, reload] {
                if (auto flag = alive.lock(); !flag || !*flag) {
                    return;
                }
                if (resume) {
                    player_->reopen(path, *resume);
                }
                // الملف تغيّر: ما فيه الآن هو الأساس للتعديل التالي
                if (reload && !tagsFile_.path.empty()) {
                    loadTags();
                }
            });
        };
        try {
            ump::editor::writeTags(ump::paths::pathFromUtf8(path), values, cover, cancel, i18n_);
        } catch (...) {
            restore(false);
            throw;
        }
        restore(true);
        addNote(i18n_.t("tags_saved"));
    };
    return std::vector<NamedJob>{{baseName(path), job}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::enhanceJobs() {
    const std::string path = enhanceFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    const ump::editor::EnhanceOptions options = enhanceOptions();
    if (!options.hasWork()) {
        showError(i18n_.t("editor_err_nothing_to_enhance"));
        return std::nullopt;
    }
    const auto [base, ext] = outputBase(path);
    const std::string output = uniquePath(base + " - " + i18n_.t("editor_enhance_name") + ext);
    return std::vector<NamedJob>{
        {baseName(output), [this, path, output, options](const std::atomic<bool>& cancel,
                                                         const std::function<void(double)>& progress) {
             ump::editor::enhanceFile(ump::paths::pathFromUtf8(path), ump::paths::pathFromUtf8(output), options, cancel,
                                      progress, i18n_);
         }}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::cutOutJobs() {
    const std::string path = cutOutFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    const auto start = cutOutStart_.value();
    if (!start) {
        return std::nullopt;
    }
    const auto end = cutOutEnd_.value();
    if (!end) {
        return std::nullopt;
    }
    if (*end <= *start) {
        showError(i18n_.t("editor_err_order"));
        return std::nullopt;
    }
    const bool exact = precise();
    const auto [base, ext] = outputBase(path);
    const std::string output = uniquePath(base + " - " + i18n_.t("editor_cut_out_name") + ext);
    const double from = *start;
    const double to = *end;
    return std::vector<NamedJob>{
        {baseName(output), [this, path, output, from, to, exact](const std::atomic<bool>& cancel,
                                                                 const std::function<void(double)>& progress) {
             ump::editor::cutOut(ump::paths::pathFromUtf8(path), from, to, ump::paths::pathFromUtf8(output), cancel,
                                 progress, i18n_, exact);
         }}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::chaptersJobs() {
    const std::string path = chaptersFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    const auto [base, ext] = outputBase(path);
    if (kChapterModes[static_cast<std::size_t>(chaptersMode_->GetSelection())] == "split") {
        const auto chapters = ump::editor::readChapters(ump::paths::pathFromUtf8(path));
        if (chapters.size() < 2) {
            showError(i18n_.t("editor_err_no_chapters"));
            return std::nullopt;
        }
        const auto outputs = ump::editor::chapterOutputs(ump::paths::pathFromUtf8(base), ext, chapters);
        const bool exact = precise();
        Job job = [this, path, chapters, outputs, exact](const std::atomic<bool>& cancel,
                                                         const std::function<void(double)>& progress) {
            ump::editor::splitByChapters(ump::paths::pathFromUtf8(path), chapters, outputs, cancel, progress, i18n_, exact);
            addNote(i18n_.format("editor_parts_done", {{"count", std::to_string(outputs.size())}}));
        };
        return std::vector<NamedJob>{{baseName(path), job}};
    }
    if (!ump::editor::supportsChapters(ump::paths::pathFromUtf8(path))) {
        showError(i18n_.t("editor_err_chapters_format"));
        return std::nullopt;
    }
    const auto entries = bookmarksFor(path);
    if (!entries) {
        return std::nullopt;
    }
    std::vector<std::pair<double, std::string>> marks;
    for (const auto& entry : *entries) {
        marks.emplace_back(entry.at, entry.name);
    }
    const std::string output = uniquePath(base + " - " + i18n_.t("editor_chapters_name") + ext);
    Job job = [this, path, marks, output](const std::atomic<bool>& cancel, const std::function<void(double)>& progress) {
        const int count = ump::editor::writeChapters(ump::paths::pathFromUtf8(path), marks,
                                                     ump::paths::pathFromUtf8(output), cancel, progress, i18n_);
        addNote(i18n_.format("editor_chapters_done", {{"chapters", i18n_.countPhrase("count_chapters", count)}}));
    };
    return std::vector<NamedJob>{{baseName(output), job}};
}

std::optional<std::vector<MediaEditorFrame::NamedJob>> MediaEditorFrame::extractJobs() {
    const std::string path = extractFile_.path;
    if (path.empty()) {
        showError(i18n_.t("editor_err_choose_file"));
        return std::nullopt;
    }
    bool video = false;
    try {
        video = ump::editor::hasVideo(ump::paths::pathFromUtf8(path), i18n_);
    } catch (const std::exception&) {
    }
    if (!video) {
        showError(i18n_.t("editor_err_not_video"));
        return std::nullopt;
    }
    fs::path folder = outputFolderFor(path, true).value_or(ump::paths::pathFromUtf8(path).parent_path());
    const std::string stem = ump::paths::pathToUtf8(ump::paths::pathFromUtf8(path).stem());
    const std::string base = ump::paths::pathToUtf8(folder / ump::paths::pathFromUtf8(stem + " - " + i18n_.t("editor_extract_name")));
    std::string candidate = base;
    for (int number = 2;; ++number) {
        bool taken = false;
        for (const char* ext : {".m4a", ".aac", ".mp3", ".opus", ".ogg", ".flac", ".ac3", ".eac3", ".mka"}) {
            taken = taken || exists(candidate + ext);
        }
        if (!taken) {
            break;
        }
        candidate = base + " (" + std::to_string(number) + ")";
    }
    Job job = [this, path, candidate](const std::atomic<bool>& cancel, const std::function<void(double)>& progress) {
        const fs::path output = ump::editor::extractAudio(ump::paths::pathFromUtf8(path),
                                                          ump::paths::pathFromUtf8(candidate), cancel, progress, i18n_);
        addNote(i18n_.format("editor_extract_done", {{"name", ump::paths::pathToUtf8(output.filename())}}));
    };
    return std::vector<NamedJob>{{baseName(candidate), job}};
}

void MediaEditorFrame::start() {
    if (working_) {
        return;
    }
    const int page = currentPage();
    askedFolder_.reset();
    if (saveLocation() == "ask" && page != kTags) {
        const std::string file = pageFile();
        wxDirDialog dialog(this, wxU8(i18n_.t("editor_save_ask_title")),
                           file.empty() ? wxString() : wxU8(ump::paths::pathToUtf8(ump::paths::pathFromUtf8(file).parent_path())),
                           wxDD_DEFAULT_STYLE | wxDD_DIR_MUST_EXIST);
        if (dialog.ShowModal() != wxID_OK) {
            return;
        }
        askedFolder_ = ump::paths::pathFromUtf8(toU8(dialog.GetPath()));
    }
    savedFolder_.clear();
    if (page != kTags && !pageFile().empty()) {
        if (const auto folder = outputFolderFor(pageFile(), page == kExtract)) {
            savedFolder_ = ump::paths::pathToUtf8(*folder);
        }
    }
    auto jobs = collectJobs();
    if (!jobs || jobs->empty()) {
        return;
    }
    if (worker_.joinable()) {
        worker_.join();
    }
    lastPercent_ = -1;
    progressGauge_->SetValue(0);
    setWorking(true);
    progressLabel_->SetLabel(wxU8(i18n_.t("editor_working")));
    announce(i18n_.t("editor_working"));
    {
        std::lock_guard<std::mutex> lock(notesMutex_);
        notes_.clear();
    }
    cancel_ = false;
    std::weak_ptr<bool> alive = alive_;
    worker_ = std::thread([this, alive, jobs = std::move(*jobs)] {
        const int total = static_cast<int>(jobs.size());
        int succeeded = 0;
        int failed = 0;
        bool cancelled = false;
        std::vector<std::string> errors;
        for (int index = 0; index < total; ++index) {
            if (cancel_) {
                cancelled = true;
                break;
            }
            const auto& [name, job] = jobs[static_cast<std::size_t>(index)];
            const auto progress = [this, alive, index, total](double fraction) {
                wxTheApp->CallAfter([this, alive, index, total, fraction] {
                    if (auto flag = alive.lock(); flag && *flag) {
                        applyProgress(index + 1, total, fraction);
                    }
                });
            };
            try {
                job(cancel_, progress);
                ++succeeded;
            } catch (const ump::editor::Cancelled&) {
                cancelled = true;
                break;
            } catch (const std::exception& error) {
                ++failed;
                errors.push_back(name + ": " + error.what());
            }
        }
        wxTheApp->CallAfter([this, alive, succeeded, failed, cancelled, errors] {
            if (auto flag = alive.lock(); flag && *flag) {
                allDone(succeeded, failed, cancelled, errors);
            }
        });
    });
}

void MediaEditorFrame::cancel() {
    if (working_) {
        cancel_ = true;
    }
}

void MediaEditorFrame::setWorking(bool working) {
    working_ = working;
    notebook_->Enable(!working);
    startButton_->Enable(!working);
    cancelButton_->Enable(working);
    (working ? cancelButton_ : startButton_)->SetFocus();
}

void MediaEditorFrame::applyProgress(int index, int total, double fraction) {
    if (!working_) {
        return;
    }
    const int percent = static_cast<int>(((index - 1) + fraction) / total * 100);
    progressGauge_->SetValue(std::clamp(percent, 0, 100));
    // إعلان كل خطوة (25% افتراضيًا)؛ والصفر يعني لا إعلان حتى ينتهي
    long long step = settings_.number("editor_progress_step", 25);
    if (step != 0 && step != 10 && step != 25 && step != 50) {
        step = 25;
    }
    if (step && percent / step > std::max(lastPercent_, 0) / step && percent > 0 && percent < 100) {
        announce(std::to_string(percent) + "%");
    }
    lastPercent_ = std::max(lastPercent_, percent);
}

void MediaEditorFrame::allDone(int succeeded, int failed, bool cancelled, std::vector<std::string> errors) {
    if (worker_.joinable()) {
        worker_.join();
    }
    setWorking(false);
    progressGauge_->SetValue(cancelled ? 0 : 100);
    std::string message;
    if (cancelled) {
        message = i18n_.t("editor_cancelled");
    } else if (failed) {
        message = i18n_.format("editor_done_with_errors", {{"ok", std::to_string(succeeded)}, {"failed", std::to_string(failed)}});
    } else {
        message = i18n_.t("editor_done");
    }
    if (!cancelled) {
        std::lock_guard<std::mutex> lock(notesMutex_);
        for (const auto& note : notes_) {
            message += " " + note;
        }
        if (succeeded && !savedFolder_.empty()) {
            message += " " + i18n_.format("editor_saved_in", {{"folder", savedFolder_}});
        }
    }
    progressLabel_->SetLabel(wxU8(message));
    announce(message);
    if (failed) {
        playChime(true);
        std::string text;
        for (const auto& error : errors) {
            text += (text.empty() ? "" : "\n") + error;
        }
        wxMessageBox(wxU8(text), wxU8(i18n_.t("editor_title")), wxICON_WARNING, this);
    } else if (!cancelled) {
        playChime(false);
    }
}

void MediaEditorFrame::onClose(wxCloseEvent& event) {
    if (working_ && !exiting_) {
        const int answer = wxMessageBox(wxU8(i18n_.t("editor_confirm_close")), wxU8(i18n_.t("title_warning")),
                                        wxYES_NO | wxNO_DEFAULT | wxICON_WARNING, this);
        if (answer != wxYES) {
            event.Veto();
            return;
        }
        cancel_ = true;
    }
    // الإغلاق يخفيها: ما حدده المستخدم وهو يسمع يبقى حتى يرجع إليه
    if (!exiting_ && event.CanVeto()) {
        event.Veto();
        Hide();
        return;
    }
    Destroy();
}

void MediaEditorFrame::destroyForExit() {
    exiting_ = true;
    cancel_ = true;
    if (worker_.joinable()) {
        worker_.join();
    }
    player_->close();
    Destroy();
}

void MediaEditorFrame::setHotkeysCheckbox(bool enabled) {
    hotkeysEnabled_ = enabled;
    if (hotkeysCheckbox_) {
        hotkeysCheckbox_->SetValue(enabled);
        // الاختصار نفسه قد يكون تغيّر من الخيارات
        hotkeysCheckbox_->SetLabel(wxU8(i18n_.format("editor_hotkeys_checkbox", {{"keys", hotkeyText("toggle")}})));
    }
}

void MediaEditorFrame::applySettings() { videoMode_->SetSelection(settings_.flag("editor_video_precise", false) ? 1 : 0); }

// ---------------------------------------------------------------- الاختصارات الشبحية

std::string MediaEditorFrame::ghostSetSplit(const std::string& path, double seconds) {
    if (!sameFile(splitFile_.path, path)) {
        splitFile_.setPath(path);
    }
    const std::string value = ump::time_input::formatPrecise(seconds);
    splitTime_.text->SetValue(wxU8(value));
    selectPage(kSplit);
    return i18n_.format("ghost_split_set", {{"time", value}, {"name", baseName(path)}, {"keys", hotkeyText("run")}});
}

std::string MediaEditorFrame::ghostSegmentsFile(const std::string& path) {
    selectPage(kSegments);
    if (sameFile(segmentsFile_.path, path)) {
        return {};
    }
    segmentsFile_.setPath(path);
    pendingStart_.reset();
    return i18n_.format("ghost_new_file", {{"name", baseName(path)}}) + " ";
}

std::string MediaEditorFrame::ghostSegmentStart(const std::string& path, double seconds) {
    const std::string note = ghostSegmentsFile(path);
    pendingStart_ = seconds;
    const std::string value = ump::time_input::formatPrecise(seconds);
    segmentStart_.text->SetValue(wxU8(value));
    segmentEnd_.clear();
    return note + i18n_.format("ghost_start_set", {{"time", value}});
}

std::string MediaEditorFrame::ghostSegmentEnd(const std::string& path, double seconds) {
    const std::string note = ghostSegmentsFile(path);
    if (!pendingStart_) {
        return note + i18n_.format("ghost_need_start", {{"keys", hotkeyText("start")}});
    }
    const double start = *pendingStart_;
    if (seconds <= start) {
        return i18n_.format("ghost_end_before_start", {{"start", ump::time_input::formatPrecise(start)}});
    }
    pendingStart_.reset();
    segments_.emplace_back(start, seconds);
    refreshSegments(static_cast<int>(segments_.size()) - 1);
    segmentStart_.clear();
    segmentEnd_.clear();
    return note + i18n_.format("editor_segment_added", {{"count", std::to_string(segments_.size())},
                                                        {"start", ump::time_input::formatPrecise(start)},
                                                        {"end", ump::time_input::formatPrecise(seconds)}});
}

std::string MediaEditorFrame::ghostUndoSegment() {
    selectPage(kSegments);
    if (pendingStart_) {
        pendingStart_.reset();
        segmentStart_.clear();
        return i18n_.t("ghost_start_cleared");
    }
    if (segments_.empty()) {
        return i18n_.t("ghost_no_segments");
    }
    segments_.pop_back();
    refreshSegments(static_cast<int>(segments_.size()) - 1);
    if (segments_.empty()) {
        return i18n_.t("ghost_segment_undone_last");
    }
    return i18n_.format("ghost_segment_undone",
                        {{"segments", i18n_.countPhrase("count_segments", static_cast<long long>(segments_.size()))}});
}

std::string MediaEditorFrame::ghostAddToList(int page, const std::string& path) {
    FileList& target = page == kMerge ? mergeList_ : splitManyList_;
    selectPage(page);
    const std::string name = baseName(path);
    if (!target.add({path})) {
        return i18n_.format("ghost_already_in_list", {{"name", name}});
    }
    const long long count = static_cast<long long>(target.paths.size());
    return i18n_.format(page == kMerge ? "ghost_added_to_merge" : "ghost_added_to_split_many",
                        {{"name", name}, {"count", std::to_string(count)}, {"files", i18n_.countPhrase("count_files", count)}});
}

std::string MediaEditorFrame::ghostStatus() {
    const int page = currentPage();
    const std::string noFile = i18n_.t("editor_no_file");
    const auto timePart = [this](const TimeField& field) {
        const std::string value = toU8(field.text->GetValue().Strip(wxString::both));
        return value.empty() ? i18n_.t("ghost_time_unset") : i18n_.format("ghost_time_set", {{"time", value}});
    };
    const auto nameOr = [&](const std::string& path) {
        const std::string name = baseName(path);
        return name.empty() ? noFile : name;
    };
    if (working_) {
        return i18n_.format("ghost_status_working", {{"percent", std::to_string(std::max(lastPercent_, 0))}});
    }
    if (page == kSplit) {
        return i18n_.format("ghost_status_split", {{"name", nameOr(splitFile_.path)}, {"time_part", timePart(splitTime_)}});
    }
    if (page == kSplitMany) {
        const long long count = static_cast<long long>(splitManyList_.paths.size());
        return i18n_.format("ghost_status_split_many", {{"count", std::to_string(count)},
                                                        {"files", i18n_.countPhrase("count_files", count)},
                                                        {"time_part", timePart(splitManyTime_)}});
    }
    if (page == kSegments) {
        std::string text = i18n_.format(
            "ghost_status_segments",
            {{"name", nameOr(segmentsFile_.path)},
             {"segments", i18n_.countPhrase("count_segments", static_cast<long long>(segments_.size()))}});
        if (pendingStart_) {
            text += " " + i18n_.format("ghost_status_pending", {{"time", ump::time_input::formatPrecise(*pendingStart_)}});
        }
        return text;
    }
    const auto found = singleFiles_.find(page);
    if (found != singleFiles_.end()) {
        return i18n_.format("ghost_status_page",
                            {{"page", pageTitle(page)}, {"name", nameOr(found->second->path)}});
    }
    const long long count = static_cast<long long>(mergeList_.paths.size());
    return i18n_.format("ghost_status_merge",
                        {{"count", std::to_string(count)}, {"files", i18n_.countPhrase("count_files", count)}});
}

std::string MediaEditorFrame::ghostRun() {
    // النافذة تظهر لأن الحفظ قد يسأل أين
    if (working_) {
        return i18n_.t("ghost_busy");
    }
    Show();
    Raise();
    start();
    return {};
}

std::string MediaEditorFrame::ghostCancel() {
    if (!working_) {
        return i18n_.t("ghost_nothing_running");
    }
    cancel_ = true;
    return i18n_.t("ghost_cancelling");
}
