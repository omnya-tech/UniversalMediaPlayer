#include <wx/wx.h>

#include <windows.h>
#include <shobjidl.h>

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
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
#include "core/formats.h"
#include "core/radio_schedule.h"
#include "gui/converter_dialog.h"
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
    int exitCode_ = -1;  // للأوامر التي تخرج بلا نافذة
    int selfCheck();

public:
    int OnRun() override { return exitCode_ >= 0 ? exitCode_ : wxApp::OnRun(); }
};

wxIMPLEMENT_APP(UmpApp);

int UmpApp::selfCheck() {
    // core/self_check.py: 2 مكتبات VLC، 4 مكتبة NVDA
    constexpr int kMissingVlc = 2;
    constexpr int kMissingNvda = 4;
    int code = 0;
    const auto exe = ump::paths::exeDir();
#ifdef _WIN64
    const std::filesystem::path vlc = exe / L"vlc-x64";
    const wchar_t* nvda = L"nvdaControllerClient64.dll";
#else
    const std::filesystem::path vlc = exe / L"vlc-x86";
    const wchar_t* nvda = L"nvdaControllerClient32.dll";
#endif
    std::error_code error;
    const auto plugins = vlc / L"plugins";
    if (!std::filesystem::exists(vlc / L"libvlc.dll", error) || !std::filesystem::is_directory(plugins, error) ||
        std::filesystem::directory_iterator(plugins, error) == std::filesystem::directory_iterator()) {
        code |= kMissingVlc;
    }
    if (!std::filesystem::exists(exe / nvda, error) && !std::filesystem::exists(exe / L"nvdaControllerClient.dll", error)) {
        code |= kMissingNvda;
    }
    return code;
}

