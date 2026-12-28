# Books for the Shanling Q2: user manual

Books is an ebook reader app for Q2 Pod. It opens from **Library → Books**.

## Install and update

- **App Store:** Q2 Pod → App Store → Books.
- **By hand:** download `books-q2-v….zip` from
  https://github.com/lampsonlnguyen/q2-books/releases and extract it at the
  root of the microSD card, so that the card has a `.books` folder (hidden on
  most computers). Do not flash it as firmware.
- **Updating:** extract over the old version, or update in the App Store. Keep
  `.books`: it holds your reading positions, bookmarks, highlights, settings
  and fonts.

Put books in the `Books` folder at the root of the card. Folders inside it are
fine.

| Format | Notes |
| --- | --- |
| EPUB | The full reader: styles, images, tables, footnotes, publisher fonts |
| TXT | Up to 32 MB |
| Markdown (`.md`), HTML (`.html`, `.htm`) | Up to 1 MiB, with local images |
| MOBI, PRC | Without DRM. Text, chapters and the cover; no pictures inside the book |

## Controls

| | In a book | In menus |
| --- | --- | --- |
| Wheel | Turn pages | Move |
| Centre | Reading settings | Open or change |
| Return | Back to the shelf | Back |
| Tap | Left or right half turns the page, the top opens Reading settings, a link follows it | Choose |
| Hold or drag on text | Select words: highlight, define, find | |

Holding Return closes the app, as in every Q2 Pod app. Play/Pause, Next and
Previous keep controlling your music.

## Home and the shelf

- **Continue reading** opens the last book where you left it. Turn the wheel up
  from there for the carousel of recent books.
- **Browse files** shows the shelf. *Search* finds a title, *A-Z* jumps to a
  letter, and *Library* has favorites, collections, series, reading status and
  the reading list for Koona Books. Hold Centre on a book for its details.
- **Options → Sort** and **Browse Style** (Cover Flow, List, Grid).
- **Options → Cover Flow settings:** cover size, spacing, reflections and
  animation speed. The covers above change as you choose; *Reset to defaults*
  is the last row.
- **Options → Reading statistics**, and **Streaks and goals**.

## While reading

The foot of the page shows your place in the chapter, the time left in it, and
how much of the book you have read. **The time left** follows your own pace, so
it appears once Books has counted five pages of yours, and it settles as you
read on.

Reading settings (Centre), in order: font and size, line spacing, margins,
alignment, hyphenation, Book CSS (the book's own styles), night mode, bookmarks,
chapters, links, text selection, sync, Focus read, Auto turn, Go to %,
dictionaries, Export notes, Find in book, Book fonts, and:

- **Page warmth:** cool to warm paper, in light mode.
- **Smooth text:** soft letter edges. Turning it off gives crisper, plain
  letters.
- **Time left:** shows or hides the time in the footer.
- **Sync highlights:** see below.

More fonts: **Options → Font Store**. Chinese, Japanese, Korean, Indic, Arabic
and Hebrew books need the matching pack. StarDict dictionaries go in
`.books/dictionaries`.

## Books over Wi-Fi

**Options → Online**

- **OPDS catalogs** (Kavita, Calibre-Web and others): *Add OPDS server*.
- **Receive books** from a computer or phone on the same network, or from
  Koona Books. Anyone on that network can send while the screen is open.
- **Progress sync:** a KOReader sync server. With Kavita, the server URL is
  `https://your-server/api/koreader/YOUR_AUTH_KEY` (Kavita: User settings →
  3rd Party Clients). *Sync: upload* and *Sync: download* in Reading settings
  then exchange your place in the book.

### Highlights with Kavita

With progress sync set up for a Kavita server (0.8.8 or newer), **Reading
settings → Sync highlights** exchanges the open book's highlights.

- The book must be the same file on both sides. Copies downloaded from Kavita
  on the Q2 are.
- Sync only adds. A highlight you remove on one side stays on the other, and
  does not come back where you removed it.
- Only your own highlights are exchanged. Notes written on one in Kavita stay
  in Kavita.
- EPUB only, up to 128 highlights a book.

## Troubleshooting

| Problem | What to do |
| --- | --- |
| Books is not in the Library | The card needs `.books/q2app`, `.books/q2-books` and `.books/books-engine` at its root, not inside another folder. On older firmware look under Games |
| It closes at once, or does not start | Read `.books/startup.log` on the card (and `startup.previous.log`, the run before) |
| A book is missing | It must be in `Books`, in a format above. A `.prc` that is not an ebook is left out |
| "DRM-protected MOBI/PRC" | Books cannot open protected books, and will not remove protection |
| Boxes instead of letters | Install the script's font: Options → Font Store |
| Menus partly in English | That text has no translation yet, or the Q2's font lacks a letter of it |
| The place is lost after replacing a book | A place belongs to one exact file. The new copy starts at the beginning |
| "HTTPS certificate not trusted" | Set the Q2's date and time first. A home server with its own certificate needs a trusted one |
| "Wi-Fi is off" | Turn Wi-Fi on in Quick Settings. Smart Wi-Fi turns it off after a few minutes, and an app cannot turn it on |
| "Kavita does not have this file" | The two copies differ, or Kavita has not hashed it: run a forced scan of the series in Kavita |
| "Kavita refused the key" | Check the auth key in Options → Online → Progress sync |
| Pages turn by themselves | Auto turn is on. Past two minutes without input Q2 Pod also needs Smart Awake |

**Reporting a problem:** open an issue at
https://github.com/lampsonlnguyen/q2-books/issues with your Q2 Pod version, the
Books version (Reading settings → About), what you did, and `startup.log`. The
log holds no passwords, but it names your books. Never post `connected.conf`:
it holds your keys.

**Starting over:** rename `.books/reading-settings.conf`, `cover-flow.conf` or
`library-view.conf` to reset those settings alone. Deleting `.books` removes
every position, bookmark and highlight.

Books is free software; every license is in `.books/LICENSES.txt`.
