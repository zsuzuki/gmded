#include "insert.hpp"
#include "markdown.hpp"

#include <algorithm>

namespace gmd {
using std::string;
using std::to_string;

namespace {
size_t columnAt(SV line, size_t byte, const std::vector<SV>& cells) {
    size_t col = 0;
    while (col + 1 < cells.size()) {
        size_t offset = cells[col].data() - line.data();
        if (byte <= offset + cells[col].size()) break;
        ++col;
    }
    return col;
}

size_t cellPoint(SV line, size_t column) {
    auto cells = tableCells(line);
    if (cells.empty()) return 0;
    SV cell = cells[std::min(column, cells.size() - 1)];
    size_t last = cell.find_last_not_of(" \t");
    size_t offset = last == SV::npos ? std::min<size_t>(1, cell.size()) : last + 1;
    return (cell.data() - line.data()) + offset;
}

Pos eol(const Document& doc, size_t i) { return {i, doc[i].text.size()}; }

// Insert before a logical line, including the position past an unterminated EOF.
void insertLines(Document& doc, size_t at, string text, size_t byte = 0) {
    Pos pos = at < doc.size() ? Pos{at, 0} : doc.end();
    if (at < doc.size()) text += doc.normalize("\n");
    else text.insert(0, doc.normalize("\n"));
    doc.edit(pos, pos, std::move(text), false, Pos{at, byte});
}

void removeLines(Document& doc, size_t first, size_t end, std::optional<Pos> destination = {}) {
    Pos a{first, 0}, b = doc.end();
    if (end < doc.size()) b = {end, 0};
    else if (first) a = eol(doc, first - 1);
    doc.edit(a, b, "", false, destination);
}

void addRow(Document& doc, size_t at, size_t start, size_t count, size_t col) {
    auto row = tableRow(indentOf(doc[start].text), count);
    auto byte = cellPoint(row, col);
    insertLines(doc, at, std::move(row), byte);
}
}

bool moveCell(Document& doc, int direction) {
    const auto p = doc.cursor;
    if (doc.mark || doc[p.line].in.marker) return false;
    auto range = tableRange(doc, p.line);
    if (range.align.empty()) return false;
    size_t line = p.line;
    auto cells = tableCells(doc[line].text);
    int col = static_cast<int>(columnAt(doc[line].text, p.byte, cells)) + direction;
    while (line == range.start + 1 || col < 0 || col >= static_cast<int>(cells.size())) {
        if (direction < 0 && line == range.start) return true;
        if (direction > 0 && line + 1 == range.end) {
            addRow(doc, range.end, range.start, range.align.size(), 0);
            return true;
        }
        line = direction > 0 ? line + 1 : line - 1;
        cells = tableCells(doc[line].text);
        col = direction > 0 ? 0 : static_cast<int>(cells.size()) - 1;
    }
    doc.cursor = doc.snap({line, cellPoint(doc[line].text, col)});
    return true;
}

string InsertMenu::openContext(const Document& doc, const KillBuffer& buffer) {
    *this = {};
    size_t i = doc.cursor.line;
    if (doc[i].in.marker || doc[i].out.marker) {
        first = i;
        while (first && doc[first].in.marker) --first;
        if (first == i && detect(doc) == Origin::Fence &&
            doc.justInserted({i, indentOf(doc[i].text).size() + doc[i].out.count - 1})) {
            open(doc);
            return {};
        }
        end = i;
        while (end < doc.size() && doc[end].out.marker) ++end;
        if (end == doc.size()) {
            if (first == i && detect(doc) == Origin::Fence) { open(doc); return {}; }
            return "閉じ記号がないため、ブロックの末尾を特定できません";
        }
        ++end; // Include the closing fence.
        heading = "コードブロック";
        actions.push_back({"ブロックをコピー", Command::Copy});
        if (buffer.codeBlock) actions.push_back({"下に貼り付け", Command::Paste});
        actions.push_back({"下に複製", Command::Duplicate});
        actions.push_back({"ブロックを切り取り", Command::Cut});
        if (simpleFence(doc[first])) actions.push_back({"言語を変更", Command::Language});
        actions.push_back({"ブロックを削除", Command::DeleteBlock});
    } else {
        auto table = tableRange(doc, i);
        if (table.align.empty()) {
            open(doc);
            if (page == Page::Blocks && buffer.codeBlock)
                actions.push_back({"コードブロックを貼り付け", Command::Paste});
            return {};
        }
        first = table.start;
        end = table.end;
        columnCount = table.align.size();
        column = columnAt(doc[i].text, doc.cursor.byte, tableCells(doc[i].text));
        if (column >= columnCount) return "この列に対応する見出しがありません";
        bool data = i >= first + 2;
        string row = data ? "データ " + to_string(i - first - 1) + " 行目" :
                            i == first ? "見出し" : "区切り行";
        heading = "表  " + row + "  " + to_string(column + 1) + " 列目";
        if (data) {
            actions.push_back({"下に行を追加", Command::Below});
            actions.push_back({"上に行を追加", Command::Above});
            actions.push_back({"この行を削除", Command::DeleteRow});
        } else actions.push_back({"先頭にデータ行を追加", Command::Below});
        actions.push_back({"右に列を追加", Command::After});
        actions.push_back({"左に列を追加", Command::Before});
        if (columnCount > 1) actions.push_back({"この列を削除", Command::DeleteColumn});
    }
    page = Page::Actions;
    return {};
}

// One document edit for the entire column operation. Preserve the source of
// untouched cells, alignment markers, original line endings and outer pipes.
void InsertMenu::changeColumn(Document& doc, Command command) const {
    const bool erase = command == Command::DeleteColumn;
    const size_t at = column + (command == Command::After);
    const size_t targetCol = erase ? std::min(column, columnCount - 2) : at;
    Pos target{doc.cursor.line == first + 1 ? first : doc.cursor.line, 0};
    string replacement;
    for (size_t i = first; i < end; ++i) {
        SV src = doc[i].text;
        auto cells = tableCells(src);
        SV prefix = src, suffix;
        if (!cells.empty()) {
            prefix = src.substr(0, cells.front().data() - src.data());
            suffix = src.substr(cells.back().data() - src.data() + cells.back().size());
        }
        while (cells.size() < columnCount) cells.push_back("  ");
        if (erase) cells.erase(cells.begin() + at);
        else cells.insert(cells.begin() + at, i == first + 1 ? " --- " : "  ");
        // Single-column rows and empty edge cells need explicit outer pipes.
        size_t base = replacement.size();
        replacement += prefix;
        if (!prefix.ends_with('|') && (cells.size() == 1 || cells.front().find_first_not_of(" \t") == SV::npos))
            replacement += '|';
        for (size_t j = 0; j < cells.size(); ++j) {
            if (j) replacement += '|';
            replacement += cells[j];
        }
        if (!suffix.starts_with('|') && (cells.size() == 1 || cells.back().find_first_not_of(" \t") == SV::npos))
            replacement += '|';
        replacement += suffix;
        if (i == target.line) target.byte = cellPoint(SV(replacement).substr(base), targetCol);
        if (i + 1 < end) replacement += doc[i].eol;
    }
    doc.edit({first,0}, eol(doc, end-1), std::move(replacement), false, target);
}

string InsertMenu::execute(Document& doc, KillBuffer& buffer, Command command) {
    size_t i = doc.cursor.line;
    switch (command) {
    case Command::NewTable:
        page = Page::Table;
        index = 0;
        break;
    case Command::NewCode:
        page = Page::Languages;
        filter();
        break;
    case Command::Above: case Command::Below:
        addRow(doc, std::max(first + 2, i + (command == Command::Below)), first, columnCount, column);
        break;
    case Command::DeleteRow: {
        size_t next = i + 1 < end ? i + 1 : i == first + 2 ? first : i - 1;
        Pos target{next > i ? next - 1 : next, cellPoint(doc[next].text, column)};
        removeLines(doc, i, i + 1, target);
        break;
    }
    case Command::After: case Command::Before: case Command::DeleteColumn:
        changeColumn(doc, command);
        break;
    case Command::Copy: case Command::Cut:
        buffer = {doc.slice({first,0}, eol(doc,end-1)), true};
        if (command == Command::Copy) return "ブロックをコピーしました。C-y または C-x I で貼り付け";
        removeLines(doc, first, end);
        return "ブロックを切り取りました。C-y または C-x I で貼り付け";
    case Command::Duplicate:
        insertLines(doc, end, doc.slice({first,0}, eol(doc,end-1)));
        break;
    case Command::Paste:
        if (page == Page::Actions) insertLines(doc, end, buffer.text);
        else if (origin == Origin::Empty) doc.edit({i,0}, eol(doc,i), buffer.text, false, Pos{i,0});
        else insertLines(doc, i + 1, buffer.text);
        break;
    case Command::DeleteBlock:
        removeLines(doc, first, end);
        break;
    case Command::Language:
        page = Page::Languages;
        origin = Origin::ExistingFence;
        language = fenceLabel(doc[first]);
        filter();
        break;
    }
    return {};
}
}
