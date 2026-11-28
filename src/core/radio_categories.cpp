#include "core/radio_categories.h"

#include <algorithm>
#include <regex>
#include <set>

#include "core/arabic_text.h"
#include "core/radio_links.h"
#include "core/radio_query.h"

namespace ump::radio_categories {
namespace {

std::vector<std::string> splitOn(const std::string& text, char separator) {
    std::vector<std::string> parts;
    std::size_t start = 0;
    while (true) {
        const auto position = text.find(separator, start);
        parts.push_back(text.substr(start, position == std::string::npos ? std::string::npos : position - start));
        if (position == std::string::npos) {
            break;
        }
        start = position + 1;
    }
    return parts;
}

const std::vector<std::string> kOfficialNames = {
    "bbc", "snrt", "ertu", "maspero", "ماسبيرو", "radio france", "france inter", "france culture",
    "franceinfo", "france info", "france bleu", "fip", "mouv", "rfi", "monte carlo doualiya",
    "deutsche welle", "deutschlandfunk", "wdr", "ndr", "swr", "mdr", "rbb", "bayern 1", "bayern 3", "br24",
    "rai radio", "rne", "rtve", "radio nacional", "orf", "srf", "rts", "rsi", "npo", "vrt", "rtbf", "nrk",
    "sveriges radio", "yle", "cbc", "radio canada", "npr", "nhk", "kbs", "polskie radio", "rte", "rtp",
    "ert", "trt", "irib", "enrs", "radio algerienne", "radio tunisienne", "jrtv", "radio jordan",
    "radio kuwait", "radio oman", "radio qatar", "voice of america", "voa", "radio sawa", "cri", "cnr",
    "all india radio", "akashvani", "radio pakistan", "rtm", "rri", "sabc", "kbc", "gbc",
    "البرنامج العام", "صوت العرب", "الشرق الاوسط", "اذاعه القران الكريم من القاهره", "الاذاعه المصريه",
    "الاذاعه الوطنيه", "الاذاعه الجزائريه", "الاذاعه التونسيه", "الاذاعه الاردنيه", "اذاعه الكويت",
    "اذاعه سلطنه عمان", "اذاعه قطر", "اذاعه الرياض", "اذاعه جده", "الاذاعه السعوديه", "اذاعه دمشق",
    "اذاعه بغداد", "هيئه الاذاعه",
};

const std::vector<std::string> kOfficialDomains = {
    "bbc.co.uk", "bbci.co.uk", "bbc.com", "radiofrance.fr", "francebleu.fr", "rfi.fr", "mc-doualiya.com",
    "francemediasmonde.com", "dw.com", "ard.de", "ardmediathek.de", "wdr.de", "ndr.de", "swr.de", "br.de",
    "hr.de", "mdr.de", "rbb-online.de", "rbb24.de", "deutschlandradio.de", "dlf.de", "rai.it", "rtve.es",
    "orf.at", "srf.ch", "rts.ch", "rsi.ch", "npo.nl", "vrt.be", "rtbf.be", "dr.dk", "nrk.no",
    "sverigesradio.se", "yle.fi", "abc.net.au", "cbc.ca", "radio-canada.ca", "npr.org", "nhk.or.jp",
    "kbs.co.kr", "polskieradio.pl", "rte.ie", "rtp.pt", "ert.gr", "trt.net.tr", "snrt.ma", "maspero.eg",
    "ertu.org", "radioalgerie.dz", "radiotunisienne.tn", "jrtv.jo", "jrtv.gov.jo", "sba.sa",
    "voanews.com", "radiosawa.com", "rferl.org", "cri.cn", "cgtn.com", "newsonair.gov.in",
    "radio.gov.pk", "rtm.gov.my", "rri.co.id", "sabc.co.za", "kbc.co.ke", "gbcghana.com",
};

const std::vector<std::vector<std::string>>& namePhrases() {
    static const auto phrases = [] {
        std::vector<std::vector<std::string>> result;
        for (const auto& name : kOfficialNames) {
            result.push_back(radio_query::wordsOf(name));
        }
        return result;
    }();
    return phrases;
}

bool containsPhrase(const std::vector<std::string>& words, const std::vector<std::string>& phrase) {
    if (phrase.empty() || phrase.size() > words.size()) {
        return false;
    }
    for (std::size_t i = 0; i + phrase.size() <= words.size(); ++i) {
        if (std::equal(phrase.begin(), phrase.end(), words.begin() + static_cast<std::ptrdiff_t>(i))) {
            return true;
        }
    }
    return false;
}

}  // namespace

const std::vector<Category>& categories() {
    static const std::vector<Category> list = {
        {"quran", {"quran", "coran", "koran", "recitation"},
         {"quran", "coran", "koran", "قران", "قرءان", "تلاوه", "تلاوات", "tilawa", "مصحف"}, {"mp3quran"}},
        {"islamic", {"islamic", "religious", "nasheed", "islam"},
         {"islamic", "islam", "religious", "nasheed", "anasheed", "اسلامي", "اسلاميه", "ديني", "دينيه", "اناشيد",
          "نشيد", "دعوه", "سنه"},
         {}},
        {"news", {"news", "information", "info", "politics"},
         {"news", "info", "information", "actualites", "nachrichten", "noticias", "اخبار", "اخباريه", "اخباري"},
         {}},
        {"talk", {"talk", "culture", "education", "spoken word"},
         {"talk", "culture", "education", "ثقافه", "ثقافيه", "تعليميه", "حوار", "حواريه"}, {}},
        {"sports", {"sports", "sport", "football"},
         {"sport", "sports", "football", "soccer", "رياضه", "رياضيه", "رياضي", "كوره"}, {}},
        {"arabic_music", {"arabic music", "tarab", "khaleeji", "shaabi"},
         {"tarab", "khaleeji", "shaabi", "chaabi", "mahraganat", "طرب", "طربيه", "خليجي", "شعبي", "مهرجانات",
          "اغاني"},
         {}},
        {"music", {"music", "pop", "hits", "rock", "jazz", "classical"},
         {"music", "musique", "pop", "hits", "rock", "jazz", "classical", "dance", "oldies", "lounge", "chillout",
          "موسيقي", "موسيقيه", "كلاسيك"},
         {"somafm"}},
        {"kids", {"kids", "children"}, {"kids", "children", "enfants", "اطفال"}, {}},
    };
    return list;
}

std::string categoryKey(const std::string& id) { return kPrefix + id; }

const Category* keyCategory(const std::string& key) {
    if (key.rfind(kPrefix, 0) != 0) {
        return nullptr;
    }
    const std::string id = key.substr(1);
    for (const auto& category : categories()) {
        if (category.id == id) {
            return &category;
        }
    }
    return nullptr;
}

bool inCategory(const RadioStation& station, const Category& category) {
    std::set<std::string> tags;
    for (const auto& tag : splitOn(station.tags, ',')) {
        if (!arabic::split(tag).empty()) {
            tags.insert(arabic::join(radio_query::wordsOf(tag)));
        }
    }
    for (const auto& tag : category.tags) {
        if (tags.count(tag)) {
            return true;
        }
    }
    std::string allTags = station.tags;
    std::replace(allTags.begin(), allTags.end(), ',', ' ');
    const auto list = radio_query::wordsOf(station.name + " " + allTags);
    const std::set<std::string> words(list.begin(), list.end());
    for (const auto& word : category.words) {
        if (words.count(word)) {
            return true;
        }
    }
    if (category.id == "quran") {
        // شبكتا القرّاء: محطاتهما تلاوات وإن خلت من الوسوم («إذاعة مشاري العفاسي»)
        const std::string host = radio_links::urlHost(station.url);
        for (const std::string domain : {"qurango.net", "mp3quran.net"}) {
            if (host == domain || (host.size() > domain.size() &&
                                   host.compare(host.size() - domain.size(), domain.size(), domain) == 0 &&
                                   host[host.size() - domain.size() - 1] == '.')) {
                return true;
            }
        }
    }
    return std::find(category.collections.begin(), category.collections.end(), station.source) !=
           category.collections.end();
}

bool isOfficial(const RadioStation& station) {
    for (const auto& url : {station.url, station.homepage}) {
        const std::string host = radio_links::urlHost(url);
        if (host.empty()) {
            continue;
        }
        for (const auto& domain : kOfficialDomains) {
            if (host == domain ||
                (host.size() > domain.size() && host.compare(host.size() - domain.size(), domain.size(), domain) == 0 &&
                 host[host.size() - domain.size() - 1] == '.')) {
                return true;
            }
        }
        for (const auto& label : splitOn(host, '.')) {
            if (label == "gov" || label == "gouv" || label == "gob" || label == "govt") {
                return true;
            }
        }
    }
    const auto words = radio_query::wordsOf(station.name);
    for (const auto& phrase : namePhrases()) {
        if (containsPhrase(words, phrase)) {
            return true;
        }
    }
    return false;
}

int listingTier(const RadioStation& station) {
    // شبكات تجمع محطات القرّاء والمحطات الشخصية على الإنترنت: في الآخر
    static const std::vector<std::string> personal = {"qurango.net", "mp3quran.net", "xecod.com"};
    const std::string host = radio_links::urlHost(station.url);
    for (const auto& domain : personal) {
        if (host == domain || (host.size() > domain.size() &&
                               host.compare(host.size() - domain.size(), domain.size(), domain) == 0 &&
                               host[host.size() - domain.size() - 1] == '.')) {
            return 2;
        }
    }
    return isTraditional(station) ? 0 : 1;
}

bool isTraditional(const RadioStation& station) {
    if (isOfficial(station)) {
        return true;
    }
    // تردد في الاسم (90.9 أو 105,3) أو FM أو «إف إم»
    static const std::regex frequency(R"((^|[^\d.,])(8[7-9]|9\d|10[0-8])[.,]\d($|[^\d]))");
    if (std::regex_search(station.name, frequency)) {
        return true;
    }
    const auto words = radio_query::wordsOf(station.name);
    for (std::size_t i = 0; i < words.size(); ++i) {
        if (words[i] == "fm" || (words[i] == "اف" && i + 1 < words.size() && words[i + 1] == "ام")) {
            return true;
        }
    }
    return false;
}

const std::vector<std::string>& kinds() {
    static const std::vector<std::string> list = {"all", "traditional", "personal"};
    return list;
}

bool ofKind(const RadioStation& station, const std::string& kind) {
    if (kind == "traditional") {
        return listingTier(station) == 0;
    }
    if (kind == "personal") {
        return listingTier(station) == 2;
    }
    return true;
}

}  // namespace ump::radio_categories
