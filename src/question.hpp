#pragma once

#include "document.hpp"
#include "terminal.hpp"
#include <memory>

namespace gmd {
// One read-only quotation and a separate draft. Never edit the source Document here.
class Question {
    struct Transfer;
    std::unique_ptr<Transfer> transfer;
    bool submitAfterLoad = false;
    void submit();
public:
    enum class Stage { Models, Compose, Streaming, Answer, Failed };
    Stage stage = Stage::Models;
    Document draft;
    std::string quote, answer, notice;
    std::vector<std::string> models;
    size_t selected = 0;
    bool visible = true, prefix = false;
    bool follow = true;
    int offset = 0, maxOffset = 0, pageSize = 1;
    int quoteWidth = 0;
    std::vector<std::string> quoteRows;

    explicit Question(std::string selection);
    ~Question();
    bool running() const { return stage == Stage::Models || stage == Stage::Streaming; }
    bool composing() const { return stage == Stage::Models || stage == Stage::Compose; }
    bool advance();
    void key(const Key&, SV yank);
    SV controls() const;
};
}
