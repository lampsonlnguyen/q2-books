# Outstanding work

The README is the canonical 2.x roadmap. The full outstanding checklist is mirrored here for reference. Existing features are documented in [technical reference](TECHNICAL.md).

## Development roadmap — 2.x

The 1.x series establishes the core Books experience. Starting with **v2.0.0**, new releases focus on optional enhancements, additional formats, refinement and compatibility rather than rebuilding the reader. Preserve the existing reading engine, user data, UI, responsive controls and low memory/CPU usage on the Q2's 128 MB of shared RAM.

Section numbers are planning targets from before the work; the finished items shipped in v2.2.1. All unchecked items are outstanding, and most need a physical Q2, a real server or a native speaker. Hardware validation remains distinct from feature completion; a mature core does not imply that every physical-device test has passed.

### v2.0.0 — Cover Flow customization

Done in v2.2.1: **Options → Cover Flow settings**.

- [x] 2.0-M1 — Bounded settings for cover size, spacing, reflections and animation speed; the defaults are the original geometry, pixel for pixel.
- [x] 2.0-M2 — Themed wheel and touch controls, a live preview and a reset row.
- [x] 2.0-M3 — Atomic saving; out-of-range values are clamped; drawing, hit testing and cover loading share one geometry.
- [x] 2.0-M4 — Every combination tested for staying inside the cover band and for hit testing; checked in all four themes, light and dark. No work while idle. Rendering cost on a physical Q2 is part of the hardware checks below.

