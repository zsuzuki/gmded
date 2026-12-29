#include "terminal.hpp"

#include <algorithm>
#include <cerrno>
#include <charconv>
#include <csignal>
#include <stdexcept>
#include <system_error>
#include <sys/event.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace gmd {
namespace {
// SGR mouse reports use one-based cell coordinates. Ignore non-left buttons
// and modified clicks, leaving Shift selection to the terminal.
Key mouseReport(SV s) {
    const char final = s.back();
    if (final != 'M' && final != 'm') return {Unknown};
    s.remove_prefix(1);
    int button, x, y;
    for (int* part : {&button, &x, &y}) {
        const char* end = s.data() + s.size();
        auto result = std::from_chars(s.data(), end, *part);
        if (result.ec != std::errc{} || result.ptr == end || *part < 0 ||
            *result.ptr != (part == &y ? final : ';')) return {Unknown};
        s.remove_prefix(result.ptr - s.data() + 1);
    }
    if (!s.empty() || !x || !y) return {Unknown};
    int code = Unknown;
    if (button == 0) code = final == 'm' ? MouseUp : MouseDown;
    else if (final == 'M' && button == 32) code = MouseDrag;
    else if (final == 'M' && button == 64) code = WheelUp;
    else if (final == 'M' && button == 65) code = WheelDown;
    return {code, {}, x-1, y-1};
}

int sequence(SV s) {
    if (s == "A") return Up;
    if (s == "B") return Down;
    if (s == "C") return Right;
    if (s == "D") return Left;
    if (s == "Z") return BackTab;
    if (s == "H" || s == "1~" || s == "7~") return Home;
    if (s == "F" || s == "4~" || s == "8~") return End;
    if (s == "3~") return Delete;
    if (s == "5~") return PageUp;
    if (s == "6~") return PageDown;
    if (s == "P" || s == "11~") return Help;
    if (s == "1;3D" || s == "1;5D") return meta('b');
    if (s == "1;3C" || s == "1;5C") return meta('f');
    if (s == "3;3~" || s == "3;5~") return meta('d');
    if (s == "1;5H") return meta('<');
    if (s == "1;5F") return meta('>');
    if (s == "47;5u" || s == "95;5u" || s == "45;5u") return ctrl('_');
    if (s == "32;5u" || s == "64;5u") return 0;
    return Unknown;
}

int themeReply(SV data) {
    if (!data.starts_with("11;rgb:")) return Unknown;
    data.remove_prefix(7);
    int lightness = 0;
    for (int factor : {3, 6, 1}) {
        auto end = data.find('/');
        SV hex = data.substr(0, end);
        if (hex.empty() || hex.size() > 4) return Unknown;
        unsigned v = 0;
        auto r = std::from_chars(hex.data(), hex.data() + hex.size(), v, 16);
        if (r.ec != std::errc{} || r.ptr != hex.data() + hex.size()) return Unknown;
        lightness += factor * 255 * v / ((1 << (4 * hex.size())) - 1);
        if (end != SV::npos) data.remove_prefix(end + 1);
        else if (factor != 1) return Unknown;
    }
    return lightness > 1400 ? Light : Dark;
}

[[noreturn]] void fail(const char* what) {
    throw std::system_error(errno, std::generic_category(), what);
}
}

