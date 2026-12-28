# Compatibility and test report

For v2.2.1. Three kinds of evidence are kept apart here: automated tests, runs
of the real Q2 program under emulation, and use on a physical Q2.

## Supported

| | |
| --- | --- |
| Device | Shanling Q2 (Ingenic X2000, 128 MB RAM) with Q2 Pod |
| Q2 Pod | Library row from the versions that support `row=library`; earlier ones list Books under Games. Built against 1.8.0's system libraries |
| Kavita | OPDS and progress sync; highlight sync needs 0.8.8 or newer |

## Automated, for every release

- The host test suite with GCC and Clang.
- The Q2 build for MIPS32r2 with the Q2's floating-point ABI, checked at ELF
  level, and its regressions under QEMU with the firmware's own libraries.
- Contents and checksum of the ZIP.

## Done once for v2.2.1, on the host

| Test | Result |
| --- | --- |
| The test suite under AddressSanitizer and UndefinedBehaviorSanitizer | no errors |
| Random wheel, button and touch input to the whole app, sanitized: 316 sessions, 70,000 events, four themes, five languages | no crash, hang or leak; the slowest exit took 0.21 s |
| 1.4 million damaged MOBI/PRC files | no crash; the slowest took 7 ms |
| Every page of 17 full-length books against upstream CrossPoint | [explained page by page](upstream-comparison.md) |
| Highlight sync against a stand-in server written from Kavita 0.9.2's source | passes; **not yet tried on a real Kavita server** |
| A shelf of 4,000 books | ready in 15 ms, 15 MB of memory (on a PC, not on an SD card in a Q2) |

This work also found that Books v2.1.2 to v2.2.0 never got past its start with a
Q2 Pod card theme that sets its own colors. It is fixed in v2.2.1, and every
release now opens such a theme in the Q2 program before it is published.

## On a physical Q2

Books 1.0 was used on a Q2 in November 2026 and looked right. These numbers
have never been measured on the device, and are not claimed:

- page-turn time, chapter layout memory, battery drain, and heat
- a 4,000-book shelf from a real SD card
- suspend, sudden power loss, and full, read-only or removed cards
- MOBI/PRC import time for large books
- reading `.ttf`/`.otf` fonts directly

### How to measure

1. Create an empty file `.books/profile-session` on the card.
2. Open Books, read for as long as you like, and leave with Return.
3. Read `.books/startup.log`: `Books session` gives time, CPU and peak memory,
   and `Books pages drawn` the median, 95th percentile and longest time to draw
   a new page.
4. Turn **Smooth text** off and repeat with the same book to compare.

With a shell on the Q2, this times the same pages with smooth text, the old way,
and plain, and leaves your settings alone:

```sh
/mnt/mmc/.books/books-engine --bench-draw /mnt/mmc/Books/YourBook.epub 40
```

Please add the result to an issue with the Q2 Pod version, the Books version,
the SD card's make and size, and the book.
