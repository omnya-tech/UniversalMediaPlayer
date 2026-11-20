#pragma once

#include <array>
#include <string>
#include <vector>

// منطق المعادل كما في core/equalizer.py: أسماء الأنماط بترتيبها في libvlc،
// وحدود القيم، والتنقل بين الأنماط. النمط نص: "off"، أو مفتاح نمط جاهز،
// أو "custom" لقيم المستخدم المحفوظة.
namespace ump::equalizer {

// نفس ترتيب libvlc_audio_equalizer_get_preset_name بالظبط: الرقم هو ما
// يُرسل لـ libvlc.
inline constexpr std::array<const char*, 18> kPresetKeys = {
    "flat",      "classical", "club",  "dance",  "full_bass", "full_bass_treble",
    "full_treble", "headphones", "large_hall", "live", "party", "pop",
    "reggae",    "rock",      "ska",   "soft",   "soft_rock", "techno",
};

inline constexpr const char* kModeOff = "off";
inline constexpr const char* kModeCustom = "custom";

// ترددات نطاقات libvlc العشرة بالهرتز.
inline constexpr std::array<double, 10> kBandFrequencies = {31.25, 62.5, 125, 250, 500,
                                                            1000,  2000, 4000, 8000, 16000};
inline constexpr int kBandCount = 10;
inline constexpr double kMinGainDb = -20.0;
inline constexpr double kMaxGainDb = 20.0;

// كل الأنماط بترتيب التنقل: مطفي، ثم الجاهزة، ثم المخصص.
std::vector<std::string> allModes(bool hasCustom);
bool isValidMode(const std::string& mode);
// رقم النمط الجاهز في libvlc، أو -1.
int presetIndex(const std::string& mode);
double clampGain(double value);
// النمط التالي (step=1) أو السابق (-1) مع الالتفاف. «مخصص» يدخل الدورة
// فقط إن حفظ المستخدم قيمًا فعلًا.
std::string cycleMode(const std::string& current, int step, bool hasCustom);
// 31.25 -> "31"، و1000 -> "1k"، و16000 -> "16k".
std::string formatFrequency(double hz);

}  // namespace ump::equalizer
