# Whatagram — Master Implementation Plan (`IMPLEMENTATION_PLAN.md`)

**Authoritative specification:** [WHATAGRAM_ROADMAP.md.md](WHATAGRAM_ROADMAP.md.md)
**Baseline date:** 2026-11-30
**Base commit:** `0697c1e8a97c5f2df3bbb1df7ef664b505466fcc` (`Release Whatagram 1.2.0`) + extensive unpushed local working-tree changes (`81` modified files, `+11000 / -1915` lines, plus `third_party/lib_ui/ui/widgets/fields/input_field.cpp` `+9/-2`, `app/SourceFiles/ui/box_chrome.{h,cpp}`, `docs/zapfastx-parity.md`).

> **Session Execution Contract:**
> - Each phase below is designed to be executed in a **fresh agent session** with zero hidden assumptions.
> - Do **not** reset or discard existing unpushed local changes in `D:\telezap`.
> - Before finishing any implementation phase, build the C++ application, run the Rust and C++ tests for that phase, verify packaging if touched, and update `IMPLEMENTATION_PROGRESS.md` with exact changes, test outputs, design decisions, and handoff notes.

---

## 1. Local Architecture, Unpushed Baseline & Audit Summary

### 1.1 Runtime & Build Architecture
- **Frontend (`app/`)**: C++20 / Qt 6.12.1 (`Qt6::Multimedia`, `Qt6::MultimediaWidgets`, `Qt6::Network`, `Qt6::CorePrivate`), Telegram Desktop's vendored `desktop-app::lib_ui`, `lib_base`, `lib_crl`, `lib_rpl`, `lib_qr` (pinned to `tdesktop` `1fdd0ea143accc8b5d917e95144cfc5f73e06395`), `Opus::opus`, `Ogg::ogg`, `rlottie::rlottie`. Entry point: `app/SourceFiles/main.cpp` (`ApplicationName = "Whatagram"`, `ApplicationVersion = "1.2.0"`, data directory `%LOCALAPPDATA%\Telezap`).
- **Backend (`core/`)**: Rust workspace (`tz-core`, `tz-ffi`, `tz-cli`) built into `tz_ffi.lib` via Corrosion (`v0.6.1`). Uses `whatsapp-rust` (`rev=d602a699`), SQLCipher (`rusqlite` / `sqlcipher-src` v4.20.0, schema v24 in `core/tz-core/src/store/mod.rs`), encrypted chunked media cache (`core/tz-core/src/media.rs`), `cpal` + `openh264` for 1:1 voice/video calls (`core/tz-core/src/calls.rs`, `video.rs`), and `cxx` bridge (`core/tz-ffi/src/lib.rs` <-> `app/SourceFiles/bridge/bridge.{h,cpp}`).
- **Resources & Packaging**: `app/CMakeLists.txt` embeds `/themes` and `/sounds` via `qt_add_resources`, runs `windeployqt.exe` post-build (deploying Qt6 + FFmpeg `avcodec-63.dll` / `avformat-63.dll` / `avutil-61.dll` / `ffmpegmediaplugin.dll`), and `installer/build-installer.ps1` + `installer/whatagram.wxs` build `dist/Whatagram-<Version>-x64.zip` and per-user MSI via WiX Toolset v3.

### 1.2 Established Baselines (Verified 2026-11-30)
- **Rust test suite (`cargo test --workspace --offline`)**:
  - `tz-cli`: **1 passed** (`soak_tracks_acks_echoes_and_duplicates`).
  - `tz-core`: **66 passed** (`account`, `actions`, `calls`, `content`, `media`, `store`, `video`).
  - `tz-ffi`: **1 passed** (`stable_release_metadata_is_compared_numerically`).
  - **Note on sandboxed builds**: Existing `D:\telezap\core\target` and `D:\telezap\out\build` files were created outside Low-integrity sandboxes, so `cargo test` in sandbox requires `--target-dir <writable-dir>` (or unsandboxed execution), and `cmake --build out\build --config RelWithDebInfo` requires writable access to `out\build` / `out\vcpkg_installed` (plus `D:\Qt\6.12.1` and `D:\tools\vcpkg`).
- **C++ test suite**: **None currently exists** (no `ctest` or Qt Test target in `CMakeLists.txt` or `app/CMakeLists.txt`). `Window::ParsePreview` in `app/SourceFiles/window/link_preview.h:40` has a comment `(exposed for testing)` without a harness yet.
- **Prebuilt binary baseline**: `out\build\app\RelWithDebInfo\Whatagram.exe` (`45,367,808` bytes, 2026-11-30) is present.
- **`store_bench.rs` baseline**: Currently benchmarks `messages_before`, `messages_around`, and `chat_list` on 500k rows; does **not** yet benchmark `shared_counts`, `shared_media`, `chat_media_ids`, or `common_groups`.

### 1.3 Status Classification of Roadmap Work Items (vs Local Working Tree)

| # | Roadmap Work Item | Local Status | Confirmed Root Causes & Remaining Gaps |
|---|---|---|---|
| **3.1** | Link preview metadata & challenge handling | **Partial / Broken** | Local diff added `kBrowserUa`, `DecodeHtml`, `PreviewCache` (256 slots), `CheckRedirects` on images, `bareRe`, and early abort on `</head>`. **Critical bug:** `readyRead` aborts with `previewStopped=true` on `</head>`, and `finished()` treats `stopped` as `ok=true` **without checking HTTP status code (`403`/`429`/`503`), `Content-Type`, or challenge markers (`"Just a moment..."`, `cf-mitigated`, Turnstile/CAPTCHA)**—and positively caches challenge pages indefinitely. `AllowedHost` also lacks DNS-resolution/rebinding checks and CGNAT/octal/IPv6-any checks; `PreviewCache` has no positive TTL or in-flight dedup; `FirstLink` checks `explicitRe` across whole text before `bareRe`. |
| **3.2** | Preview removal & composer lifecycle | **Partial / Broken** | Local diff wired `_previewCancel` -> `_previewFetcher->cancel()`, slide animation (`_previewBarShown`), and `FirstLink` mismatch check. **Critical bugs:** (1) `Widget::send()` never resets `_previewBarShown = false`, leaving the preview bar stuck open after sending; (2) `Widget::showChat()` never resets/cancels `_previewTimer`, `_previewFetcher`, `_previewUrl`, `_linkPreview`, `_previewBarShown`, or scopes `_previewDismissed` per chat; (3) no dismissal during pending/failed states; (4) `Inner::makeItem` auto-hydrates suppressed previews locally on sent messages; (5) `_previewDismissed` is global, un-normalized, un-persisted in drafts, and never cleared on send or full URL removal. |
| **4** | WhatsApp sound integration | **Partial / Broken** | Local diff added 5 clean-room synthesized WAVs (`whatsapp*`), `AudioSound()`, `VideoSound()`, and `playIncomingSound()`. **Defects & gaps:** (1) `CallPanel` ctor sets `_state(state)` before `update(state)`, so `if (_state.state != was)` is false and **incoming call ringtone never plays**; (2) `notifications/native` branch skips `playIncomingSound()`; (3) zero `whatSnap` `.ogg` assets or provenance/license verification; (4) no sound pack architecture (`Telegram` vs `WhatsApp` behavioral fidelity, active-chat `message_current.ogg` vs `message_background.ogg`, intentional silence); (5) no `msg_outgoing`, `voice_msg_outgoing`, `voice_seq_next`, `voice_seq_end`, `call_end`, or `ringback.rs` country/busy/waiting/reconnect tones; (6) `PresetSoundUrl` skips corrupted 0-byte cache files. |
| **5.1** | Application-wide operational feedback | **Partial / Broken** | Local diff added `MediaView` inline progress + `"Download failed · Click to retry"` (`retryRect()`). **Critical bugs:** (1) **All 55 `Ui::Toast::Show` sites** use the 2-arg centered overload (`RectPart::None`), and `lib_ui` `Toast::Manager` has no dedup/coalescing/stacking; (2) Rust emits untyped `Event::Error` for errors, `SyncWithPhone` success, and every non-quiet download failure; (3) `History::Inner::setProgress` and `SharedMediaBox::mediaProgress` erase failed IDs from `_requested`/`_requestedDownloads` on `done < 0`, causing an **infinite repaint-retry-toast storm**; (4) `MainWindow::setConnectionStatus` overloads `_searchPlaceholder`, vanishing when narrow/archived/typing and clobbering `syncProgress` vs `Link` state. |
| **5.2** | Native Telegram-style profile & shared media | **Partial** | Local diff added `InfoColumn` + `InfoContent` (`SendMessage`, `fetchFullPicture`, `HoverAnimator`), `SharedMediaBox` (+704 lines: date sections, sticky header, calendar jump-to-date, video first-frame preview, 4-decode cap, audio metadata/cover art), and `MediaView` (+902 lines: `QVideoSink`, filmstrip, zoom/rotate, retry). **Gaps:** (1) `SharedMediaBox` is still a narrow modal (`380x420`, fixed 3 cols), lacks responsive grid, dedicated Photos/Videos/Audio/GIFs/Polls/Files/Links views, search, and in-column/overlay navigation; (2) **Backend**: `shared_counts` runs **4 full-chat table scans** on UI thread, `shared_media` uses `OFFSET` (O(N) + duplicates/skips under concurrent writes), `Links` misses captions, `gif_playback` unparsed; (3) `MediaView` loads all `chatMediaIds` eagerly, reverses gallery order, leaves `SharedMediaBox` open on "Show in Chat", uncapped `ensureStripThumbs()` `QMediaPlayer`s; (4) synchronous `ReadAudioMetadata` and UI-thread `QMediaPlayer` in `ReadVideoPreview`. |
| **5.3** | Group participant profile access | **Outstanding** | `MainWindow::showInfo(jid)` already works for arbitrary JIDs, but `InfoContent::memberClicked` only opens chat (non-admin/owner) or admin menu (admin) with **no `"View Profile"`**, no member search/filter, no profile back-stack, `group_members` is omitted by `Store::merge_lid()`, and `member.jid == _me` fails across PN/LID. |
| **5.4** | Branding & project attribution | **Outstanding** | `MainMenu` (`main_menu.cpp:176-180`) and `SettingsBox` (`settings_box.cpp:1110,1697`) only show name + dynamic version. Missing the two centered clickable lines (`Made by @lucasvhol`, `[GitHub icon] GitHub`) and GitHub icon asset. |
| **5.5** | Emerald themes & fidelity audit | **Partial** | `WhatsAppDark` & `WhatsAppLight` exist (`theme.cpp`), local diff added `RefreshAppearance()` and `kModernDark`/`kModernLight`. **Gaps:** Still labeled `"WhatsApp Dark"`/`"WhatsApp Light"` (`settings_box.cpp:1286-1287`), `kWhatsAppLight` leaves ~50+ Telegram-blue/light-contrast tokens un-overridden (e.g. `dialogsUnreadFg` white on `#25d366`, `filterInputBorderFg` `#54c3f3`, `msgInShadow`, `historyUnreadBarFg`), `Overlay()` triggers eager alias misses, and zero app widgets subscribe to `style::PaletteChanged()`. |
| **5.6** | Native settings architecture & parity | **Partial** | `SettingsBox` already has `Main`, `Notifications`, `Chats`, `Data`, `Advanced`, `Privacy`, `PrivacyChoice`, `SoundChoice`, and local `Extras` (`settings_box.cpp`). **Gaps:** Uses custom-painted rows instead of native `lib_ui` `Ui::SettingsButton` / `Ui::BoxContentDivider` / `Ui::FlatLabel` / `Ui::VerticalLayout`; `Page::Extras` scatters settings across categories; `PrivacyBox` in `account_boxes.cpp` duplicates `Page::Privacy`; `ShortcutsBox` lists wrong shortcut (`Ctrl+Shift+M` vs `Ctrl+Alt+M`); missing settings search, unified My Account page, Speakers & Camera page, Battery & Animations controls, download path/desktop options, and audio/call controls. |

---

## 2. Native Telegram Desktop (`lib_ui`) Reuse Strategy

All of the following components are **already compiled into `desktop-app::lib_ui`** (`third_party/lib_ui/ui/`) and **must be reused** instead of writing custom paint/hit-test/animation code:

| `lib_ui` Component | Header in `third_party/lib_ui/ui/` | Reuse Target in Whatagram |
|---|---|---|
| `Ui::Toast::Show` / `Config` (`attach = RectPart::Bottom`, `addToAttachSide`, `title`, `text`, `content`, `infinite`) | `ui/toast/toast.h` | **Phase 4**: Anchor bottom operational toasts and aggregated error summaries without dead-center overlays. |
| `Ui::SettingsButton`, `Ui::ToggleView` | `ui/widgets/buttons.h`, `ui/widgets/checkbox.h` | **Phase 5B, 7A**: Replace custom-painted rows/toggles in `SettingsBox` and `InfoContent` action rows with native ripple + switch + right-side value label + accessibility role (`QAccessible::Role::Switch`). |
| `Ui::FlatLabel` (`ClickHandlerHost`) | `ui/widgets/labels.h` | **Phase 4, 5B, 7A, 7B**: Rich-text helper descriptions, clickable `@lucasvhol` / GitHub attribution, file/link metadata rows, and empty-state labels. |
| `Ui::BoxContentDivider` | `ui/widgets/box_content_divider.h` | **Phase 5B, 7A**: Native section dividers with top/bottom inner shadows. |
| `Ui::PillTabs` | `ui/widgets/pill_tabs.h` | **Phase 5B**: Category switcher tabs (`Media`, `Files`, `Links`, `Audio`, `Voice`, `GIFs`, `Polls`, `Common Groups`) inside spacious profile/shared media view. |
| `Ui::VerticalLayout`, `Ui::SlideWrap<T>`, `Ui::FadeWrap<T>`, `Ui::PaddingWrap<T>` | `ui/wrap/*.h` | **Phase 4, 5B, 7A**: Collapsible conditional settings (e.g. pack-specific sound options, scale slider, banner show/hide) and structured pages without manual pixel Y math. |
| `Ui::ScrollArea` / `Ui::ElasticScroll` | `ui/widgets/scroll_area.h`, `elastic_scroll.h` | **Phase 5B, 7A**: Smooth scrolling with state/position preservation across page push/pop. |
| `Ui::BoxContent`, `Ui::GenericBox`, `Ui::LayerStackWidget` / `Ui::SeparatePanel` | `ui/layers/generic_box.h`, `ui/widgets/separate_panel.h` | **Phase 5B, 7A**: Spacious adaptive profile/gallery container or layered overlay with native back/search/menu chrome (replacing fixed `380x420` `LayerPanel` modals). |
| `Ui::BoxShadow`, `Ui::SpoilerAnimation` | `ui/widgets/shadow.h`, `ui/effects/spoiler_mess.h` | **Phase 4, 5B, 7A**: Consistent shadows and screen-privacy/kept-deleted covers. |
| `Ui::NumberInput` / `Ui::PasswordInput` / `Ui::InputField` | `ui/widgets/fields/*.h` | **Phase 5B, 7A**: Settings search bar, shared-media/member filter input, optional local passcode lock. |
| `style::PaletteChanged()` | `ui/style/style_core.h` | **Phase 7B**: Subscribe cached pixmaps/icons/custom colors so theme switches update live without stale caches. |

