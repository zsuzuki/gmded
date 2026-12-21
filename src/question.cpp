#include "editor.hpp"

#include <algorithm>

namespace gmd {
void Editor::context(bool insertOnly) {
    auto [a,b] = doc.region();
    const size_t i = doc.cursor.line;
    const auto& line = doc[i];
    if (a == b) doc.mark.reset();
    if (insertOnly || line.in.marker || line.out.marker ||
        (a == b && InsertMenu::isInsertionPoint(doc)) || !tableRange(doc,i).align.empty()) {
        ui.message = ui.insert.openContext(doc, killBuffer);
        return;
    }
    if (requesting()) {
        ui.message = "oMLX に問い合わせ中です。C-x q で表示できます";
        return;
    }
    ui.question = std::make_unique<Question>(a == b ? line.text : doc.slice(a, b));
    ui.question->draft.wrap = doc.wrap;
}

bool Editor::advanceQuestion() {
    if (!requesting()) return false;
    auto& q = *ui.question;
    bool changed = q.advance();
    return changed && (q.visible || !q.running());
}

void Editor::questionKey(const Key& k) {
    auto& q = *ui.question;
    int c = k.code;
    if (q.prefix) {
        q.prefix = false;
        if (c == 'q') {
            q.visible = false;
            doc.mark.reset();
        } else if (q.composing() && c == 'u') q.draft.undo();
        else if (q.composing() && c == 'r') q.draft.redo();
        return;
    }
    if (c == ctrl('x')) { q.draft.stopTyping(); q.prefix = true; return; }
    if (c == meta('w') && !q.answer.empty()) {
        killBuffer = {doc.normalize(q.answer)};
        q.notice = "回答をコピーしました";
        return;
    }
    q.key(k, killBuffer.text);
}

void Question::submit() {
    if (draft.contents().find_first_not_of(" \r\n\t") == SV::npos) {
        notice = "質問を入力してください";
        return;
    }
    if (stage == Stage::Models) { submitAfterLoad = true; return; }
    answer.clear();
    notice.clear();
    offset = 0;
    follow = true;
    stage = Stage::Streaming;
}

SV Question::controls() const {
    if (prefix) return "C-x   q 本文へ   C-g 閉じる";
    if (submitAfterLoad) return "モデル確認後に送信   C-g 中止";
    if (composing()) return "Enter 送信   C-j 改行   Tab モデル   C-x q 本文へ   C-g 閉じる";
    if (stage == Stage::Failed) return "Enter 再編集   C-r モデル再読込   C-g 閉じる";
    if (stage == Stage::Streaming) return "生成中   ↑ ↓ スクロール   C-x q 本文へ   C-g 中止";
    return "↑ ↓ スクロール   M-w コピー   Enter 再編集   C-x q 本文へ   C-g 閉じる";
}

void Question::key(const Key& k, SV yank) {
    int c = k.code;
    if (submitAfterLoad) return;
    if (c == ctrl('r') && !running()) {
        models.clear();
        selected = 0;
        offset = 0;
        notice.clear();
        stage = Stage::Models;
        return;
    }
    int dy = 0;
    if (c == PageDown || c == ctrl('v')) dy = pageSize;
    if (c == PageUp || c == meta('v')) dy = -pageSize;
    if (!composing()) {
        if (c == Down || c == ctrl('n')) dy = 1;
        if (c == Up || c == ctrl('p')) dy = -1;
        if (c == Home || c == meta('<')) dy = -maxOffset;
        if (c == End || c == meta('>')) dy = maxOffset;
    }
    if (dy) {
        offset = std::clamp(offset + dy, 0, maxOffset);
        follow = offset == maxOffset;
        return;
    }
    if (!composing()) {
        if (stage != Stage::Streaming && (c == '\r' || c == 'r')) {
            stage = models.empty() ? Stage::Models : Stage::Compose;
            notice.clear();
            offset = 0;
        }
        return;
    }
    if (!k.printable()) draft.stopTyping();
    notice.clear();
    auto& p = draft.cursor;
    const Pos start{p.line,0}, end{p.line,draft[p.line].text.size()};
    switch (c) {
    case '\r': submit(); break;
    case '\n': draft.insert("\n"); break;
    case '\t': case BackTab:
        if (!models.empty()) selected = (selected + (c == BackTab ? models.size() - 1 : 1)) % models.size();
        break;
    case ctrl('a'): case Home: p = start; break;
    case ctrl('e'): case End: p = end; break;
    case ctrl('b'): case Left: p = draft.step(p, -1); break;
    case ctrl('f'): case Right: p = draft.step(p, 1); break;
    case meta('b'): p = draft.word(p, -1); break;
    case meta('f'): p = draft.word(p, 1); break;
    case ctrl('n'): case Down: p = draft.vertical(p, 1, draft.here().x); break;
    case ctrl('p'): case Up: p = draft.vertical(p, -1, draft.here().x); break;
    case ctrl('h'): case 127: draft.edit(draft.step(p,-1), p, ""); break;
    case ctrl('d'): case Delete: draft.edit(p, draft.step(p,1), ""); break;
    case ctrl('u'): draft.edit(start, p, ""); break;
    case ctrl('k'): draft.edit(p, p == end ? draft.step(p,1) : end, ""); break;
    case ctrl('_'): draft.undo(); break;
    case meta('_'): draft.redo(); break;
    case ctrl('y'): case Paste: {
        SV value = c == Paste ? SV(k.text) : yank;
        if (validText(value)) draft.insert(draft.normalize(value));
        break;
    }
    default: if (k.printable()) draft.insert(k.text, true); break;
    }
}
}
