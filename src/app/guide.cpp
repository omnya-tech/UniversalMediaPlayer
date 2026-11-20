#include "app/guide.h"

#include <regex>
#include <string_view>
#include <vector>

#include <nlohmann/json.hpp>

#include "app/i18n.h"
#include "app/settings.h"
#include "app/shortcuts.h"

namespace ump::guide {
namespace {

constexpr const char* kGuidePieces[] = {
#include "app/guide_data.inc"
};

const nlohmann::json& data() {
    static const nlohmann::json parsed = [] {
        std::string text;
        for (const char* piece : kGuidePieces) {
            text += piece;
        }
        return nlohmann::json::parse(text);
    }();
    return parsed;
}

constexpr const char* kSeekKinds[] = {"normal", "ctrl", "shift", "alt", "ctrl_shift"};

std::string escape(const std::string& text) {
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&#x27;"; break;
            default: out.push_back(c);
        }
    }
    return out;
}

void replaceAll(std::string& text, const std::string& from, const std::string& to) {
    if (from.empty()) {
        return;
    }
    std::size_t pos = 0;
    while ((pos = text.find(from, pos)) != std::string::npos) {
        text.replace(pos, from.size(), to);
        pos += to.size();
    }
}

bool endsWith(const std::string& text, const std::string& suffix) {
    return text.size() >= suffix.size() &&
           text.compare(text.size() - suffix.size(), suffix.size(), suffix) == 0;
}

std::string lang(const I18n& i18n) { return i18n.language() == "ar" ? "ar" : "en"; }

// «دقيقة واحدة» أو «10 ثوانٍ» (_amount_text).
std::string amountText(const I18n& i18n, int seconds) {
    if (seconds >= 60 && seconds % 60 == 0) {
        return i18n.countPhrase("count_minutes", seconds / 60);
    }
    return i18n.countPhrase("count_seconds", seconds);
}

std::string seekLine(const std::string& language, const std::string& amount, const std::string& keys) {
    return language == "ar" ? "تقديم أو إرجاع " + amount + ": " + keys
                            : "Seek " + amount + ": " + keys;
}

// قائمة الاختصارات بأقسامها، بمقادير المستخدم وما غيّره من اختصارات.
std::vector<std::string> shortcutLines(const I18n& i18n, const Settings& settings) {
    const auto& d = data()[lang(i18n)];
    std::vector<std::string> lines;
    for (const auto& line : d["shortcuts"]) {
        std::string text = line.get<std::string>();
        for (const char* kind : kSeekKinds) {
            const std::string keys = d["seek_keys"][kind].get<std::string>();
            if (endsWith(text, ": " + keys)) {
                text = seekLine(lang(i18n), amountText(i18n, settings.seekStep(kind)), keys);
                break;
            }
        }
        lines.push_back(text);
    }
    // ما غيّره المستخدم من اختصارات: قسم في الآخر.
    std::vector<std::string> custom;
    for (const auto& shortcut : shortcuts::all()) {
        const std::string combo = settings.customShortcut(shortcut.id);
        if (combo.empty() || shortcut.fixed || combo == shortcut.defaultCombo) {
            continue;
        }
        std::string name = i18n.t(shortcut.labelKey);
        while (!name.empty() && (name.back() == '.' || name.back() == ' ' ||
                                 endsWith(name, "…"))) {
            name.erase(name.size() - (endsWith(name, "…") ? 3 : 1));
        }
        custom.push_back(i18n.format("guide_custom_shortcut",
                                     {{"command", name},
                                      {"keys", shortcuts::display(combo, i18n)},
                                      {"default", shortcuts::display(shortcut.defaultCombo, i18n)}}));
    }
    if (!custom.empty()) {
        lines.push_back("");
        lines.push_back("=== " + i18n.t("guide_custom_shortcuts_section") + " ===");
        lines.insert(lines.end(), custom.begin(), custom.end());
    }
    return lines;
}

std::string trimEquals(const std::string& line) {
    const auto first = line.find_first_not_of("= ");
    const auto last = line.find_last_not_of("= ");
    return first == std::string::npos ? std::string() : line.substr(first, last - first + 1);
}

std::string trim(const std::string& text) {
    const auto first = text.find_first_not_of(" \t");
    if (first == std::string::npos) {
        return {};
    }
    const auto last = text.find_last_not_of(" \t");
    return text.substr(first, last - first + 1);
}

bool hasArabic(const std::string& text) {
    // U+0600..U+06FF في UTF-8: البايت الأول 0xD8..0xDB
    for (unsigned char c : text) {
        if (c >= 0xD8 && c <= 0xDB) {
            return true;
        }
    }
    return false;
}

