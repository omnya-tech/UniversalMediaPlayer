#pragma once

#include <wx/choice.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <string>
#include <vector>

// قائمة اختيار لقيم رقمية بدل خانة الأرقام (gui/value_choice.py): قارئ الشاشة
// لا يقرأ كل خطوة. قيمة ليست في القائمة تُضاف في مكانها ولا تضيع.
class ValueChoice : public wxChoice {
public:
    using Formatter = std::function<wxString(double)>;

    ValueChoice(wxWindow* parent, std::vector<double> values, double initial, Formatter formatter = {})
        : wxChoice(parent, wxID_ANY), values_(std::move(values)), formatter_(std::move(formatter)) {
        if (!formatter_) {
            formatter_ = [](double value) { return formatNumber(value); };
        }
        std::sort(values_.begin(), values_.end());
        values_.erase(std::unique(values_.begin(), values_.end()), values_.end());
        for (const double value : values_) {
            Append(formatter_(value));
        }
        SetValue(initial);
    }

    double GetValue() const {
        const int index = GetSelection();
        return values_.empty() ? 0 : values_[static_cast<std::size_t>(index >= 0 ? index : 0)];
    }

    void SetValue(double value) {
        auto it = std::find(values_.begin(), values_.end(), value);
        if (it == values_.end()) {
            it = values_.insert(std::upper_bound(values_.begin(), values_.end(), value), value);
            Insert(formatter_(value), static_cast<unsigned>(it - values_.begin()));
        }
        SetSelection(static_cast<int>(it - values_.begin()));
    }

    // 23.976 تبقى كما هي، و30.0 تُعرض 30.
    static wxString formatNumber(double value) {
        char text[32] = {};
        std::snprintf(text, sizeof(text), "%g", value);
        return wxString::FromUTF8(text);
    }

private:
    std::vector<double> values_;
    Formatter formatter_;
};
