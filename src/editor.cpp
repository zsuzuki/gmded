#include "editor.hpp"

#include <algorithm>
#include <climits>
#include <stdexcept>

namespace gmd {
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
    if (ui.question && ui.question->visible) {
        if (ui.question->apply != Question::Apply::None) ui.question->apply = Question::Apply::None;
        else ui.question.reset();
        return;
    }
    if (ui.insert.active()) { ui.insert = {}; return; }
    if (mode == Mode::Search) doc.cursor = searchOrigin;
    mode = Mode::Edit;
    ui.input.clear();
    ui.inputByte = 0;
    ui.prompt.clear();
    ui.message.clear();
    ui.match.reset();
    doc.mark.reset();
    ui.help = false;
    quitAfterSave = false;
}

void Editor::cut(Pos a, Pos b, bool append) {
    if (a == b) return;
    if (!append) killBuffer = {};
    killBuffer.text += doc.slice(a, b);
    doc.edit(a, b, "");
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
    } catch (const std::exception& e) {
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

static bool continueList(Document& doc) {
    const Pos p = doc.cursor;
    const auto& line = doc[p.line];
    if (line.in.marker || line.out.marker) return false;
    const SV text = line.text;
    auto mark = listMark(text);
    if (!mark || p.byte < mark->body || !tableRange(doc, p.line).align.empty()) return false;

    auto body = text.find_first_not_of(" \t", mark->body);
    if (body == SV::npos) {
        // An empty item ends the list, preserving any enclosing quotation.
        doc.edit({p.line, mark->quoteEnd}, {p.line, text.size()}, "");
        return true;
    }
    std::string prefix(text.substr(0, std::min(p.byte, body)));
    if (mark->box) prefix[*mark->box] = ' ';
    if (mark->ordered) {
        // Increment in place to preserve leading zeros and the original delimiter.
        const auto end = prefix.find_first_of(".)", mark->indent);
        size_t n = end;
        while (n > mark->indent && prefix[n-1] == '9') prefix[--n] = '0';
        if (n > mark->indent) ++prefix[n-1];
        else if (end - n < 9) prefix.insert(n, 1, '1');
        else return false; // Markdown list numbers have at most nine digits.
    }
    doc.insert(doc.normalize("\n") + prefix);
    return true;
}

static bool indentList(Document& doc, bool deeper) {
    const auto [a, b] = doc.region();
    const size_t last = b.line > a.line && !b.byte ? b.line - 1 : b.line;
    Pos cursor = doc.cursor;
    auto anchor = doc.mark;
    TableRange table{};
    std::optional<Pos> start;
    Pos end;
    std::string replacement;
    for (size_t i = a.line; i <= last; ++i) {
        const auto& line = doc[i];
        if (line.in.marker || line.out.marker) continue;
        auto item = listMark(line.text);
        if (!item) continue;
        if (i >= table.end) table = tableRange(doc, i);
        if (!table.align.empty()) continue;

        // Work next to the marker, leaving quote prefixes and prior tabs intact.
        Pos at{i, item->indent};
        if (!deeper) {
            if (at.byte == item->quoteEnd) continue;
            if (line.text[at.byte - 1] == '\t') --at.byte;
            else {
                while (at.byte && item->indent - at.byte < TabWidth && line.text[at.byte - 1] == ' ')
                    --at.byte;
                // In ">- item" the first added space doubles as the optional quote space.
                if (item->indent - at.byte < TabWidth) at.byte = std::max(at.byte, item->quoteEnd);
            }
        }
        // Keep a single undo step, copying only the text between changed indents.
        if (!start) start = at;
        else replacement += doc.slice(end, at);
        if (deeper) replacement.append(TabWidth, ' ');
        end = {i, item->indent};
        auto adjust = [&](Pos& p) {
            if (p.line != i || p.byte < at.byte) return;
            if (deeper) p.byte += TabWidth;
            else p.byte -= std::min(p.byte, end.byte) - at.byte;
        };
        adjust(cursor);
        if (anchor) adjust(*anchor);
    }
    if (!start) return false;
    doc.edit(*start, end, std::move(replacement), false, cursor);
    doc.mark = anchor;
    return true;
}

void Editor::prefix(int code) {
    mode = Mode::Edit;
    switch (code) {
    case ctrl('s'): save(false, false); break;
    case ctrl('w'): save(true, false); break;
    case ctrl('c'):
        if (doc.dirty()) {
            mode = Mode::Quit;
            ui.message = "保存して終了しますか？  y 保存  /  n 破棄  /  C-g 戻る";
        } else exiting = true;
        break;
    case 'u': if (!doc.undo()) ui.message = "これ以上戻せません"; break;
    case 'r': if (!doc.redo()) ui.message = "これ以上やり直せません"; break;
    case 'h': doc.mark = doc.end(); doc.cursor = {}; break;
    case ' ': doc.mark = doc.cursor; ui.message = "マークを設定しました"; break;
    case 't': toggleTask(); break;
    case 'i': case 'I': context(code == 'I'); break;
    case 'q':
        if (ui.question) ui.question->visible = true;
        else ui.message = "本文で C-x i を押すと選択範囲か現在行を引用して質問できます";
        break;
    case '?': ui.help = true; ui.helpOffset = 0; break;
    default: ui.message = "未定義のキーです。F1 でヘルプ"; break;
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
    if (k.code == '\r' || k.code == '\n') {
        if (mode == Mode::SaveAs) writeFile();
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
    if (ui.question && ui.question->visible) { questionKey(k); return; }
    if (ui.insert.active()) { ui.message = ui.insert.key(doc, k, killBuffer); return; }
    if (ui.help) {
        if (c == Down || c == ctrl('n')) ++ui.helpOffset;
        else if (c == Up || c == ctrl('p')) --ui.helpOffset;
        else cancel();
        ui.helpOffset = std::clamp(ui.helpOffset, 0, view.maxHelpOffset());
        return;
    }
    if (mode == Mode::Quit) {
        if (c == 'y' || c == 'Y') { mode = Mode::Edit; ui.message.clear(); save(false, true); }
        else if (c == 'n' || c == 'N') exiting = true;
        return;
    }
    ui.message.clear();
    if (mode == Mode::Prefix) { prefix(c); return; }
    if (mode == Mode::Search || mode == Mode::SaveAs) { prompt(k); return; }
    auto& p = doc.cursor;
    auto [a, b] = doc.region();
    Pos start{p.line, 0}, end{p.line, doc[p.line].text.size()};
    switch (c) {
    case Help: ui.help = true; ui.helpOffset = 0; break;
    case ctrl('x'):
        mode = Mode::Prefix;
        ui.message = "C-x  i 編集・質問  I 挿入  q 質問画面  C-s 保存  C-w 別名保存  C-c 終了  ? ヘルプ";
        break;
    case ctrl('a'): case Home: p = start; break;
    case ctrl('e'): case End: p = end; break;
    case ctrl('b'): case Left: p = doc.step(p, -1); break;
    case ctrl('f'): case Right: p = doc.step(p, 1); break;
    case meta('b'): p = doc.word(p, -1); break;
    case meta('f'): p = doc.word(p, 1); break;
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
    case ctrl('y'): if (!killBuffer.text.empty()) doc.insert(killBuffer.text); break;
    case ctrl('d'): case Delete:
        if (a != b) doc.edit(a, b, "");
        else doc.edit(p, doc.step(p, 1), "");
        break;
    case ctrl('h'): case 127:
        if (a != b) doc.edit(a, b, "");
        else doc.edit(doc.step(p, -1), p, "");
        break;
    case ctrl('_'): if (!doc.undo()) ui.message = "これ以上戻せません"; break;
    case meta('_'): if (!doc.redo()) ui.message = "これ以上やり直せません"; break;
    case '\r':
        if (a == b && continueList(doc)) break;
        [[fallthrough]];
    case '\n': doc.insert(doc.normalize("\n")); break;
    case ctrl('o'): doc.edit(p, p, doc.normalize("\n"), false, p); break;
    case '\t':
        if (!InsertMenu::suggestion(doc).empty()) ui.insert.open(doc);
        else if (!moveCell(doc, 1) && !indentList(doc, true)) doc.insert("\t");
        break;
    case BackTab:
        if (!moveCell(doc, -1)) indentList(doc, false);
        break;
    case Paste:
        if (!validText(k.text)) ui.message = "UTF-8 テキストのみ貼り付け可能です";
        else if (!k.text.empty()) doc.insert(doc.normalize(k.text));
        break;
    default: if (k.printable()) doc.insert(k.text, true); break;
    }
}
}
