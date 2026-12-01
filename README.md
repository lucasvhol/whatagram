<p align="center">
  <img src="app/Resources/whatagram.png" width="128" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  A native WhatsApp client for Windows with a Telegram Desktop-inspired interface.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download Whatagram</strong></a> ·
  <a href="#features">Features</a> ·
  <a href="#build-from-source">Build from source</a>
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="850" alt="A conversation and chat list in Whatagram">
</p>

## Install and link your account

Whatagram supports **64-bit Windows 10 (1809 or later) and Windows 11**. The [latest release](https://github.com/lucasvhol/whatagram/releases/latest) includes two downloads.

- **Installer (`-x64-Setup.exe`)** installs for your Windows account by default. Choose the all-users option if you have administrator rights.
- **Portable archive (`-x64.zip`)** runs after you extract the entire archive and open `Whatagram.exe`.

Open Whatagram and follow the setup screens. On your phone, open WhatsApp, go to **Linked devices → Link a device**, and scan the QR code. You can also choose phone-number linking. Whatagram connects as a companion device, and your phone continues to work as usual.

If Whatagram fails to start, install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

> Whatagram is an unofficial client and is independent of WhatsApp, Meta and Telegram. Using an unofficial client may violate WhatsApp’s terms and could lead to account restrictions.

## Features

- **Messaging and media.** Send formatted text, replies, reactions, polls, photos, videos, files, stickers and voice messages. Schedule messages, browse shared media, adjust playback speed and check delivery or read times. View contacts’ statuses without sending a view receipt.
- **Chats, groups and calls.** Search across chats, use chat filters, pin, archive and mute conversations, and export chat text. Manage groups and invitation links. Make one-to-one voice and video calls.
- **Appearance.** Choose Day, Dusk or Night variants in the Forest and Ocean theme families. Set a chat background, preview WhatsApp-style or Telegram-style message layouts, and choose the integrated or native Windows title bar.
- **Notifications and sound.** Use in-app popups or Windows notifications. Pause notifications from the tray and see the unread count there. Choose Telegram, Whatagram Day or Whatagram Night sounds, or mix presets and local audio for message and call sounds.
- **Privacy and storage.** Manage WhatsApp privacy settings and blocked contacts. Whatagram also offers ghost mode, screen privacy, group receipt controls, and optional local retention of deleted messages and edit history.

<p align="center">
  <img src="docs/screenshots/settings.png" width="420" alt="Whatagram settings">
  <img src="docs/screenshots/chat-settings.png" width="420" alt="Theme and message layout settings">
</p>

Screenshots use sample conversations.

## Local data

Whatagram encrypts its message archive and media cache and uses Windows Credential Manager for the encryption key. The installer and portable build both use `%LOCALAPPDATA%\Whatagram`. Existing data is migrated from `%LOCALAPPDATA%\Telezap` when possible.

Logging out in Whatagram clears its local account data. Uninstalling the app leaves local data in place. You can manage the connection from **Linked devices** on your phone.

## Build from source

Install Git, PowerShell 7, Python 3.10+, CMake 3.25+, Rust via rustup, and Visual Studio 2022 Build Tools with the C++ desktop workload and Windows SDK 10.0.26100. The bootstrap script prepares Qt and vcpkg dependencies.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram
pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
```

The built app is `out\build\app\RelWithDebInfo\Whatagram.exe`. To package it, install Inno Setup 6 and run `pwsh installer/build-installer.ps1`. WiX Toolset v3 is supported as an MSI fallback.

Report bugs and suggest improvements through [GitHub Issues](https://github.com/lucasvhol/whatagram/issues). Include your Whatagram version, Windows version and steps to reproduce. Keep account details and private messages out of reports.

## Credits and license

Whatagram uses [Telegram Desktop](https://github.com/telegramdesktop/tdesktop) libraries and assets for its Qt interface and [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) for the protocol. The [third-party notices](docs/THIRD_PARTY.md) credit KDE Ocean, Pidgin, ZapFast, ZapFastX, whatSnap and other dependencies.

Whatagram is licensed under [GNU GPL v3.0 or later](LICENSE).
