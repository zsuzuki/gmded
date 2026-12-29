#include "view.hpp"

#include <algorithm>
#include <array>
#include <climits>

namespace gmd {
using std::string;
using std::to_string;

void View::resetDocument() {
    markdown = {};
    top = bottom = {};
    center = false;
    displayed.clear();
    followCursor();
    invalidate();
}

void View::resize(Document& doc, int columns, int height) {
    cols = std::max(1, columns);
    rows = std::max(2, height);
    margin = rows >= 12 ? 1 : 0;
    left = cols >= 16 ? std::max(3, (cols - 96) / 2) : 0;
    doc.wrap = std::max(1, cols - std::max(1, 2 * left));
    displayed.clear();
    followCursor();
    invalidate();
}

void View::theme(bool isLight) {
    if (light == isLight) return;
    light = isLight;
    invalidate();
}

string View::sgr(int style) const {
    static constexpr int dark[] = {
        0, 0xe5edf6, 0x9baec1, 0x506678, 0x66d5c2, 0x8ebcff, 0xffd18a, 0xc6a9fa, 0x90dba7, 0xffac98};
    static constexpr int day[] = {
        0, 0x172c40, 0x586b81, 0x92a2af, 0x00736b, 0x195fa8, 0x94500d, 0x7740ab, 0x28783e, 0xa3371d};
    int fg = (light ? day : dark)[style & 255];
    int bg = 0;
    if (style & Selected) bg = light ? 0xb5e2e2 : 0x385670;
    else if (style & Chip) bg = light ? 0xf1e9e1 : 0x382f39;
    else if (style & Status) bg = light ? 0xe5edf1 : 0x263547;
    else if (style & Active) bg = light ? 0xe8f4f3 : 0x223645;
    else if (style & Panel) bg = light ? 0xf0f3f6 : 0x192331;
    string s = "\033[0";
    if (style & Bold) s += ";1";
    if (style & Italic) s += ";3";
    if (style & Underline) s += ";4";
    if (style & Strike) s += ";9";
    auto rgb = [&](int color) {
        s += to_string(color >> 16) + ";" + to_string(color >> 8 & 255) + ";" + to_string(color & 255);
    };
    if (fg) { s += ";38;2;"; rgb(fg); }
    if (bg) { s += ";48;2;"; rgb(bg); }
    return s + "m";
}

std::vector<string> View::paint(const Rich& r, const Layout& l, int span, int inset, bool active,
                                std::pair<size_t, size_t> highlight) const {
    std::vector<string> result;
    size_t i = 0, run = 0;
    for (int row = 0; row < l.rows(); ++row) {
        string s;
        if (active && inset >= 2) {
            s.append(inset - 2, ' ');
            s += sgr(Teal) + "▎ ";
        } else if (!r.text.empty() || r.background) s.append(inset, ' ');
        int last = -1, x = 0;
        while (i + 1 < l.stops.size() && l.stops[i].row == row) {
            auto& st = l.stops[i];
            while (run + 1 < r.spans.size() && r.spans[run + 1].byte <= st.byte) ++run;
            int style = r.spans[run].style | r.background;
            if (st.byte < highlight.second && st.byte >= highlight.first) style |= Selected;
            if (style != last) {
                s += sgr(style);
                last = style;
            }
            if (x + st.cells <= span) appendVisible(s, l.glyph(r.text, i), st.cells);
            x += st.cells;
            ++i;
        }
        if (r.background && x < span) {
            s += sgr(r.background);
            s.append(span - x, ' ');
        }
        if (!s.empty()) s += "\033[0m";
        result.push_back(std::move(s));
    }
    return result;
}

const std::vector<string>& View::line(const Document& d, const UI& ui, size_t i) {
    const auto& item = d[i];
    auto& c = cache[item.version];
    // Keep the line breaks and hidden markup still under the pointer until release.
    const bool frozen = dragging && !c.rows.empty();
    const bool active = frozen ? c.active : i == d.cursor.line;
    auto [a, b] = ui.dictionary ? ui.dictionary->range : ui.match.value_or(d.region());
    std::optional<std::pair<size_t, size_t>> highlight;
    if (a < b && i >= a.line && (i < b.line || (i == b.line && b.byte)))
        highlight = {i == a.line ? a.byte : 0, i == b.line ? b.byte : item.text.size()};
    const bool raw = frozen ? c.raw : active || highlight;
    const auto tableRevision = !raw && item.text.find('|') != SV::npos ? markdown.tableVersion(d, i) : 0;
    c.frame = frame;
    if (!c.rows.empty() && c.tableRevision == tableRevision && c.raw == raw &&
        c.highlight == highlight && c.active == active)
        return c.rows;
    c.tableRevision = tableRevision;
    c.raw = raw;
    c.active = active;
    c.highlight = highlight;
    auto range = highlight.value_or(std::pair<size_t, size_t>{});
    if (raw) {
        Rich r;
        r.background = active ? Active : 0;
        r.add(item.text, Bright);
        c.rows = paint(r, d.layout(i), d.wrap, left, active, range);
    } else {
        Rich r = markdown.render(d, i);
        Layout layout;
        layout.reset(r.text, d.wrap);
        if (highlight) range = {r.displayByte(range.first), r.displayByte(range.second)};
        c.rows = paint(r, layout, d.wrap, left, false, range);
    }
    return c.rows;
}

void View::documentPage(std::vector<string>& screen, const Document& d, const UI& ui) {
    auto cursor = d.here();
    const auto current = d.cursor.line;
    const auto h = bodyRows();
    auto height = [&](size_t i) { return static_cast<int>(line(d, ui, i).size()); };
    bool above = current < top.line || (current == top.line && cursor.row < top.row);
    int y = cursor.row;
    if (!scrolling && !above) {
        top.row = std::min(top.row, height(top.line) - 1);
        y -= top.row;
        for (size_t i = top.line; i < current && y < h; ++i) y += height(i);
    }
    if (!scrolling && (center || above || y >= h)) {
        int goal = center ? h / 2 : above ? 0 : h - 1;
        top = {current, cursor.row};
        y = 0;
        while (y < goal && (top.line || top.row)) {
            if (!top.row) top.row = height(--top.line);
            int n = std::min(goal - y, top.row);
            top.row -= n;
            y += n;
        }
        center = false;
    }
    cx = std::min(cols - 1, left + cursor.x);
    cursorVisible = false;
    displayed.clear();
    int target = margin;
    for (size_t i = top.line; i < d.size() && target < rows - 1; ++i) {
        const auto& rendered = line(d, ui, i);
        const bool raw = cache.at(d[i].version).raw;
        for (size_t j = i == top.line ? top.row : 0; j < rendered.size() && target < rows - 1; ++j) {
            if (i == current && static_cast<int>(j) == cursor.row) {
                cy = target;
                cursorVisible = !dragging;
            }
            displayed.push_back({{i, static_cast<int>(j)}, raw});
            screen[target++] = rendered[j];
        }
    }
    if (!displayed.empty()) bottom = displayed.back().at;
    std::erase_if(cache, [&](const auto& v) { return v.second.frame + 2 < frame; });
}

string View::footer(const Document& d, const UI& ui) {
    Rich bar;
    bar.background = Status;
    if (ui.question && ui.question->visible) {
        bar.add(clip(" " + string(ui.question->controls()), cols), Teal);
    } else if (!ui.prompt.empty()) {
        string prefix = clip(" " + ui.prompt + " ", std::max(0, cols - 4));
        bar.add(prefix, Teal | Bold);
        int start = width(prefix);
        Layout input;
        input.reset(ui.input, INT_MAX);
        int point = input.stops[input.at(ui.inputByte)].column;
        auto first = input.stops.begin();
        while (first->column < point - (cols - start - 1)) ++first;
        bar.add(clip(SV(ui.input).substr(first->byte), cols - start), Bright);
        cx = start + point - first->column;
        cy = rows - 1;
    } else if (ui.dictionary) {
        const auto& entry = ui.dictionary->current();
        string hint;
        if (std::max(cy, rows - 2 - cy) < 2) hint = string(entry.source) + "  ←→ C-g";
        else if (cols < 27) hint = " ←→ C-g  Wiki(外部)";
        else hint = " C-g 閉じる   ←→ 切替";
        if (entry.state == Definition::Failed) hint = " C-r 再試行  ←→ 切替  C-g 閉じる";
        if (entry.state == Definition::Loading) hint += "   通信中";
        if (entry.maxOffset()) hint += "   C-n / C-p スクロール   C-v / M-v ページ";
        bar.add(clip(hint, cols), Teal | Bold);
    } else if (ui.exporting.active) {
        string hint = rows <= 3 ? string(ui.exporting.item().name) + " " + ui.exporting.label()
                                : "↑↓ 形式  ←→ 言語  Enter 出力先  C-g 中止";
        bar.add(clip(" " + hint, cols), Teal | Bold);
    } else if (ui.insert.active()) {
        if (rows <= 3) {
            const auto& menu = ui.insert;
            bar.add(clip(menu.items()[menu.selected()] + "  Enter 確定  C-g 中止", cols), Teal | Bold);
        } else bar.add(clip(" " + string(ui.insert.controls()), cols), Teal);
    } else if (ui.help) {
        bar.add(clip(" C-g 閉じる   ↑ ↓ / C-p C-n スクロール", cols), Teal | Bold);
    } else if (!ui.message.empty()) {
        bar.add(clip(" " + ui.message, cols), Gold);
    } else {
        if (cols >= 56) bar.add("  gmded   ", Teal | Bold);
        else bar.add(" ");
        if (d.dirty()) bar.add("● ", Gold);
        string count = " " + to_string(d.characterCount()) + " 文字 ";
        string pos = " " + to_string(d.cursor.line + 1) + "/" + to_string(d.size()) +
                     " 行  " + to_string(d.here().column + 1) + " 列 " + count;
        const int right = cols - width(bar.text) - 4;
        if (width(pos) > right) pos = width(count) <= right ? count : "";
        auto file = ui.filename.empty() ? "無題" : ui.filename.substr(ui.filename.find_last_of('/') + 1);
        int available = cols - width(bar.text) - width(pos);
        int reserved = available >= 33 ? std::max(20, available / 2) : 0;
        int room = std::max(1, available - reserved);
        if (width(file) > room) file = clip(file, room - 1) + "…";
        bar.add(file, Bright | Bold);
        int gap = cols - width(bar.text) - width(pos);
        string hints;
        if (ui.exporting.job) hints = "書き出し中  C-g 中止";
        else if (ui.question) hints = ui.question->running() ? "通信中   C-x q" :
                                      ui.question->edit ? "C-x q AI編集" :
                                      ui.question->translating() ? "C-x q 翻訳画面" : "C-x q 質問画面";
        else if (d.mark) hints = *d.mark == d.cursor ? "マーク設定中" : "C-x i 編集・質問   C-x T 翻訳   C-x d 辞書";
        else if (auto suggestion = InsertMenu::suggestion(d); !suggestion.empty()) hints = suggestion;
        SV name = ui.model.label;
        if (ui.question) {
            const auto& q = *ui.question;
            if (!q.models.empty()) name = q.model();
            else name = q.running() ? "確認中" : "取得失敗";
        }
        // Keep contextual controls and the cursor position readable on small terminals.
        constexpr int minModel = 12, padding = 4, spacing = 3;
        if (ui.question && !ui.exporting.job && width(hints) + spacing + minModel + padding > gap)
            hints = ui.question->running() ? "通信中" : "C-x q";
        if (width(hints) + 2 > gap) hints.clear();
        int space = gap - padding - (hints.empty() ? 0 : width(hints) + spacing);
        string model;
        if (!name.empty() && space >= minModel) {
            model = "oMLX ";
            int limit = space - width(model);
            model += width(name) > limit ? clip(name, limit - 1) + "…" : clip(name, limit);
        }
        if (hints.empty()) {
            int free = gap - (model.empty() ? 0 : width(model) + spacing + 2);
            if (free >= 49) hints = "C-x C-s 保存  C-x C-c 終了  C-x C-h / F1 ヘルプ";
            else if (free >= 44) hints = "C-x C-s 保存  C-x C-c 終了  C-x C-h ヘルプ";
            else if (free >= 30) hints = "C-x C-s 保存  C-x C-h ヘルプ";
            else if (free >= 16) hints = "C-x C-h ヘルプ";
            else if (free >= 14) hints = "C-x ? ヘルプ";
        }
        if (!model.empty() || !hints.empty()) {
            int between = !model.empty() && !hints.empty() ? spacing : 0;
            bar.add(string((gap - width(model) - width(hints) - between) / 2, ' '));
            if (!model.empty()) bar.add(model, Teal);
            if (!hints.empty()) bar.add(string(between, ' ') + hints, Muted);
        }
        bar.add(string(std::max(0, cols - width(bar.text) - width(pos)), ' '));
        bar.add(pos, Muted);
    }
    Layout layout;
    layout.reset(bar.text, cols);
    return paint(bar, layout, cols, 0).front();
}

void View::insertPopup(std::vector<string>& screen, const InsertMenu& menu) const {
    if (rows <= 3) return;
    auto items = menu.items();
    int n = static_cast<int>(items.size());
    int below = rows - 2 - cy;
    int desired = std::min(n, menu.commandMenu() ? 6 : 5) + 1;
    bool above = below < desired && cy > below;
    int height = std::min(desired, above ? cy : below);
    int firstY = above ? cy - height : cy + 1;
    popup(screen, menu.title(), items, menu.selected(), cx, firstY, height);
}

// Overlay only these cells. The normal line diff restores the text when closed.
void View::overlay(string& row, int x, int w, const Rich& text) const {
    Layout layout;
    layout.reset(text.text, w);
    row += "\033[" + to_string(x + 1) + "G" + paint(text, layout, w, 0).front();
}

void View::dictionaryPopup(std::vector<string>& screen, DictionaryLookup& lookup) const {
    auto& entry = lookup.current();
    const int w = std::min(cols, 68);
    const int pad = w >= 10 ? 2 : 0;
    const int span = w - 2 * pad;
    if (entry.wrap != span) {
        entry.wrap = span;
        entry.lines = wrapLines(entry.text.empty() ? SV("辞書に該当する項目がありません") : SV(entry.text), span, true);
    }
    const int total = static_cast<int>(entry.lines.size());
    const int headers = 2;
    const int desired = headers + std::min(total, 10);
    const int below = rows - 2 - cy;
    const bool above = below < desired && cy > below;
    const int height = std::clamp(above ? cy : below, 1, desired);
    const int x = std::clamp(cx - pad, 0, cols - w);
    int y = above ? cy - height : std::min(cy + 1, rows - 2);
    entry.pageSize = std::max(1, height - headers);
    entry.offset = std::min(entry.offset, entry.maxOffset());
    if (height > headers) {
        Rich title;
        title.background = Selected;
        title.add(string(pad, ' '));
        if (span >= 16) title.add("辞書  ", Teal | Bold);
        string counter;
        if (entry.maxOffset() && span >= 24)
            counter = to_string(entry.offset + 1) + "–" + to_string(entry.offset + entry.pageSize) + "/" + to_string(total);
        const int available = w - pad - width(title.text);
        if (width(counter) + 4 > available) counter.clear();
        const int space = available - (counter.empty() ? 0 : width(counter) + 1);
        title.add(clip(lookup.term, space), Bright | Bold);
        if (!counter.empty()) {
            title.add(string(w - pad - width(title.text) - width(counter), ' '));
            title.add(counter, Muted);
        }
        overlay(screen[y++], x, w, title);
    }
    if (height > 1) {
        Rich source;
        source.background = Panel;
        source.add(string(pad, ' '));
        if (span >= 47)
            source.add("← " + to_string(lookup.selected + 1) + "/" + to_string(lookup.entries.size()) + " →  ", Teal | Bold);
        if (span >= 23) {
            const bool compact = span < 38;
            constexpr SV shortNames[] = {"macOS", "Wiki(外部)", "oMLX"};
            for (size_t i = 0; i < lookup.entries.size(); ++i) {
                bool active = lookup.selected == i;
                string name(compact ? shortNames[i] : lookup.entries[i].source);
                if (!compact && i == DictionaryLookup::Wikipedia) name += "(外部)";
                if (i) source.add(compact ? " " : "  ");
                if (active) source.add("[" + name + "]", Teal | Bold);
                else source.add(compact ? name : " " + name + " ", Muted);
            }
        } else {
            source.add(clip(entry.source, w - pad - width(source.text)), Teal | Bold);
        }
        overlay(screen[y++], x, w, source);
    }
    for (int i = 0; i < entry.pageSize; ++i) {
        Rich row;
        row.background = Status;
        row.add(string(pad, ' '));
        row.add(clip(entry.lines[entry.offset + i], span),
                entry.text.empty() || entry.state == Definition::Failed ? Gold : Bright);
        overlay(screen[y++], x, w, row);
    }
}

void View::popup(std::vector<string>& screen, SV heading, const std::vector<string>& items,
                 int index, int x, int firstY, int height, int maxWidth) const {
    int capacity = std::max(1, height - 1);
    int first = std::clamp(index - capacity / 2, 0, static_cast<int>(items.size()) - capacity);
    int w = std::min(cols, maxWidth);
    x = std::min(x, cols - w);
    auto place = [&](int y, SV value, int ink, bool selected, bool title) {
        Rich r;
        r.background = selected ? Selected : Status;
        r.add(clip(title ? "  " : selected ? " › " : "   ", w), Teal | Bold);
        r.add(clip(value, w - (title ? 2 : 3)), ink);
        overlay(screen[y], x, w, r);
    };
    if (height > 1) place(firstY++, heading, Teal | Bold, false, true);
    for (int i = 0; i < capacity; ++i) {
        bool selected = first + i == index;
        place(firstY + i, items[first + i], selected ? Bright | Bold : Body, selected, false);
    }
}

static constexpr std::pair<SV, SV> entries[] = {
        {"gmded", "カーソル行を原文で編集。移動すると整形表示に戻ります。"},
        {"C- / M-", "Control / Option（Alt 設定時）または Esc の後に次のキー"},
        {"C-x C-h / C-x ? / F1", "ヘルプの開閉。Control を押したまま x、h"},
        {"C-x C-f", "ファイルを開く。Tab で補完、Shift-Tab で前の候補、Enter で決定"},
        {"C-x a", "AI編集。選択範囲・現在行・表の編集や Marp 対応を指示し、確認して適用"},
        {"C-x C-s / C-x C-w", "保存 / 別名で新規保存"},
        {"C-x e", "HTML / DOCX / PDF / Marp（PDF・PPTX）。← → で言語を変更"},
        {"C-x e d / C-x e m", "Word（DOCX）を Windows 向け / Mac 向けに書き出す"},
        {"C-x d", "← → で macOS辞書 / Wikipedia（外部）/ oMLX を切替。C-g で閉じる"},
        {"C-x C-c / C-g", "終了 / 操作をキャンセル"},
        {"C-x i", "表・コードの操作 / 選択範囲か現在行を引用して oMLX に質問"},
        {"回答画面で C-x i", "引用の下に回答を挿入 / 引用部分を回答で置き換え"},
        {"C-x I (Shift+i)", "本文の次の行に表・コードブロックを挿入"},
        {"C-x T (Shift+t)", "選択範囲か現在行を翻訳。← → で訳先、Enter で翻訳、C-x i で置き換え"},
        {"C-x q", "質問・翻訳・AI編集画面と本文を切り替え。C-g で閉じる"},
        {"クリック / ドラッグ", "カーソル移動 / 範囲選択。ホイールでスクロール"},
        {"M-@ / ダブルクリック", "カーソル位置の単語を選択。日本語も macOS の単語判定を使用"},
        {"トリプルクリック", "原文1行を選択。Shift + ドラッグは Ghostty の選択"},
        {"Enter / C-j", "リストを継続（空の項目で終了） / 通常の改行"},
        {"Tab / Shift-Tab", "箇条書きのインデントを増減（複数行の選択にも対応）"},
        {"番号付きリスト", "項目の追加・削除や階層の変更で、後続の番号を自動調整"},
        {"表で Tab / Shift-Tab", "次 / 前のセル。最後のセルで Tab を押すと行を追加"},
        {"C-b C-f C-p C-n", "左・右・上・下（矢印キーも使用可）"},
        {"C-a / C-e", "行頭 / 行末"},
        {"M-b / M-f", "単語の先頭へ戻る / 末尾へ進む。日本語は M-@ と同じ区切り"},
        {"M-< / M->", "文書の先頭 / 末尾"},
        {"M-v / C-v / C-l", "前ページ / 次ページ / カーソル行を中央に"},
        {"C-s / C-r", "前方検索 / 後方検索。同じキーで次の候補へ"},
        {"C-d / Backspace", "右の文字 / 左の文字を削除"},
        {"M-Backspace / M-d", "M-b / M-f で移動する範囲を切り取り"},
        {"C-k / C-u / C-y", "行末まで切り取り / 行頭まで切り取り / 貼り付け"},
        {"C-@ / C-x h", "マーク設定（C-Space も可） / すべて選択"},
        {"C-w / M-w", "選択部分を切り取り / コピー（エディタ内）"},
        {"C-_ / C-x u", "元に戻す"},
        {"M-_ / C-x r", "やり直す"},
        {"C-x t / C-o", "チェックボックス切替 / カーソル位置で改行して元の行に残る"},
        {"⌘V", "macOS から貼り付け"}
};

int View::maxHelpOffset() const {
    return std::max(0, static_cast<int>(std::size(entries)) - bodyRows());
}

void View::helpPage(std::vector<string>& screen, const UI& ui) {
    int i = margin;
    int first = std::clamp(ui.helpOffset, 0, maxHelpOffset());
    for (int j = first; j < static_cast<int>(std::size(entries)) && i < rows-1; ++j) {
        auto [key, desc] = entries[j];
        Rich r;
        r.add(key, j ? Teal | Bold : Gold | Bold);
        r.add(string(std::max(2, 21 - width(key)), ' '));
        r.add(desc, j ? Body : Bright);
        Layout l;
        l.reset(r.text, cols - left);
        screen[i++] = paint(r, l, cols - left, left).front();
    }
}

string View::draw(const Document& d, const UI& ui) {
    ++frame;
    std::vector<string> screen(rows);
    bool asking = ui.question && ui.question->visible;
    if (asking) questionPage(screen, *ui.question);
    else if (ui.help) helpPage(screen, ui);
    else {
        documentPage(screen, d, ui);
        if (ui.dictionary) dictionaryPopup(screen, *ui.dictionary);
        if (ui.insert.active()) insertPopup(screen, ui.insert);
        if (ui.exporting.active && rows > 3) {
            const auto& menu = ui.exporting;
            auto items = menu.items();
            int height = std::min(rows - 1, 1 + static_cast<int>(items.size()));
            int y = cy + height < rows - 1 ? cy + 1 : std::max(0, cy - height);
            popup(screen, "エクスポート  " + menu.label(), items, menu.selected, cx, y, height);
        }
    }
    screen.back() = footer(d, ui);
    if (!ui.prompt.empty() && !ui.completion.items.empty()) {
        const auto& choices = ui.completion;
        int count = static_cast<int>(choices.items.size());
        int height = std::min({rows - 1, count + 1, 9});
        string title = "候補 " + to_string(count) + " 件   Tab / Shift-Tab / ↑↓ 選択   Enter 決定";
        popup(screen, title, choices.items, choices.selected, 0, rows - 1 - height, height, cols);
    } else if (!ui.prompt.empty() && !ui.message.empty()) {
        Rich notice;
        notice.background = Panel;
        notice.add(clip(" " + ui.message, cols), Gold);
        overlay(screen[rows - 2], 0, cols, notice);
    }
    auto move = [](int x, int y) { return "\033[" + to_string(y + 1) + ";" + to_string(x + 1) + "H"; };
    string out = "\033[?2026h";
    if (previous.empty()) out += "\033[0m\033[2J";
    for (int y = 0; y < rows; ++y) {
        if (previous.empty() ? screen[y].empty() : screen[y] == previous[y]) continue;
        out += move(0, y) + "\033[2K" + screen[y];
    }
    previous.swap(screen);
    if (ui.help || ui.dictionary || ui.exporting.active || (asking ? ui.question->translating() || !ui.question->composing() : !cursorVisible))
        out += "\033[?25l";
    else out += move(cx, cy) + "\033[?25h";
    return out + "\033[?2026l";
}
}
