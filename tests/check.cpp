#include "editor.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <sys/resource.h>

using namespace gmd;
using std::string;
#define CHECK(...) do { if (!(__VA_ARGS__)) { \
    std::fprintf(stderr, "FAIL %s:%d  %s\n", __FILE__, __LINE__, #__VA_ARGS__); std::exit(1); \
} } while (false)

static void keys(Editor& e, SV input) {
    Decoder decoder;
    for (auto& k : decoder.feed(input)) e.key(k);
}

static void textTests() {
    CHECK(validText("が👩‍💻"));
    CHECK(!validText("\xff"));
    CHECK(!validText(SV("hi\0", 3)));
    CHECK(width("が") == 2);
    CHECK(width("a秋b") == 4);
    CHECK(width("👩‍💻🇯🇵🌊") == 6);
    CHECK(width("é") == 1);
    CHECK(clip("ab👩‍💻c", 3) == "ab");
    CHECK(clip("a\tあ", 6) == "a   あ");
    CHECK(wrapLines("a👩‍💻字\r\n\nがb", 3) == std::vector<string>{"a👩‍💻","字","","がb"});
    CHECK(wrapLines("a very short time", 8, true) == std::vector<string>{"a very","short","time"});
    CHECK(wrapLines("a very short time", 8) == std::vector<string>{"a very s","hort tim","e"});
    CHECK(wrapLines("英語 abcdefgh ij", 5, true) == std::vector<string>{"英語","abcde","fgh","ij"});
    CHECK(clip("X\033]0;title\a", 30).find('\033') == SV::npos);
    Layout l;
    l.reset("abc海水土", 4);
    CHECK(l.rows() == 3 && l.stops[3].row == 1 && l.stops[3].x == 0);
    CHECK(l.nearest(1, 2) == 6 && l.nearest(1, 8) == 6);
    Document j("田が🇯🇵👩‍💻");
    Pos p = j.end();
    for (auto s : {"👩‍💻", "🇯🇵", "が", "田"}) {
        auto q = j.step(p, -1);
        CHECK(j.slice(q,p) == s);
        CHECK(j.step(q,1) == p);
        p = q;
    }
    CHECK(p == Pos{});
    Document wrapped("abcd次の段\nxyz");
    wrapped.wrap = 4;
    p = wrapped.vertical({0, 2}, 1, 2);
    CHECK(p == Pos{0, 7});
    CHECK(wrapped.vertical(p, -1, 2) == Pos{0, 2});
}

static void documentTests() {
    string original = "\xef\xbb\xbf# Title\r\n海\n\r\n終";
    Document d(original);
    CHECK(d.contents() == original);
    CHECK(d.size() == 4);
    CHECK(d.normalize("a\rb\nc\r\n") == "a\r\nb\r\nc\r\n");
    d.cursor = {0, 2};
    d.mark = {3, 0};
    d.insert("次の\r\n行");
    CHECK(d.contents() == "\xef\xbb\xbf# 次の\r\n行終");
    CHECK(d.cursor == Pos{1, 3});
    CHECK(d.undo() && d.contents() == original && !d.dirty());
    CHECK(d.redo() && d.dirty());
    d.didSave();
    CHECK(!d.dirty());
    CHECK(d.undo() && d.dirty());
    d.insert("a", true);
    d.insert("b", true);
    CHECK(d.dirty() && !d.redo());
    CHECK(d.undo() && d.contents() == original);
    Document f("top\n````sh\n```\n## code\n````\nend");
    CHECK(f[3].in.count == 4 && !f[5].in.marker);
    auto unchanged = f[5].version;
    f.edit({2,0}, {2,0}, "x");
    CHECK(unchanged == f[5].version);
    f.edit({4,0}, {4,1}, "");
    CHECK(f[5].in.count == 4);
    CHECK(f.undo() && !f[5].in.marker);
    Document join("👨👩");
    CHECK(join.characterCount() == 2);
    join.cursor = {0,4};
    join.insert("‍");
    CHECK(join.cursor == join.end() && join.characterCount() == 1);
    CHECK(join.undo() && join.cursor == Pos{0,4});
    CHECK(join.characterCount() == 2);
    CHECK(join.redo() && join.cursor == join.end());
    CHECK(join.characterCount() == 1);

    Document chars("\xef\xbb\xbf# が\r\n👩‍💻🇯🇵\r字\t\n");
    CHECK(chars.characterCount() == 10);
    chars.edit({0,2}, {2,3}, "A\nB");
    CHECK(chars.contents() == "\xef\xbb\xbf# A\nB\t\n" && chars.characterCount() == 7);
    CHECK(chars.undo() && chars.characterCount() == 10);
    CHECK(chars.redo() && chars.characterCount() == 7);

    Document before("abc");
    before.insert("上の行\n");
    auto saved = before.saveRegion({1,0}, {1,3});
    CHECK(before.undo());
    CHECK(before.resolve(saved) == std::pair{Pos{0,0}, Pos{0,3}});
    CHECK(before.redo());
    CHECK(before.resolve(saved) == std::pair{Pos{1,0}, Pos{1,3}});
    CHECK(before.undo());
    before.insert("別の行\n");
    CHECK(!before.resolve(saved)); // same history depth and text, different branch
}

static void randomEdits() {
    std::mt19937 rng(345);
    Document doc;
    std::vector<string> snapshots{""};
    static constexpr SV inserts[] = {"a", "\n", "あ", "\r\n文書", "👩‍💻", "\n\n\n", "", "x\nY", "が"};
    for (int i = 0; i < 2500; ++i) {
        auto position = [&] {
            size_t n = rng() % doc.size();
            auto& stops = doc.layout(n).stops;
            return Pos{n, stops[rng() % stops.size()].byte};
        };
        Pos a = position(), b = position();
        if (b < a) std::swap(a, b);
        string add(inserts[rng() % std::size(inserts)]);
        if (a == b && add.empty()) continue;
        auto expected = doc.slice({}, a) + add + doc.slice(b, doc.end());
        doc.cursor = b;
        doc.edit(a, b, add);
        CHECK(doc.contents() == expected);
        size_t characters = doc.size() - 1;
        for (size_t j = 0; j < doc.size(); ++j) characters += doc.layout(j).stops.size() - 1;
        CHECK(doc.characterCount() == characters);
        CHECK(doc.snap(doc.cursor) == doc.cursor);
        snapshots.push_back(expected);
    }
    for (size_t n = snapshots.size() - 1; n; --n)
        CHECK(doc.undo() && doc.contents() == snapshots[n - 1]);
    CHECK(!doc.undo());
    for (size_t n = 1; n < snapshots.size(); ++n)
        CHECK(doc.redo() && doc.contents() == snapshots[n]);
    CHECK(!doc.redo());
}

static void markdownTests() {
    Document d("# 春\n**太字**と *斜体* と [海](https://example.com)\n"
               "> `code` と ~~線~~\n- [x] done\n  - list\n---\n"
               "```md\n**raw**\n```\n![花](a.png)\n"
               "|名前|額|\n|:--|--:|\n|A|300|\n|大阪|2|\n"
               "1. a &amp; b\n\\*literal\\*\n### ###\n**未完");
    Markdown md;
    auto render = [&](size_t n) { return md.render(d,n); };
    CHECK(render(0).text == "春" && (render(0).spans.front().style & Bold));
    auto r = render(1);
    CHECK(r.text == "太字と 斜体 と 海");
    CHECK((r.spans.front().style & Bold) && (r.spans.back().style & Underline));
    CHECK(render(2).text == "│ code と 線");
    CHECK(render(2).spans.back().style & Strike);
    CHECK(render(3).text == "✓ done" && render(4).text == "  ◦ list");
    CHECK(render(5).text.starts_with("──"));
    CHECK(render(6).text.starts_with("╭─ md"));
    CHECK(render(7).text == "│ **raw**");
    CHECK(render(8).text.starts_with("╰─"));
    CHECK(render(9).text == "▧ 花");
    CHECK(render(12).text == "│ A    │ 300 │");
    CHECK(render(13).text == "│ 大阪 │   2 │");
    CHECK(width(render(10).text) == width(render(11).text));
    CHECK(render(14).text == "1. a & b");
    CHECK(render(15).text == "*literal*");
    CHECK(render(16).text.empty());
    CHECK(render(17).text == "**未完");
    d.edit({12,1},{12,2},"もっと長い名前");
    CHECK(width(render(10).text) == width(render(12).text));
    auto wide = width(render(12).text);
    d.undo();
    CHECK(width(render(12).text) < wide);
    CHECK(render(13).text == "│ 大阪 │   2 │");
    d.edit({11,0}, {11,d[11].text.size()}, "text");
    CHECK(render(13).text == "|大阪|2|");
    d.undo();
    CHECK(render(13).text == "│ 大阪 │   2 │");
    d.edit({0,0},{0,0},"\n");
    CHECK(render(14).text == "│ 大阪 │   2 │");
    d.edit({14,1}, {14,7}, "東京スカイツリー");
    CHECK(width(render(11).text) == width(render(14).text));
    d.undo();
    CHECK(render(14).text == "│ 大阪 │   2 │");
}

