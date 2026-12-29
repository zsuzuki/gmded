#include "editor.hpp"

#include <algorithm>
#include <climits>
#include <stdexcept>

namespace gmd {
static constexpr SV openPrompt = "開く (Tab 補完)";

Editor::Editor(std::string name) : file(std::move(name)), doc(file.read()) {
    ui.filename = file.name;
}

void Editor::resize(int columns, int height) {
    desiredX = -1;
    mouse = {};
    view.resize(doc, columns, height);
    if (ui.question) ui.question->draft.wrap = doc.wrap;
}

void Editor::cancel() {
    if (ui.dictionary) { ui.dictionary.reset(); return; }
    if (ui.question && ui.question->visible) {
        if (ui.question->apply != Question::Apply::None) ui.question->apply = Question::Apply::None;
        else ui.question.reset();
        return;
    }
    if (ui.insert.active()) { ui.insert = {}; return; }
    if (ui.exporting.job && mode == Mode::Edit && !ui.help) {
        ui.exporting.job.reset();
        output.reset();
        ui.message = "書き出しを中止しました";
        return;
    }
    ui.completion = {};
    if (ui.exporting.active || mode == Mode::ExportPath || mode == Mode::OverwriteExport) {
        ui.exporting.active = false;
        mode = Mode::Edit;
        output.reset();
        ui.prompt.clear();
        ui.message.clear();
        ui.input.clear();
        ui.inputByte = 0;
        return;
    }
    if (mode == Mode::Search) doc.cursor = searchOrigin;
    bool opening = mode == Mode::Open || mode == Mode::ConfirmOpen || !openAfterSave.empty();
    openAfterSave.clear();
    mode = Mode::Edit;
    ui.input.clear();
    ui.inputByte = 0;
    ui.prompt.clear();
    ui.message.clear();
    ui.match.reset();
    if (!ui.help && !opening) doc.mark.reset();
    ui.help = false;
    quitAfterSave = false;
}

void Editor::cut(Pos a, Pos b, bool append) {
    if (a == b) return;
    if (!append) killBuffer = {};
    killBuffer.text += doc.slice(a, b);
    editBody(a, b, "");
}

void Editor::openFile(bool confirmed) {
    mode = Mode::Open;
    ui.prompt = openPrompt;
    ui.message.clear();
    if (ui.input.empty()) { cancel(); return; }
    ui.inputByte = ui.input.size();
    try {
        File candidate(ui.input);
        if (!candidate.exists()) throw std::runtime_error("ファイルが見つかりません");
        if (doc.dirty() && !confirmed) {
            mode = Mode::ConfirmOpen;
            ui.prompt.clear();
            ui.message = "変更を保存して開きますか？  y 保存  /  n 破棄  /  C-g 戻る";
            return;
        }
        // Validate the new text before releasing the current document and its undo history.
        Document next(candidate.read());
        next.wrap = doc.wrap;
        file = std::move(candidate);
        doc = std::move(next);
        ui.filename = file.name;
        ui.question.reset();
        ui.match.reset();
        ui.prompt.clear();
        ui.input.clear();
        ui.inputByte = 0;
        mode = Mode::Edit;
        view.resetDocument();
    } catch (const std::exception& e) {
        ui.message = e.what();
    }
}

void Editor::save(bool as, bool quit) {
    quitAfterSave = quit;
    if (as || file.name.empty()) {
        mode = Mode::SaveAs;
        ui.input.clear();
        ui.inputByte = 0;
        ui.prompt = "新規保存先";
    } else writeFile();
}

void Editor::writeFile() {
    bool as = mode == Mode::SaveAs;
    mode = Mode::Edit;
    ui.prompt.clear();
    try {
        if (as) {
            if (ui.input.empty()) { cancel(); return; }
            File candidate(ui.input);
            if (candidate.exists()) throw std::runtime_error("同名のファイルがあります。別名を指定してください");
            candidate.save(doc.contents());
            file = std::move(candidate);
        } else if (doc.dirty() || !file.exists()) file.save(doc.contents());
        doc.didSave();
        ui.filename = file.name;
        ui.message = "保存しました  " + file.name;
        exiting = quitAfterSave;
        if (!openAfterSave.empty()) {
            ui.input = std::exchange(openAfterSave, {});
            openFile(true);
        }
    } catch (const std::exception& e) {
        openAfterSave.clear();
        ui.message = e.what();
    }
    quitAfterSave = false;
}

void Editor::toggleTask() {
    const size_t i = doc.cursor.line;
    auto& s = doc[i].text;
    auto mark = listMark(s);
    if (!mark || !mark->box || doc[i].in.marker) {
        ui.message = "チェック項目の行で C-x t を押してください";
        return;
    }
    auto n = *mark->box;
    doc.edit({i,n}, {i,n+1}, s[n] == ' ' ? "x" : " ", false, doc.cursor);
}

void Editor::prefix(int code) {
    mode = Mode::Edit;
    switch (code) {
    case ctrl('f'):
        if (ui.exporting.job) { ui.message = "書き出し中です。C-g で中止できます"; break; }
        mode = Mode::Open;
        ui.prompt = openPrompt;
        ui.input.clear();
        ui.inputByte = 0;
        break;
    case ctrl('s'): save(false, false); break;
    case ctrl('w'): save(true, false); break;
    case ctrl('c'):
        if (ui.exporting.job) ui.message = "書き出し中です。C-g で中止できます";
        else if (doc.dirty()) {
            mode = Mode::Quit;
            ui.message = "保存して終了しますか？  y 保存  /  n 破棄  /  C-g 戻る";
        } else exiting = true;
        break;
    case 'u': if (!doc.undo()) ui.message = "これ以上戻せません"; break;
    case 'r': if (!doc.redo()) ui.message = "これ以上やり直せません"; break;
    case 'h': doc.mark = doc.end(); doc.cursor = {}; break;
    case ' ': doc.mark = doc.cursor; ui.message = "マークを設定しました"; break;
    case 't': toggleTask(); break;
    case 'T': openQuestion(Request::Translate); break;
    case 'a': openQuestion(Request::Edit); break;
    case 'i': case 'I': context(code == 'I'); break;
    case 'd':
        ui.dictionary = lookupDictionary(doc);
        if (!ui.dictionary) ui.message = "調べたい単語にカーソルを置くか、範囲を選択してください";
        break;
    case 'e':
        if (ui.exporting.job) { ui.message = "書き出し中です。C-g で中止できます"; break; }
        try { ui.exporting.open(doc.contents()); }
        catch (const std::exception& e) { ui.message = e.what(); }
        break;
    case 'q':
        if (ui.question) ui.question->visible = true;
        else ui.message = "C-x i で質問、C-x a でAI編集、C-x T で翻訳できます";
        break;
    case ctrl('h'): case '?': ui.help = true; ui.helpOffset = 0; break;
    default: ui.message = "未定義のキーです。C-x C-h または F1 でヘルプ"; break;
    }
}

void Editor::search(bool repeat) {
    if (repeat && ui.input.empty()) {
        ui.input = savedQuery;
        ui.inputByte = ui.input.size();
    }
    ui.prompt = direction > 0 ? "検索 →" : "検索 ←";
    if (ui.input.empty()) {
        ui.match.reset();
        doc.cursor = searchOrigin;
        return;
    }
    const auto start = repeat && ui.match ? ui.match->first : searchOrigin;
    const bool forward = direction > 0;
    bool skip = repeat && ui.match.has_value();
    size_t i = start.line;
    for (size_t n = 0; n <= doc.size(); ++n) {
        const auto& s = doc[i].text;
        size_t hit;
        if (forward) {
            hit = s.find(ui.input, n ? 0 : start.byte + skip);
        } else {
            hit = !n && skip && !start.byte ? SV::npos :
                s.rfind(ui.input, n ? SV::npos : start.byte - skip);
        }
        if (hit != SV::npos) {
            auto& layout = doc.layout(i);
            size_t idx = layout.at(hit);
            if (layout.stops[idx].byte > hit) --idx;
            Pos a{i, layout.stops[idx].byte}, b = doc.snap({i, hit + ui.input.size()});
            doc.cursor = a;
            ui.match = {a, b};
            return;
        }
        i = forward ? (i + 1) % doc.size() : (i ? i - 1 : doc.size() - 1);
    }
    ui.match.reset();
    doc.cursor = searchOrigin;
    ui.prompt = "該当なし";
}

void Editor::prompt(const Key& k) {
    bool choosing = !ui.completion.items.empty();
    bool backwards = k.code == BackTab || (choosing && (k.code == Up || k.code == ctrl('p')));
    bool forwards = k.code == '\t' || (choosing && (k.code == Down || k.code == ctrl('n')));
    if (mode != Mode::Search && (forwards || backwards)) {
        try {
            ui.completion.complete(ui.input, ui.inputByte, backwards);
        } catch (const std::exception& e) {
            ui.completion = {};
            ui.message = e.what();
        }
        return;
    }
    ui.completion = {};
    if (k.code == '\r' || k.code == '\n') {
        // Accept a directory without ending the path prompt or writing anything.
        if (mode != Mode::Search && !ui.input.empty()) {
            if (ui.input == "~") ui.input += '/';
            if (isDirectory(ui.input)) {
                if (!ui.input.ends_with('/')) ui.input += '/';
                ui.inputByte = ui.input.size();
                return;
            }
        }
        if (mode == Mode::Open) openFile();
        else if (mode == Mode::SaveAs) writeFile();
        else if (mode == Mode::ExportPath) writeExport();
        else {
            if (!ui.input.empty()) savedQuery = ui.input;
            mode = Mode::Edit;
            ui.prompt.clear();
            ui.match.reset();
        }
        return;
    }
    if (mode == Mode::Search && (k.code == ctrl('s') || k.code == ctrl('r'))) {
        direction = k.code == ctrl('s') ? 1 : -1;
        search(true);
        return;
    }
    auto& s = ui.input;
    auto& p = ui.inputByte;
    Layout l;
    l.reset(s, INT_MAX);
    size_t i = l.at(p);
    size_t prev = i ? l.stops[i-1].byte : 0;
    size_t next = i+1 < l.stops.size() ? l.stops[i+1].byte : p;
    switch (k.code) {
    case ctrl('b'): case Left: p = prev; return;
    case ctrl('f'): case Right: p = next; return;
    case ctrl('a'): case Home: p = 0; return;
    case ctrl('e'): case End: p = s.size(); return;
    case ctrl('h'): case 127: s.erase(prev, p - prev); p = prev; break;
    case ctrl('d'): case Delete: s.erase(p, next - p); break;
    case ctrl('u'): s.erase(0, p); p = 0; break;
    case ctrl('k'): s.erase(p); break;
    default: {
        if (!k.printable() && k.code != Paste && k.code != ctrl('y')) return;
        const auto& value = k.code == ctrl('y') ? killBuffer.text : k.text;
        if (!validText(value) || value.find_first_of("\r\n\033") != SV::npos) return;
        s.insert(p, value);
        p += value.size();
        break;
    }
    }
    l.reset(s, INT_MAX);
    p = l.stops[l.at(p)].byte;
    if (mode == Mode::Search) search(false);
}

void Editor::key(const Key& k) {
    int c = k.code;
    if (c == Dark || c == Light) { view.theme(c == Light); return; }
    if (c == Unknown) return;
    if (k.mouse()) { mouseKey(k); return; }
    mouse = {};
    view.followCursor();
    if (!k.printable() || mode != Mode::Edit || ui.insert.active()) doc.stopTyping();
    if (c != Up && c != Down && c != ctrl('p') && c != ctrl('n')) desiredX = -1;
    bool append = appendKill;
    appendKill = false;
    if (c == ctrl('g')) { cancel(); return; }
    if (c == ctrl('z')) { suspend = true; return; }
    if (ui.dictionary) {
        auto& entry = ui.dictionary->current();
        switch (c) {
        case Left: case ctrl('b'): ui.dictionary->cycle(-1); break;
        case Right: case ctrl('f'): ui.dictionary->cycle(1); break;
        case ctrl('r'):
            if (entry.state == Definition::Failed) {
                entry.offset = 0;
                entry.state = Definition::Idle;
            }
            break;
        case Down: case ctrl('n'): entry.scroll(1); break;
        case Up: case ctrl('p'): entry.scroll(-1); break;
        case PageDown: case ctrl('v'): entry.scroll(entry.pageSize); break;
        case PageUp: case meta('v'): entry.scroll(-entry.pageSize); break;
        case Home: case meta('<'): entry.offset = 0; break;
        case End: case meta('>'): entry.offset = entry.maxOffset(); break;
        case '\r': case '\n': cancel(); break;
        }
        return;
    }
    if (ui.question && ui.question->visible) { questionKey(k); return; }
    if (ui.insert.active()) { ui.message = ui.insert.key(doc, k, killBuffer); return; }
    if (ui.exporting.active) { exportKey(c); return; }
    if (mode == Mode::OverwriteExport) {
        if (c == 'y') writeExport(true);
        else if (c == 'n') {
            output.reset();
            mode = Mode::ExportPath;
            ui.prompt = "出力先 " + ui.exporting.outputLabel();
            ui.message.clear();
        }
        return;
    }
    if (ui.help) {
        // Consume the entire closing chord here, including the Backspace byte in C-x C-h.
        if (mode == Mode::Prefix) cancel();
        else if (c == ctrl('x')) mode = Mode::Prefix;
        else if (c == Down || c == ctrl('n')) ++ui.helpOffset;
        else if (c == Up || c == ctrl('p')) --ui.helpOffset;
        else cancel();
        ui.helpOffset = std::clamp(ui.helpOffset, 0, view.maxHelpOffset());
        return;
    }
    if (mode == Mode::ConfirmOpen) {
        if (c == 'y' || c == 'Y') {
            openAfterSave = std::move(ui.input);
            ui.message.clear();
            mode = Mode::Edit;
            save(false, false);
        } else if (c == 'n' || c == 'N') openFile(true);
        return;
    }
    if (mode == Mode::Quit) {
        if (c == 'y' || c == 'Y') { mode = Mode::Edit; ui.message.clear(); save(false, true); }
        else if (c == 'n' || c == 'N') exiting = true;
        return;
    }
    ui.message.clear();
    if (mode == Mode::Prefix) { prefix(c); return; }
    if (mode == Mode::Open || mode == Mode::Search || mode == Mode::SaveAs || mode == Mode::ExportPath) {
        prompt(k);
        return;
    }
    auto& p = doc.cursor;
    auto [a, b] = doc.region();
    auto insert = [&](std::string text, bool typing = false) {
        editBody(a, b, std::move(text), typing);
    };
    Pos start{p.line, 0}, end{p.line, doc[p.line].text.size()};
    switch (c) {
    case Help: ui.help = true; ui.helpOffset = 0; break;
    case ctrl('x'):
        mode = Mode::Prefix;
        ui.message = "C-x  C-f 開く  a AI編集  i 編集・質問  T 翻訳  d 辞書  C-h / ? ヘルプ  e 書き出し  I 挿入  q 再表示  C-s 保存  C-w 別名保存  C-c 終了";
        break;
    case ctrl('a'): case Home: p = start; break;
    case ctrl('e'): case End: p = end; break;
    case ctrl('b'): case Left: p = doc.step(p, -1); break;
    case ctrl('f'): case Right: p = doc.step(p, 1); break;
    case meta('b'): p = doc.word(p, -1); break;
    case meta('f'): p = doc.word(p, 1); break;
    case meta('@'):
        if (p < end) selectWord({p, doc.step(p, 1)});
        else if (p > start) selectWord({doc.step(p, -1), p});
        break;
    case meta('<'): p = {}; break;
    case meta('>'): p = doc.end(); break;
    case ctrl('p'): case Up: case ctrl('n'): case Down:
        if (desiredX < 0) desiredX = doc.here().x;
        p = doc.vertical(p, c == Up || c == ctrl('p') ? -1 : 1, desiredX);
        break;
    case ctrl('v'): case PageDown: case meta('v'): case PageUp: {
        int step = c == ctrl('v') || c == PageDown ? 1 : -1;
        int x = doc.here().x;
        for (int j = 0; j < std::max(1, view.bodyRows() - 2); ++j) p = doc.vertical(p, step, x);
        view.recenter();
        break;
    }
    case ctrl('l'): view.recenter(); view.invalidate(); break;
    case ctrl('s'): case ctrl('r'):
        mode = Mode::Search;
        direction = c == ctrl('s') ? 1 : -1;
        searchOrigin = p;
        doc.mark.reset();
        ui.input.clear();
        ui.inputByte = 0;
        search(false);
        break;
    case ctrl(' '):
        doc.mark = p;
        ui.message = "マークを設定しました";
        break;
    case ctrl('w'):
        if (a != b) cut(a, b);
        else cut(doc.word(p, -1), p);
        break;
    case meta('w'):
        if (a != b) {
            killBuffer = {doc.slice(a, b)};
            doc.mark.reset();
            ui.message = "コピーしました";
        }
        break;
    case ctrl('k'): cut(p, p == end ? doc.step(p, 1) : end, append); appendKill = true; break;
    case ctrl('u'): cut(start, p); break;
    case meta(127): case meta(ctrl('h')): cut(doc.word(p, -1), p); break;
    case meta('d'): cut(p, doc.word(p, 1)); break;
    case ctrl('y'): if (!killBuffer.text.empty()) insert(killBuffer.text); break;
    case ctrl('d'): case Delete:
        if (a != b) editBody(a, b, "");
        else editBody(p, doc.step(p, 1), "");
        break;
    case ctrl('h'): case 127:
        if (a != b) editBody(a, b, "");
        else editBody(doc.step(p, -1), p, "");
        break;
    case ctrl('_'): if (!doc.undo()) ui.message = "これ以上戻せません"; break;
    case meta('_'): if (!doc.redo()) ui.message = "これ以上やり直せません"; break;
    case '\r':
        if (a == b && continueList()) break;
        [[fallthrough]];
    case '\n': insert(doc.normalize("\n")); break;
    case ctrl('o'): editBody(p, p, doc.normalize("\n"), false, p); break;
    case '\t':
        if (!InsertMenu::suggestion(doc).empty()) ui.insert.open(doc);
        else if (!moveCell(doc, 1) && !indentList(true)) insert("\t");
        break;
    case BackTab:
        if (!moveCell(doc, -1)) indentList(false);
        break;
    case Paste:
        if (!validText(k.text)) ui.message = "UTF-8 テキストのみ貼り付け可能です";
        else if (!k.text.empty()) insert(doc.normalize(k.text));
        break;
    default: if (k.printable()) insert(k.text, true); break;
    }
}
}
