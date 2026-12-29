<p align="center">
  <img src="app/Resources/whatagram.png" width="112" alt="Whatagram logo">
</p>

<h1 align="center">Whatagram</h1>

<p align="center">
  <strong>WhatsApp on Windows, with the interface of Telegram Desktop.</strong><br>
  A free, open-source and native app. No browser inside.
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><img src="https://img.shields.io/github/v/release/lucasvhol/whatagram?label=release" alt="Latest release"></a>
  <a href="#install"><img src="https://img.shields.io/badge/Windows-10%20%2F%2011-0078D4" alt="Windows 10 and 11"></a>
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0--or--later-blue" alt="GPL-3.0-or-later license"></a>
</p>

<p align="center">
  <a href="https://github.com/lucasvhol/whatagram/releases/latest"><strong>Download for Windows</strong></a>
</p>

<p align="center">
  <a href="#screenshots">Screenshots</a> ·
  <a href="#features">Features</a> ·
  <a href="#install">Install</a> ·
  <a href="#privacy">Privacy</a> ·
  <a href="#questions">Questions</a> ·
  <a href="#build-from-source">Build</a>
</p>

<p align="center">
  <picture>
    <source media="(prefers-color-scheme: light)" srcset="docs/screenshots/chat-light.png">
    <img src="docs/screenshots/chat.png" width="880" alt="A group chat in Whatagram, with photos, reactions, a reply and a poll">
  </picture>
</p>

Whatagram connects to your WhatsApp account as a linked device, like WhatsApp Web does. It is written in C++ and Rust on top of Telegram Desktop's own interface library, and keeps your chats in an encrypted archive on your computer.

> [!IMPORTANT]
> Whatagram is an independent project, not affiliated with WhatsApp, Meta or Telegram. WhatsApp's terms don't allow unofficial apps, and using one can get an account restricted or banned.

## Screenshots

| Status | Media player |
| :---: | :---: |
| <img src="docs/screenshots/status.png" width="420" alt="The Status board, with a card for each person: photos, a video, a voice note and text"> | <img src="docs/screenshots/player.png" width="420" alt="A video open in the player, with its speed, picture-in-picture and fullscreen buttons"> |
| **Spelling check** | **Calls** |
| <img src="docs/screenshots/spelling.png" width="420" alt="A misspelled word underlined in the message field, with corrections in its menu"> | <img src="docs/screenshots/calls.png" width="420" alt="The list of past calls, with missed calls in red"> |
| **Communities** | **Settings** |
| <img src="docs/screenshots/community.png" width="420" alt="A community's page with its announcements and groups"> | <img src="docs/screenshots/settings.png" width="420" alt="The Settings window, open on the page with all the themes"> |

<p align="center">
  <img src="docs/screenshots/themes.png" width="880" alt="The same chat in four themes: Ocean Day, Ocean Dusk, Valentine and New Year"><br>
  <sub>One chat in four of the ten themes. The people and chats in these pictures are made up.</sub>
</p>

## Features

### Messages

- Photos, videos, files, voice messages, stickers, polls, events, reactions, replies, mentions and forwarding.
- Edit messages, delete them for everyone, star them, pin them or schedule them.
- Send photos in HD, or photos and videos to be viewed once.
- Spelling check while you write, in the languages you have in Windows.
- Translation of messages, with Google Translate or your own LibreTranslate server.

### Calls, status and media

- Voice and video calls with one person or a group, and a list of past calls.
- A Status board with a preview of everyone's updates, and a viewer that fills the window. You can also open one contact's status from their chat's menu.
- A media player with speed, loop, fullscreen and picture-in-picture. Videos play while they download.
- Voice messages and videos remember separate speeds.

### Chats

- Tabs for unread, personal, groups, communities, favorites, channels, status and the lists from your phone. Hide the ones you don't use and put the rest in your order.
- Search in all chats or in one, or jump to a date.
- Select several chats to mark them as read, mute, archive or delete them together.
- Communities with all their groups, and channels, where you can also post text if you run one.
- Locked chats that open with Windows Hello.
- Older messages downloaded from your phone, and chats exported to a file.

### Appearance

- Forest and Ocean themes in day, dusk and night versions, and four festive themes.
- Seasonal effects such as snow, hearts and fireworks, which you can restyle or turn off.
- Message layouts in the style of Telegram or WhatsApp, and chat backgrounds.
- Three sound packs (Ocean, Ethereal and Classic), or your own sound files.
- Two app icons for the window, taskbar and tray: a minimal one, and a kawaii one.
- Interface scale up to 200%.

<p>
  <img src="docs/screenshots/app-icons.png" width="180" alt="The standard app icon, a smiling paper plane, next to the kawaii one">
</p>

### Windows

- Notifications, an unread count on the taskbar and a tray icon.
- Start with Windows, start minimized and close to the tray.
- Up to three accounts, with notifications from all of them.
- Updates from inside the app.

### Not available

- Sharing your screen in calls.
- Searching for GIFs online.
- Opening view-once messages you receive. They open only on your phone.
- Languages other than English for the interface.

## Install

You need 64-bit Windows 10 (version 1809 or later) or Windows 11, and WhatsApp on your phone.