static void inputTests() {
    Decoder dec;
    string stream = "Aあ\033[D\033f\033[200~one\r\n👩‍💻\030\003\033[201~\033]11;rgb:ffff/ffff/ffff\033\\"
                    "\033]11;rgb:10/20/30\a\033OP";
    std::vector<Key> result;
    for (char c : stream) {
        auto keys = dec.feed(SV(&c,1));
        result.insert(result.end(), keys.begin(), keys.end());
    }
    CHECK(result.size() == 8);
    CHECK(result[0].code == 'A' && result[1].text == "あ");
    CHECK(result[2].code == Left && result[3].code == meta('f'));
    CHECK(result[4].code == Paste && result[4].text == "one\r\n👩‍💻\030\003");
    CHECK(result[5].code == Light && result[6].code == Dark && result[7].code == Help);
    Editor e;
    e.resize(80, 24);
    keys(e, "abc\rsecond\001\020\013\013");
    CHECK(e.doc.contents() == "second");
    keys(e, "\031");
    CHECK(e.doc.contents() == "abc\nsecond");
    keys(e, "\033<\030 \006\006\033w\033>\031");
    CHECK(e.doc.contents() == "abc\nsecondab");
    keys(e, "\037");
    CHECK(e.doc.contents() == "abc\nsecond");
    keys(e, "\030r");
    CHECK(e.doc.contents() == "abc\nsecondab");
    keys(e, "\023ab");
    CHECK(e.ui.match && e.doc.cursor == Pos{});
    keys(e, "\023");
    CHECK(e.doc.cursor == Pos{1,6});
    keys(e, "\022");
    CHECK(e.doc.cursor == Pos{});
    keys(e, "\007");
    CHECK(!e.ui.match && e.doc.cursor == e.doc.end());
    keys(e, "\030h");
    CHECK(!e.ui.help && e.doc.cursor == Pos{} && e.doc.mark == e.doc.end());
    const auto revision = e.doc.revision();
    for (SV shortcut : {"\030\010", "\030?", "\033OP"}) {
        keys(e, shortcut);
        CHECK(e.ui.help && e.ui.helpOffset == 0);
        keys(e, "\016");
        CHECK(e.ui.helpOffset == 1);
        keys(e, shortcut);
        CHECK(!e.ui.help && e.doc.revision() == revision);
        CHECK(e.doc.cursor == Pos{} && e.doc.mark == e.doc.end());
    }
    keys(e, "\030\010\007");
    CHECK(!e.ui.help && e.doc.mark == e.doc.end());
    keys(e, "\030h- [ ] 予定\030t");
    CHECK(e.doc.contents() == "- [x] 予定");
    keys(e, "\030u");
    CHECK(e.doc.contents() == "- [ ] 予定");
    keys(e, "\030\003\007");
    CHECK(!e.exiting && e.doc.dirty());
    keys(e, "\030\003n");
    CHECK(e.exiting);
}

static void wordTests() {
    Editor e;
    e.resize(80,24);
    auto& d = e.doc;
    d = Document("👩‍💻私は東京に住む。\n\n  foo_bar.baz\n東京に行く");
    d.wrap = 5; // A soft wrap may fall inside a word.
    d.cursor = {0,d[0].text.find("京")};
    keys(e,"\033@");
    auto [a,b] = d.region();
    CHECK(d.slice(a,b) == "東京");
    keys(e,"\007\033b");
    CHECK(d.cursor == a && !d.mark);
    keys(e,"\006\033f");
    CHECK(d.cursor == b);
    keys(e,"\002\033b");
    CHECK(d.cursor == a);
    keys(e,"\030 \033f");
    CHECK(d.mark == a && d.cursor == b);
    keys(e,"\007\033f");
    CHECK(d.slice(b,d.cursor) == "に");
    keys(e,"\033f");
    CHECK(d.cursor == Pos{0,d[0].text.find("。")});
    keys(e,"\033f");
    CHECK(d.cursor == Pos{2,9}); // Skip punctuation, blank lines and indentation.
    keys(e,"\033f\033b");
    CHECK(d.cursor == Pos{2,10});
    keys(e,"\033b\033b");
    CHECK(d.cursor == Pos{0,d[0].text.find("住む")});
    CHECK(!d.dirty() && !d.undo());

    d.cursor = {3,0};
    keys(e,"\033d");
    CHECK(d[3].text == "に行く" && d.word({3,0},1) == Pos{3,3});
    CHECK(d.undo() && d.word({3,0},1) == Pos{3,6});
    keys(e,"\033f\033\177");
    CHECK(d[3].text == "に行く");
    CHECK(d.undo());
    d.cursor = {3,6};
    keys(e,"\027");
    CHECK(d[3].text == "に行く");

    d = Document("が、東京 foo_bar.baz");
    CHECK(d.word({},-1) == Pos{} && d.word(d.end(),1) == d.end());
    CHECK(d.word({},1) == Pos{0,6});
    CHECK(d.word({0,6},1) == Pos{0,d[0].text.find(" ")});
    CHECK(d.word(d.end(),-1) == Pos{0,d[0].text.find("baz")});
    CHECK(d.word({0,d[0].text.find("foo")},1) == Pos{0,d[0].text.find(".")});
}

static void listTests() {
    Editor e;
    e.resize(80, 24);
    auto enter = [&](SV item, SV expected) {
        e.doc = Document(item);
        e.doc.cursor = e.doc.end();
        keys(e,"\r");
        CHECK(e.doc.contents() == expected && e.doc.cursor == e.doc.end());
        CHECK(e.doc.undo() && e.doc.contents() == item && !e.doc.dirty());
        CHECK(e.doc.redo() && e.doc.contents() == expected);
    };
    enter("- 海", "- 海\n- ");
    enter("  * 空", "  * 空\n  * ");
    enter("\t+\t風", "\t+\t風\n\t+\t");
    enter("9. 項目", "9. 項目\n10. ");
    enter("  009)  項目", "  009)  項目\n  010)  ");
    enter("999999999. 末尾", "999999999. 末尾\n");
    enter("- [x] 完了", "- [x] 完了\n- [ ] ");
    enter("* [ ] 未完了", "* [ ] 未完了\n* [ ] ");
    enter("> >   99) [X] 済", "> >   99) [X] 済\n> >   100) [ ] ");
    enter("-   [X]  完了", "-   [X]  完了\n-   [ ]  ");
    enter("-   ", "");
    enter("  2) [ ] ", "");
    enter(">   + ", "> ");
    enter("- - -", "- - -\n");
    enter("* * *", "* * *\n");
    enter("-42", "-42\n");
    enter("1.23", "1.23\n");
    enter("```md\n- 原文", "```md\n- 原文\n");
    enter("列 | 値\n--- | ---\n- 項目 | 1", "列 | 値\n--- | ---\n- 項目 | 1\n");

    e.doc = Document("> - [x] 済");
    e.doc.cursor = e.doc.end();
    keys(e,"\r未完\030t");
    CHECK(e.doc.contents() == "> - [x] 済\n> - [x] 未完");
    const auto point = e.doc.cursor;
    keys(e,"\017");
    CHECK(e.doc.cursor == point && e.doc[2].text.empty());

    e.doc = Document("前\r\n- 春夏\r\n後");
    e.doc.cursor = {1,5};
    keys(e,"\r");
    CHECK(e.doc.contents() == "前\r\n- 春\r\n- 夏\r\n後" && e.doc.cursor == Pos{2,2});
    CHECK(e.doc.undo() && e.doc.cursor == Pos{1,5});
    e.doc.mark = {1,8};
    keys(e,"\r");
    CHECK(e.doc.contents() == "前\r\n- 春\r\n\r\n後");
    e.doc = Document("- 本文");
    keys(e,"\r");
    CHECK(e.doc.contents() == "\n- 本文");
    keys(e,"\005\n");
    CHECK(e.doc.contents() == "\n- 本文\n");
    keys(e,"\033[200~- 一\r\n二\033[201~");
    CHECK(e.doc.contents() == "\n- 本文\n- 一\n二");
}

