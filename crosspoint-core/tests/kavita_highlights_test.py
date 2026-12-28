# SPDX-License-Identifier: MIT
"""Highlight sync against a stand-in Kavita that follows the rules of the real
one (AnnotationController, AnnotationHelper, SearchController, 0.9.2): each
uploaded highlight must be found again the way Kavita finds it."""
import hashlib, json, os, re, subprocess, sys, tempfile, threading, zipfile
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlparse

KEY = "Key-123_abc"
X = "{http://www.w3.org/1999/xhtml}"
INLINE = set("em strong i b span a cite sup sub small mark code u s ruby rt rp".split())
CHAPTERS = [
    "<h1>One</h1><p>Plain start of the book.</p>",
    """<section><p id="first">She said <em>never</em> again,&#160;twice.</p>
<p>Fish &amp; chips &lt;now&gt; \U0001f41f and Đà Lạt.</p>
<p>The same words. The same words.</p></section>
<div><p>Kanji <ruby>漢<rp>(</rp><rt>kan</rt><rp>)</rp></ruby> end.</p>
<blockquote><p>Quoted   text
over lines.</p></blockquote></div>""",
]


def xhtml(body):
    return f'<html xmlns="http://www.w3.org/1999/xhtml"><head><title>t</title></head><body>{body}</body></html>'


def make_book(path):
    with zipfile.ZipFile(path, "w") as z:
        z.writestr("mimetype", "application/epub+zip")
        z.writestr("META-INF/container.xml", '<container xmlns="urn:oasis:names:tc:opendocument:xmlns:container" version="1.0">'
                   '<rootfiles><rootfile full-path="OPS/c.opf" media-type="application/oebps-package+xml"/></rootfiles></container>')
        items = "".join(f'<item id="c{i}" href="c{i}.xhtml" media-type="application/xhtml+xml"/>' for i in range(len(CHAPTERS)))
        refs = "".join(f'<itemref idref="c{i}"/>' for i in range(len(CHAPTERS)))
        z.writestr("OPS/c.opf", '<package xmlns="http://www.idpf.org/2007/opf" xmlns:dc="http://purl.org/dc/elements/1.1/" '
                   'version="3.0" unique-identifier="i"><metadata><dc:title>Trà &amp; Sách</dc:title><dc:creator>Someone</dc:creator>'
                   '<dc:language>en</dc:language><dc:identifier id="i">x</dc:identifier></metadata>'
                   f"<manifest>{items}</manifest><spine>{refs}</spine></package>")
        for i, body in enumerate(CHAPTERS):
            z.writestr(f"OPS/c{i}.xhtml", xhtml(body))


def visible(spine):
    """CrossPoint's visible text: every body character but ruby parentheses."""
    out = []
    def walk(e):
        if e.tag != X + "rp":
            out.append(e.text or "")
            for c in e:
                walk(c)
                out.append(c.tail or "")
    walk(ET.fromstring(xhtml(CHAPTERS[spine])).find(X + "body"))
    return "".join(out)


def span(spine, text, nth=0):
    at = -1
    for _ in range(nth + 1):
        at = visible(spine).index(text, at + 1)
    return f"{spine}:{at}:{at + len(text)}"


def norm(s):
    return re.sub(r"\s+", " ", s.strip())


class Kavita:
    """Finds a highlight as AnnotationHelper does."""
    def element(self, body, xpath):
        if m := re.fullmatch(r'id\("([^"]+)"\)', xpath):
            return next((e for e in body.iter() if e.get("id") == m[1]), None)
        assert xpath == xpath.lower() and xpath.startswith("//body"), xpath
        e = body
        for part in xpath[len("//body"):].strip("/").split("/"):
            if not part:
                continue
            m = re.fullmatch(r"([a-z0-9]+)\[(\d+)\]", part)
            e = [c for c in e if c.tag == X + m[1]][int(m[2]) - 1]
        return e

    def resolves(self, a):
        body = ET.fromstring(xhtml(CHAPTERS[a["pageNumber"]])).find(X + "body")
        start, end = self.element(body, a["xPath"]), self.element(body, a["endingXPath"])
        assert start is not None and end is not None
        assert start.tag[len(X):] not in INLINE and end.tag[len(X):] not in INLINE
        if start is end:
            return norm(a["selectedText"]) in norm("".join(start.itertext()))
        parent = next(p for p in body.iter() if start in list(p))
        if end not in list(parent):
            return None  # Kavita lists such a highlight, but cannot paint it
        run = list(parent)[list(parent).index(start):list(parent).index(end) + 1]
        return norm(a["selectedText"]) in norm("\n\n".join("".join(e.itertext()) for e in run))


