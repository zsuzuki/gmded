#include "document.hpp"

#include <CoreFoundation/CFStringTokenizer.h>
#include <algorithm>
#include <stdexcept>

namespace gmd {
Fence Fence::next(SV s) const {
    auto pos = s.find_first_not_of(' ');
    if (pos > 3 || (s[pos] != '`' && s[pos] != '~')) return *this;
    s.remove_prefix(pos);
    char c = s.front();
    size_t n = 1;
    while (n < s.size() && s[n] == c) ++n;
    if (n < 3) return *this;
    s.remove_prefix(n);
    if (marker) {
        if (marker == c && n >= count && s.find_first_not_of(" \t") == SV::npos) return {};
        return *this;
    }
    if (c == '`' && s.find('`') != SV::npos) return {};
    return {c, n};
}

static std::vector<Line> split(SV input) {
    std::vector<Line> result;
    for (;;) {
        size_t i = input.find_first_of("\r\n");
        SV eol;
        if (i != SV::npos) {
            eol = input[i] == '\n' ? "\n" : input.substr(i, 2) == "\r\n" ? "\r\n" : "\r";
        }
        result.push_back({std::string(input.substr(0, i)), eol, {}, {}});
        if (eol.empty()) break;
        input.remove_prefix(i + eol.size());
    }
    return result;
}

void Document::Lines::splice(size_t start, size_t count, std::vector<Line>& replacement) {
    if (count == replacement.size()) {
        for (size_t i = 0; i < count; ++i) (*this)[start + i] = std::move(replacement[i]);
        return;
    }
    auto first = slots.begin();
    if (gap && start < gapAt)
        std::move_backward(first + start, first + gapAt, first + gapAt + gap);
    else if (gap && start > gapAt)
        std::move(first + gapAt + gap, first + start + gap, first + gapAt);
    gapAt = start;
    // Empty the removed range before absorbing it into the gap.
    for (size_t i = 0; i < count; ++i) slots[start + gap + i] = {};
    gap += count;
    if (gap < replacement.size()) {
        const auto extra = replacement.size() - gap + std::clamp<size_t>(size()/32, 64, 4096);
        slots.insert(slots.begin() + start, extra, Line{});
        gap += extra;
    }
    std::move(replacement.begin(), replacement.end(), slots.begin() + start);
    gapAt += replacement.size();
    gap -= replacement.size();
}

Document::Document(SV input) {
    if (!validText(input)) throw std::runtime_error("UTF-8 のテキストファイルを指定してください");
    if ((bom = input.starts_with("\xef\xbb\xbf"))) input.remove_prefix(3);
    lines.slots = split(input);
    for (const auto& line : lines.slots) textCharacters += graphemeCount(line.text);
    if (size() > 1) newline = lines[0].eol;
    updateFences(0, size());
    singleLineSince = serial;
}

// Ordinary typing only touches one line. A modified fence can affect subsequent lines.
void Document::updateFences(size_t begin, size_t end) {
    Fence f = begin ? lines[begin - 1].out : Fence{};
    for (size_t i = begin; i < size(); ++i) {
        auto& line = lines[i];
        if (i >= end && line.in == f) break;
        line.in = f;
        line.out = f = f.next(line.text);
        line.version = ++serial;
    }
}

std::string Document::slice(Pos a, Pos b) const {
    if (a.line == b.line) return lines[a.line].text.substr(a.byte, b.byte - a.byte);
    std::string text = lines[a.line].text.substr(a.byte);
    for (size_t i = a.line; i < b.line; ++i) {
        text += lines[i].eol;
        if (i + 1 < b.line) text += lines[i + 1].text;
    }
    return text.append(lines[b.line].text, 0, b.byte);
}

std::string Document::contents() const {
    std::string out;
    if (bom) out += "\xef\xbb\xbf";
    for (size_t i = 0; i < size(); ++i) {
        out += lines[i].text;
        out += lines[i].eol;
    }
    return out;
}

std::string Document::normalize(SV input) const {
    std::string result;
    for (size_t i = 0; i < input.size(); ++i) {
        if (input[i] == '\r' || input[i] == '\n') {
            result += newline;
            if (input[i] == '\r' && i + 1 < input.size() && input[i+1] == '\n') ++i;
        } else result += input[i];
    }
    return result;
}

std::pair<Pos, Pos> Document::region() const {
    const Pos other = mark.value_or(cursor);
    return std::minmax(cursor, other);
}

Document::SavedRegion Document::saveRegion(Pos a, Pos b) const {
    return {a, b, applied, applied ? history[applied - 1].id : 0};
}

std::optional<std::pair<Pos, Pos>> Document::resolve(SavedRegion r) const {
    // Undo followed by a new edit can discard the branch containing the region.
    if (r.depth > history.size() || (r.depth && history[r.depth - 1].id != r.editId))
        return {};
    auto move = [&](Pos start, Pos before, Pos after) {
        if (start >= r.end) return true;
        if (before > r.start) return false; // the edit overlaps the saved text
        for (Pos* p : {&r.start, &r.end}) {
            if (p->line == before.line) p->byte = p->byte - before.byte + after.byte;
            p->line = p->line - before.line + after.line;
        }
        return true;
    };
    for (size_t i = r.depth; i < applied; ++i) {
        const auto& e = history[i];
        if (!move(e.start, e.oldEnd, e.newEnd)) return {};
    }
    for (size_t i = r.depth; i > applied; --i) {
        const auto& e = history[i - 1];
        if (!move(e.start, e.newEnd, e.oldEnd)) return {};
    }
    return std::pair{r.start, r.end};
}

const Layout& Document::layout(size_t i) const {
    auto& l = lines[i];
    if (cachedId != l.version || cachedWidth != wrap) {
        cached.reset(l.text, wrap);
        cachedWidth = wrap;
        cachedId = l.version;
    }
    return cached;
}

Stop Document::here() const {
    auto& l = layout(cursor.line);
    return l.stops[l.at(cursor.byte)];
}

Pos Document::snap(Pos p) const {
    auto& l = layout(p.line);
    return {p.line, l.stops[l.at(p.byte)].byte};
}

Pos Document::step(Pos p, int direction) const {
    auto& l = layout(p.line);
    size_t i = l.at(p.byte);
    if (direction < 0) {
        if (i) return {p.line, l.stops[i - 1].byte};
        if (p.line) return {p.line - 1, lines[p.line - 1].text.size()};
    } else {
        if (i + 1 < l.stops.size()) return {p.line, l.stops[i + 1].byte};
        if (p.line + 1 < size()) return {p.line + 1, 0};
    }
    return p;
}

// CoreFoundation's double-click tokens include spaces and punctuation. Convert
// consecutive UTF-16 ranges to UTF-8 offsets without rescanning the prefix.
static void findWordBreaks(SV line, std::vector<size_t>& breaks) {
    breaks.clear();
    auto text = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(line.data()),
                                        line.size(), kCFStringEncodingUTF8, false);
    if (!text) return;
    auto tokenizer = CFStringTokenizerCreate(nullptr, text, CFRangeMake(0, CFStringGetLength(text)),
                                              kCFStringTokenizerUnitWordBoundary, nullptr);
    if (tokenizer) {
        breaks.push_back(0);
        while (CFStringTokenizerAdvanceToNextToken(tokenizer) != kCFStringTokenizerTokenNone) {
            auto range = CFStringTokenizerGetCurrentTokenRange(tokenizer);
            CFIndex bytes = 0;
            CFStringGetBytes(text, range, kCFStringEncodingUTF8, 0, false, nullptr, 0, &bytes);
            breaks.push_back(breaks.back() + bytes);
        }
        CFRelease(tokenizer);
    }
    CFRelease(text);
}