static void listIndentTests() {
    Editor e;
    e.resize(80, 24);
    auto roundTrip = [&](SV before, SV after) {
        e.doc = Document(before);
        e.doc.cursor = e.doc.end();
        keys(e, "\t");
        CHECK(e.doc.contents() == after && e.doc.cursor == e.doc.end());
        keys(e, "\033[Z");
        CHECK(e.doc.contents() == before && e.doc.cursor == e.doc.end());
    };
    roundTrip("- ", "    - ");
    roundTrip("  * 空", "      * 空");
    roundTrip("\t+\t風", "\t    +\t風");
    roundTrip("12. 海", "    12. 海");
    roundTrip("> > 1) [x] 済", "> >     1) [x] 済");
    roundTrip(">- 子", ">    - 子");

    e.doc = Document("- 春夏");
    e.doc.cursor = {0,5};
    keys(e, "\033[Z");
    CHECK(!e.doc.dirty() && e.doc.cursor == Pos{0,5});
    keys(e, "\t秋");
    CHECK(e.doc.contents() == "    - 春秋夏");
    keys(e, "\033[Z冬");
    CHECK(e.doc.contents() == "- 春秋冬夏");
    e.doc = Document(">   - 子\n\t- 別");
    keys(e, "\033[Z\033[Z\016\005\033[Z");
    CHECK(e.doc.contents() == "> - 子\n- 別" && e.doc.cursor == e.doc.end());

    // The selection ends at the start of the next item, which stays untouched.
    const string items = "- 一\r\n  + 二\n- 三";
    e.doc = Document(items);
    e.doc.cursor = {2,0};
    e.doc.mark = {0,2};
    keys(e, "\t");
    CHECK(e.doc.contents() == "    - 一\r\n      + 二\n- 三");
    CHECK(e.doc.cursor == Pos{2,0} && e.doc.mark == Pos{0,6});
    keys(e, "\033[Z");
    CHECK(e.doc.contents() == items && e.doc.mark == Pos{0,2});
    CHECK(e.doc.undo() && e.doc[1].text == "      + 二");
    CHECK(e.doc.undo() && !e.doc.dirty() && e.doc.contents() == items);
    CHECK(e.doc.redo() && e.doc[0].text == "    - 一" && e.doc.cursor == Pos{2,0});

    e.doc = Document("- 一\n本文\n```\n- 例\n```\n列 | 値\n--- | ---\n- 行 | 1\n\n> - 二");
    e.doc.cursor = {0,2};
    e.doc.mark = e.doc.end();
    keys(e, "\t");
    CHECK(e.doc.cursor == Pos{0,6} && e.doc.mark == e.doc.end());
    CHECK(e.doc.contents() == "    - 一\n本文\n```\n- 例\n```\n列 | 値\n--- | ---\n- 行 | 1\n\n>     - 二");
    keys(e, "\007");
    e.doc.cursor = {7,2};
    keys(e, "\t");
    CHECK(e.doc.cursor == Pos{7,e.doc[7].text.size()});
    keys(e, "\033[Z");
    CHECK(e.doc.cursor == Pos{7,5} && e.doc[7].text == "- 行 | 1");
    e.doc.cursor = {3,2};
    keys(e, "\t\033[Z");
    CHECK(e.doc[3].text == "- \t例");
}

static void numberingTests() {
    Editor e;
    e.resize(80,24);
    auto edit = [&](SV before, Pos cursor, SV input, SV after, std::optional<Pos> anchor = {}) {
        e.doc = Document(before);
        e.doc.cursor = cursor;
        e.doc.mark = anchor;
        keys(e, input);
        CHECK(e.doc.contents() == after && e.doc.characterCount() == Document(after).characterCount());
        auto point = e.doc.cursor;
        CHECK(e.doc.snap(point) == point);
        CHECK(e.doc.undo() && e.doc.contents() == before && !e.doc.dirty() && e.doc.cursor == cursor);
        CHECK(e.doc.redo() && e.doc.contents() == after && e.doc.cursor == point);
    };
    edit("1. 春夏\n2. 秋\n3. 冬", {0,6}, "\r", "1. 春\n2. 夏\n3. 秋\n4. 冬");
    CHECK(e.doc.cursor == Pos{1,3});
    edit("> 008) [x] a\r\n> 009) b\r\n> 010) c\r\n1. 別", {0,12}, "\r",
         "> 008) [x] a\r\n> 009) [ ] \r\n> 010) b\r\n> 011) c\r\n1. 別");
    edit("8. a\n9. b\n10. c\n11. d", {1,0}, "\027", "8. a\n9. c\n10. d", Pos{2,0});
    edit("5. a\n6. b\n7. c", {1,0}, "\027", "5. b\n6. c", Pos{0,0});
    edit("1. a\n2. \n3. b", {1,3}, "\r", "1. a\n\n2. b");
    edit("1. a\n2. b\n3. c", {1,0}, "\013", "1. a\n\n2. c");
    edit("1. a\n2. b\n3. c", {1,4}, "\t", "1. a\n    1. b\n2. c");
    CHECK(e.doc.cursor == Pos{1,8});
    edit("1. a\n    1. b\n    2. c\n2. d", {1,8}, "\033[Z",
         "1. a\n2. b\n    1. c\n3. d");
    edit("1. a\n    1. b\n2. c\n3. d", {2,4}, "\t", "1. a\n    1. b\n    2. c\n2. d");
    edit("1. a\n    1. b\n    2. c\n2. d", {1,8}, "\r",
         "1. a\n    1. b\n    2. \n    3. c\n2. d");
    edit("1. a\n    - b\n    6. c\n2. d\n\n4. 別", {0,4}, "\r",
         "1. a\n2. \n    - b\n    6. c\n3. d\n\n4. 別");
    edit("1. a\n2. b\n3. c", {1,0}, "\033[200~1. 挿入\n\033[201~",
         "1. a\n2. 挿入\n3. b\n4. c");
    edit("1. a\n2. b\n8) c\n9) d", {0,4}, "\r", "1. a\n2. \n3. b\n8) c\n9) d");
    edit("1. a\n2. b\n\n7. c", {1,0}, "\027", "1. a\n\n7. c", Pos{2,0});
    edit("1. a\n2. b", {0,4}, "\n", "1. a\n\n2. b");
    edit("> 1. a\n>    本文\n> 2. b\n7. c", {0,6}, "\r",
         "> 1. a\n> 2. \n>    本文\n> 3. b\n7. c");
    edit("1. a\n列 | 値\n--- | ---\n1. x | y\n2. b", {0,4}, "\r",
         "1. a\n2. \n列 | 値\n--- | ---\n1. x | y\n2. b");
    edit("1. a\n8. b\n12. c", {1,4}, "文", "1. a\n8. b文\n12. c");
    edit("1. a\n```\n2. b\n3. c\n```", {2,4}, "\r", "1. a\n```\n2. b\n\n3. c\n```");

    e.doc = Document("9. a\n10. b\n11. c\n12. d");
    e.doc.cursor = {1,5};
    e.doc.mark = {2,5};
    keys(e, "\t");
    CHECK(e.doc.contents() == "9. a\n    1. b\n    2. c\n10. d");
    CHECK(e.doc.cursor == Pos{1,8} && e.doc.mark == Pos{2,8});
    keys(e, "\033[Z");
    CHECK(e.doc.contents() == "9. a\n10. b\n11. c\n12. d");
    CHECK(e.doc.cursor == Pos{1,5} && e.doc.mark == Pos{2,5});
    keys(e, "\030u\030u");
    CHECK(!e.doc.dirty() && e.doc.cursor == Pos{1,5});

    e.doc = Document("8. a\n9. b\n10. c");
    auto saved = e.doc.saveRegion({1,3}, {1,4});
    e.doc.cursor = {0,4};
    keys(e, "\r");
    CHECK(e.doc.resolve(saved) == std::pair{Pos{2,4}, Pos{2,5}});
    e.doc.didSave();
    CHECK(e.doc.undo() && e.doc.dirty() && e.doc.resolve(saved) == std::pair{Pos{1,3}, Pos{1,4}});
    CHECK(e.doc.redo() && !e.doc.dirty());
    CHECK(e.doc.undo());
    keys(e, "新");
    CHECK(!e.doc.redo() && e.doc.contents() == "8. a新\n9. b\n10. c");
}

static void choose(Editor& e, SV option) {
    keys(e, "\030i");
    CHECK(e.ui.insert.active());
    auto items = e.ui.insert.items();
    auto it = std::find(items.begin(), items.end(), option);
    CHECK(it != items.end());
    for (auto i = items.begin(); i != it; ++i) keys(e, "\016");
    keys(e, "\r");
}