**Existing Whatagram utilities to preserve & reuse:**
- `Ui::Telezap::PaintBoxSurface`, `PaintPanelShadow`, `PaintEdgeShadow`, `HoverAnimator`, `RowRipple` (`app/SourceFiles/ui/box_chrome.{h,cpp}`)
- `Ui::Telezap::FadeInLayer`, `FadeOutLayer` (`app/SourceFiles/ui/fade.{h,cpp}`)
- `Ui::Telezap::ReadMediaPreview`, `ReadAudioMetadata`, `PaintInitialsUserpic`, `FallbackTitle` (`app/SourceFiles/ui/helpers.{h,cpp}`)
- `Window::AutoDownload` (`app/SourceFiles/window/auto_download.{h,cpp}`)

**Upstream Reference Boundaries (`tdesktop`, `whatSnap`, `zapfast`, WhatsApp Web):**
- Adapt upstream Telegram patterns (`Telegram/SourceFiles/info/`, `settings/`, `settings_codes.cpp`, `window/notifications_manager.cpp`) to Whatagram's `Bridge::Core` + `lib_ui`; **never** import Telegram MTProto/session/account/Premium/Stars/Telegram-bot code.
- Maintain clean-room / provenance boundaries: pin source commits in `third_party/Resources/PROVENANCE.md` and `THIRD_PARTY.md`, keep GPL-3.0-or-later compliance, and verify third-party audio asset redistribution rights before bundling.

---

## 3. Phase Dependency Graph

```text
[Phase 1: Investigation & Planning (THIS DOCUMENT — COMPLETE)]
   │
   ├──▶ [Phase 2: Link Preview Pipeline & Composer Lifecycle]  (independent)
   │
   ├──▶ [Phase 3: WhatsApp Audio, Sound Packs & Call Tones]     (independent)
   │
   └──▶ [Phase 4: Application-Wide Operational Feedback]        (independent)
           │
           ▼
        [Phase 5A: Shared Media Data, Indexing & Navigation Architecture]
           │
           ▼
        [Phase 5B: Unified Profiles & Spacious Category Browsers]
           │
           ├──▶ [Phase 5C: Media Viewer, Scalability & Failure Integration]
           │       │
           │       ▼
           └──▶ [Phase 6: Group Participant Profiles & Identity Resolution]
                   │
                   ▼
        [Phase 7A: Native Settings Audit, Organization & Capability Parity]  ◀── (consolidates Phase 3, 4, 5, 6 settings)
                   │
                   ▼
        [Phase 7B: Branding Attribution & Emerald Theme Fidelity Audit]     ◀── (audits final UI incl. Phase 5 & 7A)
                   │
                   ▼
        [Phase 8: Independent Final Regression, Performance & Packaging Audit]
```

*Note on parallelism / flexibility:* Phases **2**, **3**, and **4** have disjoint primary files and can be executed in any order (or in parallel branches if desired), except Phase 5A/5C depend on Phase 4's operational feedback API, Phase 7A consolidates settings introduced by Phases 3–6 (and may optionally be split into two sub-sessions: **7A-1** Core Infrastructure + Search + Extra Relocation + Notifications/Chats/Privacy, and **7A-2** Account/Folders/Data/Advanced/Speakers & Camera/Battery & Animations), and Phase 7B audits all finalized UI surfaces before Phase 8.

---

## 4. Phase-by-Phase Execution Specifications

---

### Phase 2 — Link Preview Pipeline & Composer Lifecycle (Roadmap §3)

#### 2.1 Context & Entry State
- **Predecessor:** Phase 1 complete. No code changes yet from this roadmap cycle.
- **Already implemented locally:** `kBrowserUa`, `DecodeHtml` charset sniffing, `ReadMetadata`, `PreviewCache` (`QHash`, 256 max, 300s negative cache), `CheckRedirects` on page & image, `bareRe`, `_previewCancel` -> `_previewFetcher->cancel()`, slide animation (`_previewBarShown`), `FirstLink` mismatch check in callback, background incoming hydration (`_hydrateFetcher`), `content.rs` `PreviewType::IMAGE`.
- **Critical defects to fix:**
  1. `readyRead` aborts on `</head>` with `previewStopped=true` and `finished()` ignores HTTP status (`403`/`429`/`503`) and `Content-Type`, positively caching Cloudflare `"Just a moment..."` indefinitely.
  2. `AllowedHost()` does string-only checks (vulnerable to DNS rebinding / private IP resolution / CGNAT / non-canonical IP literals).
  3. `Widget::send()` never sets `_previewBarShown = false`, trapping the preview bar open after send.
  4. `Widget::showChat()` leaks `_previewTimer`, `_previewFetcher`, `_previewUrl`, `_linkPreview`, `_previewBarShown`, and global `_previewDismissed` across chats.
  5. Pending/failed states lack dismissal UI; `Inner::makeItem` auto-hydrates suppressed previews on sent messages.

#### 2.2 Dependencies
- **None** (independent of Phases 3–8).

#### 2.3 Affected Components & Files
- `app/SourceFiles/window/link_preview.h`, `link_preview.cpp`
- `app/SourceFiles/history/history_widget.h`, `history_widget.cpp`
- `app/SourceFiles/history/history_inner.h`, `history_inner.cpp`
- `app/SourceFiles/bridge/bridge.h`, `bridge.cpp`
- `core/tz-core/src/store/mod.rs` (if persisting per-chat suppressed preview URL with draft, or keeping per-chat in-memory state + draft policy), `core/tz-core/src/content.rs`, `core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`
- `CMakeLists.txt` / `app/CMakeLists.txt` (add lightweight C++ unit/fixture test target using `Qt6::Test` or standalone console test binary)

#### 2.4 Architectural Decisions & Reuse
- Keep native `QNetworkAccessManager` + `LinkPreviewFetcher` (do **not** add headless browsers, Playwright, Cloudflare bypasses, or domain-specific hacks).
- Introduce a pure, testable **Preview Validation & Challenge Classifier** inside `window/link_preview.cpp` (exposed in `link_preview.h` alongside `ParsePreview` for deterministic C++ tests) and an **explicit Composer Preview State Machine** per chat inside `History::Widget` (`Idle`, `Pending`, `Ready`, `Failed`, `Suppressed`).
- Reuse `QHostInfo` (with bounded timeout/async lookup before issuing `QNetworkAccessManager::get` and on each redirect target) or a custom DNS pre-check + IP verification via `QNetworkReply` peer/resolved address where available.

#### 2.5 Implementation Requirements
1. **HTTP Status, Content-Type & Anti-Bot Challenge Rejection (`link_preview.cpp`)**:
   - Inspect `reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt()` in `metaDataChanged` / `readyRead` / `finished`. Reject any status `< 200` or `>= 400` (`401`, `403`, `429`, `503`, etc.) **before** treating `previewStopped` (`</head>` abort) as success.
   - Validate `Content-Type` header: allow `text/html`, `application/xhtml+xml` (and optionally empty only if body clearly begins with HTML); reject `application/json`, `application/pdf`, images, etc.
   - Detect challenge/interstitial pages via response headers (`cf-mitigated: challenge`, `x-robots-tag` block where applicable, server challenge markers) and HTML/title inspection:
     - Known challenge titles/markers: `"Just a moment..."`, `"Attention Required! | Cloudflare"`, `"Verify you are human"`, `"Access denied"`, `"Checking your browser"`, `/cdn-cgi/challenge-platform`, Cloudflare Turnstile/captcha widgets, hCaptcha/reCAPTCHA interstitials, empty/script-only `<meta http-equiv="refresh">` challenge shells.
   - Never store challenge/403/429/503 responses in the positive cache; store short-lived negative cache entries (or no cache on transient 5xx/timeouts) so legitimate retries work later.
2. **SSRF & Redirect Safety (`link_preview.cpp`)**:
   - Expand `AllowedHost` / `AllowedAddress(QHostAddress)`: block `0.0.0.0/8`, `10.0.0.0/8`, `100.64.0.0/10` (CGNAT), `127.0.0.0/8`, `169.254.0.0/16`, `172.16.0.0/12`, `192.168.0.0/16`, IPv4-mapped IPv6 (`::ffff:127.0.0.1`), `::`, `::1`, `fc00::/7`, `fe80::/10`, multicast, broadcast, and non-canonical/octal/hex IPv4 forms (`inet_aton`-style obfuscation).
   - Perform async `QHostInfo::lookupHost` before requesting the URL and inside `CheckRedirects` before calling `reply->redirectAllowed()`, aborting immediately if **any** resolved IP is non-public (and pin/re-verify resolved host on redirect).
3. **URL Detection, Normalization, Parsing & Cache Policy (`link_preview.cpp`)**:
   - Fix `FirstLink(text)` so the earliest occurring valid link in text wins (instead of scanning `explicitRe` over the entire string before `bareRe`), and enforce proper domain boundary checks (`foo.comrade` must not match `foo.com`; support multi-label TLDs like `.co.uk`, `.com.br` and standard public TLDs cleanly).
   - Add TTL expiration to positive `PreviewCache` entries (e.g., 15–30 minutes) and proper LRU eviction instead of `cache.erase(cache.begin())`.
   - Deduplicate concurrent in-flight fetches for the same normalized URL (e.g. composer + incoming message hydration sharing a single fetch or subscriber list).
   - Harden `</head>` detection so `</head>` inside inline `<script>` or HTML comments does not truncate metadata prematurely.
4. **Stateful Composer Preview Pipeline (`history_widget.h/.cpp`)**:
   - Model per-chat composer preview state keyed by `(chat, normalizedUrl)`:
     - Keep `std::map<QString, PreviewChatState>` (preserving independent suppression/draft preview state across conversation switches, cleaned up cleanly on chat clear/logout).
     - **Dismissal in all states (`Pending`, `Ready`, `Failed`)**: Show `_previewCancel` and a compact status bar while `Pending` (loading preview) and optionally on `Failed` (or dismissible pending/ready bar), so clicking cancel immediately transitions to `Suppressed`, aborts `_previewFetcher`, increments generation, and hides `_previewBarShown`.
     - **Suppression lifecycle**:
       - Record suppressed normalized URL per conversation (and clear suppression when: (a) the user removes all links from the draft or switches to a different normalized URL, or (b) the message is sent).
       - Note: Do **not** restore a dismissed preview if the user edits surrounding non-URL text, switches away and back to the conversation, or if a late network/image response arrives.
       - Preserve sending responsiveness: `Widget::send()` works immediately while `Pending` or `Failed`, **resets `_previewBarShown = false` and stops `_previewBarAnimation`**, cancels in-flight fetch, and resets composer preview state cleanly.
     - **`showChat()` & `startEdit()`**: Immediately cancel obsolete `_previewFetcher` and `_previewTimer`, clear/restore the target chat's preview state (showing cached preview immediately without 700ms delay if not suppressed), and verify `_chat == targetChat` in every async callback.
     - **Multiple URLs**: Track the active detected `FirstLink` normalized URL; when the first URL is deleted leaving a second URL, automatically transition to fetching the new primary URL unless that URL was also suppressed.
5. **Serialization & Suppressed Sent Message Rendering (`history_widget.cpp`, `history_inner.cpp`, `account.rs`)**:
   - Ensure suppressed sends pass `std::nullopt` `WebPage` -> `Preview: None` in Rust `ExtendedTextMessage` while keeping the hyperlink text intact.
   - Fix `History::Inner::makeItem` (`history_inner.cpp:530`) and `enqueueMissingPreviews` (`history_widget.cpp:2539`): do **not** auto-hydrate a preview card on outgoing (`fromMe`) messages sent with suppressed preview (track recently sent suppressed `(chat, id)` or mark sent messages without preview as explicitly unsuppressed only when incoming or lacking local suppression flag; alternatively check a persisted/session flag so the sender sees the exact message they chose to send).

#### 2.6 Risks & Non-Goals
- **Non-goals:** No headless Chromium/WebView, no CAPTCHA solving, no per-domain scraping workarounds for Cloudflare-protected sites (`resetera.com` must cleanly omit the challenge preview rather than displaying `"Just a moment..."` unless the site serves real public metadata).
- **Risk:** `QHostInfo::lookupHost` does not strictly pin the socket IP against TOCTOU DNS rebinding inside `QNetworkAccessManager` (`QNetworkAccessManager` resolves again internally unless proxy/socket override is used). Document this Qt `QNAM` limitation if socket-level IP pinning isn't exposed without private Qt network hooks, while verifying pre-request + redirect IP checks.

