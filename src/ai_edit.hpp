#pragma once

#include "document.hpp"

namespace gmd {
class Question;

// The model chooses an operation. Only the editor supplies document coordinates.
struct AIEdit {
    enum class Step { Plan, Rewrite, Translate };
    Step step = Step::Plan;
    uint64_t revision;
    Pos start, end;
    bool table = false, selection = false;
    std::string translator, language;
    struct Preview {
        Pos start, end;
        std::string title, before, after;
        struct Rows {
            int width = 0;
            std::vector<std::string> before, after;
        } rows{};
    } preview;

    explicit AIEdit(const Document&);
    SV scope() const;
    SV systemPrompt() const;
    void finish(const Document&, Question&);
};
}
