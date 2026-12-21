#include "dictionary.hpp"
#include "http.hpp"
#include "json.hpp"
#include "question.hpp"

#include <algorithm>
#include <charconv>
#include <cstdlib>

namespace gmd {
using std::string;
using Error = std::runtime_error;

namespace {
string wikipediaUrl(const string& term) {
    string base = "https://ja.wikipedia.org";
    // Tests can substitute a loopback server, never an arbitrary remote URL.
    if (const char* value = std::getenv("GMDED_TEST_WIKIPEDIA_PORT")) {
        unsigned short port = 0;
        const char* end = value + SV(value).size();
        auto r = std::from_chars(value, end, port);
        if (r.ec != std::errc{} || r.ptr != end || !port) throw Error("Wikipedia のテスト用ポートが不正です");
        base = "http://127.0.0.1:" + std::to_string(port);
    }
    if (term.size() > 1024) throw Error("Wikipedia の検索語が長すぎます。短い語句を選択してください");
    std::unique_ptr<char, decltype(&curl_free)> query(curl_easy_escape(nullptr, term.c_str(), 0), curl_free);
    if (!query) throw Error("Wikipedia の検索語を変換できません");
    return base + "/w/api.php?action=query&format=json&formatversion=2&generator=search"
                  "&gsrnamespace=0&gsrlimit=1&prop=extracts&exintro=1&explaintext=1&exchars=1200&gsrsearch="
                + query.get();
}

string article(const string& data) {
    auto root = json::parse(data, "Wikipedia");
    if (json::field(root.get(), "error")) throw Error("Wikipedia で検索できませんでした");
    auto* pages = json::field(json::field(root.get(), "query"), "pages");
    if (!pages && json::field(root.get(), "batchcomplete")) return "Wikipedia に該当する記事がありません";
    if (!pages || !json_object_is_type(pages, json_type_array)) throw Error("Wikipedia の応答を読み取れません");
    if (!json_object_array_length(pages)) return "Wikipedia に該当する記事がありません";
    auto* page = json_object_array_get_idx(pages, 0);
    string title = json::str(page, "title"), text = json::str(page, "extract");
    auto id = json_object_get_int64(json::field(page, "pageid"));
    if (title.empty() || id <= 0 || !validText(title) || !validText(text))
        throw Error("Wikipedia の記事を読み取れません");
    if (text.empty()) text = "この記事には冒頭の説明がありません";
    return title + "\nhttps://ja.wikipedia.org/?curid=" + std::to_string(id) + "\n\n" + text;
}
}

void Definition::show(string value, State next) {
    text = std::move(value);
    state = next;
    wrap = 0;
}

int Definition::maxOffset() const {
    return std::max(0, static_cast<int>(lines.size()) - pageSize);
}

void Definition::scroll(int delta) {
    offset = std::clamp(offset + delta, 0, maxOffset());
}

DictionaryLookup::DictionaryLookup() = default;
DictionaryLookup::~DictionaryLookup() = default;

void DictionaryLookup::cycle(int direction) {
    selected = (selected + (direction < 0 ? Count - 1 : 1)) % Count;
}

bool DictionaryLookup::running() const {
    return wiki || question || entries[selected].state == Definition::Idle;
}

// Start only the visible source, then finish any requests already in flight.
// The popup owns both transfers and all results, independently of C-x i.
bool DictionaryLookup::advance(const Document& doc) {
    bool changed = false;
    auto& w = entries[Wikipedia];
    try {
        if (selected == Wikipedia && w.state == Definition::Idle) {
            wiki = std::make_unique<HttpRequest>("Wikipedia", 512 * 1024);
            wiki->header("User-Agent: gmded/1.0 (https://github.com/zsuzuki/gmded)");
            wiki->start(wikipediaUrl(term), 12);
            w.show("Wikipedia を検索中…", Definition::Loading);
            changed = true;
        }
        if (wiki && wiki->poll()) {
            if (wiki->status != 200)
                throw Error("Wikipedia の検索に失敗しました (HTTP " + std::to_string(wiki->status) + ")");
            w.show(article(wiki->incoming));
            wiki.reset();
            if (selected == Wikipedia) changed = true;
        }
    } catch (const std::exception& e) {
        wiki.reset();
        w.show(e.what(), Definition::Failed);
        if (selected == Wikipedia) changed = true;
    }

    auto& o = entries[OMLX];
    if (selected == OMLX && o.state == Definition::Idle) {
        SV context;
        if (range.first.line == range.second.line) context = doc[range.first.line].text;
        question = std::make_unique<Question>(term, context);
        o.show("oMLX のモデルを確認中…", Definition::Loading);
        changed = true;
    }
    if (question && question->advance()) {
        if (question->stage == Question::Stage::Failed) o.show(question->notice, Definition::Failed);
        else if (question->running()) {
            o.show(question->answer.empty() ? "oMLX が生成中…" : question->answer, Definition::Loading);
        } else {
            if (!question->notice.empty()) question->answer += "\n" + question->notice;
            o.show(std::move(question->answer));
        }
        if (!question->running()) question.reset();
        if (selected == OMLX) changed = true;
    }
    return changed;
}
}
