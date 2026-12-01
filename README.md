<p align="center">
  <img src="app/Resources/whatagram.png" width="96" alt="Whatagram">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  WhatsApp on the desktop, with Telegram Desktop's look and feel.<br>
  Native C++ and Rust: no Electron, no embedded browser.
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="760" alt="A chat in Whatagram">
</p>

> **Unofficial client.** Whatagram is not affiliated with, endorsed by or
> connected to WhatsApp, Meta or Telegram. Using an unofficial client may
> break WhatsApp's Terms of Service and can get an account restricted. Use it
> at your own risk, ideally with a secondary number first.

## Install

Download **`Whatagram-1.2.0-x64.msi`** from the
[latest release](https://github.com/lucasvhol/whatagram/releases/latest) and
run it. It installs for the current user (no administrator rights needed),
with Start menu and desktop shortcuts. A portable `.zip` is there too.

Then open Whatagram, and on your phone go to **WhatsApp → Settings → Linked
devices → Link a device** and scan the QR code. Whatagram links as a
companion device, like WhatsApp Web: your phone keeps working as usual.

Requirements: Windows 10 or 11, 64-bit. If Whatagram does not start, install
the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

## Features

**Messaging**
- Text with WhatsApp formatting (bold, italic, strikethrough, monospace,
  quotes) shown as you type; links, phone numbers and @mentions.
- Replies, forwarding, editing, deleting, reactions, starred and pinned
  messages, polls, locations and contact cards, link previews.
- Photos, videos, albums, files, voice messages with waveform and speed,
  stickers (your favorites and recents, synced from the phone).
- Message info with per-person delivery and read times.
- **Scheduled messages:** right-click Send to send later.
- Disappearing messages, view-once placeholders, business messages with
  their buttons (open link, call, copy code, quick replies, lists).
- Group invitations, events, shared contacts and locations, products,
  orders and payments shown in the chat; send contacts and locations.
- **Status:** see your contacts' statuses (no view receipt is sent).

**Calls**
- Voice and video calls, one to one, with call history in the chat.

**Chats**
- Chat list with folders (All, Unread, Personal, Groups), pinning, muting,
  archive, mark as read/unread, in-chat search and global search.
- Resizable chat list, down to a photos-only column.
- Online dots, typing indicators, last seen.
- Jump to unread @mentions; reply privately in groups; export a chat as text.
- Groups: create, edit, invite links, members, admins, settings, pending
  join requests.
- Link with the QR code or with your phone number.

**Privacy**
- Your WhatsApp privacy settings (last seen, online, photo, about, groups,
  calls, read receipts), blocked contacts, default disappearing timer.
- **Ghost mode:** never appear online.
- **Screen privacy:** chats and messages covered until you point at them
  (Ctrl+Shift+H).
- **Read groups privately:** no read receipts sent to groups.
- **Keep deleted messages** (optional): what others delete for everyone
  stays, marked deleted. **Edit history:** point at "edited" to see earlier
  versions.
- **Settings → Extras** brings the ZapFastX-inspired controls together.
  [ZapFastX patch inventory](docs/zapfastx-parity.md)
- Everything stored on your computer is encrypted (SQLCipher archive,
  encrypted media cache), with the key kept in Windows' credential store.

**Interface**
- Telegram Desktop's interface, animations and settings, built with its own
  UI toolkit.
- Themes: **WhatsApp Dark** (default), WhatsApp Light, Night Green, Night
  and Day; chat backgrounds;
  interface scale; an optional Modern look.
- WhatsApp's layout (yours on the right) or Telegram's (all on the left,
  with photos).
- Telegram-style notification popups or Windows notifications, custom
  message and mention sounds, tray icon with an unread badge.

<p align="center">
  <img src="docs/screenshots/settings.png" width="370" alt="Settings">
  <img src="docs/screenshots/chat-settings.png" width="370" alt="Chat Settings">
</p>
<p align="center">
  <img src="docs/screenshots/schedule.png" width="370" alt="Scheduling a message">
  <img src="docs/screenshots/video-call.png" width="200" alt="A video call">
</p>

## Where your data lives

Whatagram keeps its data in `%LOCALAPPDATA%\Telezap` (the project's former
name). Uninstalling Whatagram leaves it there; delete that folder to remove
your messages and keys from the computer. Log out from **Settings → ⋮ → Log
Out**, or remove the device from your phone's **Linked devices**.

## Build from source (Windows)

- **UI:** C++20, Qt 6 and Telegram Desktop's `lib_ui`.
- **Core:** Rust, on [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust):
  the protocol, an SQLCipher-encrypted archive, sync and calls.
- **Bridge:** [cxx](https://cxx.rs) between the two.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram
cd whatagram
pwsh tools/bootstrap-win.ps1                 # Qt 6.12 and vcpkg dependencies, configure
cmake --build out\build --config RelWithDebInfo
cd core; cargo test                          # Rust tests
```

The app is `out\build\app\RelWithDebInfo\Whatagram.exe`. To make the
installer, install the [WiX Toolset v3](https://wixtoolset.org) and run
`pwsh installer/build-installer.ps1`.

## Credits

- [Telegram Desktop](https://github.com/telegramdesktop/tdesktop): `lib_ui`,
  icons, the night theme and the notification sound (GPL-3.0).
- [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) (MIT).
- [ZapFast](https://github.com/crmne/zapfast) and
  [zapfastX](https://github.com/Goodly58/zapfastX) (MIT): several features
  follow their designs.
- Pidgin's message sounds (GPL).

See [THIRD_PARTY.md](THIRD_PARTY.md) for every component and its license.

## License

GPL-3.0-or-later. See [LICENSE](LICENSE).
