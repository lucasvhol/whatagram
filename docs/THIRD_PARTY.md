# Third-party licenses and attribution

Whatagram (formerly Telezap) is GPL-3.0-or-later (see `LICENSE`). Components it includes or links:

| Component | Where | License | How used |
|---|---|---|---|
| desktop-app lib_ui, lib_base, lib_rpl, lib_crl, lib_qr, codegen, cmake_helpers | `third_party/*`, `cmake/` (git submodules, pinned to tdesktop `1fdd0ea`'s commits) | GPL-3.0-or-later with OpenSSL exception (desktop-app/legal) | Linked |
| Telegram Desktop icons | `third_party/Resources/icons` | GPL-3.0-or-later with OpenSSL exception | Copied (see [resource provenance](#resource-provenance)) |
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
| Telegram Desktop's new-message sound and night theme colors | `third_party/Resources` | GPL-3.0-or-later | Bundled (see [resource provenance](#resource-provenance)) |
| Pidgin's message and alert sounds | `third_party/Resources/sounds` | GPL (as Pidgin distributes them) | Bundled data files (see [resource provenance](#resource-provenance)) |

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
Redistribution rights for the `.ogg` sound files audited under `whatSnap/sounds/` could not be established from its license or third-party notices. See [resource provenance](#resource-provenance) for the audit and the current source-tree qualification.

## Resource provenance

The following paths are relative to `third_party/Resources/` unless otherwise specified.

`icons/` is copied from Telegram Desktop's `Telegram/Resources/icons` at commit
`1fdd0ea143accc8b5d917e95144cfc5f73e06395`
(https://github.com/telegramdesktop/tdesktop). It is licensed GPL-3.0-or-later
with the OpenSSL exception (see tdesktop's `LEGAL`).

`desktop-app/lib_ui` style files reference these icons through
`${submodules_loc}/Resources`, so lib_ui cannot build without them.

Excluded: files whose names contain `logo` or `telegram`, so that no Telegram
brand marks ship. Emoji images (`Telegram/Resources/emoji`) are not copied
until their redistribution terms are verified.

`themes/night.tdesktop-theme-colors` is `colors.tdesktop-theme` extracted from Telegram
Desktop's `Telegram/Resources/night.tdesktop-theme` (a zip) at the same commit, same
license. The theme's background image is not copied.

`sounds/msg_incoming.mp3` is Telegram Desktop's default new-message sound,
`Telegram/Resources/sounds/msg_incoming.mp3` at the same commit, same license.

`sounds/pidgin_receive.wav` and `sounds/pidgin_alert.wav` are Pidgin's
message and alert sounds (`share/sounds/receive.wav` and `alert.wav` in the
Pidgin 2.14.14 source release, <https://pidgin.im>), unmodified. Pidgin
distributes them under the GNU General Public License (version 2, as
ZapFast records it); they are separate data files Telezap plays.
They were taken from ZapFast's `assets/sounds/`, which copies them from that
release unmodified.

### whatSnap sound asset audit

Audited `https://github.com/aryanchoudharypro/whatSnap` at commit
`2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e`:
- Its `LICENSE` covers only `whatSnap.exe` (MIT) and `backend.exe` (GPLv3), and
  `THIRD-PARTY-NOTICES.md` records no third-party license grant for the 18
  `.ogg` files in `whatSnap/sounds/` (`alert_01.ogg`..`alert_10.ogg`,
  `message_background.ogg`, `message_current.ogg`, `message_sent.ogg`,
  `voicemsg_send.ogg`, `voice_seq_next.ogg`, `voice_seq_end.ogg`,
  `ringtone_incoming_call.ogg`, `whatsapp_windows_hangup_01_705kbps.ogg`), whose
  commit history identifies them as extracted from WhatsApp for Windows / Web.
- The earlier audit excluded these assets from `third_party/Resources/sounds/` and documented clean-room synthesized presets and user-selected local audio (`.ogg`, `.wav`, `.mp3`, `.m4a`, `.flac`) via `window/sound.cpp`.
- The v1.3.0 source tree additionally contains two `.ogg` files under `sounds/whatsapp/` (message and incoming call) referenced by `app/CMakeLists.txt`. Their independent origin and redistribution license are not established by this audit. Their presence is not evidence of permission to redistribute; provenance and licensing need separate verification before further distribution.
- `src/audio/ringback.rs` (MIT) is adapted in `app/SourceFiles/window/sound.cpp`
  for ITU/country dialing-code ringback, busy, call-waiting, reconnect, and
  synthesized poor-connection tones.