#### 2.7 Acceptance Criteria
- [ ] HTTP 403/429/503/interstitial responses (including Cloudflare `"Just a moment..."` fixture) are rejected, never shown as preview title, and never stored as positive cache entries.
- [ ] Redirects to `127.0.0.1`, `10.x`, `192.168.x`, `169.254.x`, `::1`, `fc00::/7`, CGNAT, or hostnames resolving to private IPs are blocked before fetching and across redirect hops.
- [ ] Preview can be dismissed via cancel button in `Pending`, `Ready`, and `Failed` states; late async callbacks never resurrect a dismissed preview.
- [ ] Sending a message immediately closes the composer preview bar (`_previewBarShown == false`), clears the draft's suppression state, and omits `ExtendedTextMessage` preview fields when suppressed while preserving the URL text.
- [ ] Outgoing sent messages whose preview was suppressed are not retroactively hydrated in the local timeline.
- [ ] Switching between Chat A and Chat B maintains independent draft, pending/ready, and dismissed preview states without cross-chat leakage.

#### 2.8 Validation Strategy & Commands
- **Deterministic C++ fixture tests (new test binary, e.g. `telezap_tests` with `QTcpServer` local HTTP fixtures + `Qt6::Test`)**:
  - Test `FirstLink`, `NormalizePreviewUrl`, `AllowedHost` / `AllowedAddress` (loopback, private, CGNAT, octal, IPv6), `ParsePreview` + challenge classifier (valid OG tags, `403` `"Just a moment..."` with early `</head>`, `429`, `503`, `application/json`, Turnstile/CAPTCHA HTML, `<script>` containing `</head>`).
  - Local `QTcpServer` fixture tests for `LinkPreviewFetcher`: redirects (`https->http` downgrade blocked, redirect to private IP blocked), positive/negative cache TTL, `cancel()` mid-flight preventing callback delivery, concurrent deduplication.
  - Composer state-machine tests: dismiss in `Pending`/`Ready`/`Failed`, late response suppression, URL edit/removal/replacement/multiple URLs, conversation switch A <-> B, send with/without preview.
- **Rust tests (`core/`)**: Add unit tests in `core/tz-core/src/content.rs` / `account.rs` verifying `SendText` serialization with `preview: Some(...)` vs `preview: None` (retaining text URL, omitting `title`/`description`/`jpeg_thumbnail`).
- **Manual test (when online):** Test `resetera.com` and normal sites (e.g. `github.com`, `wikipedia.org`) in running `Whatagram.exe`: verify no `"Just a moment..."` appears and composer cancel/send behave smoothly.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  Push-Location core; cargo test --workspace --offline; Pop-Location
  ```

---

### Phase 3 — WhatsApp Audio, Sound Packs & Call Tones (Roadmap §4)

#### 3.1 Context & Entry State
- **Predecessor:** Phase 1 complete. (Independent of Phase 2 and Phase 4.)
- **Already implemented locally:** Clean-room synthesized WAV presets (`whatsapp`, `whatsapp-whistle`, `whatsapp-pop`, `whatsapp-audio`, `whatsapp-video`) in `sound.cpp:88-181`, `AudioSound()` & `VideoSound()` in `settings_box.cpp`, `playIncomingSound()` in `main_window.cpp`, `PlayCallTone(bool)` / `StopCallTone()` via `QSoundEffect`, FFmpeg `Qt6::Multimedia` plugin (`ffmpegmediaplugin.dll`) already deployed by `windeployqt.exe`.
- **Critical defects & gaps:**
  1. `CallPanel::CallPanel` (`call_panel.cpp:112,152,282-297`) initializes `_state(state)` before `update(state)`, so incoming ringtone (`PlayCallTone(true)`) never starts on call creation.
  2. `MainWindow::flushNotifications()` suppresses active-chat notifications completely (blocking `message_current.ogg`) and skips `playIncomingSound()` when `_nativeNotifications` is enabled.
  3. Zero `whatSnap` `.ogg` assets or provenance/license verification; no Sound Pack architecture (`Telegram` vs `WhatsApp` behavioral fidelity); no `msg_outgoing`, `voice_msg_outgoing`, `voice_seq_next`, `voice_seq_end`, `call_end` events; no `ringback.rs` country/busy/waiting/reconnect tones; `PresetSoundUrl` does not validate cached file integrity.

#### 3.2 Dependencies
- **None** for core implementation. (Settings UI final consolidation happens in Phase 7A, though Phase 3 exposes the pack-aware sound controls inside existing `SettingsBox::Page::Notifications` & `Page::SoundChoice` so Phase 3 is end-to-end testable immediately.)

#### 3.3 Affected Components & Files
- `third_party/Resources/sounds/` (new permitted `.ogg` assets if licensing cleared, keeping `msg_incoming.mp3`, `pidgin_receive.wav`, `pidgin_alert.wav` intact)
- `third_party/Resources/PROVENANCE.md`, `THIRD_PARTY.md`, `app/CMakeLists.txt` (`qt_add_resources(Telezap "telezap_sounds" ...)`)
- `app/SourceFiles/window/sound.h`, `sound.cpp` (centralized semantic event resolver, sound packs, tone generator adapted from `whatSnap` `src/audio/ringback.rs`, testable playback boundary)
- `app/SourceFiles/window/main_window.cpp` (`flushNotifications`, `playIncomingSound`, `showCall`, active-chat focus routing)
- `app/SourceFiles/window/call_panel.cpp` (initial ringtone fix, call state -> tone transitions, destructor cleanup)
- `app/SourceFiles/history/history_widget.cpp` (outgoing message/voice ack triggers, `playNextAfter` voice sequence `voice_seq_next` / `voice_seq_end` triggers)
- `app/SourceFiles/window/settings_box.h`, `settings_box.cpp` (`Page::Notifications`, `Page::SoundChoice` pack-aware visibility and independent per-pack preferences)
- `core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}` (distinguish historical sync vs live arrival, emit outgoing server-ack event for `msg_outgoing` / `voice_msg_outgoing` with `from_me` + kind, expose supported call states / busy / reconnecting if available in `whatsapp-rust` VoIP handle)

#### 3.4 Architectural Decisions & Reuse
- **Reuse `window/sound.*` + `QMediaPlayer` / `QSoundEffect` + `Qt6::Multimedia` FFmpeg backend** — do **not** introduce Rodio, OpenAL, or a second audio engine.
- **Asset provenance gate (MANDATORY FIRST STEP of Phase 3)**:
  - Inspect `https://github.com/aryanchoudharypro/whatSnap` (commit hash, `LICENSE`, `THIRD-PARTY-NOTICES.md`, `sounds/`). Note that `whatSnap` uses MIT for frontend and GPLv3 for backend, **but software licenses do not automatically cover proprietary WhatsApp audio files (`alert_01.ogg`..`alert_10.ogg`, `message_*.ogg`, etc.)**.
  - Verify explicit redistribution terms for the 18 assets. If redistribution rights are confirmed/permitted, vendor the 18 `.ogg` files into `third_party/Resources/sounds/whatsapp/` at a pinned commit and document provenance in `third_party/Resources/PROVENANCE.md` & `THIRD_PARTY.md`.
  - **Fallback if blocked:** If redistribution rights for proprietary WhatsApp audio files cannot be established, document the licensing blocker explicitly in `IMPLEMENTATION_PROGRESS.md`, retain/refine Whatagram's clean-room synthesized assets + user local file import as the distributable WhatsApp-pack assets, and **never** mislabel synthesized substitutes as official WhatsApp recordings.
- **Centralized Sound Event Resolver (`Window::SoundResolver` or `Window::ResolveSoundEvent`)**:
  - Separate **playback eligibility policy** from **audio resource resolution**:
    ```
    Application Event + Context (pack, activeChatFocused, appFocused, chatMuted, preferences, customOverride, isHistorySync, isDuplicate)
       ──▶ Policy Check ──▶ (Silent | Play(AssetId / CustomUrl / GeneratedTone))
    ```
  - Events: `MsgIncomingBackground`, `MsgIncomingCurrent`, `MsgOutgoing`, `VoiceMsgOutgoing`, `VoiceSeqNext`, `VoiceSeqEnd`, `CallIncoming`, `CallOutgoingRingback`, `CallBusy`, `CallWaiting`, `CallReconnecting`, `CallConnect`, `CallEnd`.

#### 3.5 Implementation Requirements
1. **Sound Pack Behavioral Fidelity (`sound.h/.cpp`, `settings_box.cpp`, `main_window.cpp`, `history_widget.cpp`)**:
   - Add `enum class SoundPack { Telegram, WhatsApp }` persisted under `notifications/sound_pack` (preserving existing `notifications/message_sound` etc. without resetting user settings; migrate/preserve independent per-pack settings keys, e.g. `notifications/telegram/*` vs `notifications/whatsapp/*` or pack-scoped getters with legacy fallback).
   - **Telegram Pack Policy**:
     - Eligible incoming background messages -> Telegram sound (`qrc:/sounds/msg_incoming.mp3`) or user's custom sound override; no distinction between active-chat and background assets; suppress notifications & sounds for actively focused & read conversations (matching upstream `tdesktop` `window/notifications_manager.cpp`).
     - `MsgOutgoing`, `VoiceMsgOutgoing`, `VoiceSeqNext`, `VoiceSeqEnd` -> **intentional silence** by default (must not fall back to another sound).
     - Preserve Telegram call sound behavior.
   - **WhatsApp Pack Policy**:
     - Distinguish active-conversation incoming (`MsgIncomingCurrent` -> `message_current.ogg` when enabled) vs background incoming (`MsgIncomingBackground` -> `message_background.ogg`).
     - Enable `MsgOutgoing` (`message_sent.ogg`), `VoiceMsgOutgoing` (`voicemsg_send.ogg`), `VoiceSeqNext` (`voice_seq_next.ogg`), `VoiceSeqEnd` (`voice_seq_end.ogg`) according to user preferences.
     - Preserve `CallIncoming` (`ringtone_incoming_call.ogg`) and `CallEnd` (`whatsapp_windows_hangup_01_705kbps.ogg`) + country/state tones.
     - Multiple events may reference the same `qrc:/sounds/...` resource without duplicating physical files.
   - **Native notifications bug fix**: Ensure `MainWindow::flushNotifications()` calls the sound resolver even when `_nativeNotifications && _tray` is active (respecting mute/focus/pause rules, and avoiding double sound if Windows toast itself plays a system sound or documenting/suppressing OS chime cleanly).
2. **Outgoing Acknowledgements, Voice Sequences & Deduplication**:
   - In `core/tz-core/src/account.rs` (`E::ServerAck` at L3140–3156) + `tz-ffi` + `bridge`: emit an explicit `OutgoingAck { chat, id, kind }` event **once** when a locally sent message transitions from `PENDING` to `SENT` (never on historical sync, retries that failed, or duplicate acks).
   - In `History::Widget::playNextAfter()` (`history_widget.cpp:3230-3259`): distinguish transitioning to another voice note (`VoiceSeqNext`) vs natural end of the contiguous voice sequence (`VoiceSeqEnd`); do **not** trigger `VoiceSeqEnd` on manual pause/stop/seek or navigation away.
   - Keep `History::Widget::playStickerSound()` independent (`stickers/sounds`), unaffected by notification sound pack switches unless muted.
   - Prevent duplicate playback via `(eventType, messageId)` short-window dedup + burst coalescing, while ensuring `MsgOutgoing` / `VoiceMsgOutgoing` acknowledgements trigger exactly once.
3. **Call Tones (`call_panel.cpp`, `sound.cpp`, `account.rs`)**:
   - Fix `CallPanel::CallPanel` initial state tone bug (sync tone state immediately on construction, not only on `state != was`, and call `StopCallTone()` in `~CallPanel()`).
   - Port tone synthesis parameters (frequencies, cadence, amplitude, fades, country ringback presets) from `whatSnap`'s `src/audio/ringback.rs` into `window/sound.cpp` (pinning commit and attribution in `THIRD_PARTY.md`), generating clean PCM WAV buffers played via `QSoundEffect` / `QAudioSink`.
   - Verify actual call states in `account.rs` (`incoming`, `calling`, `ringing`, `connecting`, `active`, `ended`, `missed`, `failed`; add `busy` / `reconnecting` **only** if `whatsapp-rust` VoIP signals actually expose them, otherwise document unsupported states honestly and use clean silence/fallback).
   - Play `CallEnd` hangup tone once on transition to `ended` after an active/ringing call, stopping looping tones promptly on all transitions and shutdown.
4. **Settings UI & Cache Integrity**:
   - In `SettingsBox::Page::Notifications` & `Page::SoundChoice`: show Sound Pack selector (`Telegram` / `WhatsApp`); show WhatsApp-specific toggles (`In-chat message sounds`, `Outgoing message sound`, `Voice message send sound`, `Voice playback transition sounds`, `Alert 01..10`) **only** when WhatsApp pack is selected; preserve Telegram custom/preset pickers when Telegram pack is selected.
   - Validate cached WAV files in `PresetSoundUrl` (check non-empty size & header, overwrite if stale/corrupt) and attach `QMediaPlayer::errorOccurred` diagnostics.

#### 3.6 Acceptance Criteria
- [ ] All permitted assets (or documented distributable equivalents if `whatSnap` asset licensing is restricted) are embedded via `telezap_sounds` QRC and verified in both `RelWithDebInfo` build and `installer/build-installer.ps1` portable/MSI output (works 100% offline).
- [ ] Sound Pack matrix from Roadmap §7.1 passes across all 10 scenarios (Telegram vs WhatsApp active chat, background chat, outgoing text, outgoing voice, voice seq next/end, history sync silence, duplicate event suppression, muted chat, independent preference retention on switch).
- [ ] Incoming call ringtone plays immediately on `CallPanel` launch (`state == "incoming"`), looping tones stop cleanly on accept/reject/end/close/quit, and no orphaned audio occurs.
- [ ] Windows native notification mode (`notifications/native = true`) respects sound pack rules instead of silently dropping configured sounds.
- [ ] Testable playback boundary (abstract `SoundSink` / resolver function) is covered by deterministic unit tests without requiring audio hardware.

