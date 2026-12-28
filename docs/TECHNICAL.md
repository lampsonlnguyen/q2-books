# Books technical reference

## Architecture and design constraints

Books is a source-level CrossPoint EPUB/TXT/Markdown/HTML/MOBI/PRC port, not Q2 Pod's stock flat-text EPUB reader. The independent Linux process uses the firmware only for launch, input/display handoff, system preferences and power lifecycle. Q2 has 128 MB physical RAM shared with Linux and audio; avoid treating this as the application's available heap. Prioritize EPUB fidelity, multilingual support, responsiveness, then bounded resource usage. No ESP32 firmware, Arduino runtime, browser engine or background power service is shipped.

| Layer | Source / responsibility |
| --- | --- |
| Application | `crosspoint-core/reader/books_reader.cpp`: Reader, CardShelf, event loop and menus |
| EPUB | `crosspoint-core/lib/Epub/`: OPF/container, spine, CSS, ChapterHtmlSlimParser, ParsedText, Section, Page and disk-backed metadata/page caches |
| Markdown | `reader/MarkdownPackage.cpp`: CommonMark conversion to a cached EPUB |
| MOBI/PRC | `reader/MobiDecode.hpp`, `MobiArtwork.hpp`, `MobiPackage.hpp`: bounded legacy decoder, basic text-only XHTML, atomic stored EPUB cache |
| HTML | `reader/HtmlPackage.cpp`: bounded static HTML conversion to a cached EPUB |
| TXT | `lib/Txt/` and `reader/TxtPackage.hpp`: conversion through existing layout pipeline |
| Archive | `lib/ZipFile/`: named resources and streamed decompression |
| Typography | EpdFont/EpdFontFamily, GfxRenderer, ScriptFonts, Typography, EmbeddedBookFont |
| Library | ShelfLibrary, ShelfIndexer, ShelfBookInfo, ShelfCollections, ShelfReadingStatus, ShelfHistory, ShelfSeries, ShelfSearch, ShelfSort |
| Connected | ConnectedHttp, ConnectedConfig, OpdsAuth, OpdsCatalog, KoreaderSync, BookReceiver, ReadingList, FontPacks |
| Q2 | `platform/q2/`: Linux adapters, input translation and display presentation |

Paths in this table are relative to `crosspoint-core/` unless fully specified. The original CrossPoint source and licenses are retained; Q2-specific adapters and reader shell replace ESP32 hardware dependencies.

## Rendering and languages

EPUB container and OPF metadata identify the ordered spine. XHTML/CSS chapter parsing feeds CrossPoint text layout, font metrics, bidi/shaping and page cache; images and page artwork use bounded decoding. The logical landscape UI is 375 × 320; the physical framebuffer is 320 × 375. Native rotation maps logical (x,y) to physical (319-y,x). The reader paints during its ownership interval and yields to firmware on exit.

The default extended Noto Sans supports Latin and Vietnamese, with optional script/font packs on SD. Installed families offer 8–14 pt where available. Unicode NFC, CJK line breaking, Arabic/Hebrew bidi and script shaping are supported by the existing engine; coverage and shaping fidelity depend on installed fonts and the underlying implementation. Publisher TTF/OTF support is limited to a supported body-family CSS declaration, 1 MiB per font and 2 MiB aggregate source budget, four styles and 24 cached glyphs per style. WOFF, obfuscated/restricted fonts and unsupported declarations fall back. The separate v1.13 optimization is not merged.

Hyphenation uses book language and inline lang/xml:lang independently of UI locale. Eleven licensed static Liang patterns cover en/fr/de/es/it/pt/sv/fi/pl/ru/uk; no heap-loaded dictionary corpus. User Off and heading suppression disable automatic patterns; unsupported languages retain ordinary wrapping and explicit break opportunities. Layout cache versions protect changed pagination.

## Library and reader behavior

The SD shelf supports Cover Flow/Grid/List, folder and title sorting, alphabetical jumps, search, metadata details, collections, favorites and reading status. Membership storage is separate from ebook files. Reading status combines history/progress and manual overrides without deleting positions. The recent carousel reuses bounded history (20 entries) and cached color covers; selection does not update history until successful open.

