# SPDX-License-Identifier: MIT
"""Synthetic legacy MOBI and PalmDOC fixtures; no copyrighted ebook inputs."""
import os
import base64
import xml.etree.ElementTree as ET
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import time
import zipfile
from test_markdown_reader import png


# HUFF/CDIC fixture coder. Phrases 0-199 have 8-bit codes and the rest 10-bit
# codes, so both the direct lookup and the canonical length search are used.
# Phrases from 256 on are words, stored as literals or as nested code strings.
WORDS = [b"long ", b"Vietnamese ", b"text ", "Đà Lạt ".encode(), b"<p>", b"</p>",
         b"long Vietnamese text ", b"long Vietnamese text long Vietnamese text "]
NESTED = {256 + 6: (256, 257, 258), 256 + 7: (262, 262)}


def huff_bits(symbols):
    bits = "".join(f"{255 - s:08b}" if s < 200 else f"{423 - s:010b}" for s in symbols)
    bits += "0" * (-len(bits) % 8)  # a partial code at the end is padding
    return int(bits, 2).to_bytes(len(bits) // 8, "big") if bits else b""


def huff_encode(chunk):
    symbols, at = [], 0
    order = sorted(range(len(WORDS)), key=lambda i: -len(WORDS[i]))
    while at < len(chunk):
        word = next((i for i in order if chunk.startswith(WORDS[i], at)), None)
        symbols.append(chunk[at] if word is None else 256 + word)
        at += 1 if word is None else len(WORDS[word])
    return huff_bits(symbols)


def huff_records(nested=NESTED):
    lookup = [(0 << 8) | 9 if i < 56 else (255 << 8) | 128 | 8 for i in range(256)]
    total = 256 + len(WORDS)
    bounds = {8: (56, 255), 9: (112, 112), 10: (423 - total + 1, 423)}
    pairs = [v for n in range(1, 33) for v in bounds.get(n, ((1 << n) - 1, (1 << n) - 1))]
    records = [struct.pack(">4sIIIII", b"HUFF", 24, 24, 24 + 1024, 0, 0)
               + struct.pack(">256I", *lookup) + struct.pack(">64I", *pairs)]
    phrases = [(bytes([i]), True) for i in range(256)]
    for i, word in enumerate(WORDS, 256):
        phrases.append((huff_bits(nested[i]), False) if i in nested else (word, True))
    for start in range(0, total, 256):
        part, offsets, body = phrases[start:start + 256], [], b""
        for data, literal in part:
            offsets.append(2 * len(part) + len(body))
            body += struct.pack(">H", len(data) | (0x8000 if literal else 0)) + data
        records.append(struct.pack(">4sIII", b"CDIC", 16, total, 8)
                       + struct.pack(f">{len(part)}H", *offsets) + body)
    return records


def make_book(text, mobi=True, compression=1, encryption=0, encoding=65001,
              version=6, payload=None, flags=0, exth=(), cover=None, segmented=False,
              huff=None, fdst=None, length=None):
    chunks = [text[i:i + 4096] for i in range(0, len(text), 4096)] if segmented else [text]
    def encode(chunk):
        result = huff_encode(chunk) if compression == 17480 else chunk if compression == 1 else b"".join(
            bytes([len(chunk[i:i + 8])]) + chunk[i:i + 8] for i in range(0, len(chunk), 8))
        if segmented:
            if flags & 1:
                result += b"\0"
            if flags & 2:
                result += b"\x81"
        return result
    payloads = [payload] if payload is not None else [encode(chunk) for chunk in chunks]
    extra = list(huff or []) + ([fdst] if fdst else [])
    first = struct.pack(">HHIHHHH", compression, 0, len(text) if length is None else length, len(payloads), 4096, encryption, 0)
    if mobi:
        mh = bytearray(0xe4)
        struct.pack_into(">4sIIIII", mh, 0, b"MOBI", len(mh), 2, encoding, 1, version)
        struct.pack_into(">H", mh, 0xe2, flags)
        if huff:
            struct.pack_into(">II", mh, 96, len(payloads) + 1, len(huff))
        if fdst:
            struct.pack_into(">II", mh, 176, len(payloads) + len(extra), struct.unpack_from(">I", fdst, 8)[0])
        title = b"Fixture ebook"
        entries = list(exth)
        if cover is not None:
            entries.append((201, struct.pack(">I", 0)))
            struct.pack_into(">I", mh, 92, len(payloads) + len(extra) + 1)
        extension = b""
        if entries:
            records = b"".join(struct.pack(">II", kind, len(value) + 8) + value
                               for kind, value in entries)
            extension = struct.pack(">4sII", b"EXTH", 12 + len(records), len(entries)) + records
            struct.pack_into(">I", mh, 112, 0x40)
        struct.pack_into(">II", mh, 68, len(first) + len(mh) + len(extension), len(title))
        first += mh + extension + title
    pdb = bytearray(78)
    pdb[0:7] = b"Fixture"
    pdb[60:68] = b"BOOKMOBI" if mobi else b"TEXtREAd"
    records = [first] + payloads + extra + ([cover] if cover is not None else [])
    struct.pack_into(">H", pdb, 76, len(records))
    start = 78 + 8 * len(records) + 2
    table = b""
    for i, record in enumerate(records, 1):
        table += struct.pack(">IB3s", start, 0, i.to_bytes(3, "big"))
        start += len(record)
    return bytes(pdb) + table + b"\0\0" + b"".join(records)


def test(executable):
    with tempfile.TemporaryDirectory(prefix="books-mobi-") as temp:
        root = Path(temp)
        shelf = root / "Books"
        state = root / "state"
        shelf.mkdir()
        state.mkdir()

        def run(*args, ok=True):
            result = subprocess.run([executable, *map(str, args)],
                env={**os.environ, "BOOKS_STATE_DIR": str(state)},
                capture_output=True, text=True, timeout=90)
            assert (result.returncode == 0) == ok, result.stdout + result.stderr
            return result.stdout + result.stderr

        html = ("<html><body><h1>Opening</h1><p>Đà Lạt and 中文. Legacy &igrave; &atilde; &#272;.</p>"
                "<p><b>Bold words</b> and <i>italic text</i>.</p>"
                '<p><a filepos="0000000000">Jump to ending</a></p>'
                '<p><img recindex="00001" alt="Illustration"/><img recindex="99999" alt="Missing art"/></p>'
                + "<p>Reading progress fixture.</p>" * 300
                + '<mbp:pagebreak/><h2>Ending</h2><p>Unique final sentence.</p></body></html>').encode()
        target = html.index(b"<h2>Ending")
        html = html.replace(b"0000000000", f"{target:010d}".encode(), 1)
        mobi = shelf / "Novel.MOBI"
        mobi.write_bytes(make_book(html, compression=2, cover=png((200, 30, 10)),
            exth=[(100, "Nguyễn Văn A".encode()), (101, b"Fixture Press"),
                  (503, "Đà Lạt Novel".encode()), (524, b"vi")]))
        prc = shelf / "Legacy.prc"
        prc.write_bytes(make_book(b"PalmDOC legacy text. " * 300, mobi=False))
        cp = shelf / "Western.mobi"
        cp.write_bytes(make_book(b"<html><body><p>Price \x80, caf\xe9.</p></body></html>",
                                 encoding=1252))
        lz = shelf / "Backref.prc"
        lz.write_bytes(make_book(b"abcabcabc A", mobi=False, compression=2,
                                 payload=b"abc\x80\x1b\xc1"))
        extra = shelf / "Trailing.mobi"
        extra_html = b"<p>Trailing record fixture.</p>"
        extra.write_bytes(make_book(extra_html, payload=extra_html+b"\x81", flags=2))

        # Metadata and artwork must be available before the reader converts text.
        indexed = run("--index-book", mobi)
        assert "metadata=1 cover=1 updated=1" in indexed, indexed
        assert "title=Đà Lạt Novel author=Nguyễn Văn A" in indexed, indexed
        assert "Books color cover: ready" in indexed, indexed
        assert not list((state / "cache").glob("mobi-r5-*.epub"))
        assert "updated=0" in run("--index-book", mobi)
        listing = run("--list-books", shelf)
        assert all(str(p) in listing for p in (mobi, prc, cp, lz, extra))
        cold_start = time.monotonic()
        run("--validate", mobi)
        cold = time.monotonic() - cold_start
        package, = (state / "cache").glob("mobi-r5-*.epub")
        original = package.stat()
        warm_start = time.monotonic()
        run("--validate", mobi)
        warm = time.monotonic() - warm_start
        assert package.stat().st_mtime_ns == original.st_mtime_ns
        assert package.stat().st_ino == original.st_ino
        print(f"MOBI validate cold={cold:.3f}s warm={warm:.3f}s")
        assert "matches=1" in run("--test-book-search", mobi, "Đà Lạt")
        assert "matches=1" in run("--test-book-search", mobi, "Unique final sentence")
        assert "matches=1" in run("--test-book-search", mobi, "ì ã Đ")
        assert "matches=1" in run("--test-book-search", cp, "café")
        assert "matches=1" in run("--test-book-search", lz, "abcabcabc")
        assert "matches=1" in run("--test-book-search", extra, "Trailing record fixture")
        run("--validate", prc)
        assert "Ending" in run("--inspect-toc", mobi)
        run("--test-reading-resume", mobi)
        run("--test-clippings", mobi)
        packages = list((state / "cache").glob("mobi-r5-*.epub"))
        assert len(packages) == 5, packages
        for path in packages:
            with zipfile.ZipFile(path) as z:
                assert z.testzip() is None
                assert "OEBPS/content.opf" in z.namelist()
                # Basic import: text only, no inline images or link rewriting.
                assert not any(n.endswith((".png", ".jpg")) for n in z.namelist())
                chapters = [z.read(n).decode() for n in z.namelist() if n.endswith(".xhtml")]
                if any("Jump to ending" in c for c in chapters):
                    assert len(chapters) >= 2
                    assert not any("<a" in c or "<img" in c for c in chapters)
                    assert any("Missing art" in c for c in chapters)
                    assert any("ì ã Đ" in c for c in chapters)
                    toc = z.read("OEBPS/toc.ncx").decode()
                    assert "Opening" in toc and "Ending" in toc

        # Truncated cache must be rebuilt atomically.
        package.write_bytes(b"PK\x03\x04")
        run("--validate", mobi)
        with zipfile.ZipFile(package) as archive:
            assert archive.testzip() is None
        # A modified source must select a new cache identity, not stale text.
        mobi.write_bytes(make_book(b"<p>Replacement source text.</p>"))
        assert "matches=1" in run("--test-book-search", mobi, "Replacement source text")
        assert len(list((state / "cache").glob("mobi-r5-*.epub"))) == 6

        # Reproduce the structures that occur in real legacy Vietnamese books:
        # malformed quoted font attributes, many records and pagebreaks, and GIF.
        gif = base64.b64decode("R0lGODdhDAAQAIEAAMgeCgAAAAAAAAAAACwAAAAADAAQAAAIGQABCBxIsKDBgwgTKlzIsKHDhxAjSpwoMCAAOw==")
        large = shelf / "Large.PRC"
        para = ('<div><p><font face=""Times New Roman",serif">Đà Lạt ' +
                "long Vietnamese text " * 35 + '</font></p></div>').encode()
        text = (b'<html><head><guide></guide></head><body><p><img recindex="1"/></p>'
                + (para * 15 + b'<mbp:pagebreak/>') * 320 +
                b'<h2>Final chapter</h2><p>Unique ending marker.</p></body></html>')
        assert 3 * 1024 * 1024 < len(text) < 8 * 1024 * 1024
        large.write_bytes(make_book(text, compression=2, flags=3, cover=gif, segmented=True))
        indexed = run("--index-book", large)
        assert "metadata=1 cover=1" in indexed, indexed
        previous = set((state / "cache").glob("mobi-r5-*.epub"))
        run("--validate", large)
        generated, = set((state / "cache").glob("mobi-r5-*.epub")) - previous
        with zipfile.ZipFile(generated) as z:
            assert z.testzip() is None
            chapters = [n for n in z.namelist() if n.endswith(".xhtml")]
            assert len(chapters) >= 300
            assert not any(n.endswith((".png", ".jpg")) for n in z.namelist())
            # Untitled pagebreaks stay out of the TOC; headed chapters stay in.
            toc = z.read("OEBPS/toc.ncx").decode()
            assert "Final chapter" in toc and toc.count("<navPoint") <= 3, toc[:500]
            for n in chapters:
                ET.fromstring(z.read(n))
            assert any("Unique ending marker." in z.read(n).decode() for n in chapters[-3:])
        run("--test-reading-resume", large)

        def convert(path):
            before = set((state / "cache").glob("mobi-r5-*.epub"))
            run("--validate", path)
            made, = set((state / "cache").glob("mobi-r5-*.epub")) - before
            with zipfile.ZipFile(made) as z:
                assert z.testzip() is None
                pages = [z.read(n).decode() for n in z.namelist() if n.endswith(".xhtml")]
                for page in pages:
                    ET.fromstring(page)
                toc = ET.fromstring(z.read("OEBPS/toc.ncx"))
            return pages, [t.text for t in toc.iter("{http://www.daisy.org/z3986/2005/ncx/}text")][1:]

        # HUFF/CDIC must give exactly the text of the same book in PalmDOC form.
        high = shelf / "High.mobi"
        high.write_bytes(make_book(text, compression=17480, flags=3, cover=gif,
                                   segmented=True, huff=huff_records()))
        assert "metadata=1 cover=1" in run("--index-book", high)
        started = time.monotonic()
        pages, _ = convert(high)
        print(f"HUFF/CDIC validate cold={time.monotonic() - started:.3f}s")
        with zipfile.ZipFile(generated) as z:
            assert pages == [z.read(n).decode() for n in z.namelist() if n.endswith(".xhtml")]

        # KF8-only: one XHTML file per chapter, then a CSS flow that is not text.
        files = b"".join(f'<?xml version="1.0"?><html><head><title>x</title></head><body class="c">'
                         f"</body></html><h2 class=\"t\">Ch\u01b0\u01a1ng {i}</h2><p>KF8 body {i}.</p>".encode()
                         for i in range(1, 4))
        css = b".calibre { margin: 0 } stylesheet flow"
        fdst = struct.pack(">4sII4I", b"FDST", 12, 2, 0, len(files), len(files), len(files + css))
        for name, options in (("Kf8.mobi", {}), ("Kf8high.mobi", {"compression": 17480, "huff": huff_records()})):
            kf8 = shelf / name
            kf8.write_bytes(make_book(files + css, version=8, fdst=fdst, cover=gif, segmented=True, **options))
            assert "metadata=1 cover=1" in run("--index-book", kf8)
            pages, toc = convert(kf8)
            assert toc == ["Ch\u01b0\u01a1ng 1", "Ch\u01b0\u01a1ng 2", "Ch\u01b0\u01a1ng 3"], toc
            assert "KF8 body 3." in pages[-1] and "stylesheet flow" not in "".join(pages)
            run("--test-reading-resume", kf8)

        # Books without heading tags take chapters from their own contents page,
        # whether <guide> names it or not, and wherever it is in the book.
        def contents_book(guide, at_end=False):
            names = ["L\u1eddi t\u1ef1a", "Ch\u01b0\u01a1ng&nbsp;1 &amp; 2", "K\u1ebft"]
            page = "<p><b>M\u1ee5c l\u1ee5c</b></p>" + "".join(
                f'<p><a filepos=@{i}@@@@@@@>{n}</a></p>' for i, n in enumerate(names))
            body = [f"<p><font size=5>Part {i}</font></p><p>Body {i} <a filepos=@0@@@@@@@>[1]</a></p>" for i in range(3)]
            parts = body + [page] if at_end else [page] + body
            head = '<html><head><guide>' + ('<reference type="toc" title="x" filepos=#########/>' if guide else "") + "</guide></head><body>"
            # Fixed-width placeholders keep every offset stable while patching.
            raw = (head + "<mbp:pagebreak/>".join(parts) + "</body></html>").encode()
            for i in range(3):
                raw = raw.replace(f"@{i}@@@@@@@".encode(), f"{raw.index(f'<p><font size=5>Part {i}'.encode()):09d}".encode())
            return raw.replace(b"#########", f"{raw.index('<p><b>M'.encode()):09d}".encode())
        for n, (guide, at_end) in enumerate(((True, False), (False, False), (True, True))):
            path = shelf / f"Contents{n}.prc"
            path.write_bytes(make_book(contents_book(guide, at_end)))
            pages, toc = convert(path)
            named = ["L\u1eddi t\u1ef1a", "Ch\u01b0\u01a1ng 1 & 2", "K\u1ebft"]
            assert toc == (named if at_end else ["Start"] + named), toc
            offset = 0 if at_end else 1
            assert all(f"Part {i}" in pages[i + offset] for i in range(3))

        # Labels keep the whole heading, decoded; a wrong text length is tolerated.
        styled = shelf / "Styled.mobi"
        styled.write_bytes(make_book(b"<h1><b>C</b>hapter&nbsp;One<br/>Caf&eacute; &amp; Co</h1><p>Text.</p>", length=9999))
        assert convert(styled)[1] == ["Chapter One Caf\u00e9 & Co"]

        # Corrupted trailing bytes and unsupported compression are still rejected.
        bad = shelf / "invalid.mobi"
        for data, diagnostic in [
            (make_book(html, encryption=2), "DRM-protected"),
            (make_book(html, version=9), "version"),
            (make_book(html, compression=17444, payload=b"abc"), "compression"),
            (make_book(html, compression=17480, payload=b"abc"), "dictionary"),
            (make_book(html, compression=17480, huff=[b"HUFF", b"CDIC"]), "dictionary"),
            (make_book(html, compression=17480, huff=[r[:-9] for r in huff_records()]), "dictionary"),
            # A phrase that expands to itself must fail, not recurse forever.
            (make_book(b"long Vietnamese text ", compression=17480,
                       huff=huff_records({262: (262,)})), "HUFF/CDIC text"),
            (make_book(b"abc", compression=2, payload=b"\x80\x08"), "PalmDOC"),
            (make_book(html)[:90], "record"),
            (make_book(html, payload=html+b"\x80", flags=2), "trailing"),
        ]:
            bad.write_bytes(data)
            assert diagnostic.lower() in run("--validate", bad, ok=False).lower()
        unrelated = shelf / "Application.prc"
        unrelated.write_bytes(b"\0" * 80)
        assert "not a supported" in run("--validate", unrelated, ok=False).lower()
        assert str(unrelated) not in run("--list-books", shelf)


if __name__ == "__main__":
    test(sys.argv[1])