// خانة المفاتيح في جدول الاختصارات (_keys_html).
std::string keysHtml(const std::string& keys) {
    static const std::regex lowerWord(R"(\b[a-z]{3,}\b)");
    static const std::regex keyRun(R"([A-Za-z0-9][A-Za-z0-9 +./]*[A-Za-z0-9]|[A-Za-z0-9])");
    static const std::regex enKeyRun(
        R"((?:[A-Z][A-Za-z0-9]*|\d+)(?:\s*[+/]\s*(?:[A-Z][A-Za-z0-9]*|\d+)|\s+(?=[A-Z0-9])(?:[A-Z][A-Za-z0-9]*|\d+))*)");
    const bool arabic = hasArabic(keys);
    if (!arabic && !std::regex_search(keys, lowerWord)) {
        return "<kbd dir=\"ltr\">" + escape(keys) + "</kbd>";
    }
    std::string out;
    std::size_t last = 0;
    const std::regex& pattern = arabic ? keyRun : enKeyRun;
    for (auto it = std::sregex_iterator(keys.begin(), keys.end(), pattern); it != std::sregex_iterator();
         ++it) {
        const auto start = static_cast<std::size_t>(it->position());
        out += escape(keys.substr(last, start - last));
        out += "<kbd dir=\"ltr\">" + escape(it->str()) + "</kbd>";
        last = start + it->length();
    }
    out += escape(keys.substr(last));
    return std::string("<span class=\"mixed-keys\" dir=\"") + (arabic ? "rtl" : "ltr") + "\">" + out +
           "</span>";
}

std::string shortcutsHtml(const std::vector<std::string>& lines) {
    std::string html;
    bool open = false;
    for (const auto& line : lines) {
        if (line.empty()) {
            continue;
        }
        if (line.rfind("===", 0) == 0) {
            if (open) {
                html += "</ul>\n";
            }
            html += "<h3>" + escape(trimEquals(line)) + "</h3>\n<ul class=\"keys\">\n";
            open = true;
            continue;
        }
        if (!open) {
            html += "<ul class=\"keys\">\n";
            open = true;
        }
        const auto colon = line.find(':');
        if (colon != std::string::npos) {
            html += "<li><span>" + escape(trim(line.substr(0, colon))) + "</span> " +
                    keysHtml(trim(line.substr(colon + 1))) + "</li>\n";
        } else {
            html += "<li>" + escape(line) + "</li>\n";
        }
    }
    if (open) {
        html += "</ul>\n";
    }
    return html;
}

// الفقرة الطويلة فقرات قصيرة عند «. » (_split_long)، فيتنقل قارئ الشاشة داخلها.
std::string splitLong(const std::string& item) {
    constexpr std::size_t limit = 420;
    // الطول بالحروف لا بالبايتات، كما في بايثون.
    const auto chars = [](const std::string& s) {
        std::size_t n = 0;
        for (unsigned char c : s) {
            n += (c & 0xC0) != 0x80;
        }
        return n;
    };
    if (chars(item) <= limit) {
        return item;
    }
    std::vector<std::string> sentences;
    std::string current;
    std::string text = item;
    replaceAll(text, ". ", ".\n");
    std::size_t start = 0;
    while (start <= text.size()) {
        const auto end = text.find('\n', start);
        sentences.push_back(text.substr(start, end == std::string::npos ? std::string::npos : end - start));
        if (end == std::string::npos) {
            break;
        }
        start = end + 1;
    }
    std::vector<std::string> chunks;
    for (const auto& sentence : sentences) {
        if (!current.empty() && chars(current) + chars(sentence) > limit) {
            chunks.push_back(current);
            current = sentence;
        } else {
            current = trim(current + " " + sentence);
        }
    }
    if (!current.empty()) {
        chunks.push_back(current);
    }
    std::string out;
    for (const auto& chunk : chunks) {
        out += "<p>" + chunk + "</p>";
    }
    return out;
}

