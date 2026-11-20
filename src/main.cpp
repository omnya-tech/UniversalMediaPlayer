#include <wx/wx.h>

#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

#include "accessibility/announcer.h"
#include "app/i18n.h"
#include "app/ipc.h"
#include "app/logging.h"
#include "app/paths.h"
#include "app/settings.h"
#include "core/engine.h"
#include "gui/main_window.h"
#include "gui/theme.h"

namespace {

std::string trimArgument(const wxString& value) {
    std::string text(value.ToUTF8().data());
    const auto notSpace = [](unsigned char c) { return !std::isspace(c); };
    text.erase(text.begin(), std::find_if(text.begin(), text.end(), notSpace));
    text.erase(std::find_if(text.rbegin(), text.rend(), notSpace).base(), text.end());
    if (text.size() >= 2 && text.front() == '"' && text.back() == '"') {
        text = text.substr(1, text.size() - 2);
    }
    return text;
}

}  // namespace

class UmpApp : public wxApp {
public:
    bool OnInit() override;
    int OnExit() override;

private:
    ump::Engine engine_;
    ump::Settings settings_;
    ump::Announcer announcer_;
    ump::ipc::Server server_;
    std::unique_ptr<ump::I18n> i18n_;
    MainWindow* window_ = nullptr;
    void* instanceMutex_ = nullptr;
};

wxIMPLEMENT_APP(UmpApp);

bool UmpApp::OnInit() {
    SetAppName(wxT("Universal Media Player"));
    SetVendorName(wxT("Omnya"));
    SetCurrentProcessExplicitAppUserModelID(L"Omnya.UniversalMediaPlayer");

    ump::logging::init(ump::paths::logFile());
    // بعد السجل، حتى تُسجَّل أي مشكلة في قراءة settings.json.
    settings_.load();

    std::vector<std::string> paths;
    bool scheduled = false;
    bool convert = false;
    for (int index = 1; index < argc; ++index) {
        const wxString argument = argv[index];
        // ويندوز فتح البرنامج لموعد تسجيل (core/radio_schedule)
        if (argument == wxT("--scheduled-recording")) {
            scheduled = true;
            continue;
        }
        // «تحويل» من قائمة مستكشف ويندوز: المحوّل بالملفات التالية
        if (argument == wxT("--convert")) {
            convert = true;
            continue;
        }
        const std::string path = trimArgument(argument);
        // الخيارات (-x) تُتجاهل، إلا إن كانت اسم ملف موجود فعلًا.
        std::error_code existsError;
        if (argument.StartsWith(wxT("-")) &&
            !std::filesystem::exists(ump::paths::pathFromUtf8(path), existsError)) {
            continue;
        }
        if (!path.empty()) {
            paths.push_back(path);
        }
    }

    ump::ipc::Message message;
    message.command = paths.size() > 1 ? "OPEN_MULTI" : "OPEN";
    message.paths = paths;
    std::string ipcError;
    const ump::ipc::Role role = ump::ipc::claimInstance(message, &instanceMutex_, &ipcError);

    if (role == ump::ipc::Role::Secondary) {
        ump::logging::info("نسخة أخرى تعمل: أُرسل الأمر وخرجت هذه النسخة");
        return false;
    }
    if (role == ump::ipc::Role::Failed) {
        ump::logging::warning("تعذّر الاتصال بالنسخة العاملة: " + ipcError);
        wxMessageBox(wxString::FromUTF8(
                         "تعذّر الاتصال بنسخة أخرى من البرنامج تعمل بالفعل.\n"
                         "Could not reach the copy of the program that is already running."),
                     wxT("Universal Media Player"), wxOK | wxICON_ERROR);
        return false;
    }

    i18n_ = std::make_unique<ump::I18n>(settings_.language());
    // المظهر قبل أي نافذة: الوضع الداكن في ويندوز لا يُفعَّل بعدها.
    theme::apply(*this, settings_.text("ui_theme", "system"));

    std::string engineError;
    if (!engine_.initialize(&engineError)) {
        wxMessageBox(wxString::FromUTF8(
                         "تعذّر تحميل محرك VLC من مجلد البرنامج.\n"
                         "تأكد من وجود libvlc.dll وlibvlccore.dll ومجلد plugins بجانب البرنامج.\n\n"
                         "Could not load the bundled VLC engine."),
                     wxString::FromUTF8(i18n_->t("app_title")), wxOK | wxICON_WARNING);
    }

    window_ = new MainWindow(engine_, settings_, *i18n_, announcer_);
    window_->stopServerCallback = [this] { server_.stop(); };
    window_->Show();

    std::string serverError;
    if (!server_.start(
            [this](ump::ipc::Message incoming) {
                if (window_) {
                    window_->postOpenRequest(std::move(incoming.paths));
                }
            },
            &serverError)) {
        ump::logging::warning("تعذّر تشغيل خادم النسخة الواحدة: " + serverError);
    }

    if (convert) {
        window_->showConverter(paths);
    } else if (!paths.empty()) {
        window_->openPaths(paths);
    } else if (scheduled) {
        window_->startForScheduledRecording();
    } else {
        window_->resumeLastMediaIfEnabled();
    }

    ump::logging::info("بدأ التطبيق");
    return true;
}

int UmpApp::OnExit() {
    server_.stop();
    engine_.shutdown();
    announcer_.shutdown();
    ump::ipc::releasePrimaryInstance(instanceMutex_);
    instanceMutex_ = nullptr;
    ump::logging::info("انتهى التطبيق");
    ump::logging::shutdown();
    return 0;
}
