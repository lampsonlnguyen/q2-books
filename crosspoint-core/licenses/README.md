# License audit

What a Books release contains, where it comes from, and where its notice is.
`tools/build_q2_github.sh` collects these texts into `.books/LICENSES.txt` in
the release ZIP and fails if one is missing. Last checked for v2.2.1.

| Part | How it is used | License | Notice |
| --- | --- | --- | --- |
| Books' own reader, Q2 port and build | compiled | GPL-3.0 for the project; files marked MIT keep that | `LICENSE`, file headers |
| CrossPoint Reader engine | compiled | MIT | `LICENSE-CROSSPOINT` |
| Code CrossPoint borrowed (MiniBidi, OpenType tables from HarfBuzz and others) | compiled | per section | `LICENSE-BORROWED-CODE` |
| FreeInk display and memory interfaces | compiled | MIT | `LICENSE-FREEINK` |
| Hyphenation patterns, 11 languages | compiled | per language, some LPPL 1.3c | `licenses/hyphenation.txt`, `licenses/LPPL-1.3c.txt` |
| MD4C 0.5.3 | compiled | MIT | `licenses/MD4C.md` |
| zlib 1.3.1 | linked statically | zlib | its `LICENSE`, at build |
| Expat 2.6.4 | linked statically | MIT | its `COPYING`, at build |
| libjpeg-turbo 3.0.4 | linked statically | IJG and BSD 3-clause | its `LICENSE.md` and `README.ijg`, at build |
| FreeType 2.13.3 | linked statically | FreeType License (chosen over GPL-2.0) | its `docs/FTL.TXT`, at build |
| Noto Sans | shipped as `.cpfont` and `.ttf` | OFL 1.1 | `NotoSans-OFL.txt`, `fonts/CrossPoint-font-licenses.txt` |
| Optional fonts (Font Store) | downloaded by the user | OFL 1.1 unless listed otherwise | in each pack of q2-books-fonts |
| Mozilla root certificates | shipped as `ca-bundle.pem` | MPL 2.0 | `.books/LICENSES.txt` |
| libcurl, glibc, libstdc++ | the Q2 firmware's own, not shipped | — | — |

Portions of this software are copyright The FreeType Project
(www.freetype.org). This software is based in part on the work of the
Independent JPEG Group.
