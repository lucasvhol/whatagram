<p align="center">
  <img src="app/Resources/whatagram.png" width="128" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  <strong>WhatsApp, with the desktop experience of Telegram.</strong><br>
  A native, open-source WhatsApp client for Windows, built with C++ and Rust.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><img src="https://img.shields.io/github/v/release/lucasvhol/whatagram?label=Latest%20release" alt="Latest release"></a>
  <img src="https://img.shields.io/badge/Windows-10%20%2F%2011%20x64-0078D4" alt="Windows 10 and 11 x64">
  <a href="LICENSE"><img src="https://img.shields.io/badge/License-GPL--3.0--or--later-blue" alt="GPL-3.0-or-later"></a>
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download Whatagram</strong></a> ·
  <a href="#features">Features</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="https://github.com/lucasvhol/whatagram/issues">Report an issue</a>
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="850" alt="Whatagram desktop chat interface">
</p>

## About

Whatagram is an independent WhatsApp desktop client that combines WhatsApp's messaging network with the familiar interface, animations and customization of Telegram Desktop.

It connects directly to WhatsApp as a linked companion device. Your existing account, contacts and conversations remain on WhatsApp; a Telegram account is not required.

The application uses a native Qt interface and a Rust protocol core instead of Electron or an embedded web browser.

## Download and installation

Whatagram supports **64-bit Windows 10 and Windows 11**.

