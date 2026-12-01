# Whatagram — Development Roadmap and Master Specification

## 1. Mission and execution contract

Continue development of Whatagram, a native WhatsApp desktop client with Telegram Desktop's presentation and interaction conventions. Resolve link preview defects; complete WhatsApp audio integration; modernize application-wide operational feedback; restore the practical browsing capabilities of Telegram-style profiles and shared media; enable group participant profile access; add project attribution; audit and refine the WhatsApp-inspired themes; and modernize the native settings architecture and applicable feature coverage.

This is an incremental development cycle, not a rewrite. Preserve all working messaging, media, synchronization, calls, privacy, storage, packaging and UI functionality. Prefer native components, measured improvements, predictable behavior, and maintainable code over superficial visual parity or unnecessary abstractions.

**Execution contract:** This document is the authoritative specification, not authorization to implement every phase in one session. In the initial session, inspect the local checkout, establish baselines and produce `IMPLEMENTATION_PLAN.md` for approval. Do not change application source during planning. After approval, implement only the explicitly assigned phase in each session. At the end of each phase, build, test, review changes and update `IMPLEMENTATION_PROGRESS.md` with results, decisions, limitations and handoff information. Keep the application working. Do not make unrelated changes or automatically commit/push unless authorized.

## 2. Architecture and references

- Canonical project: https://github.com/lucasvhol/whatagram
- Telegram Desktop: https://github.com/telegramdesktop/tdesktop — primary reference for interaction patterns, native components, media views, profile navigation and palette conventions, settings hierarchy and desktop preference behavior.
- whatSnap: https://github.com/aryanchoudharypro/whatSnap — designated source for WhatsApp sound assets and reference for call-tone behavior.
- ZapFast: https://github.com/crmne/zapfast — reference for applicable WhatsApp functionality.
- WhatsApp Web: https://web.whatsapp.com/ — primary theme and behavioral reference when accessible.
- Supplied Telegram screenshots: functional and visual references for profiles, category counts, media grids, chronological organization, video durations and detailed file lists. Ask for the reference images if they are not available locally; use upstream implementations in the meantime.
- Supplied Telegram settings screenshots (13 images): reference for settings hierarchy, control types, categories, notification placement, device selection and power saving. Use the screenshots if available locally; otherwise inspect upstream and record reference limitations.

### 2.1. Published baseline and local checkout precedence

The published `main` baseline examined on 2026-11-30 is commit `0697c1e8a97c5f2df3bbb1df7ef664b505466fcc`. The developer reports newer unpushed local changes; the local checkout is the authoritative implementation. Inspect its status and diffs first. Do not reset, overwrite or assume that published defects remain present. Verify each issue and classify it as already fixed, partially fixed, or outstanding.

The public repository is a C++20/Qt 6 client using Telegram Desktop's `lib_ui` and associated libraries, with a Rust `whatsapp-rust` backend and a `cxx` bridge. It is not a complete checkout of Telegram Desktop's application layer. The README describes an encrypted SQLCipher archive and encrypted media cache. Retain these boundaries, security properties and native rendering; do not introduce Electron, a browser renderer or another runtime framework. Adapt upstream Telegram application-level widgets only where their dependencies can be reasonably separated from Telegram's protocol/session models. If direct reuse is impractical, implement the equivalent native behavior using existing Whatagram components and `lib_ui`, documenting why.

Published integration starting points (verify current local paths and symbols):

| File | Responsibility |
|---|---|
| `app/SourceFiles/window/theme.cpp`, `theme.h` | Native palettes, theme selection and persistence |
| `app/SourceFiles/window/settings_box.cpp` | Settings and theme/branding UI |
| `app/SourceFiles/window/shared_media_box.cpp`, `.h` | Current shared media browser |
| `app/SourceFiles/window/info_box.cpp`, `.h` | Profile and information UI |
| `app/SourceFiles/window/media_view.cpp`, `.h` | Existing media viewer |
| `app/SourceFiles/window/link_preview.cpp`, `.h` | Link preview functionality |
| `app/SourceFiles/window/sound.cpp`, `.h` | Existing sound infrastructure |
| `app/SourceFiles/window/notifications.cpp`, `.h` | Notification routing; distinguish this from operational feedback |
| `app/SourceFiles/window/main_window.cpp` | Window/navigation integration |
| `app/SourceFiles/bridge/bridge.cpp`, `.h`, `core/` | Backend events, storage, media queries and transport |
| `app/SourceFiles/telezap.style`, `third_party/Resources/` | Native styles and vendored assets |

Do not import entire reference projects as dependencies. Respect licensing and provenance; preserve GPL obligations and existing third-party credits. Pin revisions for imported assets or adapted code. Follow clean-room boundaries where required; do not imply code copying is clean-room work.

## 3. Functional fixes: link previews

### 3.1. Metadata retrieval and anti-bot challenge handling

Observed: URLs such as `resetera.com` sometimes display a preview title such as “Just a moment...” in Whatagram, while the official clients reportedly display valid previews. The likely explanation is a challenge page being interpreted as metadata; validate this rather than treating it as established fact.

- Trace URL detection, network requests, redirects, metadata extraction, caching, rendering and WhatsApp message serialization. Examine native backend preview support and reference-client behavior where verifiable.
- Recognize challenge, error and interstitial responses; do not present their titles or metadata as legitimate previews. Do not cache them as successful responses.
- Use bounded network timeouts, cancellation, bounded response sizes, appropriate cache lifetimes and deduplicated requests. Maintain safe URL schemes, redirect validation and protection against private/local address access, including redirects and resolution changes.
- Preserve the URL and message composition when metadata cannot be retrieved. Preview generation must not block the UI or prevent sending. Prefer omitting invalid previews to presenting inaccurate content.
- Do not introduce per-domain hacks, arbitrary delays, unnecessary browser automation or mechanisms intended to circumvent access controls. Document genuine external limitations.

### 3.2. Preview removal and composer lifecycle

Observed: preview dismissal sometimes becomes locked, especially after failed or pending metadata requests. The URL itself should remain in the message.

- Treat preview generation and dismissal as one stateful pipeline. Inspect ownership and lifetime of asynchronous operations.
- Allow dismissal in pending, ready and failed states. Cancel or invalidate in-flight requests; late results must not restore a dismissed preview or update a newer draft.
- Preserve deliberate preview suppression through send and appropriate draft restoration. Define when changing/removing/replacing URLs resets suppression; cover multiple URLs and conversation changes.
- Ensure the serialized WhatsApp message omits preview metadata when suppressed while retaining the hyperlink text. Sending must remain responsive during pending/failed requests.
- Maintain independent draft and preview states per conversation and clean up obsolete requests.

**Acceptance:** successful legitimate previews, no challenge titles, cancellable/dismissible previews in all states, no stale response races, and messages with or without previews sent correctly. Use deterministic HTTP fixtures; validate `resetera.com` manually when accessible without assuming it must always return metadata.

## 4. WhatsApp sound integration

### 4.1. Assets and provenance

