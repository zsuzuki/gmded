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
    if (limit - y >= 5) {
        string title = q.translating() ? "PLaMo 翻訳   " : "oMLX   ";
        if (!q.models.empty()) {
            title += to_string(q.selected + 1) + "/" + to_string(q.models.size()) +
                     "   " + q.models[q.selected];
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
            string title = "質問";
            if (typing && !q.notice.empty()) title += "   " + q.notice;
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
    if (!q.answer.empty()) {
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
        if (q.stage == Question::Stage::Streaming) label += "   生成中…";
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
