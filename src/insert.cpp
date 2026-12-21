#include "insert.hpp"
#include "markdown.hpp"

#include <algorithm>

namespace gmd {
using std::string;
using std::to_string;

string indentOf(SV line) {
    return string(line.substr(0, std::min<size_t>(3, line.find_first_not_of(' '))));
}
string tableRow(SV indent, size_t cols, bool divider) {
    string row(indent);
    row += '|';
    for (size_t i = 0; i < cols; ++i) row += divider ? " --- |" : "  |";
    return row;
}
static bool languageChar(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
           (c >= '0' && c <= '9') || SV("-_+.#").find(c) != SV::npos;
}
SV fenceLabel(const Line& line) {
    SV s = line.text;
    s.remove_prefix(s.find_first_not_of(' ') + line.out.count);
    while (s.starts_with(' ')) s.remove_prefix(1);
    return s;
}
bool simpleFence(const Line& line) {
    auto label = fenceLabel(line);
    return label.size() <= 64 && std::all_of(label.begin(), label.end(), languageChar);
}

InsertMenu::Origin InsertMenu::detect(const Document& doc) {
    auto p = doc.cursor;
    const auto& line = doc[p.line];
    SV s = line.text;
    if (doc.mark || line.in.marker) return Origin::Below;
    auto first = s.find_first_not_of(' ');
    if (first == SV::npos) return Origin::Empty;
    if (first > 3) return Origin::Below;
    if (line.out.marker && simpleFence(line)) return Origin::Fence;
    s.remove_prefix(first);
    if (s.front() != '|' || s.back() != '|') return Origin::Below;
    if ((p.line && doc[p.line-1].text.find('|') != SV::npos) ||
        (p.line+1 < doc.size() && doc[p.line+1].text.find('|') != SV::npos)) return Origin::Below;
    if (s.size() == 1) return Origin::Pipe;
    auto count = tableCells(s).size();
    if (count && count <= 99 && s[s.size()-2] != '\\') return Origin::Header;
    return Origin::Below;
}

bool InsertMenu::isInsertionPoint(const Document& doc) {
    // Unlike the Tab hint, a template applies anywhere on the source line.
    return detect(doc) != Origin::Below || doc[doc.cursor.line].text.find_first_not_of(" \t") == SV::npos;
}

SV InsertMenu::suggestion(const Document& doc) {
    if (doc.cursor.byte != doc[doc.cursor.line].text.size()) return {};
    switch (detect(doc)) {
    case Origin::Pipe: return "Tab  表を作成";
    case Origin::Header: return "Tab  見出しから表を作成";
    case Origin::Fence: return "Tab  コードブロックの言語";
    default: return {};
    }
}

void InsertMenu::open(const Document& doc) {
    *this = {};
    origin = detect(doc);
    if (origin == Origin::Below && doc[doc.cursor.line].out.marker) return;
    if (origin == Origin::Pipe || origin == Origin::Header) {
        page = Page::Table;
        if (origin == Origin::Header) columns = static_cast<int>(tableCells(doc[doc.cursor.line].text).size());
    } else if (origin == Origin::Fence) {
        page = Page::Languages;
        language = fenceLabel(doc[doc.cursor.line]);
        filter();
    } else {
        page = Page::Blocks;
        actions = {{"表", Command::NewTable}, {"コードブロック", Command::NewCode}};
    }
}

void InsertMenu::filter() {
    static constexpr SV names[] = {
        "cpp", "swift", "python", "sh", "json", "javascript", "typescript", "rust", "go",
        "c", "csharp", "objc", "bash", "zsh", "js", "ts", "java", "html", "css", "sql",
        "yaml", "toml", "markdown", "diff", "xml", "ruby", "kotlin", "lua"
    };
    index = 0;
    languages.clear();
    if (language.empty()) languages.emplace_back();
    string query = language;
    for (auto& c : query) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    for (SV name : names) if (name.starts_with(query)) languages.emplace_back(name);
    auto exact = std::find(languages.begin(), languages.end(), language);
    if (exact == languages.end()) languages.push_back(language);
    else std::rotate(languages.begin(), exact, exact + 1);
}

string InsertMenu::title() const {
    switch (page) {
    case Page::Actions: return heading;
    case Page::Blocks: return origin == Origin::Below ? "次の行に挿入" : "ブロックを挿入";
    case Page::Table:
        return origin == Origin::Header ? "見出しを使用  " + to_string(columns) + " 列" : "表のサイズ";
    case Page::Languages: return language.empty() ? "コードの言語" : "言語  " + language + "▏";
    default: return {};
    }
}

std::vector<string> InsertMenu::items() const {
    if (page == Page::Actions || page == Page::Blocks) {
        std::vector<string> result;
        for (const auto& item : actions) result.emplace_back(item.name);
        return result;
    }
    if (page == Page::Table) {
        string body = "データ行数     " + to_string(rows);
        if (origin == Origin::Header) return {body};
        return {"列数           " + to_string(columns), body};
    }
    auto result = languages;
    if (!result.empty() && result.front().empty()) result.front() = "指定なし";
    return result;
}

SV InsertMenu::controls() const {
    if (page == Page::Actions) return "↑ ↓ / C-p C-n 選択   Enter 実行   C-g 中止";
    if (page == Page::Table) return "数字 / ← → 変更   Tab 項目移動   Enter 挿入   C-g 中止";
    if (page == Page::Languages) return "言語名で絞り込み   ↑ ↓ 選択   Enter 確定   C-g 中止";
    return "↑ ↓ / C-p C-n 選択   Enter 次へ   C-g 中止";
}

string InsertMenu::key(Document& doc, const Key& k, KillBuffer& buffer) {
    int c = k.code;
    if (c == '\r' || c == '\n') {
        if (page == Page::Actions || page == Page::Blocks) {
            auto message = execute(doc, buffer, actions[index].command);
            if (page != Page::Languages && page != Page::Table) *this = {};
            return message;
        }
        commit(doc);
        *this = {};
        return {};
    }
    bool forward = c == Down || c == ctrl('n') || c == '\t';
    if (forward || c == Up || c == ctrl('p') || c == BackTab) {
        int n = static_cast<int>(items().size());
        index = (index + (forward ? 1 : n - 1)) % n;
        enteringNumber = false;
        return {};
    }
    if (page == Page::Table) {
        bool body = index || origin == Origin::Header;
        int& value = body ? rows : columns;
        int limit = body ? 999 : 99;
        if (c >= '0' && c <= '9') {
            int next = (enteringNumber ? value * 10 : 0) + c - '0';
            if (next >= 1 && next <= limit) value = next;
            enteringNumber = next > 0;
        } else {
            if (c == Right || c == ctrl('f') || c == '+') value = std::min(limit, value + 1);
            if (c == Left || c == ctrl('b') || c == '-') value = std::max(1, value - 1);
            if (c == 127 || c == ctrl('h')) value = std::max(1, value / 10);
            enteringNumber = false;
        }
    } else if (page == Page::Languages) {
        if (c == ctrl('u')) language.clear();
        else if ((c == ctrl('h') || c == 127) && !language.empty()) language.pop_back();
        else if ((k.printable() || c == Paste) && language.size() + k.text.size() <= 64 &&
                 std::all_of(k.text.begin(), k.text.end(), languageChar)) language += k.text;
        else return {};
        filter();
    }
    return {};
}

void InsertMenu::commit(Document& doc) {
    if (origin == Origin::ExistingFence) {
        const auto& line = doc[first];
        auto label = fenceLabel(line);
        if (label != languages[index]) {
            Pos start{first, line.text.size() - label.size()};
            Pos destination = doc.cursor.line == first ? Pos{first, start.byte + languages[index].size()} : doc.cursor;
            doc.edit(start, {first, line.text.size()}, languages[index], false, destination);
        }
        return;
    }
    size_t i = doc.cursor.line;
    const auto& line = doc[i];
    const Pos end{i, line.text.size()};
    const bool below = origin == Origin::Below;
    string indent = below ? "" : indentOf(line.text);
    string text = below ? "\n" : "";
    Pos target{i + below, indent.size()};
    if (page == Page::Table) {
        // Keep neighboring pipe-delimited lines out of the newly inserted table.
        if (target.line && doc[target.line - 1].text.find('|') != SV::npos) {
            text += '\n';
            ++target.line;
        }
        string row = tableRow(indent, columns);
        text += origin == Origin::Header ? line.text : row;
        text += "\n" + tableRow(indent, columns, true);
        for (int r = 0; r < rows; ++r) text += "\n" + row;
        if (i + 1 < doc.size() && doc[i+1].text.find('|') != SV::npos) text += '\n';
        if (origin == Origin::Header) target.line += 2;
        target.byte += 2;
    } else {
        string fence = origin == Origin::Fence ? string(line.out.count, line.out.marker) : "```";
        text += indent + fence + languages[index];
        // A newly typed opener can temporarily pair with another block's closing
        // fence further down. Only reuse a closer for a pre-existing opening line.
        size_t label = indent.size() + fence.size();
        if (origin == Origin::Fence && !doc.justInserted({i, label - 1})) {
            for (size_t j = i+1; j < doc.size(); ++j) {
                if (doc[j].out.marker) continue;
                if (text != line.text) doc.edit({i,label}, end, languages[index]);
                return;
            }
        }
        text += "\n" + indent + "\n" + indent + fence;
        ++target.line;
    }
    doc.edit(below ? end : Pos{i,0}, end, doc.normalize(text), false, target);
}
}
