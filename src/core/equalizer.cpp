#include "core/equalizer.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace ump::equalizer {

std::vector<std::string> allModes(bool hasCustom) {
    std::vector<std::string> modes{kModeOff};
    for (const char* key : kPresetKeys) {
        modes.emplace_back(key);
    }
    if (hasCustom) {
        modes.emplace_back(kModeCustom);
    }
    return modes;
}

bool isValidMode(const std::string& mode) {
    const auto modes = allModes(true);
    return std::find(modes.begin(), modes.end(), mode) != modes.end();
}

int presetIndex(const std::string& mode) {
    for (std::size_t i = 0; i < kPresetKeys.size(); ++i) {
        if (mode == kPresetKeys[i]) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

double clampGain(double value) {
    if (std::isnan(value)) {
        return 0.0;
    }
    return std::clamp(value, kMinGainDb, kMaxGainDb);
}

std::string cycleMode(const std::string& current, int step, bool hasCustom) {
    const auto modes = allModes(hasCustom);
    const auto found = std::find(modes.begin(), modes.end(), current);
    const int count = static_cast<int>(modes.size());
    const int index = found == modes.end() ? 0 : static_cast<int>(found - modes.begin());
    return modes[static_cast<std::size_t>(((index + step) % count + count) % count)];
}

std::string formatFrequency(double hz) {
    char buffer[32] = {};
    if (hz >= 1000) {
        std::snprintf(buffer, sizeof(buffer), "%gk", hz / 1000.0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%d", static_cast<int>(hz));
    }
    return buffer;
}

}  // namespace ump::equalizer
