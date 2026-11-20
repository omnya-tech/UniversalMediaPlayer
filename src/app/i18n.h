#pragma once

#include <string>
#include <unordered_map>

namespace ump {

class I18n {
public:
    explicit I18n(std::string language = "ar");

    const std::string& language() const { return language_; }
    void setLanguage(const std::string& language);

    // نص UTF-8 بالمفتاح. المفتاح غير الموجود يُرجع كما هو، فيظهر النقص
    // في السجل بدل أن يختفي.
    std::string t(const std::string& key) const;

    // استبدال {name} بقيمته. القيم UTF-8 أيضًا.
    std::string format(const std::string& key,
                       const std::unordered_map<std::string, std::string>& values) const;

    // تمييز العدد كما في i18n/plural.py: يختار من key_zero/_one/_two/_few/
    // _many/_other حسب فئة العدد في العربية، وإلا _other.
    std::string countPhrase(const std::string& keyBase, long long count) const;

    bool isRightToLeft() const { return language_ == "ar"; }

private:
    std::string language_;
};

}  // namespace ump
