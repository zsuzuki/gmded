#pragma once

#include "ai_edit.hpp"
#include "http.hpp"
#include "terminal.hpp"
#include <chrono>
#include <memory>

namespace gmd {
// Refresh the default only when there is no question with its own selection.
class ModelStatus {
    std::unique_ptr<HttpRequest> request;
    std::chrono::steady_clock::time_point next{};
public:
    std::string label;
    bool advance(bool hasQuestion);
    std::chrono::milliseconds delay() const;
};

// One read-only quotation and a separate draft. Never edit the source Document here.
class Question {
    struct Transfer;
    std::unique_ptr<Transfer> transfer;
    bool submitAfterLoad = false;
    void submit();
public:
    enum class Stage { Models, Compose, Streaming, Answer, Failed };
    enum class Apply { None, Below, Replace };
    Stage stage = Stage::Models;
    Apply apply = Apply::None;
    Document::SavedRegion source;
    Document draft;
    std::string quote, answer, notice;
    std::optional<AIEdit> edit;
    SV targetLang; // Empty for general questions and dictionary lookups.
    bool translating() const { return !targetLang.empty(); }
    std::vector<std::string> models;
    size_t selected = 0;
    const std::string& model() const {
        if (edit && edit->step == AIEdit::Step::Translate) return edit->translator;
        return models.at(selected);
    }
    bool visible = true, prefix = false;
    bool follow = true;
    int offset = 0, maxOffset = 0, pageSize = 1;
    int quoteWidth = 0;
    std::vector<std::string> quoteRows;

    Question(const Document& doc, Pos start, Pos end);
    // A standalone lookup submits its fixed prompt once the models arrive.
    Question(SV term, SV context);
    ~Question();
    bool running() const { return stage == Stage::Models || stage == Stage::Streaming; }
    bool composing() const { return stage == Stage::Models || stage == Stage::Compose; }
    bool advance();
    void key(const Key&, SV yank);
    SV controls() const;
};
}