static void tableCommandTests() {
    Editor e;
    e.resize(90, 24);
    const string before = "前\n";
    const string after = "\r\n後";
    const string header = "  | 項目 | 個数 |\r\n  | :--- | ---: |\n";
    const string first = "  | A\\|B | 12 |";
    const string last = "  | 米 | 34 |";
    const string table = header + first + "\r\n" + last;
    const string original = before + table + after;
    e.doc = Document(original);
    const Pos point{3, first.find("12")};
    e.doc.cursor = point;
    keys(e, "\030i");
    CHECK(e.ui.insert.title().find("2 列目") != SV::npos);
    CHECK(e.draw().find("この列を削除") != SV::npos);
    keys(e, "\007");
    CHECK(e.doc.cursor == point && !e.doc.dirty());
    auto undo = [&] {
        auto result = e.doc.contents();
        CHECK(e.doc.undo() && e.doc.contents() == original && !e.doc.dirty());
        CHECK(e.doc.cursor == point);
        CHECK(e.doc.redo() && e.doc.contents() == result);
        CHECK(e.doc.undo());
    };

    choose(e, "下に行を追加");
    CHECK(e.doc[4].text == "  |  |  |" && e.doc.cursor == Pos{4,7});
    CHECK(e.doc[3].text == first && e.doc[5].text == last);
    undo();
    choose(e, "上に行を追加");
    CHECK(e.doc[3].text == "  |  |  |" && e.doc.cursor == Pos{3,7});
    CHECK(e.doc[4].text == first && e.doc[5].text == last);
    undo();
    choose(e, "この行を削除");
    CHECK(e.doc.contents() == before + header + last + after);
    CHECK(e.doc.cursor.line == 3);
    undo();
    choose(e, "左に列を追加");
    CHECK(e.doc.contents() == before + "  | 項目 |  | 個数 |\r\n  | :--- | --- | ---: |\n"
          "  | A\\|B |  | 12 |\r\n  | 米 |  | 34 |" + after);
    CHECK(e.doc.cursor == Pos{3, first.find("12")});
    undo();
    choose(e, "右に列を追加");
    CHECK(e.doc[2].text == "  | :--- | ---: | --- |");
    CHECK(e.doc[3].text == first + "  |");
    CHECK(e.doc[4].text == last + "  |");
    undo();
    choose(e, "この列を削除");
    CHECK(e.doc.contents() == before + "  | 項目 |\r\n  | :--- |\n  | A\\|B |\r\n  | 米 |" + after);
    CHECK(tableRange(e.doc, 3).align == std::vector<char>{'l'});
    undo();

    for (size_t row : {1,2}) {
        e.doc.cursor = {row, 2};
        keys(e, "\030i");
        auto options = e.ui.insert.items();
        CHECK(std::find(options.begin(), options.end(), "この行を削除") == options.end());
        keys(e, "\r");
        CHECK(e.doc[3].text == "  |  |  |" && e.doc[4].text == first);
        CHECK(e.doc.undo());
    }
    e.doc = Document("名前 | 数量\n:--- | ---:\n甲 | 1");
    e.doc.cursor = {2,0};
    choose(e, "この列を削除");
    CHECK(tableRange(e.doc,0).align == std::vector<char>{'r'});
    CHECK(e.doc[2].text.find("1") != SV::npos);
    keys(e, "\030i");
    auto options = e.ui.insert.items();
    CHECK(std::find(options.begin(), options.end(), "この列を削除") == options.end());
    keys(e, "\007");
    choose(e, "この行を削除");
    CHECK(e.doc.size() == 2 && e.doc.cursor.line == 0);
    choose(e, "先頭にデータ行を追加");
    CHECK(e.doc[2].text == "|  |" && e.doc.cursor == Pos{2,2});

    e.doc = Document("| A | B | C |\n| --- | --- | --- |\n| x |\n| a | b | c | extra |");
    e.doc.cursor = {0,6};
    choose(e, "この列を削除");
    CHECK(e.doc[2].text == "| x |  |" && e.doc[3].text == "| a | c | extra |");
}

static void codeCommandTests() {
    Editor e;
    e.resize(90,24);
    const string block = "  ~~~~cpp\r\n| A | B |\r\n|---|---|\r\n~~~\r\n海\r\n  ~~~~~";
    const string source = "前\r\n" + block + "\r\n後\r\n";
    e.doc = Document(source);
    for (size_t i = 1; i <= 6; ++i) {
        e.doc.cursor = {i,0};
        keys(e, "\030i");
        CHECK(e.ui.insert.title() == "コードブロック");
        keys(e, "\007");
        CHECK(!e.doc.dirty() && e.doc.cursor == Pos{i,0});
    }
    e.doc.cursor = {3,2};
    choose(e, "ブロックをコピー");
    CHECK(e.doc.contents() == source && !e.doc.dirty() && e.doc.cursor == Pos{3,2});
    choose(e, "下に貼り付け");
    CHECK(e.doc.contents() == "前\r\n" + block + "\r\n" + block + "\r\n後\r\n");
    CHECK(e.doc.cursor == Pos{7,0} && e.doc[12].out.marker == 0);
    CHECK(e.doc.undo() && e.doc.cursor == Pos{3,2});
    choose(e, "下に複製");
    CHECK(e.doc.size() == 15);
    CHECK(e.doc.undo() && !e.doc.dirty());
    choose(e, "言語を変更");
    keys(e, "\025rust\r");
    CHECK(e.doc[1].text == "  ~~~~rust" && e.doc.cursor == Pos{3,2});
    CHECK(e.doc.undo());
    choose(e, "ブロックを削除");
    CHECK(e.doc.contents() == "前\r\n後\r\n" && e.doc.cursor == Pos{1,0});
    CHECK(e.doc.undo() && e.doc.contents() == source);
    CHECK(e.doc.redo() && e.doc.contents() == "前\r\n後\r\n");
    keys(e, "\033>");
    choose(e, "コードブロックを貼り付け");
    CHECK(e.doc.contents() == "前\r\n後\r\n" + block);
    choose(e, "ブロックを切り取り");
    CHECK(e.doc.contents() == "前\r\n後");
    keys(e, "\r\031");
    CHECK(e.doc.contents() == "前\r\n後\r\n" + block);
    keys(e, "\033<\013\030i");
    CHECK(e.ui.insert.items().size() == 2); // ordinary kill replaces the block clipboard
    keys(e, "\007");

    e.doc = Document("```txt\n海\n```");
    e.doc.cursor = e.doc.end();
    choose(e, "ブロックを削除");
    CHECK(e.doc.contents().empty() && e.doc.cursor == Pos{});
    CHECK(e.doc.undo() && e.doc.cursor == e.doc.end());
    choose(e, "下に複製");
    CHECK(e.doc.contents() == "```txt\n海\n```\n```txt\n海\n```");
    e.doc = Document("前\n```python\n未完\n残す");
    e.doc.cursor = {2,0};
    keys(e, "\030i");
    CHECK(!e.ui.insert.active() && !e.ui.message.empty() && !e.doc.dirty());
}

static void insertTests() {
    Editor e;
    e.resize(90, 28);
    keys(e, "\030i");
    auto frame = e.draw();
    CHECK(frame.find("ブロックを挿入") != SV::npos);
    CHECK(frame.find("コードブロック") != SV::npos);
    keys(e, "\r4\t3");
    CHECK(!e.doc.dirty() && e.doc.contents().empty());
    CHECK(e.draw().find("データ行数") != SV::npos);
    keys(e, "\007");
    CHECK(!e.ui.insert.active() && !e.doc.undo());
    CHECK(e.draw().find("データ行数") == SV::npos);
    keys(e, "\030i\r2\t1\r");
    CHECK(e.doc.contents() == "|  |  |\n| --- | --- |\n|  |  |");
    CHECK(e.doc.cursor == Pos{0,2});
    CHECK(e.doc.undo() && !e.doc.dirty());
    CHECK(e.doc.redo() && e.doc.cursor == Pos{0,2});
    keys(e, "名前\t数\t");
    CHECK(e.doc.cursor == Pos{2,2});
    keys(e, "茶\t2\t");
    CHECK(e.doc.cursor == Pos{3,2});
    CHECK(e.doc.contents() == "| 名前 | 数 |\n| --- | --- |\n| 茶 | 2 |\n|  |  |");
    keys(e, "\033[Z");
    CHECK(e.doc.cursor == Pos{2,9});
    keys(e, "\033[Z\033[Z");
    CHECK(e.doc.cursor == Pos{0,14});
    keys(e, "\033[Z\033[Z");
    CHECK(e.doc.cursor == Pos{0,8});

    Editor h;
    h.resize(70, 10);
    h.doc = Document("  | a\\|b | 金額 |\r\n末尾");
    keys(h, "\005\t");
    CHECK(h.ui.insert.title().find("2 列") != SV::npos);
    keys(h, "1\r");
    CHECK(h.doc.contents() == "  | a\\|b | 金額 |\r\n  | --- | --- |\r\n  |  |  |\r\n末尾");
    CHECK(h.doc.cursor == Pos{2,4});
    keys(h, "\033[Z");
    CHECK(h.doc.cursor == Pos{0,17});
    keys(h, "\030u");
    CHECK(h.doc.contents() == "  | a\\|b | 金額 |\r\n末尾" && !h.doc.dirty());

    Editor t;
    t.resize(90,24);
    keys(t, "|");
    CHECK(t.draw().find("Tab  表を作成") != SV::npos);
    keys(t, "\t\006\t\002\r");
    CHECK(t.doc.contents() == "|  |  |  |  |\n| --- | --- | --- | --- |\n|  |  |  |  |");
    keys(t, "\030u");
    CHECK(t.doc.contents() == "|");
    keys(t, "\t\007");
    CHECK(t.doc.contents() == "|");

    Editor c;
    c.resize(80, 12);
    keys(c, "  ```py\t");
    CHECK(c.doc.contents() == "  ```py");
    CHECK(c.draw().find("python") != SV::npos);
    keys(c, "\r");
    CHECK(c.doc.contents() == "  ```python\n  \n  ```");
    CHECK(c.doc.cursor == Pos{1,2});
    keys(c, "|\t");
    CHECK(!c.ui.insert.active() && c.doc[1].text == "  |\t");
    keys(c, "\030u\030u\030u");
    CHECK(c.doc.contents() == "  ```py");
    keys(c, "\t\025zig\r");
    CHECK(c.doc[0].text == "  ```zig");
    keys(c, "\020\005\t\025cpp\r");
    CHECK(c.doc.contents() == "  ```cpp\n  \n  ```");

    Editor other;
    other.resize(20, 5);
    keys(other, "abc\002\030I\016\rsw");
    for (int w : {80, 18, 5, 1}) {
        other.resize(w, 4);
        CHECK(!other.draw().empty());
    }
    keys(other, "\r");
    CHECK(other.doc.contents() == "abc\n```swift\n\n```");
    CHECK(other.doc.cursor == Pos{2,0});
    keys(other, "\030u");
    CHECK(other.doc.contents() == "abc" && other.doc.cursor == Pos{0,2});
    keys(other, "\t");
    CHECK(other.doc.contents() == "ab\tc");
    keys(other, "\030h~~~~sh\t\r");
    CHECK(other.doc.contents() == "~~~~sh\n\n~~~~");

    Editor mid;
    mid.resize(80, 15);
    mid.doc = Document("\n本文\n```sh\necho ok\n```");
    keys(mid, "```py\t\r");
    CHECK(mid.doc.contents() == "```python\n\n```\n本文\n```sh\necho ok\n```");
    CHECK(mid.doc.cursor == Pos{1,0} && !mid.doc[3].in.marker);
    keys(mid, "\020");
    choose(mid, "言語を変更");
    keys(mid, "\025js\r\t\025cpp\r");
    CHECK(mid.doc.contents() == "```cpp\n\n```\n本文\n```sh\necho ok\n```");

    Editor adjacent;
    adjacent.resize(80, 15);
    adjacent.doc = Document("a | b\n\n| A | B |\n|---|---|");
    keys(adjacent, "\016\030i\r\r");
    CHECK(adjacent.doc.cursor == Pos{2,2});
    CHECK(tableRange(adjacent.doc, 2).align.size() == 3);
    CHECK(tableRange(adjacent.doc, 7).align.size() == 2);
    keys(adjacent, "\030u");
    CHECK(adjacent.doc.contents() == "a | b\n\n| A | B |\n|---|---|");
}

