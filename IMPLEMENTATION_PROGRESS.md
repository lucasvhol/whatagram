# Whatagram — Implementation Progress (`IMPLEMENTATION_PROGRESS.md`)

**Authoritative specification:** [WHATAGRAM_ROADMAP.md.md](WHATAGRAM_ROADMAP.md.md)
**Implementation plan:** [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md)

---

## Phase 1 — Investigation & Planning (`COMPLETE`)
- Inspected the full local working tree (`81` modified files over `0697c1e`) and vendored `third_party/lib_ui` components.
- Established baselines:
  - Rust workspace (`cargo test --workspace --offline`): `1` `tz-cli` + `66` `tz-core` + `1` `tz-ffi` = `68` passed, `0` failed.
  - C++ build baseline: `out\extras-build\Whatagram.exe` / `out\build\app\RelWithDebInfo`.
- Authored [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md) with root-cause classifications, dependency graph, `lib_ui` reuse choices, Settings Capability Inventory & Gap Matrix, and per-phase acceptance gates.

---

## Phase 2 — Link Preview Pipeline & Composer Lifecycle (`COMPLETE`)

### What Changed
- **`app/SourceFiles/window/link_preview.h` & `.cpp`**:
  - Added HTTP status (`200..299` required before `previewStopped` early `</head>` abort counts as success), `Content-Type` (`text/html`, `application/xhtml+xml`), `cf-mitigated` header check, and `IsChallengeOrErrorResponse` classifier rejecting Cloudflare/Turnstile/CAPTCHA interstitial titles (e.g. `"Just a moment..."`) and never storing them in positive cache.
  - Added `AllowedAddress(QHostAddress)` + expanded `AllowedHost(QUrl)` (blocking loopback, RFC1918, CGNAT `100.64.0.0/10`, link-local `169.254.0.0/16`, IPv4-mapped IPv6, ULA `fc00::/7`, fe80::/10, multicast, obfuscated/octal/hex numeric IPv4) plus asynchronous `QHostInfo::lookupHost` DNS verification prior to fetch and on every redirect hop.
  - Fixed `FirstLink` to return the earliest occurring link in text and enforce domain-end boundaries (`foo.comrade` no longer matches `foo.com`).
  - Added `FindHeadEnd` skipping comments, `<script>`, and `<style>` blocks; replaced arbitrary `QHash` eviction with LRU eviction (`256` entries max), added positive cache TTL (`1800s`) and negative TTL (`120s` / `30s` transient), and added `LinkPreviewFetcher::Hub` for in-flight request deduplication with independent per-fetcher cancellation.
- **`app/SourceFiles/history/composer_preview.h` & `.cpp` + `history_widget.{h,cpp}` + `history_inner.cpp`**:
  - Extracted stateful per-chat `History::ComposerPreviewController` (`Idle`, `Pending`, `Ready`, `Failed`, `Suppressed`).
  - Enabled preview dismissal via `_previewCancel` in `Pending`, `Ready`, and `Failed` states; ignored late async callbacks after dismissal or conversation change; preserved suppression across non-URL edits and draft switches; reset suppression on send or full URL removal/replacement.
  - Fixed `Widget::send()` leaving `_previewBarShown = true` (bar now closes immediately on send), `Widget::showChat()` leaking preview state across chats, `Widget::startEdit()` waiting 700ms to hide the bar, and `History::Inner::makeItem` auto-hydrating previews onto outgoing (`fromMe`) messages whose preview was suppressed.
- **`core/tz-core/src/store/mod.rs`, `account.rs`, `examples/demo_archive.rs`, `core/tz-ffi/src/lib.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}`**:
  - Bumped SQLCipher `SCHEMA_VERSION` 24 -> 25 with idempotent `drafts.suppressed_preview` migration so deliberate preview suppression in drafts survives app restarts inside encrypted `archive.db`.
  - Extracted pure `build_text_message()` in `account.rs` and verified preview omission vs population in unit tests.
- **`CMakeLists.txt`, `app/CMakeLists.txt`, `app/Tests/link_preview_tests.cpp`**:
  - Enabled CTest (`enable_testing()`) and added `TelezapTests` (`LinkPreviewTests`) with local `QTcpServer` HTTP fixtures.

