#include "editor.hpp"

#include <algorithm>
#include <charconv>
#include <map>

namespace gmd {
namespace {
struct Level {
    size_t quotes, indent;
    char delimiter;
    auto operator<=>(const Level&) const = default;
};

struct Item {
    Level level;
    size_t offset, digits;
    unsigned number;
    size_t padding;
    bool operator==(const Item&) const = default;
};

size_t indentWidth(SV spaces) {
    size_t columns = 0;
    for (char c : spaces) columns += c == '\t' ? TabWidth - columns % TabWidth : 1;
    return columns;
}

// A table row can itself start with a list marker. Cache the pipe run while
// walking siblings so a selection in a large table only checks its header once.
struct Items {
    const Document& doc;
    TableRange table{};

    std::optional<ListMark> marker(size_t i) {
        const auto& line = doc[i];
        if (line.in.marker || line.out.marker) return {};
        auto m = listMark(line.text);
        if (m && line.text.find('|') != SV::npos) {
            if (i < table.start || i >= table.end) table = tableRange(doc, i);
            if (!table.align.empty()) return {};
        }
        return m;
    }

    std::optional<Item> operator()(size_t i) {
        auto m = marker(i);
        if (!m) return {};
        SV s = doc[i].text;
        size_t indent = indentWidth(s.substr(m->quoteEnd, m->indent - m->quoteEnd));
        const auto quote = s.substr(0, m->quoteEnd);
        const size_t quotes = std::count(quote.begin(), quote.end(), '>');
        const char* first = s.data() + m->indent;
        unsigned value = 0;
        const char* end = m->ordered ? std::from_chars(first, s.data() + s.size(), value).ptr : first;
        size_t digits = end - first;
        return Item{{quotes, indent, *end}, m->indent, digits, value, *first == '0' ? digits : 0};
    }

    bool continuation(size_t i, Level level) const {
        const auto& line = doc[i];
        if (line.in.marker || line.out.marker || (table.start <= i && i < table.end && !table.align.empty()))
            return false;
        SV s = line.text;
        auto quote = s.substr(0, quotePrefix(s));
        if (static_cast<size_t>(std::count(quote.begin(), quote.end(), '>')) != level.quotes) return false;
        s.remove_prefix(quote.size());
        auto first = s.find_first_not_of(" \t");
        return first != SV::npos && indentWidth(s.substr(0, first)) > level.indent;
    }
};

// Only same-level siblings advance the sequence. Children keep their own
// numbers, and a new parent, quote, delimiter or paragraph ends this run.
std::optional<Item> sibling(Items& items, size_t i, Level level, int direction, size_t& found) {
    while (direction < 0 ? i > 0 : i < items.doc.size()) {
        found = direction < 0 ? --i : i++;
        auto item = items(found);
        if (!item && items.continuation(found, level)) continue;
        if (!item || item->level.quotes != level.quotes || item->level.indent < level.indent) break;
        if (item->level.indent > level.indent) continue;
        if (item->level == level) return item;
        break;
    }
    return {};
}

std::string formattedNumber(unsigned value, size_t padding) {
    std::string text = std::to_string(value);
    if (text.size() < padding) text.insert(0, padding - text.size(), '0');
    return text;
}

struct Renumber {
    Document& doc;
    Items items{doc};
    // Multiple selected rows can belong to one run. Scan each run once.
    std::map<Level, size_t> processedUntil{};

