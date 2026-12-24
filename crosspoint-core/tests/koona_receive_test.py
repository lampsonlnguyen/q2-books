#!/usr/bin/env python3
"""Receiving books over Wi-Fi, with the exact requests of Koona Books'
"Shanling Q2" add-on (/list, /download, /upload) and hostile ones: other
folders, dot names, wrong Host or Referer, cut-off and malformed forms.
"""
import http.client
import json
import os
import re
import signal
import socket
import subprocess
import sys
import tempfile
import time
from pathlib import Path
from urllib.parse import quote

READER, EPUB = sys.argv[1], Path(sys.argv[2])
QEMU = ["qemu-mipsel", "-L", sys.argv[3]] if len(sys.argv) > 3 else []
card = Path(tempfile.mkdtemp(prefix="books-receive-"))
books = card / "Books"
books.mkdir()
(card / "secret.epub").write_bytes(b"PK\x03\x04 not in Books")
(card / ".books").mkdir()
(books / ".hidden").mkdir()
(books / ".hidden" / "a.epub").write_bytes(b"PK\x03\x04")
(books / "notes.pdf").write_bytes(b"%PDF")
(books / ".books-receive-1.part").write_bytes(b"left by a power loss")
(books / "link").symlink_to(card)
with socket.socket() as spare:  # for the second port, as Koona's 8888
    spare.bind(("127.0.0.1", 0))
    koona = spare.getsockname()[1]
env = dict(os.environ, BOOKS_STATE_DIR=str(card / ".books"))
reader = subprocess.Popen(QEMU + [READER, "--receive-books", str(books), "0", str(koona)], stdout=subprocess.PIPE, text=True, env=env)
port = int(reader.stdout.readline().rsplit(" ", 1)[1])
base = f"127.0.0.1:{port}"
data = EPUB.read_bytes()


def ask(method, path, body=None, headers=None):
    c = http.client.HTTPConnection("127.0.0.1", port, timeout=20)
    c.request(method, path, body, headers or {})
    r = c.getresponse()
    out = r.status, r.read(), dict(r.getheaders())
    c.close()
    return out


def form(parts, boundary="koona-7f3a"):
    out = b""
    for head, value in parts:
        out += f"--{boundary}\r\nContent-Disposition: form-data; {head}\r\n\r\n".encode() + value + b"\r\n"
    return out + f"--{boundary}--\r\n".encode(), f"multipart/form-data; boundary={boundary}"


def upload(name, content, folder="/mnt/mmc/Books", referer=f"http://{base}/", host=None, more=()):
    parts = [('name="path"', folder.encode())] if folder is not None else []
    parts += [(f'name="files[]"; filename="{name}"\r\nContent-Type: application/octet-stream', content), *more]
    body, kind = form(parts)
    headers = {"Content-Type": kind}
    if referer:
        headers["Referer"] = referer
    if host:
        headers["Host"] = host
    return ask("POST", "/upload", body, headers)[0]


def raw(text, wait=True):
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    s.sendall(text)
    if wait:
        s.shutdown(socket.SHUT_WR)
    out = b""
    try:
        while wait and (b := s.recv(4096)):
            out += b
    except ConnectionResetError:
        pass
    s.close()
    return out


def listing(path):
    status, body, _ = ask("GET", "/list?path=" + quote(path, safe=""))
    return json.loads(body) if status == 200 else status