static void aiEditTests() {
    auto apply = [](SV input, SV plan, size_t row = 0) {
        Document doc(input);
        doc.cursor.line = row;
        AIEdit edit(doc);
        Question q(doc, edit.start, edit.end);
        q.answer = plan;
        q.stage = Question::Stage::Answer;
        edit.finish(doc, q);
        auto& p = edit.preview;
        CHECK(p.before == doc.slice(p.start, p.end));
        doc.edit(p.start, p.end, p.after, false, p.start);
        auto output = doc.contents();
        CHECK(doc.undo() && !doc.dirty() && doc.contents() == input);
        return output;
    };
    auto reject = [&](SV input, SV plan) {
        try { apply(input, plan); }
        catch (const std::runtime_error&) { return; }
        CHECK(false);
    };
    constexpr SV marp = R"({"action":"marp"})";
    CHECK(apply("# 表紙\r\n内容", marp, 1) == "---\r\nmarp: true\r\n---\r\n\r\n# 表紙\r\n内容");
    CHECK(apply("---\ntitle: 予定\ntheme: gaia\n---\n# 春", marp) ==
          "---\nmarp: true\ntitle: 予定\ntheme: gaia\n---\n# 春");
    CHECK(apply("---\r\nmarp: false # ok\r\nstyle: |\r\n  a { }\r\n...\r\n# 春", marp) ==
          "---\r\nmarp: true # ok\r\nstyle: |\r\n  a { }\r\n...\r\n# 春");
    reject("---\nmarp: true\n---\n# 春", marp);
    reject("---\ntheme: default\n# 春", marp);
    reject("---\nmarp: false\nmarp: true\n---", marp);
    reject("---\n  marp: false\n  theme: gaia\n---", marp);
    reject("---\n{marp: false, theme: gaia}\n---", marp);
    reject("---\nmarp:false\n---", marp);
    reject("---\nmarp: false#comment\n---", marp);
    reject("abc", R"({"action":"unknown"})");

    constexpr SV sort = R"({"action":"sort","column":"年齢","order":"asc"})";
    constexpr SV desc = R"({"action":"sort","column":"年齢","order":"desc"})";
    const string header = "人 | 年齢\r\n--- | ---:\n";
    const string body = "A | 20\r\nB | 9\nC | 9\nD |   |";
    CHECK(apply(header + body, sort, 2) == header + "B | 9\r\nC | 9\nA | 20\nD |   |");
    CHECK(apply(header + "B | 9\nA | 20\nC | 9", desc) == header + "A | 20\nB | 9\nC | 9");
    CHECK(apply(header + "A | z\nB | a", sort) == header + "B | a\nA | z");
    reject(header + "A | 2 | extra", sort);
    reject("年齢 | 年齢\n--- | ---\n9 | 3", sort);
    reject("人 | 国\n--- | ---\nA | B", sort);
    reject("plain", sort);
    constexpr SV swap = R"({"action":"swap_columns","columns":["人","年齢"]})";
    CHECK(apply(header + "A | 20", swap) == "年齢 | 人\r\n---: | ---\n20 | A");
    CHECK(apply("人 | 年齢 | 地域\n--- | --- | ---\nA |  | 東", swap) ==
          "年齢 | 人 | 地域\n--- | --- | ---\n| | A | 東");
    reject(header + body, R"({"action":"swap_columns","columns":["人","人"]})");

    Editor e;
    e.resize(90, 24);
    e.doc = Document("前\n" + header + body + "\n後");
    e.doc.cursor = {1,0};
    e.doc.mark = Pos{7,0};
    keys(e, "\030a");
    auto& q = *e.ui.question;
    CHECK(q.edit && q.edit->table && q.quote == q.draft.normalize(header + body));
    q.models = {"chat"};
    q.stage = Question::Stage::Answer;
    q.answer = sort;
    q.edit->finish(e.doc, q);
    for (int h : {2,3,4,5,6,7,8,12,24}) {
        e.resize(h, h);
        CHECK(!e.draw().empty());
    }
    keys(e, "\007");
    CHECK(!e.ui.question && !e.doc.dirty() && e.doc.mark == Pos{7,0});
}

static void questionTests() {
    Editor e;
    e.resize(90, 24);
    const string source = "非選択\r\n予定は**延期**\r\n次の日曜の朝\r\n末尾";
    e.doc = Document(source);
    const Pos from{1,0}, to{2,static_cast<size_t>(string("次の日曜").size())};
    e.doc.cursor = from;
    e.doc.mark = to; // reversed selection, partial final line
    keys(e,"\030i");
    CHECK(e.requesting() && e.ui.question && e.ui.question->visible);
    auto& q = *e.ui.question;
    CHECK(q.quote == "予定は**延期**\n次の日曜");
    auto frame = e.draw();
    CHECK(frame.find("非選択") == SV::npos && frame.find("末尾") == SV::npos);
    CHECK(frame.find("予定は**延期**") != SV::npos);
    q.stage = Question::Stage::Compose;
    q.models = {"one", "two"};
    keys(e,"東京に行く\001\033f");
    CHECK(q.draft.cursor == Pos{0,6});
    keys(e,"\033b");
    CHECK(q.draft.cursor == Pos{});
    keys(e,"\013");
    keys(e,"\r");
    CHECK(!e.requesting() && !q.notice.empty());
    keys(e,"\t");
    CHECK(q.selected == 1);
    keys(e,"\033[Zいつ？\002\006\n\033[200~改行\r\n👩‍💻\033[201~\177");
    CHECK(q.selected == 0 && q.draft.contents() == "いつ？\n改行\n");
    keys(e,"\030u");
    CHECK(q.draft.contents() == "いつ？\n改行\n👩‍💻");
    keys(e,"\r");
    CHECK(q.stage == Question::Stage::Streaming);
    CHECK(e.doc.contents() == source && e.doc.mark == to && e.doc.cursor == from && !e.doc.dirty());
    q.answer = "回答**例**\n";
    for (int j=0; j<50; ++j) q.answer += "行 " + std::to_string(j) + "\n";
    q.stage = Question::Stage::Answer;
    CHECK(e.draw().find("行 49") != SV::npos);
    keys(e,"\033<");
    CHECK(e.draw().find("回答") != SV::npos && q.offset == 0);
    keys(e,"\r");
    CHECK(q.composing() && q.draft.contents().starts_with("いつ？"));
    for (int w : {90, 18, 2, 1}) {
        e.resize(w, 4);
        CHECK(!e.draw().empty());
    }
    keys(e,"\007");
    CHECK(!e.ui.question && e.doc.cursor == from && e.doc.mark == to && !e.doc.undo());

    // Point in a structured block always wins, even when there is a region.
    e.resize(80,24);
    e.doc = Document("| A | B |\n|---|---|\n| x | y |\n\n```sh\n| raw |\n```\nend");
    for (size_t i : {0,1,2,4,5,6}) {
        e.doc.cursor = {i,1};
        e.doc.mark = {i,0};
        keys(e,"\030i");
        CHECK(!e.requesting() && !e.ui.question);
        CHECK(e.ui.insert.commandMenu());
        CHECK(e.ui.insert.title().starts_with(i < 3 ? "表" : "コードブロック"));
        keys(e,"\007");
        CHECK(e.doc.mark == Pos{i,0} && !e.doc.dirty());
    }
    e.doc.mark = e.doc.cursor = {7,0}; // An empty region falls back to the entire line.
    keys(e,"\030i");
    CHECK(e.ui.question && e.ui.question->quote == "end");
    keys(e,"\007");
    CHECK(!e.requesting() && !e.doc.dirty());

    const string line = "  - **海**の様子を記録する。朝から波は穏やかだった。  ";
    const string text = "前の行\r\n" + line + "\r\n後の行\r\n \t \r\n| 項目 | 数 |";
    e.doc = Document(text);
    e.resize(22,12);
    for (size_t byte : {size_t{0}, line.find("波"), line.size()}) {
        const Pos point{1,byte};
        e.doc.cursor = point;
        keys(e,"\030i");
        CHECK(e.ui.question && e.ui.question->quote == line && !e.ui.insert.active());
        keys(e,"\007");
        CHECK(e.doc.cursor == point && !e.doc.mark && !e.doc.dirty() && !e.doc.undo());
    }
    e.doc.cursor = {3,0};
    keys(e,"\030i");
    CHECK(e.ui.insert.active() && !e.ui.question);
    keys(e,"\007\033>\001\030i");
    CHECK(e.ui.insert.title().find("見出し") != SV::npos && !e.ui.question);
    keys(e,"\007");
    CHECK(e.doc.contents() == text);
}

