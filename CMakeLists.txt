cmake_minimum_required(VERSION 3.26)

project(UniversalMediaPlayer VERSION 1.6.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# المعمارية: x64 أو x86 (حسب المولّد: -A x64 أو -A Win32)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(UMP_ARCH x64)
    set(UMP_EXE_NAME "UniversalMediaPlayer-x64")
    set(UMP_NVDA_DLL nvdaControllerClient64.dll)
else()
    set(UMP_ARCH x86)
    set(UMP_EXE_NAME "UniversalMediaPlayer-win7-x86")
    set(UMP_NVDA_DLL nvdaControllerClient32.dll)
endif()

# wxWidgets ومكتبة تشغيل C++ مدمجتان في البرنامج (triplet ثابت):
# لا ملفات wx*.dll ولا vcruntime/msvcp بجانبه.
if(VCPKG_TARGET_TRIPLET MATCHES "-static$")
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(MSVC)
    add_compile_options(/W4 /utf-8 /permissive- /Zc:__cplusplus)
    # ويندوز 7 أقل نظام مدعوم: يمنع استعمال دوال أحدث منه دون قصد.
    add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN
                            _WIN32_WINNT=0x0601 WINVER=0x0601)
endif()

# موارد ويندوز: أيقونة التطبيق (rc.exe يبحث عن ملف الأيقونة في مجلد resources)
if(MSVC)
    string(APPEND CMAKE_RC_FLAGS " /I\"${CMAKE_SOURCE_DIR}/resources\"")
endif()

