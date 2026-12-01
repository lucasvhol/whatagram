<p align="center">
  <img src="app/Resources/whatagram.png" width="128" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  <strong>WhatsApp, reimagined for desktop.</strong>
</p>

<p align="center">
  A free, open-source, native WhatsApp client for Windows, inspired by Telegram Desktop and designed around performance, customization and privacy.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download Whatagram</strong></a> ·
  <a href="#features">Features</a> ·
  <a href="#getting-started">Getting started</a> ·
  <a href="#build-from-source">Build from source</a>
</p>

<p align="center">
  <img src="docs/screenshots/chat.png" width="850" alt="A conversation and chat list in Whatagram">
</p>

## About

Whatagram was created out of dissatisfaction with the newer WhatsApp Desktop implementation and its departure from a native desktop experience.

Inspired by Telegram Desktop, the project brings together WhatsApp connectivity and a responsive, customizable desktop interface, with additional features and greater control over the user experience.

## Features

- **Native desktop experience:** A responsive Qt-based interface inspired by Telegram Desktop, designed for Windows.
- **Messaging and communication:** Rich messaging, multimedia sharing, voice and video calls, statuses and scheduled messages.
- **Chat management:** Flexible conversation organization, search, group management and shared media browsing.
- **Enhanced privacy:** Ghost mode, customizable receipt controls, private status viewing and optional retention of deleted and edited messages.
- **Extensive customization:** Forest and Ocean theme collections, customizable message layouts, sound packs, chat backgrounds and window styles.
- **Desktop integration:** System tray controls, native notifications and configurable notification behavior.
- **Local data protection:** Encrypted message archives and media cache, with encryption keys managed through Windows Credential Manager.

<p align="center">
  <img src="docs/screenshots/settings.png" width="420" alt="Whatagram settings">
  <img src="docs/screenshots/chat-settings.png" width="420" alt="Theme and message layout settings">
</p>

Screenshots use sample conversations.

## Getting started

Whatagram supports **64-bit Windows 10 (1809 or later) and Windows 11**.

Download the [latest release](https://github.com/lucasvhol/whatagram/releases/latest) and choose your preferred distribution:

- **Installer:** Standard Windows installation.
- **Portable:** Extract the archive and run `Whatagram.exe`.

Open Whatagram and follow the initial setup. Link your existing WhatsApp account through **Linked devices → Link a device** on your phone, using the QR code or phone-number linking option.

<details>
<summary>Troubleshooting</summary>

If Whatagram fails to launch due to missing runtime dependencies, install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe).

If the issue persists, report it through [GitHub Issues](https://github.com/lucasvhol/whatagram/issues).

</details>

## Local data

Whatagram stores its encrypted message archive and media cache in `%LOCALAPPDATA%\Whatagram`. Existing Telezap data is migrated when possible.

Logging out clears local account data, while uninstalling preserves it.

> Whatagram is an independent, unofficial WhatsApp client and is not affiliated with WhatsApp, Meta or Telegram. Using unofficial clients may violate WhatsApp's terms of service and result in account restrictions.

## Build from source

**Requirements:** Git, PowerShell 7, Python 3.10+, CMake 3.25+, Rust via rustup, Visual Studio 2022 Build Tools with the C++ desktop workload, and Windows SDK 10.0.26100.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram
pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
```

The executable is generated at `out\build\app\RelWithDebInfo\Whatagram.exe`.

To package the application, install Inno Setup 6 and run `pwsh installer/build-installer.ps1`. WiX Toolset v3 is supported as an MSI fallback.

## Feedback & contributions

Bug reports, feature requests and contributions are welcome.

- [GitHub Issues](https://github.com/lucasvhol/whatagram/issues)
- [Releases and changelogs](https://github.com/lucasvhol/whatagram/releases)

## Credits & license

Whatagram is built upon [Telegram Desktop](https://github.com/telegramdesktop/tdesktop) for its native Qt interface and [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust) for its WhatsApp protocol implementation.

Additional acknowledgments are available in the [third-party notices](docs/THIRD_PARTY.md).

Licensed under the [GNU General Public License v3.0 or later](LICENSE).