### Validation Results
- **Rust tests (`cargo test --workspace --offline`)**: `71 passed, 0 failed` (`1` `tz-cli`, `69` `tz-core` incl. `suppressed_preview_omits_metadata_while_keeping_url_text`, `enabled_preview_populates_extended_text_fields`, `migrates_v24_drafts_to_v25`, `drafts_save_clear_and_lift_their_chat`; `1` `tz-ffi`).
- **C++ build (`cmake --build D:\telezap\out\build --config RelWithDebInfo --target Telezap TelezapTests`)**: Exited `0`.
- **C++ tests (`ctest --test-dir D:\telezap\out\build -C RelWithDebInfo --output-on-failure`)**: `1/1 Test #1: LinkPreviewTests ................. Passed (0.09 sec)` (testing `FirstLink`, SSRF IP/host rejection, challenge/error rejection, `QTcpServer` 403 `"Just a moment..."` fixture, in-flight deduplication, cancel isolation, and full composer lifecycle).

### Known Limitations
- `QNetworkAccessManager` resolves DNS internally at socket connect time, so while `LinkPreviewFetcher::Hub` validates all `QHostInfo` addresses pre-request and on every redirect hop, strict socket-level IP pinning against TOCTOU DNS rebinding is bounded by Qt's stock `QNetworkAccessManager` API.
- `resetera.com` live behavior was not probed online during automated fixture tests; Cloudflare challenge rejection was verified via deterministic HTTP `403` + `cf-mitigated: challenge` + `"Just a moment..."` fixtures.

---

## Phase 3 — WhatsApp Audio, Sound Packs & Call Tones (`COMPLETE`)

### Asset Provenance & Blocker Recorded
- Inspected `https://github.com/aryanchoudharypro/whatSnap` at commit `2b2d3bc3f78c66a9e0b4a0bb3bc433816bde436e`:
  - `LICENSE` covers only `whatSnap.exe` (MIT) and `backend.exe` (GPLv3); `THIRD-PARTY-NOTICES.md` grants no redistribution license for the 18 WhatsApp-extracted `.ogg` files in `whatSnap/sounds/`.
  - Recorded the blocker in [PROVENANCE.md](third_party/Resources/PROVENANCE.md) and [THIRD_PARTY.md](THIRD_PARTY.md). Proprietary `.ogg` files are **not** bundled; clean-room synthesized distributable presets (`synth-bg`, `synth-current`, `synth-sent`, `synth-voice-send`, `synth-voice-next`, `synth-voice-end`, `synth-ringtone`, `synth-hangup`, `synth-alert-01`..`synth-alert-10`) plus local `.ogg`/`.wav`/`.mp3`/`.m4a`/`.flac` file import are used instead, never mislabeled as official WhatsApp recordings.
  - Adapted MIT-licensed ITU/country dialing-code ringback table and busy/call-waiting/reconnect/synthesized poor-connection tone generators from `whatSnap` `src/audio/ringback.rs` into [sound.cpp](app/SourceFiles/window/sound.cpp).

### What Changed
- **`app/SourceFiles/window/sound.h` & `.cpp`**:
  - Implemented centralized `SoundPack { Telegram, WhatsApp }`, `SoundEvent`, `SoundEventContext`, `SoundPreferences`, `ResolveSoundEvent(...)`, `TriggerSoundEvent(...)`, `SoundBackend` test boundary (`SetSoundBackendForTesting`), and rolling 5-second `(event, eventKey)` duplicate suppression.
  - Added WAV integrity checks (`ValidWavFile`) and `QMediaPlayer::errorOccurred` warning diagnostics.
- **`core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`, `core/tz-cli/src/main.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}`**:
  - Added `Event::OutgoingAck { chat, id, is_voice }` (`kEventOutgoingAck = 26`) emitted once when `handle_server_ack` transitions an `awaiting_ack` message to `SENT`.
- **`app/SourceFiles/window/call_panel.cpp`, `main_window.cpp`, `history/history_widget.cpp`, `window/settings_box.{h,cpp}`**:
  - Fixed `CallPanel::CallPanel` skipping initial `"incoming"` ringtone (`_state.state.clear()` before `update(state)`), added `~CallPanel()` `StopCallTone()` cleanup, wired self dialing-code country ringback (`_core->myJid()`) and `CallEnd` hangup event.
  - Updated `MainWindow::flushNotifications()` so active-chat focus still evaluates `SoundCoordinator` (silent under Telegram pack; plays `waCurrentSound` under WhatsApp pack when `wa_in_chat` is on, without desktop popups) and fixed `notifications/native` skipping incoming sound playback.
  - Wired `History::Widget::playNextAfter()` & `_continueId` playback to emit `VoiceSeqNext` and natural `VoiceSeqEnd`, and wired `_core->outgoingAcks()` to `MsgOutgoing` / `VoiceMsgOutgoing`.
  - Added pack-aware sound UI and independent `notifications/wa_*` preference keys in `SettingsBox::Page::Notifications` & `Page::SoundChoice`.
