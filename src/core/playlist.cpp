#include "core/playlist.h"

#include <algorithm>
#include <cctype>

#include "app/paths.h"
#include "core/formats.h"

namespace ump {
namespace {

std::string lowerAscii(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

bool sameEntry(const std::string& a, const std::string& b) {
    if (formats::isStreamUrl(a) || formats::isStreamUrl(b)) {
        return a == b;
    }
    std::error_code errorA;
    std::error_code errorB;
    const auto pathA = std::filesystem::weakly_canonical(paths::pathFromUtf8(a), errorA);
    const auto pathB = std::filesystem::weakly_canonical(paths::pathFromUtf8(b), errorB);
    if (!errorA && !errorB) {
        return lowerAscii(paths::pathToUtf8(pathA)) == lowerAscii(paths::pathToUtf8(pathB));
    }
    return lowerAscii(a) == lowerAscii(b);
}

bool playableEntry(const std::string& entry) {
    if (formats::isStreamUrl(entry)) {
        return true;
    }
    if (!formats::isMediaFile(entry)) {
        return false;
    }
    return true;
}

}  // namespace

void Playlist::clear() {
    entries_.clear();
    currentIndex_ = -1;
}

std::string Playlist::current() const { return at(currentIndex_); }

void Playlist::loadSingle(const std::string& entry) {
    entries_.clear();
    if (!entry.empty()) {
        entries_.push_back(entry);
        currentIndex_ = 0;
    } else {
        currentIndex_ = -1;
    }
}

bool Playlist::loadFolderOf(const std::string& filePath) {
    if (filePath.empty()) {
        clear();
        return false;
    }
    const auto folder = paths::pathFromUtf8(filePath).parent_path();
    std::vector<std::string> files = formats::listMediaInFolder(folder);
    if (files.empty()) {
        loadSingle(filePath);
        return true;
    }
    auto position = std::find_if(files.begin(), files.end(),
                                 [&](const std::string& item) { return sameEntry(item, filePath); });
    if (position == files.end()) {
        loadSingle(filePath);
        return true;
    }
    entries_ = std::move(files);
    currentIndex_ = static_cast<int>(std::distance(entries_.begin(), position));
    return true;
}

bool Playlist::setEntries(const std::vector<std::string>& entries,
                          const std::string& initialPath) {
    entries_.clear();
    currentIndex_ = -1;
    for (const auto& entry : entries) {
        if (playableEntry(entry)) {
            entries_.push_back(entry);
        }
    }
    if (entries_.empty()) {
        return false;
    }
    currentIndex_ = 0;
    if (!initialPath.empty()) {
        const int found = indexOf(initialPath);
        if (found >= 0) {
            currentIndex_ = found;
        }
    }
    return true;
}

std::size_t Playlist::add(const std::vector<std::string>& entries) {
    std::size_t added = 0;
    for (const auto& entry : entries) {
        if (playableEntry(entry)) {
            entries_.push_back(entry);
            ++added;
        }
    }
    if (currentIndex_ < 0 && !entries_.empty()) {
        currentIndex_ = 0;
    }
    return added;
}

bool Playlist::moveTo(int index) {
    if (index < 0 || index >= static_cast<int>(entries_.size())) {
        return false;
    }
    currentIndex_ = index;
    return true;
}

bool Playlist::hasNext() const {
    return !entries_.empty() && currentIndex_ >= -1 &&
           currentIndex_ < static_cast<int>(entries_.size()) - 1;
}

bool Playlist::hasPrevious() const { return currentIndex_ > 0; }

bool Playlist::next() {
    if (!hasNext()) {
        return false;
    }
    ++currentIndex_;
    return true;
}

bool Playlist::previous() {
    if (!hasPrevious()) {
        return false;
    }
    --currentIndex_;
    return true;
}

int Playlist::indexOf(const std::string& entry) const {
    for (std::size_t i = 0; i < entries_.size(); ++i) {
        if (sameEntry(entries_[i], entry)) {
            return static_cast<int>(i);
        }
    }
    return -1;
}

std::string Playlist::at(int index) const {
    if (index < 0 || index >= static_cast<int>(entries_.size())) {
        return {};
    }
    return entries_[static_cast<std::size_t>(index)];
}

bool Playlist::removeCurrent() {
    if (currentIndex_ < 0 || currentIndex_ >= static_cast<int>(entries_.size())) {
        return false;
    }
    entries_.erase(entries_.begin() + currentIndex_);
    if (entries_.empty()) {
        currentIndex_ = -1;
    } else if (currentIndex_ >= static_cast<int>(entries_.size())) {
        currentIndex_ = static_cast<int>(entries_.size()) - 1;
    }
    return true;
}

bool Playlist::removeAt(int index) {
    if (index < 0 || index >= static_cast<int>(entries_.size())) {
        return false;
    }
    entries_.erase(entries_.begin() + index);
    if (entries_.empty()) {
        currentIndex_ = -1;
    } else if (index < currentIndex_) {
        --currentIndex_;
    } else if (index == currentIndex_) {
        if (currentIndex_ >= static_cast<int>(entries_.size())) {
            currentIndex_ = static_cast<int>(entries_.size()) - 1;
        }
    }
    return true;
}

int Playlist::move(int index, int step) {
    const int count = static_cast<int>(entries_.size());
    const int target = index + step;
    if (index < 0 || index >= count || target < 0 || target >= count) {
        return -1;
    }
    std::swap(entries_[static_cast<std::size_t>(index)], entries_[static_cast<std::size_t>(target)]);
    // المؤشر يتبع العنصر الحالي نفسه، لا مكانه.
    if (currentIndex_ == index) {
        currentIndex_ = target;
    } else if (currentIndex_ == target) {
        currentIndex_ = index;
    }
    return target;
}

}  // namespace ump