    void run(Level level, size_t from, size_t previousEnd, Item initial) {
        if (from >= doc.size()) return;
        if (auto it = processedUntil.find(level); it != processedUntil.end() && from < it->second) return;
        size_t i;
        auto prev = sibling(items, previousEnd, level, -1, i);
        unsigned next = prev ? prev->number + 1 : initial.number;
        size_t padding = prev ? prev->padding : initial.padding;
        while (auto item = sibling(items, from, level, 1, i)) {
            if (next > 999999999) break;
            padding = std::max(padding, item->padding);
            if (item->number != next || item->digits < padding)
                doc.amendLine({i, item->offset}, item->digits, formattedNumber(next, padding));
            ++next;
            from = i + 1;
        }
        processedUntil[level] = from;
    }
};
}

void Editor::editBody(Pos a, Pos b, std::string text, bool typing,
                      std::optional<Pos> target, std::optional<Pos> anchor) {
    // Keep ordinary edits to item text independent of the size of the list.
    bool single = a.line == b.line && text.find_first_of("\r\n") == SV::npos;
    auto mark = listMark(doc[a.line].text);
    if (single && mark && a.byte >= mark->body) {
        doc.edit(a, b, std::move(text), typing, target);
        return;
    }
    Items before{doc};
    auto first = before(a.line);
    const size_t trailing = doc.size() - b.line;
    std::map<Level, Item> original;
    for (size_t i = a.line; i <= b.line; ++i) {
        auto item = i == a.line ? first : before(i);
        if (item && item->digits) original.try_emplace(item->level, *item);
    }
    doc.edit(a, b, std::move(text), typing, target);
    doc.mark = anchor;
    const size_t last = doc.size() - trailing;
    Renumber numbers{doc};
    auto current = numbers.items(a.line);
    if (single && current == first) return;
    // Leave a self-contained paste intact. Only insertions into an existing
    // list or edits to its markers should renumber the document.
    if (original.empty()) {
        auto above = a.line ? numbers.items(a.line - 1) : std::nullopt;
        auto below = last + 1 < doc.size() ? numbers.items(last + 1) : std::nullopt;
        if ((!above || !above->digits) && (!below || !below->digits)) return;
    }
    const bool moved = first && current && first->level.indent != current->level.indent;
    for (size_t i = a.line; i <= last; ++i) {
        auto item = i == a.line ? current : numbers.items(i);
        if (!item || !item->digits) continue;
        auto initial = *item;
        if (moved && i) {
            auto parent = numbers.items(i - 1);
            if (parent && parent->level.quotes == item->level.quotes &&
                parent->level.indent < item->level.indent) initial.number = 1;
        } else if (i == a.line && !single && first && first->level == item->level) initial = *first;
        numbers.run(item->level, i, i, initial);
    }
    // A removed or reparented item also leaves a gap in its former level.
    // Don't jump across an existing blank line exposed by deleting whole rows.
    if (!single && !numbers.items(last)) return;
    for (auto [level, initial] : original) {
        if (moved && current->level.indent < level.indent) initial.number = 1;
        numbers.run(level, last + 1, current ? last + 1 : a.line, initial);
    }
}

bool Editor::continueList() {
    const Pos p = doc.cursor;
    const SV text = doc[p.line].text;
    auto mark = Items{doc}.marker(p.line);
    if (!mark || p.byte < mark->body) return false;

    auto body = text.find_first_not_of(" \t", mark->body);
    if (body == SV::npos) {
        // An empty item ends the list, preserving any enclosing quotation.
        editBody({p.line, mark->quoteEnd}, {p.line, text.size()}, "");
        return true;
    }
    std::string prefix(text.substr(0, std::min(p.byte, body)));
    if (mark->box) prefix[*mark->box] = ' ';
    if (mark->ordered) {
        unsigned value = 0;
        auto first = prefix.data() + mark->indent;
        auto end = std::from_chars(first, prefix.data() + prefix.size(), value).ptr;
        if (value == 999999999) return false;
        prefix.replace(mark->indent, end - first, formattedNumber(value + 1, end - first));
    }
    editBody(p, p, doc.normalize("\n") + prefix);
    return true;
}

bool Editor::indentList(bool deeper) {
    const auto [a, b] = doc.region();
    const size_t last = b.line > a.line && !b.byte ? b.line - 1 : b.line;
    Pos cursor = doc.cursor;
    auto anchor = doc.mark;
    Items items{doc};
    std::optional<Pos> start;
    Pos end;
    std::string replacement;
    for (size_t i = a.line; i <= last; ++i) {
        const auto& line = doc[i];
        auto item = items.marker(i);
        if (!item) continue;

        // Work next to the marker, leaving quote prefixes and prior tabs intact.
        Pos at{i, item->indent};
        if (!deeper) {
            if (at.byte == item->quoteEnd) continue;
            if (line.text[at.byte - 1] == '\t') --at.byte;
            else {
                while (at.byte && item->indent - at.byte < TabWidth && line.text[at.byte - 1] == ' ')
                    --at.byte;
                // In ">- item" the first added space doubles as the optional quote space.
                if (item->indent - at.byte < TabWidth) at.byte = std::max(at.byte, item->quoteEnd);
            }
        }
        // Keep a single undo step, copying only the text between changed indents.
        if (!start) start = at;
        else replacement += doc.slice(end, at);
        if (deeper) replacement.append(TabWidth, ' ');
        end = {i, item->indent};
        auto adjust = [&](Pos& p) {
            if (p.line != i || p.byte < at.byte) return;
            if (deeper) p.byte += TabWidth;
            else p.byte -= std::min(p.byte, end.byte) - at.byte;
        };
        adjust(cursor);
        if (anchor) adjust(*anchor);
    }
    if (!start) return false;
    editBody(*start, end, std::move(replacement), false, cursor, anchor);
    return true;
}

}
