#include "gui/player_icons.h"

#include <wx/brush.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/pen.h>
#include <wx/settings.h>

#include <algorithm>
#include <cstring>
#include <functional>
#include <memory>

namespace player_icons {
namespace {

using Painter = std::function<void(wxGraphicsContext&, double side)>;

// سطح شفاف بحجم مضروب في معامل العرض، يُرسم عليه بلون واحد.
wxBitmap draw(int size, double scale, const wxColour& requested, const Painter& painter) {
    const wxColour colour =
        requested.IsOk() ? requested : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
    const int side = std::max(1, static_cast<int>(size * scale));
    wxImage image(side, side);
    image.InitAlpha();
    std::memset(image.GetAlpha(), 0, static_cast<std::size_t>(side) * side);
    {
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(image));
        if (gc) {
            gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
            gc->SetBrush(wxBrush(colour));
            gc->SetPen(wxPen(colour, 1));
            painter(*gc, side);
        }
    }  // حذف السياق ينقل الرسم إلى الصورة
    return wxBitmap(image);
}

void triangle(wxGraphicsContext& gc, double x, double y, double width, double height,
              bool pointingRight) {
    wxGraphicsPath path = gc.CreatePath();
    if (pointingRight) {
        path.MoveToPoint(x, y);
        path.AddLineToPoint(x + width, y + height / 2);
        path.AddLineToPoint(x, y + height);
    } else {
        path.MoveToPoint(x + width, y);
        path.AddLineToPoint(x, y + height / 2);
        path.AddLineToPoint(x + width, y + height);
    }
    path.CloseSubpath();
    gc.FillPath(path);
}

wxBitmap doubleTriangle(int size, double scale, const wxColour& colour, bool pointingRight,
                        bool withBar) {
    return draw(size, scale, colour, [=](wxGraphicsContext& gc, double side) {
        const double top = side * 0.18;
        const double height = side * 0.64;
        const double width = side * 0.3;
        const double gap = side * 0.04;
        const double barWidth = side * 0.1;
        double left = side * 0.16;
        if (withBar) {
            // السابق والتالي: مثلثان وعمود عند طرف الاتجاه.
            if (pointingRight) {
                left = side * 0.1;
                gc.DrawRectangle(side * 0.8, top, barWidth, height);
            } else {
                left = side * 0.2;
                gc.DrawRectangle(side * 0.1, top, barWidth, height);
            }
        }
        triangle(gc, left, top, width, height, pointingRight);
        triangle(gc, left + width + gap, top, width, height, pointingRight);
    });
}

}  // namespace

wxBitmap play(int size, double scale, const wxColour& colour) {
    return draw(size, scale, colour, [](wxGraphicsContext& gc, double side) {
        triangle(gc, side * 0.24, side * 0.14, side * 0.56, side * 0.72, true);
    });
}

wxBitmap pause(int size, double scale, const wxColour& colour) {
    return draw(size, scale, colour, [](wxGraphicsContext& gc, double side) {
        const double bar = side * 0.2;
        gc.DrawRectangle(side * 0.22, side * 0.14, bar, side * 0.72);
        gc.DrawRectangle(side * 0.58, side * 0.14, bar, side * 0.72);
    });
}

wxBitmap stop(int size, double scale, const wxColour& colour) {
    return draw(size, scale, colour, [](wxGraphicsContext& gc, double side) {
        gc.DrawRectangle(side * 0.22, side * 0.22, side * 0.56, side * 0.56);
    });
}

wxBitmap rewind(int size, double scale, const wxColour& colour) {
    return doubleTriangle(size, scale, colour, false, false);
}

wxBitmap forward(int size, double scale, const wxColour& colour) {
    return doubleTriangle(size, scale, colour, true, false);
}

wxBitmap previous(int size, double scale, const wxColour& colour) {
    return doubleTriangle(size, scale, colour, false, true);
}

wxBitmap next(int size, double scale, const wxColour& colour) {
    return doubleTriangle(size, scale, colour, true, true);
}

}  // namespace player_icons