std::pair<Pos, Pos> Document::wordRange(Pos p) const {
    const auto& line = lines[p.line];
    if (p.byte == line.text.size()) return {p, p};
    // Tokenize lazily and keep just the last logical line, independent of wrapping.
    if (wordLineId != line.version) {
        findWordBreaks(line.text, wordBreaks);
        wordLineId = line.version;
    }
    auto end = std::upper_bound(wordBreaks.begin(), wordBreaks.end(), p.byte);
    if (end == wordBreaks.end()) return {p, step(p, 1)};
    return {snap({p.line, end[-1]}), snap({p.line, *end})};
}

Pos Document::word(Pos p, int direction) const {
    std::optional<Pos> limit;
    for (;;) {
        Pos q = step(p, direction);
        if (q == p) break;
        Pos glyph = std::min(p, q);
        SV line = lines[p.line].text;
        if (p.line != q.line || !isWord(line.substr(glyph.byte))) {
            if (limit) break;
        } else if (!limit) {
            // Keep Emacs-style separators (e.g. foo.bar) even inside a macOS token.
            if (layout(p.line).ascii) limit = Pos{p.line, direction < 0 ? 0 : line.size()};
            else {
                auto [a, b] = wordRange(glyph);
                limit = direction < 0 ? a : b;
            }
        }
        p = q;
        if (p == limit) break;
    }
    return p;
}

