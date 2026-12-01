# Provenance of `third_party/Resources`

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

## Note on `aryanchoudharypro/whatSnap` sound assets (blocker recorded)

Audited `https://github.com/aryanchoudharypro/whatSnap` at commit
`2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e`:
- Its `LICENSE` covers only `whatSnap.exe` (MIT) and `backend.exe` (GPLv3), and
  `THIRD-PARTY-NOTICES.md` records no third-party license grant for the 18
  `.ogg` files in `whatSnap/sounds/` (`alert_01.ogg`..`alert_10.ogg`,
  `message_background.ogg`, `message_current.ogg`, `message_sent.ogg`,
  `voicemsg_send.ogg`, `voice_seq_next.ogg`, `voice_seq_end.ogg`,
  `ringtone_incoming_call.ogg`, `whatsapp_windows_hangup_01_705kbps.ogg`), whose
  commit history identifies them as extracted from WhatsApp for Windows / Web.
- Because redistribution rights for those `.ogg` assets cannot be established,
  they are NOT bundled in `third_party/Resources/sounds/`. Whatagram uses
  clean-room synthesized distributable presets and user-selected local audio
  files (`.ogg`, `.wav`, `.mp3`, `.m4a`, `.flac`) via `window/sound.cpp`.
- `src/audio/ringback.rs` (MIT) is adapted in `app/SourceFiles/window/sound.cpp`
  for ITU/country dialing-code ringback, busy, call-waiting, reconnect, and
  synthesized poor-connection tones.
