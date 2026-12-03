#include "accessibility/announcer.h"

#include <windows.h>
#include <oleauto.h>

#include <filesystem>
#include <vector>

#include "app/logging.h"
#include "app/paths.h"

namespace ump {
namespace {

// من UIAutomationCore.h، معرّفة هنا حتى لا نعتمد على ترويسات UIA كاملة
// ولا على وجود الدالة في ويندوز أقدم من 10 (1709): تُحمّل ديناميكيًا.
constexpr int kNotificationKindActionCompleted = 2;
constexpr int kNotificationProcessingImportantAll = 0;
constexpr int kNotificationProcessingImportantMostRecent = 1;
using UiaHostProviderFromHwndFn = HRESULT(WINAPI*)(HWND, IUnknown**);
using UiaRaiseNotificationEventFn = HRESULT(WINAPI*)(IUnknown*, int, int, BSTR, BSTR);

std::vector<std::filesystem::path> candidates() {
    // نسختا 64 و32 بت في مجلد واحد: كلٌّ تحمّل مكتبة معماريتها أولًا.
#ifdef _WIN64
    const wchar_t* const archDll = L"nvdaControllerClient64.dll";
#else
    const wchar_t* const archDll = L"nvdaControllerClient32.dll";
#endif
    const auto exe = paths::exeDir();
    return {
        exe / archDll,
        exe / L"nvdaControllerClient.dll",
        exe / L"resources" / archDll,
    };
}

bool jawsRunning() {
    // نافذة JAWS الرئيسية موجودة ما دام يعمل.
    return FindWindowW(L"JFWUI2", nullptr) != nullptr;
}

}  // namespace

Announcer::Announcer() = default;

Announcer::~Announcer() { unload(); }

bool Announcer::initialize() {
    if (tried_) {
        return speak_ != nullptr;
    }
    tried_ = true;

    for (const auto& path : candidates()) {
        std::error_code error;
        if (!std::filesystem::exists(path, error)) {
            continue;
        }
        HMODULE module = LoadLibraryW(path.c_str());
        if (!module) {
            continue;
        }
        auto speak = reinterpret_cast<SpeakTextFn>(GetProcAddress(module, "nvdaController_speakText"));
        auto cancel = reinterpret_cast<NoArgFn>(GetProcAddress(module, "nvdaController_cancelSpeech"));
        auto test = reinterpret_cast<NoArgFn>(GetProcAddress(module, "nvdaController_testIfRunning"));
        if (!speak || !cancel) {
            FreeLibrary(module);
            continue;
        }
        module_ = module;
        braille_ = reinterpret_cast<SpeakTextFn>(GetProcAddress(module, "nvdaController_brailleMessage"));
        speak_ = speak;
        cancel_ = cancel;
        testRunning_ = test;
        logging::info("NVDA: حُمّلت مكتبة الإعلان");
        break;
    }
    if (!speak_) {
        logging::info("NVDA: المكتبة غير موجودة؛ سيُستعمل JAWS أو UIA");
    }

    if (HMODULE uia = LoadLibraryW(L"UIAutomationCore.dll")) {
        uiaModule_ = uia;
        hostProviderFn_ = reinterpret_cast<void*>(GetProcAddress(uia, "UiaHostProviderFromHwnd"));
        notificationFn_ = reinterpret_cast<void*>(GetProcAddress(uia, "UiaRaiseNotificationEvent"));
    }
    return speak_ != nullptr;
}

bool Announcer::nvdaRunning() const {
    if (!speak_) {
        return false;
    }
    // testIfRunning يرجع 0 إن كان NVDA يعمل. المكتبات القديمة بلا الدالة:
    // نفترض أنه يعمل، ونكتشف الفشل من نتيجة speakText.
    return !testRunning_ || testRunning_() == 0;
}

bool Announcer::speakJaws(const std::wstring& text, bool interrupt) {
    if (!jawsRunning()) {
        if (jaws_) {
            static_cast<IDispatch*>(jaws_)->Release();
            jaws_ = nullptr;
        }
        return false;
    }
    if (!jaws_) {
        CLSID clsid{};
        if (FAILED(CLSIDFromProgID(L"FreedomSci.JawsApi", &clsid))) {
            return false;
        }
        IDispatch* dispatch = nullptr;
        if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_ALL, IID_IDispatch,
                                    reinterpret_cast<void**>(&dispatch))) ||
            !dispatch) {
            return false;
        }
        LPOLESTR name = const_cast<LPOLESTR>(L"SayString");
        DISPID id = 0;
        if (FAILED(dispatch->GetIDsOfNames(IID_NULL, &name, 1, LOCALE_USER_DEFAULT, &id))) {
            dispatch->Release();
            return false;
        }
        jaws_ = dispatch;
        jawsSayStringId_ = id;
        logging::info("JAWS: اتصلنا بواجهة الإعلان");
    }

    // SayString(text, flush): المعاملات بترتيب معكوس في DISPPARAMS.
    VARIANT args[2];
    VariantInit(&args[0]);
    VariantInit(&args[1]);
    // flush=false: الإعلانات المتتالية (الملف ثم موضعه) تُقال كلها بالترتيب.
    // flush=true لنتيجة مفتاح: لا تنتظر خلف كلام قديم.
    args[0].vt = VT_BOOL;
    args[0].boolVal = interrupt ? VARIANT_TRUE : VARIANT_FALSE;
    args[1].vt = VT_BSTR;
    args[1].bstrVal = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    DISPPARAMS params{args, nullptr, 2, 0};
    VARIANT result;
    VariantInit(&result);
    const HRESULT hr = static_cast<IDispatch*>(jaws_)->Invoke(
        jawsSayStringId_, IID_NULL, LOCALE_USER_DEFAULT, DISPATCH_METHOD, &params, &result,
        nullptr, nullptr);
    VariantClear(&args[1]);
    VariantClear(&result);
    if (FAILED(hr)) {
        static_cast<IDispatch*>(jaws_)->Release();
        jaws_ = nullptr;
        return false;
    }
    return true;
}

