#include "editor.hpp"

#include <CoreFoundation/CFStringTokenizer.h>
#include <algorithm>

namespace gmd {
namespace {
// Use the macOS double-click word boundaries, including Japanese words
// without spaces. CoreFoundation indexes UTF-16, while Document uses UTF-8.
View::Hit wordAt(const Document& doc, View::Hit hit) {
    if (hit.start == hit.end) return hit;
    SV line = doc[hit.start.line].text;
    auto text = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(line.data()),
                                        line.size(), kCFStringEncodingUTF8, false);
    if (!text) return hit;
    auto tokenizer = CFStringTokenizerCreate(nullptr, text, CFRangeMake(0, CFStringGetLength(text)),
                                              kCFStringTokenizerUnitWordBoundary, nullptr);
    if (tokenizer) {
        CFIndex index = 0;
        for (unsigned char c : line.substr(0, hit.start.byte))
            if ((c & 0xc0) != 0x80) index += c >= 0xf0 ? 2 : 1;
        if (CFStringTokenizerGoToTokenAtIndex(tokenizer, index) != kCFStringTokenizerTokenNone) {
            auto range = CFStringTokenizerGetCurrentTokenRange(tokenizer);
            auto byte = [&](CFIndex n) {
                CFIndex size = 0;
                CFStringGetBytes(text, CFRangeMake(0,n), kCFStringEncodingUTF8, 0, false, nullptr, 0, &size);
                return static_cast<size_t>(size);
            };
            if (range.location >= 0 && range.length > 0) {
                hit.start.byte = std::min(hit.start.byte, byte(range.location));
                hit.end.byte = std::max(hit.end.byte, byte(range.location + range.length));
                hit.start = doc.snap(hit.start);
                hit.end = doc.snap(hit.end);
            }
        }
        CFRelease(tokenizer);
    }
    CFRelease(text);
    return hit;
}

// A source span may be shorter or longer than its displayed glyph (bullets,
// table padding, entities). A purely decorative span uses the nearest edge.
View::Hit sourceHit(const Document& doc, size_t i, const Rich& r, size_t a, size_t b) {
    const size_t size = doc[i].text.size();
    auto point = [&](size_t n) { return doc.snap({i, std::min(n, size)}); };
    size_t edge = 0;
    for (size_t k = 0; k < r.spans.size(); ++k) {
        const auto& span = r.spans[k];
        size_t next = k + 1 == r.spans.size() ? r.text.size() : r.spans[k+1].byte;
        if (span.source == SV::npos) continue;
        if (a < span.byte) break;
        edge = span.source + span.length;
        if (a < next) {
            if (next - span.byte != span.length) return {point(span.source), point(edge)};
            return {point(span.source + a - span.byte), point(span.source + b - span.byte)};
        }
    }
    return {point(edge), point(edge)};
}
}

std::optional<View::Hit> View::hit(const Document& d, int x, int y, bool dragging) {
    if (displayed.empty() || (!dragging && (y < margin || y >= rows - 1))) return {};
    y -= margin;
    if (y >= static_cast<int>(displayed.size()) && static_cast<int>(displayed.size()) < bodyRows())
        return Hit{d.end(), d.end()};
    const auto& row = displayed[std::clamp(y, 0, static_cast<int>(displayed.size()) - 1)];
    const size_t i = row.at.line;
    if (i >= d.size()) return {};
    Rich rendered;
    Layout preview;
    if (!row.raw) {
        rendered = markdown.render(d, i);
        preview.reset(rendered.text, d.wrap);
    }
    const Layout& layout = row.raw ? d.layout(i) : preview;
    auto it = std::upper_bound(layout.stops.begin(), layout.stops.end(),
        std::pair{row.at.row, std::max(0, x - left)},
        [](auto pos, const Stop& s) { return pos < std::pair{s.row, s.x}; });
    if (it == layout.stops.begin()) return {};
    const auto& s = it[-1];
    if (it == layout.stops.end()) {
        Pos end{i, d[i].text.size()};
        return Hit{end, end};
    }
    if (x - left >= s.x + s.cells) {
        Pos end = row.raw ? Pos{i, it->byte} : sourceHit(d, i, rendered, s.byte, it->byte).end;
        return Hit{end, end};
    }
    if (row.raw) return Hit{{i, s.byte}, {i, it->byte}};
    return sourceHit(d, i, rendered, s.byte, it->byte);
}

