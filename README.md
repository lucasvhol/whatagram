# Telezap

A native WhatsApp desktop client with Telegram Desktop's interface and feel.
It has no Electron and no embedded browser.

- **UI:** C++20 with Qt 6 and Telegram Desktop's `lib_ui` toolkit (GPLv3).
- **Core:** Rust, built on [whatsapp-rust](https://github.com/oxidezap/whatsapp-rust).
  It handles the protocol, an SQLCipher-encrypted local archive, and sync.
- **Bridge:** `cxx` connects the two halves. Coarse commands go down, events come up, and a coalesced wake callback signals the UI.

Status: **M1 feasibility.** See [docs/feasibility-m1.md](docs/feasibility-m1.md).

> Unofficial client, not affiliated with WhatsApp or Meta. Using an unofficial
> client may violate WhatsApp's Terms of Service and can get an account
> restricted. Test with a secondary number.

## Layout

```
core/            Rust workspace
  tz-core/       store (SQLCipher), later: account runtime, sync, outbox, media
  tz-ffi/        cxx bridge (static lib, imported by CMake via Corrosion)
  tz-cli/        headless pair/sync/send harness (E2)
experiments/     e1_lib_ui (UI toolkit spike), e3_bridge (bridge spike)
third_party/     desktop-app libs + header deps (submodules), Resources/icons
cmake/           desktop-app cmake_helpers (submodule)
tools/           bootstrap-win.ps1, qtfetch.py
```

## Build (Windows)

```powershell
pwsh tools/bootstrap-win.ps1          # Qt 6.12.1 + vcpkg deps into D:\tools / D:\Qt, configure
cmake --build out\build --config RelWithDebInfo
cd core; cargo test                   # Rust tests
```

License: GPL-3.0-or-later. See [THIRD_PARTY.md](THIRD_PARTY.md).
