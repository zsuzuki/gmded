#include "markdown.hpp"

#include <algorithm>
#include <md4c.h>

namespace gmd {
void Rich::add(SV s, int style, size_t source, size_t length) {
    if (s.empty()) return;
    if (source != SV::npos || spans.empty() || spans.back().style != style || spans.back().source != SV::npos)
        spans.push_back({text.size(), style, source, length == SV::npos ? s.size() : length});
    text += s;
}

void Rich::add(const Rich& other) {
    for (auto span : other.spans) {
        span.byte += text.size();
        spans.push_back(span);
    }
    text += other.text;
}

size_t Rich::displayByte(size_t source) const {
    for (size_t k = 0; k < spans.size(); ++k) {
        const auto& s = spans[k];
        if (s.source == SV::npos || !s.length) continue;
        if (source <= s.source) return s.byte;
        if (source <= s.source + s.length) {
            size_t next = k + 1 < spans.size() ? spans[k+1].byte : text.size();
            if (source == s.source + s.length) return next;
            return next - s.byte == s.length ? s.byte + source - s.source : s.byte;
        }
    }
    return text.size();
}

namespace {
SV trim(SV s) {
    auto start = s.find_first_not_of(" \t");
    if (start == SV::npos) return {};
    return s.substr(start, s.find_last_not_of(" \t") - start + 1);
}

int color(int base, int ink) { return (base & ~255) | ink; }

struct Inline {
    Rich& result;
    std::vector<int> styles;
    SV input;
    size_t offset;
    size_t skip = 2;
    static int block(MD_BLOCKTYPE, void*, void*) { return 0; }
    static int enter(MD_SPANTYPE type, void*, void* data) {
        auto& ctx = *static_cast<Inline*>(data);
        int style = ctx.styles.back();
        switch (type) {
        case MD_SPAN_STRONG:
            if ((style & 255) == Body) style = color(style, Bright);
            style |= Bold;
            break;
        case MD_SPAN_EM: style |= Italic; break;
        case MD_SPAN_DEL: style = color(style, Muted) | Strike; break;
        case MD_SPAN_CODE: style = color(style, Peach) | Chip; break;
        case MD_SPAN_A: style = color(style, Blue) | Underline; break;
        case MD_SPAN_IMG:
            style = color(style, Lilac);
            ctx.result.add("▧ ", style);
            break;
        default: break;
        }
        ctx.styles.push_back(style);
        return 0;
    }
    static int leave(MD_SPANTYPE, void*, void* data) {
        static_cast<Inline*>(data)->styles.pop_back();
        return 0;
    }
    static int text(MD_TEXTTYPE type, const char* p, MD_SIZE len, void* data) {
        auto& ctx = *static_cast<Inline*>(data);
        SV part(p, len);
        auto skip = std::min(part.size(), ctx.skip);
        ctx.skip -= skip;
        part.remove_prefix(skip);
        if (part.empty()) return 0;
        // MD4C points into the prefixed paragraph for source text. Synthesized
        // content (e.g. normalized spaces) can live outside that buffer.
        size_t relative = reinterpret_cast<uintptr_t>(part.data()) - reinterpret_cast<uintptr_t>(ctx.input.data());
        size_t source = relative < ctx.input.size() ? ctx.offset + relative : SV::npos;
        const size_t length = part.size();
        if (type == MD_TEXT_ENTITY) {
            if (part == "&amp;") part = "&";
            else if (part == "&lt;") part = "<";
            else if (part == "&gt;") part = ">";
            else if (part == "&quot;") part = "\"";
            else if (part == "&#39;") part = "'";
        }
        ctx.result.add(part, ctx.styles.back(), source, length);
        return 0;
    }
};

void inlineText(Rich& out, SV src, int base, size_t offset = 0) {
    if (src.find_first_of("*_~[`<\\&:") == SV::npos) {
        out.add(src, base, offset);
        return;
    }
    // Keep block syntax and line positions under the editor's control.
    // The prefix makes MD4C see a paragraph even for a lone list item or fence.
    static const MD_PARSER parser{
        0, MD_FLAG_STRIKETHROUGH | MD_FLAG_PERMISSIVEAUTOLINKS | MD_FLAG_NOHTML,
        Inline::block, Inline::block, Inline::enter, Inline::leave, Inline::text, nullptr, nullptr};
    std::string paragraph = "x ";
    paragraph += src;
    Rich temp;
    Inline ctx{temp, {base}, SV(paragraph).substr(2), offset};
    if (md_parse(paragraph.data(), paragraph.size(), &parser, &ctx)) out.add(src, base, offset);
    else out.add(temp);
}

std::string rule(int n) {
    std::string s;
    for (int i = 0; i < n; ++i) s += "─";
    return s;
}
bool horizontal(SV s) {
    if (s.empty() || SV("-*_").find(s.front()) == SV::npos) return false;
    int n = 0;
    for (char c : s) {
        if (c == s.front()) ++n;
        else if (c != ' ' && c != '\t') return false;
    }
    return n >= 3;
}

size_t quotePrefix(SV line, Rich* out = nullptr) {
    size_t pos = 0;
    while (pos < line.size()) {
        auto marker = line.find_first_not_of(' ', pos);
        if (marker == SV::npos || marker - pos > 3 || line[marker] != '>') break;
        if (out) out->add("│ ", Teal, marker, 1);
        pos = marker + 1;
        if (pos < line.size() && line[pos] == ' ') ++pos;
    }
    return pos;
}

}

std::vector<SV> tableCells(SV s) {
    s = trim(s);
    if (s.starts_with('|')) s.remove_prefix(1);
    std::vector<SV> row;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\') ++i;
        else if (s[i] == '|') {
            row.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    if (start < s.size()) row.push_back(s.substr(start));
    return row;
}

namespace {
std::vector<SV> cells(SV s) {
    auto row = tableCells(s);
    for (auto& cell : row) cell = trim(cell);
    return row;
}

std::vector<char> separator(SV s) {
    if (s.find('|') == SV::npos || s.find_first_not_of(" |:-\t") != SV::npos) return {};
    std::vector<char> align;
    for (auto col : cells(s)) {
        bool left = col.starts_with(':'), right = col.ends_with(':');
        if (left) col.remove_prefix(1);
        if (right && !col.empty()) col.remove_suffix(1);
        if (col.empty() || col.find_first_not_of('-') != SV::npos) return {};
        align.push_back(right ? (left ? 'c' : 'r') : 'l');
    }
    return align;
}
bool pipeLine(const Line& line) {
    return !line.in.marker && !line.out.marker && line.text.find('|') != SV::npos;
}
}

TableRange tableRange(const Document& doc, size_t i) {
    TableRange t{i, i + 1, {}};
    if (!pipeLine(doc[i])) return t;
    while (t.start && pipeLine(doc[t.start - 1])) --t.start;
    while (t.end < doc.size() && pipeLine(doc[t.end])) ++t.end;
    if (t.start + 1 < t.end) t.align = separator(doc[t.start + 1].text);
    if (!t.align.empty() && tableCells(doc[t.start].text).size() != t.align.size())
        t.align.clear();
    return t;
}

std::optional<ListMark> listMark(SV line) {
    const size_t quoteEnd = quotePrefix(line);
    auto first = line.find_first_not_of(" \t", quoteEnd);
    if (first == SV::npos) return {};
    size_t p = first;
    while (p < line.size() && line[p] >= '0' && line[p] <= '9') ++p;
    bool ordered = p != first;
    if (p + 1 >= line.size() || p - first > 9) return {};
    if ((ordered ? SV(".)") : SV("-*+")).find(line[p]) == SV::npos) return {};
    if (line[p+1] != ' ' && line[p+1] != '\t') return {};
    if (!ordered && horizontal(line.substr(first))) return {};
    p += 2;
    ListMark m{quoteEnd, first, p, {}, ordered};
    while (p < line.size() && (line[p] == ' ' || line[p] == '\t')) ++p;
    if (p + 3 <= line.size() && line[p] == '[' && line[p+2] == ']' &&
        SV(" xX").find(line[p+1]) != SV::npos &&
        (p + 3 == line.size() || line[p+3] == ' ' || line[p+3] == '\t')) {
        m.box = p + 1;
        m.body = std::min(line.size(), p + 4);
    }
    return m;
}

static void measureRow(SV line, std::vector<int>& widths) {
    auto parts = cells(line);
    for (size_t k = 0; k < std::min(parts.size(), widths.size()); ++k) {
        Rich v;
        inlineText(v, parts[k], Body);
        widths[k] = std::max(widths[k], width(v.text));
    }
}

bool Markdown::Table::update(const Document& doc, size_t changed) {
    if (changed < start || changed >= end) {
        bool adjacent = changed + 1 == start || changed == end;
        return !adjacent || !pipeLine(doc[changed]);
    }
    if (align.empty() || changed != editing || !pipeLine(doc[changed])) return false;
    if (changed == start && cells(doc[changed].text).size() != align.size()) return false;
    auto next = otherWidths;
    measureRow(doc[changed].text, next);
    if (next != widths) {
        widths = std::move(next);
        version = doc.revision();
    }
    return true;
}

uint64_t Markdown::tableVersion(const Document& doc, size_t i) {
    if (!pipeLine(doc[i])) return 0;
    if (auto t = findTable(doc, i)) return t->version;
    return 0;
}

const Markdown::Table* Markdown::findTable(const Document& doc, size_t i) {
    if (revision != doc.revision()) {
        if (auto changed = doc.singleEditSince(revision)) {
            for (auto& table : tables) if (!table.update(doc, *changed)) table.end = 0;
            std::erase_if(tables, [](const Table& t) { return !t.end; });
        } else tables.clear();
        revision = doc.revision();
    }
    for (const auto& t : tables)
        if (i >= t.start && i < t.end) return t.align.empty() ? nullptr : &t;
    Table t(tableRange(doc, i));
    if (!t.align.empty()) {
        t.version = doc.revision();
        if (doc.cursor.line >= t.start && doc.cursor.line < t.end && doc.cursor.line != t.start + 1)
            t.editing = doc.cursor.line;
        t.otherWidths.assign(t.align.size(), 1);
        for (size_t j = t.start; j < t.end; ++j)
            if (j != t.start + 1 && j != t.editing) measureRow(doc[j].text, t.otherWidths);
        t.widths = t.otherWidths;
        if (t.editing != SV::npos) measureRow(doc[t.editing].text, t.widths);
    }
    if (tables.size() >= 64) tables.erase(tables.begin());
    tables.push_back(std::move(t));
    return tables.back().align.empty() ? nullptr : &tables.back();
}

Rich Markdown::tableRow(const Document& doc, size_t i, const Table& t) {
    Rich r;
    const SV src = doc[i].text;
    auto row = tableCells(src);
    int total = 1;
    for (auto w : t.widths) total += 3 + w;
    if (i == t.start + 1) {
        if (total > doc.wrap) r.add(rule(doc.wrap), Faint);
        else {
            r.add("├", Faint);
            for (size_t j = 0; j < t.widths.size(); ++j) {
                r.add(rule(t.widths[j] + 2), Faint, row[j].data() - src.data(), row[j].size());
                r.add(j + 1 == t.widths.size() ? "┤" : "┼", Faint);
            }
        }
        return r;
    }
    r.add("│", Faint);
    for (size_t j = 0; j < std::max(t.widths.size(), row.size()); ++j) {
        Rich v;
        SV cell = j < row.size() ? trim(row[j]) : SV{};
        size_t offset = src.size();
        if (!cell.empty()) offset = cell.data() - src.data();
        else if (j < row.size()) offset = row[j].data() - src.data() + std::min<size_t>(1, row[j].size());
        inlineText(v, cell, i == t.start ? Bold | Teal : Body, offset);
        int pad = j < t.widths.size() && total <= doc.wrap ? std::max(0, t.widths[j] - width(v.text)) : 0;
        char align = j < t.align.size() ? t.align[j] : 'l';
        int before = align == 'r' ? pad : align == 'c' ? pad / 2 : 0;
        r.add(std::string(1 + before, ' '), Body, offset, 0);
        r.add(v);
        r.add(std::string(1 + pad - before, ' '), Body, offset + cell.size(), 0);
        r.add("│", Faint);
    }
    return r;
}

Rich Markdown::render(const Document& doc, size_t i) {
    const auto& line = doc[i];
    SV s(line.text);
    Rich r;
    if (line.in.marker || line.out.marker) {
        r.background = Panel;
        if (!line.in.marker) {
            r.add("╭─", Faint);
            auto lang = trim(trim(s).substr(line.out.count));
            if (!lang.empty()) {
                r.add(" ", Teal | Bold);
                r.add(lang, Teal | Bold, lang.data() - s.data());
                r.add(" ", Teal | Bold);
            }
            r.add(rule(doc.wrap - width(r.text)), Faint);
        } else if (!line.out.marker) {
            r.add("╰" + rule(doc.wrap - 1), Faint);
        } else {
            r.add("│ ", Faint);
            r.add(s, Bright, 0);
        }
        return r;
    }
    if (pipeLine(line)) if (auto t = findTable(doc, i)) return tableRow(doc, i, *t);

    const size_t quoteEnd = quotePrefix(s, &r);
    s.remove_prefix(quoteEnd);
    int base = quoteEnd ? Muted | Italic : Body;
    if (horizontal(trim(s))) {
        r.add(rule(doc.wrap - width(r.text)), Faint);
        return r;
    }
    if (auto m = listMark(s)) {
        const size_t offset = s.data() - line.text.data();
        r.add(s.substr(0, m->indent), Body, offset);
        if (m->ordered) {
            size_t end = s.find_first_of(" \t", m->indent);
            r.add(s.substr(m->indent, end - m->indent + 1), Teal | Bold, offset + m->indent);
        }
        if (m->box) {
            bool done = s[*m->box] != ' ';
            r.add(done ? "✓ " : "□ ", done ? Green | Bold : Gold, offset + *m->box, 1);
            if (done) base = Muted;
        } else if (!m->ordered) r.add(m->indent ? "◦ " : "• ", Teal, offset + m->indent, 1);
        s.remove_prefix(m->body);
    } else if (s.starts_with("    ") || s.starts_with('\t')) {
        r.add(s, Peach, s.data() - line.text.data());
        return r;
    }

    auto title = trim(s);
    size_t n = 0;
    while (n < title.size() && title[n] == '#') ++n;
    if (n && n <= 6 && (n == title.size() || title[n] == ' ' || title[n] == '\t')) {
        static constexpr int levels[] = {0, Gold, Teal, Blue, Lilac, Peach, Green};
        base = levels[n] | Bold;
        s = trim(title.substr(n));
        auto last = s.find_last_not_of('#');
        if (last == SV::npos) s = {};
        else if (s[last] == ' ' || s[last] == '\t') s = trim(s.substr(0, last));
    }
    if (!s.empty()) inlineText(r, s, base, s.data() - line.text.data());
    return r;
}
}