class State:
    def __init__(self, book_hash):
        self.hash, self.annotations, self.next = book_hash, [], 100
        self.old = False        # before 0.8.9: a plugin's token only
        self.fail_after = None  # creations before the server breaks
        self.garbage = False
        self.log = []


def handler(state):
    class H(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"
        def log_message(self, *a): pass
        def send(self, status, value):
            data = value if isinstance(value, bytes) else json.dumps(value).encode()
            self.send_response(status)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        def handle_any(self):
            body = self.rfile.read(int(self.headers.get("Content-Length") or 0))
            url = urlparse(self.path)
            q = {k: v[0] for k, v in parse_qs(url.query).items()}
            state.log.append((self.command, url.path))
            if url.path == "/k/api/Plugin/authenticate":
                assert self.command == "POST" and q["pluginName"] == "Books"
                return self.send(200, {"token": "jwt"}) if q["apiKey"] == KEY else self.send(401, {})
            if url.path == f"/k/api/koreader/{KEY}/users/auth":
                return self.send(200, {"username": "Lam"})
            allowed = self.headers.get("Authorization") == "Bearer jwt" or \
                (not state.old and self.headers.get("x-api-key") == KEY)
            if not allowed:
                return self.send(401, {})
            if url.path == "/k/api/Search/search":
                hit = q["queryString"] == "Trà & Sách"
                return self.send(200, {"series": [{"seriesId": 6, "libraryId": 2}, {"seriesId": 7, "libraryId": 2}] if hit else [],
                                       "files": None, "chapters": []})
            if url.path == "/k/api/Series/volumes":
                ours = q["seriesId"] == "7"
                return self.send(200, [{"id": 70, "chapters": [{"id": 700, "files": [{"koreaderHash": None}]},
                                       {"id": 701, "files": [{"koreaderHash": state.hash.upper() if ours else "F" * 32}]}]}])
            if url.path == "/k/api/Annotation/all":
                assert q["chapterId"] == "701"
                return self.send(200, b'[{"id":1,' if state.garbage else state.annotations)
            if url.path == "/k/api/Annotation/create":
                if state.fail_after == 0:
                    return self.send(500, {})
                if state.fail_after:
                    state.fail_after -= 1
                a = json.loads(body)
                assert (a["chapterId"], a["volumeId"], a["seriesId"], a["libraryId"]) == (701, 70, 7, 2), a
                assert a["highlightCount"] == len(a["selectedText"].encode("utf-16-le")) // 2
                for required in ("xPath", "ownerUserId"):
                    assert required in a
                state.next += 1
                a.update(id=state.next, ownerUserId=1, ownerUsername="lam")
                state.annotations.append(a)
                return self.send(200, a)
            self.send(404, {})
        do_GET = do_POST = do_PUT = handle_any
    return H


def main():
    reader = str(Path(sys.argv[1]).resolve())
    with tempfile.TemporaryDirectory(prefix="books-kavita-") as temp:
        root = Path(temp)
        book = root / "renamed.epub"
        make_book(book)

        def run(*spans, card="a", ok=True):
            home = root / card
            home.mkdir(exist_ok=True)
            env = {**os.environ, "BOOKS_STATE_DIR": str(home), "no_proxy": "127.0.0.1"}
            conf = subprocess.run([reader, "--koreader-hash", str(book)], env=env, capture_output=True, text=True)
            state.hash = re.search(r"[0-9a-f]{32}", conf.stdout)[0]
            target = home / "connected.conf"
            target.write_text(f"sync_url=http://127.0.0.1:{port}/k/api/koreader/{KEY}\nsync_username=u\nsync_password=p\nenable_sync=true\n")
            r = subprocess.run([reader, "--sync-highlights", str(book), *spans], env=env, capture_output=True, text=True, timeout=60)
            lines = [l for l in r.stdout.splitlines() if re.match(r"(ok|failed): |\d+:\d+:\d+$", l)]
            assert (r.returncode == 0) == ok, (r.returncode, r.stdout, r.stderr)
            assert KEY not in r.stdout + r.stderr
            return lines[0], lines[1:]

        state = State("")
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler(state))
        port = server.server_address[1]
        threading.Thread(target=server.serve_forever, daemon=True).start()

        # Up: across inline tags and entities, a repeated phrase, ruby, two
        # paragraphs, two containers, and white space over lines.
        spans = [span(1, "never again,\u00a0twice"), span(1, "chips <now> \U0001f41f and Đà"), span(1, "Kanji 漢kan end"),
                 span(1, "text\nover lines"), span(0, "start of")]
        note, _ = run(*spans)
        assert note == "ok: Sent 5, received 0", note
        texts = {a["selectedText"] for a in state.annotations}
        assert {"never again, twice", "chips <now> \U0001f41f and Đà", "Kanji 漢(kan) end", "text over lines", "start of"} == texts, texts
        kavita = Kavita()
        assert all(kavita.resolves(a) for a in state.annotations)
        assert run()[0] == "ok: Highlights are in step"
        assert len(state.annotations) == 5

        # Two paragraphs, then one that ends in another container.
        first = span(1, "The same words. The").split(":")
        both = span(1, "Đà Lạt.").split(":")
        note, _ = run(f"1:{both[1]}:{first[2]}", card="b")
        assert note.startswith("ok: Sent 1, received 5"), note
        assert kavita.resolves(state.annotations[-1]) is True, state.annotations[-1]

        # Down: a new card gets every one, at the very same offsets.
        _, got = run(card="c")
        assert spans[-1] in got and spans[0] in got and spans[3] in got, (got, spans)

        # Kavita's own forms: id(), an inline element, a highlight's wrapper, an
        # emoji, and other readers' highlights, which are not ours to take.
        def remote(path, text, owner="Lam", page=1):
            state.next += 1
            state.annotations.append({"id": state.next, "xPath": path, "endingXPath": path, "selectedText": text,
                                      "pageNumber": page, "ownerUsername": owner})
        state.annotations.clear()
        remote('id("first")', "She said never")
        remote("//body/section[1]/p[2]/app-epub-highlight[1]", "\U0001f41f and")
        remote("//BODY/section/p[3]", "The same words.")
        remote("//body/section[1]/p[1]", "again", owner="Quynh")
        remote("//body/section[1]/p[1]", "not in this book")
        remote("//body/p[1]", "Plain start", page=0)
        remote("//body/p[1]", "Plain start", page=99)
        note, got = run(card="d")
        assert note == "ok: Sent 0, received 4, skipped 2", note
        assert got == sorted([span(0, "Plain start"), span(1, "She said never"), span(1, "\U0001f41f and"), span(1, "The same words.")],
                             key=lambda s: [int(n) for n in s.split(":")]), got

        # Removed on one side: neither brought back there nor removed on the other.
        kept = [a for a in state.annotations if a["selectedText"] != "Plain start"]
        gone = len(state.annotations) - len(kept)
        state.annotations[:] = kept
        assert gone and run(card="d")[0].startswith("ok: Highlights are in step") is False  # the unknown one is still skipped
        assert not any(a["selectedText"] == "Plain start" for a in state.annotations)
        for f in (root / "d").rglob("*.highlights"):
            f.unlink()
        assert run(card="d")[1] == [], "a removed highlight came back"

        # The server breaks midway: what was sent is kept, and not sent twice.
        state.annotations.clear()
        state.fail_after = 2
        note, _ = run(*spans, card="e", ok=False)
        assert note.startswith("failed: ") and len(state.annotations) == 2, note
        state.fail_after = None
        assert run(card="e")[0] == "ok: Sent 3, received 0"
        assert len({a["selectedText"] for a in state.annotations}) == 5

        # Older Kavita: the key is exchanged for a token.
        state.old = True
        assert run(card="e")[0] == "ok: Highlights are in step"
        assert ("POST", "/k/api/Plugin/authenticate") in state.log
        state.old = False

        state.garbage = True
        assert run(card="e", ok=False)[0] == "failed: Kavita's answer was not understood"
        state.garbage = False
        with book.open("ab") as f:
            f.write(b"\0")  # another file: not Kavita's
        original = state.hash
        State.hash = property(lambda s: original, lambda s, v: None)
        assert run(card="f", ok=False)[0] == "failed: Kavita does not have this file"
        server.shutdown()
    print("Kavita highlight sync: ok")


main()
