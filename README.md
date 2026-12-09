<p align="center">
  <img src="app/Resources/whatagram.png" width="128" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  <strong>WhatsApp, reimagined for desktop.</strong><br>
  A free, open-source, native WhatsApp client for Windows, inspired by Telegram Desktop.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download</strong></a> ·
  <a href="#features">Features</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#faq">FAQ</a> ·
  <a href="#build-from-source">Build from source</a>
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="850" alt="A conversation and the chat list in Whatagram">
</p>

## Why Whatagram

The current WhatsApp Desktop app moved away from a native desktop experience. Whatagram brings it back: a fast Qt interface modeled on Telegram Desktop, connected to your existing WhatsApp account as a linked device. You get more control over how it looks and behaves, and your messages stay encrypted on your own computer.

## Features

### Messaging
- Text, media, voice notes, stickers, polls, reactions, replies and forwarding.
- Voice and video calls, including group video calls.
- Statuses, scheduled messages and events.
- Groups, channels, communities and business profiles with their buttons.

### Organize your chats
- **Chat categories:** Unread, Personal, Groups, Communities, Favorites, Channels, your phone's lists and Status. Show, hide and reorder each one; tabs that don't fit go into a "⋯" menu.
- **Communities folder:** browse every community and its groups in the sidebar, and join or open groups without leaving the chat list.
- **Archive and locked chats:** locked chats open with Windows Hello.
- Search across chats and messages, shared media and favorites.

### Make it yours
- **Forest and Ocean theme families** in day, dusk and night variants, plus seasonal themes for the holidays.
- Telegram-style or WhatsApp-style message layouts, chat backgrounds and sound packs.
- **Telegram or Whatagram animation styles** for every transition.
- A customizable side menu and a first-run setup that walks you through it all, with a Skip button on every step.

### Privacy
- Ghost mode, read-receipt controls and private status viewing.
- Optional keeping of deleted and edited messages.
- Screen privacy that blurs names, messages and media.
- An encrypted message archive and media cache, with keys held by Windows Credential Manager.

### Desktop integration
- Native notifications, a system tray icon with an unread dot, and a taskbar unread badge.
- Launch at sign-in, start minimized and close to tray.
- Multiple accounts, with notifications from all of them.

<p align="center">
  <img src="docs/screenshots/settings.png" width="420" alt="Whatagram settings">
  <img src="docs/screenshots/chat-settings.png" width="420" alt="Theme and message layout settings">
</p>

<p align="center"><sub>Screenshots use sample conversations.</sub></p>

## Getting started

Whatagram runs on **64-bit Windows 10 (1809 or later) and Windows 11**.

1. Download the [latest release](https://github.com/lucasvhol/whatagram/releases/latest):
   - **Installer:** a standard Windows installation.
   - **Portable:** extract the archive and run `Whatagram.exe`.
2. Open Whatagram and follow the setup.
3. On your phone, open WhatsApp → **Linked devices** → **Link a device**, then scan the QR code. You can also link with your phone number instead.

Your chats sync in the background, and the setup lets you pick a theme, layout, categories and notifications while it does.

## FAQ

<details>
<summary><strong>Is Whatagram official?</strong></summary>

No. Whatagram is an independent, unofficial client and is not affiliated with WhatsApp, Meta or Telegram. Using unofficial clients may violate WhatsApp's terms of service and can result in account restrictions.
</details>

<details>
<summary><strong>Where is my data stored?</strong></summary>

In `%LOCALAPPDATA%\Whatagram`, as an encrypted archive and media cache. Existing Telezap data is migrated when possible. Logging out clears the account's local data; uninstalling keeps it.
</details>

<details>
<summary><strong>Whatagram doesn't start.</strong></summary>

Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe). If it still fails, please [open an issue](https://github.com/lucasvhol/whatagram/issues).
</details>

<details>
<summary><strong>Can I use it alongside WhatsApp on my phone?</strong></summary>

Yes. Whatagram is a linked device, just like WhatsApp Web. Your phone stays your main device.
</details>

## Build from source

**Requirements:** Git, PowerShell 7, Python 3.10+, CMake 3.25+, Rust via rustup, Visual Studio 2022 Build Tools with the C++ desktop workload, and Windows SDK 10.0.26100.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram
pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
```

The executable is built at `out\build\app\RelWithDebInfo\Whatagram.exe`.

To package it, install Inno Setup 6 and run `pwsh installer/build-installer.ps1`. WiX Toolset v3 is supported as an MSI fallback.

## Contributing

Bug reports, feature requests and pull requests are welcome.

- [GitHub Issues](https://github.com/lucasvhol/whatagram/issues)
- [Releases and changelogs](https://github.com/lucasvhol/whatagram/releases)

## Credits & license

Whatagram builds on [Telegram Desktop](https://github.com/telegramdesktop/tdesktop) for its native Qt interface and on [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) for the WhatsApp protocol. More acknowledgments are in the [third-party notices](docs/THIRD_PARTY.md).

Licensed under the [GNU General Public License v3.0 or later](LICENSE).
