#pragma once

#include "document.hpp"

namespace gmd {
// Low byte is foreground, other bits can be combined for nested spans.
enum Style : int {
    Body, Bright, Muted, Faint, Teal, Blue, Gold, Lilac, Green, Peach,
    Bold = 1 << 8, Italic = 1 << 9, Underline = 1 << 10, Strike = 1 << 11,
    Chip = 1 << 12, Panel = 1 << 13, Active = 1 << 14, Selected = 1 << 15,
    Status = 1 << 16
};

struct Rich {
    // The source range lets a click on a rendered glyph find its Markdown.
    struct Span { size_t byte; int style; size_t source, length; };
    std::string text;
    std::vector<Span> spans;
    int background = 0;
    void add(SV part, int style = Body, size_t source = SV::npos, size_t length = SV::npos);
    void add(const Rich& other);
    size_t displayByte(size_t source) const;
};

size_t quotePrefix(SV line, Rich* out = nullptr);
struct ListMark {
    size_t quoteEnd, indent, body;
    std::optional<size_t> box;
    bool ordered;
};
std::optional<ListMark> listMark(SV line);

// Cell spans are views of the original line, including the padding around content.
std::vector<SV> tableCells(SV line);
struct TableRange {
    size_t start, end;
    std::vector<char> align;
};
TableRange tableRange(const Document& doc, size_t i);

class Markdown {
    struct Table : TableRange {
        explicit Table(TableRange range) : TableRange(std::move(range)) {}
        std::vector<int> widths;
        // Keep maxima excluding the edited row so the widest cell can also shrink.
        size_t editing = SV::npos;
        std::vector<int> otherWidths;
        uint64_t version = 0;
        bool update(const Document& doc, size_t changed);
    };
    std::vector<Table> tables;
    uint64_t revision = 0;
    const Table* findTable(const Document& doc, size_t i);
    Rich tableRow(const Document& doc, size_t i, const Table& table);
public:
    uint64_t tableVersion(const Document& doc, size_t i);
    Rich render(const Document& doc, size_t i);
};
}
