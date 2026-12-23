//! Coalesces one independent refresh scope across connection changes.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::time::{Duration, Instant};

pub(crate) struct Refresh {
    freshness: Duration,
    ready_at: Option<Instant>,
    running: bool,
    invalidated: bool,
}

impl Refresh {
    pub(crate) fn new(freshness: Duration) -> Self {
        Self { freshness, ready_at: None, running: false, invalidated: false }
    }

    pub(crate) fn invalidate(&mut self) {
        self.ready_at = None;
        self.invalidated = self.running;
    }

    pub(crate) fn request(&mut self) {
        if !self.running { self.ready_at = None; }
    }

    /// Whether `begin` would start a run now.
    pub(crate) fn ready(&self, now: Instant) -> bool {
        !self.running && self.ready_at.is_none_or(|at| at <= now)
    }

    pub(crate) fn begin(&mut self, now: Instant) -> bool {
        if !self.ready(now) { return false; }
        self.running = true;
        true
    }

    pub(crate) fn obsolete(&self) -> bool { self.invalidated }

    #[cfg_attr(not(test), allow(dead_code))]
    pub(crate) fn running(&self) -> bool { self.running }

    /// Ends a run that should be tried again after `wait` (a backoff the
    /// caller picks), unless it was invalidated meanwhile.
    pub(crate) fn retry_after(&mut self, now: std::time::Instant, wait: Duration) {
        self.running = false;
        self.ready_at = Some(if self.invalidated { now } else { now + wait });
        self.invalidated = false;
    }

    /// A successful fetch counts only after the worker commits its projection.
    pub(crate) fn finish(&mut self, now: Instant, committed: bool) {
        self.running = false;
        let due = if self.invalidated { now }
            else if committed { now + self.freshness }
            else { now + Duration::from_secs(15) };
        self.ready_at = Some(due);
        self.invalidated = false;
    }

    pub(crate) fn disconnect(&mut self) {
        if self.running {
            self.running = false;
            self.ready_at = None;
        }
        self.invalidated = false;
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn retries_failed_scope_without_repeating_committed_work() {
        let now = Instant::now();
        let mut privacy = Refresh::new(Duration::from_secs(60));
        let mut groups = Refresh::new(Duration::from_secs(600));
        assert!(privacy.begin(now));
        privacy.request();
        assert!(!privacy.begin(now));
        assert!(!privacy.obsolete());
        assert!(groups.begin(now));
        assert!(!groups.begin(now));
        privacy.finish(now, true);
        groups.finish(now, false);
        privacy.disconnect();
        groups.disconnect();
        let retry = now + Duration::from_secs(16);
        assert!(!privacy.begin(retry));
        assert!(groups.begin(retry));
        groups.invalidate();
        assert!(!groups.begin(retry));
        groups.finish(retry, true);
        assert!(groups.begin(retry));
    }
}
