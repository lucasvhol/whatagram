//! Bounded on-demand older-history synchronization coordinator.
//!
//! Design adapted from ZapFast (`src/backend/worker.rs`,
//! `src/backend/worker/prefetch.rs`, MIT) for Whatagram's `Worker` and durable
//! inbox (`whatsapp-rust` `fetch_message_history_with_id` +
//! `peer_data_request_session_id`).
// SPDX-License-Identifier: GPL-3.0-or-later

use std::collections::{HashMap, VecDeque};
use std::time::{Duration, Instant};

use crate::store::RemoteHistoryState;

#[allow(dead_code)]
pub const DEFAULT_OLDER_BATCH: i32 = 50;
pub const REQUEST_TIMEOUT: Duration = Duration::from_secs(45);
pub const MULTI_CHUNK_SETTLE: Duration = Duration::from_secs(5);
pub const LATE_RETENTION: Duration = Duration::from_secs(600);
pub const MAX_LATE_ENTRIES: usize = 256;

/// ZapFast-baseline conservative background prefetch defaults (P5).
pub const PREFETCH_INTERVAL: Duration = Duration::from_secs(300);
pub const PREFETCH_MAX_ANSWERED_PER_CHAT: u32 = 5;
pub const PREFETCH_MAX_UNANSWERED_PER_CHAT: u32 = 3;
pub const PREFETCH_RECENT_CHAT_LIMIT: usize = 10;

#[derive(Debug, Clone)]
#[allow(dead_code)]
pub struct PendingOlder {
    pub serial: u64,
    pub request_id: String,
    pub chat: String,
    pub anchor_id: String,
    pub anchor_ts: i64,
    pub from_me: bool,
    pub count: i32,
    pub foreground: bool,
    pub gap_repair: bool,
    pub sent: bool,
    pub answered: bool,
    pub created_at: Instant,
    pub expires_at: Instant,
    pub chunks_received: u32,
    pub messages_added: usize,
    pub remote_state: RemoteHistoryState,
}

#[derive(Debug, Clone, Default)]
pub struct ChatBackoff {
    pub unanswered: u32,
    pub answered_pages: u32,
    pub retry_after: Option<Instant>,
    pub suspended: bool,
}

#[derive(Debug, Clone)]
pub struct CompletedOlder {
    pub chat: String,
    pub foreground: bool,
    pub added: usize,
    pub remote_state: RemoteHistoryState,
    pub timed_out: bool,
}

#[derive(Debug, Clone)]
pub struct PrefetchConfig {
    pub enabled: bool,
    pub interval: Duration,
    pub max_answered_per_chat: u32,
    pub max_unanswered_per_chat: u32,
    pub recent_chat_limit: usize,
}

impl Default for PrefetchConfig {
    fn default() -> Self {
        Self {
            enabled: true,
            interval: PREFETCH_INTERVAL,
            max_answered_per_chat: PREFETCH_MAX_ANSWERED_PER_CHAT,
            max_unanswered_per_chat: PREFETCH_MAX_UNANSWERED_PER_CHAT,
            recent_chat_limit: PREFETCH_RECENT_CHAT_LIMIT,
        }
    }
}

pub struct HistoryCoordinator {
    pub pending_older: HashMap<String, PendingOlder>,
    pub late_older: VecDeque<(String, Instant)>,
    pub backoff: HashMap<String, ChatBackoff>,
    pub older_serial: u64,
    pub prefetch: PrefetchConfig,
    pub last_prefetch_at: Option<Instant>,
}

impl Default for HistoryCoordinator {
    fn default() -> Self {
        Self {
            pending_older: HashMap::new(),
            late_older: VecDeque::new(),
            backoff: HashMap::new(),
            older_serial: 0,
            prefetch: PrefetchConfig::default(),
            last_prefetch_at: None,
        }
    }
}

impl HistoryCoordinator {
    pub fn has_pending_for_chat(&self, chat: &str) -> bool {
        self.pending_older.values().any(|p| p.chat == chat && !p.answered)
    }

