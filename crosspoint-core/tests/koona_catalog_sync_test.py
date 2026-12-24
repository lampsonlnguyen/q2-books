#!/usr/bin/env python3
"""What Koona Books needs beyond plain OPDS and KOReader sync: a catalog behind
HTTP Digest, the feed found from the server's web page, MOBI and text files,
a position that is only the share read, the account check and the reading list.
"""
import csv
import hashlib
import io
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

READER, EPUB = sys.argv[1], Path(sys.argv[2])
epub = EPUB.read_bytes()
mobi = bytearray(200)
mobi[60:68] = b"BOOKMOBI"
state = {"algorithm": "SHA-256", "qop": 'qop="auth,auth-int", ', "nonce": "n1", "plain": 0, "digest": []}
store = {}


def link(kind, href, rel="http://opds-spec.org/acquisition"):
    return f'<link rel="{rel}" type="{kind}" href="{href}"/>'


MOBI, TXT, PUB = "application/x-mobipocket-ebook", "text/plain; charset=utf-8", "application/epub+zip"
FEED = f"""<?xml version="1.0"?><feed xmlns="http://www.w3.org/2005/Atom"><title>Koona Books</title>
<entry><title>Every format</title><id>1</id>{link(TXT, "/f/1.txt")}{link(PUB, "/f/1.epub")}{link(MOBI, "/f/1.mobi")}</entry>
<entry><title>Kindle only</title><id>2</id>{link(TXT, "/f/2.txt")}{link(MOBI, "/f/2.mobi")}</entry>
<entry><title>Text only</title><id>3</id>{link(TXT, "/f/3.txt")}{link("application/pdf", "/f/3.pdf")}</entry>
<entry><title>To buy</title><id>4</id>{link(MOBI, "/f/4.mobi", "http://opds-spec.org/acquisition/buy")}</entry>
<entry><title>A note</title><id>5</id>{link("text/plain", "/about.txt", "related")}</entry></feed>""".encode()
PAGE = b"""<!doctype html><html><head><LINK REL='alternate' TYPE="application/atom+xml;profile=opds-catalog"
 HREF="/catalog/v1.2?a=1&amp;b=2"></head><body><a href="https://koona.app/opds">Koona</a></body></html>"""


class H(BaseHTTPRequestHandler):
    def log_message(self, *a):
        pass

    def reply(self, code, body=b"", headers=()):
        self.send_response(code)
        for k, v in headers:
            self.send_header(k, v)
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def signed_in(self):
        auth = self.headers.get("Authorization", "")
        if not auth.startswith("Digest "):
            state["plain"] += 1
            return False
        f = {k: q or w for k, q, w in re.findall(r'(\w+)=(?:"([^"]*)"|([^\s,]+))', auth)}
        assert f["uri"] == self.path and f["username"] == "lam" and f.get("opaque") == "op=1", auth
        if f["nonce"] != state["nonce"]:
            return False
        name = state["algorithm"].lower()
        assert f.get("algorithm", "") == state["algorithm"]
        h = lambda s: (hashlib.sha256 if name.startswith("sha") else hashlib.md5)(s.encode()).hexdigest()
        a1 = h("lam:Koona, home:pä ss")
        if name.endswith("-sess"):
            a1 = h(f"{a1}:{f['nonce']}:{f['cnonce']}")
        a2 = h(f"GET:{self.path}")
        middle = f"{f['nc']}:{f['cnonce']}:auth:" if state["qop"] else ""
        if state["qop"]:
            state["digest"].append(int(f["nc"], 16))
            assert f["qop"] == "auth"
        return f["response"] == h(f"{a1}:{f['nonce']}:{middle}{a2}")

    def do_GET(self):
        if self.path.startswith("/syncs/") or self.path == "/users/auth":
            if self.headers.get("x-auth-key") != hashlib.md5(b"secret").hexdigest():
                return self.reply(401)
            return self.reply(200, json.dumps(store if self.path != "/users/auth" else {"authorized": "OK"}).encode())
        if self.path == "/open/":
            return self.reply(200, PAGE)
        if self.path == "/open/moved":
            return self.reply(302, headers=[("Location", "/catalog")])
        if not self.signed_in():
            challenge = (f'Digest realm="Koona, home", {state["qop"]}nonce="{state["nonce"]}", opaque="op=1"'
                         + (f', algorithm={state["algorithm"]}' if state["algorithm"] else ""))
            old = 'Digest realm="old", nonce="x", algorithm=SHA-512-256, qop="auth"'
            return self.reply(401, headers=[("WWW-Authenticate", old), ("WWW-Authenticate", challenge)])
        if self.path in ("/catalog", "/catalog/v1.2?a=1&b=2", "/opds"):
            return self.reply(200, FEED, [("Content-Type", "application/atom+xml")])
        if self.path == "/":
            return self.reply(200, b"<html><title>Library</title></html>")
        body = {"/f/1.epub": epub, "/f/2.mobi": bytes(mobi), "/f/3.txt": b"Once upon a time"}.get(self.path)
        self.reply(200, body) if body else self.reply(404)

    def do_PUT(self):
        store.clear()
        store.update(json.loads(self.rfile.read(int(self.headers["Content-Length"]))))
        self.reply(200, b"{}")


server = ThreadingHTTPServer(("127.0.0.1", 0), H)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f"http://127.0.0.1:{server.server_port}"
home = Path(tempfile.mkdtemp(prefix="books-koona-"))
card = home / "Books"
card.mkdir()