void View::scroll(const Document& d, const UI& ui, int direction) {
    if (displayed.empty() || top.line >= d.size() || bottom.line >= d.size()) return;
    auto advance = [&](Anchor& at) {
        if (direction > 0) {
            if (at.row + 1 < static_cast<int>(line(d,ui,at.line).size())) ++at.row;
            else if (at.line + 1 < d.size()) at = {at.line + 1, 0};
            else return false;
        } else {
            if (at.row) --at.row;
            else if (at.line) {
                --at.line;
                at.row = static_cast<int>(line(d,ui,at.line).size()) - 1;
            } else return false;
        }
        return true;
    };
    if (direction > 0) {
        if (!advance(bottom)) return;
        advance(top);
    } else {
        if (!advance(top)) return;
        advance(bottom);
    }
    scrolling = true;
}

void Editor::selectWord(View::Hit hit) {
    auto span = wordAt(doc, hit);
    if (span.start == span.end) return;
    doc.mark = span.start;
    doc.cursor = span.end;
}

void Editor::mouseKey(const Key& k) {
    const bool wheel = k.code == WheelUp || k.code == WheelDown;
    const int delta = k.code == WheelUp ? -1 : 1;
    if (ui.dictionary) {
        if (wheel) ui.dictionary->current().scroll(delta);
        return;
    }
    if (ui.question && ui.question->visible) {
        auto& q = *ui.question;
        if (wheel && q.apply == Question::Apply::None) {
            q.offset = std::clamp(q.offset + delta, 0, q.maxOffset);
            q.follow = q.offset == q.maxOffset;
        }
        return;
    }
    if (ui.help) {
        if (wheel) ui.helpOffset = std::clamp(ui.helpOffset + delta, 0, view.maxHelpOffset());
        return;
    }
    if (mode != Mode::Edit || ui.insert.active() || ui.exporting.active) return;
    if (wheel) {
        if (mouse.held) return;
        mouse = {};
        view.scroll(doc, ui, delta);
        return;
    }
    if (k.code == MouseDown) {
        using namespace std::chrono;
        auto now = steady_clock::now();
        // On the first click a preview can become raw Markdown under the
        // pointer. Reuse its original source position for the next clicks.
        if (!mouse.held && mouse.clicks && mouse.clicks < 3 && mouse.x == k.x && mouse.y == k.y &&
            now - mouse.time < milliseconds(500)) {
            ++mouse.clicks;
        } else {
            auto hit = view.hit(doc, k.x, k.y, false);
            if (!hit) { mouse = {}; return; }
            mouse.anchor = *hit;
            mouse.clicks = 1;
        }
        mouse.time = now;
        mouse.x = k.x;
        mouse.y = k.y;
        mouse.held = true;
        doc.stopTyping();
        appendKill = false;
        desiredX = -1;
        ui.message.clear();
        view.beginDrag();
        doc.mark.reset();
        doc.cursor = mouse.anchor.start;
        if (mouse.clicks == 2) selectWord(mouse.anchor);
        if (mouse.clicks == 3) {
            doc.cursor.byte = doc[doc.cursor.line].text.size();
            if (doc.cursor.byte) doc.mark = Pos{doc.cursor.line, 0};
        }
    } else if (mouse.held) {
        if (k.code == MouseUp) {
            mouse.held = false;
            view.followCursor();
        }
        if (k.x == mouse.x && k.y == mouse.y) return;
        auto hit = view.hit(doc, k.x, k.y, true);
        if (!hit) return;
        mouse.clicks = 0;
        mouse.x = k.x;
        mouse.y = k.y;
        if (hit->start < mouse.anchor.start) {
            doc.mark = mouse.anchor.end;
            doc.cursor = hit->start;
        } else {
            doc.mark = mouse.anchor.start;
            doc.cursor = hit->end;
        }
    }
}
}