static void answerEditTests() {
    Editor e;
    e.resize(86,24);
    auto answer = [&](SV text) {
        keys(e,"\030i");
        CHECK(e.ui.question && e.ui.question->visible);
        e.ui.question->answer = text;
        e.ui.question->stage = Question::Stage::Answer;
    };
    // A reversed selection ends in the middle of a line. Insertion keeps the suffix in place.
    const string original = "前【海\r\n空】後\r\n次";
    e.doc = Document(original);
    const Pos first{0, string("前【").size()}, last{1, string("空").size()};
    e.doc.cursor = first;
    e.doc.mark = last;
    answer("**波**\n- 風");
    CHECK(e.ui.question->quote == "海\n空");
    keys(e,"\030i");
    auto menu = e.draw();
    CHECK(menu.find("引用の下に挿入") != SV::npos && menu.find("引用部分を置き換え") != SV::npos);
    CHECK(!e.doc.dirty() && e.doc.mark == last);
    keys(e,"\016\007");
    CHECK(e.ui.question && e.ui.question->visible && e.ui.question->apply == Question::Apply::None);
    CHECK(e.doc.contents() == original && e.doc.cursor == first && e.doc.mark == last);
    keys(e,"\030i\r");
    CHECK(e.doc.contents() == "前【海\r\n空】後\r\n**波**\r\n- 風\r\n次");
    CHECK(!e.ui.question->visible && e.doc.cursor == Pos{2,0} && !e.doc.mark && e.doc.dirty());
    keys(e,"\030u");
    CHECK(e.doc.contents() == original && !e.doc.dirty());
    keys(e,"\030q\030i\016\r");
    const string replaced = "前【**波**\r\n- 風】後\r\n次";
    CHECK(e.doc.contents() == replaced && e.doc.cursor == first);
    CHECK(e.doc.undo() && e.doc.contents() == original && !e.doc.dirty());
    CHECK(e.doc.redo() && e.doc.contents() == replaced);

    // The ending line break belongs to the quote, not to the following paragraph.
    e.doc = Document("最初\n最後\n次の段落");
    e.doc.mark = {0,0};
    e.doc.cursor = {2,0};
    answer("回答\n");
    keys(e,"\030i\r");
    CHECK(e.doc.contents() == "最初\n最後\n回答\n次の段落");
    keys(e,"\030u\030q");
    e.ui.question->answer = "回答";
    keys(e,"\030i\t\r");
    CHECK(e.doc.contents() == "回答\n次の段落");

    // Rebase the original range even when an identical line now occupies its old position.
    e.doc = Document("同じ\n同じ");
    e.doc.cursor = e.doc.end();
    answer("新しい行");
    keys(e,"\030q\033<追加\r\030q\030i\020\r");
    CHECK(e.doc.contents() == "追加\n同じ\n新しい行");
    keys(e,"\030u\030q\030i\r");
    CHECK(e.doc.contents() == "追加\n同じ\n同じ\n新しい行");
    CHECK(e.doc.undo() && e.doc.contents() == "追加\n同じ\n同じ");

    e.doc = Document("前abcdef後");
    e.doc.cursor = {0,4};
    e.doc.mark = {0,7};
    answer("X");
    keys(e,"\030q\001先\030q\030i\016\r");
    CHECK(e.doc.contents() == "先前aXef後");
    keys(e,"\030u\001\006\006\006\006!\030q\030i\016\r");
    CHECK(e.doc.contents() == "先前ab!cdef後");
    CHECK(e.ui.question->visible && e.ui.question->notice.find("反映できません") != SV::npos);
    keys(e,"\030q\030u\030q\030i\016\r");
    CHECK(e.doc.contents() == "先前aXef後");

    // Never edit from a partial or failed answer, even in a tiny terminal.
    e.doc = Document("本文\n");
    answer("途中");
    for (auto stage : {Question::Stage::Streaming, Question::Stage::Failed}) {
        e.ui.question->stage = stage;
        keys(e,"\030i");
        CHECK(e.ui.question->apply == Question::Apply::None && !e.doc.dirty());
    }
    e.ui.question->stage = Question::Stage::Answer;
    e.ui.question->answer = " \n";
    keys(e,"\030i");
    CHECK(e.ui.question->apply == Question::Apply::None && !e.doc.dirty());
    e.ui.question->answer = "完成\n";
    keys(e,"\030i");
    for (int n : {1,2,3,30}) {
        e.resize(n,n);
        CHECK(!e.draw().empty());
    }
    keys(e,"\033[B\r");
    CHECK(e.doc.contents() == "完成\n");
}

