# Third-party components

Whatagram (formerly Telezap) is GPL-3.0-or-later (see `LICENSE`). Components it includes or links:

| Component | Where | License | How used |
|---|---|---|---|
| desktop-app lib_ui, lib_base, lib_rpl, lib_crl, lib_qr, codegen, cmake_helpers | `third_party/*`, `cmake/` (git submodules, pinned to tdesktop `1fdd0ea`'s commits) | GPL-3.0-or-later with OpenSSL exception (desktop-app/legal) | Linked |
| Telegram Desktop icons | `third_party/Resources/icons` | GPL-3.0-or-later with OpenSSL exception | Copied (see `third_party/Resources/PROVENANCE.md`) |
| GSL | `third_party/GSL` | MIT | Header-only |
| range-v3 | `third_party/range-v3` | BSL-1.0 | Header-only |
| tl-expected | `third_party/expected` | CC0-1.0 | Header-only |
| xxHash | `third_party/xxHash` | BSD-2-Clause | Header-only |
| QR-Code-generator | `third_party/QR` | MIT | Compiled into lib_qr |
| Open Sans, Vazirmatn (inside lib_ui) | `third_party/lib_ui/fonts` | OFL-1.1 | Bundled fonts |
| Qt 6 (incl. Qt Multimedia) | system (shared DLLs) | LGPL-3.0 / GPL | Dynamically linked |
| FFmpeg (avcodec, avformat, avutil; Qt Multimedia's FFmpeg backend) | deployed DLLs from the Qt package | LGPL-2.1-or-later | Dynamically linked (voice/video playback) |
| OpenSSL, zlib, libjpeg-turbo, lz4 | vcpkg (`vcpkg.json`) | Apache-2.0, Zlib, IJG/BSD-3-Clause, BSD-2-Clause | Statically linked |
| whatsapp-rust (+ wacore, waproto, …) | Cargo (git, pinned) | MIT (wacore-libsignal: MIT AND BSD-3-Clause) | Statically linked |
| SQLCipher (via rusqlite/libsqlite3-sys) | Cargo | BSD-3-Clause | Statically linked |
| cxx | Cargo | MIT OR Apache-2.0 | Statically linked |
| Corrosion | CMake FetchContent | MIT | Build tool |
| OpenH264 (via the openh264 crate, built from source) | Cargo | BSD-2-Clause | Statically linked (video calls) |
| cpal, ringbuf | Cargo | Apache-2.0 / MIT | Statically linked (call audio) |
| Opus, Ogg | vcpkg | BSD-3-Clause | Statically linked (voice messages) |
| Telegram Desktop's new-message sound and night theme colors | `third_party/Resources` | GPL-3.0-or-later | Bundled (see `PROVENANCE.md`) |
| Pidgin's message and alert sounds | `third_party/Resources/sounds` | GPL (as Pidgin distributes them) | Bundled data files (see `PROVENANCE.md`) |

ZapFast (https://github.com/crmne/zapfast, MIT) and zapfastX
(https://github.com/Goodly58/zapfastX, MIT) are design references: Whatagram
re-implements several of their features (scheduled messages, ghost mode,
screen privacy, kept deletions, edit history, media cleanup, and others) in
its own code. No ZapFast code is copied; were any to be, the file would carry
ZapFast's MIT notice and an origin comment.

The call audio capture and playback (`core/tz-core/src/calls.rs`) is adapted
from whatsapp-rust's MIT-licensed `voip-cli` example.

The country-specific ringback table and synthesized call-tone generator in
`app/SourceFiles/window/sound.cpp` are adapted from whatSnap's MIT-licensed
frontend (`https://github.com/aryanchoudharypro/whatSnap`, commit
`2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e`, `src/audio/ringback.rs`).
The `.ogg` sound files under `whatSnap/sounds/` are not bundled because their
redistribution rights could not be established under `whatSnap`'s `LICENSE` or
`THIRD-PARTY-NOTICES.md` (see `third_party/Resources/PROVENANCE.md`).