Get the [latest release](https://github.com/lucasvhol/whatagram/releases/latest) and choose one of the two:

| File | What to do |
| --- | --- |
| `Whatagram-…-x64-Setup.exe` | Run it. Installing it just for you needs no administrator rights. |
| `Whatagram-…-x64.zip` | Extract it anywhere and run `Whatagram.exe`. |

The files aren't signed with a certificate, so Windows may say "Windows protected your PC". If you downloaded them from this page, choose **More info** and then **Run anyway**. The release also has a file with their SHA-256 checksums.

### Link your account

1. Open Whatagram and follow the first steps.
2. On your phone, open WhatsApp and go to **Linked devices** > **Link a device**.
3. Scan the QR code, or choose to link with your phone number.

Your chats sync in the background while you pick a theme and the other options.

## Privacy

**On your computer.** Messages are kept in an encrypted database (SQLCipher) and media in an encrypted cache (AES-256-GCM). The keys are in Windows Credential Manager. Everything is in `%LOCALAPPDATA%\Whatagram`, also when you use the zip.

**On the network.** Whatagram has no server of its own and collects no usage data. Besides WhatsApp, it contacts:

- GitHub, to check for updates. You can turn this off.
- The page of a link you write, to make its preview. You can turn this off too. Links in messages you receive are not opened unless you turn that on.
- The translation service you choose. Translation is off until then.

**Around you.** Ghost mode hides that you are online, and can hide that you are typing. Read receipts and status views have their own switches. Screen privacy blurs names, messages and media until you point at them.

## Keyboard shortcuts

| Keys | Action |
| --- | --- |
| <kbd>Alt</kbd> + <kbd>↑</kbd> / <kbd>↓</kbd> | Previous or next chat |
| <kbd>Ctrl</kbd> + <kbd>J</kbd> | Search chats |
| <kbd>Ctrl</kbd> + <kbd>F</kbd> | Search in this chat |
| <kbd>Ctrl</kbd> + <kbd>N</kbd> | New chat |
| <kbd>Ctrl</kbd> + <kbd>↑</kbd> | Reply to a message |
| <kbd>↑</kbd> in an empty field | Edit your last message |
| <kbd>Ctrl</kbd> + click | Select several chats |
| <kbd>Ctrl</kbd> + <kbd>Shift</kbd> + <kbd>H</kbd> | Screen privacy on or off |
| <kbd>F1</kbd> | All shortcuts |

## Questions

<details>
<summary><strong>Does WhatsApp keep working on my phone?</strong></summary>

Yes. Whatagram is one of your linked devices, and your phone stays your main device. You can unlink it on the phone at any time.

</details>

<details>
<summary><strong>Why are some older messages missing?</strong></summary>

WhatsApp sends a linked device only part of your history. To get the rest, use **Settings** > **Data and storage** > **Download older messages**. It can take hours, needs your phone online and continues after a restart.

</details>

<details>
<summary><strong>Do scheduled messages go out when Whatagram is closed?</strong></summary>

No. They are sent from your computer, so Whatagram has to be running. In the tray is enough. A message that is more than an hour late waits for you to send it.

</details>

<details>
<summary><strong>What happens to my data when I log out or uninstall?</strong></summary>

Logging out deletes the account's data from the computer. The uninstaller asks if it should delete your data, and keeps it if you say no. Your chats stay on your phone.

</details>

<details>
<summary><strong>Whatagram doesn't start. What can I do?</strong></summary>

Install the [Microsoft Visual C++ Redistributable (x64)](https://aka.ms/vs/17/release/vc_redist.x64.exe) and try again. If that doesn't help, [open an issue](https://github.com/lucasvhol/whatagram/issues).

</details>

## Build from source

You need Git, PowerShell 7, Python 3.10 or later, CMake 3.25 or later, Rust (with rustup), and Visual Studio 2022 Build Tools with the C++ workload and the Windows SDK 10.0.26100.

```powershell
git clone --recursive https://github.com/lucasvhol/whatagram.git
cd whatagram
pwsh tools/bootstrap-win.ps1
cmake --build out\build --config RelWithDebInfo
```

The bootstrap script downloads Qt and the other libraries and configures the build. It puts Qt in `D:\Qt\6.12.1` and its tools in `D:\tools`. For other folders, use `-Qt` and `-Tools`.

The app is then at `out\build\app\RelWithDebInfo\Whatagram.exe`.

<details>
<summary><strong>Tests</strong></summary>

```powershell
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
cd core
cargo test --workspace --release
```

</details>

<details>
<summary><strong>Installer and zip</strong></summary>

With [Inno Setup 6](https://jrsoftware.org/isinfo.php) and `cargo-audit` installed, commit your changes and run:

```powershell
pwsh tools/release-check.ps1
pwsh installer/build-installer.ps1
```

The first script builds everything and runs all tests, lints and the dependency audit. The second only packages a build that passed. The files go to `dist`.

</details>

| Folder | What's in it |
| --- | --- |
| `app` | The Windows app, in C++ with Qt |
| `core` | Connection, archive and media cache, in Rust |
| `installer`, `tools` | Packaging, setup and checks |

## Contributing

Report bugs and suggest features in [Issues](https://github.com/lucasvhol/whatagram/issues). For a bug, say which version you use, what you did and what happened. Leave out phone numbers and private messages.

[Pull requests](https://github.com/lucasvhol/whatagram/pulls) are welcome. Run the tests first, and for a larger change, open an issue before you start.

## Credits

Whatagram is built on [Telegram Desktop](https://github.com/telegramdesktop/tdesktop), whose interface it uses, and [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust), which speaks WhatsApp's protocol. The other libraries are in the [third-party notices](docs/THIRD_PARTY.md).

## License

[GNU General Public License v3.0 or later](LICENSE).
