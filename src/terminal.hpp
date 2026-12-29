#pragma once

#include "text.hpp"
#include <chrono>
#include <termios.h>
#include <utility>

namespace gmd {
constexpr int ctrl(char ch) { return ch & 31; }
constexpr int meta(int ch) { return 0x100 | ch; }
enum Special {
    Character = 512, Paste, Up, Down, Left, Right, Home, End, PageUp, PageDown,
    Delete, BackTab, Help, Light, Dark, Unknown,
    MouseDown, MouseDrag, MouseUp, WheelUp, WheelDown
};
struct Key {
    int code;
    std::string text = {};
    int x = 0, y = 0; // zero-based terminal cells for mouse events
    bool mouse() const { return code >= MouseDown && code <= WheelDown; }
    bool printable() const { return (code >= 32 && code < 127) || code == Character; }
};

class Decoder {
    std::string pending, paste;
    bool pasting = false;
public:
    std::vector<Key> feed(SV input);
};

class Terminal {
    termios original{};
    int queue = -1;
    bool active = false;
    void enter();
    void leave() noexcept;
public:
    Terminal();
    ~Terminal();
    Terminal(const Terminal&) = delete;
    Terminal& operator=(const Terminal&) = delete;
    enum Event { Input, Resize, Suspend, Exit, Tick };
    Event wait(std::chrono::milliseconds timeout);
    void suspend();
    std::pair<int,int> size() const;
    void send(SV data);
};
}