def config(password="pä ss", sync="secret"):
    (home / "connected.conf").write_text(
        f"sync_url={base}/\nsync_username=lam\nsync_password={sync}\nenable_sync=true\n"
        f"[server]\nopds_url={base}/\nopds_username=lam\nopds_password={password}\n", encoding="utf-8")


def run(*args, ok=(0,)):
    p = subprocess.run([READER, *args], capture_output=True, text=True, timeout=120,
                       env=dict(os.environ, BOOKS_STATE_DIR=str(home), TZ="UTC"))
    assert p.returncode in ok, (args, p.returncode, p.stdout, p.stderr[-800:])
    return p.stdout


config()
titles = "Every format", "Kindle only", "Text only"
for algorithm in ("SHA-256", "MD5", "", "MD5-sess", "SHA-256-sess"):
    for qop in ('qop="auth-int,auth", ', ""):
        state.update(algorithm=algorithm, qop=qop)
        out = run("--opds-probe", f"{base}/catalog")
        assert all(f"EPUB: {t}" in out for t in titles) and "To buy" not in out and "A note" not in out, out
# The password goes out once at most; a used nonce counts up.
state.update(algorithm="SHA-256", qop='qop="auth", ', plain=0, digest=[])
run("--opds-download", f"{base}/catalog", str(card))
assert state["plain"] == 1 and state["digest"] == [1, 2], state
saved, = (card / "Online").iterdir()
assert saved.suffix == ".epub" and saved.read_bytes() == epub
config(password="wrong")
run("--opds-probe", f"{base}/catalog", ok=(8,))
config()
# The feed from the web page's own link, from the usual place, and after a redirect.
assert f"found: {base}/catalog/v1.2?a=1&b=2" in run("--opds-probe", f"{base}/open/")
assert f"found: {base}/opds" in run("--opds-probe", f"{base}/")
assert "entries=3" in run("--opds-probe", f"{base}/open/moved")
# MOBI and text, when there is no EPUB.
whole = FEED
for n, suffix, content in ((2, ".mobi", bytes(mobi)), (3, ".txt", b"Once upon a time")):
    entry = re.findall(rb"<entry>.*?</entry>", whole, re.S)[n - 1]
    FEED = b'<feed xmlns="http://www.w3.org/2005/Atom"><title>One</title>' + entry + b"</feed>"
    run("--opds-download", f"{base}/catalog", str(card))
    saved, = (card / "Online").glob("*" + suffix)
    assert saved.read_bytes() == content
mobi = b"<html>sign in</html>" * 10  # a page in the book's place is not kept
shutil.rmtree(card / "Online")
FEED = b'<feed xmlns="http://www.w3.org/2005/Atom"><title>One</title>' + re.findall(rb"<entry>.*?</entry>", whole, re.S)[1] + b"</feed>"
run("--opds-download", f"{base}/catalog", str(card), ok=(9,))
assert not list((card / "Online").iterdir())
shutil.rmtree(card / "Online")

# Progress sync: the account, then Koona's shares.
assert run("--test-sync-account").strip() == "signed in"
config(sync="other")
assert run("--test-sync-account", ok=(7,)).strip() == "Wrong user or password"
config()


def sync(*args):
    return run("--test-sync", str(EPUB), *args, ok=(0, 7)).strip().splitlines()[-1]


store.update(document="x", progress="0.4200", percentage=0.42, device="Koona Books")
assert sync("-1", "pull").startswith("ok Synced by percentage percent=4"), sync("-1", "pull")
store.update(progress="0.0100", percentage=0.01)
assert re.match(r"conflict behind server=0.010 local=0.4\d* device=Koona Books", sync("-1", "pull")), sync("-1", "pull")
store.update(progress="1.0000", percentage=1)
assert sync("-1", "pull") == "ok Synced by percentage percent=100"
assert sync("-1", "push").startswith("ok") and store["percentage"] == 1 and store["progress"].startswith("/body")
store.update(progress="0.4200", percentage=0.42)
assert sync("-1", "pull", "force").startswith("ok Synced by percentage percent=4")

# The reading list, as Koona Books' "Book list as CSV" reads it.
book = card / "Finished.epub"
book.write_bytes(epub)
(card / "=cmd, \"quoted\".txt").write_text("hello")
(card / "Plain.txt").write_text("hello")
run("--index-book", str(book), ok=(0, 5))
store.update(progress="1.0000", percentage=1)
run("--test-sync", str(book), "-1", "pull", ok=(0, 7))
out = run("--reading-list", str(card))
assert (card / "Reading list.csv").read_bytes().replace(b"\r\n", b"\n") == out.encode().replace(b"\r\n", b"\n")
rows = {r["Title"]: r for r in csv.DictReader(io.StringIO(out))}
assert len(rows) == 3 and set(rows) >= {"Plain", "'=cmd, \"quoted\""}, rows
done, = (r for t, r in rows.items() if t not in ("Plain", "'=cmd, \"quoted\""))
assert (done["Status"], done["Progress"], done["Favorite"]) == ("Finished", "100%", ""), done
assert (rows["Plain"]["Status"], rows["Plain"]["Progress"]) == ("Unread", ""), rows["Plain"]
assert re.fullmatch(r"\d{4}-\d\d-\d\d", rows["Plain"]["Added"])
print("Koona Books catalog, sync and reading list: PASS")
