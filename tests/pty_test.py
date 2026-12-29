"""End-to-end input, TTY restore, drawing and disk I/O, with no third-party Python packages."""

import fcntl
import os
from pathlib import Path
import select
import shutil
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest
from unittest.mock import patch
import xml.etree.ElementTree as ET
import zipfile

EXE = str(Path(sys.argv.pop(1) if len(sys.argv) > 1 else "./gmded").resolve())
FRAME = b"\x1b[?2026l"
QUIT = b"\x18\x03"
SAVE = b"\x18\x13"
OPEN = b"\x18\x06"
AS = b"\x18\x17"
EXPORT = b"\x18e"


class Session:
    def __init__(self, *paths):
        self.master, self.slave = os.openpty()
        self.original = termios.tcgetattr(self.slave)
        self.size(90, 28)
        self.proc = subprocess.Popen([EXE, *paths], stdin=self.slave, stdout=self.slave,
                                     stderr=self.slave, close_fds=True)
        self.initial = self.read()

    def size(self, w, h):
        fcntl.ioctl(self.slave, termios.TIOCSWINSZ, struct.pack("HHHH", h, w, 0, 0))

    def read(self, marker=FRAME, timeout=3):
        data = bytearray()
        until = time.monotonic() + timeout
        while marker not in data and time.monotonic() < until:
            if select.select([self.master], [], [], .1)[0]:
                chunk = os.read(self.master, 65536)
                if not chunk:
                    break
                data += chunk
            elif self.proc.poll() is not None:
                break
        if marker not in data:
            raise AssertionError(f"Missing {marker!r} status={self.proc.poll()} data={data[-400:]!r}")
        return bytes(data)

    def send(self, data):
        if isinstance(data, str):
            data = data.encode()
        while data:
            data = data[os.write(self.master, data):]

    def step(self, data):
        self.send(data)
        return self.read()

    def finish(self, data=QUIT):
        self.send(data)
        leaving = self.read(b"\x1b[?1049l")
        assert all(mode in leaving for mode in (b"\x1b[?2004l", b"\x1b[?1002l", b"\x1b[?1006l"))
        assert self.proc.wait(2) == 0
        assert self.original == termios.tcgetattr(self.slave), "TTY state was not restored"

    def close(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait()
        os.close(self.slave)
        os.close(self.master)


class Integration(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="gmded-")
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "日記.md"

    def session(self, *paths):
        # Keep general editor tests independent of the user's local oMLX.
        with patch.dict(os.environ, GMDED_OMLX_PORT="0"):
            s = Session(*paths)
        self.addCleanup(s.close)
        return s

    def test_preview_resize_save_undo(self):
        original = "\ufeff# 海\r\n**青い**\r\n終"
        self.path.write_bytes(original.encode())
        self.path.chmod(0o640)
        s = self.session(self.path)
        self.assertIn(b"\x1b[?2004h", s.initial)
        self.assertIn("# 海".encode(), s.initial)
        self.assertNotIn(b"**", s.initial)
        output = s.step(b"\x0e")
        self.assertIn("**青い**".encode(), output)
        self.assertNotIn("# 海".encode(), output)
        self.assertIn(b"\x1b[3;4H", output)
        self.assertNotIn(b"\x1b[2J", output)
        self.assertIn(b"\x1b[3;6H", s.step("空"))
        s.size(42, 12)
        s.proc.send_signal(signal.SIGWINCH)
        self.assertIn(b"\x1b[12;1H", s.read())
        self.assertIn("保存しました".encode(), s.step(SAVE))
        self.assertEqual(self.path.read_bytes(), original.replace("**青", "空**青").encode())
        self.assertEqual(stat.S_IMODE(self.path.stat().st_mode), 0o640)
        s.step(b"\x1f" + SAVE)
        self.assertEqual(self.path.read_bytes(), original.encode())
        s.finish()

    def test_paste_is_atomic_and_literal(self):
        s = self.session(self.path)
        payload = "が 👨‍👩‍👧\r\n**abc**\r\x18\x03\x1b]52;c;ignored\a"
        out = s.step("\x1b[200~" + payload + "\x1b[201~")
        self.assertNotIn(b"\x1b]52;", out)
        self.assertNotIn(b"\x1b[?1049l", out)
        s.step(b"\x18u")
        self.assertNotIn("保存して".encode(), s.step(b"\x18r" + SAVE))
        self.assertEqual(self.path.read_bytes(), payload.replace("\r\n","\n").replace("\r","\n").encode())
        s.finish()

    def test_unnamed_quit_and_write(self):
        s = self.session()
        s.step("# テスト\r👩‍💻が\x7f猫")
        self.assertIn("保存して".encode(), s.step(QUIT))
        s.step(b"\x07")
        self.assertIn("新規保存先".encode(), s.step(QUIT + b"y"))
        s.finish(str(self.path) + "\r")
        self.assertEqual(self.path.read_text(), "# テスト\n👩‍💻猫")

    def test_open_completion_and_switch(self):
        self.path.write_text("old\nobsolete")
        folder = self.path.parent / "原稿 1"
        folder.mkdir()
        (folder / "旅日記A.md").write_text("first")
        second = folder / "旅日記B.md"
        second.write_bytes(b"second\r\nnew")
        (folder / ".secret").write_text("hidden")
        with patch.dict(os.environ, HOME=str(self.path.parent)):
            s = self.session(self.path)
        self.assertIn(b"Tab", s.step(OPEN))
        self.assertIn("~/原稿 1/".encode(), s.step("~/原\t"))
        choices = s.step("\t")
        self.assertIn("~/原稿 1/旅日記".encode(), choices)
        self.assertIn("旅日記A.md".encode(), choices)
        self.assertIn("旅日記B.md".encode(), choices)
        self.assertNotIn(b".secret", choices)
        self.assertIn("~/原稿 1/旅日記A.md".encode(), s.step(b"\t"))
        self.assertIn("~/原稿 1/旅日記B.md".encode(), s.step(b"\x1b[Z"))
        frame = s.step(b"\r")
        self.assertIn(b"second", frame)
        self.assertIn(b"new", frame)
        self.assertNotIn(b"obsolete", frame)
        s.step(b"!" + SAVE)
        s.finish()
        self.assertEqual(second.read_bytes(), b"!second\r\nnew")
        self.assertEqual(self.path.read_text(), "old\nobsolete")

    def test_open_retry_cancel_and_discard(self):
        self.path.write_text("original")
        target = self.path.with_name("next.md")
        target.write_bytes(b"bad\x00")
        s = self.session(self.path)
        s.step("edit")
        self.assertIn("補完候補がありません".encode(), s.step(OPEN + os.fsencode(target) + b"xxx\t"))
        self.assertIn("見つかりません".encode(), s.step(b"\r"))
        self.assertIn("変更を保存".encode(), s.step(b"\x7f" * 3 + b"\r"))
        self.assertIn(b"UTF-8", s.step(b"n"))
        s.step(b"\x07")
        self.assertIn(b"original", s.step(b"\x18u"))
        target.write_text("replacement")
        cmd = OPEN + os.fsencode(target) + b"\r"
        s.step(b"dirty" + cmd + b"\x07")
        self.assertIn("変更を保存".encode(), s.step(cmd))
        self.assertIn(b"replacement", s.step(b"n"))
        self.assertIn("これ以上戻せません".encode(), s.step(b"\x18u"))
        s.finish()
        self.assertEqual(self.path.read_text(), "original")

    def test_open_directory_and_save_as_completion(self):
        for name in ("資料あ", "資料い"):
            (self.path.parent / name).mkdir()
        folder = self.path.parent / "資料い"
        (folder / ".note.md").write_text("private")
        with patch.dict(os.environ, HOME=str(self.path.parent)):
            s = self.session()
        choices = s.step(OPEN + b"~/\t")
        self.assertIn("~/資料".encode(), choices)
        self.assertNotIn("�".encode(), choices)
        self.assertIn("~/資料い/".encode(), s.step(b"\x1b[A\r"))
        self.assertIn(b".note.md", s.step(b".no\t"))
        self.assertIn(b"private", s.step(b"\r"))
        self.assertIn("~/資料あ/".encode(), s.step(AS + "~/資料あ\t\r".encode()))
        s.step(b"copy.md\r")
        self.assertIn("~/資料い/".encode(), s.step(EXPORT + b"h\x15" + "~/資料い\t\r".encode()))
        self.assertIn("書き出しました".encode(), s.step(b"preview.html\r"))
        s.finish()
        self.assertEqual((self.path.parent / "資料あ" / "copy.md").read_text(), "private")
        self.assertIn("private", (folder / "preview.html").read_text())

    def test_save_before_open_and_conflict(self):
        self.path.write_text("loaded")
        cmd = OPEN + os.fsencode(self.path) + b"\r"
        s = self.session()
        self.assertIn("新規保存先".encode(), s.step(b"draft" + cmd + b"y"))
        saved = self.path.with_name("draft.md")
        self.assertIn(b"loaded", s.step(os.fsencode(saved) + b"\r"))
        self.assertEqual(saved.read_text(), "draft")
        s.step(b"!")
        self.path.write_text("external")
        self.assertIn("外部で変更".encode(), s.step(OPEN + os.fsencode(saved) + b"\ry"))
        recovery = self.path.with_name("copy.md")
        s.step(AS + os.fsencode(recovery) + b"\r")
        s.finish()
        self.assertEqual(recovery.read_text(), "!loaded")
        self.assertEqual(self.path.read_text(), "external")

    def test_disk_conflict_and_save_as(self):
        self.path.write_text("abc")
        s = self.session(self.path)
        s.step(b"\x05+")
        self.path.write_text("external")
        self.assertIn("外部で変更".encode(), s.step(SAVE))
        self.assertEqual(self.path.read_text(), "external")
        self.assertIn("同名".encode(), s.step(AS + os.fsencode(self.path) + b"\r"))
        copy = self.path.with_name("copy.md")
        s.step(AS + os.fsencode(copy) + b"\r")
        s.finish()
        self.assertEqual(copy.read_text(), "abc+")
        self.assertEqual(self.path.read_text(), "external")

    def test_symbolic_link(self):
        self.path.write_text("link")
        link = self.path.with_name("symbolic.md")
        link.symlink_to(self.path)
        s = self.session(link)
        s.step(b"!" + SAVE)
        s.finish()
        self.assertTrue(link.is_symlink())
        self.assertEqual(self.path.read_text(), "!link")

    def test_discard_no_create(self):
        s = self.session(self.path)
        s.step("編集")
        s.finish(QUIT + b"n")
        self.assertFalse(self.path.exists())

    def test_non_utf8(self):
        self.path.write_bytes(b"abc\x00def\xff")
        result = subprocess.run([EXE, self.path], capture_output=True, timeout=2)
        self.assertNotEqual(result.returncode, 0)
        self.assertIn(b"UTF-8", result.stderr)
        self.assertEqual(self.path.read_bytes(), b"abc\x00def\xff")

    def test_signal_restore(self):
        s = self.session()
        s.proc.terminate()
        s.finish(b"")

    def test_help_and_idle(self):
        s = self.session()
        self.assertIn(b"C-x C-h", s.initial)
        self.assertIn(b"C-h / ?", s.step(b"\x18"))
        self.assertIn("カーソル行".encode(), s.step(b"\x08"))
        self.assertIn(b"\x1b[?25l", s.step(b"\x18"))
        self.assertIn(b"\x1b[?25h", s.step(b"\x08"))
        self.assertIn("カーソル行".encode(), s.step(b"\x18?"))
        self.assertIn(b"\x1b[?25h", s.step(b"\x18?"))
        self.assertIn("カーソル行".encode(), s.step(b"\x1bOP"))
        self.assertIn(b"\x1b[?25h", s.step(b"\x07"))
        self.assertFalse(select.select([s.master], [], [], .15)[0])
        s.finish()

    @unittest.skipUnless(os.getenv("GMDED_TEST_DICTIONARY"), "make test-dictionary uses the macOS dictionary")
    def test_dictionary(self):
        original = "📝近所を散歩した。\nSan Francisco へ\n"
        self.path.write_text(original)
        s = self.session(self.path)
        frame = s.step(b"\x06" * 4 + b"\x18d")
        self.assertIn("散歩".encode(), frame)
        self.assertIn("[macOS辞書]".encode(), frame)
        self.assertIn("← 1/3 →".encode(), frame)
        self.assertIn(b"C-g", frame)
        self.assertNotIn("該当する項目".encode(), frame)
        self.assertIn(b"\x1b[?25l", frame)
        self.assertFalse(select.select([s.master], [], [], .1)[0])
        self.assertIn(b"\x1b[?25h", s.step(b"\x07"))
        s.step(b"\x0e\x01\x00" + b"\x06" * 13)
        self.assertIn(b"San Francisco", s.step(b"\x18d"))
        # Scroll and dismiss, then copy the original selection and yank it at EOF.
        s.step(b"\x0e\x10\x1b[<65;7;4M\x07\x1bw\x1b>\x19")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), original + "San Francisco")

    def test_meta_at_selects_japanese_word(self):
        original = "👩‍💻私は東京に住む。\n"
        self.path.write_text(original)
        s = self.session(self.path)
        frame = s.step(b"\x06" * 4 + b"\x1b@")
        self.assertIn("東京".encode(), frame)
        self.assertIn(b"C-x i", frame)
        s.step(b"\x1bw\x1b>\x19")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), original + "東京")

    def test_meta_word_motion_japanese(self):
        original = "👩‍💻私は東京に住む。\n"
        self.path.write_text(original)
        s = self.session(self.path)
        # Start on 京, then mark the word from its beginning to its end.
        s.step(b"\x06" * 4 + b"\x1bb\x18 \x1bf\x1bw\x1b>\x19")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), original + "東京")

    def test_mouse_selection_and_scroll(self):
        self.path.write_text("abc\n## **海の音**\n" + "\n".join(f"row {n}" for n in range(40)))
        s = self.session(self.path)
        self.assertIn(b"\x1b[?1006h", s.initial)
        self.assertIn(b"\x1b[?1002h", s.initial)
        self.assertNotIn(b"\x1b[?1003h", s.initial)
        self.assertIn(b"\x1b[?25l", s.step(b"\x1b[<65;5;4M"))
        self.assertIn(b"\x1b[?25h", s.step(b"\x1b[<64;5;4M"))
        s.send(b"\x1b[<0;4;")
        s.step(b"3M")
        drag = s.step(b"\x1b[<32;9;3M")
        self.assertNotIn(b"## **", drag)
        self.assertIn(b"48;2;56;86;112", drag)
        self.assertIn(b"## **", s.step(b"\x1b[<0;9;3m"))
        s.step("波")
        s.step(SAVE)
        self.assertEqual(self.path.read_text().splitlines()[1], "## **波**")
        s.step(b"\x1b[<0;5;2M\x1b[<0;5;2m" + b"X" + SAVE)
        self.assertEqual(self.path.read_text().splitlines()[0], "aXbc")
        s.finish()

    def test_mouse_mode_on_suspend_and_resume(self):
        s = self.session()
        s.send(b"\x1a")
        suspended = s.read(b"\x1b[?1049l")
        self.assertIn(b"\x1b[?1002l", suspended)
        self.assertIn(b"\x1b[?1006l", suspended)
        until = time.monotonic() + 2
        while time.monotonic() < until:
            pid, status = os.waitpid(s.proc.pid, os.WUNTRACED | os.WNOHANG)
            if pid and os.WIFSTOPPED(status):
                break
            time.sleep(.01)
        else:
            self.fail("Editor did not suspend")
        s.proc.send_signal(signal.SIGCONT)
        resumed = s.read()
        self.assertIn(b"\x1b[?1002h", resumed)
        self.assertIn(b"\x1b[?1006h", resumed)
        s.finish()

    def test_continue_and_finish_list(self):
        s = self.session(self.path)
        s.step("9. [x] 牛乳\r")
        self.assertIn(b"11. [ ] ", s.step("卵\r"))
        s.step(b"\r")
        s.step("買い物のメモ")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), "9. [x] 牛乳\n10. [ ] 卵\n買い物のメモ")

    def test_indent_list(self):
        s = self.session(self.path)
        s.step("- 買い物\r\t牛乳\r卵\r")
        s.step("\x1b[Z掃除")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), "- 買い物\n    - 牛乳\n    - 卵\n- 掃除")

    def test_renumber_list_and_count_characters(self):
        original = "8. 水\r\n9. が\r\n10. 👩‍💻"
        self.path.write_bytes(original.encode())
        s = self.session(self.path)
        self.assertIn("15 文字".encode(), s.initial)
        self.assertIn("21 文字".encode(), s.step("\x05\r水"))
        self.assertIn("24 文字".encode(), s.step("\t"))
        self.assertIn("21 文字".encode(), s.step("\x1b[Z"))
        s.step(SAVE)
        self.assertEqual(self.path.read_bytes(), "8. 水\r\n9. 水\r\n10. が\r\n11. 👩‍💻".encode())
        self.assertIn("15 文字".encode(), s.step("\x01\x0b\x0b"))
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), original.encode())

    def test_html_export_current_buffer_and_language(self):
        src = self.path.with_name("日本語 & test.md")
        src.write_text("# 会議の記録\n")
        s = self.session(src)
        content = "\n未保存の文章です。\n\n|列|値|\n|---|---|\n|牛乳|1|\n\n- [x] 予定\n\n<script>alert(1)</script>"
        s.step("\x1b>\x1b[200~" + content + "\x1b[201~")
        menu = s.step(EXPORT)
        self.assertIn("自動 ja-JP".encode(), menu)
        self.assertIn(b"HTML", menu)
        self.assertIn(b"d  Word (DOCX) Windows", menu)
        self.assertIn(b"m  Word (DOCX) Mac", menu)
        self.assertIn(b"PDF (A4)", menu)
        self.assertIn("スライド PDF".encode(), menu)
        self.assertIn(b"PPTX", menu)
        self.assertIn("日本語 & test.html".encode(), s.step(b"\r"))
        self.assertIn("書き出しました".encode(), s.step(b"\r"))
        html = src.with_suffix(".html").read_text()
        for part in ('<html lang="ja-JP">', '<title>日本語 &amp; test</title>', '<h1>会議の記録</h1>',
                     '未保存の文章です。', '<table>', 'type="checkbox"', '&lt;script&gt;', '</html>'):
            self.assertIn(part, html)
        self.assertNotIn("<script>", html)
        self.assertEqual(src.read_text(), "# 会議の記録\n")
        self.assertIn("保存して終了".encode(), s.step(QUIT))
        s.step(b"\x07\x18u")
        s.finish()

    def test_export_overwrite_cancel_and_source_protection(self):
        self.path.write_text("# Word 設定")
        out = self.path.with_suffix(".html")
        out.write_text("old")
        s = self.session(self.path)
        self.assertIn("自動 ja-JP".encode(), s.step(EXPORT))
        self.assertIn("上書き".encode(), s.step(b"\r\r"))
        self.assertIn("出力先".encode(), s.step(b"n"))
        s.step(b"\x07")
        self.assertEqual(out.read_text(), "old")
        alias = self.path.with_name("alias.html")
        alias.symlink_to(self.path)
        self.assertIn("編集中".encode(), s.step(EXPORT + b"h\x15" + os.fsencode(alias) + b"\r"))
        self.assertEqual(self.path.read_text(), "# Word 設定")
        s.step(EXPORT + b"\x1b[C\x1b[C\r\r")
        self.assertIn("書き出しました".encode(), s.step(b"y"))
        self.assertIn('<html lang="en-US">', out.read_text())
        s.finish()

    @unittest.skipUnless(shutil.which("pandoc"), "Pandoc is optional")
    def test_docx_export_japanese_typography(self):
        s = self.session(self.path)
        s.step("\x1b[200~# 会議録\n\n本日の報告です。\n\n1. 予定\n2. 結果\n\n|列|値|\n|---|---|\n|例|42|\x1b[201~")
        self.assertIn(b"ja-JP Windows", s.step(EXPORT + b"\x0e\r"))
        self.assertIn("書き出しました".encode(), s.step(b"\r"))
        w = "{http://schemas.openxmlformats.org/wordprocessingml/2006/main}"
        docx = self.path.with_suffix(".docx")
        with zipfile.ZipFile(docx) as z:
            self.assertIsNone(z.testzip())
            body = ET.fromstring(z.read("word/document.xml"))
            self.assertIn("本日の報告です。", "".join(body.itertext()))
            self.assertIsNotNone(body.find(".//" + w + "tbl"))
            self.assertIsNotNone(body.find(".//" + w + "numPr"))

        def check_font(language, script, face, document_language=None):
            with zipfile.ZipFile(docx) as z:
                self.assertIn((document_language or language).encode(), z.read("docProps/core.xml"))
                styles = ET.fromstring(z.read("word/styles.xml"))
                lang = styles.find(".//" + w + "lang")
                self.assertEqual(lang.get(w + "val"), document_language or language)
                self.assertEqual(lang.get(w + "eastAsia"), language)
                fonts = list(styles.iter(w + "rFonts"))
                self.assertTrue(fonts)
                for font in fonts:
                    self.assertEqual(font.get(w + "eastAsia"), face)
                    self.assertIsNone(font.get(w + "eastAsiaTheme"))
                settings = ET.fromstring(z.read("word/settings.xml"))
                self.assertEqual(settings.find(".//" + w + "themeFontLang").get(w + "eastAsia"), language)
                theme = ET.fromstring(z.read("word/theme/theme1.xml"))
                for group in ("majorFont", "minorFont"):
                    font = theme.find(f".//{{*}}{group}/{{*}}font[@script='{script}']")
                    self.assertEqual(font.get("typeface"), face)

        check_font("ja-JP", "Jpan", "Yu Gothic")
        self.assertIn("上書き".encode(), s.step(EXPORT + b"m\r"))
        self.assertIn(b"ja-JP Mac", s.step(b"n"))
        self.assertIn("書き出しました".encode(), s.step(b"\ry"))
        check_font("ja-JP", "Jpan", "Hiragino Sans")
        # Switching the document language to English preserves the Japanese font.
        self.assertIn(b"en-US Windows", s.step(EXPORT + 2 * b"\x06" + b"d\ry"))
        check_font("ja-JP", "Jpan", "Yu Gothic", document_language="en-US")
        # Language overrides take priority over the Japanese prose for both targets.
        for steps, language, script, windows, mac in (
            (3, "zh-CN", "Hans", "Microsoft YaHei", "PingFang SC"),
            (4, "zh-TW", "Hant", "Microsoft JhengHei", "PingFang TC"),
            (5, "ko-KR", "Hang", "Malgun Gothic", "Apple SD Gothic Neo"),
        ):
            for key, face in ((b"d", windows), (b"m", mac)):
                with self.subTest(language=language, face=face):
                    self.assertIn(language.encode(), s.step(EXPORT + steps * b"\x06" + key + b"\ry"))
                    check_font(language, script, face)
        self.assertFalse(self.path.exists())
        s.finish(QUIT + b"n")

    def test_export_pandoc_optional(self):
        with patch.dict(os.environ, PATH=str(self.path.parent)):
            s = self.session()
        s.step("This is an English document about the weather today.")
        self.assertIn(b"en-US", s.step(EXPORT))
        filename = os.fsencode(self.path.with_suffix(""))
        self.assertIn(b"brew install pandoc", s.step(b"d\x15" + filename + b"\r"))
        self.assertFalse(self.path.with_suffix(".docx").exists())
        self.assertIn("書き出しました".encode(), s.step(EXPORT + b"h\x15" + filename + b"\r"))
        self.assertIn('<html lang="en-US">', self.path.with_suffix(".html").read_text())
        s.finish(QUIT + b"n")

    def wait_for_export(self, s, frame):
        if "書き出し中".encode() in frame and frame.count(FRAME) == 1:
            frame += s.read(timeout=40)
        return frame

    @unittest.skipUnless(os.getenv("GMDED_TEST_CHROME"), "make test-export runs Chrome and Marp")
    def test_chrome_exports(self):
        self.path.write_text("# 朝の散歩\n\n鎌倉の海を見に行きました。")
        s = self.session(self.path)
        s.step("\x1b>\x1b[200~\n\n未保存の日本語です。\x1b[201~")
        self.assertIn("書き出しました".encode(), self.wait_for_export(s, s.step(EXPORT + b"p\r")))
        pdf = self.path.with_suffix(".pdf")
        original = pdf.read_bytes()
        self.assertTrue(original.startswith(b"%PDF-"))
        if shutil.which("pdftotext"):
            self.assertIn("未保存の日本語", subprocess.check_output(["pdftotext", pdf, "-"]).decode())
        if shutil.which("pdfinfo"):
            self.assertIn(b"(A4)", subprocess.check_output(["pdfinfo", pdf]))
        s.finish(QUIT + b"n")

        source = "\ufeff---\r\nmarp: true\r\ntheme: default\r\n---\r\n\r\n# 朝の散歩\r\n\r\n---\r\n\r\n## 鎌倉の海を見に行きました。"
        self.path.write_bytes(source.encode())
        s = self.session(self.path)
        for key in (b"s", b"x"):
            frame = self.wait_for_export(s, s.step(EXPORT + key + b"\r"))
            self.assertIn("書き出しました  ja-JP".encode(), frame)
        slides = self.path.with_name("日記-slides.pdf")
        self.assertTrue(slides.read_bytes().startswith(b"%PDF-"))
        if shutil.which("pdffonts"):
            for path in (pdf, slides):
                fonts = subprocess.check_output(["pdffonts", path]).decode().splitlines()
                japanese = [line.split() for line in fonts if "Hiragino" in line or "HiraKaku" in line]
                self.assertTrue(japanese, fonts)
                for row in japanese:
                    # The last five columns are embedded, subset, Unicode, object ID and generation.
                    self.assertEqual((row[-5], row[-3]), ("yes", "yes"), row)
        if shutil.which("pdftotext"):
            text = subprocess.check_output(["pdftotext", slides, "-"]).decode()
            self.assertEqual(text.count("\f"), 2)
            self.assertIn("鎌倉の海", text)
            self.assertNotIn("marp: true", text)
        with zipfile.ZipFile(self.path.with_suffix(".pptx")) as z:
            self.assertIsNone(z.testzip())
            self.assertEqual(sum(p.startswith("ppt/slides/slide") for p in z.namelist()), 2)
            self.assertEqual(sum(p.startswith("ppt/media/") and p.endswith(".png") for p in z.namelist()), 2)
        self.assertEqual(self.path.read_bytes(), source.encode())
        self.assertEqual(pdf.read_bytes(), original)
        s.finish()

    @unittest.skipUnless(os.getenv("GMDED_TEST_CHROME"), "make test-export runs Chrome and Marp")
    def test_chrome_cancel_and_conflict(self):
        self.path.write_text("# 日本語の資料です。")
        target = self.path.with_name("日記-slides.pdf")
        target.write_text("original")
        s = self.session(self.path)
        self.assertIn("中止しました".encode(), s.step(EXPORT + b"s\ry\x07"))
        self.assertEqual(target.read_text(), "original")
        self.assertIn("書き出し中".encode(), s.step(EXPORT + b"s\ry"))
        target.write_text("external change")
        s.send("追記")
        self.assertIn("追記".encode(), s.read("外部で変更".encode(), timeout=40))
        self.assertEqual(target.read_text(), "external change")
        s.step(SAVE)
        self.assertEqual(self.path.read_text(), "追記# 日本語の資料です。")
        s.finish()

    @unittest.skipUnless(os.getenv("GMDED_TEST_CHROME"), "make test-export checks Marp detection")
    def test_chrome_missing_marp(self):
        with patch.dict(os.environ, PATH=str(self.path.parent)):
            s = self.session(self.path)
        frame = self.wait_for_export(s, s.step(EXPORT + b"x\r"))
        self.assertIn(b"brew install marp-cli", frame)
        self.assertFalse(self.path.with_suffix(".pptx").exists())
        s.finish()

    def test_insert_blocks_and_navigate_table(self):
        s = self.session(self.path)
        self.assertIn("ブロックを挿入".encode(), s.step(b"\x18i"))
        self.assertIn("表のサイズ".encode(), s.step(b"\r"))
        s.step(b"2\t1\r")
        s.step("商品\t数量\t珈琲\t2")
        s.step(b"\x1b[Z\x05\r")
        self.assertIn("コードブロックの言語".encode(), s.step("```py"))
        self.assertIn(b"python", s.step(b"\t"))
        s.step(b"\rprint(1)")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(),
                         "| 商品 | 数量 |\n| --- | --- |\n| 珈琲 | 2 |\n```python\nprint(1)\n```")

    def test_cancel_popup_and_resize(self):
        self.path.write_text("直前\n\n元の行\n\nその次の行")
        s = self.session(self.path)
        s.step(b"\x0e\x18i\x0e\r")
        s.size(32, 5)
        s.proc.send_signal(signal.SIGWINCH)
        self.assertIn("指定なし".encode(), s.read())
        self.assertIn("元の行".encode(), s.step(b"\x07"))
        s.finish()
        self.assertEqual(self.path.read_text(), "直前\n\n元の行\n\nその次の行")

    def test_table_and_code_context_menus(self):
        table = "| 場所 | 数 |\r\n| :--- | ---: |\r\n| 海 | 2 |"
        block = "```sh\r\necho test\r\n```"
        self.path.write_bytes((table + "\r\n\r\n" + block + "\r\n").encode())
        s = self.session(self.path)
        menu = b"\x18i"
        self.assertIn("この列を削除".encode(), s.step(b"\x0e\x0e" + menu))
        s.step(b"\x0e\x0e\x0e\r")  # add column on the right
        self.assertIn("この行を削除".encode(), s.step(menu))
        s.step(b"\x0e\x0e\r")
        s.step(b"\x18u")  # restore row, keep new column
        self.assertIn("ブロックをコピー".encode(), s.step(b"\x0e\x0e\x0e" + menu))
        self.assertIn("下に貼り付け".encode(), s.step(b"\r" + menu))
        s.step(b"\x0e\r" + SAVE)
        expected = "| 場所 |  | 数 |\r\n| :--- | --- | ---: |\r\n| 海 |  | 2 |\r\n\r\n"
        self.assertEqual(self.path.read_bytes(), (expected + (block + "\r\n") * 2).encode())
        s.step(menu + b"\x10\r" + SAVE)  # delete just the new block
        s.finish()
        self.assertEqual(self.path.read_bytes(), (expected + block + "\r\n").encode())


if __name__ == "__main__":
    unittest.main(verbosity=2)
