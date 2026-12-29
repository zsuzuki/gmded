#include "view.hpp"

#include <algorithm>
#include <iterator>

namespace gmd {
using std::string;
using std::to_string;

void View::questionPage(std::vector<string>& screen, Question& q) {
    const int limit = rows - 1, w = q.draft.wrap;
    int y = margin;
    auto one = [&](SV text, int style) {
        Rich r;
        r.add(clip(text, w), style);
        Layout l;
        l.reset(r.text, w);
        screen[y++] = paint(r, l, w, left).front();
    };
    if (q.edit && q.stage == Question::Stage::Answer) {
        auto& p = q.edit->preview;
        int space = limit - y;
        if (space >= 6) {
            one("AI編集   " + p.title + "   " + q.model(), Bold | Teal);
            --space;
        }
        const bool both = space >= 4;
        int page = both ? (space - 2) / 2 : std::max(1, space - 1);
        int span = w >= 6 ? w - 2 : w;
        if (p.rows.width != span) {
            p.rows = {span, wrapLines(p.before, span), wrapLines(p.after, span)};
            if (p.before.empty()) p.rows.before.clear();
        }
        const auto& before = p.rows.before;
        const auto& after = p.rows.after;
        int count = static_cast<int>(std::max(before.size(), after.size()));
        q.pageSize = page;
        q.maxOffset = std::max(0, count - page);
        q.offset = std::min(q.offset, q.maxOffset);
        auto pane = [&](string label, bool changed) {
            const auto& lines = changed ? after : before;
            int ink = changed ? Teal : Gold;
            if (space > 1) {
                if (q.maxOffset) label += "   " + to_string(q.offset + 1) + "–" + to_string(q.offset + page) + "/" + to_string(count);
                one(label, Bold | ink);
            }
            for (int i = 0; i < page && q.offset + i < static_cast<int>(lines.size()); ++i) {
                size_t row = q.offset + i;
                bool differs = row >= before.size() || row >= after.size() || before[row] != after[row];
                string marker = differs ? (changed ? "+ " : "- ") : "  ";
                one((w >= 6 ? marker : "") + lines[row], differs ? (changed ? Bright : Gold) : Muted);
            }
        };
        if (both) {
            pane(p.before.empty() ? "変更前   文書の先頭に追加" : "変更前", false);
            if (y + 1 + page < limit) ++y;
        }
        pane("変更後", true);
        return;
    }
    if (limit - y >= 5) {
        string title = q.edit ? "AI編集   " : q.translating() ? "PLaMo 翻訳   " : "oMLX   ";
        if (!q.models.empty()) {
            if (!q.edit || q.edit->step != AIEdit::Step::Translate)
                title += to_string(q.selected + 1) + "/" + to_string(q.models.size()) + "   ";
            title += q.model();
        } else if (q.stage == Question::Stage::Models) title += "モデルを確認中…";
        else title += "モデルを確認できません";
        one(title, Bold | Teal);
    }

    if (limit - y >= 5) {
        int span = std::max(1, w - 2);
        if (q.quoteWidth != span) {
            q.quoteWidth = span;
            q.quoteRows = wrapLines(q.quote, span);
        }
        int count = static_cast<int>(q.quoteRows.size());
        int n = std::min(count, std::max(1, (limit - y) / (q.composing() ? 2 : 4)));
        int start = 0;
        if (q.composing()) {
            q.pageSize = n;
            q.maxOffset = count - n;
            q.offset = start = std::min(q.offset, q.maxOffset);
        }
        string label = q.translating() ? "原文" : "引用";
        if (q.edit) label = string(q.edit->scope()) + "   Marp 設定は文書の先頭が対象";
        if (count > n) {
            label += "   " + to_string(start + 1) + "–" + to_string(start + n) + "/" + to_string(count);
            if (q.composing()) label += "   M-v / C-v";
        }
        one(label, Muted | Bold);
        for (int i = 0; i < n; ++i) one("│ " + q.quoteRows[start+i], Muted);
        if (limit - y >= 5) ++y;
    }

    if (q.translating()) {
        if (q.composing() || limit - y > 1) one(q.targetLang == "en" ? "訳先   英語" : "訳先   日本語", Bold | Gold);
        if (q.composing()) return;
    } else {
        bool typing = q.composing();
        if (limit - y >= (typing ? 2 : 4)) {
            string title = q.edit ? "編集指示" : "質問";
            if (typing && !q.notice.empty()) title += "   " + q.notice;
            else if (typing && q.edit && !q.draft.characterCount())
                title += q.edit->table ? "   例  1列目と2列目を入れ替えて" :
                         q.quote.empty() ? "   例  この文書を Marp 対応にして" : "   例  この文章を箇条書きにして";
            one(title, Bold | Gold);
        }
        std::vector<string> questions;
        int point = 0;
        auto here = q.draft.here();
        for (size_t i = 0; i < q.draft.size(); ++i) {
            const bool current = i == q.draft.cursor.line;
            if (current) point = static_cast<int>(questions.size()) + here.row;
            Rich line;
            line.background = typing && current ? Active : 0;
            line.add(q.draft[i].text, Bright);
            auto visual = paint(line, q.draft.layout(i), w, left, typing && current);
            questions.insert(questions.end(), std::make_move_iterator(visual.begin()), std::make_move_iterator(visual.end()));
        }
        if (typing) {
            int start = std::max(0, point - (limit - y) + 1);
            cx = std::min(cols - 1, left + here.x);
            cy = y + point - start;
            for (size_t i = start; i < questions.size() && y < limit; ++i) screen[y++] = questions[i];
            return;
        }
        int show = std::min(static_cast<int>(questions.size()), std::max(0, (limit - y - 2) / 2));
        for (int i = 0; i < show; ++i) screen[y++] = questions[i];
        if (limit - y >= 5) ++y;
    }

    std::vector<string> answer;
    if (!q.edit && !q.answer.empty()) {
        Document response(q.answer);
        response.wrap = w;
        Markdown md;
        Layout l;
        for (size_t i = 0; i < response.size(); ++i) {
            Rich r;
            if (q.translating()) r.add(response[i].text, Bright);
            else r = md.render(response, i);
            l.reset(r.text, w);
            auto visual = paint(r, l, w, left);
            answer.insert(answer.end(), std::make_move_iterator(visual.begin()), std::make_move_iterator(visual.end()));
        }
    }
    bool failed = q.stage == Question::Stage::Failed;
    if (limit - y > 1) {
        string label = failed ? "エラー" : q.translating() ? "訳文" : "回答";
        if (q.edit && !failed) label = q.edit->step == AIEdit::Step::Plan ? "操作を判定中…" :
                                      q.edit->step == AIEdit::Step::Translate ? "翻訳中…" : "書き換え中…";
        else if (q.stage == Question::Stage::Streaming) label += "   生成中…";
        if (!failed && !q.notice.empty()) label += "   " + q.notice;
        one(label, Bold | (failed ? Peach : Teal));
    }
    if (failed) {
        Rich error;
        error.add(q.notice, Peach);
        Layout l;
        l.reset(error.text, w);
        for (auto& row : paint(error, l, w, left)) if (y < limit) screen[y++] = row;
    }
    q.pageSize = std::max(1, limit - y);
    q.maxOffset = std::max(0, static_cast<int>(answer.size()) - q.pageSize);
    q.offset = q.follow ? q.maxOffset : std::min(q.offset, q.maxOffset);
    for (size_t i = q.offset; i < answer.size() && y < limit; ++i) screen[y++] = answer[i];
    if (q.apply != Question::Apply::None) {
        const int height = std::min(3, limit);
        popup(screen, "回答を本文に反映", {"引用の下に挿入", "引用部分を置き換え"},
              q.apply == Question::Apply::Below ? 0 : 1, left, limit - height, height);
    }
}
}
