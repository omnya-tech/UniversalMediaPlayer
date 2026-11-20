# Universal Media Player — C++

إعادة بناء مشغل الوسائط الشامل بلغة C++ بنفس مزايا إصدار Python 1.6.0.

## الاختيارات التقنية

- **C++20** و**MSVC 2022**.
- **wxWidgets 3.2/3.3** للواجهة: عناصر Win32 أصلية، فلذلك NVDA وJAWS يقرآنها
  مثل النسخة الحالية، ودعم RTL للعربية من نفس المكتبة.
- **libVLC 3.0.x** كمحرك التشغيل، بنفس نسخة `resources/vlc` المستخدمة في
  النسخة البايثون.
- **FFmpeg (libav*)** للمحرر والمحوّل والمسجّل لاحقًا.
- **CMake + vcpkg** لبناء قابل للتكرار.
- **Inno Setup** للمثبّت، بنفس فكرة `omnya_player_installer.iss`.

## المجلدات

```
src/app        الإقلاع، الإعدادات، السجل، اللغة، النسخة الواحدة (IPC)
src/core       المحرك (libVLC)، قوائم التشغيل، الصيغ وملفات m3u/pls
src/gui        النافذة الرئيسية
src/accessibility  إعلانات NVDA وJAWS وإشعارات UIA (Narrator)
resources      الأيقونات وVLC
tools          سكربتات تجهيز الاعتماديات (setup_deps.ps1)
```

## حالة المشروع

- [x] هيكل CMake والمشروع المستقل، ويُبنى بلا أخطاء ولا تحذيرات (/W4).
- [x] النافذة الرئيسية: قوائم بحروف وصول، اتجاه RTL للعربية، شريط موضع يقرأ الوقت.
- [x] محرك libVLC وتشغيل ملف أو مجلد أو قائمة m3u/pls أو رابط.
- [x] الإعدادات المشتركة مع النسخة البايثون: الاستكمال، الملفات الأخيرة، خطوات
      التقديم، سرعة كل ملف، حجم النافذة وموضعها.
- [x] الإعلانات لقارئات الشاشة: NVDA ثم JAWS ثم UIA.
- [ ] اختبارات الوحدات (Catch2 في مجلد `tests/`، لم يُنشأ بعد).
- [ ] بقية مزايا 1.6.0: الخيارات، الراديو، المحوّل، المحرر، المسجّل.

## البناء

افتح `build.bat` بالدبل كليك، أو شغّله من الطرفية. أول مرة يجهّز المكتبات بنفسه (vcpkg وwxWidgets الثابتة وVLC لكل معمارية)، وده ممكن ياخد نص ساعة.

| الأمر | ما يفعله |
|---|---|
| `build.bat` | بناء نسختي 64 و32 بت في `bin` |
| `build.bat x64` | نسخة 64 بت بس |
| `build.bat x86` | نسخة 32 بت بس (ويندوز 7 فأحدث) |
| `build.bat clean` | حذف مجلدات البناء ثم البناء من الصفر |
| `build.bat debug` | نسخة Debug بـ 64 بت للتطوير، في `build` بس |
| `build.bat help` | عرض الخيارات |

يمكن الجمع بين الخيارات، مثل `build.bat clean x86`.

شكل مجلد `bin` بعد البناء:

```text
bin\
  UniversalMediaPlayer-x64.exe        wxWidgets ومكتبة C++ مدمجين فيه
  UniversalMediaPlayer-win7-x86.exe
  nvdaControllerClient64.dll
  nvdaControllerClient32.dll
  vlc-x64\                            محرك VLC للنسخة 64 بت
  vlc-x86\                            محرك VLC للنسخة 32 بت
```

البناء اليدوي بدون السكربت:

```powershell
powershell -ExecutionPolicy Bypass -File tools\setup_deps.ps1
cmake --preset msvc-x64-release
cmake --build --preset msvc-x64-release
cmake --install build\msvc-x64-release --config Release --prefix bin
```

## الترخيص

GNU GPL v3، مثل النسخة الأصلية.