constexpr const char* kStyle = R"CSS(<style>
    :root {
        --bg: #f3f5f8;
        --card: #ffffff;
        --text: #1f2933;
        --muted: #52606d;
        --accent: #1f6fb2;
        --accent-soft: #e6f0fa;
        --border: #dde3ea;
        --kbd-bg: #eef3f8;
        --kbd-border: #b8c6d6;
        --new-bg: #f0f7ef;
        --new-border: #3d8b40;
    }
    @media (prefers-color-scheme: dark) {
        :root {
            --bg: #15181d;
            --card: #1e232a;
            --text: #e4e8ee;
            --muted: #a3adb9;
            --accent: #6fb3f2;
            --accent-soft: #23303d;
            --border: #333b45;
            --kbd-bg: #29313b;
            --kbd-border: #4a5665;
            --new-bg: #1f2c22;
            --new-border: #6cc070;
        }
    }
    * { box-sizing: border-box; }
    body {
        margin: 0;
        padding: 32px 16px;
        background: var(--bg);
        color: var(--text);
        font-family: 'Segoe UI', Tahoma, Arial, sans-serif;
        font-size: 16px;
        line-height: 1.85;
    }
    main {
        max-width: 920px;
        margin: 0 auto;
        background: var(--card);
        border: 1px solid var(--border);
        border-radius: 12px;
        padding: 36px 40px;
    }
    header { border-bottom: 3px solid var(--accent); margin-bottom: 24px; padding-bottom: 12px; }
    h1 { margin: 0; font-size: 28px; color: var(--accent); }
    .version { color: var(--muted); margin: 4px 0 0; }
    .intro { font-size: 17px; }
    nav { background: var(--accent-soft); border-radius: 8px; padding: 14px 22px; margin: 24px 0; }
    nav h2 { margin: 0 0 6px; font-size: 18px; border: none; padding: 0; }
    nav ol { margin: 0; padding-inline-start: 22px; columns: 2; column-gap: 32px; }
    nav a { color: var(--accent); text-decoration: none; }
    nav a:hover, nav a:focus { text-decoration: underline; }
    h2 {
        font-size: 21px;
        margin: 36px 0 10px;
        padding-bottom: 6px;
        border-bottom: 1px solid var(--border);
        color: var(--accent);
    }
    h3 { font-size: 17px; margin: 22px 0 6px; color: var(--text); }
    section ul { padding-inline-start: 22px; margin: 0; }
    section li { margin-bottom: 10px; }
    section li p { margin: 0 0 6px; }
    .whats-new {
        background: var(--new-bg);
        border-inline-start: 5px solid var(--new-border);
        border-radius: 8px;
        padding: 4px 22px 10px;
    }
    .whats-new h2 { border: none; color: var(--new-border); }
    ul.keys { list-style: none; padding: 0; margin: 0; border: 1px solid var(--border); border-radius: 8px; }
    ul.keys li {
        display: flex;
        justify-content: space-between;
        gap: 16px;
        padding: 8px 14px;
        margin: 0;
        border-bottom: 1px solid var(--border);
    }
    ul.keys li:last-child { border-bottom: none; }
    kbd {
        background: var(--kbd-bg);
        border: 1px solid var(--kbd-border);
        border-radius: 4px;
        padding: 1px 7px;
        font-family: Consolas, 'Courier New', monospace;
        font-size: 14px;
        white-space: nowrap;
        direction: ltr;
        unicode-bidi: isolate;
    }
    .combo { unicode-bidi: isolate; white-space: nowrap; }
    ul.keys kbd { white-space: normal; text-align: end; }
    .mixed-keys { text-align: end; }
    .mixed-keys kbd { white-space: nowrap; }
    code { font-family: Consolas, monospace; direction: ltr; unicode-bidi: isolate; }
    @media (max-width: 640px) {
        main { padding: 22px 18px; }
        nav ol { columns: 1; }
        ul.keys li { flex-direction: column; gap: 2px; }
    }
</style>)CSS";

}  // namespace

