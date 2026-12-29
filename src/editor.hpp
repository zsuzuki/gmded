#pragma once

#include "file.hpp"
#include "terminal.hpp"
#include "view.hpp"
#include <chrono>

namespace gmd {
class Editor {
    enum class Mode { Edit, Prefix, Search, Open, ConfirmOpen, SaveAs, ExportPath, OverwriteExport, Quit };
    Mode mode = Mode::Edit;
    File file;
    std::optional<File> output;
    KillBuffer killBuffer;
    std::string savedQuery;
    std::string openAfterSave;
    bool appendKill = false, quitAfterSave = false;
    int desiredX = -1;
    Pos searchOrigin;
    int direction = 1;
    struct Mouse {
        std::chrono::steady_clock::time_point time;
        int x = -1, y = -1, clicks = 0;
        bool held = false;
        View::Hit anchor;
    } mouse;
    void mouseKey(const Key&);
    void selectWord(View::Hit hit);
    void cut(Pos a, Pos b, bool append = false);
    void cancel();
    void prefix(int code);
    void prompt(const Key&);
    void search(bool repeat);
    void openFile(bool confirmed = false);
    void save(bool as, bool quit);
    void writeFile();
    void exportKey(int code);
    void writeExport(bool confirmed = false);
    void toggleTask();
    void editBody(Pos a, Pos b, std::string text, bool typing = false,
                  std::optional<Pos> target = {}, std::optional<Pos> anchor = {});
    bool continueList();
    bool indentList(bool deeper);
    void context(bool insertOnly);
    enum class Request { Ask, Translate, Edit };
    void openQuestion(Request);
    void questionKey(const Key&);
    void applyAnswer();
public:
    Document doc;
    UI ui;
    View view;
    bool exiting = false, suspend = false;

    explicit Editor(std::string name = {});
    void resize(int columns, int height);
    void key(const Key&);
    bool requesting() const { return ui.question && ui.question->running(); }
    bool advanceQuestion();
    bool advanceExport();
    std::string draw() { return view.draw(doc, ui); }
};
}
