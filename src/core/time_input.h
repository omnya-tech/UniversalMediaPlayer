#pragma once

#include <optional>
#include <string>

// الوقت كما يكتبه المستخدم (core/time_input.py): 90 و1:30 و1:02:03 و1:30.5،
// بالأرقام العربية أو اللاتينية.
namespace ump::time_input {

// بلا قيمة لو المكتوب ليس وقتًا صالحًا.
std::optional<double> parse(const std::string& text);
// 1:30 أو 1:02:03
std::string formatForInput(double seconds);
// مثلها مع عُشر الثانية إن وُجد (1:30.5)، للقص.
std::string formatPrecise(double seconds);

}  // namespace ump::time_input