    pub fn has_any_foreground_pending(&self) -> bool {
        self.pending_older.values().any(|p| p.foreground && !p.answered)
    }

    pub fn has_any_background_pending(&self) -> bool {
        self.pending_older.values().any(|p| !p.foreground && !p.answered)
    }

    /// Register a request ID before dispatching `fetch_message_history_with_id`.
    #[allow(clippy::too_many_arguments)]
    pub fn register_request(
        &mut self,
        request_id: String,
        chat: String,
        anchor_id: String,
        anchor_ts: i64,
        from_me: bool,
        count: i32,
        foreground: bool,
        gap_repair: bool,
        now: Instant,
    ) -> u64 {
        self.older_serial += 1;
        let serial = self.older_serial;
        if !foreground {
            self.last_prefetch_at = Some(now);
        }
        self.pending_older.insert(
            request_id.clone(),
            PendingOlder {
                serial,
                request_id,
                chat,
                anchor_id,
                anchor_ts,
                from_me,
                count,
                foreground,
                gap_repair,
                sent: false,
                answered: false,
                created_at: now,
                expires_at: now + REQUEST_TIMEOUT,
                chunks_received: 0,
                messages_added: 0,
                remote_state: RemoteHistoryState::Unknown,
            },
        );
        serial
    }

    /// The user asks for a chat the background is already asking about: the
    /// request becomes theirs, so its answer (or timeout) reaches the screen.
    /// True if there was one.
    pub fn take_over(&mut self, chat: &str) -> bool {
        match self.pending_older.values_mut().find(|p| p.chat == chat && !p.answered) {
            Some(pending) => {
                pending.foreground = true;
                true
            }
            None => false,
        }
    }

    /// The phone answered a request with a notification that carries no
    /// messages: that chat has nothing older (`state`).
    pub fn answer_empty(&mut self, request_id: &str, state: RemoteHistoryState, now: Instant) -> Option<CompletedOlder> {
        let chat = self.pending_older.get(request_id).map(|p| p.chat.clone())?;
        let states = HashMap::from([(chat.clone(), state)]);
        self.answer_older(Some(request_id), &[chat], 0, &states, true, now)
    }

    pub fn older_sent(&mut self, request_id: &str) {
        if let Some(req) = self.pending_older.get_mut(request_id) {
            req.sent = true;
        }
    }

    pub fn older_failed(&mut self, request_id: &str, now: Instant) -> Option<CompletedOlder> {
        let req = self.pending_older.remove(request_id)?;
        self.record_unanswered(&req.chat, now);
        if req.answered {
            return None;
        }
        Some(CompletedOlder {
            chat: req.chat,
            foreground: req.foreground,
            added: req.messages_added,
            remote_state: req.remote_state,
            timed_out: true,
        })
    }

    pub fn remember_late(&mut self, request_id: String, now: Instant) {
        while let Some((_, ts)) = self.late_older.front() {
            if now.duration_since(*ts) > LATE_RETENTION || self.late_older.len() >= MAX_LATE_ENTRIES {
                self.late_older.pop_front();
            } else {
                break;
            }
        }
        self.late_older.push_back((request_id, now));
    }

    fn is_late(&self, request_id: &str) -> bool {
        self.late_older.iter().any(|(id, _)| id == request_id)
    }

    fn record_unanswered(&mut self, chat: &str, now: Instant) {
        let entry = self.backoff.entry(chat.to_owned()).or_default();
        entry.unanswered = entry.unanswered.saturating_add(1);
        let shift = entry.unanswered.saturating_sub(1).min(4);
        let delay = Duration::from_secs(60 << shift);
        entry.retry_after = Some(now + delay);
        if entry.unanswered >= self.prefetch.max_unanswered_per_chat {
            entry.suspended = true;
        }
    }

    fn record_answered(&mut self, chat: &str, foreground: bool) {
        let entry = self.backoff.entry(chat.to_owned()).or_default();
        entry.unanswered = 0;
        entry.retry_after = None;
        entry.suspended = false;
        if !foreground {
            entry.answered_pages = entry.answered_pages.saturating_add(1);
        }
    }

