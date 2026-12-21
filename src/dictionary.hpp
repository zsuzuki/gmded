#pragma once

#include "document.hpp"
#include <array>
#include <memory>

namespace gmd {
class HttpRequest;
class Question;

struct Definition {
    enum State { Idle, Loading, Ready, Failed };
    SV source;
    State state = Idle;
    std::string text;
    std::vector<std::string> lines;
    int wrap = 0, offset = 0, pageSize = 1;

    explicit Definition(SV name) : source(name) {}
    void show(std::string value, State next = Ready);
    int maxOffset() const;
    void scroll(int delta);
};

struct DictionaryLookup {
    enum Source { Mac, Wikipedia, OMLX, Count };
    std::pair<Pos, Pos> range;
    std::string term;
    std::array<Definition, Count> entries{Definition("macOS辞書"), Definition("Wikipedia"), Definition("oMLX")};
    size_t selected = Mac;

    DictionaryLookup();
    ~DictionaryLookup();
    Definition& current() { return entries[selected]; }
    void cycle(int direction);
    bool running() const;
    bool advance(const Document& doc);

private:
    std::unique_ptr<HttpRequest> wiki;
    std::unique_ptr<Question> question;
};

// Only the macOS dictionary is queried here. A miss still opens the popup.
std::unique_ptr<DictionaryLookup> lookupDictionary(const Document& doc);
}
