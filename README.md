# مشغل الوسائط الشامل (Universal Media Player)

مشغل وسائط لويندوز مصمَّم أولًا لمستخدمي قارئات الشاشة: كل نافذة فيه تُقرأ
بـ NVDA وJAWS وNarrator، وكل أمر له اختصار، والبرنامج يعلن ما يحدث بصوت قارئ
الشاشة نفسه. الواجهة بالعربية والإنجليزية.

[English below](#english)

## التنزيل

آخر إصدار من صفحة [الإصدارات](https://github.com/omnya-tech/UniversalMediaPlayer/releases/latest):
ملف `Universal_Media_Player_Setup_<الإصدار>.exe`. المثبّت واحد للنسختين، ويثبّت
نسخة 64 بت أو 32 بت حسب الجهاز، على ويندوز 7 SP1 فأحدث.

من عنده إصدار سابق (ومنه نسخة البايثون 1.5.0) يصله التحديث من البرنامج نفسه،
والمثبّت يحل محل القديم ويُبقي الإعدادات والمحطات والسجل كما هي.

## ما فيه

- **التشغيل:** أي ملف صوت أو فيديو، والمجلدات وقوائم التشغيل والروابط. الاستئناف
  من حيث توقفت، والتقديم المتواصل، وتكرار جزء، وتخطي السكوت، والسرعة، والعلامات،
  وفصول الكتب الصوتية، وقراءة ترجمة الأفلام بقارئ الشاشة، والمعادل الصوتي، ومؤقت
  النوم.
- **الراديو:** محطات كل البلاد من الأدلة المجانية بلا بحث، والبحث في خمسة أدلة
  معًا، والمفضلة ومجموعاتها، والرجوع في البث كأنه ملف، والتسجيل كما ترسله الإذاعة،
  والتسجيل والمنبّه في مواعيد يفتح لها ويندوز البرنامج، وسجل ما أُذيع والتنبيه عند
  كلمة، وتوحيد علو الصوت بين المحطات، ومتتبع يصلح الروابط التالفة.
- **محرر الوسائط:** القص والدمج والتقسيم التلقائي وحذف السكوت وحذف جزء وتحسين
  الصوت والترقيق المسموع أثناء التشغيل وبيانات الملف وغلافه والفصول واستخراج
  الصوت، بلا فقد في الجودة كلما أمكن.
- **محوّل الصيغ:** للملفات والمجلدات، وبلا إعادة ترميز حين تكفي الصيغة.
- **مسجّل الصوت:** المايكروفون وصوت الجهاز معًا، وتنقية الصوت، والتسجيل عند الكلام
  فقط، وتحذير من الصوت العالي يسمعه الكفيف ولا يلتقطه المايكروفون.

دليل الاستخدام الكامل داخل البرنامج بـ F1.

## البناء من المصدر

البرنامج مكتوب بـ C++20 ويُبنى بـ MSVC 2022. المكتبات من vcpkg (wxWidgets
وFFmpeg وPortAudio وnlohmann json)، ومحرك التشغيل libVLC 3.0، والمثبّت بـ
Inno Setup 6.

افتح `build.bat` بالدبل كليك، أو شغّله من الطرفية. أول مرة يجهّز المكتبات بنفسه
(vcpkg وwxWidgets الثابتة وVLC لكل معمارية)، وهذا قد يأخذ نصف ساعة.

| الأمر | ما يفعله |
|---|---|
| `build.bat` | بناء نسختي 64 و32 بت في `bin` |
| `build.bat x64` | نسخة 64 بت وحدها |
| `build.bat x86` | نسخة 32 بت وحدها (ويندوز 7 فأحدث) |
| `build.bat clean` | حذف مجلدات البناء ثم البناء من الصفر |
| `build.bat debug` | نسخة Debug بـ 64 بت للتطوير، في `build` وحده |
| `build_installer.bat` | المثبّت في `installer_output` (يبني البرنامجين أولًا إن لم يكونا مبنيين) |
| `build_installer.bat rebuild` | يبني البرنامجين من جديد ثم المثبّت |

البناء اليدوي بدون السكربت:

```powershell
powershell -ExecutionPolicy Bypass -File tools\setup_deps.ps1
cmake --preset msvc-x64-release
cmake --build --preset msvc-x64-release
cmake --install build\msvc-x64-release --config Release --prefix bin
```

### المجلدات

```text
src/app            الإقلاع، والإعدادات، والسجل، واللغة والنصوص، والنسخة الواحدة، والاختصارات
src/core           المحرك (libVLC)، والراديو، والمحرر، والمحوّل، والمسجّل، ومعالجة الصوت
src/gui            النوافذ
src/accessibility  الإعلانات لـ NVDA وJAWS وإشعارات UIA
installer          إعداد Inno Setup
tests              اختبارات المحرر والمحوّل (editor_core_test)
third_party        Signalsmith Stretch وLinear (الترقيق)
tools              تجهيز الاعتماديات وتوليد النصوص والدليل
```

## الإصدارات السابقة

الإصدارات حتى 1.5.0 كانت بلغة بايثون، ومصدرها في فرع
[`release-1.5.0`](https://github.com/omnya-tech/UniversalMediaPlayer/tree/release-1.5.0).
من 1.6.0 صار البرنامج بـ C++، بالمزايا نفسها وأكثر.

## الترخيص

GNU GPL الإصدار الثالث (`LICENSE`). تراخيص المكتبات المضمَّنة في `THIRD-PARTY.md`.

---

<a id="english"></a>

## English

Universal Media Player is a Windows media player designed first for screen
reader users: every window reads well with NVDA, JAWS and Narrator, every
command has a shortcut, and the program announces what happens through the
screen reader itself. The interface is in Arabic and English.

- **Download:** the latest `Universal_Media_Player_Setup_<version>.exe` from
  [Releases](https://github.com/omnya-tech/UniversalMediaPlayer/releases/latest).
  One installer for 64-bit and 32-bit Windows 7 SP1 or later. Earlier versions,
  including the Python 1.5.0, update from inside the program and keep their
  settings.
- **Features:** playback of any audio or video file with resume, bookmarks,
  audiobook chapters, spoken subtitles and skip silence; a radio with stations
  from free directories, favorites and groups, going back in the broadcast,
  recording, scheduled recordings and alarms, an on air log and word alerts; a
  media editor, a format converter and an audio recorder. The full guide is
  inside the program (F1).
- **Building:** C++20 with MSVC 2022, libraries from vcpkg, libVLC 3.0 and
  Inno Setup 6. Run `build.bat`, then `build_installer.bat`.
- **Earlier versions:** up to 1.5.0 the program was written in Python; that
  source is on the `release-1.5.0` branch.
- **License:** GNU GPL v3. Third-party licenses are in `THIRD-PARTY.md`.