    /// Correlate an incoming `HistorySync` chunk with pending or late requests.
    /// Returns a `CompletedOlder` notification the first time a pending request
    /// receives an answer (so the UI can immediately unblock and refresh).
    pub fn answer_older(
        &mut self,
        session_id: Option<&str>,
        touched_chats: &[String],
        added_messages: usize,
        remote_states: &HashMap<String, RemoteHistoryState>,
        on_demand: bool,
        now: Instant,
    ) -> Option<CompletedOlder> {
        // 1. Exact session_id match in pending_older.
        if let Some(sid) = session_id {
            if let Some(req) = self.pending_older.get_mut(sid) {
                let first_answer = !req.answered;
                req.chunks_received += 1;
                req.messages_added += added_messages;
                if let Some(&st) = remote_states.get(&req.chat)
                    && st != RemoteHistoryState::Unknown
                {
                    req.remote_state = st;
                }
                req.answered = true;
                req.expires_at = now + MULTI_CHUNK_SETTLE;
                let chat = req.chat.clone();
                let fg = req.foreground;
                let total_added = req.messages_added;
                let st = req.remote_state;
                self.record_answered(&chat, fg);
                return first_answer.then_some(CompletedOlder {
                    chat,
                    foreground: fg,
                    added: total_added,
                    remote_state: st,
                    timed_out: false,
                });
            }
            // 2. Known late/expired request ID: clear backoff for touched chats,
            //    never complete a newer pending request!
            if self.is_late(sid) {
                for chat in touched_chats {
                    self.record_answered(chat, true);
                }
                return None;
            }
            // 3. Unknown session_id: belongs to an unrelated request; do not match any pending.
            return None;
        }

        // 4. Only when session_id is absent AND chunk is on_demand, allow
        //    chat-based correlation for a single matching unanswered request.
        if !on_demand {
            return None;
        }
        let matched_id = self
            .pending_older
            .iter()
            .find(|(_, req)| !req.answered && touched_chats.iter().any(|c| c == &req.chat))
            .map(|(id, _)| id.clone())?;

        let req = self.pending_older.get_mut(&matched_id)?;
        req.chunks_received += 1;
        req.messages_added += added_messages;
        if let Some(&st) = remote_states.get(&req.chat)
            && st != RemoteHistoryState::Unknown
        {
            req.remote_state = st;
        }
        req.answered = true;
        req.expires_at = now + MULTI_CHUNK_SETTLE;
        let chat = req.chat.clone();
        let fg = req.foreground;
        let total_added = req.messages_added;
        let st = req.remote_state;
        self.record_answered(&chat, fg);
        Some(CompletedOlder {
            chat,
            foreground: fg,
            added: total_added,
            remote_state: st,
            timed_out: false,
        })
    }

    /// Expire timed-out or settled requests, moving their IDs to `late_older`.
    pub fn expire_older_requests(&mut self, now: Instant) -> Vec<CompletedOlder> {
        let expired_ids: Vec<String> = self
            .pending_older
            .iter()
            .filter(|(_, req)| now >= req.expires_at)
            .map(|(id, _)| id.clone())
            .collect();

        let mut completed = Vec::new();
        for id in expired_ids {
            if let Some(req) = self.pending_older.remove(&id) {
                self.remember_late(id, now);
                if !req.answered {
                    self.record_unanswered(&req.chat, now);
                    completed.push(CompletedOlder {
                        chat: req.chat,
                        foreground: req.foreground,
                        added: 0,
                        remote_state: req.remote_state,
                        timed_out: true,
                    });
                }
            }
        }
        completed
    }

    pub fn can_prefetch_now(&self, now: Instant) -> bool {
        if !self.prefetch.enabled {
            return false;
        }
        if self.has_any_foreground_pending() || self.has_any_background_pending() {
            return false;
        }
        if let Some(last) = self.last_prefetch_at
            && now.duration_since(last) < self.prefetch.interval
        {
            return false;
        }
        true
    }