- **`app/Tests/sound_tests.cpp` & `app/CMakeLists.txt`**:
  - Added `TelezapSoundTests` (`SoundTests`).

### Validation Results
- **Rust tests (`cargo test --workspace --offline`)**: `72 passed, 0 failed` (`1` `tz-cli`, `70` `tz-core` incl. `server_ack_emits_outgoing_ack_once_per_message`, `1` `tz-ffi`).
- **C++ build (`Telezap`, `TelezapTests`, `TelezapSoundTests`)**: Exited `0`.
- **C++ tests (`ctest --test-dir D:\telezap\out\build -C RelWithDebInfo --output-on-failure`)**: `2/2` passed (`LinkPreviewTests` `0.06s`, `SoundTests` `0.06s`).

---

## Phase 4 — Operational Feedback Architecture & Error Hygiene (`COMPLETE`)

### What Changed
- **`core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`, `core/tz-cli/src/main.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}`**:
  - Replaced misleading `Event::Error` emissions in `Input::Downloaded` (extracted `Worker::handle_downloaded`) and `Command::SyncWithPhone` with typed `Event::MediaFailed { chat, id, permanent }` (`kEventMediaFailed = 27`) and `Event::SyncStatus { kind, active, ok, text }` (`kEventSyncStatus = 28`).
  - Added Rust unit test `media_download_failures_emit_structured_events_without_error_toasts`.
- **`app/SourceFiles/window/feedback.h` & `.cpp`, `app/Tests/feedback_tests.cpp`, `app/CMakeLists.txt`**:
  - Implemented `Window::FeedbackController` + `ShowFeedbackToast` + `PresentFeedbackToast` using `lib_ui` bottom-anchored `Ui::Toast::Config` (`RectPart::Bottom`, in-place replacement via `base::weak_ptr<Ui::Toast::Instance>`), category cooldowns, batch error coalescing, unique `(chat, id)` media download failure aggregation, and independent `ConnectionKind` + history/phone sync state tracking.
  - Added `TelezapFeedbackTests` (`FeedbackTests`) verifying classification, cooldown throttling, media failure deduplication/coalescing, retry clearing, batch coalescing, and concurrent connection/sync states.
- **`app/SourceFiles/window/main_window.{h,cpp}`, `history/history_inner.{h,cpp}`, `history/history_widget.cpp`, `window/shared_media_box.{h,cpp}`, and all UI callers**:
  - Replaced `_searchPlaceholder` status text hijacking with a dedicated persistent 26px dialogs-footer status strip visible in narrow, archive, search, and status modes while keeping `_searchPlaceholder` cleanly `"Search"`.
  - Fixed media auto-download retry loops by recording failed IDs in `History::Inner::_failedMedia` and `SharedMediaBox::_failedDownloads`, showing a subtle alert cue on failed items, and clearing failure state on explicit click-to-retry.
  - Replaced routine centered `Ui::Toast::Show` call sites across 10 UI modules with bottom-anchored `Window::ShowFeedbackToast` / `FeedbackController`, and coalesced `PrepareBatchAsync` per-file failures.

### Validation Results
- **Rust tests (`cargo test --workspace --offline`)**: `73 passed, 0 failed` (`1` `tz-cli`, `71` `tz-core`, `1` `tz-ffi`).
- **C++ build (`Telezap`, `TelezapTests`, `TelezapSoundTests`, `TelezapFeedbackTests`)**: Exited `0`.
- **C++ tests (`ctest --test-dir D:\telezap\out\build -C RelWithDebInfo --output-on-failure`)**: `3/3` passed (`LinkPreviewTests` `0.46s`, `SoundTests` `0.12s`, `FeedbackTests` `0.05s`; total `0.68s`).

---

## Phase 5A — Shared Media Data, Indexing & Navigation Architecture (`COMPLETE`) + User-Requested Improvements

