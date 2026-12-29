#pragma once

#include "markdown.hpp"
#include "dictionary.hpp"
#include "export.hpp"
#include "file.hpp"
#include "insert.hpp"
#include "question.hpp"
#include <unordered_map>

namespace gmd {
struct UI {
    std::string filename, message, prompt, input;
    size_t inputByte = 0;
    PathCompletion completion;
    bool help = false;
    int helpOffset = 0;
    std::optional<std::pair<Pos, Pos>> match;
    InsertMenu insert;
    ExportMenu exporting;
    std::unique_ptr<DictionaryLookup> dictionary;
    ModelStatus model;
    std::unique_ptr<Question> question;
};

class View {
    struct Cache {
        uint64_t tableRevision = 0;
        bool raw = false, active = false;
        std::optional<std::pair<size_t, size_t>> highlight;
        std::vector<std::string> rows;
        size_t frame = 0;
    };
    struct Anchor { size_t line = 0; int row = 0; } top, bottom;
    struct ScreenRow { Anchor at; bool raw; };
    std::vector<ScreenRow> displayed;
    bool scrolling = false, dragging = false, cursorVisible = true;
    // Line versions survive insertion/deletion of other lines above the viewport.
    std::unordered_map<uint64_t, Cache> cache;
    Markdown markdown;
    size_t frame = 0;
    bool light = false, center = false;
    int cols = 0, rows = 0, left = 0, margin = 0;
    int cx = 0, cy = 0;
    std::vector<std::string> previous;
    std::string sgr(int style) const;
    std::vector<std::string> paint(const Rich& r, const Layout& layout, int span, int inset,
                                   bool active = false, std::pair<size_t, size_t> highlight = {}) const;
    const std::vector<std::string>& line(const Document&, const UI&, size_t);
    std::string footer(const Document&, const UI&);
    void helpPage(std::vector<std::string>& screen, const UI&);
    void questionPage(std::vector<std::string>& screen, Question& q);
    void overlay(std::string& row, int x, int w, const Rich& text) const;
    void dictionaryPopup(std::vector<std::string>& screen, DictionaryLookup& lookup) const;
    void popup(std::vector<std::string>& screen, SV heading, const std::vector<std::string>& items,
               int index, int x, int firstY, int height, int maxWidth = 32) const;
    void insertPopup(std::vector<std::string>& screen, const InsertMenu&) const;
    void documentPage(std::vector<std::string>& screen, const Document&, const UI&);
public:
    struct Hit { Pos start, end; };
    std::optional<Hit> hit(const Document&, int x, int y, bool dragging);
    void scroll(const Document&, const UI&, int direction);
    void beginDrag() { dragging = scrolling = true; }
    void followCursor() { dragging = scrolling = false; }
    void resize(Document&, int columns, int height);
    void theme(bool isLight);
    int bodyRows() const { return rows - margin - 1; }
    int maxHelpOffset() const;
    void recenter() { center = true; }
    void invalidate() { cache.clear(); previous.clear(); }
    void resetDocument();
    std::string draw(const Document&, const UI&);
};
}
