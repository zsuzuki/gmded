"""Exercise questions, translations and dictionary lookups with loopback-only HTTP responses."""
import json
import os
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import tempfile
import threading
import unittest
from unittest.mock import patch
from urllib.parse import parse_qs, urlsplit

from pty_test import Session, OPEN, QUIT, SAVE

ASK = b"\x18i"
EDIT = b"\x18a"
SWITCH = b"\x18q"
TRANSLATE = b"\x18T"
PLAMO = "pfnet/PLaMo-3-Translate-31b-MLX-4bit"
MODELS = [
    {"id": PLAMO, "loaded": True, "model_type": "llm", "last_access": 11},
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
        if self.path.startswith("/w/api.php?"):
            self.server.wiki_headers = self.headers
            self.server.wiki_started.set()
            self.server.wiki_release.wait(5)
            try:
                self.reply(self.server.wiki_result, self.server.wiki_status)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if self.headers.get("Authorization") != "Bearer local-test-only":
            return self.reply({"error": "not authorized"}, 401)
        self.reply({"models": self.server.models})

    def do_POST(self):
        self.server.paths.append(self.path)
        body = self.rfile.read(int(self.headers["Content-Length"]))
        self.server.posted = json.loads(body)
        self.server.posts.append(self.server.posted)
        if self.server.mode == "redirect":
            self.send_response(307)
            self.send_header("Location", "/must-not-follow")
            self.end_headers()
            return
        if self.server.mode == "length":
            return self.reply({"choices": [{"message": {"content": "途中"}, "finish_reason": "length"}]})
        if self.server.mode == "json":
            answer = self.server.answers.pop(0) if self.server.answers else self.server.answer
            if isinstance(answer, dict):
                return self.reply({"choices": [answer]})
            return self.reply({"choices": [{"message": {"content": answer}}]})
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
        server.posts, server.answers = [], []
        server.answer = "短い返答"
        server.release = threading.Event()
        server.wiki_started = threading.Event()
        server.wiki_release = threading.Event()
        server.wiki_release.set()
        server.wiki_status = 200
        server.wiki_result = {"query": {"pages": [
            {"title": "検索結果", "pageid": 123, "extract": "百科事典の冒頭\x1b]52;c;test\x07"}
        ]}}
        self.addCleanup(server.server_close)
        thread = threading.Thread(target=server.serve_forever, args=(.02,), daemon=True)
        thread.start()
        self.addCleanup(server.shutdown)
        self.addCleanup(server.release.set)
        self.addCleanup(server.wiki_release.set)
        tmp = tempfile.TemporaryDirectory(prefix="gmded-ask-")
        self.addCleanup(tmp.cleanup)
        self.path = Path(tmp.name) / "unrelated-name.md"
        self.source = "outside\r\n選んだところ\r\n二行目\r\nother text"
        self.path.write_bytes(self.source.encode())

    def session(self, key="local-test-only"):
        port = str(self.server.server_port)
        with patch.dict(os.environ, GMDED_OMLX_PORT=port, GMDED_OMLX_API_KEY=key, GMDED_TEST_WIKIPEDIA_PORT=port):
            s = Session(self.path)
        self.addCleanup(s.close)
        if b"oMLX " not in s.initial:
            s.initial += s.read(b"oMLX ")
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        self.server.paths.clear()
        return s

    def open(self, key="local-test-only", *, before_ask=b"\x0e\x18 \x0e\x05"):
        s = self.session(key)
        s.send(before_ask + ASK)
        return s

    def edit(self, instruction, *answers, position=b""):
        self.server.mode = "json"
        self.server.answers = list(answers)
        s = self.session()
        s.send(position + EDIT)
        s.read(b"recent")
        s.send(instruction + "\r")
        return s

    def test_edit_rewrite_preview_scope_apply_undo(self):
        s = self.edit("箇条書きにして", '{"action":"rewrite"}', "- 一つ\n- 二つ\n",
                      position=b"\x0e\x18 \x0e\x0e")
        frame = s.read("Enter 適用".encode())
        self.assertIn("変更前".encode(), frame)
        self.assertIn("変更後".encode(), frame)
        self.assertIn("- 二つ".encode(), frame)
        self.assertNotIn(b'"action"', frame)
        self.assertEqual(self.path.read_bytes(), self.source.encode())
        plan, rewrite = self.server.posts
        self.assertEqual(json.loads(plan["messages"][-1]["content"]), {"instruction": "箇条書きにして"})
        self.assertEqual(json.loads(rewrite["messages"][-1]["content"]),
                         {"source": "選んだところ\n二行目", "instruction": "箇条書きにして"})
        self.assertNotIn("outside", json.dumps(self.server.posts))
        s.step(b"\r" + SAVE)
        self.assertEqual(self.path.read_bytes(), "outside\r\n- 一つ\r\n- 二つ\r\nother text".encode())
        s.step(b"\x18u" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_edit_table_only_sends_header_and_swaps_locally(self):
        source = "前\n| 名前 | 住所 | 年齢 |\n| :--- | ---: | --- |\n| Alice | A\\|B | 20 |\n後"
        self.path.write_text(source)
        s = self.edit("名前と住所を入れ替えて", '{"action":"swap_columns","columns":["名前","住所"]}',
                      position=b"\x0e" * 3)
        s.read("Enter 適用".encode())
        self.assertEqual(len(self.server.posts), 1)
        data = json.loads(self.server.posted["messages"][-1]["content"])
        self.assertEqual(data, {"instruction": "名前と住所を入れ替えて", "header": "| 名前 | 住所 | 年齢 |"})
        self.assertNotIn("Alice", json.dumps(self.server.posts))
        s.step(b"\r" + SAVE)
        self.assertEqual(self.path.read_text(),
                         "前\n| 住所 | 名前 | 年齢 |\n| ---: | :--- | --- |\n| A\\|B | Alice | 20 |\n後")
        s.finish()

    def test_edit_marp_cancel_retry_and_conflict(self):
        s = self.edit("Marp対応にして", '{"action":"marp"}', '{"action":"marp"}', position=b"\x0e")
        self.assertIn(b"marp: true", s.read("Enter 適用".encode()))
        self.assertIn("編集指示".encode(), s.step(b"r"))
        s.send(b"\r")
        s.read("Enter 適用".encode())
        s.step(SWITCH + b"X" + SWITCH)
        self.assertIn("本文が変更".encode(), s.step(b"\r"))
        s.step(b"\x07" + SAVE)
        self.assertEqual(self.path.read_bytes(), self.source.replace("選んだ", "X選んだ").encode())
        s.finish()

    def test_edit_translate_uses_plamo(self):
        s = self.edit("英訳して", '{"action":"translate","target":"en"}', "Selected text", position=b"\x0e")
        s.read("Enter 適用".encode())
        req = self.server.posted
        self.assertEqual(req["model"], PLAMO)
        self.assertEqual(req["chat_template_kwargs"], {"target_lang": "en"})
        self.assertEqual(req["messages"], [{"role": "user", "content": "選んだところ"}])
        s.step(b"\x07")
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_edit_translate_with_only_chat_loaded(self):
        self.server.models = MODELS[1:]
        s = self.edit("和訳して", '{"action":"translate","target":"ja"}', "外側")
        s.read("Enter 適用".encode())
        req = self.server.posted
        self.assertEqual(req["model"], "recent")
        self.assertEqual(json.loads(req["messages"][-1]["content"])["source"], "outside")
        self.assertNotIn("target_lang", req["chat_template_kwargs"])
        s.step(b"\r" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.replace("outside", "外側").encode())

    def test_edit_large_table_sort_scroll(self):
        header = "|名前|年齢|\n|---|---:|\n"
        rows = [f"|person-{n}|{n}|\n" for n in range(1000, 0, -1)]
        self.path.write_text(header + "".join(rows))
        s = self.edit("年齢順に並べて", '{"action":"sort","column":"年齢","order":"asc"}')
        s.read("Enter 適用".encode())
        self.assertNotIn("person-", json.dumps(self.server.posts))
        self.assertIn(b"|person-999|999|", s.step(b"\x1b>"))
        s.step(b"\r" + SAVE)
        self.assertEqual(self.path.read_text(), header + "".join(reversed(rows)))
        s.step(b"\x18u" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), header + "".join(rows))

    def test_edit_interrupted_rewrite_is_not_applicable(self):
        partial = {"message": {"content": "途中の文章"}, "finish_reason": "content_filter"}
        s = self.edit("短くして", '{"action":"rewrite"}', partial)
        frame = s.read("正常に完了".encode())
        self.assertNotIn("Enter 適用".encode(), frame)
        s.finish(b"\x07" + QUIT)
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_edit_invalid_or_incomplete_response(self):
        s = self.edit("変更", '{"action":"marp"} garbage', '{"action":"rewrite"}', "  ")
        s.read("編集操作を読み取れません".encode())
        s.send(b"\r\r")
        s.read("編集結果が空".encode())
        self.server.mode = "length"
        s.send(b"\r\r")
        s.read("出力上限".encode())
        s.finish(b"\x07" + QUIT)
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_footer_model_selection(self):
        s = self.session()
        self.assertIn(b"oMLX recent", s.initial)
        self.assertNotIn(PLAMO.encode(), s.initial)
        s.send(ASK)
        s.read(b"recent")
        self.assertIn(b"oMLX older", s.step(b"\t" + SWITCH))
        self.server.models = [dict(MODELS[-1], id="updated")]
        s.send(SWITCH + b"\x07")
        s.read(b"oMLX updated")
        self.assertEqual(self.server.paths, ["/v1/models/status"] * 2)
        s.finish()

    def test_footer_long_model_and_translation(self):
        self.server.models = [MODELS[0], dict(MODELS[-1], id="Muse-Glimmer-" + "日本語" * 20)]
        s = self.session()
        self.assertIn(b"oMLX Muse-Glimmer-", s.initial)
        self.assertIn("…".encode(), s.initial)
        self.assertIn("文字".encode(), s.initial)
        s.send(TRANSLATE)
        s.read(PLAMO.encode())
        self.assertIn(b"oMLX pfnet/PLaMo", s.step(SWITCH))
        s.finish()

    def test_footer_no_chat_model(self):
        self.server.models = [MODELS[0]]
        s = self.session()
        self.assertIn("oMLX 未ロード".encode(), s.initial)
        s.finish()

    def test_switch_document_closes_old_question(self):
        s = self.open()
        s.read(b"recent")
        next_file = self.path.with_name("next.md")
        next_file.write_text("replacement")
        self.assertIn(b"replacement", s.step(SWITCH + OPEN + os.fsencode(next_file) + b"\r"))
        self.assertIn("C-x i で質問".encode(), s.step(SWITCH))
        self.assertNotIn("/v1/chat/completions", self.server.paths)
        s.finish()

    def test_dictionary_sources_and_privacy(self):
        self.server.wiki_release.clear()
        term = "鎌倉 & C++"
        line = "文脈だけ " + term + " 後ろ"
        original = "outside\n" + line + "\nother text"
        self.path.write_text(original)
        s = self.session()
        first = s.step(b"\x0e\x01" + b"\x06" * 5 + b"\x00" + b"\x06" * len(term) + b"\x18d")
        self.assertIn("[macOS辞書]".encode(), first)
        self.assertEqual(self.server.paths, [])
        self.assertIn("Wikipedia を検索中".encode(), s.step(b"\x1b[C"))
        self.assertTrue(self.server.wiki_started.wait(2))
        self.assertEqual(len(self.server.paths), 1)
        url = self.server.paths[0]
        params = parse_qs(urlsplit(url).query)
        self.assertEqual(params["gsrsearch"], [term])
        self.assertEqual(params["explaintext"], ["1"])
        self.assertIn("gmded", self.server.wiki_headers["User-Agent"])
        self.assertIsNone(self.server.wiki_headers["Authorization"])
        for private in ("文脈だけ", "後ろ", "outside", "other text", "unrelated-name", "local-test-only"):
            self.assertNotIn(private, str(params) + str(self.server.wiki_headers))

        # Both requests can progress while a different tab is displayed.
        s.send(b"\x06")
        self.assertIn("[oMLX]".encode(), s.read("最初の回答".encode()))
        req = self.server.posted
        self.assertEqual(req["model"], "recent")
        self.assertIn("> 見出し語: " + term, req["messages"][-1]["content"])
        self.assertIn("> 文脈: " + line, req["messages"][-1]["content"])
        for private in ("outside", "other text", "unrelated-name", "local-test-only"):
            self.assertNotIn(private, json.dumps(req))
        self.assertIn("← 1/3 →".encode(), s.step(b"\x06"))
        self.assertIn("← 2/3 →".encode(), s.step(b"\x1b[C"))
        self.server.wiki_release.set()
        wiki = s.read("百科事典の冒頭".encode())
        self.assertIn(b"https://ja.wikipedia.org/?curid=123", wiki)
        self.assertNotIn(b"\x1b]52;", wiki)
        self.assertIn("最初の回答".encode(), s.step(b"\x06"))
        self.server.release.set()
        self.assertNotIn(b"\x1b]52;", s.read("と続き".encode()))
        self.assertIn("百科事典の冒頭".encode(), s.step(b"\x02"))
        self.assertIn("と続き".encode(), s.step(b"\x06"))
        self.assertEqual(self.server.paths, [url, "/v1/models/status", "/v1/chat/completions"])
        s.step(b"\x07\x1bw\x1b>\x19")
        s.step(SAVE)
        s.finish()
        self.assertEqual(self.path.read_text(), original + term)

    def test_dictionary_cancel_preserves_question(self):
        s = self.open(before_ask=b"")
        s.read(b"recent")
        s.step("残しておく質問")
        s.step(SWITCH)
        s.send(b"\x18d\x1b[D")
        s.read("最初の回答".encode())
        self.assertEqual(self.server.paths, ["/v1/models/status"] * 2 + ["/v1/chat/completions"])
        self.assertIn("残しておく質問".encode(), s.step(b"\x07" + SWITCH))
        s.finish(b"\x07" + QUIT)

    def test_dictionary_error_retry_and_no_results(self):
        self.server.wiki_status = 503
        self.server.models = []
        s = self.session()
        s.send(b"\x18d\x06")
        self.assertIn("C-r 再試行".encode(), s.read(b"HTTP 503"))
        self.server.wiki_status = 200
        self.server.wiki_result = {"batchcomplete": True}
        s.send(b"\x12")
        s.read("該当する記事がありません".encode())
        s.send(b"\x06")
        s.read("ロード済み".encode())
        self.server.models = MODELS
        self.server.mode = "json"
        s.send(b"\x12")
        s.read("短い返答".encode())
        self.assertIn("該当する記事がありません".encode(), s.step(b"\x1b[D"))
        self.assertIn("[macOS辞書]".encode(), s.step(b"\x02"))
        s.finish(b"\r" + QUIT)

    def test_translate_selection_and_undo(self):
        self.server.mode = "json"
        self.server.answer = "First\nSecond"
        s = self.session()
        s.send(b"\x0e\x06\x18 \x0e\x06" + TRANSLATE)
        preview = s.read(PLAMO.encode())
        self.assertIn("訳先   英語".encode(), preview)
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        s.send(b"\r")
        s.read("C-x i 訳文で置き換え".encode())
        req = self.server.posted
        self.assertEqual(req["model"], PLAMO)
        self.assertEqual(req["messages"], [{"role": "user", "content": "んだところ\n二行"}])
        self.assertEqual(req["chat_template_kwargs"], {"target_lang": "en"})
        self.assertEqual(req["temperature"], 0)
        self.assertEqual(req["stop"], ["<|plamo:tag|>", "<|plamo:bos|>"])
        self.assertEqual(self.server.paths, ["/v1/models/status", "/v1/chat/completions"])
        s.step(ASK + SAVE)
        self.assertEqual(self.path.read_bytes(), "outside\r\n選First\r\nSecond目\r\nother text".encode())
        s.step(b"\x18u" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_translate_line_reload_and_switch_target(self):
        self.server.mode = "json"
        self.server.models = MODELS[1:]
        s = self.session()
        s.send(b"\x06" + TRANSLATE + b"\r")
        s.read("PLaMo 3 Translate をロード".encode())
        self.assertEqual(self.server.paths, ["/v1/models/status"])
        self.server.models = MODELS
        s.send(b"\x12")
        s.read(PLAMO.encode())
        self.assertIn("訳先   英語".encode(), s.step(b"\x1b[C"))
        self.assertIn("訳先   日本語".encode(), s.step(b"\x1b[D"))
        s.send(b"\r")
        s.read("C-x i 訳文で置き換え".encode())
        self.assertEqual(self.server.posted["messages"], [{"role": "user", "content": "outside"}])
        self.assertEqual(self.server.posted["chat_template_kwargs"], {"target_lang": "ja"})
        s.step(SWITCH + b"X" + SWITCH)
        self.assertIn("反映できません".encode(), s.step(ASK))
        s.step(b"\x07\x18u" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

    def test_translation_cancel_and_truncation(self):
        s = self.session()
        s.send(TRANSLATE + b"\r")
        s.read("最初の回答".encode())
        s.step(b"\x07")
        self.server.mode = "length"
        s.send(TRANSLATE + b"\r")
        s.read("訳文が出力上限".encode())
        s.step(ASK + b"\x07" + SAVE)
        s.finish()
        self.assertEqual(self.path.read_bytes(), self.source.encode())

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
        background = s.step(SWITCH)
        self.assertIn(b"outside", background)
        self.assertIn(b"oMLX older", background)
        self.assertIn("通信中".encode(), background)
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
        self.assertIn("oMLX 未接続".encode(), s.initial)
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
