// التحقق من التحديثات في النافذة الرئيسية (gui/updates_mixin.py): عند التشغيل
// بعد ثوانٍ في الخلفية، ولا يُقال شيء إلا لإصدار أحدث لم يتخطه المستخدم؛
// ومن قائمة «مساعدة» فورًا وبالنتيجة أيًّا كانت. والتنزيل في الخلفية، ثم
// سؤال: يُغلق البرنامج ويبدأ التثبيت، أو يبقى الملف.

#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>

#include <cmath>
#include <filesystem>
#include <thread>

#include "app/logging.h"
#include "app/paths.h"
#include "core/update_check.h"
#include "gui/button_icons.h"
#include "gui/main_window.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }

// مهلة قبل التحقق عند التشغيل: الملف المفتوح يبدأ أولًا وإعلاناته تُقال
constexpr int kStartupDelayMs = 8000;
// إعلان التقدّم كل ربع
constexpr int kProgressStep = 25;

enum Choice { kDownload = 1, kPage, kSkip };

std::filesystem::path downloadsFolder() {
    PWSTR raw = nullptr;
    std::filesystem::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &raw)) && raw) {
        folder = raw;
    }
    CoTaskMemFree(raw);
    std::error_code error;
    if (folder.empty() || !std::filesystem::is_directory(folder, error)) {
        wchar_t temp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, temp);
        folder = temp;
    }
    return folder;
}

// الإصدار الجديد وما فيه، وأزرار التحميل وصفحة الإصدار والتخطي.
class UpdateDialog : public wxDialog {
public:
    UpdateDialog(wxWindow* parent, const ump::I18n& i18n, const ump::update_check::Release& release)
        : wxDialog(parent, wxID_ANY, wxU8(i18n.t("update_title"))) {
        auto* sizer = new wxBoxSizer(wxVERTICAL);
        auto* message = new wxStaticText(this, wxID_ANY,
                                         wxU8(i18n.format("update_available", {{"new", release.version},
                                                                               {"current", ump::update_check::currentVersion()}})));
        message->Wrap(520);
        sizer->Add(message, 0, wxALL, 12);
        if (!release.notes.empty()) {
            sizer->Add(new wxStaticText(this, wxID_ANY, wxU8(i18n.t("update_notes_label"))), 0, wxLEFT | wxRIGHT, 12);
            auto* notes = new wxTextCtrl(this, wxID_ANY, wxU8(release.notes), wxDefaultPosition, FromDIP(wxSize(540, 220)),
                                         wxTE_MULTILINE | wxTE_READONLY);
            notes->SetName(wxU8(i18n.t("update_notes_label")));
            sizer->Add(notes, 1, wxEXPAND | wxALL, 12);
        }
        auto* buttons = new wxBoxSizer(wxHORIZONTAL);
        wxButton* download = nullptr;
        if (release.package) {
            const long long size = std::max(1LL, std::llround(release.package->size / (1024.0 * 1024.0)));
            download = new wxButton(this, wxID_ANY, wxU8(i18n.format("update_download_install", {{"size", std::to_string(size)}})));
        } else {
            download = new wxButton(this, wxID_ANY, wxU8(i18n.t("update_download")));
        }
        download->SetDefault();
        const std::pair<wxButton*, int> choices[] = {
            {download, kDownload},
            {new wxButton(this, wxID_ANY, wxU8(i18n.t("update_open_page"))), kPage},
            {new wxButton(this, wxID_ANY, wxU8(i18n.t("update_skip"))), kSkip},
        };
        for (const auto& [button, choice] : choices) {
            const int value = choice;
            button->Bind(wxEVT_BUTTON, [this, value](wxCommandEvent&) {
                choice_ = value;
                EndModal(wxID_OK);
            });
            buttons->Add(button, 0, wxRIGHT, 8);
        }
        auto* later = new wxButton(this, wxID_CANCEL, wxU8(i18n.t("update_later")));
        button_icons::setIcon(download, "download");
        button_icons::setIcon(later, "clock");
        buttons->Add(later);
        sizer->Add(buttons, 0, wxALL, 12);
        SetSizerAndFit(sizer);
        CentreOnParent();
        download->SetFocus();
    }
    int choice() const { return choice_; }

private:
    int choice_ = 0;
};

}  // namespace

void MainWindow::scheduleUpdateCheck() {
    if (!settings_.flag("check_updates_on_startup", true)) {
        return;
    }
    const std::weak_ptr<std::atomic<bool>> alive = alive_;
    auto* timer = new wxTimer();
    timer->Bind(wxEVT_TIMER, [this, alive, timer](wxTimerEvent&) {
        if (auto flag = alive.lock(); flag && *flag) {
            checkForUpdates(false);
        }
        CallAfter([timer] { delete timer; });
    });
    timer->StartOnce(kStartupDelayMs);
}

void MainWindow::checkForUpdatesNow() {
    announce(i18n_.t("update_checking"), {}, true);
    checkForUpdates(true);
}

