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
    openQuestion(Request::Ask);
}

void Editor::openQuestion(Request kind) {
    if (requesting()) {
        ui.message = "oMLX に問い合わせ中です。C-x q で表示できます";
        return;
    }
    auto [a,b] = doc.region();
    std::optional<AIEdit> edit;
    if (kind == Request::Edit) {
        edit.emplace(doc);
        a = edit->start;
        b = edit->end;
    } else if (a == b) {
        a = {doc.cursor.line, 0};
        b = {a.line, doc[a.line].text.size()};
    }
    auto q = std::make_unique<Question>(doc, a, b);
    q->edit = std::move(edit);
    if (kind == Request::Translate) {
        if (q->quote.find_first_not_of(" \r\n\t") == SV::npos) {
            ui.message = "翻訳する文章を選択するか、本文のある行に移動してください";
            return;
        }
        if (q->quote.find("<|plamo:") != SV::npos) {
            ui.message = "原文に PLaMo の予約文字列 <|plamo: が含まれています";
            return;
        }
        std::string eastAsian;
        q->targetLang = recognizeLanguage(q->quote, eastAsian) == "ja-JP" ? "en" : "ja";
    }
    q->draft.wrap = doc.wrap;
    ui.question = std::move(q);
}

bool Editor::advanceQuestion() {
    if (!requesting()) return false;
    auto& q = *ui.question;
    bool changed = q.advance();
    if (q.edit && q.stage == Question::Stage::Answer) {
        try {
            q.edit->finish(doc, q);
        } catch (const std::exception& e) {
            q.notice = e.what();
            q.stage = Question::Stage::Failed;
        }
        q.answer.clear();
        return true;
    }
    return changed && (q.visible || !q.running());
}

void Editor::questionKey(const Key& k) {
    auto& q = *ui.question;
    int c = k.code;
    using Apply = Question::Apply;
    if (q.edit && q.stage == Question::Stage::Answer && !q.prefix && c == '\r') {
        auto& p = q.edit->preview;
        if (doc.revision() != q.edit->revision) {
            q.notice = "本文が変更されました。C-g で閉じてやり直してください";
            q.stage = Question::Stage::Failed;
            return;
        }
        doc.edit(p.start, p.end, std::move(p.after), false, p.start);
        ui.question.reset();
        view.recenter();
        ui.message = "AI編集を適用しました。C-x u で元に戻す";
        return;
    }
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
        } else if (c == 'i' && !q.edit && q.stage == Question::Stage::Answer) {
            if (q.answer.find_first_not_of(" \t\r\n") == SV::npos) q.notice = "反映できる回答がありません";
            else if (q.translating()) {
                q.apply = Apply::Replace;
                applyAnswer();
            } else q.apply = Apply::Below;
        } else if (q.composing() && c == 'u') q.draft.undo();
        else if (q.composing() && c == 'r') q.draft.redo();
        return;
    }
    if (c == ctrl('x')) { q.draft.stopTyping(); q.prefix = true; return; }
    if (c == meta('w') && !q.edit && !q.answer.empty()) {
        killBuffer = {doc.normalize(q.answer)};
        q.notice = q.translating() ? "訳文をコピーしました" : "回答をコピーしました";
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
        q.notice = "原文が変わったため反映できません。M-w でコピーできます";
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
    if (q.translating()) ui.message = "原文を訳文で置き換えました。C-x u で元に戻す";
    else ui.message = replace ? "引用部分を回答で置き換えました。C-x u で元に戻す"
                              : "引用の下に回答を挿入しました。C-x u で元に戻す";
}

void Question::submit() {
    if (!translating() && draft.contents().find_first_not_of(" \r\n\t") == SV::npos) {
        notice = edit ? "編集指示を入力してください" : "質問を入力してください";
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
    if (edit) {
        if (prefix) return "C-x   q 本文へ   C-g 閉じる";
        if (stage == Stage::Answer) return "Enter 適用   r 指示を修正   ↑ ↓ 移動   C-x q 本文へ   C-g 取消";
        if (stage == Stage::Streaming) return "AI編集中   C-x q 本文へ   C-g 中止";
        if (composing() && !submitAfterLoad) return "Enter 編集案を作成   Tab モデル   C-j 改行   C-x q 本文へ   C-g 取消";
    }
    if (apply != Apply::None) return "↑ ↓ / C-p C-n 選択   Enter 確定   C-g 戻る";
    if (translating() && stage == Stage::Answer) {
        if (prefix) return "C-x   i 訳文で置き換え   q 本文へ   C-g 閉じる";
        return "C-x i 訳文で置き換え  M-w コピー  Enter 訳先変更  C-x q 本文へ  C-g 閉じる";
    }
    if (prefix && stage == Stage::Answer) return "C-x   i 本文に反映   q 本文へ   C-g 閉じる";
    if (prefix) return "C-x   q 本文へ   C-g 閉じる";
    if (submitAfterLoad) return "モデル確認後に送信   C-g 中止";
    if (translating() && composing()) return "← → 訳先   Enter 翻訳   Tab モデル   C-x q 本文へ   C-g 閉じる";
    if (translating() && stage == Stage::Failed) return "Enter 戻る   C-r モデル再読込   C-g 閉じる";
    if (composing()) return "Enter 送信   C-j 改行   Tab モデル   C-x q 本文へ   C-g 閉じる";
    if (stage == Stage::Failed) return "Enter 再編集   C-r モデル再読込   C-g 閉じる";
    if (stage == Stage::Streaming) return "生成中   ↑ ↓ スクロール   C-x q 本文へ   C-g 中止";
    return "C-x i 本文に反映  M-w コピー  Enter 再編集  ↑ ↓ 移動  C-x q 本文へ  C-g 閉じる";
}

void Question::key(const Key& k, SV yank) {
    int c = k.code;
    if (submitAfterLoad) return;
    if (edit && !running() && (c == ctrl('r') || (!composing() && (c == 'r' || c == '\r')))) {
        edit->step = AIEdit::Step::Plan;
        edit->language.clear();
        edit->preview = {};
        answer.clear();
    }
    if (c == ctrl('r') && !running()) {
        models.clear();
        if (translating()) answer.clear();
        selected = 0;
        offset = 0;
        notice.clear();
        stage = Stage::Models;
        return;
    }
    int dy = 0;
    if (c == PageDown || c == ctrl('v')) dy = pageSize;
    if (c == PageUp || c == meta('v')) dy = -pageSize;
    if (!composing() || translating()) {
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
            if (translating()) answer.clear();
            stage = models.empty() ? Stage::Models : Stage::Compose;
            notice.clear();
            offset = 0;
        }
        return;
    }
    if (!k.printable()) draft.stopTyping();
    notice.clear();
    if (c == '\r') { submit(); return; }
    if (c == '\t' || c == BackTab) {
        if (!models.empty()) selected = (selected + (c == BackTab ? models.size() - 1 : 1)) % models.size();
        return;
    }
    if (translating()) {
        if (c == Left || c == Right || c == ctrl('b') || c == ctrl('f'))
            targetLang = targetLang == "ja" ? "en" : "ja";
        return;
    }
    auto& p = draft.cursor;
    const Pos start{p.line,0}, end{p.line,draft[p.line].text.size()};
    switch (c) {
    case '\n': draft.insert("\n"); break;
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