The existing WhatsApp sound options reportedly do not function. First inspect current sound configuration, playback, paths, decoding and resource packaging. Use https://github.com/aryanchoudharypro/whatSnap/tree/master/sounds as the designated source for the following 18 assets (subject to redistribution rights):

| Asset | Intended semantic event |
|---|---|
| `message_background.ogg` | Incoming message outside active conversation |
| `message_current.ogg` | Incoming message within active conversation |
| `message_sent.ogg` | Successful outgoing message |
| `voicemsg_send.ogg` | Successful outgoing voice message |
| `voice_seq_next.ogg` | Automatic transition to next voice message |
| `voice_seq_end.ogg` | Natural end of voice sequence |
| `ringtone_incoming_call.ogg` | Incoming call ringtone |
| `whatsapp_windows_hangup_01_705kbps.ogg` | Call termination |
| `alert_01.ogg` through `alert_10.ogg` | Selectable notification sounds |

Verify exact semantics against whatSnap and observed reference-client behavior. Confirm the source revision, asset provenance, licenses, and compatibility with existing audio decoding. A repository's software license does not necessarily cover third-party audio assets. Keep original Telegram and other existing sound assets intact. Register permitted assets in the existing build/resource system and verify installer/portable packaging. Do not download assets at runtime or rely on GitHub availability. If distribution rights cannot be established, document the blocker and use a legitimate local import or distributable fallback; do not label substitutes as authentic WhatsApp sounds.

### 4.2. Existing audio infrastructure and event mapping

Reuse Whatagram's existing `window/sound.*` infrastructure and notification routing, not a separate engine. Telegram Desktop's upstream `Telegram/SourceFiles/settings/settings_codes.cpp` and `media/audio/`, `calls/`, `settings/` are references, not assumed local paths or capabilities.

Map semantic events centrally through the existing resolver or a small extension: application event → preferences and sound pack → resource or generated tone → playback.

Upstream-style semantic identifiers (adapt to existing conventions): `msg_incoming` → background message; `msg_incoming_current` → current chat; `msg_outgoing` → sent; `voice_msg_outgoing` → voice sent; `voice_seq_next` and `voice_seq_end` → playback transitions; `call_incoming` → ringtone; `call_end` → hangup. Inspect existing `call_outgoing`, `call_busy`, and `call_connect` behavior where supported. Do not add duplicate event systems or assume full upstream Telegram audio APIs exist locally.

### 4.2.1. Sound Pack Behavioral Fidelity

### Sound Pack Behavioral Fidelity

Sound packs must define both audio assets and event playback policies, rather than simply replacing audio files.

Telegram Desktop uses a single default incoming message sound, `msg_incoming.mp3`, whereas WhatsApp distinguishes between incoming messages within the active conversation and background conversations.

When the Telegram sound pack is selected:

- Preserve Telegram's native notification behavior.
- Resolve eligible incoming message notifications to the existing Telegram notification sound or the user's configured custom sound.
- Suppress notifications for actively read conversations where appropriate, following upstream Telegram behavior.
- Do not introduce WhatsApp-specific outgoing message sounds, voice message confirmation sounds, or voice playback transition sounds by default.
- Preserve Telegram's existing call sound behavior.
- Do not physically duplicate audio assets to satisfy multiple semantic events.

When the WhatsApp sound pack is selected:

- Distinguish active conversation messages from background conversation messages.
- Use the corresponding `message_current.ogg` and `message_background.ogg` assets.
- Enable the additional WhatsApp-specific sound events according to user preferences.
- Preserve WhatsApp-specific call tone behavior where supported.

The centralized sound-event resolver must support:

- Multiple events referencing the same audio resource.
- Events resolving to silence.
- Pack-specific playback policies.
- Custom sound overrides.
- Conversation-specific notification preferences.
- Independent sound pack configuration.
- Duplicate playback prevention.

Do not force every sound pack to implement every available sound event.

Reference Telegram Desktop's upstream `settings/settings_codes.cpp`, `window/notifications_manager.cpp`, and history read-state handling when implementing Telegram-specific playback policies.

Validate both sound packs independently against their respective reference behavior.

### 4.3. Event correctness

- All sound events must respect the selected sound pack's playback policy, as defined in Section 4.2.1. Event availability does not imply that every sound pack must produce audio for that event.
- Telegram must use its existing incoming notification sound for eligible incoming messages, without introducing separate active-conversation and background sound assets.
- WhatsApp must distinguish between active-conversation and background incoming messages using their respective audio assets.
- Outgoing message sounds, voice message confirmation sounds, and voice playback transition sounds must remain silent under the Telegram sound pack by default.
- Resolve playback eligibility before selecting an audio resource. Intentional silence is a valid resolution and must not trigger an unintended fallback sound.

### 4.4. Call sounds

Use https://github.com/aryanchoudharypro/whatSnap/blob/master/src/audio/ringback.rs for generated country-specific ringback, busy, call waiting and reconnect tones. Its poor-connection tone is a synthesized approximation, not verified official audio. Verify call states and actual supported features in the local backend; the published README describes one-to-one voice and video calling.

Preserve suitable frequency, cadence, amplitude and fades when adapting tone generation. Use existing playback infrastructure; do not introduce Rodio or a parallel engine solely for this purpose. Stop looping tones promptly on call state transitions, cleanup and shutdown. Avoid overlapping or orphaned audio. Treat connection sounds separately; do not mislabel unrelated assets as verified equivalents. Use documented native fallbacks or silence when appropriate. Do not expand scope into a new VoIP implementation or expose controls for unsupported capabilities.

### 4.5. Settings and acceptance

Sound preferences must be aware of the selected sound pack. Preserve Telegram's existing notification and custom sound behavior when the Telegram pack is selected. Expose WhatsApp-specific options, including in-chat sounds, outgoing message sounds, voice message confirmation sounds, and voice playback transitions, only when applicable to the selected pack. Preserve independent preferences when switching between sound packs. Do not reset existing preferences, expose ineffective controls, or assume that every sound event requires an associated audio asset. Custom notification sounds must respect the selected pack's playback eligibility rules.

**Acceptance:** resource resolution and decoding work, packaged builds work offline, previews correspond to actual choices, both packs work, outgoing acknowledgements trigger exactly once, voice sounds do not duplicate, sync remains silent, call sounds track supported states, preferences survive restart, and existing sounds remain intact. Test event resolution, resource packaging, preferences, mute/focus, acknowledgement/replay and generated-tone lifecycle with a testable playback boundary rather than requiring speakers. Each sound pack must preserve its respective behavioral identity, including shared audio resource mappings, intentional silence, pack-specific preferences, and correct playback eligibility. Selecting the Telegram pack must not inadvertently enable WhatsApp-specific sound effects.

## 5. UX and native interface modernization

### 5.1. Application-wide status and notification feedback

Observed: routine errors and phone synchronization messages appear at the center of the screen. During mass media failures many notifications overlap primary content. This is an application-wide problem, not simply a media viewer issue.