    pub fn can_prefetch_chat(&self, chat: &str, remote_state: RemoteHistoryState, now: Instant) -> bool {
        if matches!(remote_state, RemoteHistoryState::NoMore | RemoteHistoryState::NoAccess) {
            return false;
        }
        if self.has_pending_for_chat(chat) {
            return false;
        }
        if let Some(b) = self.backoff.get(chat) {
            if b.suspended || b.answered_pages >= self.prefetch.max_answered_per_chat {
                return false;
            }
            if let Some(until) = b.retry_after
                && now < until
            {
                return false;
            }
        }
        true
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn early_response_before_send_completion_is_correlated() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("REQ1".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        // Response arrives before older_sent()
        let mut states = HashMap::new();
        states.insert("chatA".into(), RemoteHistoryState::MoreAvailable);
        let done = coord.answer_older(Some("REQ1"), &["chatA".into()], 25, &states, true, t0 + Duration::from_millis(100));
        assert!(done.is_some());
        let done = done.unwrap();
        assert_eq!(done.added, 25);
        assert_eq!(done.remote_state, RemoteHistoryState::MoreAvailable);
        assert!(!done.timed_out);
        // Send completion arrives afterwards
        coord.older_sent("REQ1");
        assert!(coord.pending_older.get("REQ1").unwrap().sent);
        assert!(coord.pending_older.get("REQ1").unwrap().answered);
    }

    #[test]
    fn the_user_takes_over_a_background_request() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        assert!(!coord.take_over("chatA"));
        coord.register_request("BG".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, false, false, t0);
        assert!(!coord.take_over("chatB"));
        assert!(coord.take_over("chatA"));
        let expired = coord.expire_older_requests(t0 + REQUEST_TIMEOUT);
        assert!(expired[0].foreground && expired[0].timed_out);
    }

    #[test]
    fn an_answer_without_messages_ends_the_chat() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("REQ1".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        assert!(coord.answer_empty("OTHER", RemoteHistoryState::NoMore, t0).is_none());
        let done = coord.answer_empty("REQ1", RemoteHistoryState::NoMore, t0).unwrap();
        assert_eq!((done.chat.as_str(), done.added, done.remote_state, done.timed_out),
            ("chatA", 0, RemoteHistoryState::NoMore, false));
        assert!(coord.expire_older_requests(t0 + REQUEST_TIMEOUT).is_empty(), "no timeout is reported after it");
    }

    #[test]
    fn late_response_never_completes_newer_request() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("REQ_OLD".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        let expired = coord.expire_older_requests(t0 + REQUEST_TIMEOUT + Duration::from_secs(1));
        assert_eq!(expired.len(), 1);
        assert!(expired[0].timed_out);

        // Newer request registered for the same chat
        let t1 = t0 + REQUEST_TIMEOUT + Duration::from_secs(2);
        coord.register_request("REQ_NEW".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t1);

        // Late response for REQ_OLD arrives
        let states = HashMap::new();
        let res = coord.answer_older(Some("REQ_OLD"), &["chatA".into()], 10, &states, true, t1 + Duration::from_secs(1));
        assert!(res.is_none());
        // REQ_NEW must still be pending and unanswered
        assert!(!coord.pending_older.get("REQ_NEW").unwrap().answered);
    }

    #[test]
    fn unrelated_session_id_does_not_complete_pending() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("REQ1".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        let res = coord.answer_older(Some("OTHER_REQ"), &["chatA".into()], 5, &HashMap::new(), true, t0 + Duration::from_secs(1));
        assert!(res.is_none());
        assert!(!coord.pending_older.get("REQ1").unwrap().answered);
    }