static void mouseTests() {
    Decoder decoder;
    CHECK(decoder.feed("\033[<0;24;").empty());
    auto events = decoder.feed("3M\033[<32;32;4M\033[<0;32;4m\033[<64;8;7M\033[<65;8;7Mz");
    CHECK(events.size() == 6 && events[0].code == MouseDown && events[0].x == 23 && events[0].y == 2);
    CHECK(events[1].code == MouseDrag && events[2].code == MouseUp);
    CHECK(events[3].code == WheelUp && events[4].code == WheelDown && events[5].text == "z");
    events = decoder.feed("\033[<4;2;3M\033[<2;2;3M\033[<0;0;3M\033[<0;999999999999;1M\033[<;3M");
    CHECK(events.size() == 5);
    for (const auto& k : events) CHECK(k.code == Unknown);
    events = decoder.feed("\033[200~\033[<0;4;2M\033[201~");
    CHECK(events.size() == 1 && events.front().code == Paste && events.front().text == "\033[<0;4;2M");

    Editor e;
    auto load = [&](SV text, int w=80, int h=24) {
        e = Editor();
        e.doc = Document(text);
        e.resize(w,h);
        e.draw();
    };
    // Coordinates relative to the text area, not the terminal margins.
    auto mouse = [&](int code, int x, int y) {
        e.key({code, {}, x+3, y+1});
        return e.draw();
    };
    auto click = [&](int x, int y) { mouse(MouseDown,x,y); mouse(MouseUp,x,y); };
    auto selection = [&] { auto [a,b] = e.doc.region(); return e.doc.slice(a,b); };
    const string line = "## **alpha** [東京](https://example.org) &amp; 海";
    load("intro\n" + line);
    click(1,1);
    CHECK(e.doc.cursor == Pos{1,6} && !e.doc.mark);
    click(1,1); // the raw heading is now displayed beneath the pointer
    CHECK(selection() == "alpha");
    click(1,1);
    CHECK(selection() == line);
    CHECK(!e.doc.dirty() && !e.doc.undo());

    e.doc.cursor = {1, line.find("alpha") + 2};
    keys(e, "\033@");
    CHECK(selection() == "alpha" && !e.doc.dirty());

    load("intro\n" + line);
    mouse(MouseDown,6,1);
    auto frame = mouse(MouseDrag,9,1);
    CHECK(frame.find("48;2;56;86;112") != SV::npos && frame.find("https://") == SV::npos);
    mouse(MouseUp,9,1);
    CHECK(selection() == "東京");
    keys(e,"\030i");
    CHECK(e.ui.question && e.ui.question->quote == "東京");
    keys(e,"\007");
    CHECK(selection() == "東京");
    load("intro\n" + line);
    click(13,1);
    CHECK(e.doc.cursor == Pos{1,line.find("海")});
    load("intro\n" + line);
    mouse(MouseDown,11,1);
    mouse(MouseUp,14,1);
    CHECK(selection() == "&amp; 海");

    load("aが👩‍💻b\n1234");
    mouse(MouseDown,4,0);
    mouse(MouseDrag,1,0);
    mouse(MouseUp,1,0);
    CHECK(selection() == "が👩‍💻");
    keys(e,"\033w\005\031");
    CHECK(e.doc[0].text == "aが👩‍💻bが👩‍💻");
    load("👩‍💻東京に行く");
    click(2,0);
    click(2,0);
    CHECK(selection() == "東京");
    const auto tokyo = e.doc.region();
    keys(e, "\007\002\033@"); // Move from the end of 東京 back onto 京.
    CHECK(e.doc.mark == tokyo.first && e.doc.cursor == tokyo.second);
    CHECK(selection() == "東京" && !e.doc.dirty());
    keys(e, "\030d");
    CHECK(e.ui.dictionary && e.ui.dictionary->term == "東京");
    keys(e, "\007\030i");
    CHECK(e.ui.question && e.ui.question->quote == "東京");
    CHECK(!e.doc.undo());

    load("go café\n\nnext");
    keys(e, "\005\033@");
    CHECK(selection() == "café" && e.doc.cursor == Pos{0,e.doc[0].text.size()});
    keys(e, "\033w\016\033@");
    CHECK(!e.doc.mark && e.doc.cursor == Pos{1,0} && !e.doc.dirty());
    keys(e, "\031");
    CHECK(e.doc[1].text == "café");

    load("ab\tcd\nxyz");
    click(3,0);
    CHECK(e.doc.cursor == Pos{0,2});
    mouse(MouseDown,1,0);
    mouse(MouseUp,1,1);
    CHECK(selection() == "b\tcd\nxy");
    keys(e,"!");
    CHECK(e.doc.contents() == "a!z" && e.doc.undo());

    load("first\n| city | n |\n|---|---:|\n|海|**12**|");
    click(9,3);
    CHECK(e.doc.cursor == Pos{3,e.doc[3].text.find("12")});
    keys(e,"\030i");
    CHECK(e.ui.insert.title().find("2 列目") != SV::npos);
    click(0,0);
    CHECK(e.doc.cursor.line == 3);
    load("start\n```sh\necho test\n```");
    click(7,2);
    CHECK(e.doc.cursor == Pos{2,5});
    load("start\n> - [x] **hello**");
    click(5,1);
    CHECK(e.doc.cursor == Pos{1,e.doc[1].text.find("hello")+1});

    load("0123456789続き\nrow2\nrow3\nrow4\nrow5",16,12);
    click(1,1);
    CHECK(e.doc.cursor == Pos{0,10});
    click(1,1);
    click(1,1);
    CHECK(selection() == "0123456789続き");
    load("0123456789続き\nrow2\nrow3\nrow4\nrow5",16,5);
    e.doc.mark = Pos{0,1};
    CHECK(mouse(WheelDown,0,0).find("\033[?25l") != SV::npos);
    CHECK(e.doc.cursor == Pos{} && selection() == "0");
    CHECK(e.view.hit(e.doc,3,0,false)->start == Pos{0,10});
    for (int n=0; n<8; ++n) mouse(WheelDown,0,0);
    CHECK(e.view.hit(e.doc,3,0,false)->start == Pos{1,0});
    CHECK(e.view.hit(e.doc,3,3,false)->start == Pos{4,0});
    mouse(WheelUp,0,0);
    CHECK(e.view.hit(e.doc,3,0,false)->start == Pos{0,10});
    keys(e,"\006");
    CHECK(e.draw().find("\033[?25h") != SV::npos && !e.doc.dirty());

    load("text\n## **0123456789続き**\nnext",16,12);
    mouse(MouseDown,8,1);
    mouse(MouseDrag,3,2);
    mouse(MouseUp,3,2);
    CHECK(selection() == "89続き");
    keys(e,"\030i");
    CHECK(e.ui.question && e.ui.question->quote == "89続き");
    auto& q = *e.ui.question;
    q.stage = Question::Stage::Answer;
    for (int i = 0; i < 30; ++i) q.answer += "回答\n";
    e.draw();
    CHECK(q.offset == q.maxOffset && q.offset > 0);
    mouse(WheelUp,0,0);
    CHECK(!q.follow && q.offset == q.maxOffset - 1 && selection() == "89続き");
    mouse(WheelDown,0,0);
    CHECK(q.follow && q.offset == q.maxOffset);
    keys(e,"\007\033OP");
    mouse(WheelDown,0,0);
    CHECK(e.ui.helpOffset == 1 && !e.doc.dirty());
}

static void dictionaryTests() {
    Editor e;
    e.resize(72, 16);
    e.doc = Document("📝近所を散歩した。\nSan Francisco\n\n  ");
    const auto revision = e.doc.revision();
    size_t start = e.doc[0].text.find("散歩");
    for (size_t byte : {start, start + 3}) {
        e.doc.cursor = {0, byte};
        keys(e, "\030d");
        CHECK(e.ui.dictionary && e.ui.dictionary->term == "散歩");
        CHECK(e.ui.dictionary->range == std::pair{Pos{0,start}, Pos{0,start+6}});
        CHECK(!e.doc.mark);
        keys(e, "\007");
        CHECK(!e.ui.dictionary && e.doc.cursor == Pos{0,byte} && !e.doc.mark);
    }

    e.doc.cursor = {1,0};
    e.doc.mark = Pos{1,13};
    keys(e, "\030d");
    CHECK(e.ui.dictionary && e.ui.dictionary->term == "San Francisco");
    auto& lookup = *e.ui.dictionary;
    CHECK(lookup.selected == DictionaryLookup::Mac && !lookup.running());
    CHECK(lookup.entries[DictionaryLookup::Wikipedia].state == Definition::Idle);
    CHECK(lookup.entries[DictionaryLookup::OMLX].state == Definition::Idle);
    CHECK(!lookup.advance(e.doc));
    // Navigation and painting must not depend on installed dictionaries or network access.
    lookup.entries[DictionaryLookup::Mac].show("meaning\033[2J");
    lookup.entries[DictionaryLookup::Wikipedia].show("second definition");
    lookup.entries[DictionaryLookup::OMLX].show("third definition");
    auto& entry = lookup.current();
    for (int i = 1; i < 35; ++i) entry.text += "\n説明 " + std::to_string(i);
    auto frame = e.draw();
    CHECK(frame.find("辞書") != SV::npos && frame.find("C-g 閉じる") != SV::npos);
    CHECK(frame.find("[macOS辞書]") != SV::npos && frame.find("1/3") != SV::npos);
    CHECK(frame.find("←→ 切替") != SV::npos && frame.find("Wikipedia(外部)") != SV::npos);
    CHECK(frame.find("meaning\033") == SV::npos && frame.find("\033[?25l") != SV::npos);
    CHECK(entry.pageSize == 10 && entry.offset == 0);
    keys(e, "\016");
    CHECK(entry.offset == 1);
    keys(e, "\020\026");
    CHECK(entry.offset == 10);
    keys(e, "\033v\033[6~\033[5~\033[B");
    CHECK(entry.offset == 1);
    e.key({WheelDown});
    CHECK(entry.offset == 2);
    e.key({WheelUp});
    CHECK(entry.offset == 1);
    keys(e, "\033>\016");
    CHECK(entry.offset == 25 && e.draw().find("説明 34") != SV::npos);
    keys(e, "\033[C");
    frame = e.draw();
    CHECK(lookup.selected == 1 && lookup.current().offset == 0);
    CHECK(frame.find("2/3") != SV::npos && frame.find("[Wikipedia(外部)]") != SV::npos);
    CHECK(frame.find("second definition") != SV::npos && !lookup.current().maxOffset());
    keys(e, "\033[D");
    CHECK(lookup.selected == 0 && entry.offset == 25 && e.draw().find("説明 34") != SV::npos);
    keys(e, "\002");
    CHECK(lookup.selected == 2 && e.draw().find("[oMLX]") != SV::npos);
    keys(e, "\006");
    CHECK(lookup.selected == 0 && entry.offset == 25);
    keys(e, "x\177\030u\033[200~paste\033[201~");
    e.key({MouseDown, {}, 10, 2});
    e.key({MouseUp, {}, 10, 2});
    for (auto [w, h] : {std::pair{42, 7}, {27, 7}, {18, 3}, {2, 3}, {1, 2}, {80, 25}}) {
        e.resize(w, h);
        frame = e.draw();
        CHECK(!frame.empty());
        if (w == 42) CHECK(frame.find("Wikipedia(外部)") != SV::npos);
        if (w == 27) CHECK(frame.find("Wiki(外部)") != SV::npos && frame.find("oMLX") != SV::npos);
        if (w == 18) CHECK(frame.find("macOS辞書") != SV::npos);
        CHECK(entry.pageSize > 0 && entry.offset >= 0 && entry.offset <= entry.maxOffset());
    }
    keys(e, "\033<\020");
    CHECK(entry.offset == 0);
    keys(e, "\007");
    CHECK(!e.ui.dictionary && e.doc.cursor == Pos{1,0} && e.doc.mark == Pos{1,13});
    CHECK(!e.doc.dirty() && e.doc.revision() == revision);
    CHECK(e.draw().find("\033[?25h") != SV::npos);

    e.doc.cursor = {1,13};
    keys(e, "\030d");
    CHECK(e.ui.dictionary && e.ui.dictionary->term == "Francisco");
    e.ui.dictionary->current().show("");
    CHECK(e.draw().find("該当する項目がありません") != SV::npos);
    keys(e, "\033[D");
    CHECK(e.ui.dictionary->selected == DictionaryLookup::OMLX && e.ui.dictionary->running());
    CHECK(e.ui.dictionary->entries[DictionaryLookup::Wikipedia].state == Definition::Idle);
    keys(e, "\033[C");
    CHECK(e.ui.dictionary->selected == DictionaryLookup::Mac && !e.ui.dictionary->running());
    keys(e, "\r");
    CHECK(!e.ui.dictionary && e.doc.cursor == Pos{1,13} && e.doc.mark == e.doc.cursor);
    e.doc.mark.reset();
    for (Pos p : {Pos{2,0}, Pos{3,1}}) {
        e.doc.cursor = p;
        keys(e, "\030d");
        CHECK(!e.ui.dictionary && !e.ui.message.empty() && e.doc.cursor == p);
    }
}

