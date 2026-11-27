# M3 real-time sync hardening: status

The M3 goal is no lost or duplicated messages across network loss, sleep/resume and a phone that is offline. The parts below were built and tested without a WhatsApp account. The real-account checks at the end are still open. They follow the M2 PoC checklist in `poc-m2.md`.

## What changed

**Store (schema v2; v1 archives migrate in place, in one transaction)**
- **Out-of-order delivery.** History-sync chunks, live messages, offline bursts and on-demand answers can each carry the same message. They can also carry an edit, revoke or receipt before its target. Such operations wait in `pending_ops` and are applied when the message is stored. Unmatched ones expire after 14 days.
- **No resurrection.** A re-delivered original (for example, history sync after a live edit) no longer overwrites an edit, and no longer restores the text or protobuf of a revoked message. An older edit never replaces a newer one (`edit_ts`).
- **Author check.** Only the sender can edit a message. Only the sender can revoke, except in groups, where admins may also revoke and the server enforces who is an admin. Before this change, a group member could forge an edit to someone else's message, and a 1:1 peer could "delete" ours.
- **LID merge.** A chat or sender stored under a privacy id (`…@lid`) before its phone-number mapping was known is merged into the PN chat once the mapping arrives. Copies of the same message are dropped. Before this, the same person could appear as two chats.
- **Outbox.** `messages_outbox` is a partial index over our messages still pending.

**Account runtime**
- **Persistent outbox.** A message is stored as pending first and sent if we are connected. Anything still pending (sent while offline, unacked at a disconnect, or left over from a previous run) is re-sent under its original id on every connection, and recipients dedupe by id. A failed send is retried up to 3 times (on reconnect, or after 3 s and then 6 s while connected) before it shows as failed. Typing indicators and "load older" no longer raise errors while offline.
- **Sleep/resume watchdog.** A wall-clock gap of more than 30 s between 5 s ticks means the process was suspended, so we reconnect immediately instead of waiting for keepalive to notice the dead socket. whatsapp-rust already provides the keepalive, dead-socket detection and reconnect backoff.
- **On-demand history** (`ON_DEMAND`, `RECENT_CONVERSATIONS_ON_DEMAND`) adds older messages but no longer overwrites a chat's unread count, pin, mute or archive state with the phone's stale snapshot.
- **Presence.** The presence policy is now `Manual`. We announce `available` only while the window is focused and `unavailable` otherwise, and restate this on every connection. With the library default, the desktop would look permanently online and the phone would stop notifying the user. The open 1:1 chat's presence is subscribed, and the subscription is renewed on reconnect.

**UI**
- The chat header shows "typing…", then "online" in the accent colour, else a grey "last seen just now / N minutes ago / today at / yesterday at / date" line (or "last seen recently" when hidden). It refreshes every minute and clears when the connection drops.
- Window focus drives availability.

**Diagnostics (part 2)**
- **Archive invariants** (`Reader::integrity`, counts only) check for: revoked messages that still hold content, privacy-id chats or senders whose phone number is known, operations still waiting on a message that is stored, orphan messages, a chat timestamp behind its newest message, invalid status values, and negative unread counts. The app runs the check once per start on a background thread and logs the result. `tz-cli check` prints it and exits non-zero on any violation.
- **Core log:** `<data>/logs/core.log`. The previous log becomes `core.old.log` once it passes 4 MB. The filter is `warn,tz_core=info,tz_ffi=info` (override with `RUST_LOG`). It logs states, counts and errors, never message text. Before this, the app had no Rust logger at all.
- **Two-number soak test:** `tz-cli echo <jid>` runs on a second linked number (its own `--data` folder) and answers only `tz-soak` messages from that jid. `tz-cli soak <jid> N [MS]` sends N numbered messages and reports server ack, delivery, read and echo latencies (p50/p95). It lists every message never sent, never acked, failed, not echoed, stored twice, or echoed twice, and exits non-zero on any of them. It keeps sending while offline, so turning the network off mid-run tests the outbox.

## Verified here (no account)

| Check | Result |
|---|---|
| `cargo test --workspace` | 16 passed. New tests cover: operations before their message; re-delivery keeps edit/revoke; author checks; receipt before message and the outbox; LID merge; v1→v2 migration; integrity detection of each planted violation; soak bookkeeping, including duplicate detection |
| Order independence | 14 events (duplicates, 3 edits including a forged one, edit racing revoke, receipts) replayed in 200 random orders all reach the same final state, with no waiting operations left and zero integrity violations |
| App build, offline demo render, `core.log` written, startup integrity check clean (12 ms) | OK. The check caught the demo generator giving incoming messages delivery ticks, which is now fixed |

## Still needs a real account
0. **Automated soak** (needs two numbers): `tz-cli --data D2 pair` with the second phone, then `tz-cli --data D2 echo <first>@s.whatsapp.net` in one terminal and `tz-cli soak <second>@s.whatsapp.net 100` in another. Rerun with Wi-Fi turned off for about 20 s mid-run, and again with a sleep. Each run should report no problems. Close the app first: it shares the first number's folder. Then run `tz-cli check` on both folders.
1. **Network loss:** disable Wi-Fi, send 2 messages (clock icon), re-enable. Both should go out once, in order, and the phone should show no duplicates.
2. **Quit while pending:** send while offline, quit, relaunch online. The message should be sent.
3. **Sleep:** sleep the PC for over a minute, wake it, and receive a message. It should arrive within seconds.
4. **Presence:** open a 1:1 chat with someone whose last seen is visible. "online" / "last seen" should match the phone. With the window unfocused, the phone should still get notifications.
5. **Edit and delete from the phone,** including while Telezap is closed. Telezap should match after relaunch.
6. **LID contacts:** with a group that has members you haven't messaged directly, check that the chat list has no duplicate people.

With part 2, every M3 item is built. M3 is done once the soak and the checklist pass on real numbers.