Series uses Calibre and EPUB3 collection metadata; normalized names group volumes, numeric order includes fractions and unnumbered books follow numbered books. Existing versioned metadata cache is invalidated on source identity changes. Compact series references occupy eight bytes each excluding container/name overhead. Indexing is incremental on idle ticks; series scans skip already indexed entries and do not decode covers. Normal library operations should not load book chapters solely to browse metadata.

Reading includes resume, bookmarks, highlights, clippings, dictionary lookup, links, footnotes, page/percentage/chapter navigation and typography. EPUB in-book search streams chapter XML in 4 KiB chunks and stores up to 256 matches per batch. Results can jump to text offsets, highlight and restore the original position. TXT, Markdown, and HTML search use the same cached EPUB package and source-coordinate mapping. T9 entry is ASCII; selected text permits non-Latin queries. Search previews do not persist reading progress until explicitly accepted. Oversized or corrupt chapters can be skipped.

## Markdown

Place UTF-8 `.md` files under `Books/`. Books uses the filename as the library title and keeps
reading state with the original file. Markdown renders through the normal CrossPoint reader.
Headings populate the table of contents. Paragraphs, lists, emphasis, inline and fenced code,
blockquotes and same-document heading links are supported. Other link destinations retain their
label as text. Relative PNG and JPEG images can be read beside or below the document, with
32 images, 512 KiB per image and 2 MiB total. Missing or rejected images display their alt text.

Conversion accepts up to 1 MiB of source and replaces malformed UTF-8. Large documents are
split at block boundaries. An individual block that exceeds the 256 KiB generated chapter limit prevents the book from opening. Raw HTML is escaped as text. Remote resources,
paths outside the document directory, and symbolic links are excluded. GFM tables, task lists,
footnote extensions and front matter metadata are outside the current format support.

The parser is [MD4C 0.5.3](https://github.com/mity/md4c/tree/release-0.5.3),
vendored under `lib/md4c/`. Its MIT notice is in `licenses/MD4C.md` and in the release ZIP.

## Local HTML

Place `.html` or `.htm` files under `Books/`. Common static text, headings, lists,
tables, code, links to anchors in the same document, and local PNG/JPEG artwork
render through the CrossPoint reader. The source file owns reading state.
The converter repairs common omitted closing tags, reads UTF-8 and BOM-marked
UTF-16, and interprets malformed UTF-8 bytes as Windows-1252. An HTML title
supplies the book title with the filename as fallback.

Inline styles and embedded stylesheets support the reader's basic text and
layout properties. Scripts, forms' interactive controls, frames, external links
and stylesheets, and remote media are excluded. Relative images must be beside
or below the document with no symlinks or parent traversal. Missing images
show their alt text. The converter accepts up to 1 MiB of source, 256 KiB
of markup per balanced chapter, and 32 images of up to 512 KiB each and 2 MiB
total. Complex layouts and deeply nested or very large single sections may
exceed these limits.

## Storage, lifecycle and networking

Install at SD root: `.books/q2app`, `.books/q2-books` launcher, `.books/books-engine` MIPS executable, `.books/fonts/` and `Books/` content. Reading settings, bookmarks, highlights, history, caches and other state live under `.books`. Legacy `.crosspod` state is migrated on first start. Avoid deleting `.books` when updating. Versioned state formats and source identity checks protect against stale data; changed reading position is periodically checkpointed, flushed on clean exit/signals, and sudden power loss can lose the last unflushed change. Q2 Pod controls shutdown, sleep and wake.

Q2 input arrives as Unix datagrams (wheel, key down/up and touch down/move/up), translated to logical actions. Respect firmware wheel sensitivity, theme and UI language with safe fallbacks. Firmware integration may require newer Library row support; do not replace firmware or system libraries.

OPDS catalogs and book downloads use HTTPS with certificate verification and a bundled CA store. KOReader synchronization is position-only. Highlights go through Kavita's Annotation API (`KavitaHighlights.hpp`) with the key in the sync URL, sent as `x-api-key`; a 401 is retried with a token from `/api/Plugin/authenticate`, for Kavita versions that do not take the key itself. The book is found by title, file name or author, then confirmed by KOReader hash in `/api/Series/volumes`. `ChapterText.hpp` maps visible-text offsets to the block XPath and exact text Kavita looks for, and back. Sync adds on both sides and deletes on neither; `<position>.kavita` lists what was exchanged. Answers are limited to 2 MiB and one chapter is held in memory at a time. Optional font downloads are streamed and checksum verified. Keep networking user-driven and avoid background services.

The Q2 Pod user guide is cached in the app folder with a stamp of its size, the installed firmware and the server's ETag. While the firmware is the one it was last checked on, the guide opens without the network. After a firmware change it is checked by ETag and downloaded only if it differs; offline, or while Smart Wi-Fi has the radio off (a full-screen app has no way to wake it), the last download opens at once and the check stays due. The firmware version is read from the `Q2Pod/<version>` User-Agent in `/release/bin/demo`, as Q2 Pod exports none; if it can't be read, every open checks by ETag.

`BookReceiver` is an HTTP server on port 8890, and on 8888 while Q2 Pod's page does not have it (the add-on's manifest allows only 8888), that lives exactly as long as the Receive books screen. It answers as Q2 Pod's transfer page does (`/list`, `/download`, `/upload`), because Koona Books' Shanling Q2 add-on speaks that protocol. One thread serves one connection at a time. Paths are limited to the card's Books folder, opened by descriptor without following links; hidden names and non-book files are refused. A request must name the Q2 by numeric address and an upload must carry the page's own Referer. Uploads stream to a temporary file that is checked, fsynced and renamed. While the screen is in use Books touches `/tmp/q2-addon.seen`, so Q2 Pod does not end it as idle. Q2 Pod reads `wifi_hold` only for launcher apps, so a full-screen app cannot keep Smart Wi-Fi from turning the radio off.

