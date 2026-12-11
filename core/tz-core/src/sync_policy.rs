//! Sync schedule constants (SY): every retry interval and bound the
//! identity, business and picture passes use, in one place.
// SPDX-License-Identifier: GPL-3.0-or-later

use std::time::Duration;

/// A LID the library has no phone number for is asked again after these
/// waits, then left alone until the next connection (SY S2).
pub const LID_RETRY_BACKOFF: [Duration; 4] = [
    Duration::from_secs(10),
    Duration::from_secs(30),
    Duration::from_secs(120),
    Duration::from_secs(300),
];

/// Unresolved LIDs remembered for retries; the oldest is dropped past this.
pub const LID_UNRESOLVED_CAP: usize = 1000;

/// Lookups a scheduled tick may start at once.
pub const LID_LOOKUPS_PER_TICK: usize = 50;
