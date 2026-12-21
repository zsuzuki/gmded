#pragma once

#include "document.hpp"
#include <memory>

namespace gmd {
struct Definition {
    std::pair<Pos, Pos> range;
    std::string term, text;
    std::vector<std::string> lines;
    int wrap = 0, offset = 0, pageSize = 1;

    int maxOffset() const;
    void scroll(int delta);
};

// A null result means there was no word at point. An empty definition means
// the word was found in the document but not in the active dictionaries.
std::unique_ptr<Definition> lookupDictionary(const Document& doc);
}