### What Changed
- **`core/tz-core/src/media.rs` & `core/tz-core/src/content.rs`**:
  - Parsed `VideoMessage.gif_playback` into `MediaMeta::gif` and exposed `media_gif` through `tz-ffi` / `Bridge::Media::gif`.
  - Added `extract_links` & `contains_link` supporting HTTP(S), `www.`, and bare domain links across both text messages and media captions while excluding filenames (`report.pdf`), version strings, and email addresses.
- **`core/tz-core/src/store/mod.rs`**:
  - Bumped SQLCipher `SCHEMA_VERSION` from `25` to `26`, adding `shared_media_index(chat, category, ts, seq, msg_id)` with covering cursor/chronological indexes (`shared_media_cursor`, `shared_media_chrono`) and partial `group_members_lid` index.
  - Added v25 -> v26 migration (`rebuild_shared_media_index`) and synchronous index maintenance across `upsert_message`, `edit_or_stub`, `edit_message`, `revoke_message`, `delete_for_me`, `clear_chat`, `delete_chat`, and `merge_lid`.
  - Fixed `merge_lid` to reconcile `group_members`, `receipts`, `poll_votes`, and `shared_media_index` across PN/LID merges.
  - Added `Reader::shared_category_counts`, keyset-cursor `Reader::shared_media_page`, `Reader::shared_media_months`, and windowed `Reader::chat_media_window`.
  - Added `Store::recent_user_chats` + `Worker::watch_recent_presences` so the chat list shows online dots before opening chats.
- **`core/tz-core/examples/store_bench.rs`**:
  - Added shared-media benchmarks at `n=100`, `1,000`, `10,000`, and `25,000` rows (`counts=3.947ms`, `page1=0.104ms`, `mid_page=0.080ms`, `win101=0.075ms` at `n=25,000`).
- **User-requested improvements**:
  - Bundled `sounds/telegram/*` and `sounds/whatsapp/*` into `telezap_user_sounds`, added `SoundPack::Custom`, hid per-event customization under `Telegram`/`WhatsApp` packs, and exposed full Telegram+WhatsApp+file customization under `Custom`.
  - Enabled automatic `fetchChatInfo` and sparse-chat `requestOlderFromPhone(false)` on chat open while keeping manual sync/load buttons as fallbacks.
  - Replaced regex `ReadMetadata` in `link_preview.cpp` with O(N) `<meta>` scanning, added YouTube oEmbed fallback and HTTP/1.1 compat retry for sites like `resetera.com` and `youtube.com`.
  - Moved 1:1 contact `Seen`/`Delivered` receipt row to the top of the message context menu without an expanding submenu (clicking opens `MessageInfoBox`).

### Validation Results
- **Rust tests (`cargo test --workspace --offline`)**: `80 passed, 0 failed` (`1` `tz-cli`, `78` `tz-core`, `1` `tz-ffi`).
- **C++ build (`Telezap`, `TelezapTests`, `TelezapSoundTests`, `TelezapFeedbackTests`)**: Exited `0`.
- **C++ tests (`ctest --test-dir D:\telezap\out\build -C RelWithDebInfo --output-on-failure`)**: `3/3` passed (`LinkPreviewTests` `0.07s`, `SoundTests` `0.08s`, `FeedbackTests` `3.40s`).


### Phase 4 closeout

- Batch failures for 150 ms before showing a native toast. Update the same toast as distinct failures arrive and confirmed cache writes clear them. Deduplicate by chat and message ID, cap each batch at 256 tracked failures, and expire it after 12 idle seconds. Keep one visible operational toast and bound the cooldown history.
- Route offline and invalid download requests through the same typed events as transfer failures. Quiet prefetch ends any visible progress without an operational toast. Chat and gallery keep failed items out of the paint-driven download path and offer explicit retry. The viewer remembers failed items while browsing.
- Keep connection and sync on separate footer rows and reserve the full footer width when the sidebar is collapsed. Track older-message requests through the existing chat timer. Allow one phone-settings sync at a time and ignore completions from cancelled requests.
- Rebuilt `Telezap` and all three C++ test targets in `RelWithDebInfo`. CTest passed 3/3 with Qt offscreen. The feedback suite verified 15-, 100-, and 300-item bursts, in-place updates, cache recovery, and positioning above a changing bottom inset. The offline Rust workspace suite passed 78 tests, including preflight failure, quiet completion, and stale phone sync cases.
- The final offscreen app smoke passed six scenarios covering the composer, gallery, unavailable-media viewer, collapsed archive, search, and the synthetic incoming notification popup. The two withheld album photos each produced one failed attempt. Repainting the chat and opening the gallery produced no additional attempts. The gallery retained both retry badges, and the feedback toast cleared the composer and viewer controls.

