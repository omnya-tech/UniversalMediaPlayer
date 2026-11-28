#include "gui/radio_dialog.h"

#include <algorithm>

#include "core/arabic_text.h"
#include "core/radio_query.h"

namespace {

wxString wxU8(const std::string& text) { return wxString::FromUTF8(text.c_str()); }
std::string toU8(const wxString& text) { return std::string(text.utf8_str()); }

}  // namespace

std::string stationLabel(const ump::I18n& i18n, const ump::RadioStation& station, bool showCountry) {
    std::vector<std::string> details{station.name};
    if (showCountry && !station.countrycode.empty()) {
        details.push_back(ump::countryName(station.countrycode, i18n.language(), station.country));
    }
    std::vector<std::string> quality;
    if (!station.codec.empty()) {
        quality.push_back(station.codec);
    }
    if (station.bitrate) {
        quality.push_back(i18n.format("radio_bitrate", {{"bitrate", std::to_string(station.bitrate)}}));
    }
    if (!quality.empty()) {
        details.push_back(ump::arabic::join(quality));
    }
    if (!station.ok) {
        details.push_back(i18n.t("radio_not_working"));
    }
    return ump::arabic::join(details, i18n.t("list_separator"));
}
