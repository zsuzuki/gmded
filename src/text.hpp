#pragma once

#include <cstddef>
#include <string>
#include <string_view>
#include <vector>

namespace gmd {
using SV = std::string_view;
inline constexpr int TabWidth = 4;

bool validText(SV s);
bool isWord(SV glyph);
size_t graphemeCount(SV line);
int width(SV s);
std::string clip(SV s, int cells);
std::vector<std::string> wrapLines(SV text, int cells, bool keepWords = false);
void appendVisible(std::string& dst, SV glyph, int cells);

// The last stop is the insertion point after the final grapheme.
struct Stop {
    size_t byte;
    int row, x, column, cells;
};
struct Layout {
    std::vector<Stop> stops;
    bool ascii = true;
    void reset(SV s, int wrap);
    size_t at(size_t byte) const;
    size_t nearest(int row, int x) const;
    int rows() const { return stops.back().row + 1; }
    SV glyph(SV s, size_t i) const {
        return s.substr(stops[i].byte, stops[i + 1].byte - stops[i].byte);
    }
};
}