Audit the operational feedback call sites, centered overlays, toast and banner infrastructure, sync/connection state and media download errors. Distinguish operational feedback from incoming chat notifications and their sounds; preserve the latter.

| Feedback | Preferred presentation |
|---|---|
| Phone/history synchronization | Subtle persistent indicator in header or suitable global status area |
| Connecting/reconnecting | Compact status indicator |
| Connection restored | Clear prior state; optional brief toast if useful |
| Single media failure | Contextual placeholder/indicator and retry |
| Multiple related failures | One compact aggregated notification, preferably near bottom |
| Routine information | Brief unobtrusive auto-dismissed toast |
| Progress | Contextual indicator |
| Recoverable failure | Compact feedback, optional action |
| Persistent warning | Nonblocking status/banner |
| Critical situation needing explicit action | Appropriate centered dialog |

Reuse existing native components; choose placement based on actual layout and event semantics rather than shifting all overlays indiscriminately. Do not obscure conversation content, media galleries, viewer controls or composer; avoid stealing focus or intercepting unrelated input. Keep text, spacing, colors and animation consistent across themes and sizes.

Centralize presentation policy where the existing architecture allows. Classify events by severity, category, scope, lifetime and actionability; deduplicate/coalesce before allocating UI objects. Bound queues and visible notifications. Aggregate related failures and update existing summaries. Example: 15 distinct media failures → one compact “15 media files could not be downloaded”; further unique failures update it. Retries of the same file must not inflate counts. Keep unrelated errors separate and preserve useful diagnostics in logs without leaking sensitive content.

Phone synchronization and connection states are stateful, not repeated independent toast events. Update existing indicators; clear completed states; handle concurrent connection/sync operations and stale events deterministically. Show truthful generic states when precise progress is unavailable, and instructions only when intervention is needed.

Media failure indicators should preserve layout and allow explicit retries where supported. Avoid repeated requests for known unavailable media, repeated automatic retry toasts and blocking errors for each thumbnail. Clear recovered states on successful retry. Ensure lifecycle cleanup on navigation, close and shutdown; bound memory, timers, animation and UI-thread work.

**Acceptance:** no routine centered notifications, phone sync and connection states remain readable but unobtrusive, 15 or 100 simultaneous media failures do not flood the UI, deduplication counts unique items, retries update existing state, content remains usable, critical dialogs still work, and incoming chat notifications remain unchanged.

### 5.2. Native Telegram-style profile and shared media architecture

#### 5.2.1. Observed issue and baseline

Current Whatagram opens compact media windows with limited useful browsing area. The supplied Telegram screenshots demonstrate a profile with categorized content and counts, dedicated category browsers, dense grids, chronological grouping, video durations and detailed file rows. Reproduce that practical experience, not merely a larger popup.

Published `shared_media_box.cpp` provides concrete investigation leads: `SharedMediaBox` inherits `LayerPanel`, `perRow()` returns 3 for media, `kViewport = 420` caps viewport height, `kPage = 200` controls pagination, and `kRetainedPreviews = 36` bounds retained decoded previews. Existing queries use `_core->sharedMedia(...)` and `messagesById(...)`; refresh attempts to preserve an anchor but reloads the already loaded range. Some thumbnail requests trigger auto-download under the existing policy. These are baseline facts, not assumptions about the latest local checkout. Preserve good existing pagination/cache mechanisms where suitable; inspect their real limitations and data semantics before replacing them. A page size is not necessarily a total item limit.

Investigate upstream Telegram profile/info widgets, shared media lists/grids, navigation controllers, data models, and viewer integration. Determine what is already available in Whatagram and `lib_ui`. Upstream application widgets may depend on MTProto/session classes not present here: use selective reuse or native equivalent adaptation, without importing a Telegram backend or recreating entire framework layers.

#### 5.2.2. Unified profiles and navigation

- Individual and group profiles should show supported identity, avatar, phone, presence/last seen, About, chat and mute actions, group info and participant controls, common groups and categorized shared content with accurate counts. Respect privacy and unavailable data.
- Categories: photos, videos (separate or combined according to verified upstream UX and practical user access), documents/files, links, audio, voice messages, GIFs and polls where supported. Do not expose Telegram-exclusive features or nonfunctional controls. Verify backend classification and support before adding categories.
- Open dedicated, spacious native browsing sections from profile categories, with appropriate titles, back navigation, search/filter where supported, state preservation, responsive sizing, keyboard/Escape behavior and clear return to profile or conversation.
- A native sidebar, expanded panel or upstream-like dedicated overlay is acceptable; avoid arbitrary small modals or fixed widths. Prioritize browsing capacity and information density, not a mandatory centered window.
- Reuse the same profile components for contacts, groups and participant entry points. Preserve working profile features and navigation state; retire custom compact browsers only after replacement is functional.

#### 5.2.3. Photos and videos

Use dense responsive multi-column grids, adjusting column count and sizing to available width. Avoid arbitrary fixed three-column and viewport-height restrictions where a larger native browsing area is available. Match the reference's spacing, thumbnail density and chronological month/year section headers. Provide duration indicators for videos, playback/download states, placeholders, contextual errors and appropriate context actions. Enable smooth scrolling and incremental history loading. Open individual items in the existing native viewer; preserve gallery anchor/scroll position on return. Support adjacent media navigation without loading the entire collection or downloading original files for browsing.

#### 5.2.4. Files and other shared content

Provide detailed file rows: thumbnail or type icon, filename, size, relevant date/time, availability, progress and contextual actions. Group chronologically, support search where practical, download/open/save, retry, and navigate to original messages. Preserve supported forwarding/sharing actions. Use a native listing rather than a generic grid for documents. Use appropriate presentations for links (metadata), audio/voice (existing playback controls), GIFs (bounded animation), polls and other supported types. Do not invent metadata or unsupported actions.

#### 5.2.5. Backend, archive and indexing

Trace current Rust archive, `cxx` bridge, shared media queries and update events before changing storage. The gallery should be able to browse all relevant available synchronized history, not only recently loaded messages. Distinguish total indexed items, loaded pages, locally cached files, and historical items not yet available. Show counts consistent with the actual known dataset, never fabricate full account-history totals.

Maintain category classification, unique stable message/media identities (including albums where relevant), correct chat scoping, chronological ordering with deterministic tie-breaks, incremental indexing and counts after arrivals, deletions, edits and sync. Respect privacy, encrypted archive/cache and existing deletion semantics; do not duplicate storage or weaken encryption. Check pagination under concurrent insertions/deletions and prevent missing/duplicate items. Use efficient existing indexes/queries where practical; add new schema/indexes only with evidence and compatible migrations. Expose explicit limitations of linked-device history and media availability.

Desired boundary: WhatsApp backend/archive → shared media query/model → native profile/gallery components. Keep protocol-specific logic out of rendering.

#### 5.2.6. Scalability, viewer and failures