    #[test]
    fn multi_chunk_response_accumulates_under_one_request() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("REQ1".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        let first = coord.answer_older(Some("REQ1"), &["chatA".into()], 20, &HashMap::new(), true, t0 + Duration::from_secs(1));
        assert_eq!(first.unwrap().added, 20);
        let second = coord.answer_older(Some("REQ1"), &["chatA".into()], 15, &HashMap::new(), true, t0 + Duration::from_secs(2));
        // Second chunk for same request does not emit duplicate completion
        assert!(second.is_none());
        assert_eq!(coord.pending_older.get("REQ1").unwrap().chunks_received, 2);
        assert_eq!(coord.pending_older.get("REQ1").unwrap().messages_added, 35);
    }

    #[test]
    fn prefetch_respects_limits_and_suspends_after_unanswered() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        for i in 0..PREFETCH_MAX_UNANSWERED_PER_CHAT {
            let id = format!("BG_{i}");
            let ti = t0 + Duration::from_secs(u64::from(i) * 400);
            coord.register_request(id, "chatB".into(), "M1".into(), 1700000000, false, 50, false, false, ti);
            let expired = coord.expire_older_requests(ti + REQUEST_TIMEOUT + Duration::from_secs(1));
            assert_eq!(expired.len(), 1);
        }
        assert!(!coord.can_prefetch_chat(
            "chatB",
            RemoteHistoryState::MoreAvailable,
            t0 + Duration::from_secs(5000),
        ));
    }

    #[test]
    fn foreground_request_blocks_background_prefetch() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        coord.register_request("FG1".into(), "chatA".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        assert!(!coord.can_prefetch_now(t0 + Duration::from_secs(400)));
    }

    #[test]
    fn background_prefetch_honors_page_limit_and_disable_toggle() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        for i in 0..PREFETCH_MAX_ANSWERED_PER_CHAT {
            let id = format!("BG_{i}");
            let ti = t0 + Duration::from_secs(u64::from(i) * 400);
            coord.register_request(id.clone(), "chatC".into(), "M1".into(), 1700000000, false, 50, false, false, ti);
            let mut states = HashMap::new();
            states.insert("chatC".into(), RemoteHistoryState::MoreAvailable);
            let done = coord.answer_older(Some(&id), &["chatC".into()], 10, &states, true, ti + Duration::from_secs(1));
            assert!(done.is_some());
            coord.expire_older_requests(ti + MULTI_CHUNK_SETTLE + Duration::from_secs(2));
        }
        assert!(!coord.can_prefetch_chat(
            "chatC",
            RemoteHistoryState::MoreAvailable,
            t0 + Duration::from_secs(5000),
        ));
        coord.prefetch.enabled = false;
        assert!(!coord.can_prefetch_now(t0 + Duration::from_secs(5000)));
    }

    #[test]
    fn remote_boundaries_gate_prefetch_without_treating_timeout_as_exhausted() {
        let mut coord = HistoryCoordinator::default();
        let t0 = Instant::now();
        assert!(!coord.can_prefetch_chat("chatX", RemoteHistoryState::NoMore, t0));
        assert!(!coord.can_prefetch_chat("chatX", RemoteHistoryState::NoAccess, t0));
        assert!(coord.can_prefetch_chat("chatX", RemoteHistoryState::MoreAvailable, t0));
        assert!(coord.can_prefetch_chat("chatX", RemoteHistoryState::Unknown, t0));

        // Timeout does not set NoMore, and a late response clears suspension.
        coord.register_request("FG_TO".into(), "chatX".into(), "M1".into(), 1700000000, false, 50, true, false, t0);
        let expired = coord.expire_older_requests(t0 + REQUEST_TIMEOUT + Duration::from_secs(1));
        assert_eq!(expired[0].remote_state, RemoteHistoryState::Unknown);
        assert!(expired[0].timed_out);
        coord.answer_older(
            Some("FG_TO"),
            &["chatX".into()],
            12,
            &HashMap::new(),
            true,
            t0 + REQUEST_TIMEOUT + Duration::from_secs(5),
        );
        assert!(coord.can_prefetch_chat(
            "chatX",
            RemoteHistoryState::Unknown,
            t0 + REQUEST_TIMEOUT + Duration::from_secs(6),
        ));
    }
}
