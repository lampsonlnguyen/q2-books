# Books against upstream CrossPoint

`crosspoint-core/tools/compare_upstream.sh` builds one small program twice, on
Books' EPUB engine and on pristine CrossPoint (revision `9ac3475`, the one
`fetch-upstream.sh` pins), with the same platform code, font (Noto Sans 12) and
settings. It lays out every chapter, draws every page and compares the pages
pixel for pixel.

```sh
bash crosspoint-core/tools/fetch-upstream.sh
bash crosspoint-core/tools/compare_upstream.sh crosspoint-core/upstream build/core-host BOOK.epub...
COMPARE_HYPHENATION=1 bash crosspoint-core/tools/compare_upstream.sh …   # with hyphenation on
```

## Full-length books (v2.2.1)

Public-domain books from Standard Ebooks and the W3C EPUB 3 samples, zipped
from their sources. They are not in this repository.

| Book | Pages | Identical, hyphenation off | Identical, hyphenation on |
| --- | ---: | ---: | ---: |
| accessible_epub_3 | 900 | 798 (88.7%) | 834 of 881 (94.7%) |
| childrens-literature | 1,336 | 1,336 (all) | 1,326 of 1,326 (all) |
| crime-and-punishment | 4,583 | 4,582 (over 99.9%) | 4,499 of 4,504 (99.9%) |
| epub30-spec | 2,011 | 1,640 (81.6%) | 1,791 of 1,965 (91.1%) |
| georgia-cfi | 284 | 246 (86.6%) | 276 of 276 (all) |
| internallinks | 88 | 81 (92.0%) | 81 of 88 (92.0%) |
| israelsailing | 461 | 460 (99.8%) | 460 of 461 (99.8%) |
| jlreq-in-japanese | 3,120 | 2,911 (93.3%) | 2,922 of 3,121 (93.6%) |
| kusamakura-japanese-vertical-writing | 1,028 | 1,024 (99.6%) | 1,026 of 1,030 (99.6%) |
| linear-algebra | 4,829 | 4,818 (99.8%) | 4,716 of 4,719 (99.9%) |
| moby-dick | 4,800 | 4,800 (all) | 4,720 of 4,720 (all) |
| pride-and-prejudice | 2,857 | 2,856 (over 99.9%) | 2,800 of 2,801 (over 99.9%) |
| regime-anticancer-arabic | 224 | 222 (99.1%) | 222 of 224 (99.1%) |
| sous-le-vent | 32 | 32 (all) | 32 of 32 (all) |
| the-origin-of-species | 4,718 | 4,492 (95.2%) | 4,559 of 4,591 (99.3%) |
| ulysses | 7,110 | 5,339 (75.1%) | 6,090 of 6,963 (87.5%) |
| wasteland | 141 | 141 (all) | 123 of 138 (89.1%) |
| **Total** | 38,522 | 35,778 (92.9%) | 36,477 of 37,840 (96.4%) |

*Moby-Dick*, *The Waste Land* (without hyphenation), Children's Literature and
*Sous le vent* match on every page. The Japanese novel *Kusamakura* (with ruby)
matches on all but 4 of about 1,030 pages.

## Allowed differences

The first differing page of every book, in both runs, was looked at. Each is
Books doing more than upstream, on purpose, and a changed line break moves the
pages after it in that chapter:

| Difference | Why |
| --- | --- |
| A word wider than the line breaks with no added hyphen when hyphenation is off | Off means off. Upstream adds one, which turns `57,154` in a table into `57,-154` and changes web addresses. *Ulysses* and *The Origin of Species* differ mainly by this |
| With hyphenation on, a passage in another language uses its own rules | `suppo-sé`, not `sup-posé`, in a French quotation. Follows the book's `lang` attributes; a language without patterns, such as Latin, is not hyphenated |
| Bengali, Devanagari, Gurmukhi, Odia, Sinhala and Tamil text | Books shapes these scripts; the pinned upstream does not |
| Chapters with broken markup or HTML-only entities | Upstream fails the chapter; Books repairs it and shows the text |

Ruby and tables have no difference of their own. Images are left out of the
comparison: Books draws them in color.

The corpus has no full-length book in an Indic script yet. Those scripts are
covered by short fixtures (`make_multiscript_epub_fixture.py`).
