#pragma once

#include <wx/wx.h>

#include <vector>

// الاختصارات مرسومة للمبصر: لا نص فيها يصل إليه قارئ الشاشة، ولا تأخذ التركيز.
class ShortcutStrip : public wxWindow {
public:
    explicit ShortcutStrip(wxWindow* parent);
    void setLines(const std::vector<wxString>& lines);
    bool AcceptsFocus() const override { return false; }
    bool AcceptsFocusFromKeyboard() const override { return false; }

private:
    void onPaint(wxPaintEvent& event);
    std::vector<wxString> lines_;
};
