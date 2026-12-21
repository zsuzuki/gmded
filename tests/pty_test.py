"""End-to-end input, TTY restore, drawing and disk I/O, with no third-party Python packages."""

import fcntl
import os
from pathlib import Path
import select
import signal
import stat
import struct
import subprocess
import sys
import tempfile
import termios
import time
import unittest

EXE = str(Path(sys.argv.pop(1) if len(sys.argv) > 1 else "./gmded").resolve())
FRAME = b"\x1b[?2026l"
QUIT = b"\x18\x03"
SAVE = b"\x18\x13"
AS = b"\x18\x17"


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

    def read(self, marker=FRAME):
        data = bytearray()
        until = time.monotonic() + 3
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
        self.assertIn("カーソル行".encode(), s.step(b"\x1bOP"))
        self.assertIn(b"\x1b[?25h", s.step(b"\x07"))
        self.assertFalse(select.select([s.master], [], [], .15)[0])
        s.finish()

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
