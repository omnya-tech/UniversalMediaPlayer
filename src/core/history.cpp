#include "core/history.h"

#include <windows.h>

#include <fstream>

#include <nlohmann/json.hpp>

#include "app/logging.h"

namespace ump {
namespace {

constexpr std::size_t kMaxEntries = 300;     // MAX_ENTRIES
constexpr double kMergeSeconds = 3600.0;      // MERGE_SECONDS

}  // namespace

ListeningHistory::ListeningHistory(std::filesystem::path path) : path_(std::move(path)) {
    std::ifstream in(path_, std::ios::binary);
    if (!in) {
        return;
    }
    try {
        const auto data = nlohmann::json::parse(in, nullptr, true, true);
        const auto list = data.find("entries");
        if (list == data.end() || !list->is_array()) {
            return;
        }
        for (const auto& item : *list) {
            if (!item.is_object() || !item.contains("path") || !item["path"].is_string()) {
                continue;
            }
            HistoryEntry entry;
            entry.path = item["path"].get<std::string>();
            if (entry.path.empty()) {
                continue;
            }
            entry.title = item.value("title", std::string());
            entry.stream = item.value("stream", false);
            entry.when = item.value("when", 0.0);
            entry.position = item.value("position", 0.0);
            entry.duration = item.value("duration", 0.0);
            entries_.push_back(std::move(entry));
        }
    } catch (const std::exception& error) {
        logging::warning(std::string("تعذّرت قراءة سجل الاستماع: ") + error.what());
    }
}

bool ListeningHistory::save() const {
    nlohmann::json list = nlohmann::json::array();
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& entry : entries_) {
            list.push_back({{"path", entry.path},
                            {"title", entry.title},
                            {"stream", entry.stream},
                            {"when", entry.when},
                            {"position", entry.position},
                            {"duration", entry.duration}});
        }
    }
    const nlohmann::json data = {{"entries", list}};
    std::error_code error;
    std::filesystem::create_directories(path_.parent_path(), error);
    auto temp = path_;
    temp += L".tmp";
    {
        std::ofstream out(temp, std::ios::binary | std::ios::trunc);
        out << data.dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        if (!out.good()) {
            return false;
        }
    }
    return MoveFileExW(temp.c_str(), path_.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

void ListeningHistory::recordOpen(const std::string& path, const std::string& title, bool stream,
                                  double now) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!entries_.empty() && entries_.back().path == path &&
        now - entries_.back().when < kMergeSeconds) {
        entries_.back().when = now;
        if (!title.empty()) {
            entries_.back().title = title;
        }
        return;
    }
    entries_.push_back({path, title.empty() ? path : title, stream, now, 0.0, 0.0});
    if (entries_.size() > kMaxEntries) {
        entries_.erase(entries_.begin(), entries_.begin() + (entries_.size() - kMaxEntries));
    }
}

void ListeningHistory::updatePosition(const std::string& path, double position, double duration) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto it = entries_.rbegin(); it != entries_.rend(); ++it) {
        if (it->path == path) {
            it->position = position;
            it->duration = duration > 0 ? duration : 0.0;
            return;
        }
    }
}

std::vector<HistoryEntry> ListeningHistory::newestFirst() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return {entries_.rbegin(), entries_.rend()};
}

void ListeningHistory::removeNewest(std::size_t index) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (index < entries_.size()) {
        entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(entries_.size() - 1 - index));
    }
}

void ListeningHistory::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    entries_.clear();
}

}  // namespace ump