A sync position that is not an XPath is a share of the book and is opened by percentage; the last page uploads as 1.0. OPDS sends Basic first and answers a Digest challenge.

## Memory and performance policy

- Reuse CrossPoint streaming ZIP/XML and disk-backed metadata/page caches; bound decoded images, text buffers, search results and glyph caches.
- Keep only selected/needed fonts and bounded artwork caches resident; use idle indexing/prefetch and repaint on changes, not continuously.
- Page glyphs come from a bounded cache per font in use (`SdCardFont::OVERFLOW_CAPACITY`, 1,024 glyphs), filled one glyph at a time from the card. CrossPoint's own page prewarm is not used: it swaps the font data smooth text is keyed on, and adds kerning the layout did not measure.
- `books-reader --page-hash BOOK [PAGES]` prints a fingerprint of every page as shown. Compare two builds with it before and after a rendering change.
- Smooth text: `renderSmoothPage` leaves out glyphs FreeType will draw (`GlyphHookMode::Skip`), then draws them once. The grey passes run only for pages with images or text that stays CrossPoint's. `BOOKS_HASH_COMPARE=1 books-reader --page-hash BOOK` checks each page against the original five-pass drawing, and `--bench-draw BOOK [PAGES]` times both.
- Cover Flow settings (`FlowLook.hpp`, `cover-flow.conf`) are steps, not free values, so every combination stays inside the cover band; drawing, hit testing and the preview take the same `FlowLook`.
- Avoid full-library reparsing, persistent duplicate metadata, unbounded collections and unnecessary SD writes.
- Profile with `.books/profile-session` marker and inspect `.books/startup.log` after clean exit for elapsed time, CPU, peak RSS, block I/O, context switches and page draw times (median, 95th percentile, longest). Block counts are not SD bytes. Measure battery separately and compare matched brightness/audio settings.

These are design constraints and source limits, not measured whole-process RAM or battery results.

## Validation and release

Host GCC/Clang CTest, Q2 MIPS32r2 O32 FP64 hard-float NaN-2008/ABS-2008 build, ELF checks, QEMU regressions and ZIP/checksum gates precede publication. Physical-device validation remains required for a stable designation: firmware revision, SD, wheel/touch, screen rotation, suspend/forced exit, resume anchors, TLS, font switching, large-library latency, RAM/CPU/battery and storage failures. See [roadmap](ROADMAP.md) for unfinished tests and [build guide](releasing.md) for commands.

## Known limitations