static void exportTests() {
    Editor e;
    e.resize(80,24);
    e.doc = Document("日本語の資料です。\n\n```py\n" + string(50000, 'x') + "\n```");
    e.doc.cursor = {0,3};
    e.doc.mark = {0,9};
    keys(e, "\030e");
    CHECK(e.ui.exporting.active && e.ui.exporting.detected == "ja-JP");
    keys(e, "\033[D");
    CHECK(e.ui.exporting.language() == "ko-KR");
    keys(e, "\033[C\r");
    CHECK(e.ui.input == "無題.html");
    keys(e, "\007");
    CHECK(!e.ui.exporting.active && e.ui.prompt.empty() && !e.doc.dirty());
    CHECK(e.doc.cursor == Pos{0,3} && e.doc.mark == Pos{0,9});
    keys(e, "\030e\020");
    CHECK(e.ui.exporting.item().format == Format::PowerPoint);
    keys(e, "\t\016\r");
    CHECK(e.ui.input == "無題.docx" && e.ui.prompt == "出力先 ja-JP Windows");
    keys(e, "\007\030e\016\016\r");
    CHECK(e.ui.input == "無題.docx" && e.ui.prompt == "出力先 ja-JP Mac");
    keys(e, "\007\030e\016\016\016\r");
    CHECK(e.ui.input == "無題.pdf");
    keys(e, "\007\030es");
    CHECK(e.ui.input == "無題-slides.pdf");
    keys(e, "\007\030ex");
    CHECK(e.ui.input == "無題.pptx");
    keys(e, "\007\030ep");
    CHECK(e.ui.input == "無題.pdf");
    keys(e, "\007");
    CHECK(!e.ui.exporting.job && e.doc.cursor == Pos{0,3} && e.doc.mark == Pos{0,9});
    ExportMenu menu;
    menu.open("\xef\xbb\xbf---\r\nmarp: true\r\nstyle: |\r\n  /* " + string(40000, 'a') +
              " */\r\n---\r\n# 日本語の発表です");
    CHECK(menu.language() == "ja-JP");
    menu.open("---\nmarp: true\nlang: 'en'\n---\n\n# 今日は晴れです。");
    CHECK(menu.language() == "en-US");
    menu.cycle(1);
    CHECK(menu.language() == "ja-JP");
    menu.open("<!-- _class: lead -->\n\n# 日本語資料");
    CHECK(menu.language() == "ja-JP");
    menu.open("# 日本語資料");
    CHECK(menu.language() == "ja-JP");
    menu.open("这是一个演示如何自动识别中文语言的文档。我们要确保文字显示正确。");
    CHECK(menu.language() == "zh-CN");
    menu.open("這是一份以繁體中文撰寫的文件，用於確認語言辨識是否正確。");
    CHECK(menu.language() == "zh-TW");
    menu.open("한국어로 작성된 문서입니다. 언어를 자동으로 인식합니다.");
    CHECK(menu.language() == "ko-KR");
}

static void frameTests() {
    Editor e;
    e.resize(80,24);
    e.doc.insert("# 見出し\n**原文**\n別の行");
    e.doc.cursor = {};
    auto first = e.draw();
    CHECK(first.find("16 文字") != SV::npos);
    CHECK(first.find("# 見出し") != SV::npos && first.find("**原文**") == SV::npos);
    keys(e, "\016");
    auto delta = e.draw();
    CHECK(delta.find("# 見出し") == SV::npos && delta.find("見出し") != SV::npos);
    CHECK(delta.find("**原文**") != SV::npos && delta.find("別の行") == SV::npos);
    keys(e, "\006");
    delta = e.draw();
    CHECK(delta.find("原文") == SV::npos && delta.find("見出し") == SV::npos);
    CHECK(e.draw().size() < 64);
    e.doc.insert("\033]52;c;hidden\a\nxx");
    CHECK(e.draw().find("\033]52;") == SV::npos);
    for (int w : {120, 80, 31, 16, 8, 1}) {
        e.resize(w, 5);
        keys(e, "\033>\026");
        CHECK(!e.draw().empty());
        keys(e, "\023原");
        CHECK(!e.draw().empty());
        keys(e, "\007\033<\030h");
        CHECK(!e.draw().empty());
        keys(e, "\007");
    }
    // Content and cursor must survive OSC background reports and repaints.
    e.resize(90, 25);
    Pos p = e.doc.cursor;
    keys(e, "\033]11;rgb:ffff/ffff/ffff\a");
    CHECK(e.draw().find("48;2;232;244;243") != SV::npos);
    CHECK(e.doc.cursor == p);
    e.doc = Document("字👩‍💻");
    e.resize(26,5);
    CHECK(e.draw().find("2 文字") != SV::npos);
}

static void bench() {
    using Clock = std::chrono::steady_clock;
    using Micros = std::chrono::duration<double, std::micro>;
    string sample;
    for (int i = 0; i < 100000; ++i) sample += "- **記録** 海を歩く 1234.\n";
    Editor e;
    auto t = Clock::now();
    e.doc = Document(sample);
    e.resize(100, 32);
    auto out = e.draw();
    std::printf("%zu bytes, %zu lines, load + initial frame %.2f ms (%zu output bytes)\n",
        sample.size(), e.doc.size(), Micros(Clock::now() - t).count()/1000, out.size());
    auto measure = [&](const char* name, Key a, Key b, int count) {
        std::vector<double> samples;
        size_t total = 0;
        for (int i = 0; i < count; ++i) {
            auto start = Clock::now();
            e.key(i % 2 ? b : a);
            total += e.draw().size();
            samples.push_back(Micros(Clock::now() - start).count());
        }
        std::sort(samples.begin(), samples.end());
        std::printf("%-16s median %7.1f us   p95 %7.1f us   %.0f bytes/frame   n=%d\n",
            name, samples[count/2], samples[count*95/100], static_cast<double>(total)/count, count);
    };
    measure("move sideways", {Right}, {Left}, 2000);
    measure("move vertically", {Down}, {Up}, 2000);
    measure("type / erase", {Character,"海"}, {127}, 2000);
    measure("split / join", {'\r'}, {127}, 200);
    auto load = [&](SV data, Pos at) {
        e = Editor();
        e.doc = Document(data);
        e.doc.cursor = at;
        e.resize(100,32);
        e.draw();
    };
    string table = "前文\n\n|名称|値|\n|---|---:|\n";
    for (int i = 0; i < 5000; ++i) table += "|項目|1234|\n";
    load(table, {});
    measure("before 5k table", {Character,"海"}, {127}, 100);
    load(table, {8,1});
    measure("within 5k table", {Character,"海"}, {127}, 100);
    string list;
    for (int i = 1; i <= 10000; ++i) list += std::to_string(i) + ". 項目\n";
    load(list, {4999,12});
    measure("type in 10k list", {Character,"海"}, {127}, 200);
    measure("renumber / undo", {'\r'}, {ctrl('_')}, 40);
    CHECK(e.doc.contents() == list);
    string paragraph;
    for (int i = 0; i < 1000; ++i) paragraph += "海の見える丘を歩いた";
    load(paragraph, {0,15000});
    measure("word / 10k chars", {meta('f')}, {meta('b')}, 1000);
    measure("10k chars/line", {Character,"海"}, {127}, 100);
    struct rusage rss{};
    getrusage(RUSAGE_SELF, &rss);
    std::printf("peak RSS %.1f MiB (includes test data)\n", rss.ru_maxrss / (1024.0 * 1024));
}

int main(int argc, char** argv) {
    if (argc == 2 && SV(argv[1]) == "--bench") { bench(); return 0; }
    textTests();
    documentTests();
    randomEdits();
    markdownTests();
    inputTests();
    wordTests();
    listTests();
    listIndentTests();
    numberingTests();
    insertTests();
    tableCommandTests();
    codeCommandTests();
    aiEditTests();
    questionTests();
    answerEditTests();
    mouseTests();
    dictionaryTests();
    exportTests();
    frameTests();
    std::puts("OK  Unicode, document, random edits/undo/redo, Markdown, keys, insertion, table and code editing, questions, mouse, dictionary, export, redraw");
}