#### 3.7 Validation Strategy & Commands
- **Unit tests (C++):** Test `ResolveSoundEvent(SoundEventContext, SoundPreferences)` across both packs, active-chat focus vs background, muted chats, `notifications/paused`, intentional silence, duplicate message IDs, and WAV/tone generator buffer validity (length, RIFF header, non-zero amplitude, fade-in/out).
- **Rust tests:** Test `E::ServerAck` emits `OutgoingAck` exactly once per newly acked outgoing text/voice message and never during `history_sync`.
- **Packaging check:** Run `pwsh installer/build-installer.ps1` (if WiX is available) or verify `dist/` contents include all runtime Qt Multimedia + FFmpeg DLLs and QRC assets work offline.
- **Manual verification:** Launch `Whatagram.exe`, toggle packs in Settings -> Notifications, test preview buttons, active vs unfocused incoming messages, outgoing send + voice sequence playback, and incoming/outgoing call tone start/stop.

---

### Phase 4 — Application-Wide Operational Feedback (Roadmap §5.1)

#### 4.1 Context & Entry State
- **Predecessor:** Phase 1 complete. (Independent of Phases 2 & 3; **required by Phases 5A/5C & 7A**.)
- **Current defects found in audit:**
  1. **All 55 `Ui::Toast::Show` call sites** use `Ui::Toast::Show(parent, text)` (`RectPart::None`), rendering dead-center over `MainWindow` / `MediaView` / `SettingsBox`.
  2. `Ui::Toast::internal::Manager` (`third_party/lib_ui/ui/toast/toast_manager.cpp`) has no deduplication, coalescing, queue cap, or vertical stacking—15 or 100 failures spawn 15 or 100 overlapping centered widgets.
  3. Rust `account.rs` uses untyped `Event::Error(String)` for actual errors, offline notices, `Command::SyncWithPhone` **success** (`"Synced with your phone."`), and every failed non-quiet download.
  4. **Infinite retry-toast loop:** `History::Inner::setProgress` (`history_inner.cpp:227-230`) and `SharedMediaBox::mediaProgress` (`shared_media_box.cpp:93-95`) erase `id` from `_requested` / `_requestedDownloads` when `done < 0`; on the next `paintEvent`, `AutoDownload::Allowed(...)` immediately re-triggers `_core->downloadMedia`, causing continuous failure storms while scrolling.
  5. `MainWindow::setConnectionStatus` writes both `Link` and `syncProgress` into `_searchPlaceholder`, vanishing in narrow/archive/search states and overwriting each other.

#### 4.2 Dependencies
- **None** (upstream dependency for Phase 5A/5C and Phase 7A).

#### 4.3 Affected Components & Files
- **New centralized feedback module:** `app/SourceFiles/window/feedback.{h,cpp}` (or `operational_feedback.{h,cpp}`), registered in `app/CMakeLists.txt`
- `app/SourceFiles/window/main_window.{h,cpp}` (host persistent subtle connection/sync indicator, route structured operational events, preserve `Window::Notifications` & `Window::Tray` incoming chat popups separately)
- `app/SourceFiles/history/history_inner.{h,cpp}`, `history/history_widget.{h,cpp}` (media failure tracking per `(chat, id)`, inline retry placeholder, `PrepareBatchAsync` failure aggregation, `LoadOlder` status)
- `app/SourceFiles/window/shared_media_box.{h,cpp}`, `window/media_view.{h,cpp}`, `window/photo_view.{h,cpp}`, `window/status_box.{h,cpp}`
- `app/SourceFiles/window/settings_box.cpp`, `account_boxes.cpp`, `group_boxes.cpp`, `poll_box.cpp`
- `core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}` (structured operational events / media failure details / sync state)

#### 4.4 Architectural Decisions & Reuse
- **Reuse `Ui::Toast::Show(parent, Toast::Config{...})` (`third_party/lib_ui/ui/toast/toast.h`)** with `attach = RectPart::Bottom` (and `addToAttachSide` offset clear of composer/controls) and `Instance::hideAnimated()` — **do not** modify `third_party/lib_ui` unless strictly necessary; instead wrap toast display inside `Window::FeedbackController` so deduplication, aggregation, and bounded queue happen **before** allocating `Ui::Toast::Instance`.
- **Preserve `Window::Notifications` & `Window::Tray`** untouched for incoming messages and missed calls.
- **Preserve `ConfirmBox` (`window/confirm_box.*`)** for critical destructive/actionable centered dialogs.

#### 4.5 Implementation Requirements
1. **Structured Backend Operational Events (`account.rs`, `tz-ffi/src/lib.rs`, `bridge.{h,cpp}`)**:
   - Separate `SyncWithPhone` status/completion and `MediaFailed { chat, id, reason, permanent }` (or structured `OperationalEvent { kind, severity, category, scope_chat, item_key, message }`) from generic `Event::Error`.
   - Stop emitting noisy global `Event::Error` on individual media download failures when `MediaProgress { done: -1 }` + structured failure metadata already informs the UI.
   - Add explicit `SyncingState` (history sync active/percent + phone settings sync active + load-older active) separate from `Link` connection state (`Connecting`, `Connected`, `Disconnected`, `LoggedOut`, `Failed`).
2. **Centralized `Window::FeedbackController` (`window/feedback.{h,cpp}`)**:
   - Classify events by `(category, severity, scope, uniqueKey, lifetime, actionable)`:
     - **Persistent Stateful Indicators** (not toasts): `ConnectionState` & `SyncState` managed independently so `Link::Connected` never wipes active `SyncProgress`, and `SyncProgress` completion clears cleanly without a centered toast. Ignore stale/out-of-order state transitions via monotonic generation/state checks.
     - **Aggregated Transient Toasts (Bottom-Anchored)**: Media download failures coalesce by category + unique `(chat, id)` set inside an active aggregation window. `15` unique failures -> **one** compact bottom toast (`"15 media files could not be downloaded"`), updating in place as more unique failures arrive; **duplicate retries of the same `(chat, id)` do NOT increment the count**.
     - **Routine Informational Toasts**: Brief auto-dismissed bottom toast (`"Copied"`, `"Saved"`, `"Link copied"`, etc.), bounded to at most 1–2 visible non-overlapping toasts (replacing/queuing older routine toasts deterministically, never centered).
     - **Critical Actionable Errors**: Routed to `ConfirmBox` / centered modal dialog only when explicit user decision is required.
   - Migrate all 55 centered `Ui::Toast::Show(parent, text)` call sites to route through the centralized feedback helper (or `Toast::Config` with `RectPart::Bottom` when widget-local, e.g. inside `MediaView` / `PhotoView` clear of bottom scrim/filmstrip).
3. **Subtle Global Connection & Sync Indicator (`main_window.{h,cpp}`)**:
   - Move connection/sync status out of `_searchPlaceholder` into a dedicated subtle persistent status strip/pill in the chat-list header or top status bar (visible even in narrow sidebar mode, archive mode, or while searching; themed for all 5 themes + Modern look).
   - Show independent meaningful representation when both reconnecting and syncing occur concurrently; clear on completion (optional brief non-intrusive `"Connection restored"` indicator/toast only after an actual disconnect/reconnect, never on initial startup).
4. **Stop Infinite Media Auto-Download Retry Loops & Add Contextual Failure/Retry (`history_inner.*`, `shared_media_box.*`, `media_view.*`, `status_box.*`)**:
   - Track `_failedMedia` (`std::set<QString>` or `std::map<QString, FailureInfo>`) per chat in `History::Inner`, `SharedMediaBox`, and `StatusViewer`.
   - On `done < 0`: mark item as failed (do **not** simply erase from `_requested` while `AutoDownload::Allowed` is checked on repaint!).
   - Render a clean contextual failure placeholder/badge in chat bubbles and gallery cells; clicking it explicitly retries (`_failedMedia.erase(id)` + `_core->downloadMedia`). On successful retry (`done >= 0` / `cached == true`), clear failed state and decrement/clear stale failure summary if active.
   - Aggregate batch attachment preparation failures (`PrepareBatchAsync` in `history_widget.cpp:3043,4151`) and `saveAlbum` failures into one summary instead of per-item centered toasts.
5. **Lifecycle & Resource Bounds**:
   - Clean up active toast weak pointers, timers, and failure maps on window close, chat switch (where chat-scoped), and shutdown.

#### 4.6 Acceptance Criteria
- [ ] Zero routine/informational/sync/error toasts appear in the center of the screen; `ConfirmBox` remains centered for critical explicit-action dialogs.
- [ ] Connection status and phone/history sync remain readable and non-blocking across narrow mode, archive mode, and active search without overwriting each other.
- [ ] Simulating 15 or 100 simultaneous unique media download failures produces **one** bounded, bottom-anchored aggregated toast/summary (not 15/100 widgets) and keeps the UI responsive.
- [ ] Retrying the same failed item does not inflate the failure counter; succeeding clears the item's contextual failure indicator.
- [ ] Scrolling past failed uncached media in `History::Inner` or `SharedMediaBox` does **not** re-trigger auto-downloads on repaint.
- [ ] Incoming chat popups (`Window::Notifications`, `Window::Tray`) and notification sounds remain unaffected.

#### 4.7 Validation Strategy & Commands
- **Deterministic C++ unit tests:** Test `FeedbackController` state transitions (coalescing 15 and 100 unique media failures, duplicate ID non-inflation, retry clearing, queue cap, concurrent connection + sync state precedence, stale event rejection, `SyncWithPhone` completion clearing).
- **Rust tests:** Test `Command::SyncWithPhone` and `Command::Download` failure emit structured operational/media-failure events rather than spamming untyped `Event::Error`.
- **Manual/stress verification:** Scroll a chat/gallery with 50+ unavailable media items (or offline fixture); verify no centered toast flood, no repaint-retry loop in logs, subtle header sync/offline bar, and functional click-to-retry.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  Push-Location core; cargo test --workspace --offline; Pop-Location
  ```

---

### Phase 5A — Shared Media Data, Indexing & Navigation Architecture (Roadmap §5.2.5 & §5.2.1)

#### 5.1 Context & Entry State
- **Predecessor:** Phase 4 (operational feedback & media failure states).
- **Current backend & data-model defects found in audit:**
  1. `Store::Reader::shared_counts` (`store/mod.rs:2619-2630`) runs **4 separate unindexed `SELECT count(*)` scans** over `messages` for every `InfoBox` / `InfoColumn` open (including `text LIKE '%http%'` for Links).
  2. `Store::Reader::shared_media` (`store/mod.rs:2633-2641`) uses `LIMIT/OFFSET`, violating `store/mod.rs`'s keyset rule—causing O(N) deep-scroll scans plus **duplicate or skipped items** when messages arrive or get deleted while browsing.
  3. Categories are hardcoded to `[i64; 4]` (`Media` [Photo+Video], `Files` [Doc+Audio], `Links`, `Voice`):
     - **GIFs (`VideoMessage.gif_playback`)** are unparsed in `content.rs` / `media.rs` and lumped into `VIDEO`.
     - **Audio (music)** is lumped into `Files` in SQLite (despite `SharedMediaBox` distinguishing `IsAudioMedia`).
     - **Photos** vs **Videos** are combined; **Polls** (`kind::POLL = 9`) are not exposed.
     - **Links** only checks `kind = TEXT` (`http://`, `https://`, `www.`), missing bare domains and **URLs inside image/video/document captions**.
  4. `Store::merge_lid` (`store/mod.rs:2266-2352`) omits `group_members`, `receipts`, and `poll_votes`.
  5. `SharedMediaBox` loads 200 full protobuf `Bridge::Message` rows and parses `AudioMetadata` synchronously on the UI thread; non-grid tabs ignore `messagesChanged()`; `InfoContent` counts go stale while open.
  6. `store_bench.rs` does not measure `shared_counts`, `shared_media`, or `chat_media_ids`.

#### 5.2 Dependencies
- **Phase 4** (for media failure/sync state integration contracts).

#### 5.3 Affected Components & Files
- `core/tz-core/src/content.rs` (parse `gif_playback` flag, extract URLs from text + media captions cleanly)
- `core/tz-core/src/store/mod.rs` (schema v25 migration, indexed shared-media projection/columns or index table, keyset pagination, accurate counts across all supported categories, `merge_lid` fix for `group_members` / `receipts` / `poll_votes`)
- `core/tz-core/src/account.rs`, `core/tz-ffi/src/lib.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}`
- `core/tz-core/examples/store_bench.rs` (add shared media & count benchmarks for 100 / 1,000 / 10,000 / 25,000+ items)

#### 5.4 Architectural Decisions & Reuse
- **Indexed Shared Media Table (`shared_media_index` or indexed columns in SQLite schema v25)** inside the existing SQLCipher `Store`:
  - Maintain rows keyed by `(chat, kind_bucket, ts, seq, id)` (or `chat, id` with covering indexes `(chat, category, ts DESC, seq DESC)`), updated atomically inside `upsert_message`, `apply_edit`, `apply_revoke`, `clear_chat`, `delete_chat`, `expire_disappearing`, and `merge_lid`—and backfilled cleanly in the v24 -> v25 migration!
  - **Categories supported by backend** (verify against WhatsApp types in `content.rs`):
    - `Photos` (`IMAGE`), `Videos` (`VIDEO` where `!gif_playback`), `Gifs` (`VIDEO` where `gif_playback == true`), `Files` (`DOCUMENT`), `Audio` (`AUDIO`), `Voice` (`VOICE`), `Links` (messages with URLs in body or caption), `Polls` (`POLL`), plus `CommonGroups`.
    - Also expose a combined `Media` (`Photos + Videos`) helper or fast sum so the UI can follow verified Telegram Desktop UX (Photos/Videos combined or separated cleanly) without redundant SQL scans!
  - **Keyset Cursor Pagination (`Anchor { ts, seq }` / `before`)**:
    - Replace `LIMIT/OFFSET` with keyset pagination (`(ts, seq) < (?ts, ?seq) ORDER BY ts DESC, seq DESC LIMIT ?n`), eliminating O(N) offset scans and duplicate/skip races under live inserts/deletes.
  - **Incremental Cache & Bridge Model (`SharedMediaPage`, `SharedCounts`, `SharedMediaItem`)**:
    - Avoid decoding 200 full `Bridge::Message` structs when only lightweight gallery metadata (id, ts, kind, filename, size, duration, cached state, tiny embedded thumb bytes, link URL, poll question) is needed; resolve full `Bridge::Message` on demand when opening `MediaView` or `Show in Chat`.
    - Expose `cached_count` / `synced_oldest_ts` / `history_incomplete` metadata truthfully so UI never fabricates un-synced WhatsApp account totals.

