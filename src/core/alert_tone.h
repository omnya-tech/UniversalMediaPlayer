#pragma once

#include <string>
#include <vector>

// نغمة تنبيه قصيرة على جهاز إخراج بعينه (سماعة الرأس مثلًا)، حتى لا يلتقطها
// المايكروفون ولا يُسجَّل صوتها مع صوت النظام.
namespace ump::alert_tone {

// أسماء أجهزة الإخراج كما يعرضها ويندوز.
std::vector<std::string> outputDevices();

enum class Kind {
    Loud,     // الصوت يقترب من التشوّه: نغمتان عاليتان
    Clipped,  // تشوّه فعلي: ثلاث نغمات سريعة
    Silent,   // لا يصل صوت: نغمة منخفضة طويلة
};

// تُعزف في الخلفية ولا تنتظر. device: الاسم من outputDevices()، وإن لم يوجد
// فلا شيء يُعزف (لا يُرجع إلى الجهاز الافتراضي، فقد يكون هو ما يُسجَّل).
void play(const std::string& device, Kind kind);

}  // namespace ump::alert_tone
