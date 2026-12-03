#pragma once

#include <string>

namespace ump {

// إعلانات قارئ الشاشة، مثل accessibility/announcer.py:
//   1. NVDA عبر مكتبته الرسمية (إن كان يعمل فعلًا).
//   2. JAWS عبر واجهة COM ‏FreedomSci.JawsApi (إن كان يعمل).
//   3. إشعار UI Automation للنافذة: يقرؤه Narrator وأي قارئ يدعم UIA.
class Announcer {
public:
    Announcer();
    ~Announcer();
    Announcer(const Announcer&) = delete;
    Announcer& operator=(const Announcer&) = delete;

    // تحميل المكتبات عند أول إعلان، لا عند فتح البرنامج.
    bool initialize();

    // النافذة التي تُرفع منها إشعارات UIA (HWND).
    void setWindow(void* hwnd) { hwnd_ = hwnd; }

    // يُنطق النص فورًا عبر أول قارئ يعمل. interrupt: يقطع ما يقوله القارئ الآن
    // (نتيجة مفتاح ضغطه المستخدم للتو)، وإلا انتظر النص دوره.
    void announce(const std::wstring& text, bool interrupt = false);
    void announce(const std::string& utf8Text, bool interrupt = false);

    bool nvdaAvailable() const { return speak_ != nullptr; }

    // رسالة على سطر برايل فقط بلا كلام (NVDA)، وتُرجع false بلا NVDA.
    bool braille(const std::wstring& text);
    bool braille(const std::string& utf8Text);

    // إيقاف كل ما يقوله القارئ الآن (قبل فتح نافذة حوار مثلًا).
    void cancel();

    // تحرير JAWS وبقية المكتبات قبل إنهاء COM (من OnExit).
    void shutdown() { unload(); }

private:
    using SpeakTextFn = unsigned long(__stdcall*)(const wchar_t*);
    using NoArgFn = unsigned long(__stdcall*)();

    void unload();
    bool nvdaRunning() const;
    bool speakJaws(const std::wstring& text, bool interrupt);
    bool raiseUiaNotification(const std::wstring& text, bool interrupt);

    void* module_ = nullptr;
    SpeakTextFn speak_ = nullptr;
    NoArgFn cancel_ = nullptr;
    NoArgFn testRunning_ = nullptr;
    SpeakTextFn braille_ = nullptr;

    void* jaws_ = nullptr;      // IDispatch*
    long jawsSayStringId_ = 0;  // DISPID

    void* uiaModule_ = nullptr;
    void* hostProviderFn_ = nullptr;  // UiaHostProviderFromHwnd
    void* notificationFn_ = nullptr;  // UiaRaiseNotificationEvent

    void* hwnd_ = nullptr;
    bool tried_ = false;
};

}  // namespace ump