#### 5.5 Implementation Requirements
1. **Schema v25 & Migration (`core/tz-core/src/store/mod.rs`)**:
   - Bump `SCHEMA_VERSION` 24 -> 25 with an idempotent, transactional migration from v24.
   - Add covering index/projection for shared media categories (`Photos`, `Videos`, `Gifs`, `Files`, `Audio`, `Voice`, `Links`, `Polls`), excluding `revoked != 0` (both wiped `1` and kept-deleted `2`), `stub = 1`, and expired disappearing messages.
   - Update shared-media index atomically on insert, edit (e.g. caption/text link added or removed!), revoke, delete-for-me, clear, expire, and `merge_lid`.
   - Fix `Store::merge_lid()` to also migrate `group_members`, `receipts`, and `poll_votes` (deduplicating conflicts cleanly).
2. **GIF & Link Classification (`content.rs`, `store/mod.rs`)**:
   - Parse `VideoMessage.gif_playback` (`bool`) in `content.rs` (plus `ptv_message` handling if applicable) so animated GIFs are classified distinctly from regular Videos.
   - Extract URLs from both `TEXT` bodies and `IMAGE`/`VIDEO`/`DOCUMENT` captions (matching scheme-ful and valid domain links consistently with `Window::FirstLink`).
3. **Keyset Pagination, Search & Windowed `MediaView` Paging (`store/mod.rs`, `tz-ffi`, `bridge`)**:
   - Replace `OFFSET`-based `shared_media` with keyset-cursor queries (`before_ts`, `before_seq`, `limit`, optional `query` search filter for Files/Links/Audio/Polls, and optional date-jump `before_or_at(ts)` so calendar jump doesn't need to linearly `loadMore()` 200 pages!).
   - Replace eager `chat_media_ids` full-array load for `MediaView` with windowed/bidirectional keyset queries (`media_around` / `media_before` / `media_after`) supporting 25,000+ items in O(1) memory, parameterized by category (`Media` vs `Photos` vs `Videos` vs `Gifs`).
   - Add incremental `SharedMediaDelta` / `messagesChanged` notification signals with category bitmask/affected counts so `InfoContent` and open category browsers update incrementally without full rebuilds.
4. **Navigation Architecture Contract (C++ UI Boundary)**:
   - Design `InfoNavigator` / `ProfileController` interface separating data model (`SharedMediaModel`) from presentation so Phase 5B can render unified profiles + spacious browsers both inside docked `InfoColumn` (on wide windows) and a spacious native `SeparatePanel` / adaptive overlay (on narrower windows) with a clean push/pop navigation stack (Profile <-> Category Browser <-> Member Profile).

#### 5.6 Acceptance Criteria
- [ ] `shared_counts` runs in O(1)/indexed time (measured < 2 ms p95 on 25,000+ media items in `store_bench.rs`), returning accurate counts for all supported categories (`Photos`, `Videos`, `GIFs`, `Files`, `Audio`, `Voice`, `Links`, `Polls`, `CommonGroups`) and excluding revoked/stub/expired rows.
- [ ] Keyset pagination returns zero duplicates and zero skipped items across concurrent inserts, edits, and deletions.
- [ ] `Store::merge_lid()` updates `group_members`, `receipts`, and `poll_votes` cleanly; `common_groups` finds groups regardless of whether LID arrived before or after PN.
- [ ] `content.rs` accurately distinguishes `gif_playback` videos and extracts links from captions.
- [ ] `MediaView` backend queries support windowed paging around an anchor without loading 25k IDs upfront.

#### 5.7 Validation Strategy & Commands
- **Rust unit tests (`store::tests`, `content::tests`)**:
  - Schema v24 -> v25 migration test preserving existing messages and backfilling shared-media index.
  - Tests for every category count & query (`IMAGE`, `VIDEO`, `GIF`, `DOCUMENT`, `AUDIO`, `VOICE`, `Links` in text + caption, `POLL`), `revoked=1/2` exclusion, `stub=1` exclusion, edit adding/removing a link, keyset pagination under concurrent inserts/deletes, date-jump anchor, search filtering, and `merge_lid` updating `group_members`/`common_groups`.
- **Rust benchmark (`store_bench.rs`)**: Measure `shared_counts`, `shared_media` (first page, deep page, search, date-jump), and windowed `media_around` on 100 / 1,000 / 10,000 / 25,000 media items and record numbers in `IMPLEMENTATION_PROGRESS.md`.
- **Commands:**
  ```powershell
  Push-Location core
  cargo test --workspace --offline
  cargo run --release -p tz-core --example store_bench
  Pop-Location
  cmake --build out\build --config RelWithDebInfo
  ```

---

### Phase 5B — Unified Profiles & Spacious Category Browsers (Roadmap §5.2.2 – §5.2.4)

#### 5.1 Context & Entry State
- **Predecessor:** Phase 5A (indexed backend, keyset pagination, `SharedMediaModel`, navigation contract).
- **Current UI state:** `InfoBox` (`400px` modal) and `InfoColumn` (`340px` docked) share `InfoContent`, while own profile is separate `ProfileBox`, and clicking any shared media row spawns a cramped modal `SharedMediaBox` (`380px` wide, `kViewport = 420px`, fixed 3-column grid, no category tabs, no search, no Audio/GIFs/Polls views, synchronous `ReadAudioMetadata`, no inline file actions).

#### 5.2 Dependencies
- **Phase 5A** (required for indexed categories, keyset paging, search, date-jump, and `SharedMediaModel`).

#### 5.3 Affected Components & Files
- `app/SourceFiles/window/info_box.{h,cpp}` (upgrade `InfoContent`, `InfoColumn`, and adaptive spacious overlay/panel host with push/pop back stack)
- `app/SourceFiles/window/shared_media_box.{h,cpp}` (or replace/refactor into spacious `SharedMediaBrowser` widget hosted inside the navigation stack + retire legacy compact modal once parity is verified)
- `app/SourceFiles/window/account_boxes.{h,cpp}` (reuse unified profile header/rows for own profile or unify `ProfileBox` into `InfoContent` / Settings Account entry)
- `app/SourceFiles/window/main_window.{h,cpp}` (adaptive sizing, sidebar vs spacious panel hosting, keyboard/Escape navigation)
- `app/SourceFiles/telezap.style`, `app/CMakeLists.txt`

#### 5.4 Architectural Decisions & Reuse
- **Reuse `lib_ui` native widgets heavily:**
  - `Ui::PillTabs` (`ui/widgets/pill_tabs.h`) for switching between media categories inside the browser.
  - `Ui::SettingsButton` (`ui/widgets/buttons.h`) for profile action & category count rows (showing right-aligned live counts natively!).
  - `Ui::BoxContentDivider` (`ui/widgets/box_content_divider.h`), `Ui::FlatLabel` (`ui/widgets/labels.h`), `Ui::VerticalLayout` (`ui/wrap/vertical_layout.h`), `Ui::SlideWrap<T>`, `Ui::InputField` (for in-browser search).
  - `Ui::SeparatePanel` (`ui/widgets/separate_panel.h`) or responsive `InfoBox` / `InfoColumn` container: on wide screens, allow `InfoColumn` (or expandable spacious panel when browsing media grids) and on normal/medium screens use an adaptive spacious overlay (scaling cleanly with window size, e.g. up to ~720–900px wide × ~85% window height, avoiding `380x420` cramped modals).
  - Reference Telegram Desktop's `Telegram/SourceFiles/info/` (`info_wrap_widget`, `info_profile_widget`, `info_media_widget`, `info_section_widget`) for spacing, dense grid proportions, chronological month/year headers, video duration pills, and detailed file rows—adapted to Whatagram's `Bridge::Core` without importing MTProto.

#### 5.5 Implementation Requirements
1. **Unified Contact, Group & Own Profile (`info_box.{h,cpp}`, `account_boxes.{h,cpp}`)**:
   - Display supported identity fields cleanly: avatar (full-res fetched on open + click to view via `PhotoView`), display name, verified business badge/subtitle when verified, formatted phone number (`Mobile`, hidden/labeled truthfully for `@lid` / non-phone JIDs instead of displaying raw `@lid` numbers), presence / last seen (subscribed via `Core::watchPresence`), About / group description, chat/mute/pin/archive/clear/block actions, group info + admin controls, and common groups.
   - Unify or share profile presentation components across contacts, groups, own profile (`showProfile()`), and (in Phase 6) group participants.
   - Show all applicable shared content categories with live accurate counts (updating incrementally on `messagesChanged`), hiding only unsupported protocol types—never fabricating Telegram-only features (no stories/gifts/usernames/birthdays).
2. **Navigation Stack & Spacious Browsing**:
   - Clicking a category row transitions into a dedicated spacious browsing view (with `Ui::PillTabs` or header dropdown to switch categories, Back button, Escape key return to Profile -> Chat, search bar where supported, and calendar jump-to-date).
   - Preserve scroll/anchor state when navigating Profile <-> Category Browser and on window resize.
   - Retire the compact `380x420` `SharedMediaBox` modal once the new spacious browser covers all existing behaviors (`viewRequests`, `playAudioRequests`, `showRequests`, `openChatRequests`).
3. **Dense Responsive Photos / Videos / GIFs Grid**:
   - Replace hardcoded `perRow() = 3` and `kViewport = 420` with responsive multi-column grid calculation driven by available viewport width (e.g. target tile size ~110–140px scaled, `3..8+` columns dynamically) with tight Telegram-like gutters (2–4px).
   - Retain & polish chronological Month/Year section headers + sticky header + calendar jump-to-date (now powered by Phase 5A's O(1) `before_or_at(ts)` query!).
   - Render video duration badge, GIF badge (`GIF`), download/unavailable/progress state, hover selection/actions, and context menu (`Open`, `Show in Chat`, `Save As...`, `Forward`, `Delete`).
4. **Detailed Files, Links, Audio, Voice, Polls & Common Groups Listings**:
   - **Files**: Detailed native list rows with document/type icon or embedded thumbnail, filename, formatted size, date/time, download progress / availability / retry, click to open/download, context menu (`Open`, `Save As...`, `Show in Chat`, `Forward`, `Delete`), plus live search filter.
   - **Links**: Title, snippet/URL, domain/site, date, embedded `preview->thumbnail` when present, click to open external URL safely, `Show in Chat` action, search filter.
   - **Audio & Voice**: Distinct `Audio` (music with off-thread `ReadAudioMetadata` title/artist/duration/cover art!) and `Voice` (duration/played state/waveform or clean audio row) tabs, inline play/pause synced with `Media::AudioPlayer`, `Show in Chat` jump.
   - **Polls**: Question, option count/summary, timestamp, `Show in Chat`.
   - **Common Groups**: Group avatar, title, member count/subtitle, click opens group chat; supports search filter.
5. **Theme & Scaling Inheritance**:
   - Ensure every new profile, tab bar, grid cell, sticky header, and file row uses `st::` palette tokens and inherits all 5 themes (including Emerald Day/Night & Modern look) and DPI/interface scale (`100%..200%`).

#### 5.6 Acceptance Criteria
- [ ] Opening a contact or group profile shows accurate identity, presence/last-seen (no raw `@lid` labeled `"Mobile"`), About, actions, and live category counts.
- [ ] Opening any shared media category opens a spacious, responsive browser (not `380x420`), with working Back navigation, Escape handling, category switching, and search where supported.
- [ ] Photos/Videos/GIFs grid reflows smoothly across window widths (3 columns narrow -> 6+ columns wide) with Month/Year headers, sticky header, calendar jump, video durations, and context menus.
- [ ] Files, Links, Audio, Voice, Polls, and Common Groups render detailed native rows with accurate metadata and working actions (open, save, play, retry, show in chat).
- [ ] All views render cleanly across Emerald Night, Emerald Day, Night Green, Night, Day, and Modern look.

#### 5.7 Validation Strategy & Commands
- **C++ tests:** Test responsive grid column/geometry math, chronological section builder, state preservation on resize/back navigation, and model incremental insert/delete updates without duplicates.
- **Visual/manual verification:** Inspect profiles (1:1 contact, `@lid` contact, group, own profile) and all shared media tabs at narrow (`640px`), default (`1100px`), and wide (`1600px`) window sizes against Telegram reference screenshots; verify no unsupported Telegram features appear.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  ```

---

### Phase 5C — Media Viewer Integration, Scalability & Failure Hardening (Roadmap §5.2.6)

#### 5.1 Context & Entry State
- **Predecessor:** Phase 4 (operational feedback) and Phase 5B (unified profiles & spacious category browsers).
- **Current defects found in audit:**
  1. `MediaView` loads all `chatMediaIds` upfront (`media_view.cpp:72`), iterates oldest-first (opposite of gallery), ignores `messagesChanged` inserts/deletes unless stepped onto, and leaves `SharedMediaBox`/profile open underneath on `"Show in Chat"`.
  2. Returning from `MediaView` does not sync/scroll the gallery to the last-viewed item if the user browsed across adjacent items.
  3. `MediaView::ensureStripThumbs()` launches uncapped `ReadVideoPreview` (`QMediaPlayer`s on UI thread); `SharedMediaBox` uses up to 4 UI-thread `QMediaPlayer`s for video thumbnails (`ui/helpers.cpp:184-235`); `SharedMediaBox` runs `ReadAudioMetadata` synchronously on UI thread for 200 rows at a time.
  4. `item.thumb` & `AudioMetadata.cover` grow unboundedly in memory; off-screen decodes are not cancelled when scrolling rapidly; uncached items without embedded thumbs trigger uncontrolled downloads while scrolling even without user intent.

#### 5.2 Dependencies
- **Phase 4** (bounded failure aggregation & retry) and **Phase 5B** (spacious gallery & navigation stack).

#### 5.3 Affected Components & Files
- `app/SourceFiles/window/media_view.{h,cpp}`
- `app/SourceFiles/window/shared_media_box.{h,cpp}` (or Phase 5B browser widget)
- `app/SourceFiles/ui/helpers.{h,cpp}` (`ReadMediaPreview`, `ReadVideoPreview`, `ReadAudioMetadata` async/worker scheduling & cancellation)
- `app/SourceFiles/window/main_window.{h,cpp}` (`openMediaView`, `"Show in Chat"` closing/collapsing overlay coordination)

#### 5.4 Architectural Decisions & Reuse
- **Windowed `MediaView` Navigation**: Back `MediaView` with Phase 5A's bidirectional keyset media window (e.g. +/- 100 items around current anchor, prefetching next window as cursor nears edge), supporting the exact category filter the user opened from (`Media`, `Photos`, `Videos`, `GIFs`) and matching gallery chronological direction cleanly (Left/Right navigation clearly consistent with gallery or visual filmstrip).
- **Bounded LRU Memory Caches & Cancellable Async Decode Queue**:
  - Bound both decoded `preview` bitmaps (e.g. <= 64–96 MB or bounded item count scaled by tile pixel size) **and** embedded `thumb` / `cover` caches (evicting off-viewport heavy pixmaps while keeping lightweight metadata).
  - Move `ReadAudioMetadata` off the UI thread (`crl::async` with generation/cancellation token).
  - Serialize/cap video frame extraction (max 1–2 active `QMediaPlayer` extractors or shared pooled extractor with cancellation on scroll-out/close, never 13 simultaneous `QMediaPlayer`s in `MediaView::ensureStripThumbs()`).

#### 5.5 Implementation Requirements
1. **Viewer <-> Gallery Coordination (`media_view.*`, `main_window.cpp`, Phase 5B browser)**:
   - Pass launch context (`chat`, `categoryFilter`, `initialMessageId`) into `MediaView`.
   - Sync `MediaView` on `messagesChanged` (live deletion/arrival updates `_window` & index gracefully; if current item is deleted, advance cleanly or close if empty).
   - Emit `closedAt(messageId)` so the underlying gallery scrolls/restores anchor onto the last-viewed item on close.
   - Clicking `"Show in Chat"` closes `MediaView` **and** closes/pops modal profile/gallery overlays (leaving docked `InfoColumn` consistent with chat navigation).
   - Handle unavailable/expired adjacent items gracefully (show inline unavailable/retry state in `MediaView` without auto-downloading disabled types or blocking arrow navigation).
2. **Async Decoding, Cancellation & Auto-Download Discipline (`ui/helpers.cpp`, `media_view.cpp`, Phase 5B browser)**:
   - Respect `Window::AutoDownload` and `auto_download` caps; never trigger full original-file downloads for video/file thumbnails while fast-scrolling (only fetch when paused/visible + allowed, capped concurrency e.g. 2–3 active thumbnail/auto downloads, cancelled when scrolled far out of viewport or closed).
   - Cancel queued thumbnail/video/audio metadata tasks via generation counters + weak pointers when switching categories, resizing, or closing.
   - Cap `MediaView::ensureStripThumbs()` video frame decodes using the same bounded decode queue (1–2 concurrent).
3. **Operational Feedback Integration (Phase 4)**:
   - Ensure scrolling past 100+ unavailable items shows contextual placeholders + at most **one** bounded aggregated failure notice (never per-thumbnail toasts or infinite repaint loops), and manual retry clears the failed marker cleanly.
4. **Large-Collection Benchmarking & Profiling**:
   - Benchmark 100, 1,000, 10,000, and 25,000 synthetic items in both Rust (`store_bench.rs`) and C++ browser (profile open time, first viewport render time, rapid scroll frame latency, peak decoded cache memory, bridge call count, cleanup on close).

#### 5.6 Acceptance Criteria
- [ ] Opening `MediaView` from any category supports adjacent navigation in O(1) memory even in a 25,000-item chat, updates cleanly on deletions, restores gallery position on close, and closes modal gallery overlays on `"Show in Chat"`.
- [ ] Scrolling a 10,000–25,000 item gallery keeps UI thread responsive (no synchronous `ReadAudioMetadata` stalls, no >2 concurrent video extractors, bounded decoded/thumbnail memory, zero unbounded off-screen widget allocations).
- [ ] 100+ unavailable media items during rapid scroll produce contextual placeholders + bounded Phase 4 summary without toast storms or auto-retry loops.
- [ ] Closing browser/viewer releases all decoders, timers, and cached pixmaps cleanly.

#### 5.7 Validation Strategy & Commands
- **C++ unit & stress tests:** Test bounded LRU eviction (both `preview` and `thumb`/`cover`), cancellation token dropping stale decode callbacks, `MediaView` windowed cursor paging & deletion handling, and retry state clearing.
- **Scalability benchmarks (100 / 1,000 / 10,000 / 25,000 items):** Create a deterministic synthetic archive generator / harness (`store_bench` + optional C++ `--bench-gallery` debug flag or test harness) and record actual timings, memory RSS delta, and bridge call counts in `IMPLEMENTATION_PROGRESS.md`.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  Push-Location core; cargo test --workspace --offline; Pop-Location
  ```

---

### Phase 6 — Group Participant Profiles & Identity Resolution (Roadmap §5.3)

#### 6.1 Context & Entry State
- **Predecessor:** Phase 5B (unified contact profile + navigation stack) & Phase 5A (`Store::merge_lid` `group_members` migration).
- **Current defects found in audit:**
  1. `InfoContent::memberClicked` (`info_box.cpp:650-686`) has **no `"View Profile"` option**—ordinary members immediately open a 1:1 chat, and admins only see `"Message"` / `"Make/Dismiss admin"` / `"Remove from group"`.
  2. No search/filter for large group member lists.
  3. `info_box.cpp:291,587,651` checks `member.jid == _me` via raw string equality (fails when group stores `@lid` and `_me` is PN or vice versa).
  4. `InfoContent` gates `Action::Block` on `_chat.endsWith("@s.whatsapp.net")`, blocking `@lid` contact blocking, and shows raw `@lid` digits under `"Mobile"`.
  5. Clicking a member has no back-navigation stack (`Group Profile -> Participant Profile -> Back to Group Profile`).

#### 6.2 Dependencies
- **Phase 5A** (`merge_lid` updating `group_members`, canonical JID resolution) & **Phase 5B** (unified profile + push/pop navigation stack).

#### 6.3 Affected Components & Files
- `app/SourceFiles/window/info_box.{h,cpp}` (group member row interactions, `"View Profile"` menu action + click behavior, member search filter, PN/LID canonical comparison for `"you"`, back-stack navigation from group -> member -> back to group)
- `app/SourceFiles/window/main_window.{h,cpp}` (`showInfo` / `showInfoColumn` / `showProfile` routing when viewing self vs participant)
- `core/tz-core/src/account.rs` (deduplicate canonicalized `meta_members` before emitting `ChatInfo`, canonicalize `my_role` across both `me_pn` and `me_lid`, allow blocking `@lid` contacts when supported or resolve canonical PN)
- `core/tz-core/src/store/mod.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}` (expose canonical PN vs LID cleanly so profile displays phone number only when a real PN exists)

#### 6.4 Architectural Decisions & Reuse
- **Reuse the exact Unified Contact Profile (`InfoContent`) and navigation stack from Phase 5B**—do not create a separate "GroupMemberProfileBox".
- **Interaction convention (matching Telegram Desktop):**
  - Left-clicking a participant's avatar/row (or choosing `"View Profile"` from context menu): opens their unified Contact Profile (or Own Profile if self) pushed onto the info navigation stack with Back returning to the group!
  - Right-click (or admin menu button on row): shows `"View Profile"`, `"Message"`, and—only when current user has verified admin/owner authorization (`_myRole`) and target is eligible—`"Make group admin"` / `"Dismiss as admin"` / `"Remove from group"`.

#### 6.5 Implementation Requirements
1. **Participant Profile Access & Search (`info_box.{h,cpp}`)**:
   - Add `"View Profile"` to the participant context/action menu for **all** members (ordinary users and admins alike).
   - Allow opening participant profile from member click/avatar in both the group member list and a new inline group member search/filter box (useful for 100–1000+ member groups).
   - Pushing a participant profile preserves the group's scroll/search state and allows Back / Escape to pop back to the group profile cleanly.
2. **Identity, Privacy & Group/Contact Scope Separation (`account.rs`, `store/mod.rs`, `bridge`, `info_box.cpp`)**:
   - Canonicalize `"you"` check against both `_core->selfJid()` and `_core->selfLid()` (`isSelf(jid)` helper).
   - Deduplicate `members` emitted in `ChatInfo` when PN + LID map to the same person.
   - Fetch contact details / full picture / common groups for unsaved or `@lid`-only participants without fabricating a phone number when only an LID is available (respect WhatsApp privacy settings for photo/About/last seen).
   - Ensure shared media counts & browsers inside a participant's profile strictly reflect **1:1 chat scope** with that participant (empty/0 if no 1:1 chat exists), completely distinct from the group's shared media scope!
3. **Preserve Admin Controls & Authorization**:
   - Keep existing admin/owner role guards (`_myRole`, owner protection, removed-from-group read-only state) intact; never expose admin actions to non-admins.

#### 6.6 Acceptance Criteria
- [ ] Both ordinary members and admins can open any participant's profile (saved contact, unsaved contact, or `@lid` member) from the group member list and member search.
- [ ] Group -> Participant Profile -> Back returns cleanly to the group profile with scroll/search intact; opening own member entry routes cleanly to Own Profile.
- [ ] Participant profile shows accurate phone (only when PN is known), About, presence (respecting privacy), common groups, and strictly 1:1-scoped shared media (never leaking group media).
- [ ] Admin actions (`Make/Dismiss admin`, `Remove`) remain strictly gated by role and unchanged in behavior.

#### 6.7 Validation Strategy & Commands
- **Rust tests (`account.rs` / `store/mod.rs`):** Test `my_role` calculation when `me` is PN vs LID, member deduplication on PN/LID collision, and group vs 1:1 shared media scope isolation.
- **C++ tests:** Test participant identity matching (`isSelf` across PN/LID), member search filtering, and profile navigation stack push/pop state.
- **Manual verification:** Open a group as ordinary member and as admin; search members, open member profiles (with and without existing 1:1 chat), inspect shared media scope, and test Back/Escape + admin actions.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  Push-Location core; cargo test --workspace --offline; Pop-Location
  ```

---

### Phase 7A — Native Settings Audit, Organization & Capability Parity (Roadmap §5.6)

#### 7.1 Context & Entry State
- **Predecessor:** Phases 3 (Sound packs/events), 4 (Feedback controller), 5B/5C (Unified profiles), 6 (Participant profiles).
- **Important execution note:** Roadmap §8 notes Phase 7A may be split into independent category-based implementation batches if large (recommended split: **Batch 7A-1**: Native `lib_ui` settings foundation, search, Main, Account, Extra relocation, Notifications & Sounds, Privacy & Security, Chat Settings; **Batch 7A-2**: Chat Folders, Advanced [Data & Storage + Desktop Integration], Speakers & Camera, Battery & Animations, Language/Help audit).
- **Current defects found in audit:**
  - `SettingsBox` paints custom rows (`Type::Row`, `Type::Toggle`, `Type::Button`, `Type::Divider`, `Type::Footer`) instead of reusing `lib_ui`'s `Ui::SettingsButton`, `Ui::BoxContentDivider`, `Ui::FlatLabel`, `Ui::VerticalLayout`, `Ui::SlideWrap`.
  - `Page::Extras` mixes Screen Privacy granularity, `Format as you type`, `Sync group reads when read receipts are off`, shortcuts, and `Check for updates`.
  - `PrivacyBox` (`account_boxes.cpp`) redundantly duplicates `Page::Privacy`; `ShortcutsBox` displays wrong mute shortcut (`Ctrl+Shift+M` vs `Ctrl+Alt+M`).
  - Missing settings search, Speakers & Camera device selection/test, Data download path / ask-for-path, Desktop integration options (title bar / monochrome tray / spellcheck / update check placement), Battery & Animations granularity.

#### 7.2 Approved Capability Inventory, Gap Matrix & Target Settings Tree (Planning Gate)

##### A. Initial -> Target Settings Tree & Extra-Setting Relocation Map

| Old Location (`settings_box.cpp` / dialogs) | Setting / Key | Target Location | Action |
|---|---|---|---|
| **Main** (`Page::Main`) | Profile cover, My Account, Notifications, Privacy, Chats, Advanced, Scale, Shortcuts, Footer | **Main** (`Settings::Main`) | Keep; add **Settings Search**, **Chat Folders**, **Speakers and Camera**, **Battery and Animations**, **Attribution (§5.4)**; remove `Extras` dumping ground once relocated. |
| `ProfileBox` (`account_boxes.cpp`) | Edit name, About, photo, Log out | **My Account** (`Settings::Account`) | Unify as native scrollable Settings page (and keep `MainMenu` profile entry routing there or sharing component). |
| `Page::Extras` | `privacy/screen`, `privacy/screen_{previews,messages,media,names,avatars}` | **Privacy and Security** (`Settings::Privacy`) | **Relocate** into dedicated *Screen Privacy* subsection inside Privacy & Security (keys unchanged!). |
| `Page::Extras` | `privacy/sync_group_reads_without_receipts` | **Privacy and Security** | **Relocate** next to `Read Receipts` / `Private group reads` (keeping `PrivateGroupReads()` precedence). |
| `Page::Extras` | `chats/format_as_you_type` | **Chat Settings** (`Settings::Chat`) | **Relocate** into *Messages / Formatting* subsection. |
| `Page::Extras` | `Check for updates` | **Advanced -> Version & Updates** (and/or Main About/Updates row) | **Relocate**; keep GitHub release check logic (`Bridge::NewerReleaseTag`). |
| `Page::Extras` | Shortcut rows (`Ghost mode`, `Modern look`, `Auto downloads`) | *(Retire redundant links)* | Settings Search replaces cross-page shortcut links; keep a tiny **Whatagram Extras / Experimental** section *only* if any genuinely experimental option needs isolation with clear risk explanation. |
| `Page::Chats` (buggy L1320) | `"Modern look"` description below Main Menu toggles | **Chat Settings -> Themes & Look** | Fix description placement directly under `Modern look` toggle. |
| `Page::Chats` | `dialogs/status_tab`, `menu/show_*`, `dialogs/archive` | **Chat Settings -> Chat List & Menu** (or **Chat Folders** for archive/tabs) | Group cleanly with clear headings. |
| `Page::Chats` | `chats/send_typing`, `privacy/link_previews` | **Privacy and Security** (or cross-linked cleanly without duplicate state) | Audit ownership; keep single source of truth (`privacy/link_previews` in Privacy, or clearly labeled in Chat Privacy). |
| `PrivacyBox` (`account_boxes.cpp`) | Legacy modal privacy picker | *(Retire)* | Route `SettingsCallbacks::showPrivacy` to `SettingsBox` -> `Privacy` page so there is **one** Privacy UI. |
| `Page::Advanced` | `Page::Data` (`download/*`, `data/clean_old`, `Clear media cache`) | **Advanced -> Data and Storage** | Keep & enrich with download path, ask-for-path, truthful cache breakdown. |
| `Page::Advanced` | `advanced/animations` | **Battery and Animations** (`Settings::Battery`) | **Relocate** into Battery & Animations with granular controls + OS battery-saver signal (preserving `advanced/animations` key compatibility!). |

##### B. Capability Gap Matrix (Roadmap §5.6.2 & §5.6.4)

| Telegram Reference Category / Control | Local Status | Decision | Target & Implementation Notes |
|---|---|---|---|
| **Settings Search** (Main page) | Missing | **Implement** | Filterable index over all supported settings titles/keywords/pages; clicking navigates directly to page & highlights/scrolls to control. |
| **My Account** (name, bio/about, photo, phone, QR/link, logout) | Partial (`ProfileBox`) | **Adapt & Unify** | Native Settings page using `Bridge::Profile`; show phone/JID truthfully; no fake username/birthday/stories. |
| **Notifications & Sounds** (private/group, desktop, flash, sound packs, per-event sounds, previews, badges, Windows vs custom corners/count, accept calls) | Partial (Phase 3 completes packs) | **Modernize** | Add **Notification Preview** widget, **Sound Volume** slider (`notifications/volume`), Focus Assist / DND awareness check on Windows if API viable, pack-aware toggles from Phase 3. |
| **Privacy & Security** (last seen, online, photo, about, groups, calls, read receipts, timer, blocked, ghost, screen privacy, private group reads) | Partial | **Consolidate & Extend** | Relocate Screen Privacy & Sync Group Reads; retire duplicate `PrivacyBox`; add **Linked Devices** view/unlink if supported by `whatsapp-rust` (verify `account.rs` first; if unsupported, document & defer cleanly); audit **Local Passcode Lock** (`Ui::PasswordInput`, explicit device-lock semantics—no false claims of re-encrypting memory). |
| **Chat Settings** (Emerald/Telegram themes, night mode, modern look, wallpaper, message layout, send key, double-click, kept deletions, format-as-you-type, sticker sounds, emoji options) | Partial | **Reorganize & Fix** | Fix misplaced description; add wide-screen / adaptive layout toggle if applicable; audit emoji replacement/large emoji options against `system_emoji.cpp` & `emoji_panel.cpp`. |
| **Chat Folders** (`All`, `Unread`, `Personal`, `Groups`, `Status`) | Partial (`filter_tabs.cpp`) | **Audit & Expose** | Expose tab visibility/reordering/custom local folder rules (unread/personal/groups/archive placement) if cleanly backed by `Store`; explicitly label as **local** folders (no cloud folder sharing). |
| **Advanced — Data & Storage** (auto-download, 3-mo cleanup, clear cache) | Partial | **Extend** | Add **Default download location** & **Ask where to save each file** (`Save As`), truthful media cache vs export separation (never touch encrypted `archive.db` or user exports on clear cache!). Connection/proxy settings: inspect `whatsapp-rust-tokio-transport` / `ureq` proxy support first; expose **only** if transport actually supports it. |
| **Advanced — Desktop Integration** (autostart, start minimized, close to tray, sync with phone, updates) | Partial | **Extend** | Relocate `Check for updates`; add **Title bar unread/chat name** & **Monochrome tray icon** (verify `tray.cpp`), **System spellchecker** (if `lib_ui` / Windows API viable without heavy deps, else defer), **Hardware video decode** toggle if Qt Multimedia supports toggling cleanly, **Export data / chat** entry point. |
| **Speakers and Camera** (audio output/input, mic level test, camera select & preview, accept calls here) | Missing | **Implement (Real Paths)** | Enumerate via `QMediaDevices` / `cpal` host devices; persist device IDs; pass selected devices into `calls.rs` (`spawn_mic` / `spawn_speaker`), `VoiceRecorder`, `AudioPlayer`, `Sound`, and `CallPanel` camera preview! Stop mic/camera capture immediately on page leave; handle hotplug & unavailable fallback cleanly. |
| **Battery and Animations** (interface animations, animated stickers, emoji, chat/call effects, OS battery saver) | Partial (`advanced/animations`) | **Implement** | Granular toggles (`animations/interface`, `animations/stickers`, `animations/calls`) + Windows `SYSTEM_POWER_STATUS` (`GetSystemPowerStatus` battery saver flag) auto-override preserving user's saved toggles when power saver turns off. |
| **Language** | Missing | **Honest Audit / Omit** | App is 100% English hardcoded strings (`u"..."_q`). Do **not** add a fake Language selector; document full i18n/Qt Linguist extraction as a separate future milestone. |
| **Excluded Telegram Features** | N/A | **Explicitly Excluded** | Telegram Premium, Stars, Business subscriptions, Gifts, Ton/Wallet, Telegram Bots/Payments, Cloud Sessions / Account self-destruct TTL, Channel boost/reactions. |

#### 7.3 Dependencies
- **Phases 3, 4, 5B, 6** (consolidates all preferences and uses Phase 4 feedback for errors/sync).

#### 7.4 Affected Components & Files
- `app/SourceFiles/window/settings_box.{h,cpp}` (refactor `SettingsPage` to `lib_ui` `Ui::VerticalLayout` + `Ui::SettingsButton` + `Ui::BoxContentDivider` + `Ui::FlatLabel` + `Ui::SlideWrap`, add search, scroll/page history preservation, new pages)
- `app/SourceFiles/window/settings/` (optional modular split of pages: `settings_main.cpp`, `settings_notifications.cpp`, `settings_privacy.cpp`, `settings_chat.cpp`, `settings_data.cpp`, `settings_advanced.cpp`, `settings_calls.cpp`, `settings_battery.cpp`, registered in `app/CMakeLists.txt` so `settings_box.cpp` doesn't exceed 3,000 lines)
- `app/SourceFiles/window/account_boxes.{h,cpp}` (retire `PrivacyBox`, fix `ShortcutsBox` shortcut mismatch `Ctrl+Alt+M`, unify `ProfileBox`)
- `app/SourceFiles/window/tray.{h,cpp}` (monochrome tray icon option if added), `window/sound.{h,cpp}` (notification volume + output device), `window/call_panel.{h,cpp}` (selected mic/speaker/camera), `media/audio_player.{h,cpp}`, `history/voice_recorder.{h,cpp}`
- `core/tz-core/src/calls.rs`, `account.rs`, `core/tz-ffi/src/lib.rs`, `app/SourceFiles/bridge/bridge.{h,cpp}` (audio device selection in `cpal`, proxy/linked-devices check if supported)
- `app/SourceFiles/telezap.style`

#### 7.5 Architectural Decisions & Reuse
- **Modularize Settings Pages using `lib_ui` primitives** (`Ui::VerticalLayout`, `Ui::SettingsButton`, `Ui::BoxContentDivider`, `Ui::FlatLabel`, `Ui::SlideWrap`, `Ui::FadeWrap`, `Ui::Radiobutton`, `Ui::Slider` / existing slider, `Ui::InputField` for search, `Ui::PasswordInput` if local passcode lock is included).
- **Single Source of Truth (`Settings::Store` / centralized accessors)**: Keep existing `settings.ini` keys stable (`ui/*`, `notifications/*`, `chats/*`, `privacy/*`, `download/*`, `data/*`, `advanced/*`, `badge/*`, `calls/*`, `stickers/*`, `menu/*`, `dialogs/*`); if any key moves or gains a new schema, migrate idempotently without losing existing user values.
- **No Eager Construction**: Build only the active `SettingsPage` on demand; destroy camera/mic capture handles immediately when leaving `Speakers and Camera`.

#### 7.6 Implementation Requirements
1. **Refactor `SettingsBox` Host & Navigation (`settings_box.{h,cpp}`)**:
   - Preserve scroll offset per visited page on push/pop stack; support Escape/Back/keyboard focus; preserve resize & interface scale responsiveness.
   - Add live **Settings Search** on `Page::Main` indexing page, section, title, and keywords, navigating straight to the target page and scrolling/highlighting the matched row.
2. **Batch 7A-1 (Core, Main, Account, Notifications, Privacy, Chats, Extra Relocation)**:
   - Unify `My Account` page; retire redundant `PrivacyBox`; fix `ShortcutsBox` (`Ctrl+Alt+M`).
   - Relocate every `Page::Extras` setting to its proper home (`Privacy` / `Chats` / `Advanced`) while keeping existing `settings.ini` keys working seamlessly.
   - Complete Notifications & Sounds UI (live notification preview card, sound volume slider, pack-aware controls from Phase 3).
   - Complete Privacy & Security (actual server state sync + rollback/error feedback via Phase 4; truthful handling of linked devices / local passcode lock if implemented).
   - Complete Chat Settings (fix misplaced Modern look description; clean subsections).
3. **Batch 7A-2 (Chat Folders, Data & Storage, Desktop Integration, Speakers & Camera, Battery & Animations)**:
   - **Data & Storage**: Default download directory + `"Ask where to save each file"`, truthful storage usage breakdown (encrypted media cache vs archive), safe cache clearing.
   - **Desktop Integration**: Update check relocated here (`Help / About / Updates` section), title bar/tray options, export shortcut.
   - **Speakers and Camera**: Real `QMediaDevices` / `cpal` enumeration, mic input level meter test, camera preview (`QMediaCaptureSession` / `QVideoSink`) with guaranteed teardown on page exit/close, device hotplug fallback, and wiring into `calls.rs` + `VoiceRecorder` + `AudioPlayer`/`Sound`.
   - **Battery and Animations**: Granular animation flags (`interface`, `stickers`, `calls`) + Windows battery-saver listener (`GetSystemPowerStatus` / `WM_POWERBROADCAST`) that temporarily pauses heavy animations without overwriting user preferences.
   - **Language**: Omit nonfunctional selector; document in report.
4. **Update `IMPLEMENTATION_PROGRESS.md` Deliverable Requirements (per §5.6.6)**:
   - Include final before/after settings tree, completed capability gap matrix, upstream component mapping, preference migration notes, Extra-setting relocation summary, and deferred/unsupported capability list.

#### 7.7 Acceptance Criteria
- [ ] Zero controls in Settings are inert, decorative, or expose unsupported Telegram services.
- [ ] Every existing `Page::Extras` setting is relocated cleanly and retains its persisted user value across upgrade.
- [ ] Settings Search locates controls across nested pages and navigates directly to them.
- [ ] Server-backed privacy settings show loading/actual state and surface failures via Phase 4 without claiming success prematurely.
- [ ] Speakers & Camera enumerates real devices, tests mic level & camera preview safely, stops capture immediately on leaving the page, and survives hotplug/missing devices.
- [ ] Battery saver override restores the user's saved animation choices when disengaged.
- [ ] All pages adapt cleanly to `100%..200%` scale, window resize, keyboard navigation, and all 5 themes.

#### 7.8 Validation Strategy & Commands
- **C++ tests:** Test preference persistence & idempotent migration, Settings Search query matching, battery-saver temporary override restoration, `SettingsChanges()` propagation, and device fallback when configured device ID disappears.
- **Rust tests:** Test `calls.rs` device selection fallback when named device is missing/unavailable.
- **Manual verification:** Walk through every settings page, search, Back/Escape scroll preservation, audio/camera preview start & teardown, and compare representative screens against the 13 Telegram Desktop reference screenshots (using non-sensitive sample data).
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  Push-Location core; cargo test --workspace --offline; Pop-Location
  ```

---

### Phase 7B — Branding Attribution & Emerald Theme Fidelity Audit (Roadmap §5.4 & §5.5)

#### 7.1 Context & Entry State
- **Predecessor:** Phase 7A (so the theme audit covers every finalized UI surface: chat, profiles, spacious shared media, operational feedback, and modernized settings).
- **Current state:**
  - `MainMenu` (`main_menu.cpp:170-180`) and `SettingsBox` (`settings_box.cpp:1110,1697`) show plain text name + dynamic version without `@lucasvhol` or `[GitHub icon] GitHub` links.
  - `theme.cpp` defines `Kind::WhatsAppDark` (3) and `Kind::WhatsAppLight` (4) labeled `"WhatsApp Dark"` and `"WhatsApp Light"` in `settings_box.cpp:1286-1287`.
  - `kWhatsAppLight` omits ~50+ `colors.palette` keys (inheriting Telegram-blue `filterInputBorderFg: #54c3f3`, `historyUnreadBarFg: #538bb4`, `msgInShadow: #748ea229`, `msgServiceBgSelected: #96b38ba2`, low-contrast white text on `#25d366` `dialogsUnreadBg`), and zero `app/SourceFiles/` widgets subscribe to `style::PaletteChanged()`.

#### 7.2 Dependencies
- **Phase 7A** (final settings UI exists to audit).

#### 7.3 Affected Components & Files
- `app/SourceFiles/window/settings_box.cpp` (Main/About footer attribution + theme tile names `"Emerald Night"` / `"Emerald Day"`)
- `app/SourceFiles/window/main_menu.cpp` (verify/align bottom attribution if applicable alongside Settings version area)
- `app/SourceFiles/window/theme.{h,cpp}`, `app/SourceFiles/telezap.style`
- `third_party/Resources/` or `app/Resources/` (permitted monochrome GitHub mark SVG/PNG icon + provenance entry in `third_party/Resources/PROVENANCE.md`)
- `README.md`, `docs/`, `app/SourceFiles/` widgets caching palette-derived pixmaps/colors (subscribe to `style::PaletteChanged()`)

#### 7.4 Architectural Decisions & Reuse
- **Attribution (`Ui::FlatLabel` / `Ui::LinkButton` + `QDesktopServices::openUrl`)**:
  - Extend the existing centered name/version footer area in Settings (and verify `MainMenu` consistency) with two compact centered rows below `Version X.Y.Z`:
    ```text
             Whatagram
             Version X.Y.Z
          Made by @lucasvhol
          [GitHub icon] GitHub
    ```
  - `@lucasvhol` links to `https://github.com/lucasvhol` (independent link; `"Made by "` is non-link text).
  - `[GitHub icon] GitHub` is **one** single clickable & keyboard-activatable (`Tab`/`Enter`/`Space`) element linking to canonical `https://github.com/lucasvhol/whatagram` (never derived from git remotes).
  - Reuse `lib_ui` `ClickHandler` / `AbstractButton` / `FlatLabel` with `st::windowActiveTextFg` / `st::lightButtonFg` and theme-adaptive monochrome GitHub icon (`style::color` colorized).
- **Theme Compatibility (`theme.{h,cpp}`)**:
  - Keep `enum class Kind { Day=0, Night=1, Green=2, WhatsAppDark=3, WhatsAppLight=4 }` numeric values and `settings.ini` keys (`ui/theme`, `ui/dark_theme`, `ui/whatsapp_theme_offered`) **100% unchanged** so saved user selections migrate transparently!
  - Rename user-facing labels/strings/previews/docs only: `WhatsApp Dark` -> **Emerald Night**, `WhatsApp Light` -> **Emerald Day** (preserving `Night Green`, `Night`, `Day`).
- **Evidence-Driven Palette Audit**:
  - Capture/verify current WhatsApp Web semantic CSS/WDS tokens (if developer provides an authenticated computed-style export/screenshot, treat it as primary authority; otherwise clearly document that secondary WDS references like `wa-ui` / `whatsapp-tokens` / `dark-whatsapp` were used and **do not** claim verified live official WhatsApp Web CSS fidelity without access).
  - Fix only evidenced discrepancies, Telegram-blue inheritance leaks in `kWhatsAppLight` / `kWhatsAppDark`, `Overlay()` alias-ordering skips, WCAG contrast issues (e.g., `dialogsUnreadFg` over `#25d366`), and `style::PaletteChanged()` cache invalidation across all new/old widgets.

#### 7.5 Implementation Requirements
1. **Branding Attribution (§5.4)**:
   - Add permitted monochrome GitHub Octicon SVG/icon (MIT licensed, recorded in `THIRD_PARTY.md` / `PROVENANCE.md`).
   - Implement the 4 centered rows using dynamic `QCoreApplication::applicationVersion()`, compact spacing, separate `@lucasvhol` link and unified `[icon] GitHub` link button, accessible names, keyboard activation, and theme-adaptive icon/link colors.
2. **Theme Renaming & Migration (§5.5.1)**:
   - Update all user-facing theme names in `settings_box.cpp`, theme previews, and `README.md` (`Emerald Night`, `Emerald Day`), keeping `Kind` enum integers and `settings.ini` keys unchanged.
3. **Palette Audit, Light-Mode Inheritance Fix & `ApplyColors` Hardening (§5.5.3–5.5.4)**:
   - Audit every key in `third_party/lib_ui/ui/colors.palette` against `kWhatsAppDark` and `kWhatsAppLight` (and `kModernDark`/`kModernLight`).
   - Fix `Overlay()` / `ApplyColors()` so alias references across base + overrides resolve cleanly (two-pass or alias-aware resolution, logging any unrecognized keys in debug builds so silent omissions are caught).
   - Eliminate unintended Telegram-blue leaks in `kWhatsAppLight` (`filterInputBorderFg`, `historyUnreadBarFg`, `msgInShadow`, `msgOutShadow`, `msgServiceBgSelected`, `historyScrollBarBg`, `titleButtonBgOver`, `toastBg`/`toastFg`, etc.) and verify `historyOutIconFg` / `historyOutIconFgSelected` read-tick colors across bubbles, photos, stickers, and dialogs.
   - Check contrast ratios (WCAG AA readability) on unread badges, active buttons, selected rows, disabled labels, timestamps, placeholders, and feedback toasts/banners; adjust `dialogsUnreadFg` / badge pairing only where justified and documented.
   - Audit `style::PaletteChanged()` across `app/SourceFiles/` so cached icons, userpics, avatars, thumbnails, or custom QPixmaps refresh immediately on theme round-trips (`Emerald Night` <-> `Emerald Day` <-> `Night Green` <-> `Night` <-> `Day`, with/without `Modern look` and custom wallpapers).
4. **Produce Palette Comparison Matrix in `IMPLEMENTATION_PROGRESS.md`**:
   - Table with: Semantic role / palette key | Prior local color | Reference color & source | Discrepancy | Decision (keep/change) & rationale | Contrast check.

#### 7.6 Acceptance Criteria
- [ ] Attribution shows 4 compact centered rows with dynamic version, working `@lucasvhol` link, single clickable `[GitHub icon] GitHub` link (`https://github.com/lucasvhol/whatagram`), keyboard activation, and both light/dark theme contrast.
- [ ] User-facing labels read `Emerald Night` and `Emerald Day` everywhere; existing `ui/theme=3/4` settings load unchanged; `Night Green`, `Night`, `Day`, and wallpapers work identically.
- [ ] Zero Telegram-blue inheritance leaks in `Emerald Day` / `Emerald Night`; read ticks remain clearly distinguishable; contrast checks pass on unread badges, buttons, selected states, and settings.
- [ ] Rapid round-trip switching across all 5 themes + Modern look updates all open surfaces (main window, chat, profiles, spacious shared media, media viewer, operational feedback, settings) with zero stale colors.

#### 7.7 Validation Strategy & Commands
- **C++ deterministic tests:** Test `Theme::Apply` / `ApplyColors` key validation (zero unknown/skipped keys in `kWhatsAppDark`/`kWhatsAppLight`/`kModern*`), round-trip switching across all 5 `Kind` values, `ui/theme` numeric compatibility & `SetNightMode` pairing, and programmatic WCAG contrast ratio assertions on foreground/background pairs (`dialogsUnreadFg`/`dialogsUnreadBg`, `activeButtonFg`/`activeButtonBg`, `windowFg`/`windowBg`, `windowSubTextFg`/`windowBg`, `msgOutDateFg`/`msgOutBg`, `toastFg`/`toastBg`).
- **Manual visual audit:** Capture & compare non-sensitive screenshots of chat list, 1:1 & group chat, composer, settings, unified profile, spacious gallery, file rows, menus, media viewer, and operational feedback across `Emerald Night` & `Emerald Day`.
- **Commands:**
  ```powershell
  cmake --build out\build --config RelWithDebInfo
  ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
  ```

---

### Phase 8 — Independent Final Regression, Performance & Packaging Audit (Roadmap §8 & §9)

#### 8.1 Context & Entry State
- **Predecessor:** All implementation phases (2 through 7B) complete.

#### 8.2 Dependencies
- **Phases 2, 3, 4, 5A, 5B, 5C, 6, 7A, 7B**.

#### 8.3 Scope & Activities
1. **Full Code & Architecture Review**:
   - Inspect full diff across `app/` and `core/` for resource leaks, dangling timers/QMediaPlayers/network replies, thread-safety / Qt UI-thread violations, SQLCipher/encryption integrity, privacy leaks in logs, and code duplication.
   - Safely remove genuinely obsolete legacy code (e.g., retired compact `SharedMediaBox` or duplicate `PrivacyBox` once verified unused; unused icons/styles if safe). Do **not** remove `third_party/` or shared assets required by `lib_ui`.
2. **Full Regression Test Suite & End-to-End Verification**:
   - Run full C++ test suite (`ctest`), full Rust workspace test suite (`cargo test --workspace --offline`), and scalability benchmarks (`store_bench` + gallery benchmarks on 100 / 1,000 / 10,000 / 25,000 items).
   - Run diagnostic CLI checks on `Whatagram.exe`: `--check-media` (Ogg/Opus encode check), offline launch (`TELEZAP_OFFLINE=1`), accessibility/keyboard navigation walk, theme switching, link preview fixtures, sound packs, mass media failure handling, profile/gallery/participant navigation, and settings migration from a legacy `v1.2.0` `settings.ini` fixture.
3. **Packaging & Provenance Verification**:
   - Verify `THIRD_PARTY.md`, `third_party/Resources/PROVENANCE.md`, and `LICENSE` accurately list every newly added sound asset, GitHub icon, or adapted algorithm (`whatSnap` `ringback.rs` commit, `tdesktop` adaptations).
   - Build portable `.zip` and WiX `.msi` via `pwsh installer/build-installer.ps1`, inspect `dist/Whatagram-<version>/` for all required Qt/FFmpeg/OpenSSL runtime files, and verify clean offline startup of the packaged portable build.
4. **Final Handoff Report (`IMPLEMENTATION_PROGRESS.md`)**:
   - Complete all Roadmap §9 final report sections: work items summary, asset inventory/licensing & event mappings, status/notification lifecycle & high-volume results, profile/gallery/data integration & scalability numbers, attribution destinations, theme palette audit matrix, settings gap matrix & final hierarchy, Extra-setting relocation summary, migration results, deferred/unsupported capabilities, regression & packaging results, known environmental limitations, and concise manual verification checklist.

#### 8.4 Acceptance Criteria
- [ ] Zero build warnings/errors in `RelWithDebInfo` C++ & Rust targets; all Rust tests and C++ tests pass 100% after final edits.
- [ ] Legacy `settings.ini` and SQLCipher `archive.db` (v24) upgrade cleanly without data loss or preference resets.
- [ ] Portable `.zip` and `.msi` packages build cleanly and run offline with sounds, media decoding, themes, and profiles working.
- [ ] `IMPLEMENTATION_PROGRESS.md` is complete, accurate, and clearly distinguishes verified observations from remaining manual checks or external limitations.

#### 8.5 Validation Commands
```powershell
Push-Location core
cargo test --workspace --offline
cargo run --release -p tz-core --example store_bench
Pop-Location
cmake --build out\build --config RelWithDebInfo
ctest --test-dir out\build -C RelWithDebInfo --output-on-failure
out\build\app\RelWithDebInfo\Whatagram.exe --check-media
pwsh installer/build-installer.ps1
```

---

## 5. Cross-Phase Risks & Mitigations Summary

| Risk / Blocker | Affected Phases | Mitigation |
|---|---|---|
| **Proprietary audio asset licensing in `whatSnap`** | Phase 3, Phase 8 | Audit `whatSnap` repo license & `sounds/` provenance first; if proprietary WhatsApp audio redistribution is not legally clear, document blocker and use verified distributable/synthesized assets + user import without mislabeling. |
| **No authenticated WhatsApp Web session for live CSS extraction** | Phase 7B | Request computed-style export/screenshots from developer if needed; use verified local palette + documented WDS token references (`wa-ui`, `whatsapp-tokens`), and explicitly document verification limits without claiming unverified official CSS parity. |
| **Qt `QNetworkAccessManager` internal DNS re-resolution (TOCTOU)** | Phase 2 | Pre-resolve via `QHostInfo` before every request and redirect hop to block private/loopback/CGNAT/link-local IPs; document `QNAM` socket-pinning boundary unless custom socket factory is warranted. |
| **Unpushed local changes across 81 files** | All Phases | Never `git checkout`/`git reset`; treat working tree as authoritative baseline and verify each phase's starting state against actual files. |
| **Sandbox vs native Windows build permissions** | All Phases | When executing in restricted/sandboxed sessions, run `cargo test` with writable `--target-dir` if `core/target` is locked, and run `cmake --build` / `installer/build-installer.ps1` with access to `D:\Qt\6.12.1`, `D:\tools\vcpkg`, and `out\build`. |
| **SQLCipher schema v24 -> v25 migration safety** | Phase 5A, Phase 8 | Wrap migration in a single SQLite transaction, preserve all existing messages/drafts/settings, and add dedicated v24->v25 upgrade unit tests before touching UI. |
