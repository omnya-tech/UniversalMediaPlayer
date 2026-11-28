#include "gui/shortcut_strip.h"

#include <wx/dcbuffer.h>

#include <algorithm>

// ===================================================================== الاختصارات المرسومة

ShortcutStrip::ShortcutStrip(wxWindow* parent)
    : wxWindow(parent, wxID_ANY, wxDefaultPosition, wxDefaultSize, wxBORDER_NONE) {
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, 22));
    Bind(wxEVT_PAINT, &ShortcutStrip::onPaint, this);
}

void ShortcutStrip::setLines(const std::vector<wxString>& lines) {
    if (lines == lines_) {
        return;
    }
    lines_ = lines;
    SetMinSize(wxSize(-1, 6 + 18 * static_cast<int>(std::max<std::size_t>(1, lines_.size()))));
    GetParent()->Layout();
    Refresh();
}

void ShortcutStrip::onPaint(wxPaintEvent&) {
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(GetParent()->GetBackgroundColour()));
    dc.Clear();
    dc.SetFont(wxFont(9, wxFONTFAMILY_DEFAULT, wxFONTSTYLE_NORMAL, wxFONTWEIGHT_NORMAL));
    // على خلفية فاتحة نص داكن، وعلى الداكنة فاتح
    const wxColour back = GetParent()->GetBackgroundColour();
    const int light = (back.Red() * 299 + back.Green() * 587 + back.Blue() * 114) / 1000;
    dc.SetTextForeground(light > 140 ? wxColour(70, 80, 95) : wxColour(176, 190, 210));
    const wxSize size = GetClientSize();
    int y = 3;
    for (const auto& line : lines_) {
        const wxSize extent = dc.GetTextExtent(line);
        dc.DrawText(line, (size.x - extent.x) / 2, y);
        y += 18;
    }
}