Support large available collections: incremental pagination, viewport-aware rendering, bounded decoded-thumbnail caches, asynchronous loading, cancellation and cleanup. Avoid eager decoding, uncontrolled original-media download while scrolling, excessive off-screen widgets, full rebuilds on each event, redundant bridge calls, unbounded caches, and UI-thread blocking. Respect auto-download preferences. Measure existing costs before optimizing. Investigate current refresh, page loading, preview request behavior and cache retention rather than replacing them blindly.

Integrate the existing `media_view` for full-size images/videos and existing zoom/playback/save controls, adjacent items and original-message navigation where supported. Returning should restore position and context. Handle unavailable adjacent items gracefully.

Use Section 5.1 feedback throughout: contextual placeholders, bounded failure summaries, unobtrusive sync status. Browsing must remain practical even with hundreds of unavailable items; do not generate a toast per thumbnail. New profiles and browsers must inherit all themes, including Emerald themes.

**Acceptance:** native-like profile/category counts, spacious dedicated views, responsive dense grids, chronological headers, detailed file listings, appropriate category-specific interactions, accurate available-history counts, incremental loading, stable navigation, existing media viewer reuse, scalable resource use, graceful failures, and no unsupported Telegram actions. Compare against supplied screenshots rather than aiming for arbitrary pixel-perfect clones.

### 5.3. Group participant profile access

Observed: group member list/search interactions primarily expose administrative actions, without a normal profile entry point.

- Add “View Profile” and allow opening from participant name/avatar where consistent with the native interaction model. Provide access to ordinary members independently of admin rights.
- Reuse the unified contact profile from Section 5.2; support saved/unsaved contacts, incomplete data, identity resolution (including applicable WhatsApp identifiers), privacy restrictions and normal back navigation.
- Preserve existing admin actions and authorization checks. Never expose unsupported or unauthorized capabilities. Keep group and individual media scopes distinct.

**Acceptance:** profiles accessible from list and search for ordinary members and administrators, same native profile reused, correct identity and privacy, administrative behavior unchanged.

### 5.4. Application branding and project attribution

Extend the existing name/version information area, not a separate About window. Preserve the actual dynamic version and existing application name presentation. Add two compact, centered rows below it:

```text
             Whatagram
             Version X.Y.Z
          Made by @lucasvhol
          [GitHub icon] GitHub
```

- `@lucasvhol` is an independent hyperlink to https://github.com/lucasvhol.
- The GitHub icon and label constitute a single clickable element linking to **https://github.com/lucasvhol/whatagram**. This is the canonical URL; do not derive it from a developer's potentially different fork remote at runtime.
- Keep GitHub on its own line below the attribution, not inline to the right. Use official capitalization, a suitable monochrome GitHub icon from a permitted source, native link colors, hover/focus behavior, theme-adaptive contrast and accessible link labels. Use existing external URL handling and default browser. Do not introduce unnecessary cards/buttons/separators or a separate dialog.
- Preserve all required upstream notices and avoid hardcoding build versions or duplicating metadata. Support keyboard activation and normal window sizes.

**Acceptance:** four centered elements with compact spacing, correct dynamic version, two independent working links, icon and GitHub text act as one link, light/dark theme compatibility, upstream attribution intact.

### 5.5. Emerald theme naming and evidence-driven fidelity audit

#### 5.5.1. Naming and scope

Rename WhatsApp Dark → **Emerald Night** and WhatsApp Light/WhatsApp Day → **Emerald Day** (the published README uses WhatsApp Light; confirm local labels). Preserve all other themes and their actual local names, including Tinted Night if present. The published repository lists Night Green, Night and Day; do not assume the newer local naming is identical. Update user-facing labels, previews, localization and docs without changing internal IDs or saved selections unnecessarily. Keep the existing visual identity; improve only evidenced discrepancies, inheritance issues and accessibility problems. Do not redesign a working palette based solely on an old third-party theme.

#### 5.5.2. Research sources and evidence hierarchy

Primary reference: official WhatsApp Web, its current publicly delivered style resources and computed styles when accessible through a normal authorized session. Record date/build, theme selection, default versus customized chat themes/wallpapers and relevant semantic CSS variables. Do not bypass login or access controls. If no authenticated UI is available, ask the developer for a computed-style export or screenshots when necessary and document the gap; continue with verified local findings and qualified secondary references.

Community references to investigate and validate (not official specifications, availability and freshness must be checked):

- https://github.com/froggy1014/wa-ui and https://github.com/froggy1014/wa-ui/blob/main/DESIGN.md — semantic WDS-style tokens and design documentation.
- https://github.com/vednoc/dark-whatsapp — legacy/native CSS variable coverage and custom theme behavior; distinguish customization from official defaults.
- https://whatsapp-components.crafter.run/docs/whatsapp-tokens — structured theme tokens.
- https://greasyfork.org/en/scripts/535092-whatsapp-web-clean-ui/code — secondary CSS-variable references, not a palette authority.
- https://github.com/aryanchoudharypro/whatSnap — additional implementation reference if relevant.
- https://github.com/telegramdesktop/tdesktop — native palette responsibilities and component behavior.

Compare reference versions and distinguish legacy WhatsApp Web CSS variables from newer WDS tokens. Do not mix different generations indiscriminately or assume community hex values are current official colors. Use the existing Whatagram palette as the baseline; current official measurements outrank community approximations.

#### 5.5.3. Concrete published theme findings

`app/SourceFiles/window/theme.cpp` already defines `kWhatsAppDark` and `kWhatsAppLight` with explicit WhatsApp palette overrides. `Apply(Kind::WhatsAppDark)` overlays them on the vendored Telegram night palette; `Apply(Kind::WhatsAppLight)` resets the native palette then applies light overrides. `Kind::Green` uses `Greener()` for an older hue-transformed night theme, distinct from the WhatsApp-specific palettes. Preserve that distinction. `ChatBackground()` returns explicit light/dark colors. `QSettings` keys include `ui/theme`, `ui/dark_theme`, `ui/whatsapp_theme_offered`; `Kind` values are stored numerically. Do not reorder enum values or break migration/default/night-mode behavior merely to rename themes. Check whether local code has evolved.

| Semantic role | Published Whatagram dark | Published Whatagram light |
|---|---|---|
| Base surface (`windowBg`) | `#111B21` | `#FFFFFF` |
| Chat background (`ChatBackground`) | `#0B141A` | `#EFEAE2` |
| Header (`topBarBg`) | `#202C33` | `#F0F2F5` |
| Incoming bubble (`msgInBg`) | `#202C33` | `#FFFFFF` |
| Outgoing bubble (`msgOutBg`) | `#005C4B` | `#D9FDD3` |
| Main text (`windowFg`) | `#E9EDEF` | `#111B21` |
| Secondary text (`windowSubTextFg`) | `#8696A0` | `#667781` |
| Accent (`activeButtonBg`) | `#00A884` | `#00A884` |
| Unread badge (`dialogsUnreadBg`) | `#00A884` | `#25D366` |
| Composer (`historyComposeAreaBg`) | `#202C33` | `#F0F2F5` |
| Selected conversation (`dialogsBgActive`) | `#2A3942` | `#F0F2F5` |

