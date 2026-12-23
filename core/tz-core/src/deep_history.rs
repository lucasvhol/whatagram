//! Downloading every chat's older messages, page by page.
//!
//! Phones often leave the one-shot full history request (`full_history.rs`)
//! unanswered, but they do answer the per-chat request WhatsApp Web makes
//! while scrolling up. This walks all chats with it: one request at a time,
//! one page per chat and round (every chat gets some depth early), until the
//! phone says a chat has nothing older. The user starts it; it goes on after
//! a restart, and waits longer and longer while the phone is silent.
//!
//! This module holds the state machine; the worker in `account.rs` sends the
//! requests and reports the answers.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::{HashMap, VecDeque};
use std::time::{Duration, Instant};

use crate::store::RemoteHistoryState;

/// Meta key: "running" while the user's download isn't complete.
pub const STATE: &str = "deep_history_state";
pub const RUNNING: &str = "running";
pub const DONE: &str = "done";

/// Requests a chat may leave without a usable answer before it is skipped
/// for this run.
const CHAT_MISSES: u32 = 3;
/// Waits after 1, 2, ... silent requests in a row (the last one repeats).
const SILENT_WAITS: [Duration; 5] = [
    Duration::from_secs(15),
    Duration::from_secs(60),
    Duration::from_secs(300),
    Duration::from_secs(900),
    Duration::from_secs(1800),
];

#[derive(Debug, Default)]
pub struct DeepSync {
    running: bool,
    loaded: bool,
    queue: VecDeque<String>,
    current: Option<String>,
    total: usize,
    finished: usize,
    skipped: usize,
    messages: usize,
    misses: HashMap<String, u32>,
    silent: u32,
    next_at: Option<Instant>,
}

impl DeepSync {
    pub fn running(&self) -> bool {
        self.running
    }

    /// Starts (or goes on after a restart). The chats come with `load`.
    pub fn start(&mut self) {
        if !self.running {
            *self = Self { running: true, ..Self::default() };
        }
    }

    pub fn stop(&mut self) {
        *self = Self::default();
    }

    pub fn needs_chats(&self) -> bool {
        self.running && !self.loaded
    }

    /// `pending`: chats that may have older messages, most recent first;
    /// `finished`: chats already known to be complete.
    pub fn load(&mut self, pending: Vec<String>, finished: usize) {
        self.total = pending.len() + finished;
        self.finished = finished;
        self.queue = pending.into();
        self.loaded = true;
    }

    /// The next chat to ask about, if it is time and none is being asked.
    pub fn next(&mut self, now: Instant) -> Option<String> {
        if !self.running || self.current.is_some() || self.next_at.is_some_and(|at| at > now) {
            return None;
        }
        self.current = self.queue.pop_front();
        self.current.clone()
    }

    /// The phone answered about `chat`. An answer for another chat (the user
    /// scrolled up there) changes nothing.
    pub fn answered(&mut self, chat: &str, added: usize, state: RemoteHistoryState) -> bool {
        if self.current.as_deref() != Some(chat) {
            return false;
        }
        self.silent = 0;
        self.next_at = None;
        self.messages += added;
        if matches!(state, RemoteHistoryState::NoMore | RemoteHistoryState::NoAccess) {
            self.current = None;
            self.finished += 1;
        } else if added > 0 {
            self.misses.remove(chat);
            self.requeue();
        } else {
            // Nothing new and no end either: the same page would come again.
            self.miss();
        }
        true
    }

    /// The request about `chat` got no answer. While offline that says
    /// nothing about the phone: the chat is simply asked again.
    pub fn unanswered(&mut self, chat: &str, online: bool, now: Instant) -> bool {
        if self.current.as_deref() != Some(chat) {
            return false;
        }
        if !online {
            self.queue.extend(self.current.take());
            self.queue.rotate_right(1);
            return true;
        }
        self.next_at = Some(now + SILENT_WAITS[(self.silent as usize).min(SILENT_WAITS.len() - 1)]);
        self.silent = self.silent.saturating_add(1);
        self.miss();
        true
    }

    /// `chat` can't be asked about (it has no message to start from).
    pub fn skip(&mut self, chat: &str) {
        if self.current.as_deref() == Some(chat) {
            self.current = None;
            self.skipped += 1;
        }
    }

    pub fn complete(&self) -> bool {
        self.running && self.loaded && self.current.is_none() && self.queue.is_empty()
    }

    fn requeue(&mut self) {
        self.queue.extend(self.current.take());
    }

