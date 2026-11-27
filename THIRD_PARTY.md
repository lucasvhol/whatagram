# Third-party components

Telezap is GPL-3.0-or-later (see `LICENSE`). Components it includes or links:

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

ZapFast (https://github.com/crmne/zapfast, MIT) is used as a design reference. No
ZapFast code has been copied yet. When it is, the file will carry ZapFast's MIT
notice and an origin comment.