Live linked-device acceptance still needs actual connection transitions, a phone sync, and a successful retry over WhatsApp.

### Phase 5A handoff

The existing working tree included schema v26, the shared-media index, and cursor queries. Moved the C++ `Anchor` declaration before the shared-media structures that use it so the Phase 4 checkout could build.

## Phase 5A — Shared media data and navigation foundation

- Archive schema v27 adds a message lookup index and transactional category counts. Migration repairs stale index rows from v26 and initializes counts. Reads exclude expired rows even before the worker purges them, and merging a LID into a phone-number chat keeps category entries for the surviving messages.
- Shared-media pages use an exclusive timestamp and sequence cursor. Combined visual media and files/audio merge ordered results across their categories. File search matches captions and available filenames, and calendar selection seeks directly by date with paging in both directions.
- The gallery uses lightweight summaries for each page and reads full messages when opening a viewer. Point changes update open lists and counts. Cached audio tags and covers load in the background for visible rows.
- The viewer keeps up to 49 message IDs around the current item, refreshes the window near either edge, and bounds thumbnail work. It shows the position and total when the window is known to contain the full set.
- Docked and overlay profiles emit the same category request. The main window owns the gallery and wires its actions, so the gallery can outlive the profile that launched it.

The counts describe available archive history. The archive has no authoritative full-account media total. The Phase 5B handoff is the profile category request and the bridge’s cursor and summary APIs. Phase 5B still owns the dedicated layouts, separate category entry points, and user-facing search controls.

### Shared-media benchmark

Ran the release `store_bench --shared-only` on Windows with 120 warm reads per query. Times are p95 in milliseconds.

| Indexed messages | Counts | First page | Deep page | Date jump | File search | Viewer window |
| ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| 100 | 0.022 | 0.069 | 0.074 | 0.074 | 0.051 | 0.135 |
| 1,000 | 0.020 | 0.100 | 0.079 | 0.110 | 0.089 | 0.164 |
| 10,000 | 0.024 | 0.077 | 0.135 | 0.136 | 0.100 | 0.207 |
| 25,000 | 0.014 | 0.076 | 0.110 | 0.111 | 0.066 | 0.149 |

### Validation

- Rebuilt the `RelWithDebInfo` app and C++ test targets. All 3 CTest suites and all 80 offline Rust tests passed.
- Passed 9 offscreen smoke scenarios with synthetic archives, including the gallery, viewer, files, links, and voice lists. The gallery preserved both offline failure badges without re-requesting either photo.

## Phases 5B, 5C, and 6 — Shared Media UI, Viewer Sync, and Profiles

- **Profiles (`InfoBox`, `InfoColumn`, `MainWindow`):** Added profile navigation stack (`pushChat`/`popChat`, back button, `Escape` pop) in both `InfoBox` and `InfoColumn` so `"View profile"` from any group member (ordinary or admin) opens their profile in-place. Added 1:1 presence (`watchPresence`/`presence` with `online` / `LastSeenText`), guarded the `"Mobile"` row behind `@s.whatsapp.net` (no `@lid` leak), upgraded shared-media counts to all 8 discrete categories (`Photos`, `Videos`, `GIFs`, `Files`, `Links`, `Audio`, `Voice`, `Polls`) plus `CommonGroups`, deduplicated group members by canonical JID and canonical self-check, and added a live `Ui::InputField` member search filter for groups with 9+ members.
- **Shared Media (`SharedMediaBox`, `LayerPanel`):** Widened the panel to `520..760` px, added `Ui::PillTabs` category switcher tabs and debounced `Ui::InputField` search for `Files`, `Links`, `Audio`, `Voice`, and `Polls` passed into `sharedMediaPage(..., query)`, added discrete `Photos`, `Videos`, `GIFs`, `Audio`, and `Polls` views with `GIF` badges, moved `ReadAudioMetadata` onto `QThreadPool::globalInstance()`, bounded both `thumb` and `preview` in LRU eviction (`kRetainedPreviews = 48`), added a 120 ms scroll-settle gate before auto-downloading uncached originals, and added `restoreViewedItem(id)` anchor sync.
- **Media Viewer (`MediaView`, `MainWindow`):** Passed `categoryMask` from `SharedMediaBox` into `MediaView` and `chatMediaWindow` so stepping respects discrete categories, wired live `messagesChanged()` window refreshes, capped active `ReadVideoPreview` strip extractors at 2, and emitted `closedAt(id)` so closing the viewer restores the `SharedMediaBox` scroll anchor while `"Show in Chat"` closes `SharedMediaBox`.
- **Validation:** Rebuilt `Telezap`, `TelezapTests`, `TelezapSoundTests`, and `TelezapFeedbackTests` in `RelWithDebInfo` with 0 errors and passed `3/3` CTest suites (`LinkPreviewTests`, `SoundTests`, `FeedbackTests`).

