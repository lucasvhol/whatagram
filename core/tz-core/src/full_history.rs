//! Full history on demand: asking the phone, after linking, for the history
//! its original link never sent (whatsapp-rust's
//! `request_full_history_sync_with_id`). Manual only, one request in flight,
//! at most one a day. The phone's chunks arrive as ordinary history
//! notifications and go through the durable inbox like any other.
//!
//! This module holds the state machine; the worker in `account.rs` sends the
//! request, correlates the answer and keeps the state in `meta`.

/// Meta keys.
pub const REQUESTED_AT: &str = "history_requested_at";
pub const REQUEST_ID: &str = "full_history_request_id";
/// The last request given up on: its answer is still welcome.
pub const TIMED_OUT_ID: &str = "full_history_timed_out_id";
pub const STATE: &str = "full_history_state";

/// Time between two requests.
pub const COOLDOWN_SECS: i64 = 24 * 3600;
/// An unanswered request is given up after this long.
pub const TIMEOUT_SECS: i64 = 5 * 60;
/// Days of history asked for: the same as at link time (`full_sync_days_limit`).
pub const DAYS: u32 = 365;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum State {
    None,
    Requested,
    Accepted,
    Declined,
    Unsupported,
    TimedOut,
    Failed,
}

impl State {
    pub fn as_str(self) -> &'static str {
        match self {
            State::None => "",
            State::Requested => "requested",
            State::Accepted => "accepted",
            State::Declined => "declined",
            State::Unsupported => "unsupported",
            State::TimedOut => "timeout",
            State::Failed => "failed",
        }
    }

    pub fn parse(s: &str) -> State {
        match s {
            "requested" => State::Requested,
            "accepted" => State::Accepted,
            "declined" => State::Declined,
            "unsupported" => State::Unsupported,
            "timeout" => State::TimedOut,
            "failed" => State::Failed,
            _ => State::None,
        }
    }

    /// A timeout or a request that never left keeps no cooldown: the phone
    /// may never have seen it.
    pub fn keeps_cooldown(self) -> bool {
        !matches!(self, State::TimedOut | State::Failed | State::None)
    }
}

/// The phone's answer, from its `FullHistorySyncOnDemandResponseCode`.
pub fn outcome(code: Option<i32>) -> State {
    // REQUEST_SUCCESS = 0, REQUEST_TIME_EXPIRED = 1, DECLINED_SHARING_HISTORY = 2,
    // anything else (generic error, non-SMB primary, hosted device...) is a
    // phone that cannot serve the request.
    match code {
        Some(0) => State::Accepted,
        Some(1) => State::TimedOut,
        Some(2) => State::Declined,
        _ => State::Unsupported,
    }
}

/// What the Settings row shows: (`in_flight`, `can_request`, description).
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Status {
    pub in_flight: bool,
    pub can_request: bool,
    pub text: String,
}

pub fn status(state: State, requested_at: Option<i64>, in_flight: bool, connected: bool, now: i64) -> Status {
    let remaining = requested_at
        .filter(|_| state.keeps_cooldown() || in_flight)
        .map(|at| at + COOLDOWN_SECS - now)
        .filter(|left| *left > 0);
    let hours = remaining.map(|left| (left + 3599) / 3600);
    let text = if in_flight {
        "Requested, waiting for phone".to_owned()
    } else {
        match (state, hours) {
            (State::Accepted, Some(_)) => "Phone is sending history".to_owned(),
            (State::Declined, Some(h)) => format!("Phone declined · available again in {h} h"),
            (State::Unsupported, Some(h)) => format!("Phone can't share older history · available again in {h} h"),
            (_, Some(h)) => format!("Available again in {h} h"),
            (State::TimedOut, None) => "Phone did not answer".to_owned(),
            (State::Failed, None) => "Request failed".to_owned(),
            (State::Declined, None) => "Phone declined".to_owned(),
            _ => "Not requested".to_owned(),
        }
    };
    let text = if !connected && !in_flight { format!("{text} · offline") } else { text };
    Status { in_flight, can_request: connected && !in_flight && hours.is_none(), text }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn maps_response_codes() {
        assert_eq!(outcome(Some(0)), State::Accepted);
        assert_eq!(outcome(Some(1)), State::TimedOut);
        assert_eq!(outcome(Some(2)), State::Declined);
        assert_eq!(outcome(Some(4)), State::Unsupported);
        assert_eq!(outcome(None), State::Unsupported);
        for s in [State::None, State::Requested, State::Accepted, State::Declined, State::Unsupported, State::TimedOut, State::Failed] {
            assert_eq!(State::parse(s.as_str()), s);
        }
    }

    #[test]
    fn status_texts_and_availability() {
        let now = 1_000_000;
        assert_eq!(status(State::None, None, false, true, now),
            Status { in_flight: false, can_request: true, text: "Not requested".into() });
        assert!(!status(State::None, None, false, false, now).can_request);
        let s = status(State::Requested, Some(now), true, true, now);
        assert!(s.in_flight && !s.can_request && s.text == "Requested, waiting for phone");
        assert_eq!(status(State::Accepted, Some(now - 60), false, true, now).text, "Phone is sending history");
        let cooling = status(State::Declined, Some(now - 3600), false, true, now);
        assert!(!cooling.can_request);
        assert_eq!(cooling.text, "Phone declined · available again in 23 h");
        // A timeout keeps no cooldown.
        assert!(status(State::TimedOut, Some(now - 600), false, true, now).can_request);
        // After a day the row is available again.
        let later = status(State::Accepted, Some(now - COOLDOWN_SECS - 1), false, true, now);
        assert!(later.can_request);
        assert_eq!(later.text, "Not requested");
    }
}
