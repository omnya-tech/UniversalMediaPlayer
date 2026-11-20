#pragma once

#include <set>
#include <string>
#include <vector>

#include "core/radio_library.h"

// رابط واحد ثابت لكل إذاعة بدل زحمة النسخ (core/radio_links.py).
namespace ump::radio_links {

// المضيف من الرابط بحروف صغيرة، أو "".
std::string urlHost(const std::string& url);

// الرابط الدائم لخدمات البث المعروفة (zeno وradiojar)، وإلا الرابط كما هو.
std::string permanentUrl(const std::string& url);

// الإذاعة نفسها: البلد ثم الاسم بلا الجودة والصيغة.
std::string groupKey(const RadioStation& station);

double stability(const RadioStation& station, double now);

// نسخة واحدة لكل إذاعة بترتيب أول ظهور لها. keep: معرّفات تبقى هي الممثلة.
// prefer: «stable» الأثبت رابطًا، أو «quality» الأعلى جودة.
std::vector<RadioStation> collapse(const std::vector<RadioStation>& stations,
                                   const std::set<std::string>& keep = {},
                                   const std::string& prefer = "stable");

}  // namespace ump::radio_links