Pos Document::vertical(Pos p, int direction, int x) const {
    auto& l = layout(p.line);
    int row = l.stops[l.at(p.byte)].row + direction;
    if (row < 0) {
        if (!p.line) return {};
        --p.line;
        row = layout(p.line).rows() - 1;
    } else if (row >= l.rows()) {
        if (++p.line == size()) return end();
        row = 0;
    }
    return {p.line, layout(p.line).nearest(row, x)};
}

Pos Document::replace(Pos a, Pos b, SV text) {
    if (a.line == b.line && text.find_first_of("\r\n") == SV::npos) {
        uint64_t before = serial;
        // Typing can join adjacent graphemes. Reuse the cursor line's layout.
        auto length = [&] {
            return a.line == cursor.line ? layout(a.line).stops.size() - 1 : graphemeCount(lines[a.line].text);
        };
        textCharacters -= length();
        lines[a.line].text.replace(a.byte, b.byte - a.byte, text);
        updateFences(a.line, a.line + 1);
        textCharacters += length();
        if (lastLine != a.line) singleLineSince = before;
        if (serial != before + 1) singleLineSince = serial;
        lastLine = a.line;
        return {a.line, a.byte + text.size()};
    }
    auto insert = split(text);
    insert.front().text.insert(0, lines[a.line].text, 0, a.byte);
    const Pos after{a.line + insert.size() - 1, insert.back().text.size()};
    insert.back().text.append(lines[b.line].text, b.byte);
    insert.back().eol = lines[b.line].eol;
    for (size_t i = a.line; i <= b.line; ++i) textCharacters -= graphemeCount(lines[i].text);
    for (const auto& line : insert) textCharacters += graphemeCount(line.text);
    lines.splice(a.line, b.line - a.line + 1, insert);
    updateFences(a.line, after.line + 1);
    singleLineSince = serial;
    return after;
}

void Document::edit(Pos a, Pos b, std::string text, bool merge, std::optional<Pos> destination) {
    mark.reset();
    if (a == b && text.empty()) return;
    Edit change{a, b, {}, cursor, {}, slice(a, b), std::move(text)};
    if (applied < history.size()) {
        history.resize(applied);
        if (saved && *saved > applied) saved.reset();
    }
    change.newEnd = replace(a, b, change.added);
    change.id = serial;
    change.to = cursor = snap(destination.value_or(change.newEnd));
    merge = merge && a == b && !destination;
    if (merge && typing && history.back().newEnd == a) {
        auto& last = history.back();
        last.added += change.added;
        last.newEnd = change.newEnd;
        last.to = cursor;
        last.id = change.id;
    } else {
        history.push_back(std::move(change));
        ++applied;
    }
    typing = merge;
}

void Document::amendLine(Pos start, size_t length, std::string text) {
    auto adjust = [&](Pos p) {
        if (p.line == start.line && p.byte > start.byte) {
            const size_t offset = p.byte - start.byte;
            p.byte = start.byte + (offset >= length ? text.size() + offset - length
                                                    : std::min(offset, text.size()));
        }
        return p;
    };
    auto anchor = mark;
    if (anchor) *anchor = adjust(*anchor);
    Pos point = adjust(cursor);
    edit(start, {start.line, start.byte + length}, std::move(text), false, point);
    history.back().continuation = true;
    mark = anchor;
}

// Insert before a logical line, including the position past an unterminated EOF.
void Document::insertLines(size_t at, std::string text, size_t byte) {
    Pos pos = at < size() ? Pos{at, 0} : end();
    if (at == size()) text.insert(0, newline);
    else if (!text.ends_with(newline)) text += newline;
    edit(pos, pos, std::move(text), false, Pos{at, byte});
}

void Document::insert(std::string text, bool merge) {
    auto [a, b] = region();
    edit(a, b, std::move(text), merge);
}

bool Document::undo() {
    stopTyping();
    mark.reset();
    if (!applied) return false;
    do {
        auto& e = history[--applied];
        replace(e.start, e.newEnd, e.removed);
        cursor = e.from;
    } while (applied && history[applied].continuation);
    return true;
}

bool Document::redo() {
    stopTyping();
    mark.reset();
    if (applied == history.size()) return false;
    do {
        auto& e = history[applied++];
        replace(e.start, e.oldEnd, e.added);
        cursor = e.to;
    } while (applied < history.size() && history[applied].continuation);
    return true;
}
}
