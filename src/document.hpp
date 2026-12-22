#pragma once

#include "text.hpp"
#include <compare>
#include <cstdint>
#include <optional>
#include <utility>

namespace gmd {
struct Pos {
    size_t line = 0, byte = 0;
    auto operator<=>(const Pos&) const = default;
};

struct Fence {
    char marker = 0;
    size_t count = 0;
    bool operator==(const Fence&) const = default;
    Fence next(SV text) const;
};

struct Line {
    std::string text;
    SV eol; // points to a literal, empty only on the last line
    Fence in, out;
    uint64_t version = 0;
};

class Document {
    // One gap at the most recent structural edit. Typing and navigation never move it.
    struct Lines {
        std::vector<Line> slots;
        size_t gapAt = 0, gap = 0;
        size_t size() const { return slots.size() - gap; }
        Line& operator[](size_t i) { return slots[i < gapAt ? i : i + gap]; }
        const Line& operator[](size_t i) const { return slots[i < gapAt ? i : i + gap]; }
        void splice(size_t start, size_t count, std::vector<Line>& replacement);
    } lines;
    SV newline = "\n";
    bool bom = false;
    size_t textCharacters = 0;
    struct Edit {
        Pos start, oldEnd, newEnd, from, to;
        std::string removed, added;
        uint64_t id = 0;
        bool continuation = false;
    };
    std::vector<Edit> history;
    size_t applied = 0;
    std::optional<size_t> saved = 0;
    bool typing = false;
    uint64_t serial = 0;
    size_t lastLine = 0;
    uint64_t singleLineSince = 0;
    mutable Layout cached;
    mutable uint64_t cachedId = 0;
    mutable int cachedWidth = 0;
    mutable uint64_t wordLineId = 0;
    mutable std::vector<size_t> wordBreaks;

    void updateFences(size_t begin, size_t end);
    Pos replace(Pos start, Pos end, SV text);
public:
    Pos cursor;
    std::optional<Pos> mark;
    int wrap = 80;

    explicit Document(SV contents = {});
    size_t size() const { return lines.size(); }
    // Each logical line break counts once, including CRLF. The BOM is not text.
    size_t characterCount() const { return textCharacters + size() - 1; }
    const Line& operator[](size_t n) const { return lines[n]; }
    Pos end() const { return {size() - 1, lines[size() - 1].text.size()}; }
    bool dirty() const { return applied != saved; }
    bool justInserted(Pos p) const {
        if (!applied) return false;
        const auto& e = history[applied - 1];
        return e.newEnd == cursor && e.start <= p && p < e.newEnd;
    }
    void didSave() { saved = applied; stopTyping(); }
    void stopTyping() { typing = false; }
    uint64_t revision() const { return serial; }
    // Returns a line only if all edits since 'since' affected that one line.
    std::optional<size_t> singleEditSince(uint64_t since) const {
        if (since < singleLineSince || since >= serial) return {};
        return lastLine;
    }

    std::string slice(Pos a, Pos b) const;
    std::string contents() const;
    std::string normalize(SV input) const;
    std::pair<Pos, Pos> region() const;
    // Resolve a saved region through subsequent edits only when it is needed.
    struct SavedRegion {
        Pos start, end;
        size_t depth;
        uint64_t editId;
    };
    SavedRegion saveRegion(Pos a, Pos b) const;
    std::optional<std::pair<Pos, Pos>> resolve(SavedRegion region) const;
    const Layout& layout(size_t n) const;
    Stop here() const;
    Pos snap(Pos p) const;
    Pos step(Pos p, int direction) const;
    std::pair<Pos, Pos> wordRange(Pos p) const;
    Pos word(Pos p, int direction) const;
    Pos vertical(Pos p, int direction, int x) const;
    void edit(Pos start, Pos end, std::string text, bool merge = false,
              std::optional<Pos> destination = {});
    // Attach a single-line replacement to the previous command's undo step.
    void amendLine(Pos start, size_t length, std::string text);
    void insertLines(size_t at, std::string text, size_t byte = 0);
    void insert(std::string text, bool merge = false);
    bool undo();
    bool redo();
};
}