bool UmpApp::OnInit() {
    SetAppName(wxT("Universal Media Player"));
    SetVendorName(wxT("Omnya"));
    SetCurrentProcessExplicitAppUserModelID(L"Omnya.UniversalMediaPlayer");

    ump::logging::init(ump::paths::logFile());
    // بعد السجل، حتى تُسجَّل أي مشكلة في قراءة settings.json.
    settings_.load();

    // سطر الأوامر كما في main.py: الخيار الأول يحدد الأمر
    std::vector<wxString> args;
    for (int index = 1; index < argc; ++index) {
        args.push_back(argv[index]);
    }
    const auto has = [&](const wchar_t* option) {
        return std::find(args.begin(), args.end(), wxString(option)) != args.end();
    };
    const auto existing = [](const wxString& argument) {
        const std::string path = trimArgument(argument);
        std::error_code error;
        return !path.empty() && std::filesystem::exists(ump::paths::pathFromUtf8(path), error) ? path : std::string();
    };

    // build.py يسأل البرنامج المبني: هل كل ما يحتاجه معه؟ رمز الخروج مجموع المشكلات
    if (has(L"--self-check")) {
        exitCode_ = selfCheck();
        return true;
    }
    // إزالة البرنامج: مهام التسجيل المجدول في ويندوز تُحذف
    if (has(L"--remove-scheduled-tasks")) {
        ump::radio_schedule::syncWindowsTasks({});
        exitCode_ = 0;
        return true;
    }
    // تسخين المحرك بعد التثبيت: يقرأ ويندوز مكتبات VLC ويحفظها في ذاكرته
    if (has(L"--warmup")) {
        std::string ignored;
        engine_.initialize(&ignored);
        engine_.shutdown();
        exitCode_ = 0;
        return true;
    }
    // المحوّل وحده، بلا النافذة الرئيسية ولا قفل النسخة الواحدة
    if (has(L"--converter-only")) {
        i18n_ = std::make_unique<ump::I18n>(settings_.language());
        theme::apply(*this, settings_.text("ui_theme", "system"));
        std::vector<std::string> files;
        const auto list = std::find(args.begin(), args.end(), wxString(L"--file-list"));
        if (list != args.end()) {
            // قائمة طويلة في ملف: ويندوز يرفض سطر أوامر فوق 32767 حرفًا
            if (list + 1 != args.end()) {
                const auto listPath = ump::paths::pathFromUtf8(trimArgument(*(list + 1)));
                {
                    std::ifstream stream(listPath, std::ios::binary);
                    std::string line;
                    bool firstLine = true;
                    while (std::getline(stream, line)) {
                        if (firstLine && line.size() >= 3 && static_cast<unsigned char>(line[0]) == 0xEF) {
                            line.erase(0, 3);  // BOM
                        }
                        firstLine = false;
                        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) {
                            line.pop_back();
                        }
                        std::error_code error;
                        if (!line.empty() && std::filesystem::exists(ump::paths::pathFromUtf8(line), error)) {
                            files.push_back(line);
                        }
                    }
                }
                std::error_code error;
                std::filesystem::remove(listPath, error);
            }
        } else {
            for (const auto& argument : args) {
                if (argument != wxT("--converter-only")) {
                    const std::string path = existing(argument);
                    if (!path.empty()) {
                        files.push_back(path);
                    }
                }
            }
        }
        auto* frame = new ConverterFrame(*i18n_, settings_,
                                         [this](const std::string& text) { announcer_.announce(text); }, files);
        frame->Show();
        return true;
    }

    ump::ipc::Message message;
    message.command = "OPEN";
    if (!args.empty()) {
        const wxString first = args.front();
        if (first == wxT("--convert") && args.size() >= 2) {
            message.command = "CONVERT";
            for (std::size_t i = 1; i < args.size(); ++i) {
                const std::string path = existing(args[i]);
                if (!path.empty()) {
                    message.paths.push_back(path);
                }
            }
        } else if (first == wxT("--convert-folder") && args.size() >= 2) {
            message.command = "CONVERT_FOLDER";
            for (std::size_t i = 1; i < args.size(); ++i) {
                const std::string path = trimArgument(args[i]);
                std::error_code error;
                if (std::filesystem::is_directory(ump::paths::pathFromUtf8(path), error)) {
                    message.paths.push_back(path);
                }
            }
        } else if (first == wxT("--user-guide")) {
            message.command = "USER_GUIDE";
        } else if (first == wxT("--export-shortcuts")) {
            message.command = "EXPORT_SHORTCUTS";
        } else if (first == wxT("--scheduled-recording")) {
            // ويندوز فتح البرنامج لموعد تسجيل (core/radio_schedule)
            message.command = "SCHEDULED";
        } else {
            std::string link;
            for (const auto& argument : args) {
                const std::string path = existing(argument);
                if (!path.empty()) {
                    message.paths.push_back(path);
                } else if (link.empty() && ump::formats::isStreamUrl(trimArgument(argument))) {
                    link = trimArgument(argument);
                }
            }
            // رابط بث (من اختصار أو برنامج آخر) يُفتح لو لم يأتِ معه ملف؛ عدة
            // ملفات تذهب إلى المحوّل، والروابط لا تُحوَّل
            if (message.paths.empty() && !link.empty()) {
                message.paths.push_back(link);
            }
            message.command = message.paths.size() > 1 ? "OPEN_MULTI" : "OPEN";
        }
    }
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
                    window_->postIpcMessage(std::move(incoming));
                }
            },
            &serverError)) {
        ump::logging::warning("تعذّر تشغيل خادم النسخة الواحدة: " + serverError);
    }

    // الأمر في هذه النسخة كما يُنفَّذ لو وصل من نسخة أخرى؛ والفتح بلا ملف
    // يكمل آخر ما سُمع
    // التحقق من التحديثات بعد ثوانٍ، إلا لو فُتح لموعد تسجيل
    if (message.command != "SCHEDULED") {
        window_->scheduleUpdateCheck();
    }
    if (message.command == "OPEN" && message.paths.empty()) {
        window_->resumeLastMediaIfEnabled();
    } else if (message.command == "SCHEDULED") {
        window_->startForScheduledRecording();
    } else {
        window_->handleIpcMessage(message, false);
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