# ---------------------------------------------------------------------------
# الاعتماديات (vcpkg manifest mode)
# ---------------------------------------------------------------------------
find_package(wxWidgets CONFIG REQUIRED COMPONENTS core base html adv aui propgrid richtext xml)
find_package(nlohmann_json CONFIG REQUIRED)
# FFmpeg ثابتة: تحليل السكوت والترجمة الداخلية (وبعدها المحوّل والمسجّل)
find_package(FFMPEG REQUIRED)
# PortAudio ثابتة: أجهزة الإدخال للمسجّل (MME وDirectSound وWASAPI)
find_package(portaudio CONFIG REQUIRED)
# تغيير طبقة الصوت بلا نبرة الروبوت: Signalsmith Stretch، رؤوس فقط داخل المشروع
# (من vcpkg كانت ستعيد بناء كل المكتبات المثبتة)
set(SIGNALSMITH_STRETCH_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/third_party/signalsmith")

# ---------------------------------------------------------------------------
# VLC لكل معمارية (يجهّزه tools/setup_deps.ps1)
# ---------------------------------------------------------------------------
set(VLC_SDK_DIR "${CMAKE_SOURCE_DIR}/third_party/vlc-sdk-${UMP_ARCH}" CACHE PATH "VLC SDK root")
set(VLC_RUNTIME_DIR "${CMAKE_SOURCE_DIR}/resources/vlc-${UMP_ARCH}" CACHE PATH "VLC runtime root")

# إضافات VLC التي لا يستعملها البرنامج: واجهة VLC نفسها، والبث والتحويل
# للخارج (المحوّل يستعمل FFmpeg)، والتحكم عن بعد، واكتشاف الشبكة.
set(UMP_VLC_UNUSED_PLUGINS gui access_output stream_out mux control video_splitter
                           services_discovery)

if(EXISTS "${VLC_SDK_DIR}/lib/libvlc.lib")
    add_library(vlc SHARED IMPORTED)
    set_target_properties(vlc PROPERTIES
        IMPORTED_IMPLIB "${VLC_SDK_DIR}/lib/libvlc.lib"
        IMPORTED_LOCATION "${VLC_RUNTIME_DIR}/libvlc.dll"
        INTERFACE_INCLUDE_DIRECTORIES "${VLC_SDK_DIR}/include"
    )
    set(UMP_HAVE_VLC ON)
else()
    message(WARNING "VLC SDK (${UMP_ARCH}) غير موجود. شغّل tools/setup_deps.ps1 أولًا. سيُبنى المشروع بمحرك صامت.")
    set(UMP_HAVE_VLC OFF)
endif()

# ---------------------------------------------------------------------------
# المصادر
# ---------------------------------------------------------------------------
set(UMP_SOURCES
    src/main.cpp
    src/app/paths.cpp
    src/app/logging.cpp
    src/app/settings.cpp
    src/app/i18n.cpp
    src/app/ipc.cpp
    src/app/shortcuts.cpp
    src/app/guide.cpp
    src/app/diagnostics.cpp
    src/core/chapters.cpp
    src/core/equalizer.cpp
    src/core/formats.cpp
    src/core/history.cpp
    src/core/media_analysis.cpp
    src/core/radio_library.cpp
    src/core/arabic_text.cpp
    src/core/radio_query.cpp
    src/core/radio_links.cpp
    src/core/radio_categories.cpp
    src/core/http_client.cpp
    src/core/radio_sources.cpp
    src/core/radio_tracker.cpp
    src/core/http_stream.cpp
    src/core/radio_capture.cpp
    src/core/radio_schedule.cpp
    src/core/media_formats.cpp
    src/core/converter.cpp
    src/core/media_editor.cpp
    src/core/time_input.cpp
    src/core/media_probe.cpp
    src/core/update_check.cpp
    src/core/audio_dsp.cpp
    src/core/alert_tone.cpp
    src/core/live_pitch.cpp
    src/core/audio_devices.cpp
    src/core/audio_recorder.cpp
    src/app/output_folders.cpp
    src/core/subtitles.cpp
    src/core/playlist.cpp
    src/core/engine.cpp
    src/gui/main_window.cpp
    src/gui/dialogs.cpp
    src/gui/equalizer_dialog.cpp
    src/gui/sleep_timer_dialog.cpp
    src/gui/history_dialog.cpp
    src/gui/radio_dialog.cpp
    src/gui/radio_tracker_dialog.cpp
    src/gui/timeshift_dialog.cpp
    src/gui/main_window_capture.cpp
    src/gui/main_window_schedule.cpp
    src/gui/main_window_radio_extras.cpp
    src/gui/converter_dialog.cpp
    src/gui/editor_hotkeys.cpp
    src/gui/editor_player.cpp
    src/gui/media_editor_dialog.cpp
    src/gui/main_window_editor.cpp
    src/gui/main_window_updates.cpp
    src/gui/options_dialog.cpp
    src/gui/recorder_dialog.cpp
    src/gui/shortcut_strip.cpp
    src/gui/radio_window.cpp
    src/gui/theme.cpp
    src/gui/player_icons.cpp
    src/gui/button_icons.cpp
    src/accessibility/announcer.cpp
)

add_executable(UniversalMediaPlayer WIN32 ${UMP_SOURCES})
set_target_properties(UniversalMediaPlayer PROPERTIES OUTPUT_NAME "${UMP_EXE_NAME}")

target_include_directories(UniversalMediaPlayer PRIVATE src ${FFMPEG_INCLUDE_DIRS} ${SIGNALSMITH_STRETCH_INCLUDE})
target_link_directories(UniversalMediaPlayer PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_compile_definitions(UniversalMediaPlayer PRIVATE UMP_VERSION="${PROJECT_VERSION}")

target_link_libraries(UniversalMediaPlayer PRIVATE
    wx::core wx::base wx::html wx::adv wx::aui wx::propgrid wx::richtext wx::xml
    nlohmann_json::nlohmann_json
    ${FFMPEG_LIBRARIES}
    portaudio_static
    ws2_32 winhttp bcrypt shell32 ole32 oleaut32 uuid winmm
)

if(UMP_HAVE_VLC)
    # libvlc.dll يُحمَّل عند أول استعمال من مجلد vlc-<arch>، لا من مجلد البرنامج:
    # هكذا تجتمع نسختا 64 و32 بت في مجلد bin واحد.
    target_link_libraries(UniversalMediaPlayer PRIVATE vlc delayimp)
    target_link_options(UniversalMediaPlayer PRIVATE /DELAYLOAD:libvlc.dll)
    target_compile_definitions(UniversalMediaPlayer PRIVATE UMP_HAVE_VLC=1)
else()
    target_compile_definitions(UniversalMediaPlayer PRIVATE UMP_HAVE_VLC=0)
endif()

# أيقونة وموارد ويندوز
if(WIN32)
    target_sources(UniversalMediaPlayer PRIVATE resources/app.rc)
endif()

# ---------------------------------------------------------------------------
# نسخ وقت التشغيل بجانب البرنامج (حتى يعمل exe من مجلد البناء)
# ---------------------------------------------------------------------------
set(UMP_OUTPUT_DIR "$<TARGET_FILE_DIR:UniversalMediaPlayer>")

if(UMP_HAVE_VLC)
    add_custom_command(TARGET UniversalMediaPlayer POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different
            "${VLC_RUNTIME_DIR}" "${UMP_OUTPUT_DIR}/vlc-${UMP_ARCH}"
        COMMENT "نسخ VLC (${UMP_ARCH}) بجانب البرنامج"
    )
endif()

add_custom_command(TARGET UniversalMediaPlayer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/resources/${UMP_NVDA_DLL}" "${UMP_OUTPUT_DIR}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${UMP_OUTPUT_DIR}/resources"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/resources/background.jpg" "${UMP_OUTPUT_DIR}/resources"
    COMMENT "نسخ مكتبة NVDA وصورة الخلفية بجانب البرنامج"
)

# ---------------------------------------------------------------------------
# الاختبارات
# ---------------------------------------------------------------------------
option(UMP_BUILD_TESTS "Build unit tests" OFF)
if(UMP_BUILD_TESTS AND EXISTS "${CMAKE_SOURCE_DIR}/tests/CMakeLists.txt")
    enable_testing()
    add_subdirectory(tests)
endif()

# ---------------------------------------------------------------------------
# التثبيت: build.bat يثبّت النسختين في مجلد bin
#   bin/UniversalMediaPlayer-x64.exe        bin/vlc-x64/
#   bin/UniversalMediaPlayer-win7-x86.exe   bin/vlc-x86/
#   bin/nvdaControllerClient64.dll           bin/nvdaControllerClient32.dll
# ---------------------------------------------------------------------------
install(TARGETS UniversalMediaPlayer RUNTIME DESTINATION .)
if(UMP_HAVE_VLC)
    set(_ump_vlc_excludes)
    foreach(_plugin IN LISTS UMP_VLC_UNUSED_PLUGINS)
        list(APPEND _ump_vlc_excludes REGEX "/plugins/${_plugin}(/|$)" EXCLUDE)
    endforeach()
    install(DIRECTORY "${VLC_RUNTIME_DIR}/" DESTINATION "vlc-${UMP_ARCH}" ${_ump_vlc_excludes})
endif()
install(FILES "${CMAKE_SOURCE_DIR}/resources/${UMP_NVDA_DLL}" DESTINATION .)
# خلفية مساحة الصوت (مشتركة بين النسختين)
install(FILES "${CMAKE_SOURCE_DIR}/resources/background.jpg" DESTINATION resources)

# ---------------------------------------------------------------------------
# اختبار قلب محرر الوسائط (لا يُبنى مع البرنامج؛ cmake --build ... --target editor_core_test)
# ---------------------------------------------------------------------------
add_executable(editor_core_test EXCLUDE_FROM_ALL
    tests/editor_core_test.cpp
    src/app/paths.cpp src/app/logging.cpp src/app/i18n.cpp
    src/core/media_analysis.cpp src/core/subtitles.cpp src/core/audio_dsp.cpp src/core/media_formats.cpp
    src/core/arabic_text.cpp src/core/media_editor.cpp src/core/time_input.cpp src/core/chapters.cpp
    src/core/converter.cpp src/core/media_probe.cpp src/core/formats.cpp
)
target_include_directories(editor_core_test PRIVATE src ${FFMPEG_INCLUDE_DIRS} ${SIGNALSMITH_STRETCH_INCLUDE})
target_link_directories(editor_core_test PRIVATE ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(editor_core_test PRIVATE ${FFMPEG_LIBRARIES} ws2_32 bcrypt shell32 ole32 oleaut32 uuid winmm)