bool Announcer::raiseUiaNotification(const std::wstring& text, bool interrupt) {
    if (!hwnd_ || !hostProviderFn_ || !notificationFn_) {
        return false;
    }
    IUnknown* provider = nullptr;
    const auto hostProvider = reinterpret_cast<UiaHostProviderFromHwndFn>(hostProviderFn_);
    if (FAILED(hostProvider(static_cast<HWND>(hwnd_), &provider)) || !provider) {
        return false;
    }
    BSTR display = SysAllocStringLen(text.data(), static_cast<UINT>(text.size()));
    BSTR activity = SysAllocString(L"Omnya.Announcement");
    const auto raise = reinterpret_cast<UiaRaiseNotificationEventFn>(notificationFn_);
    const HRESULT hr = raise(provider, kNotificationKindActionCompleted,
                             interrupt ? kNotificationProcessingImportantMostRecent
                                       : kNotificationProcessingImportantAll,
                             display, activity);
    SysFreeString(display);
    SysFreeString(activity);
    provider->Release();
    return SUCCEEDED(hr);
}

void Announcer::announce(const std::wstring& text, bool interrupt) {
    if (text.empty()) {
        return;
    }
    if (!tried_) {
        initialize();
    }
    if (nvdaRunning()) {
        if (interrupt) {
            cancel_();
        }
        if (speak_(text.c_str()) == 0) {
            return;
        }
    }
    if (speakJaws(text, interrupt)) {
        return;
    }
    raiseUiaNotification(text, interrupt);
}

void Announcer::announce(const std::string& utf8Text, bool interrupt) {
    announce(paths::toWide(utf8Text), interrupt);
}

bool Announcer::braille(const std::wstring& text) {
    initialize();
    return braille_ && nvdaRunning() && braille_(text.c_str()) == 0;
}

bool Announcer::braille(const std::string& utf8Text) { return braille(paths::toWide(utf8Text)); }

void Announcer::cancel() {
    if (cancel_ && nvdaRunning()) {
        cancel_();
    }
}

void Announcer::unload() {
    if (jaws_) {
        static_cast<IDispatch*>(jaws_)->Release();
        jaws_ = nullptr;
    }
    if (module_) {
        FreeLibrary(static_cast<HMODULE>(module_));
        module_ = nullptr;
    }
    if (uiaModule_) {
        FreeLibrary(static_cast<HMODULE>(uiaModule_));
        uiaModule_ = nullptr;
    }
    hostProviderFn_ = nullptr;
    notificationFn_ = nullptr;
    speak_ = nullptr;
    braille_ = nullptr;
    cancel_ = nullptr;
    testRunning_ = nullptr;
    tried_ = false;
}

}  // namespace ump
