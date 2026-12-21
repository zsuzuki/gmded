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
    if (a == b) {
        a = {i, 0};
        b = {i, line.text.size()};
    }
    ui.question = std::make_unique<Question>(doc, a, b);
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
    using Apply = Question::Apply;
    if (q.apply != Apply::None) {
        if (c == '\r' || c == '\n') applyAnswer();
        else if (c == Up || c == Down || c == ctrl('p') || c == ctrl('n') || c == '\t' || c == BackTab)
            q.apply = q.apply == Apply::Below ? Apply::Replace : Apply::Below;
        return;
    }
    if (q.prefix) {
        q.prefix = false;
        if (c == 'q') {
            q.visible = false;
            doc.mark.reset();
        } else if (c == 'i' && q.stage == Question::Stage::Answer) {
            if (q.answer.find_first_not_of(" \t\r\n") == SV::npos) q.notice = "反映できる回答がありません";
            else q.apply = Apply::Below;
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

void Editor::applyAnswer() {
    auto& q = *ui.question;
    const bool replace = q.apply == Question::Apply::Replace;
    q.apply = Question::Apply::None;
    auto range = doc.resolve(q.source);
    if (!range || q.draft.normalize(doc.slice(range->first, range->second)) != q.quote) {
        q.notice = "引用箇所が変わったため反映できません。M-w でコピーできます";
        return;
    }
    auto [a, b] = *range;
    // A selection ending at column zero includes the preceding line break.
    // Keep that separator so the next paragraph cannot join the answer.
    if (b.line > a.line && b.byte == 0) b = {b.line - 1, doc[b.line - 1].text.size()};
    auto text = doc.normalize(q.answer);
    if (replace) {
        const auto& line = doc[b.line];
        const auto newline = doc.normalize("\n");
        if (b.byte == line.text.size() && !line.eol.empty() && text.ends_with(newline))
            text.resize(text.size() - newline.size());
        doc.edit(a, b, std::move(text), false, a);
    } else {
        doc.insertLines(b.line + 1, std::move(text));
    }
    q.notice.clear();
    q.visible = false;
    view.recenter();
    ui.message = replace ? "引用部分を回答で置き換えました。C-x u で元に戻す"
                         : "引用の下に回答を挿入しました。C-x u で元に戻す";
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
    if (apply != Apply::None) return "↑ ↓ / C-p C-n 選択   Enter 確定   C-g 戻る";
    if (prefix && stage == Stage::Answer) return "C-x   i 本文に反映   q 本文へ   C-g 閉じる";
    if (prefix) return "C-x   q 本文へ   C-g 閉じる";
    if (submitAfterLoad) return "モデル確認後に送信   C-g 中止";
    if (composing()) return "Enter 送信   C-j 改行   Tab モデル   C-x q 本文へ   C-g 閉じる";
    if (stage == Stage::Failed) return "Enter 再編集   C-r モデル再読込   C-g 閉じる";
    if (stage == Stage::Streaming) return "生成中   ↑ ↓ スクロール   C-x q 本文へ   C-g 中止";
    return "C-x i 本文に反映  M-w コピー  Enter 再編集  ↑ ↓ 移動  C-x q 本文へ  C-g 閉じる";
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