void MainWindow::checkForUpdates(bool manual) {
    const std::weak_ptr<std::atomic<bool>> alive = alive_;
    std::thread([this, alive, manual] {
        std::optional<ump::update_check::Release> release;
        std::string error;
        try {
            release = ump::update_check::fetchLatestRelease();
        } catch (const std::exception& failure) {
            error = failure.what();
            if (error.empty()) {
                error = "error";
            }
        }
        wxTheApp->CallAfter([this, alive, manual, release, error] {
            if (auto flag = alive.lock(); flag && *flag && !closing_) {
                applyUpdateResult(manual, release, error);
            }
        });
    }).detach();
}

void MainWindow::applyUpdateResult(bool manual, const std::optional<ump::update_check::Release>& release,
                                   const std::string& error) {
    const wxString title = wxU8(i18n_.t("update_title"));
    if (!error.empty()) {
        ump::logging::info("تعذّر التحقق من التحديثات: " + error);
        if (manual) {
            wxMessageBox(wxU8(i18n_.t("update_failed")), title, wxICON_WARNING, this);
        }
        return;
    }
    if (!release || !ump::update_check::isNewer(release->version, ump::update_check::currentVersion())) {
        if (manual) {
            wxMessageBox(wxU8(i18n_.format("update_up_to_date", {{"version", ump::update_check::currentVersion()}})),
                         title, wxICON_INFORMATION, this);
        }
        return;
    }
    // عند التشغيل لا يُذكَّر بإصدار قال المستخدم «تخطَّ هذا الإصدار»
    if (!manual && settings_.text("skipped_update_version", "") == release->version) {
        return;
    }
    int choice = 0;
    {
        UpdateDialog dialog(this, i18n_, *release);
        if (dialog.ShowModal() != wxID_OK) {
            SetFocus();
            return;
        }
        choice = dialog.choice();
    }
    SetFocus();
    if (choice == kSkip) {
        settings_.setText("skipped_update_version", release->version);
        settings_.save();
        announce(i18n_.format("update_skipped", {{"version", release->version}}), {}, true);
    } else if (choice == kDownload && release->package) {
        downloadUpdate(*release);
    } else if (choice == kDownload && !release->installerUrl.empty()) {
        wxLaunchDefaultBrowser(wxU8(release->installerUrl));
        announce(i18n_.t("update_downloading"), {}, true);
    } else {
        wxLaunchDefaultBrowser(wxU8(release->pageUrl));
    }
}

void MainWindow::downloadUpdate(const ump::update_check::Release& release) {
    if (updateDownloading_) {
        announce(i18n_.t("update_download_busy"), {}, true);
        return;
    }
    updateDownloading_ = true;
    const auto package = *release.package;
    std::string name = package.url.substr(package.url.find_last_of('/') + 1);
    name = name.substr(0, name.find('?'));
    const std::filesystem::path target = downloadsFolder() / ump::paths::pathFromUtf8(name);
    announce(i18n_.t("update_download_started"), {}, true);
    const std::weak_ptr<std::atomic<bool>> alive = alive_;
    const std::string version = release.version;
    const auto cancel = updateCancel_;
    std::thread([this, alive, cancel, package, target, version] {
        bool failed = false;
        bool verify = false;
        try {
            ump::update_check::downloadPackage(
                package, target.wstring(),
                [this, alive](int percent) {
                    if (percent && percent < 100 && percent % kProgressStep == 0) {
                        wxTheApp->CallAfter([this, alive, percent] {
                            if (auto flag = alive.lock(); flag && *flag) {
                                announce(i18n_.format("update_download_progress", {{"percent", std::to_string(percent)}}), {});
                            }
                        });
                    }
                },
                *cancel);
        } catch (const ump::update_check::DownloadError& error) {
            failed = true;
            verify = error.verify();
        }
        wxTheApp->CallAfter([this, alive, target, version, failed, verify] {
            if (auto flag = alive.lock(); flag && *flag && !closing_) {
                updateDownloadDone(version, target, failed, verify);
            }
        });
    }).detach();
}

void MainWindow::updateDownloadDone(const std::string& version, const std::filesystem::path& path, bool failed,
                                    bool verify) {
    updateDownloading_ = false;
    const wxString title = wxU8(i18n_.t("update_title"));
    if (failed) {
        const char* key = verify ? "update_verify_failed" : "update_download_failed";
        announce(i18n_.t(key), {}, true);
        wxMessageBox(wxU8(i18n_.t(key)), title, wxICON_WARNING, this);
        return;
    }
    const std::string folder = ump::paths::pathToUtf8(path.parent_path());
    if (wxMessageBox(wxU8(i18n_.format("update_ready", {{"version", version}})), title, wxYES_NO | wxICON_QUESTION,
                     this) != wxYES) {
        announce(i18n_.format("update_kept", {{"folder", folder}}), {}, true);
        return;
    }
    const auto result = reinterpret_cast<INT_PTR>(
        ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, path.parent_path().c_str(), SW_SHOWNORMAL));
    if (result <= 32) {
        wxMessageBox(wxU8(i18n_.format("update_launch_failed", {{"folder", folder}})), title, wxICON_WARNING, this);
        return;
    }
    // المثبّت يستبدل ملفات البرنامج: يُغلق ليتركها له
    Close();
}
