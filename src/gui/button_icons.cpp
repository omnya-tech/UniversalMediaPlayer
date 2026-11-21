#include "gui/button_icons.h"

#include <wx/brush.h>
#include <wx/graphics.h>
#include <wx/image.h>
#include <wx/pen.h>
#include <wx/settings.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "gui/player_icons.h"

namespace button_icons {
namespace {

constexpr int kIconSize = 16;
constexpr double kPi = 3.14159265358979323846;

using Point = std::pair<double, double>;
using Shape = std::function<void(wxGraphicsContext&, double)>;

void line(wxGraphicsContext& gc, std::initializer_list<Point> points) {
    wxGraphicsPath path = gc.CreatePath();
    bool first = true;
    for (const auto& [x, y] : points) {
        if (first) {
            path.MoveToPoint(x, y);
            first = false;
        } else {
            path.AddLineToPoint(x, y);
        }
    }
    gc.StrokePath(path);
}

void polygon(wxGraphicsContext& gc, const std::vector<Point>& points) {
    wxGraphicsPath path = gc.CreatePath();
    path.MoveToPoint(points[0].first, points[0].second);
    for (std::size_t i = 1; i < points.size(); ++i) {
        path.AddLineToPoint(points[i].first, points[i].second);
    }
    path.CloseSubpath();
    gc.FillPath(path);
}

void arrow(wxGraphicsContext& gc, double s, bool up) {
    if (up) {
        polygon(gc, {{s * 0.5, s * 0.12}, {s * 0.85, s * 0.5}, {s * 0.15, s * 0.5}});
        line(gc, {{s * 0.5, s * 0.45}, {s * 0.5, s * 0.88}});
    } else {
        polygon(gc, {{s * 0.5, s * 0.88}, {s * 0.85, s * 0.5}, {s * 0.15, s * 0.5}});
        line(gc, {{s * 0.5, s * 0.12}, {s * 0.5, s * 0.55}});
    }
}

const std::map<std::string, Shape>& shapes() {
    static const std::map<std::string, Shape> table = [] {
        std::map<std::string, Shape> map;
        map["add"] = [](wxGraphicsContext& gc, double s) {
            line(gc, {{s * 0.5, s * 0.18}, {s * 0.5, s * 0.82}});
            line(gc, {{s * 0.18, s * 0.5}, {s * 0.82, s * 0.5}});
        };
        map["remove"] = [](wxGraphicsContext& gc, double s) { line(gc, {{s * 0.18, s * 0.5}, {s * 0.82, s * 0.5}}); };
        map["delete"] = [](wxGraphicsContext& gc, double s) {
            line(gc, {{s * 0.15, s * 0.25}, {s * 0.85, s * 0.25}});
            line(gc, {{s * 0.38, s * 0.25}, {s * 0.42, s * 0.12}, {s * 0.58, s * 0.12}, {s * 0.62, s * 0.25}});
            line(gc, {{s * 0.25, s * 0.3}, {s * 0.3, s * 0.88}, {s * 0.7, s * 0.88}, {s * 0.75, s * 0.3}});
        };
        map["favorite"] = [](wxGraphicsContext& gc, double s) {
            std::vector<Point> points;
            for (int index = 0; index < 10; ++index) {
                const double radius = s * (index % 2 == 0 ? 0.45 : 0.19);
                const double angle = -kPi / 2 + index * kPi / 5;
                points.emplace_back(s * 0.5 + radius * std::cos(angle), s * 0.53 + radius * std::sin(angle));
            }
            polygon(gc, points);
        };
        map["record"] = [](wxGraphicsContext& gc, double s) { gc.DrawEllipse(s * 0.2, s * 0.2, s * 0.6, s * 0.6); };
        map["up"] = [](wxGraphicsContext& gc, double s) { arrow(gc, s, true); };
        map["down"] = [](wxGraphicsContext& gc, double s) { arrow(gc, s, false); };
        map["download"] = [](wxGraphicsContext& gc, double s) {
            line(gc, {{s * 0.5, s * 0.1}, {s * 0.5, s * 0.55}});
            polygon(gc, {{s * 0.5, s * 0.72}, {s * 0.78, s * 0.42}, {s * 0.22, s * 0.42}});
            line(gc, {{s * 0.15, s * 0.88}, {s * 0.85, s * 0.88}});
        };
        map["folder"] = [](wxGraphicsContext& gc, double s) {
            polygon(gc, {{s * 0.1, s * 0.25}, {s * 0.4, s * 0.25}, {s * 0.48, s * 0.35}, {s * 0.9, s * 0.35},
                         {s * 0.9, s * 0.82}, {s * 0.1, s * 0.82}});
        };
        map["open"] = map["folder"];
        map["save"] = [](wxGraphicsContext& gc, double s) {
            line(gc, {{s * 0.15, s * 0.15}, {s * 0.72, s * 0.15}, {s * 0.85, s * 0.28}, {s * 0.85, s * 0.85},
                      {s * 0.15, s * 0.85}, {s * 0.15, s * 0.15}});
            gc.DrawRectangle(s * 0.3, s * 0.15, s * 0.36, s * 0.22);
            gc.DrawRectangle(s * 0.3, s * 0.55, s * 0.4, s * 0.3);
        };
        map["link"] = [](wxGraphicsContext& gc, double s) {
            gc.SetBrush(*wxTRANSPARENT_BRUSH);
            gc.DrawRoundedRectangle(s * 0.08, s * 0.36, s * 0.5, s * 0.28, s * 0.14);
            gc.DrawRoundedRectangle(s * 0.42, s * 0.36, s * 0.5, s * 0.28, s * 0.14);
        };
        map["refresh"] = [](wxGraphicsContext& gc, double s) {
            wxGraphicsPath path = gc.CreatePath();
            const double start = -60 * kPi / 180;
            path.AddArc(s * 0.5, s * 0.5, s * 0.32, start, 240 * kPi / 180, true);
            gc.StrokePath(path);
            const double tx = s * 0.5 + s * 0.32 * std::cos(start);
            const double ty = s * 0.5 + s * 0.32 * std::sin(start);
            polygon(gc, {{tx + s * 0.14, ty - s * 0.04}, {tx - s * 0.04, ty - s * 0.12}, {tx + s * 0.02, ty + s * 0.12}});
        };
        map["search"] = [](wxGraphicsContext& gc, double s) {
            gc.SetBrush(*wxTRANSPARENT_BRUSH);
            gc.DrawEllipse(s * 0.14, s * 0.14, s * 0.48, s * 0.48);
            line(gc, {{s * 0.55, s * 0.55}, {s * 0.86, s * 0.86}});
        };
        map["clock"] = [](wxGraphicsContext& gc, double s) {
            gc.SetBrush(*wxTRANSPARENT_BRUSH);
            gc.DrawEllipse(s * 0.12, s * 0.12, s * 0.76, s * 0.76);
            line(gc, {{s * 0.5, s * 0.26}, {s * 0.5, s * 0.5}, {s * 0.68, s * 0.6}});
        };
        map["clear"] = [](wxGraphicsContext& gc, double s) {
            line(gc, {{s * 0.22, s * 0.22}, {s * 0.78, s * 0.78}});
            line(gc, {{s * 0.78, s * 0.22}, {s * 0.22, s * 0.78}});
        };
        map["list"] = [](wxGraphicsContext& gc, double s) {
            for (const double y : {0.25, 0.5, 0.75}) {
                gc.DrawRectangle(s * 0.12, s * y - s * 0.05, s * 0.1, s * 0.1);
                line(gc, {{s * 0.32, s * y}, {s * 0.88, s * y}});
            }
        };
        return map;
    }();
    return table;
}

wxColour textColour(wxButton* button) {
    const wxColour colour = button->GetForegroundColour();
    return colour.IsOk() ? colour : wxSystemSettings::GetColour(wxSYS_COLOUR_BTNTEXT);
}

}  // namespace

wxBitmap icon(wxButton* button, const std::string& kind) {
    const double scale = button->GetContentScaleFactor() > 0 ? button->GetContentScaleFactor() : 1.0;
    const wxColour colour = textColour(button);
    // مثلث التشغيل ومربع الإيقاف وعمودا الإيقاف المؤقت من أيقونات المشغّل نفسها
    if (kind == "play") {
        return player_icons::play(kIconSize, scale, colour);
    }
    if (kind == "stop") {
        return player_icons::stop(kIconSize, scale, colour);
    }
    if (kind == "pause") {
        return player_icons::pause(kIconSize, scale, colour);
    }
    const auto found = shapes().find(kind);
    const int side = std::max(1, static_cast<int>(kIconSize * scale));
    wxImage image(side, side);
    image.InitAlpha();
    std::memset(image.GetAlpha(), 0, static_cast<std::size_t>(side) * side);
    {
        std::unique_ptr<wxGraphicsContext> gc(wxGraphicsContext::Create(image));
        if (gc && found != shapes().end()) {
            gc->SetAntialiasMode(wxANTIALIAS_DEFAULT);
            gc->SetBrush(wxBrush(colour));
            gc->SetPen(wxPen(colour, std::max(1, static_cast<int>(side / 9))));
            found->second(*gc, side);
        }
    }
    return wxBitmap(image);
}

void setIcon(wxButton* button, const std::string& kind, bool resize) {
    if (!button) {
        return;
    }
    button->SetBitmap(icon(button, kind));
    button->SetBitmapMargins(4, 0);
    if (resize) {
        // الحجم يتسع للأيقونة مع النص
        button->SetInitialSize();
    }
}

void decorate(std::initializer_list<std::pair<wxButton*, const char*>> pairs) {
    for (const auto& [button, kind] : pairs) {
        setIcon(button, kind);
    }
}

}  // namespace button_icons