    fn miss(&mut self) {
        let Some(chat) = self.current.clone() else { return };
        // A phone that answers nobody (it is off) is no reason to give up on
        // each chat in turn.
        if self.silent > 1 {
            return self.requeue();
        }
        let misses = self.misses.entry(chat).or_default();
        *misses += 1;
        if *misses >= CHAT_MISSES {
            self.current = None;
            self.skipped += 1;
        } else {
            self.requeue();
        }
    }

    /// The settings row's text. `last`: the stored `STATE` when not running.
    pub fn text(&self, last: &str, connected: bool) -> String {
        if !self.running {
            return if last == DONE { "Up to date".into() } else { "Not started".into() };
        }
        if !connected {
            return "Paused while offline".into();
        }
        if !self.loaded {
            return "Starting".into();
        }
        let done = self.finished + self.skipped;
        if self.silent > 0 {
            return "Waiting for your phone".into();
        }
        format!("{done} of {} chats · +{}", self.total, grouped(self.messages))
    }
}

/// 12345 → "12,345".
fn grouped(n: usize) -> String {
    let digits = n.to_string();
    let mut out = String::with_capacity(digits.len() + digits.len() / 3);
    for (i, c) in digits.chars().enumerate() {
        if i > 0 && (digits.len() - i).is_multiple_of(3) {
            out.push(',');
        }
        out.push(c);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;
    use RemoteHistoryState::{MoreAvailable, NoAccess, NoMore, Unknown};

    fn sync(chats: &[&str]) -> DeepSync {
        let mut s = DeepSync::default();
        s.start();
        assert!(s.needs_chats() && !s.complete());
        s.load(chats.iter().map(|c| c.to_string()).collect(), 1);
        s
    }

    #[test]
    fn pages_every_chat_in_rounds_until_the_phone_has_no_more() {
        let now = Instant::now();
        let mut s = sync(&["a", "b"]);
        assert_eq!(s.next(now).as_deref(), Some("a"));
        assert_eq!(s.next(now), None, "one request at a time");
        assert!(!s.answered("b", 50, MoreAvailable), "an answer the user's scrolling asked for");
        assert!(s.answered("a", 50, MoreAvailable));
        assert_eq!(s.next(now).as_deref(), Some("b"), "each chat gets a page before a second one");
        assert!(s.answered("b", 7, NoMore));
        assert_eq!(s.next(now).as_deref(), Some("a"));
        assert_eq!(s.text("", true), "2 of 3 chats · +57");
        assert!(!s.complete());
        assert!(s.answered("a", 0, NoAccess));
        assert!(s.complete());
        assert_eq!(s.text("", true), "3 of 3 chats · +57");
        s.stop();
        assert_eq!((s.text(DONE, true).as_str(), s.text("", true).as_str()), ("Up to date", "Not started"));
    }

    #[test]
    fn a_silent_phone_is_waited_for_and_costs_no_chat() {
        let mut now = Instant::now();
        let mut s = sync(&["a", "b"]);
        for wait in [15, 60, 300, 900, 1800, 1800, 1800, 1800] {
            let chat = s.next(now).expect("asked again after the wait");
            assert!(s.unanswered(&chat, true, now));
            assert!(s.text("", true).starts_with("Waiting for your phone"));
            assert_eq!(s.next(now + Duration::from_secs(wait - 1)), None);
            now += Duration::from_secs(wait);
        }
        // The phone is back: both chats are still there.
        for _ in 0..2 {
            let chat = s.next(now).unwrap();
            assert!(s.answered(&chat, 10, NoMore));
        }
        assert!(s.complete());
        assert_eq!(s.skipped, 0);
    }

    #[test]
    fn a_chat_without_usable_answers_is_skipped_and_offline_counts_for_nothing() {
        let now = Instant::now();
        let mut s = sync(&["a", "b"]);
        for _ in 0..5 {
            assert_eq!(s.next(now).as_deref(), Some("a"), "asked again first");
            assert!(s.unanswered("a", false, now));
        }
        assert_eq!(s.text("", false), "Paused while offline");
        for _ in 0..CHAT_MISSES {
            assert_eq!(s.next(now).as_deref(), Some("a"));
            assert!(s.answered("a", 0, Unknown));
            assert_eq!(s.next(now).as_deref(), Some("b"));
            assert!(s.answered("b", 50, Unknown));
        }
        assert_eq!((s.skipped, s.queue.len()), (1, 1));
        assert_eq!(s.next(now).as_deref(), Some("b"));
        s.skip("b");
        assert!(s.complete());
    }

    #[test]
    fn groups_thousands() {
        assert_eq!([0, 999, 1000, 1_234_567].map(grouped), ["0", "999", "1,000", "1,234,567"]);
    }
}
