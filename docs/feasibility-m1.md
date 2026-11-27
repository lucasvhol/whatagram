# M1 feasibility report (E1–E4)

Machine: Windows 11 Pro 10.0.26300, MSVC 19.44 (VS 2022 Build Tools 17.14), Rust 1.100.0
stable (x86_64-pc-windows-msvc), Qt 6.12.1 (official prebuilt, shared, MSVC 2022 x64),
CMake 4.4.4. Date: 2026-11-26/27. Every number below was measured on this machine unless
it is marked as a target. Each was a single run, not averaged across runs.

## Summary

| Experiment | Question | Result |
|---|---|---|
| E1 | Do tdesktop's lib_ui/lib_base/lib_rpl/lib_crl/codegen/lib_qr build and run on stock shared Qt 6 with MSVC? | **Go** (needs 5 integration fixes, below) |
| E2 | Does whatsapp-rust pair, sync, send, receive and resume on Windows? | **Build: go.** Connect + QR issue: **go.** Pair/sync/send/resume: **pending a real account scan** |
| E3 | Can a tokio core deliver events into the Qt main thread through cxx without blocking or loss? | **Go** |
| E4 | Can SQLCipher-encrypted paging serve the UI under concurrent writes within budget? | **Go** |

## E1: lib_ui on stock Qt

Setup: the desktop-app libraries are pinned to the exact commits tdesktop `1fdd0ea` uses.
`DESKTOP_APP_USE_PACKAGED=ON`; native deps come from vcpkg (`x64-windows-static-md`:
OpenSSL 3.6.5, zlib 1.4, libjpeg-turbo, lz4). Spike: `experiments/e1_lib_ui`.

Fixes needed, all in our top-level `CMakeLists.txt`; no upstream library was patched:
1. **cmake_helpers location.** It must sit at `<root>/cmake`, because `options.cmake` includes `cmake/options_win.cmake` relative to the root.
2. **CRT.** Use the DLL CRT (`/MD`); cmake_helpers defaults to the static CRT, which suits only static Qt.
3. **Static Qt plugins.** Set `DESKTOP_APP_DISABLE_QT_PLUGINS=ON`; the kimageformats static plugins apply only to static Qt.
4. **Dependent-DLL search.** Strip `/DEPENDENTLOADFLAG:0x800`. It restricts dependent-DLL search to System32, so shared Qt DLLs next to the exe fail with `STATUS_DLL_NOT_FOUND`. *Security follow-up in M10.*
5. **Code generators.** They link shared Qt, so their Qt DLLs are copied next to them at build time.

Couplings found:
- **lib_ui needs tdesktop's `Telegram/Resources/icons`.** Its `.style` files reference icons through `${submodules_loc}/Resources`. These are vendored in `third_party/Resources` with provenance; logo files are excluded.
- **The host app must provide** `crl::on_main_update_requests()`, a `QApplication` that fires it on `QEvent::UpdateRequest`, `base::Integration`, `Ui::Integration`, `Ui::MainQueueProcessor` and `Ui::Animations::Manager`. This mirrors tdesktop's `Core::Sandbox` and `Core::Application`.
- **`Ui::Text::String` needs a `minResizeWidth`** (tdesktop passes `st::msgMinWidth`). Without it, wrapped text keeps a one-line height.
- **Emoji images are not loaded yet** (`:/gui/emoji/`); they still need a license review.

Results (`e1_lib_ui --scale N --auto DIR`, RelWithDebInfo; 5,000 virtualized text rows with mixed Latin/Hebrew/Arabic/CJK, ElasticScroll, ripple button, lib_qr QR code):

| Scale | Process start → window shown | Scroll sweep: avg frame (layout+paint) | Worst frame |
|---|---|---|---|
| 100% | 369 ms | 1.36 ms | 2.61 ms |
| 150% | 398 ms | 2.02 ms | 3.09 ms |
| 200% | 386 ms | 2.39 ms | 3.83 ms |

- **Font loading:** about 470 ms on the first-ever run (cold font cache), then about 30 ms.
- **Startup cost:** about 320 ms of start→shown is the spike building 5,000 `Text::String`s up front. A real chat view lays out only the visible window.
- **Visual check:** screenshots at each scale confirm correct shaping, bidi, HiDPI rendering and wrapping.

## E2: whatsapp-rust on Windows