std::string userGuideHtml(const I18n& i18n, const Settings& settings, const std::string& version) {
    const std::string language = lang(i18n);
    const bool ar = language == "ar";
    const auto& d = data()[language];
    const std::string appName = i18n.t("app_title");
    const std::string title = i18n.t("menu_user_guide") + " — " + appName;
    const std::string shortcutsTitle = ar ? "خريطة اختصارات لوحة المفاتيح" : "Keyboard Shortcuts Map";
    const std::string tocTitle = ar ? "المحتويات" : "Contents";
    const std::string versionLabel = ar ? "الإصدار " + version : "Version " + version;
    const std::string intro =
        ar ? escape(appName) +
                 " مشغّل للصوت والفيديو صُمّم ليُستعمل كله من لوحة المفاتيح ومع قارئ الشاشة، "
                 "ومعه مسجّل للصوت ومحول للصيغ ومحرر للقص والدمج. كل ما يُرى في البرنامج يُسمع أيضًا، وأنت من "
                 "يقرر متى يُقال. في هذا الدليل شرح كل ميزة وكل اختصار، وتساعدك العناوين على التنقل بالمفتاح H في قارئ الشاشة."
           : escape(appName) +
                 " is an audio and video player designed to be used entirely from the keyboard and with a "
                 "screen reader, together with an audio recorder, a format converter and an editor for cutting and merging. "
                 "Everything you can see in the program can also be heard, and you decide when it is said. This guide explains "
                 "every feature and every shortcut, and its headings let you move around with H in your screen reader.";

    // نصوص المقادير المؤقتة تُستبدل بمقادير المستخدم.
    std::vector<std::pair<std::string, std::string>> amounts;
    for (const char* kind : kSeekKinds) {
        amounts.emplace_back(d["sentinels"][kind].get<std::string>(),
                             amountText(i18n, settings.seekStep(kind)));
    }

    std::string toc;
    std::string body;
    for (const auto& section : d["sections"]) {
        const std::string id = section["id"].get<std::string>();
        const std::string sectionTitle = section["title"].get<std::string>();
        toc += "<li><a href=\"#" + id + "\">" + escape(sectionTitle) + "</a></li>\n";
        body += "<section id=\"" + id + "\"" + (id == "new" ? " class=\"whats-new\"" : "") + ">\n";
        body += "<h2>" + escape(sectionTitle) + "</h2>\n<ul>\n";
        for (const auto& item : section["items"]) {
            std::string text = item.get<std::string>();
            for (const auto& [sentinel, real] : amounts) {
                replaceAll(text, sentinel, real);
            }
            body += "<li>" + splitLong(text) + "</li>\n";
        }
        body += "</ul>\n</section>\n";
    }
    toc += "<li><a href=\"#shortcuts\">" + escape(shortcutsTitle) + "</a></li>";

    std::string html = "<!DOCTYPE html>\n<html lang=\"" + language + "\" dir=\"" + (ar ? "rtl" : "ltr") +
                       "\">\n<head>\n<meta charset=\"utf-8\">\n"
                       "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n"
                       "<title>" + escape(title) + "</title>\n";
    html += kStyle;
    html += "\n</head>\n<body>\n<main>\n<header>\n    <h1>" + escape(title) +
            "</h1>\n    <p class=\"version\">" + escape(versionLabel) + "</p>\n</header>\n<p class=\"intro\">" +
            intro + "</p>\n<nav aria-labelledby=\"toc-title\">\n    <h2 id=\"toc-title\">" + tocTitle +
            "</h2>\n    <ol>\n" + toc + "\n    </ol>\n</nav>\n" + body +
            "<section id=\"shortcuts\">\n<h2>" + escape(shortcutsTitle) + "</h2>\n" +
            shortcutsHtml(shortcutLines(i18n, settings)) + "</section>\n</main>\n</body>\n</html>";
    return html;
}

std::string shortcutsText(const I18n& i18n, const Settings& settings, const std::string& version) {
    const bool ar = lang(i18n) == "ar";
    const std::string appName = i18n.t("app_title");
    const std::string rule(56, '=');
    std::vector<std::string> out;
    if (ar) {
        out = {"دليل اختصارات لوحة المفاتيح", appName + "، الإصدار " + version, rule, "",
               "كل ما في البرنامج يعمل من لوحة المفاتيح. الاختصارات هنا مجمّعة بحسب ما تؤديه،",
               "وكل سطر يبدأ بالمهمة، وبعد النقطتين المفاتيح التي تؤديها.",
               "مقادير التقديم والإرجاع والاختصارات الشبحية مكتوبة كما ضبطتها أنت في الخيارات."};
    } else {
        out = {"Keyboard Shortcuts Guide", appName + ", version " + version, rule, "",
               "Everything in the program works from the keyboard. Shortcuts are grouped by what they do,",
               "and each line starts with the task, followed after the colon by the keys that do it.",
               "Seek amounts and ghost shortcuts are shown as you set them in Options."};
    }
    int number = 0;
    for (const auto& line : shortcutLines(i18n, settings)) {
        if (line.empty()) {
            continue;
        }
        if (line.rfind("===", 0) == 0) {
            ++number;
            const std::string heading = std::to_string(number) + ". " + trimEquals(line);
            // خط تحت العنوان بطوله بالحروف.
            std::size_t length = 0;
            for (unsigned char c : heading) {
                length += (c & 0xC0) != 0x80;
            }
            out.push_back("");
            out.push_back(heading);
            out.push_back(std::string(length, '-'));
        } else {
            out.push_back("• " + line);
        }
    }
    out.push_back("");
    out.push_back(rule);
    if (ar) {
        out.push_back("لشرح كل ميزة بالتفصيل افتح دليل الاستخدام بالمفتاح F1.");
        out.push_back("ويمكنك تغيير مقادير التقديم والإرجاع والاختصارات الشبحية من الخيارات: Ctrl + Shift + P.");
    } else {
        out.push_back("For a full explanation of every feature, open the user guide with F1.");
        out.push_back("Seek amounts and ghost shortcuts can be changed in Options: Ctrl + Shift + P.");
    }
    out.push_back("");
    std::string text;
    for (std::size_t i = 0; i < out.size(); ++i) {
        if (i) {
            text += "\r\n";  // أسطر ويندوز: المفكرة تعرض كل سطر في مكانه
        }
        text += out[i];
    }
    return text;
}

}  // namespace ump::guide