MOBI/PRC import supports DRM-free PalmDOC, MOBI 6, hybrid and KF8-only books with uncompressed, PalmDOC or HUFF/CDIC text; hybrids are read from their MOBI 6 part. DRM is not supported. Publisher CSS/font support is bounded; complex scripts and regional Han forms depend on font coverage. Full fidelity, hardware suspend and battery/long-session memory have not been comprehensively measured. Q2 Pod's App Store/name integration may still require upstream changes. No claim of complete Unicode grapheme segmentation.

## Attribution

CrossPoint Reader (MIT, with separately licensed dependencies/fonts), Q2 Pod firmware integration, and existing third-party notices in `crosspoint-core/licenses/`. Preserve original notices and audit dependencies/font licenses before distribution.


## Reading statistics, streaks and goals

From **Home → Options**, scroll to the second page or tap its page indicator.
**Reading statistics** shows today, the last seven local calendar days, the
seven-day daily average, and per-book lifetime totals. **Streaks and goals**
shows today's minute and page targets and both streaks. Select a goal with
Centre or tap its row to cycle through the available targets, including Off.

- Active time counts only while the book page is shown and user input occurred
  within the last two minutes. Books pauses counting for overlays, screen off
  and suspend, and discards intervals interrupted by a clock jump. Screen and
  power state come from Q2 Pod's `/mnt/data/q2-state` on firmware that exposes
  it. On older firmware the inactivity and elapsed-time checks still apply.
- A page earns credit after at least two active seconds when turned forward.
  The last page also earns credit when leaving the book with Back and marks the
  book finished once. Previously credited text ranges do not count again after
  a backward turn, restart, or repagination. For pages without usable source
  offsets, Books credits page numbers in the first layout used for that
  chapter. Past reading positions and manual status edits do not add history.
- A local day qualifies after one active minute or one credited page. If
  today has yet to qualify, the current streak reports the run ending
  yesterday. History keeps the device's local date at the time of reading. Changing goals changes today's progress display without rewriting
  past activity or streaks.
- Versioned files `reading-statistics` and `reading-goals` stay in `.books`.
  An atomic replacement keeps the previous checkpoint if a write is
  interrupted. Statistics checkpoint once per minute while dirty and on clean
  exit. The reader never sends statistics or goal data over the network.

## Rewritten MOBI/PRC import

The importer is deliberately basic: one pass over the decoded text keeps paragraphs, headings, bold/italic/underline and line breaks, handles UTF-8 and CP1252 plus HTML4 named/numeric entities, and tolerates malformed legacy attributes. It starts a chapter at `mbp:pagebreak` and at h1–h3 headings (and roughly every 48 KiB), and the TOC lists only named chapters (numbered parts when a book has none), so chapter jumps stay short. Books without heading tags take names and starts from their own contents page: the one `<guide>` declares, or else a dense run of at least three ascending forward `filepos` links within the first 256 KiB. KF8-only text is read up to the end of its first FDST flow and starts a chapter at each XHTML body. HUFF/CDIC dictionaries (at most 4 MiB, typically far less) stay in RAM only while decoding, and nested phrases are expanded once per book within a 1 MiB limit. The declared text length is not trusted; the text records are, up to 32 MiB. Inline images, `filepos` links and alignment are dropped; body images fall back to their alt text. The shelf cover thumbnail is read directly from the MOBI's cover record by `ShelfIndexer`, not from the cache. Each finished chapter is written straight to the stored-ZIP cache on SD, so only one converted chapter is held in RAM beside the decoded text. The cache is published by atomic rename under the `mobi-r5` source-identity namespace; a book's `mobi-r4` archive is deleted when its replacement is ready. The original source path remains the reading-state identity, but saved positions inside MOBI books may shift because chapters split differently.

Limits: 8 MiB decoded source text, 24 MiB sanitized markup, 2,048 chapters, 128 referenced image records, 1 MiB per input image, 12 MiB total normalized artwork, 1 megapixel GIF frame. Advanced legacy CSS, exact native TOC index reconstruction and full-format fidelity are not implemented. DRM and unsupported compression are rejected, not bypassed. The two privately supplied test files are not included in GitHub; the public regression suite uses synthetic fixtures reproducing the relevant markup, record, entity, link and GIF patterns. Local host imports of both actual files generated CRC-valid EPUBs with XML-valid chapters, no broken fragment references and valid images. Full CrossPoint and physical-device tests are separate acceptance gates.