- **Library:** whatsapp-rust `d602a69` (upstream main, 2026-11-26), features `sqlite-storage(-bundled)`, `tokio-transport`, `tokio-native`, `ureq-client`.
- **Build: verified.** It builds with **stable** Rust 1.100 on MSVC; nightly is not required at this commit. First full build took 3 min 53 s.
- **Harness:** `core/tz-cli` (`pair`, `chats`, `listen`, `send`). It prints counts, timings and hashed ids only; message text and names appear only with `--show`.
- **Runtime, partly verified (2026-11-27):** the app connects to WhatsApp from Windows and receives server-issued pairing QR codes, and the rendered code decodes (see `docs/poc-m2.md`).
- **Still unverified:** pairing, sync, send/receive and resume need a person to scan with a real (preferably secondary) account. Steps:
  `cargo run -q -p tz-cli -- pair` → `chats` → `listen 60` (restart without QR) → `send <jid> <text>`.

## E3: C++ ↔ Rust bridge

- **Mechanism:** `core/tz-ffi`, a `cxx` 1.0.205 static library. The glue is compiled by `cxx-build`, and the headers are copied to a stable include directory. It is imported into CMake through Corrosion v0.6.1.
- **Event delivery:**
  - Events go into a lock-free queue. The first event after a drain calls a coalesced `wake` function pointer, which does a `QMetaObject::invokeMethod(..., QueuedConnection)`.
  - The Qt main thread drains with `poll_events()`. Nothing else calls into C++ from core threads.

Results (`experiments/e3_bridge`, latency = core emit → drained on the Qt main thread):

| Phase | Events | Wakes (drains) | p50 | p95 | p99 | max |
|---|---|---|---|---|---|---|
| 100/s | 1,000 | 1,000 | 42 µs | 213 µs | 418 µs | 2.4 ms |
| 10k/s | 100,000 | 7,082 | 17 µs | 212 µs | 570 µs | 2.8 ms |
| burst (1M/s requested) | 300,000 | 8,569 | 6.6 µs | 161 µs | 368 µs | 1.3 ms |
| 10k/s again | 100,000 | 7,040 | 18 µs | 194 µs | 412 µs | 2.3 ms |

- **Delivery:** all 501,000 events arrived, through 23,691 wakes in total.
- **Private memory:** 1.9 MB after core start, peaked at 9.4 MB during the burst, and was 6.6 MB after shutdown. That's queue and vector capacity being retained, not unbounded growth.
- **Not yet done:** a dedicated leak run (ASan or Dr. Memory). It is deferred to M0 CI.

## E4: encrypted store paging

- **Store:** `core/tz-core/src/store`. SQLCipher via rusqlite 0.43 (`bundled-sqlcipher`), which shares `libsqlite3-sys` 0.40 with whatsapp-rust's session store, so only one SQLite is linked.
- **Encryption:** a raw 32-byte key, so no KDF runs on open. WAL mode, `synchronous=NORMAL`.
- **Paging:** keyset over `(chat, ts, seq)`.
- **Tests:** `cargo test -p tz-core` checks that the archive has no plaintext header or text, rejects a wrong key, pages completely and in order with timestamp ties, and upserts idempotently.

Benchmark (`cargo run --release -p tz-core --example store_bench`; 200k messages in one chat plus 300×1k, 500k rows, 188.5 MB, warm OS cache):

| Query | Idle p50 / p95 / p99 | During concurrent writer p50 / p95 / p99 |
|---|---|---|
| newest 50 (open chat) | 0.029 / 0.032 / 0.056 ms | 0.062 / 0.130 / 0.152 ms |
| 50 before random anchor (scroll up) | 0.072 / 0.091 / 0.115 ms | 0.135 / 0.170 / 0.199 ms |
| 50 + 1 + 50 around anchor (jump) | 0.083 / 0.096 / 0.147 ms | 0.159 / 0.275 / 0.293 ms |

- **Writes:** 171k rows/s for bulk insert. A 100-row commit has p50 0.9 ms and p99 4.1 ms; 87,000 rows were written during the concurrent run.
- **Open times:** reader open with key verification takes 10.6 ms; writer open plus schema takes 7.3 ms.
- **Target:** p95 < 5 ms. Met with about 18× margin, but only on a warm cache. Cold-cache paging after a reboot is not measured yet.

## Open items carried into M2

- E2 runtime validation with a real account (blocking for the PoC).
- Emoji asset licensing; until it's settled, keep `Ui::Emoji` disabled or substitute an OFL/CC-BY set.
- `/DEPENDENTLOADFLAG` hardening compatible with shared Qt (for example, signed DLLs plus `SetDefaultDllDirectories`).
- Cold-cache store benchmark; a leak run for the bridge.
- Encrypting `session.db`: whatsapp-rust's sqlite store now links SQLCipher (shared `libsqlite3-sys`). Keying it needs a hook in, or a wrapper around, `SqliteStore::open`.
