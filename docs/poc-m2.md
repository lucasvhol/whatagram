# M2 proof of concept: status

## What is built

**Rust core (`core/tz-core`)**
- `account.rs`: the per-account runtime. A worker thread owns all mutable state; protocol events and UI commands arrive on one ordered channel. It handles:
  - **Pairing:** QR pairing, and reconnecting for fresh QR codes when WhatsApp stops issuing them.
  - **Identity:** records our own PN and LID identity, and learns the LID↔PN mapping from pairing, history-sync mappings and message alternate addresses. Chat ids are stored canonically.
  - **History sync:** chats, messages, push names, edits, revokes; one transaction per chunk.
  - **Live messages:** unread counting, edit and revoke application.
  - **Delivery state:** server ack → sent; delivery and read receipts; reads from our other devices clear the unread count; app-state mark-as-read; contact full names.
  - **Typing:** typing and recording indicators.
  - **Commands:** send text (optimistic pending row, then the server ack advances it), mark read (group receipts per sender; queued while offline), composing/paused, and "load older" (asks the phone through `fetch_message_history`).
- `content.rs`: protobuf → kind + text. Edit/revoke become actions; reactions and key distribution are ignored for now.
- `keystore.rs`: the archive key in Windows Credential Manager. The credential is named per account folder and read back before use; an archive whose key is missing is never replaced.
- `store`: an SQLCipher archive with keyset paging, a chat list with previews, contacts, LID map, meta, and forward-only delivery status.

**Bridge (`core/tz-ffi`)**
- cxx API: `open_account`, event polling (link, chats changed, messages changed, typing, sync progress, error), synchronous store queries, and commands.

**Qt app (`app/`, lib_ui)**
- **QR intro:** plain square modules with a quiet zone, Medium error correction.
- **Dialogs list:** initials userpics in tdesktop peer colors, name, preview with "You:" and sender prefixes, date, sending/sent/delivered/read ticks, unread badge (gray when muted), pinned icon. Virtualized and coalesced-refresh.
- **Chat view:**
  - Bubbles use tdesktop's metrics, tails and shadows, and group consecutive messages.
  - Day separators, colored sender names in groups, media labels, and time plus ticks with tdesktop's in-line/own-line placement.
  - Paging upward from the archive, then from the phone. Short chats are bottom-aligned.
- **Compose:** a lib_ui `InputField` (Enter sends) with typing start/stop sent to WhatsApp.
- **Top bar:** shows "typing…".
- **Process:** single instance (`instance.lock`). Cached chats render before the network connects.

**Tools**
- `tz-cli` drives the same runtime. It shares the app's data folder, so pairing with it also links the app.
- `tz-core/examples/demo_archive.rs` writes a synthetic archive.
- `TELEZAP_DATA_DIR` and `TELEZAP_OFFLINE=1` support demos and tests; `--open-chat` and `--screenshot` are debug flags.

## Verified here (no WhatsApp account needed)

| Check | Result |
|---|---|
| Full CMake build (app, experiments, codegen) + `cargo test` | pass (7 core tests) |
| App connects to WhatsApp from Windows, receives a server-issued pairing QR | yes |
| Rendered QR decodes (OpenCV `QRCodeDetector`), 239-char payload | yes |
| lib_qr's stylized QR (rounded dots, blank center) | **did not decode**, so it was replaced |
| Window shown with cached chats (demo archive, offline) | ~130 ms after process start |
| Chat list / 1:1 / group rendering | screenshots reviewed |
| Bridge stress through the production FFI (E3 rerun) | 501k events, p99 133–209 µs |

## PoC acceptance (needs your phone; a secondary number is preferable)

Close any running Telezap first. `tz-cli` and the app share keys; the app's lock file prevents two app instances, but not app + CLI.

1. Run `out\build\app\RelWithDebInfo\Telezap.exe`. The QR screen appears.
2. Scan it in WhatsApp → Settings → Linked devices → Link a device. The window switches to the chat list, and the header shows "Syncing chats… N%".
3. Open a chat. Recent history is shown; scrolling up pages from the archive and then asks the phone for older messages.
4. Send a text. The bubble appears with a clock, then one tick (server ack), then two ticks (delivered), then blue ticks (read).
5. Reply from the phone. The message appears live. Typing on the phone shows "typing…" in the top bar.
6. Quit and relaunch. No QR is shown, and chats render immediately, before "Connecting…" clears.
7. Check that the build folder has no webview or Chromium components. Watch the network in Resource Monitor: Telezap.exe should only talk to WhatsApp hosts.

## Known gaps (planned, not blockers for the PoC)

- **Media:** media shows as a label (Photo, Voice message…); downloads and rendering are M5. Reactions are M4. Emoji use system fonts, since lib_ui emoji sprites are not bundled (licence review).
- **Missing UI:** no search, settings, notifications, tray or multi-account yet (M6–M8).
- **Group names:** group subjects come from history sync only. Group metadata fetch is M3.
- **No UI-thread offloading:** store queries run on the UI thread (sub-millisecond per E4). Moving them to `crl::async` is planned when lists grow (M9).
- **Untested on a real account:** sync edge cases (LID-only contacts, large accounts, on-demand history answers) need your E2/PoC run.