These are actual published source values, not verified official current WhatsApp values. Many already match widely documented WhatsApp palettes. Community references may differ on e.g. light outgoing `#E7FFDB` vs `#D9FDD3`, dark accent `#06CF9C` vs `#00A884`, or header surfaces. Determine the actual semantic role and current reference before changing anything. Avoid replacing all green values with one accent.

Investigate these targeted risks, without assuming they are defects in the local checkout:

- The dark palette is substantially more explicit than the light palette; inspect effective inherited defaults and aliases for unintended Telegram-blue accents, dark-to-light residue or inconsistent elevated surfaces. Compare resolved colors rather than only literals.
- `ApplyColors` increments a successful-assignments count but can skip invalid/unknown keys. Validate actual recognized palette keys and alias resolution against the vendored `lib_ui` revision; ensure critical values are applied and diagnostics identify unexpected omissions. Check order independence and switching across all themes, including repeated round trips. Preserve existing behavior when valid.
- Inspect `historyOutIconFg`, `historyOutIconFgSelected`, actual read/delivered rendering and dialog receipt colors. Do not assume a selection-related token alone represents read status. Verify read receipts stay semantically distinguishable and blue where appropriate.
- Measure contrast for active buttons, unread counter text, links, selected states, disabled controls and timestamps. For example, published light unread badges use white on bright green; inspect rendered text and choose a readable, justified adjustment if necessary.
- Review `ChatBackground()` and wallpaper compositing; verify the rendered result rather than only the base color. Preserve custom backgrounds.
- Check palette changes propagate to open widgets, cached icons, thumbnails, menus, profiles, media viewer and operational indicators. Review existing `Repaint()` / palette-change infrastructure rather than adding a competing theme engine.

#### 5.5.4. Native mapping and complete coverage

Map verified semantic colors to existing `style::palette` definitions and native style components. Examples to validate locally: `windowBg`, `windowFg`, `windowSubTextFg`, `windowBgOver`, `windowBgActive`, `windowActiveTextFg`, `dialogsBg`, `dialogsBgOver`, `dialogsBgActive`, `dialogsUnreadBg`, `topBarBg`, `msgInBg`, `msgOutBg`, `msgInDateFg`, `msgOutDateFg`, `historyComposeAreaBg`, `historyComposeAreaFg`, `historyComposeIconFg`, `historySendIconFg`, `historyOutIconFg`, `menuBg`, `menuBgOver`, `boxBg`, `toastBg`, `toastFg`, and media viewer palette keys supported by the current revision.

Audit effective colors for main window, sidebar, navigation, chat list/search/header, settings, context menus/dialogs, tooltips, borders, scrollbars; message text/bubbles, timestamps, receipts, unread markers, replies, forwarded messages, links/previews, reactions, service messages, date separators, selection, composer, attachments, waveforms and progress; profiles, shared media category grids and file rows, placeholders, download/retry actions, media viewer; new operational status/feedback and attribution links. Review hover, pressed, focus, selected, disabled, loading, error and success states. Preserve semantic distinctions (e.g. destructive red, read-receipt blue, neutral surfaces); do not indiscriminately recolor peer colors, media content or every control green.

Retain the native Qt/Telegram-style palette and existing theme inheritance. Do not import CSS runtime, embedded browser components, a new theme framework or unrelated dependencies. Prefer minimal centralized overrides and justified corrections. Preserve existing Telegram-derived themes and custom wallpaper functionality. Investigate default WhatsApp doodle wallpaper/tint/opacity only if relevant; use assets with appropriate redistribution rights or independently created equivalents. Distinguish app-wide theme from conversation-specific custom themes; do not add a new chat-theme feature as part of this task.

#### 5.5.5. Validation and acceptance

Produce a palette comparison: semantic role, effective local color, verified reference color/source/version, discrepancy, change/no-change decision and rationale. Document intentional native-interface differences and unverified claims. If the palette is already accurate, keep it; a successful audit does not require a large color diff.

Compare representative light/dark screenshots of chat list, private/group chat, composer, settings, profile, gallery, file browser, menus, media viewer and operational feedback against the selected reference. Test correct names, preview fidelity, immediate switching, night-mode pairing, persistence, default behavior, legacy settings, cross-theme round trips and palette application. Use meaningful contrast checks and targeted deterministic tests rather than brittle pixel-exact snapshots. Do not claim verified current official fidelity if authenticated reference access was unavailable.

**Acceptance:** Emerald names everywhere user-facing; existing selections and other themes unchanged; audited color roles and only justified adjustments; consistent native appearance across new and old components; readable contrast and interaction states; accurate previews; no runtime theme dependencies; existing wallpaper customization preserved. Document reference provenance and remaining verification limitations.

### 5.6. Native settings architecture, feature parity and organization

#### 5.6.1. Objective and reference scope

The current Whatagram settings experience has areas that are already close to Telegram Desktop, but other sections, advanced options and the organization of miscellaneous/"Extra" preferences remain incomplete. Treat this as a systematic settings UX and functional coverage audit, not a visual redesign or indiscriminate import of Telegram-specific features.

Use the supplied 13 Telegram Desktop settings screenshots as functional and visual references: main Settings, My Account, Notifications and Sounds (including notification display and count), Privacy and Security, Chat Settings, Advanced, Speakers and Camera, and Power Saving. The screenshots show Telegram Desktop 7.4.7 x64 in its version section; inspect the corresponding upstream revision and current relevant upstream code, recording differences. Reference https://github.com/telegramdesktop/tdesktop (especially `Telegram/SourceFiles/settings/` and associated styles, widgets and platform integrations); confirm actual paths and dependencies. Consult official WhatsApp settings and existing WhatsApp backend capabilities for protocol/account behavior. The screenshots are examples, not proof that each feature can be supported by WhatsApp.

