# Third-party licenses and attribution

Whatagram (formerly Telezap) is GPL-3.0-or-later (see `LICENSE`). Components it includes or links:

| Component | Where | License | How used |
|---|---|---|---|
| desktop-app lib_ui, lib_base, lib_rpl, lib_crl, lib_qr, codegen, cmake_helpers | `third_party/*`, `cmake/` (git submodules, pinned to tdesktop `1fdd0ea`'s commits) | GPL-3.0-or-later with OpenSSL exception (desktop-app/legal) | Linked |
| Telegram Desktop icons | `third_party/Resources/icons` | GPL-3.0-or-later with OpenSSL exception | Copied (see [resource provenance](#resource-provenance)) |
| Telegram Desktop particle effects (`Ui::Snowflakes`, `Ui::FireworksAnimation`, `Ui::DriftingParticles`) | `app/SourceFiles/ui/effects/` | GPL-3.0-or-later with OpenSSL exception | Copied (seasonal effects; each file notes its origin) |
| Telegram Android festive drawer icons | `app/Resources/icons/seasonal/` | GPL-2.0-or-later (used under GPL-3.0) | Copied and adapted (see [festive menu and Settings icons](#festive-menu-and-settings-icons)) |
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
| sonora (pure Rust port of WebRTC audio processing: AEC3, noise suppression) | Cargo | BSD-3-Clause (WebRTC: BSD-3-Clause, Copyright The WebRTC project authors) | Statically linked (call echo and noise cancellation) |
| Opus, Ogg | vcpkg | BSD-3-Clause | Statically linked (voice messages) |
| Telegram Desktop's sound pack and night theme colors | `app/Resources/sounds/telegram/`, `third_party/Resources/themes/` | GPL-3.0-or-later | Bundled (see [resource provenance](#resource-provenance)) |
| KDE Ocean sound samples and synthesized Whatagram tones | `app/Resources/sounds/whatagram-day/`, `app/Resources/sounds/whatagram-night/` | CC BY-SA 4.0 (KDE samples), GPL-3.0-or-later (Whatagram tones) | Bundled WAVs |
| Pidgin's message and alert sounds | `third_party/Resources/sounds` | GPL (as Pidgin distributes them) | Bundled data files (see [resource provenance](#resource-provenance)) |

ZapFast (https://github.com/crmne/zapfast, MIT), zapfastX
(https://github.com/Goodly58/zapfastX, MIT) and zapfast-plus
(https://github.com/lucasapolinarioo/zapfast-plus, MIT) are design references: Whatagram
re-implements several of their features (scheduled messages, ghost mode,
screen privacy, kept deletions, edit history, media cleanup, and others) in
its own code. Code adapted from ZapFast v0.22.0 carries ZapFast's MIT notice
(Copyright (c) 2026 Carmine Paolino) and an origin comment. So far that is:

- the Happy Eyeballs WebSocket transport (`core/tz-core/src/transport.rs`, from
  ZapFast's `src/transport.rs`, including its connection-race spin fix), which
  ships in the program and dials the protocol connection; and
- the synthetic history generator in the benchmarks (`core/tz-core/src/bench.rs`,
  from ZapFast's `src/backend/worker/write_batching.rs`), which is test-only and
  not part of the shipped program.

Behaviour adapted from the forks, re-implemented in Whatagram's own code:
deleted messages folded to one line (zapfastX patch 0023), kept deleted
statuses, per-chat read-receipt and typing overrides, and opt-in message
translation (zapfast-plus). The translation files (`app/SourceFiles/window/translation*.cpp`)
carry the MIT notice and an origin comment.

The older-history coordinator
(`core/tz-core/src/history.rs`) follows the design of ZapFast's
`src/backend/worker/prefetch.rs`. The deferred played receipts in the
archive (`deferred_own_played`) follow the idea of ZapFast's
`src/backend/worker/early_events.rs` (played receipts only), with no code
copied.

Community storage (`communities`, `community_groups` and the group-level
link facts in `group_info`) follows the semantics of ZapFast's
`src/archive.rs` `save_communities` and `set_group_community_meta`, and the
participating-metadata-then-overview order of its `refresh_communities`
(`src/backend/worker.rs`), with no code copied.

The media download ceiling (120 s plus the size at 128 KiB/s, in
`core/tz-core/src/account.rs`) takes its numbers from ZapFast's
`download_media`, with no code copied; the download pipeline itself is
Whatagram's own.

The call audio capture and playback (`core/tz-core/src/calls.rs`) is adapted
from whatsapp-rust's MIT-licensed `voip-cli` example.

The country-specific ringback table and synthesized call-tone generator in
`app/SourceFiles/window/sound.cpp` are adapted from whatSnap's MIT-licensed
frontend (`https://github.com/aryanchoudharypro/whatSnap`, commit
`2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e`, `src/audio/ringback.rs`).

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

`app/Resources/sounds/telegram/` contains WAV adaptations of Telegram Desktop's
message and call sounds (the "Classic" sound pack) from [`Telegram/Resources/sounds`](https://github.com/telegramdesktop/tdesktop/tree/1fdd0ea143accc8b5d917e95144cfc5f73e06395/Telegram/Resources/sounds),
under the same license.

The "Ocean" and "Ethereal" sound packs (`whatagram-day/` and `whatagram-night/`)
incorporate sounds from the [KDE Ocean sound theme](https://github.com/KDE/ocean-sound-theme),
© 2023 Guilherme Marçal Silva, adapted to WAV: `message-new-instant` (silence
trimmed, a little louder) is Ocean's message sound and `outcome-success` is
Ethereal's. The adapted KDE sounds are available
under [Creative Commons Attribution-ShareAlike 4.0](https://creativecommons.org/licenses/by-sa/4.0/).
These packs also include synthesized Whatagram call tones under GPL-3.0-or-later.

`sounds/pidgin_receive.wav` and `sounds/pidgin_alert.wav` are Pidgin's
message and alert sounds (`share/sounds/receive.wav` and `alert.wav` in the
Pidgin 2.14.14 source release, <https://pidgin.im>), unmodified. Pidgin
distributes them under the GNU General Public License (version 2, as
ZapFast records it); they are separate data files Whatagram plays.
They were taken from ZapFast's `assets/sounds/`, which copies them from that
release unmodified.

### Festive menu and Settings icons

`app/Resources/icons/seasonal/{christmas,valentine,halloween}/` holds the side
menu's festive icon packs, built by `tools/festive-menu-icons.py`. The source
is Telegram Android
([TelegramMessenger/Telegram-Android](https://github.com/TelegramMessenger/Telegram-Android)),
commit `9dcd88b8c12b2ef8eaa05ffe5f89e096a738d735` (Telegram Android 11.5.3),
`TMessagesProj/src/main/res/drawable-xxhdpi/`. Telegram Android is licensed
"GNU GPL v. 2 or later" (its `LICENSE` and source headers), which allows its
use under GPL-3.0-or-later. Copyright Nikolai Kudashov and the Telegram
Android authors. Which icon goes with which action follows that revision's
`org/telegram/ui/Adapters/DrawerLayoutAdapter.java`. The tinting follows
`Cells/DrawerActionCell.java` (one menu color, `PorterDuff.Mode.SRC_IN`).

Each icon ships as `name.png` (24 px), `name@2x.png` (48 px) and
`name@3x.png` (72 px). The glyphs are white, and the alpha channel holds the
shape.

Imported unchanged (the `@3x` file is the upstream file byte for byte, and
the 1x and 2x files are box-filtered from it):

| Pack | Files (upstream name) |
|---|---|
| `christmas` | `groups`, `contacts`, `calls`, `saved`, `settings`, `invite`, `help`, `secret` (`msg_*_ny`) |
| `valentine` | `groups`, `contacts`, `calls`, `saved`, `settings` (`msg_*_14`; upstream has no Valentine invite or help icon) |
| `halloween` | `groups`, `contacts`, `calls`, `saved`, `settings`, `invite`, `help` (`msg_*_hw`) |

Created for Whatagram in each pack: `new_chat`, `new_channel`, `join`,
`status`, `shortcuts`, `night` and `archive`. Each one is Whatagram's
standard menu icon (Telegram Desktop's, see above) with the pack's motif in
the top-right corner: a snowflake, a heart or a pumpkin, drawn after the
upstream artwork at its stroke weight. A gap is cut around the motif. Locked
Chats and Add Account keep their standard icons. Calls, invite, help and
secret are bundled for completeness, and the current menu does not use them.

Drawn for Whatagram by `tools/festive-settings-icons.py`, with no upstream
artwork: the `settings_*` icons of every pack (the Settings column), and in
the `new_year` and `birthday` packs `contacts`, `groups`, `saved` and
`settings`. Those two packs' `new_chat`, `new_channel`, `join`, `status`,
`shortcuts`, `night` and `archive` are Whatagram's standard menu icons with a
sparkle or a balloon in the corner, made the same way as above.


The off-thread avatar loader, the byte-budgeted image caches and the merging
of message-change events per drain follow the approach of ZapFast v0.22.0
(commits da29afc, 8ab5143 and a4b5d95, MIT). No ZapFast code was copied.
