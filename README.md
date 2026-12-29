<p align="center">
  <img src="app/Resources/whatagram.png" width="112" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  <strong>WhatsApp, reimagined for desktop.</strong><br>
  A free, open-source, native WhatsApp client for Windows, inspired by Telegram Desktop.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><img src="https://img.shields.io/github/v/release/lucasvhol/whatagram?label=release" alt="Latest release"></a>
  <a href="#installation"><img src="https://img.shields.io/badge/Windows-10%20%2F%2011-0078D4?logo=windows&amp;logoColor=white" alt="Windows 10 and 11"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue" alt="GPL-3.0-or-later license"></a>
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download for Windows</strong></a>
</p>

<p align="center">
  <a href="#features">Features</a> ·
  <a href="#screenshots">Screenshots</a> ·
  <a href="#installation">Installation</a> ·
  <a href="#build-from-source">Build from source</a> ·
  <a href="https://github.com/lucasvhol/whatagram/issues">Issues</a>
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="850" alt="Whatagram desktop interface showing a conversation and chat list">
</p>

## About

Whatagram brings a native desktop experience back to WhatsApp on Windows. Built with Qt and modeled on Telegram Desktop, it connects to your existing WhatsApp account as a linked device, combining familiar messaging features with a customizable desktop interface and encrypted local storage.

> [!IMPORTANT]
> Whatagram is an independent, unofficial client and is not affiliated with WhatsApp, Meta or Telegram. Using unofficial clients may violate WhatsApp's terms of service and can result in account restrictions.

## Features

### Messaging and calls

- Text messages, media, voice notes, stickers, polls, reactions, replies and forwarding.
- **Media player** — videos play while they download, with speed, loop, fullscreen and picture-in-picture; GIFs play in the chat and voice messages have their own speed.
- **Spelling check** — mistakes are underlined as you write, with corrections in the right-click menu. It uses the languages you have in Windows and works on your computer.
- Voice and video calls, including group video calls, and a list of past calls.
- Statuses, scheduled messages and events.
- Groups, channels, communities and business profiles with interactive buttons, and text posts in the channels you run.

### Chat organization

- **Chat categories** — Unread, Personal, Groups, Communities, Favorites, Channels, Status and lists from your phone. Show, hide and reorder categories, with an overflow menu for tabs that do not fit.
- **Communities** — browse communities and their groups in the sidebar, and join or open groups without leaving the chat list.
- **Archive and locked chats** — unlock protected chats with Windows Hello.
- **Search and navigation** — find chats, messages, shared media and favorites, or jump to a date in a chat.
- **Several chats at once** — select chats to mark them as read, mute, archive or delete them together.

### Appearance and customization

- **Themes** — Forest and Ocean theme families in day, dusk and night variants, plus seasonal themes for the holidays.
- **Chat appearance** — Telegram-style and WhatsApp-style message layouts, customizable chat backgrounds and sound packs.
- **Animations** — smooth transitions throughout, with switches for stickers, GIFs and chat effects, and fewer of them on battery saver.
- **Interface** — customizable side menu and a guided first-run setup, with the option to skip any step.

### Privacy and local storage

- **Privacy controls** — ghost mode, read-receipt controls and private status viewing.
- **Message history** — download older messages from your phone, and optionally retain deleted and edited messages.
- **Screen privacy** — blur names, messages and media.
- **Encrypted storage** — encrypted message archive and media cache, with keys held by Windows Credential Manager.

### Windows integration

- Native notifications, a system tray icon with an unread dot and a taskbar unread badge.
- Launch at sign-in, start minimized and close to the system tray.
- Multiple accounts, with notifications from all of them.

## Screenshots

| Settings | Themes and chat appearance |
| :---: | :---: |
| <img src="docs/screenshots/settings.png" width="420" alt="Whatagram settings"> | <img src="docs/screenshots/chat-settings.png" width="420" alt="Whatagram theme and message layout settings"> |

<p align="center"><sub>Screenshots use sample conversations.</sub></p>

## Installation

Whatagram supports **64-bit Windows 10 (version 1809 or later) and Windows 11**.

Download the latest version from [GitHub Releases](https://github.com/lucasvhol/whatagram/releases/latest) and choose a distribution:

| Distribution | Installation |
| --- | --- |
| **Installer** | Run the installer and follow the standard Windows installation process. |
| **Portable** | Extract the archive and run `Whatagram.exe`. |

See the [release notes](https://github.com/lucasvhol/whatagram/releases) for changes in each version.

### Link your WhatsApp account

1. Open Whatagram and follow the first-run setup.
2. On your phone, open WhatsApp → **Linked devices** → **Link a device**.
3. Scan the QR code displayed in Whatagram, or use phone-number linking instead.

Your chats sync in the background while you configure your theme, message layout, chat categories and notification preferences.

## FAQ

<details>
<summary><strong>Can I use Whatagram alongside WhatsApp on my phone?</strong></summary>

Yes. Whatagram works as a linked device, just like WhatsApp Web. Your phone remains your main device.

</details>

<details>
<summary><strong>Where is my data stored?</strong></summary>

Whatagram stores its encrypted message archive and media cache in `%LOCALAPPDATA%\Whatagram`. 

Existing data is migrated when possible. Logging out clears the account's local data; uninstalling preserves it.

</details>

<details>
<summary><strong>What should I do if Whatagram does not start?</strong></summary>

Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). If the problem persists, [open an issue](https://github.com/lucasvhol/whatagram/issues).

</details>

## Build from source

### Prerequisites

- Git
- PowerShell 7
- Python 3.10+
- CMake 3.25+
- Rust (via rustup)
- Visual Studio 2022 Build Tools with the C++ desktop workload
- Windows SDK 10.0.26100

### Clone and build

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram
pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
```

The executable is built at `out\build\app\RelWithDebInfo\Whatagram.exe`.

### Run tests

```powershell
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
```

### Package for Windows

Install Inno Setup 6 and run:

```powershell
pwsh installer/build-installer.ps1
```

WiX Toolset v3 is supported as an MSI fallback.

## Contributing

Contributions are welcome, including bug fixes, feature improvements and documentation.

- [Report a bug or request a feature](https://github.com/lucasvhol/whatagram/issues).
- [Submit a pull request](https://github.com/lucasvhol/whatagram/pulls).

For code contributions, use the [build instructions](#build-from-source) to build and test your changes locally before submitting a pull request.

## Acknowledgments

Whatagram builds on the work of the following open-source projects:

- [Telegram Desktop](https://github.com/telegramdesktop/tdesktop) — native Qt desktop interface.
- [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) — WhatsApp protocol integration.

See [third-party notices](docs/THIRD_PARTY.md) for additional acknowledgments.

## License

Whatagram is licensed under the [GNU General Public License v3.0 or later](LICENSE).