Published Whatagram starting point: [`app/SourceFiles/window/settings_box.cpp`](https://github.com/lucasvhol/whatagram/blob/0697c1e8a97c5f2df3bbb1df7ef664b505466fcc/app/SourceFiles/window/settings_box.cpp), which already has Main, Notifications, Chats, Data, Advanced and Privacy page handling and existing settings controls. Inspect the newer local checkout first, including associated headers, styles, account/bridge/core APIs, settings persistence, platform integration and any Extra or experimental pages. Do not assume missing top-level pages imply absent underlying features. Retain working sections and controls that already achieve parity.

#### 5.6.2. Capability and UX parity inventory

Before implementing changes, inventory every existing Whatagram setting (including hidden/extra/experimental preferences, context menus and subpages) and every relevant Telegram reference setting. Produce a matrix with: reference section and control; current local location; actual behavior and persistence; feature support or gap; backend/platform prerequisites; proposed destination; reuse/adaptation decision; priority; acceptance and verification.

Classify each item as existing and correct, existing but misplaced, existing but incomplete/broken, missing and client-side feasible, missing and WhatsApp/backend-dependent, platform-dependent, or not applicable. Distinguish visual parity from implemented behavior. Prefer completing useful existing features and missing broadly applicable desktop controls; implement applicable gaps in the approved scope. Mark substantial new protocol features (e.g. unsupported account security operations, new call capabilities, a new update delivery service) as separately scoped when needed, rather than silently expanding this task. Document unsupported items and why they are omitted; do not add decorative, inert or misleading controls. Do not remove existing Whatagram functionality just because Telegram lacks an equivalent.

#### 5.6.3. Information architecture and native interaction patterns

Adopt Telegram's clear settings hierarchy: main category list, account summary, consistent section headings and separators, dedicated scrollable pages, back/close navigation, concise descriptions, and current values on the right of navigable rows. Reuse existing Whatagram/lib_ui components and adapt upstream application-level components only when their dependencies are compatible with the C++/Qt + Rust architecture. Do not import Telegram's MTProto/session layer or add a separate settings framework.

- Preserve compact native row sizes, coherent iconography, aligned labels, switches, radio groups, checkboxes, sliders, selection lists, previews and descriptive helper text. Select controls based on actual semantics; distinguish a toggle from a page-opening action.
- Keep navigation predictable, with appropriate back/Escape behavior, focus and keyboard interaction, scrolling, window resizing, scaling and theme inheritance. Restore relevant page/scroll position when returning from a subpage.
- Investigate settings search (as shown on Telegram's main page); if feasible, provide useful keyword search over supported settings, including nested pages, routing to the actual control without duplicating its state. Respect localization and accessibility.
- Avoid long undifferentiated lists, inconsistent controls, nested compact dialogs where a native page works better, or redundant routes to the same option unless contextually justified. Preserve useful existing shortcuts.
- Audit all Extra/miscellaneous settings. Move general appearance preferences to Chat Settings, privacy controls to Privacy and Security, platform/storage/performance preferences to Advanced or Battery and Animations, and audio controls to Notifications and Sounds or Speakers and Camera as appropriate. Keep a small clearly labeled Whatagram-specific or Experimental section only for features that genuinely need it; group it by purpose and explain behavior/risks. Never turn it into a dumping ground. Do not delete or reset preferences when moving them.

#### 5.6.4. Section-by-section capability audit and implementation candidates

The following is a concrete candidate inventory, not authorization to expose unsupported features. Implement compatible functionality after verifying actual local behavior and dependencies. Preserve WhatsApp semantics and distinguish local client preferences from account-wide server settings.

| Section | Relevant reference behaviors and candidates |
|---|---|
| Main Settings | Account summary with profile photo/name/number; clear navigation to Account, Notifications and Sounds, Privacy and Security, Chat Settings, Chat Folders, Advanced, Speakers and Camera, Battery and Animations, Language where applicable; default/custom interface scale controls; settings search; existing version/attribution (Section 5.4). Keep unsupported categories hidden. |
| My Account | Native unified own-profile presentation; edit supported display name/About/profile photo; QR/account actions where actually supported; clearly distinguish WhatsApp account fields from local metadata. No fabricated username, birthday, stories or album capabilities; support status only if available and appropriate. |
| Notifications and Sounds | Global desktop notifications, taskbar flashing, sound enable and volume; illustrative notification preview, name/text preview visibility; private/group notification categories, mute/exception management, reactions, supported event controls, accept calls; unread badge behavior (muted inclusion and messages vs chats); native/Windows notification mode, system Focus Assist/Do Not Disturb integration where supported; display selection, corner placement and maximum visible count for custom notification popups. Integrate both sound packs and event controls from Section 4. Distinguish incoming message notification settings from Section 5.1 operational feedback; OS-managed placement is not necessarily configurable by the app. |
| Privacy and Security | Existing WhatsApp privacy controls (last seen/online, photo, About, groups, calls, read receipts, blocked users, disappearing messages); supported linked-device management and account security operations; audit local passcode/app lock as a separate device-level security feature, with safe implementation and no false encryption guarantees. Show actual effective values and counts; handle unsupported account operations truthfully. Place Whatagram-specific privacy features here with accurate explanations and preserve their semantics. |
| Chat Settings | Existing Telegram-derived and Emerald themes with accurate previews; supported accent controls, system/auto-night behavior, font and interface options, wallpaper selection and wide-screen layout; chat list quick actions; emoji size/replacement/suggestions, stickers and animation options where supported; message send key, double-click action, reply/reaction buttons, keyboard shortcuts, archive preferences. Preserve existing custom themes/wallpapers and don't treat optional new theme editors or unsupported channel gestures as mandatory. Coordinate with Section 5.5. |
| Chat Folders | Audit existing folders and filters, including local creation/editing/reordering/deletion and inclusion/exclusion rules where practical. Preserve existing folder behavior and distinguish local folders from WhatsApp-synced lists. Do not implement Telegram cloud folder sharing or claim server synchronization without backend support. |
| Advanced — Data and Storage | Supported connection/proxy settings only where transport supports them; default download location, ask for path, downloads view, local cache/storage management, truthful cache sizes, automatic download rules for private chats/groups and supported media types, size/network limits where practical. Keep encrypted archive and media cache separate from user-exported files; never delete messages, credentials or exports under a misleading "clear cache" action. Require appropriate confirmation for destructive operations. |
| Advanced — Desktop integration | Title bar options (chat name/unread count, native frame), tray and taskbar icons, monochrome icon, startup launch, restoring relevant windows, Windows Send To integration if feasible, system spell checker, supported graphics/video decoding options, version/update controls and export of supported data. Show restart-required or unsupported states truthfully. Do not display fake update checks or add an insecure updater; review existing release/installer architecture before extending update behavior. |
| Speakers and Camera | Audio output/input device selection, default device behavior, microphone level test, call-specific device preferences when supported, camera selection and preview, accept calls on this device, system audio preferences. Handle device hotplug, unavailable devices, permissions and fallback; stop camera/microphone capture when leaving previews, do not start capture unexpectedly, and test independently from live calls. Integrate actual supported Rust/Qt call paths, not just playback UI. |
| Battery and Animations | Audit and expose meaningful controls for animated stickers, animated emoji, chat effects, call animations and interface animations; granular controls and sensible master/power-saving behavior; use supported OS low-battery/battery-saver signals where feasible. Preserve user choices when temporarily overridden by power saving. Do not disable critical progress/status information or invent unsupported animation categories. |
| Language | Audit current translation infrastructure and supported languages; native selection if viable, correct fallback and localized labels, and persistence. If only English is currently supported, do not offer nonexistent translations; plan larger localization work separately if needed. |
| Help / About / Updates | Minimal existing application branding and version, two-line attribution with GitHub icon/link per Section 5.4; useful project support/documentation links where available. Preserve upstream licensing. Exclude Telegram-specific support links and service monetization unless genuinely applicable. |

Explicitly exclude Telegram Premium, Stars, Business subscriptions, gifts, Telegram-specific bots/payments, Telegram cloud sessions and account inactivity deletion settings, unsupported channel controls and any other features without a valid Whatagram/WhatsApp equivalent. Do not copy Telegram's privacy choices or exception capabilities where WhatsApp does not provide equivalent semantics. Do not assume the supplied Telegram screenshots show missing Whatagram controls: they show the reference experience; the local audit must determine gaps.

#### 5.6.5. Settings behavior, data ownership and security

- Establish a single effective source of truth for each preference using existing settings infrastructure; audit duplicate or conflicting preferences, defaults, persisted keys, runtime consumers and obsolete code. Keep stable keys/IDs where possible; migrate only when necessary, safely and idempotently, preserving existing user choices. Preserve current data directories and avoid resets.
- Trace every implemented control to the actual runtime behavior, not just a stored flag. Define immediate application versus explicitly indicated restart or server acknowledgement requirements. Update UI when the effective setting changes elsewhere; avoid duplicated state or stale values when revisiting pages.
- Separate local preferences, OS capabilities, and WhatsApp server/account settings. Show actual fetched state, pending changes, permission failures and rollback/retry behavior. Never claim a privacy/security change succeeded when the backend has not acknowledged it. No secrets or sensitive information in logs, screenshots or fixtures.
- Reuse the application-wide feedback policy for setting errors and progress. Avoid centered notification floods; reserve blocking dialogs for destructive/security-sensitive actions or genuine decisions.
- Preserve existing incoming-message notification configuration, audio sound packs, media auto-download settings, profile/gallery behavior, theme IDs and custom wallpapers. Reconcile shared controls such as accept calls, sound volume and power saving rather than creating independent conflicting preferences.
- Avoid unnecessary startup work, eager construction of all settings pages, duplicated subscriptions and device enumeration on unrelated pages. Release resources when leaving pages. Keep UI responsive and follow Qt thread/lifetime boundaries.

#### 5.6.6. Acceptance and deliverables

- A complete inventory and gap matrix with explicit implemented, preserved, deferred and not-applicable decisions. A proposed settings tree including placement of every existing Extra setting and newly implemented preference.
- Main and nested settings pages have native, coherent structure and comparable information density to Telegram references; existing near-parity areas are retained rather than unnecessarily redesigned.
- Every exposed control is functional, accurately describes its effect, persists appropriately and reflects effective state. Unsupported options are omitted or explicitly explained where context requires; no placeholder controls.
- Existing preferences survive navigation changes and upgrades; defaults, persistence, migrations, immediate/restart behavior and cross-page state stay consistent.
- Applicable settings gaps are implemented and tested; substantial deferred backend/platform dependencies are identified separately with rationale, not represented as complete.
- Settings work with Emerald Day/Night and existing Telegram-derived themes, scaling, resize, keyboard navigation, focus and screen reader/accessibility patterns supported by the toolkit. Compare screenshots using non-sensitive sample data.
- Produce an implementation report containing the initial/final settings tree, gap matrix, upstream component mapping, modified components, preference migration/compatibility notes, actual validation results and remaining gaps. Include before/after examples of representative pages and Extra-setting relocation.


## 6. Cross-cutting engineering constraints

- Native-first, pragmatic architecture. Reuse existing components and boundaries; avoid needless abstractions, redundant frameworks, duplicated data stores and speculative refactors.
- Treat network and backend work as asynchronous where appropriate; respect Qt UI-thread ownership, cancellation, stale event prevention, lifecycle cleanup and bridge contracts.
- Preserve data encryption, privacy behavior, permissions, existing working features and settings compatibility. Do not expose unsupported backend capabilities or silently suppress meaningful errors. Avoid logging sensitive user data or messages unnecessarily.
- Use bounded queues, caches and background work. Profile actual bottlenecks; avoid unnecessary callbacks, timers, allocations, layout recalculation, repeated decoding and duplicate downloads/requests.
- Keep tests focused, deterministic, proportionate and behavior-driven. Prefer fixtures, fake clocks and controllable event sequences to sleeps/live services. Avoid huge redundant tests or mocks of trivial implementation details.
- Treat settings reorganization as a compatibility-preserving change: inventory preference ownership, stable keys, runtime consumers, OS/backend dependencies and navigation destinations; do not introduce dead controls or duplicate settings.
- Establish build/test baseline in the local checkout before editing. Public README lists `pwsh tools/bootstrap-win.ps1`, `cmake --build out\\build --config RelWithDebInfo`, and `cd core; cargo test`; confirm current commands and dependencies. Build and run relevant checks after each phase. Do not claim unexecuted tests, manual interactions or benchmarks passed.
- Preserve working installer/portable packaging, third-party obligations and stable data paths. Do not reset user data, secrets or configuration during validation.

## 7. Validation strategy and representative scenarios

### 7.1. Link previews and audio

Cover valid metadata, challenge/error responses, invalid metadata, timeouts, cache policy, redirect/security behavior, dismissal while pending, late results, URL edits/removal, multiple URLs, draft/conversation switching and serialized payload suppression. Use fixture responses, not live sites for ordinary tests. For audio, cover resource resolution/decoding and packaging, both packs, all permitted alerts, settings migration/persistence, immediate switching, active/background focus and mute behavior, acknowledgement-only sounds, no duplicate voice/send events, sync/replay suppression and supported call tone lifecycle. Manual audio validation is separate from deterministic event tests.

Additionally, validate sound pack behavioral fidelity independently of audio asset selection.

| Scenario | Telegram pack | WhatsApp pack |
|---|---|---|
| Eligible background incoming message | Existing Telegram notification sound | Background message sound |
| Incoming message in active conversation | Existing notification sound if eligible; otherwise silence | Current conversation sound when enabled |
| Successful outgoing message | Silence | Outgoing message sound |
| Successful outgoing voice message | Silence | Dedicated voice message sound |
| Automatic voice sequence transition | Silence | Voice transition sound when enabled |
| Natural voice sequence completion | Silence | Voice sequence completion sound when enabled |
| Historical synchronization | Silence | Silence |
| Duplicate backend event | No duplicate playback | No duplicate playback |
| Muted conversation | Respect notification policy | Respect notification policy |
| Sound pack switching | Restore Telegram preferences | Restore WhatsApp preferences |

Verify that multiple semantic events can reference the same audio resource without duplicating assets. Ensure intentionally silent events never trigger fallback playback. Validate pack-specific settings visibility, custom sound overrides, preference persistence, and immediate application of the selected playback policy.

Verify focus-dependent behavior against the respective reference clients rather than assuming that both sound packs share identical notification eligibility rules.

### 7.2. Operational feedback

| Scenario | Expected result |
|---|---|
| One failed media item | Contextual failure and retry where possible |
| 15 unique failures | One summary, no centered notification flood |
| 100 failures during sync | Bounded responsive UI; persistent sync status remains subtle |
| Duplicate/retry events | No inflated counts or additional overlays |
| More related failures | Existing summary updates |
| Sync/connection starts, repeats, completes | Persistent state updates and clears; stale events ignored |
| Concurrent sync/reconnect | Correct meaningful independent status representation |
| Retry succeeds | Relevant stale failure clears |
| Critical actionable error | Appropriate dialog remains available |

Test classification, aggregation scope, lifecycle, dismissal, queue limits, focus, cleanup and incoming chat notification regressions. Test behavior, not every text string.

### 7.3. Profiles, indexing and media

Cover profile opening for contacts/groups, category support/counters, chronological ordering, responsive columns, file details, search, original-message navigation, viewer integration, adjacent media and return anchor, privacy, theme inheritance, back navigation and resizing. Test archive indexing/query semantics, deduplication, message deletion/edits, incremental history sync, stable pagination, category count consistency, cross-chat scoping, missing historical data and cancellation. Validate ordinary/admin group member profile access from list and search.

Exercise media collections with 100, 1,000 and 10,000 items, and 25,000 where practical, using synthetic or local data. These are representative scalability workloads, not an exhaustive Cartesian product of tests. Measure profile/category opening, first viewport, scroll responsiveness, UI-thread blocking, memory, query/request counts, cache bounds and resource cleanup. Compare to baseline; record actual environment and distinguish measured data from observations. Check hundreds of unavailable items, category switches during thumbnail loading, successful retries, simultaneous sync and gallery browsing, and incremental updates without unnecessary rebuilds.

### 7.4. Branding and themes

Validate dynamic version, canonical destinations, separate attribution and GitHub lines, single icon+label action, keyboard navigation and visual consistency. Validate theme names, persisted numeric IDs/settings, defaults, theme round trips, day/night pairing, palette resolution, contrast, previews and inheritance in new interfaces. Compare screens manually where possible; capture before/after images without exposing personal conversations. Preserve all existing themes and backgrounds. Do not claim pixel-identical fidelity to WhatsApp or verified official color values without evidence.

### 7.5. Settings architecture and capability parity

Validate the settings inventory and supported capability decisions, main/nested navigation, search routing where implemented, scroll/focus preservation, controls and current-value labels, theme/scale behavior and Extra-setting relocation. Use representative tests of actual preference consumers, persisted keys/defaults, idempotent migration, immediate vs restart behavior, cross-page synchronization, backend acknowledgement/failure and OS capability fallback. Test selected notification sound and volume, preview visibility, mute/badge semantics, custom notification placement/count where applicable, download rules and safe cache management, supported privacy operations, device hotplug/default fallback and preview cleanup, and animation/power-saving override restoration. Verify that hidden or unsupported features do not expose nonfunctional controls. Use controllable OS/backend fixtures where possible; manually exercise device/audio/camera and desktop integration where available, documenting environmental limitations. Compare representative settings screens against the supplied Telegram references using non-sensitive data. Avoid exhaustive Cartesian combinations or screenshots as the sole proof of functionality.

## 8. Approved phase sequence

| Phase | Scope and exit gate |
|---|---|
| 1 — Investigation and planning | Inspect local checkout and upstream dependencies; reproduce or classify all nine work items; establish build/test/performance baselines; deliver approved technical plan. No source changes. |
| 2 — Link preview pipeline | Metadata handling and composer lifecycle together. Validate fixture and send behavior. |
| 3 — WhatsApp audio | Asset provenance, resource integration, resolver/events, supported tones, settings and packaging. Validate playback semantics. |
| 4 — Application-wide feedback | Classification, state indicators, deduplication/aggregation, contextual media failures and bounded presentation. Validate high-volume failures. |
| 5A — Shared media data/navigation design | Map upstream/local components, inspect archive/query/count semantics, address demonstrated data and pagination gaps, establish navigation integration and migration if needed. |
| 5B — Unified profiles and category browsers | Native profile entries, responsive photo/video galleries, detailed files and other supported views, chronological grouping, state preservation. |
| 5C — Viewer, performance and failure integration | Native viewer navigation, bounded caching and incremental rendering, operational feedback integration; benchmark large collections and compare visual references. |
| 6 — Group participant profiles | Reuse unified profile, add member access and preserve admin/privacy checks. |
| 7A — Native settings audit and modernization | Inventory current and reference settings; approve capability gap matrix and settings tree during planning; organize Extra preferences, reuse native components, implement applicable settings gaps in independently verifiable batches, preserve preference state and validate actual behavior. |
| 7B — Attribution and Emerald theme audit | Add two-line attribution with canonical links. Rename themes compatibly, audit current effective palettes, correct only verified discrepancies, validate newly modernized interfaces including settings. |
| 8 — Independent final regression and cleanup | Review architecture, regressions, performance, resource lifecycle, data compatibility, packaging, accessibility and visual consistency. Remove safely obsolete code only; report limitations. |

Dependencies: Phase 4 feedback is reused by Phase 5; Phase 5 unified profile is reused by Phase 6; Phase 7A consolidates settings after audio/profile work and may be split into independent category-based implementation sessions; Phase 7B theme audit covers the final settings and newly implemented UI; final audit occurs after all approved implementation phases. The planner may propose alternative ordering or smaller checkpoints when justified, but must keep scope and acceptance criteria intact.

## 9. Required project documentation and handoffs

Create or maintain (use existing equivalent project docs if appropriate):

- `WHATAGRAM_ROADMAP.md`: this master specification.
- `IMPLEMENTATION_PLAN.md`: actual local architecture, issue reproduction, root causes, dependency graph, reuse/adaptation choices, affected files, risks, per-phase acceptance gates and validation commands; identify any already completed local work and blockers.
- `IMPLEMENTATION_PROGRESS.md`: per-phase status, changes, relevant revisions, design decisions, test/build results, measured performance, outstanding work and handoff instructions. Never conflate planned and completed functionality.

Each phase report should include what changed, why, what was reused, how to verify, actual tests/builds, unresolved limitations and any trade-offs. Final report should cover all work items, asset inventory/licensing and event mappings, status/notification lifecycle and high-volume results, profile/gallery/data integration and scalability, attribution destinations, theme palette audit (with before/after and intentional deviations), settings gap matrix and final hierarchy, Extra-setting relocation, implemented control behavior and migration results, deferred/unsupported capability decisions, regression results, packaging checks and concise manual verification checklist. Include before/after screenshots where practical, using non-sensitive sample data. Record any missing official reference access, build environment limits, unsupported WhatsApp history/calls or licensing blockers explicitly.

## 10. Completion standard

The result should feel like a coherent native desktop client rather than a collection of disconnected patches. Users must be able to compose messages without unreliable previews blocking them, experience correctly routed WhatsApp-inspired sounds, browse large available shared media histories with Telegram-like convenience, inspect group member profiles, and receive minimal nonintrusive status feedback during synchronization or mass failures. Branding should be understated, and Emerald themes should retain their established identity with measured, evidence-based improvements. Settings should feel native and logically organized, offer real applicable desktop/WhatsApp capabilities, and preserve the user’s existing preferences without exposing unsupported Telegram services.

Begin with Phase 1 only. Read this specification in full, inspect the latest local state, create the implementation plan, and stop for approval. Do not implement subsequent phases in the planning session. In approved implementation sessions, finish the assigned scope, verify, and leave a coherent handoff before moving on.
