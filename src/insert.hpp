#pragma once

#include "document.hpp"
#include "terminal.hpp"

namespace gmd {
struct KillBuffer {
    std::string text;
    bool codeBlock = false;
};

std::string indentOf(SV line);
std::string tableRow(SV indent, size_t cols, bool divider = false);
SV fenceLabel(const Line& line);
bool simpleFence(const Line& line);
bool moveCell(Document& doc, int direction);

class InsertMenu {
    enum class Page { Closed, Blocks, Table, Languages, Actions };
    enum class Origin { Empty, Below, Pipe, Header, Fence, ExistingFence };
    enum class Command {
        NewTable, NewCode, Above, Below, DeleteRow, Before, After, DeleteColumn,
        Copy, Cut, Paste, Duplicate, DeleteBlock, Language
    };
    struct Action { SV name; Command command; };
    std::vector<Action> actions;
    std::string heading;
    size_t first = 0, end = 0; // half-open range of the table or fenced block
    size_t column = 0, columnCount = 0;
    Page page = Page::Closed;
    Origin origin = Origin::Empty;
    int index = 0;
    int columns = 3, rows = 2;
    bool enteringNumber = false;
    std::string language;
    std::vector<std::string> languages;

    static Origin detect(const Document& doc);
    void filter();
    void commit(Document& doc);
    std::string execute(Document& doc, KillBuffer& buffer, Command command);
    void changeColumn(Document& doc, Command command) const;
public:
    static bool isInsertionPoint(const Document& doc);
    static SV suggestion(const Document& doc);
    bool active() const { return page != Page::Closed; }
    void open(const Document& doc);
    std::string openContext(const Document& doc, const KillBuffer& buffer);
    std::string key(Document& doc, const Key& k, KillBuffer& buffer);
    bool commandMenu() const { return page == Page::Actions; }
    int selected() const { return index; }
    std::string title() const;
    std::vector<std::string> items() const;
    SV controls() const;
};
}