Visit the [latest release](https://github.com/lucasvhol/whatagram/releases/latest) and choose one of the following:

| Package | Description |
| --- | --- |
| `Whatagram-<version>-x64-Setup.exe` | Recommended installer. Choose a current-user installation without administrator rights or an all-users installation with administrator rights. |
| `Whatagram-<version>-x64.zip` | Portable distribution. Extract the archive and launch `Whatagram.exe`. |

### Connect your account

1. Open Whatagram.
2. Open WhatsApp on your phone and navigate to **Linked devices → Link a device**.
3. Scan the QR code displayed by Whatagram, or use phone-number linking.
4. Allow your conversations to synchronize.

Your phone continues working normally after linking.

If the application fails to start, install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

> [!IMPORTANT]
> Whatagram is an unofficial client and is not affiliated with, endorsed by or supported by WhatsApp, Meta or Telegram. Using an unofficial client may violate WhatsApp's terms and could result in account restrictions. Consider using a secondary number when trying the application.

## What's new in v1.3.0

- Redesigned profile editor and an updated settings experience.
- Improved shared media browsing and synchronization with the media viewer.
- Telegram, WhatsApp and Custom sound pack presets.
- Emerald Night and Emerald Day themes.
- New Windows setup experience with current-user and administrator installation modes.

For version-specific changes, see the [release history](https://github.com/lucasvhol/whatagram/releases).

## Features

### Messaging and media

- Text formatting, links, mentions, replies, forwarding, editing, deletion and reactions.
- Starred and pinned messages, polls, link previews, contact cards and locations.
- Photos, videos, albums, files, stickers and voice messages with waveforms and adjustable playback speed.
- Synced favorite and recent stickers, shared media browsing and a dedicated media viewer.
- Message information with individual delivery and read timestamps.
- Scheduled messages: right-click the Send button to choose a time.
- Disappearing messages, view-once placeholders, business message buttons, invitations and event cards.
- Display of product, order and payment messages, and viewing contacts' statuses without sending a view receipt.

### Chats, groups and calls

- Chat folders for All, Unread, Personal and Groups.
- Pin, archive, mute and mark conversations as read or unread; resize the chat list to an avatar-only column.
- Global and in-chat search, unread mention navigation, private group replies and chat export.
- Online status, typing indicators and last-seen information.
- Group creation, editing, member management, admin controls, invitation links and join requests.
- One-to-one voice and video calls with call history.

### Personalization and notifications

- Telegram Desktop-inspired interface, animations, settings and profile editor.
- Emerald Night, Emerald Day, Night Green, Night and Day themes, plus an optional Modern look.
- Custom chat backgrounds, interface scaling and WhatsApp-style or Telegram-style message layouts.
- Telegram-style notification popups or native Windows notifications.
- Telegram, WhatsApp and Custom sound packs, including configurable message, mention and call sounds and local audio files.
- System tray integration with an unread badge.

### Privacy and extras

- Manage WhatsApp privacy settings, read receipts, blocked contacts and the default disappearing-message timer.
- **Ghost mode:** suppress your online presence in Whatagram.
- **Screen privacy:** obscure chats and messages until hovered over (`Ctrl+Shift+H`).
- **Read groups privately:** suppress group read receipts from Whatagram.
- **Keep deleted messages:** optionally retain locally received messages that are deleted for everyone.
- **Edit history:** view previous versions of edited messages.
- Additional controls under **Settings → Extras**, inspired by [ZapFastX](https://github.com/Goodly58/zapfastX): manual update checks, automatic media downloads and cache cleanup, live formatting and privacy shortcuts.
- Retry or cancel failed messages, review scheduled messages and view common groups from contact profiles.

These controls apply to Whatagram; activity on another linked device is not necessarily affected.

## Screenshots

<p align="center">
  <img src="docs/screenshots/settings.png" width="420" alt="Settings interface">
  <img src="docs/screenshots/chat-settings.png" width="420" alt="Chat appearance settings">
</p>

<p align="center">
  <img src="docs/screenshots/modern-look.png" width="420" alt="Modern interface appearance">
  <img src="docs/screenshots/schedule.png" width="420" alt="Message scheduling">
</p>

<p align="center">
  <img src="docs/screenshots/video-call.png" width="240" alt="Video call interface">
</p>

*Screenshots are illustrative; some interface details may differ in newer releases.*

## Local data and privacy

Whatagram uses an SQLCipher-encrypted message archive and an encrypted media cache, with the encryption key stored in Windows Credential Manager.

Application data is kept in `%LOCALAPPDATA%\Telezap` (the project's former name). The portable distribution also uses the application's local data location.

- To unlink your account, use the logout option in Settings or remove Whatagram from **Linked devices** on your phone.
- Uninstalling the application leaves local data in place.
- After logging out and closing the application, delete the data directory if you want to remove its remaining local files.

## Architecture

| Component | Technology |
| --- | --- |
| Desktop interface | C++20, Qt 6 and Telegram Desktop's `lib_ui` |
| WhatsApp protocol and application core | Rust, [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) |
| Native interoperability | [cxx](https://cxx.rs) |
| Local message storage | SQLCipher |
| Build system | CMake, Cargo and vcpkg |

## Build from source

### Prerequisites

- Git and PowerShell 7
- Python 3.10 or newer
- CMake 3.25 or newer
- Rust via rustup
- Visual Studio 2022 Build Tools with C++ desktop development support

The bootstrap script prepares Qt 6.12.1 and the required vcpkg dependencies and configures the Windows x64 build.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram

pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
```

The executable is available at `out\build\app\RelWithDebInfo\Whatagram.exe`.

Run the Rust tests:

```powershell
Push-Location core
cargo test
Pop-Location
```

To package a build, install [Inno Setup 6](https://jrsoftware.org/isinfo.php) and run the installer script with the deployed build directory:

```powershell
pwsh installer/build-installer.ps1 -Build out\build\app\RelWithDebInfo
```

The packaging script also supports [WiX Toolset v3](https://wixtoolset.org) as an MSI fallback.

## Feedback and contributions

Bug reports, feature requests and contributions are welcome.

- [Open an issue](https://github.com/lucasvhol/whatagram/issues/new) for bugs or feature requests.
- Include your Whatagram version, Windows version and reproduction steps when reporting a bug.
- Avoid attaching private messages, authentication data or other sensitive account information.

## Credits

Whatagram builds on the work of several open-source projects:

- [Telegram Desktop](https://github.com/telegramdesktop/tdesktop) — desktop UI toolkit, icons, themes and notification sounds.
- [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) — WhatsApp protocol implementation.
- [ZapFast](https://github.com/crmne/zapfast) and [ZapFastX](https://github.com/Goodly58/zapfastX) — feature and design references.
- [whatSnap](https://github.com/aryanchoudharypro/whatSnap) — ringback and call-tone implementation references.
- [Pidgin](https://pidgin.im/) — additional notification sounds.

See [third-party licenses and attribution](docs/THIRD_PARTY.md) for the consolidated third-party licenses, component attribution and resource provenance.

## License

Whatagram is licensed under the **GNU General Public License v3.0 or later**. See [LICENSE](LICENSE).
