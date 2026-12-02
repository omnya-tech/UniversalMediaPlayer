# تراخيص المكوّنات الخارجية

برنامج «مشغل الوسائط الشامل» (Universal Media Player) برنامج حر مرخّص تحت
**GNU GPL الإصدار الثالث** (انظر `LICENSE`): لك أن تستعمله وتنسخه وتعدّله
وتوزّعه بشروط الرخصة، وهو يُقدَّم **بلا أي ضمان**.

هذا الملف يسرد المكوّنات الخارجية التي تُوزَّع مع البرنامج وتراخيصها. نصوص
التراخيص كما وردت مع كل مكتبة في مجلد `licenses` بجانب البرنامج، ويجمعها
`build_installer.bat` من حزم vcpkg عند بناء المثبّت.

## مكتبات مدمجة في البرنامج نفسه

البرنامج مبني بـ C++ ومربوط بهذه المكتبات ربطًا ثابتًا (داخل الملف التنفيذي)،
من vcpkg:

| المكوّن | الإصدار | الاستعمال | الترخيص | المصدر |
|---|---|---|---|---|
| wxWidgets | 3.3.3 | الواجهة | wxWindows Library Licence | <https://www.wxwidgets.org/> |
| FFmpeg (avcodec وavformat وavfilter وavutil وswresample وswscale) | 9.0.2 | المحرر والمحوّل والمسجّل وقياس الصوت | **GPL v2 أو لاحق** (مبني بخيار gpl) | <https://ffmpeg.org/> |
| x264 | 0.165 | ترميز فيديو H.264 | **GPL v2 أو لاحق** | <https://www.videolan.org/developers/x264.html> |
| LAME (mp3lame) | 3.100 | ترميز MP3 | LGPL v2 أو لاحق | <https://lame.sourceforge.io/> |
| libvpx | 1.16.0 | صيغتا VP8 وVP9 | BSD-3-Clause | <https://chromium.googlesource.com/webm/libvpx> |
| Opus | 1.6.1 | صيغة Opus | BSD-3-Clause | <https://opus-codec.org/> |
| libvorbis وlibogg | 1.3.7 و1.3.6 | صيغة Ogg Vorbis | BSD-3-Clause | <https://xiph.org/> |
| libwebp | 1.6.0 | صور WebP (أغلفة الملفات) | BSD-3-Clause | <https://chromium.googlesource.com/webm/libwebp> |
| PortAudio | 19.7 | أجهزة الصوت في المسجّل والترقيق الحي | MIT | <https://www.portaudio.com/> |
| nlohmann json | 3.12.0 | الإعدادات وملفات البيانات | MIT | <https://github.com/nlohmann/json> |
| libpng وlibjpeg-turbo وlibtiff وlibspng وnanosvg | | صور الواجهة (عبر wxWidgets) | رخص libpng وIJG/BSD وlibtiff وBSD-2 وzlib | روابطها في `licenses` |
| expat وPCRE2 وzlib وliblzma | | مكتبات مساعدة لـ wxWidgets وFFmpeg | MIT وBSD-3 مع استثناء وzlib وBSD-0 | روابطها في `licenses` |

ومكتبتان تُنسخان كما هما في `third_party/signalsmith` (ترقيق الصوت مع الحفاظ
على نبرة الصوت):

| المكوّن | الإصدار | الترخيص | المصدر |
|---|---|---|---|
| Signalsmith Stretch | 1.4.0 | MIT | <https://github.com/Signalsmith-Audio/signalsmith-stretch> |
| Signalsmith Linear | 0.6.4 | MIT | <https://github.com/Signalsmith-Audio/linear> |

## مكتبات تُشحن بجانب البرنامج

| المكوّن | الترخيص | المصدر |
|---|---|---|
| libVLC 3.0.23 (libvlc.dll وlibvlccore.dll والإضافات في `vlc-x64` أو `vlc-x86`) | LGPL v2.1 أو لاحق (بعض الإضافات GPL v2 أو لاحق) | <https://code.videolan.org/videolan/vlc> |
| nvdaControllerClient (NVDA) | GPL v2 أو لاحق، مع استثناءين | <https://github.com/nvaccess/nvda> |

ملفات VLC **مستثناة من المستودع** في `.gitignore`. يُنزّلها `tools/setup_deps.ps1`
من الموقع الرسمي لـ VideoLAN عند أول بناء.

البرنامج يعمل بدون مكتبة NVDA: يتجاوزها عند غيابها ويعلن النصوص لـ JAWS، أو
عبر إشعارات UIA التي يقرؤها أي قارئ شاشة مثل Narrator.

## التوافق مع GPL v3

وجود FFmpeg مبنيًا بخيار gpl ومعه x264 يجعل البرنامج كله خاضعًا لـ GPL، وهذا
متوافق لأن البرنامج نفسه GPL v3:

- رخص GPL v2 «أو أي إصدار لاحق» وLGPL «أو أي إصدار لاحق» تُؤخذ بإصدارها
  الثالث.
- رخص BSD وMIT وzlib وwxWindows متساهلة وتسمح بالدمج.

## التزامات التوزيع

من يوزّع البرنامج عليه:

1. شحن `LICENSE` وهذا الملف ومجلد `licenses` معه. المثبّت يضعها في مجلد
   البرنامج.
2. إتاحة **مصدر البرنامج** ومصادر المكوّنات تحت GPL وLGPL لمن يطلبها. مصدر
   البرنامج في هذا المستودع، والمكتبات تُبنى من vcpkg بالإصدارات المذكورة أعلاه،
   وروابط مصادرها في الجداول.

## أدوات تُستخدم في البناء فقط (لا تُوزَّع)

| الأداة | الترخيص | ملاحظة |
|---|---|---|
| Microsoft Visual C++ 2022 | رخصة Visual Studio | مكتبة تشغيل C++ مدمجة ثابتة، وتوزيعها مسموح |
| CMake وvcpkg | BSD-3-Clause وMIT | تجهيز المكتبات والبناء |
| Inno Setup | رخصة Inno Setup | يبني المثبّت فقط |

## الأيقونة والخلفية

`resources/omnya_icon.*` و`resources/background.jpg` من إنتاج المشروع نفسه،
وتخضع لرخصة البرنامج.
