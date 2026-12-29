#include "editor.hpp"

#include <cerrno>
#include <cstdio>
#include <unistd.h>

using namespace gmd;

static void usage() {
    std::puts(
        "gmded [--] [file.md]\n"
        "Ghostty 用 Markdown エディタ。ファイルを省略すると新規バッファを開きます。\n"
        "C-x i 編集・選択範囲か現在行を引用して oMLX に質問   C-x I 挿入\n"
        "C-x a AI編集（選択範囲・現在行・表・Marp ヘッダ）   Enter 適用   C-g 取消\n"
        "C-x T 翻訳（← → 訳先、Enter 翻訳、C-x i 置き換え）   C-x q 質問・翻訳・AI編集画面\n"
        "C-x d 辞書（← → で macOS / Wikipedia / oMLX）  C-x e 書き出し\n"
        "C-x C-f 開く (Tab 補完)   C-x C-s 保存   C-x C-c 終了   C-s 検索   C-_ 元に戻す   C-x C-h / C-x ? / F1 ヘルプ");
}

int main(int argc, char** argv) try {
    int i = 1;
    if (i < argc && SV(argv[i]) == "--") ++i;
    else if (i < argc && (SV(argv[i]) == "-h" || SV(argv[i]) == "--help")) { usage(); return 0; }
    else if (i < argc && SV(argv[i]).starts_with('-')) { usage(); return 2; }
    if (argc - i > 1) { usage(); return 2; }
    Editor editor(i < argc ? argv[i] : "");
    Decoder decoder;
    Terminal terminal;
    auto resize = [&] {
        auto [w, h] = terminal.size();
        editor.resize(w, h);
    };
    resize();
    auto& model = editor.ui.model;
    model.advance(false);
    terminal.send(editor.draw());
    for (;;) {
        auto& dictionary = editor.ui.dictionary;
        bool busy = editor.requesting() || editor.ui.exporting.job || (dictionary && dictionary->running());
        auto event = terminal.wait(busy ? std::chrono::milliseconds(30) : model.delay());
        if (event == Terminal::Exit) return editor.doc.dirty() ? 1 : 0;
        if (event == Terminal::Input) {
            char buf[16384];
            auto n = read(STDIN_FILENO, buf, sizeof buf);
            if (n < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (n <= 0) return editor.doc.dirty() ? 1 : 0;
            auto keys = decoder.feed(SV(buf, n));
            if (keys.empty()) continue;
            for (const auto& k : keys) {
                editor.key(k);
                if (editor.exiting) return 0;
                if (editor.suspend) {
                    terminal.suspend();
                    editor.suspend = false;
                    resize();
                }
            }
        } else if (event != Terminal::Tick) {
            if (event == Terminal::Suspend) terminal.suspend();
            resize();
        }
        bool changed = editor.advanceQuestion();
        if (model.advance(editor.ui.question != nullptr)) changed = true;
        if (dictionary && dictionary->advance(editor.doc)) changed = true;
        if (editor.advanceExport()) changed = true;
        if (event == Terminal::Tick && !changed) continue;
        terminal.send(editor.draw());
    }
} catch (const std::exception& e) {
    std::fprintf(stderr, "gmded: %s\n", clip(e.what(), 512).c_str());
    return 1;
}
