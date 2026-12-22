#include "text.hpp"

#include <algorithm>
#include <climits>
#include <unictype.h>
#include <unigbrk.h>
#include <unistr.h>
#include <uniwidth.h>

namespace gmd {
static const uint8_t* bytes(SV s) { return reinterpret_cast<const uint8_t*>(s.data()); }

bool validText(SV s) {
    return s.empty() || (!u8_check(bytes(s), s.size()) && s.find('\0') == SV::npos);
}

static ucs4_t first(SV s) {
    ucs4_t cp;
    u8_mbtouc(&cp, bytes(s), s.size());
    return cp;
}

bool isWord(SV glyph) {
    const auto cp = first(glyph);
    return cp == '_' || uc_is_alnum(cp);
}

static int cellsFor(SV s, int col) {
    if (s == "\t") return TabWidth - col % TabWidth;
    if (s.size() == 1) return 1;
    auto cp = first(s);
    if ((cp >= 0x1f1e6 && cp <= 0x1f1ff) || s.find("\xef\xb8\x8f") != SV::npos
            || s.find("\xe2\x83\xa3") != SV::npos) return 2;
    return std::max(1, uc_width(cp, "UTF-8"));
}

// Lines contain no newlines, so ASCII needs no grapheme boundary map.
static std::string graphemeBreaks(SV s) {
    std::string breaks;
    if (std::any_of(s.begin(), s.end(), [](unsigned char c) { return c >= 128; })) {
        breaks.resize(s.size());
        u8_grapheme_breaks(bytes(s), s.size(), breaks.data());
    }
    return breaks;
}

size_t graphemeCount(SV line) {
    auto breaks = graphemeBreaks(line);
    return breaks.empty() ? line.size() : std::count(breaks.begin(), breaks.end(), 1);
}

void Layout::reset(SV s, int wrap) {
    stops.clear();
    int row = 0, x = 0, col = 0;
    auto breaks = graphemeBreaks(s);
    ascii = breaks.empty();
    for (size_t i = 0, j; i < s.size(); i = j) {
        j = i + 1;
        if (!breaks.empty()) while (j < s.size() && !breaks[j]) ++j;
        int w = cellsFor(s.substr(i, j - i), col);
        if (x && x + w > wrap) {
            ++row;
            x = 0;
        }
        stops.push_back({i, row, x, col, w});
        x += w;
        col += w;
    }
    stops.push_back({s.size(), row, x, col, 0});
}

size_t Layout::at(size_t byte) const {
    return std::lower_bound(stops.begin(), stops.end(), byte,
        [](const Stop& s, size_t b) { return s.byte < b; }) - stops.begin();
}

size_t Layout::nearest(int row, int x) const {
    auto it = std::lower_bound(stops.begin(), stops.end(), std::pair{row, x},
        [](const Stop& s, auto target) { return std::pair{s.row, s.x} < target; });
    if (it == stops.end() || it->row != row ||
        (it != stops.begin() && it[-1].row == row && x - it[-1].x < it->x - x)) --it;
    return it->byte;
}

// Never forward control bytes from documents, filenames or prompts to Ghostty.
void appendVisible(std::string& dst, SV glyph, int cells) {
    auto c = static_cast<uint8_t>(glyph.front());
    if (c == '\t') dst.append(cells, ' ');
    else if (c < 32 || c == 127) {
        dst += "\xe2\x90";
        dst += static_cast<char>(c == 127 ? 0xa1 : 0x80 + c);
    } else if (c == 0xc2 && first(glyph) <= 0x9f) dst += "�";
    else {
        if (c >= 128 && uc_width(first(glyph), "UTF-8") == 0) dst += "◌";
        dst += glyph;
    }
}

int width(SV s) {
    Layout l;
    l.reset(s, INT_MAX);
    return l.stops.back().column;
}

std::vector<std::string> wrapLines(SV text, int cells, bool keepWords) {
    std::vector<std::string> rows;
    Layout layout;
    auto latin = [](unsigned char c) { return c > ' ' && c < 127; };
    for (;;) {
        size_t newline = text.find_first_of("\r\n");
        auto line = text.substr(0, newline);
        layout.reset(line, INT_MAX);
        size_t start = 0;
        int used = 0;
        for (const auto& st : layout.stops) {
            if (!st.cells) break;
            // Keep short English words together. Long runs and Japanese text
            // can still wrap at any grapheme boundary.
            int need = st.cells;
            if (keepWords && used && latin(line[st.byte]) && !latin(line[st.byte - 1])) {
                size_t end = st.byte + 1;
                while (end < line.size() && latin(line[end])) ++end;
                if (end - st.byte <= static_cast<size_t>(cells)) need = static_cast<int>(end - st.byte);
            }
            if (used && used + need > cells) {
                auto part = line.substr(start, st.byte - start);
                if (keepWords && part.ends_with(' ')) part.remove_suffix(1);
                rows.emplace_back(part);
                start = st.byte;
                used = 0;
                if (keepWords && line[start] == ' ') { ++start; continue; }
            }
            used += st.cells;
        }
        rows.emplace_back(line.substr(start));
        if (newline == SV::npos) return rows;
        text.remove_prefix(newline + (text.substr(newline).starts_with("\r\n") ? 2 : 1));
    }
}

std::string clip(SV s, int cells) {
    Layout l;
    l.reset(s, INT_MAX);
    std::string result;
    for (size_t i = 0; i + 1 < l.stops.size(); ++i) {
        if (l.stops[i + 1].column > cells) break;
        appendVisible(result, l.glyph(s, i), l.stops[i].cells);
    }
    return result;
}
}