std::vector<Key> Decoder::feed(SV input) {
    pending += input;
    std::vector<Key> events;
    size_t pos = 0;
    while (pos < pending.size()) {
        if (pasting) {
            constexpr SV stop = "\033[201~";
            auto end = pending.find(stop, pos);
            if (end == SV::npos) {
                // Leave a possible split end marker for the next read.
                auto n = std::max(pos, pending.size() - std::min(pending.size(), stop.size() - 1));
                paste.append(pending, pos, n - pos);
                pos = n;
                break;
            }
            paste.append(pending, pos, end - pos);
            events.push_back({Paste, std::move(paste)});
            paste.clear();
            pos = end + stop.size();
            pasting = false;
            continue;
        }
        auto c = static_cast<unsigned char>(pending[pos]);
        if (c == 27) {
            if (pos + 1 == pending.size()) break;
            unsigned char next = pending[pos + 1];
            if (next == '[' || next == 'O') {
                size_t end = pos + 2;
                while (end < pending.size() && pending[end] >= ' ' && pending[end] <= '?') ++end;
                if (end == pending.size() && end - pos < 128) break;
                if (end == pending.size()) { pos = end; break; }
                auto s = SV(pending).substr(pos + 2, end - pos - 1);
                if (next == '[' && s.starts_with('<')) events.push_back(mouseReport(s));
                else if (s == "200~") pasting = true;
                else events.push_back({sequence(s)});
                pos = end + 1;
            } else if (next == ']') {
                size_t end = pending.find_first_of("\a\033", pos + 2);
                if (end == SV::npos) {
                    if (pending.size() - pos > 4096) pos = pending.size();
                    break;
                }
                if (pending[end] == 27 && end + 1 == pending.size()) break;
                events.push_back({themeReply(SV(pending).substr(pos + 2, end - pos - 2))});
                pos = end + (pending[end] == 27 ? 2 : 1);
            } else {
                events.push_back({next == 27 || next == ctrl('g') ? ctrl('g') : meta(next)});
                pos += 2;
            }
        } else if (c < 128) {
            events.push_back({c, c >= 32 && c < 127 ? pending.substr(pos, 1) : ""});
            ++pos;
        } else {
            size_t n = c >= 0xf0 ? 4 : c >= 0xe0 ? 3 : c >= 0xc2 ? 2 : 1;
            if (pending.size() - pos < n) break;
            auto s = SV(pending).substr(pos, n);
            if (!validText(s)) { ++pos; continue; }
            events.push_back({Character, std::string(s)});
            pos += n;
        }
    }
    pending.erase(0, pos);
    return events;
}

Terminal::Terminal() {
    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        throw std::runtime_error("Ghostty のターミナルで起動してください");
    if (tcgetattr(STDIN_FILENO, &original) < 0) fail("tcgetattr");
    queue = kqueue();
    if (queue < 0) fail("kqueue");
    struct kevent e;
    EV_SET(&e, STDIN_FILENO, EVFILT_READ, EV_ADD, 0, 0, nullptr);
    if (kevent(queue, &e, 1, nullptr, 0, nullptr) < 0) fail("kevent");
    for (int s : {SIGWINCH, SIGTERM, SIGHUP, SIGINT, SIGTSTP, SIGQUIT}) {
        signal(s, SIG_IGN);
        EV_SET(&e, s, EVFILT_SIGNAL, EV_ADD, 0, 0, nullptr);
        if (kevent(queue, &e, 1, nullptr, 0, nullptr) < 0) fail("signal");
    }
    signal(SIGPIPE, SIG_IGN);
    try { enter(); } catch (...) { leave(); throw; }
}

Terminal::~Terminal() {
    leave();
    if (queue >= 0) close(queue);
}

void Terminal::enter() {
    termios raw = original;
    cfmakeraw(&raw);
    raw.c_cc[VMIN] = 1;
    raw.c_cc[VTIME] = 0;
    if (tcsetattr(STDIN_FILENO, TCSANOW, &raw) < 0) fail("tcsetattr");
    active = true;
    send("\033[?1049h\033[?7l\033[?2004h\033[?1006h\033[?1002h\033[6 q\033]11;?\033\\");
}

void Terminal::leave() noexcept {
    if (!active) return;
    try { send("\033[?2026l\033[0m\033[0 q\033[?25h\033[?1002l\033[?1006l\033[?2004l\033[?7h\033[?1049l"); } catch (...) {}
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &original);
    active = false;
}

void Terminal::suspend() {
    leave();
    raise(SIGSTOP);
    enter();
}

Terminal::Event Terminal::wait(std::chrono::milliseconds timeout) {
    struct kevent e;
    const bool idle = timeout == std::chrono::milliseconds::max();
    const timespec interval{timeout.count() / 1000, (timeout.count() % 1000) * 1000000};
    int count;
    do {
        count = kevent(queue, nullptr, 0, &e, 1, idle ? nullptr : &interval);
    } while (count < 0 && errno == EINTR);
    if (count < 0) fail("kevent");
    if (!count) return Tick;
    if (e.filter == EVFILT_READ) return Input;
    if (e.ident == SIGWINCH) return Resize;
    if (e.ident == SIGTSTP) return Suspend;
    return Exit;
}

std::pair<int,int> Terminal::size() const {
    winsize ws{};
    if (ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col && ws.ws_row)
        return {ws.ws_col, ws.ws_row};
    return {80, 24};
}

void Terminal::send(SV data) {
    while (!data.empty()) {
        auto n = write(STDOUT_FILENO, data.data(), data.size());
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) fail("terminal write");
        data.remove_prefix(n);
    }
}
}
