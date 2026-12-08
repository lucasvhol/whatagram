//! Durable user actions (edits, reactions, deletes, chat state).
//!
//! Each action is saved in the archive's `actions` table before anything is
//! sent, so it survives going offline and restarts. The worker replays the
//! queue in order when connected, retrying with backoff; an action the
//! server keeps refusing is dropped and its optimistic local change undone.

use serde::{Deserialize, Serialize};

/// Attempts before an action counts as refused.
pub const MAX_ATTEMPTS: i64 = 5;

/// What to do on the server, plus what is needed to undo the local,
/// optimistic change if the server refuses. The chat and message id live
/// in the queue row.
#[derive(Debug, Clone, PartialEq, Serialize, Deserialize)]
#[serde(tag = "op", rename_all = "snake_case")]
pub enum Action {
    /// Edit one of our text or captioned media messages; `old` is the text before.
    Edit {
        text: String,
        old: Option<String>,
        #[serde(default)]
        raw_edit: Option<Vec<u8>>,
    },
    /// Send a queued AlbumMessage header before its member items upload.
    SendAlbumHeader { images: u32, videos: u32 },
    /// Set (empty: remove) our reaction; `old` is our previous one.
    React { emoji: String, old: String, sender: Option<String>, from_me: bool },
    /// Delete for everyone. Applied locally once the server accepts it,
    /// since it cannot be undone.
    Revoke { author: String, any_author: bool, sender: Option<String>, from_me: bool },
    /// Vote in a poll (empty: retract). `secret` and `creator` key the
    /// vote; `was` (option hashes, hex) restores our earlier vote.
    PollVote { options: Vec<String>, creator: String, secret: Vec<u8>, was: Vec<Vec<u8>> },
    /// Pin a message for `secs` (0: unpin); `was` restores on refusal.
    PinMessage { secs: u32, sender: Option<String>, from_me: bool, was: Option<(i64, i64)> },
    /// Star or unstar a message (synced to our other devices).
    Star { starred: bool, sender: Option<String>, from_me: bool },
    /// We listened to someone's voice note ("played" receipt).
    Played { sender: Option<String> },
    /// Tell our other devices about a local delete (already applied).
    DeleteForMe { sender: Option<String>, from_me: bool, ts: i64 },
    Pin { pinned: bool, was: i64 },
    /// Disappearing messages: timer in seconds (0 = off).
    Ephemeral { secs: u32, was: i64 },
    /// `until`: unix seconds, -1 always, 0 unmuted.
    Mute { until: i64, was: i64 },
    Archive { archived: bool, was: bool },
    /// Chat lock (synced): the chat moves into the locked folder.
    Lock { locked: bool, was: bool },
    /// Mark the chat unread (or read again). `newest` is the chat's newest
    /// message (id, sender, from_me, ts), for the sync's message range.
    MarkUnread { unread: bool, was: bool, newest: Option<(String, String, bool, i64)> },
    /// The encrypted archive holds the immutable list of receipt targets.
    ReadReceipts { newest: Option<(String, String, bool, i64)>, app_state_only: bool },
    /// Clear the chat's messages (applied locally at once; not undoable).
    ClearChat { newest: Option<(String, String, bool, i64)> },
    /// Delete the chat (applied locally at once; not undoable).
    DeleteChat { newest: Option<(String, String, bool, i64)> },
}

impl Action {
    /// For the error shown when the server refuses: "Could not {what}".
    pub fn what(&self) -> &'static str {
        match self {
            Action::Edit { .. } => "edit the message",
            Action::SendAlbumHeader { .. } => "send the album",
            Action::React { .. } => "react",
            Action::Revoke { .. } => "delete the message",
            Action::DeleteForMe { .. } => "delete the message on your other devices",
            Action::Played { .. } => "mark the voice message as played",
            Action::Star { .. } => "star the message",
            Action::PinMessage { .. } => "pin the message",
            Action::PollVote { .. } => "vote in the poll",
            Action::Pin { .. } => "pin the chat",
            Action::Ephemeral { .. } => "change disappearing messages",
            Action::Mute { .. } => "change notifications",
            Action::Archive { .. } => "archive the chat",
            Action::Lock { locked: true, .. } => "lock the chat",
            Action::Lock { locked: false, .. } => "unlock the chat",
            Action::MarkUnread { .. } => "mark the chat",
            Action::ReadReceipts { .. } => "sync read receipts",
            Action::ClearChat { .. } => "clear the chat on your other devices",
            Action::DeleteChat { .. } => "delete the chat on your other devices",
        }
    }

    pub fn encode(&self) -> String {
        serde_json::to_string(self).expect("actions serialize")
    }

    pub fn decode(payload: &str) -> Option<Self> {
        serde_json::from_str(payload).ok()
    }
}

/// Seconds to wait before attempt `attempts + 1` (2, 4, 8, 16 s).
pub fn backoff_secs(attempts: i64) -> u64 {
    1u64 << attempts.clamp(1, 4)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn payload_round_trips_and_unknown_is_rejected() {
        let action = Action::React { emoji: "👍".into(), old: String::new(), sender: None, from_me: true };
        assert_eq!(Action::decode(&action.encode()), Some(action));
        assert_eq!(Action::decode(r#"{"op":"teleport"}"#), None);
    }

    #[test]
    fn backoff_grows_and_caps() {
        assert_eq!((backoff_secs(1), backoff_secs(2), backoff_secs(4), backoff_secs(9)), (2, 4, 16, 16));
    }
}
