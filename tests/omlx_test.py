"""Exercise the actual editor against a loopback-only oMLX test server."""
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch

from pty_test import Session, QUIT, SAVE

ASK = b"\x18i"
SWITCH = b"\x18q"
MODELS = [
    {"id": "offline", "loaded": False, "last_access": 8},
    {"id": "embed", "loaded": True, "model_type": "embedding", "last_access": 9},
    {"id": "draft", "loaded": True, "is_helper": True, "last_access": 10},
    {"id": "older", "loaded": True, "model_type": "vlm", "last_access": 1},
    {"id": "recent", "loaded": True, "model_type": "llm", "last_access": 2},
]


class LocalOMLX(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def reply(self, body, status=200):
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.end_headers()
        self.wfile.write(json.dumps(body).encode())

    def do_GET(self):
        self.server.paths.append(self.path)
        if self.headers.get("Authorization") != "Bearer local-test-only":
            return self.reply({"error": "not authorized"}, 401)
        self.reply({"models": self.server.models})

    def do_POST(self):
        self.server.paths.append(self.path)
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.posted = json.loads(body)
        if self.server.mode == "redirect":
            self.send_response(307)
            self.send_header("Location", "/must-not-follow")
            self.end_headers()
            return
        if self.server.mode == "json":
            return self.reply({"choices": [{"message": {"content": self.server.answer}}]})
        self.send_response(200)
        self.send_header("Content-Type", "text/event-stream")
        self.end_headers()

        def delta(text):
            data = {"choices": [{"delta": {"content": text, "reasoning_content": "never-display"}}]}
            return ("data: " + json.dumps(data, ensure_ascii=False) + "\r\n\r\n").encode()

        try:
            first = delta("最初の回答")
            part = first.index("最".encode()) + 1
            self.wfile.write(b": keepalive\n\n" + first[:part])
            self.wfile.flush()
            self.wfile.write(first[part:])
            self.wfile.flush()
            self.server.release.wait(5)
            self.wfile.write(delta("と続き\x1b]52;c;test\x07") + b"data: [DONE]\n\n")
        except (BrokenPipeError, ConnectionResetError):
            pass


class QuestionIntegration(unittest.TestCase):
    def setUp(self):
        server = ThreadingHTTPServer(("127.0.0.1", 0), LocalOMLX)
        self.server = server
        server.paths, server.models, server.mode = [], MODELS, "stream"
        server.answer = "短い返答"
        server.release = threading.Event()
        self.addCleanup(server.server_close)
        thread = threading.Thread(target=server.serve_forever, args=(.02,), daemon=True)
        thread.start()
        self.addCleanup(server.shutdown)
        self.addCleanup(server.release.set)
        tmp = tempfile.TemporaryDirectory(prefix="gmded-ask-")
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "unrelated-name.md"
        self.source = "outside\r\n選んだところ\r\n二行目\r\nother text"
        self.path.write_bytes(self.source.encode())

    def open(self, key="local-test-only", *, before_ask=b"\x0e\x18 \x0e\x05"):
        with patch.dict(os.environ, GMDED_OMLX_PORT=str(self.server.server_port), GMDED_OMLX_API_KEY=key):
            s = Session(self.path)
        self.addCleanup(s.close)
        s.send(before_ask + ASK)
        return s

    def test_current_line_without_selection(self):
        self.server.mode = "json"
        line = "  - **雨上がり**の海。" + "穏やかな波が続く。" * 8 + "  "
        source = f"before\r\n{line}\r\nafter".encode()
        self.path.write_bytes(source)
        s = self.open(before_ask=b"\x0e\x06\x06\x06")
        s.read(b"recent")
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        s.send("要約して\r")
        s.read("短い返答".encode())
        req = self.server.posted
        self.assertEqual(req["messages"][-1], dict(role="user", content=f"> {line}\n\n要約して"))
        for private in ("before", "after", "unrelated-name"):
            self.assertNotIn(private, json.dumps(req))
        s.step(b"\x07")
        s.finish()
        self.assertEqual(self.path.read_bytes(), source)

    def test_mouse_quote_and_replace(self):
        self.server.mode = "json"
        self.path.write_text("前\n## **春の海**と山\n後")
        s = self.open(before_ask=b"\x1b[<0;4;3M\x1b[<32;9;3M\x1b[<0;9;3m")
        s.read(b"recent")
        s.send("短くして\r")
        s.read("C-x i 本文に反映".encode())
        self.assertEqual(self.server.posted["messages"][-1]["content"], "> 春の海\n\n短くして")
        s.step(ASK + b"\x0e\r" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), "前\n## **短い返答**と山\n後")

    def test_apply_answer_and_undo(self):
        self.server.mode = "json"
        self.server.answer = "**回答**\n- 詳細"
        s = self.open()
        s.read(b"recent")
        s.send("要約して\r")
        s.read("C-x i 本文に反映".encode())
        menu = s.step(ASK)
        self.assertIn("引用の下に挿入".encode(), menu)
        self.assertIn("引用部分を置き換え".encode(), menu)
        self.assertIn("C-x i 本文に反映".encode(), s.step(b"\x07"))
        self.assertIn("回答を挿入しました".encode(), s.step(ASK + b"\r"))
        s.step(SAVE)
        inserted = "outside\r\n選んだところ\r\n二行目\r\n**回答**\r\n- 詳細\r\nother text"
        self.assertEqual(self.path.read_bytes(), inserted.encode())
        s.step(b"\x18u" + SWITCH + ASK + b"\x0e\r")
        s.step(SAVE)
        self.assertEqual(self.path.read_bytes(), "outside\r\n**回答**\r\n- 詳細\r\nother text".encode())
        s.step(b"\x18u" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())
        self.assertEqual(self.server.paths, ["/v1/models/status", "/v1/chat/completions"])

    def test_stream_background_and_privacy(self):
        s = self.open()
        s.read(b"recent")
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        self.assertIn(b"older", s.step(b"\t"))
        s.send("一文で\n教えて\r")
        initial = s.read("最初の回答".encode())
        self.assertNotIn(b"never-display", initial)
        self.assertEqual(self.server.paths, ["/v1/models/status", "/v1/chat/completions"])
        req = self.server.posted
        self.assertEqual(req["model"], "older")
        self.assertTrue(req["stream"])
        self.assertEqual(req["messages"][-1], dict(role="user", content="> 選んだところ\n> 二行目\n\n一文で\n教えて"))
        for private in ("outside", "other text", "unrelated-name", "local-test-only"):
            self.assertNotIn(private, json.dumps(req))
        self.assertIn(b"outside", s.step(SWITCH))
        self.assertIn(b"edited", s.step("edited"))
        self.server.release.set()
        s.read("C-x q 質問画面".encode())
        answer = s.step(SWITCH)
        self.assertIn("と続き".encode(), answer)
        self.assertNotIn(b"edited", answer)
        self.assertNotIn(b"\x1b]52;", answer)
        s.step(b"\x1bw")
        s.step(b"\x07\x18u")
        self.assertIn("最初の回答".encode(), s.step(b"\x19"))
        s.finish(QUIT + b"n")
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_cancel_pending_request(self):
        s = self.open()
        s.read(b"recent")
        s.send("質問\r")
        s.read("最初の回答".encode())
        self.assertIn(b"outside", s.step(b"\x07"))
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_empty_models_reload_and_json(self):
        self.server.models = []
        self.server.mode = "json"
        s = self.open()
        s.read("ロード済み".encode())
        self.server.models = MODELS
        s.send(b"\x12")
        s.read(b"recent")
        s.send("質問\r")
        s.read("短い返答".encode())
        s.step(b"\x07")
        s.finish()

    def test_unauthorized(self):
        s = self.open(key="bad")
        data = s.read("認証に失敗".encode())
        self.assertNotIn(b"not authorized", data)
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        s.step(b"\x07")
        s.finish()

    def test_no_redirect(self):
        self.server.mode = "redirect"
        s = self.open()
        s.read(b"recent")
        s.send("質問\r")
        s.read(b"HTTP 307")
        self.assertEqual(self.server.paths, ["/v1/models/status", "/v1/chat/completions"])
        self.assertIn("質問".encode(), s.step(b"\r"))
        s.step(b"\x07")
        s.finish()


if __name__ == "__main__":
    unittest.main(verbosity=2)