try:
    # t.check: the card lists something, and its paths are the card's.
    root = listing("/mnt/mmc")
    assert [e["path"] for e in root] == ["/mnt/mmc/Books/"] and "size" not in root[0], root
    assert listing("/mnt/mmc/") == root
    assert not (books / ".books-receive-1.part").exists()
    # The same on Koona's port; each port accepts only its own address.
    for host, code in ((f"127.0.0.1:{koona}", 200), (base, 403)):
        c = http.client.HTTPConnection("127.0.0.1", koona, timeout=20)
        c.request("GET", "/list?path=%2Fmnt%2Fmmc", headers={"Host": host})
        assert c.getresponse().status == code, host
        c.close()
    # With that port taken (Q2 Pod's page open) Books still has its own.
    other = subprocess.Popen(QEMU + [READER, "--receive-books", str(books), "0", str(koona)],
                             stdout=subprocess.PIPE, text=True, env=env)
    assert int(other.stdout.readline().rsplit(" ", 1)[1]) not in (port, koona)
    other.terminate()
    other.communicate(timeout=10)
    # t.holds, t.send, t.list
    assert ask("GET", "/download?path=" + quote("/mnt/mmc/Books/Dune.epub", safe=""))[0] == 404
    assert upload("Dune.epub", data) == 200
    status, body, headers = ask("GET", "/download?path=" + quote("/mnt/mmc/Books/Dune.epub", safe=""))
    assert status == 200 and body == data and headers["Content-Length"] == str(len(data))
    assert (books / "Dune.epub").read_bytes() == data
    rows = {e["name"]: e for e in listing("/mnt/mmc/Books")}
    assert rows["Dune.epub"]["size"] == str(len(data)) and rows["Dune.epub"]["path"] == "/mnt/mmc/Books/Dune.epub"
    assert set(rows) == {"Dune.epub"}, rows  # no hidden, linked or other files
    # A folder that is not there yet, names in other scripts, a second book over the first.
    name = "Truyện Kiều – 金雲翹 (2).epub"
    assert upload(name, data, "/mnt/mmc/Books/Nguyễn Du/Thơ") == 200
    assert (books / "Nguyễn Du" / "Thơ" / name).read_bytes() == data
    assert [e["name"] for e in listing("/mnt/mmc/Books/Nguyễn Du/")] == ["Thơ"]
    assert upload("note.txt", b"first") == 200 and upload("note.txt", b"") == 415
    assert upload("note.txt", b"second") == 200 and (books / "note.txt").read_bytes() == b"second"
    # Content that holds near-misses of the boundary, across every block edge.
    tricky = b"a\r\n--koona-7f3\r\n--koona-7f\r\r\n--" * 4000 + b"\r\n--koona-7f3"
    assert upload("tricky.txt", tricky) == 200 and (books / "tricky.txt").read_bytes() == tricky
    # Two books in one form, and the page's own page.
    assert upload("a.txt", b"one", more=[('name="files[]"; filename="b.txt"', b"two")]) == 200
    assert (books / "b.txt").read_bytes() == b"two"
    page = ask("GET", "/")
    assert page[0] == 200 and b"/mnt/mmc/Books" in page[1]
    csv = ask("GET", "/reading-list.csv")
    assert csv[0] == 200 and csv[1].startswith(b"Title,Authors,") and csv[1].count(b"\r\n") == 7, csv

    before = sorted(str(p.relative_to(card)) for p in card.rglob("*"))
    # Folders and names that are not Books'.
    for folder in ("/mnt/mmc", "/mnt/mmc/", "/mnt/mmc/Music", "/mnt/mmc/Books/../.books", "/mnt/mmc/.books",
                   "/mnt/mmcx/Books", "/etc", "", "Books", "/mnt/mmc/Books/.hidden", "/mnt/mmc/Books/link",
                   "/mnt/mmc/Books/a/b/c/d/e/f", "/mnt/mmc/Books/x\x01y", "/mnt/mmc/Books/" + "x" * 300):
        assert upload("x.epub", data, folder) == 400, folder
    for bad in (".x.epub", "a:b.epub", "x\x01.epub", "x" * 250 + ".epub"):
        assert upload(bad, data) == 400, bad
    for bad, content in (("x.pdf", data), ("x.epub", b"<html>"), ("x.mobi", data), ("x.txt", b"\x00\x01\x02"),
                         ("reader", data), (".epub", data)):
        assert upload(bad, content) in (400, 415), bad
    # Other sites, names pointed at the Q2, other methods.
    assert upload("x.epub", data, referer=None) == 403
    assert upload("x.epub", data, referer="http://evil.example/") == 403
    assert upload("x.epub", data, host=f"q2.evil.example:{port}") == 403
    assert upload("x.epub", data, host="127.0.0.1") == 403
    assert ask("GET", "/list?path=%2Fmnt%2Fmmc", headers={"Host": f"localhost:{port}"})[0] == 403
    assert ask("DELETE", "/download?path=%2Fmnt%2Fmmc%2FBooks%2FDune.epub")[0] == 405
    assert ask("POST", "/delete", "path=x", {"Referer": f"http://{base}/"})[0] == 404
    for path in ("/mnt/mmc/secret.epub", "/mnt/mmc/Books/.hidden/a.epub", "/mnt/mmc/Books/link/secret.epub",
                 "/mnt/mmc/Books/notes.pdf", "/mnt/mmc/Books/../secret.epub", "/etc/passwd", "/mnt/mmc/Books"):
        assert ask("GET", "/download?path=" + quote(path, safe=""))[0] in (400, 404), path
    assert listing("/mnt/mmc/.books") == 400 and listing("/mnt/mmc/Music") == 404
    assert listing("/mnt/mmc/Books/link") == 404 and listing("/mnt/mmc/Books/none") == 404
    assert ask("GET", "/list")[0] == 400 and ask("GET", "/list?path=%2")[0] == 400
    assert ask("GET", "/list?path=%2Fmnt%2Fmmc&path=%2F")[0] == 400
    # Forms cut off, without a length, too long, not forms.
    head = f"POST /upload HTTP/1.1\r\nHost: {base}\r\nReferer: http://{base}/\r\nContent-Type: "
    body, kind = form([('name="path"', b"/mnt/mmc/Books"), ('name="files[]"; filename="cut.epub"', data)])
    raw(f"{head}{kind}\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body[:-3000])
    assert b" 411 " in raw(f"{head}{kind}\r\n\r\n".encode())
    assert b" 411 " in raw(f"{head}{kind}\r\nTransfer-Encoding: chunked\r\n\r\n0\r\n\r\n".encode())
    assert b" 413 " in raw(f"{head}{kind}\r\nContent-Length: 999999999999\r\n\r\n".encode())
    assert b" 400 " in raw(f"{head}{kind}\r\nContent-Length: 99999999999999999999\r\n\r\n".encode())
    assert b" 400 " in raw(f"{head}text/plain\r\nContent-Length: 4\r\n\r\nabcd".encode())
    assert b" 400 " in raw(f"{head}multipart/form-data\r\nContent-Length: 4\r\n\r\nabcd".encode())
    assert b" 431 " in raw(b"GET / HTTP/1.1\r\nX: " + b"a" * 20000 + b"\r\n\r\n")
    for junk in (b"\r\n\r\n", b"GET\r\n\r\n", b"GET  \r\n\r\n", b"\x00" * 200 + b"\n\n", b"GET / HTTP/1.1\r\nbad\r\n\r\n"):
        raw(junk)
    assert sorted(str(p.relative_to(card)) for p in card.rglob("*")) == before  # and no temporary file
    # A stopped reader ends an upload at once and keeps nothing of it.
    s = socket.create_connection(("127.0.0.1", port), timeout=20)
    s.sendall(f"{head}{kind}\r\nContent-Length: {len(body)}\r\n\r\n".encode() + body[:-3000])
    time.sleep(0.5)
    started = time.monotonic()
    reader.send_signal(signal.SIGTERM)
    out = reader.communicate(timeout=10)[0]
    assert time.monotonic() - started < 2, "stopping took too long"
    s.close()
    assert re.search(r"7 saved, last=.*/Books/b\.txt", out), out
    assert sorted(str(p.relative_to(card)) for p in card.rglob("*")) == before
finally:
    if reader.poll() is None:
        reader.kill()
print("Books received over Wi-Fi: PASS")