## Phase 7A — Settings Overhaul, Audio/Video Devices, and Power Integration

- **Settings Reorganization & Search (`SettingsBox`, `MainWindow`, `account_boxes`):** Added live `Ui::InputField` search filtering on `SettingsBox::Page::Main`, retired `Page::Extras` and `PrivacyBox` (rehoming `Screen privacy` sub-toggles and `Sync group reads when read receipts are off` into `Page::Privacy`, `Format as you type` into `Page::Chats`, and `Check for updates` into `Page::Advanced`), routed `MainWindow::showPrivacy()` directly to `SettingsBox::openPrivacy()`, and corrected `ShortcutsBox` mute shortcut to `Ctrl+Alt+M`.
- **Notifications, Data, Audio/Video, and Battery:** Added notification sound volume slider (`notifications/volume`, wired into `sound.cpp`), custom download folder & ask-before-save settings (`data/download_path`, `data/ask_download_path`, wired into `MediaView::save()`), `Page::SpeakersAndCamera` using `QMediaDevices` with live RAII `QAudioSource` microphone meter and `QCamera`+`QVideoSink` preview, and `Page::BatteryAndAnimations` with granular sticker/GIF/chat-effects toggles and Windows `GetSystemPowerStatus` battery-saver reduction.
- **Validation:** Rebuilt `Telezap` and all 3 CTest targets in `RelWithDebInfo` with 0 errors; `3/3` CTest suites passed.

## Phase 7B — Branding, Theme Polish, and Attribution

- **Main Menu Attribution (`MainMenu`):** Replaced left-aligned version lines with centered `Whatagram Desktop · v...`, clickable `Made by @lucasvhol` (`https://github.com/lucasvhol`), and clickable `[GitHub] GitHub` (`https://github.com/lucasvhol/whatagram`) with hover underline and octocat icon.
- **Themes & Palette (`Theme`, `SettingsBox`, `Background`):** Renamed `WhatsApp Dark` / `WhatsApp Light` labels to `Emerald Night` / `Emerald Day` while preserving enum values and `settings.ini` keys, converted `ApplyColors()` to two-pass literal-then-alias resolution so `Overlay()` overrides resolve cleanly, expanded `kWhatsAppLight` to eliminate Telegram-blue leaks, darkened `Greener()` outgoing bubble lightness (`msgOutBg*`) to preserve WCAG AA contrast in `Night Green`, and subscribed `Background::State` to `style::PaletteChanged()`.
- **Validation:** Added `TelezapThemeTests` (`app/Tests/theme_tests.cpp`) testing theme round-trip, `PaletteChanged()`, `Overlay` alias resolution, and WCAG contrast across all 5 themes. Rebuilt `Telezap` and passed `4/4` CTest suites (`LinkPreviewTests`, `SoundTests`, `FeedbackTests`, `ThemeTests`).

## Phase 8 — Final Audit & Verification

- **Rust workspace tests:** `cargo test --manifest-path core/Cargo.toml --workspace --offline` passed **80/80** tests (`1` `tz-cli`, `78` `tz-core`, `1` `tz-ffi`).
- **C++ build & tests:** `Telezap` (`D:\telezap\out\extras-build\Whatagram.exe`) built cleanly in `RelWithDebInfo`; `ctest --test-dir D:\telezap\out\build -C RelWithDebInfo --output-on-failure` passed **4/4** suites (`LinkPreviewTests`, `SoundTests`, `FeedbackTests`, `ThemeTests`).
- **Media self-check:** `Whatagram.exe --check-media` exited with code `0`.
- **Installer packaging:** `pwsh installer/build-installer.ps1 -SkipBuild` stopped at WiX Toolset v3 prerequisite check (`heat.exe` not installed on this machine).




