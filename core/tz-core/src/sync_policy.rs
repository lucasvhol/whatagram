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

/// The phone's contact-resync requests are coalesced into one per window (SY S4).
pub const CONTACT_SYNC_WINDOW: Duration = Duration::from_secs(30);

/// Business passes run at most this often, except for chats first seen
/// this run (SY S5).
pub const BUSINESS_PASS_THROTTLE: Duration = Duration::from_secs(60);
/// A failed or partly unanswered business pass is retried after this,
/// doubling per failure up to `BUSINESS_RETRY_MAX`.
pub const BUSINESS_RETRY_BASE: Duration = Duration::from_secs(30);
pub const BUSINESS_RETRY_MAX: Duration = Duration::from_secs(600);

/// A failed picture lookup is asked again after these waits (the last one
/// repeats), or after the server's own backoff when it is longer (SY S6).
pub const PICTURE_RETRY_BACKOFF: [Duration; 4] = [
    Duration::from_secs(30),
    Duration::from_secs(120),
    Duration::from_secs(600),
    Duration::from_secs(3600),
];

/// Communities (SY S7): how long a good list is fresh when the Communities
/// UI opens, and the waits after a failed `list_participating`.
pub const COMMUNITIES_FRESHNESS: Duration = Duration::from_secs(10 * 60);
pub const COMMUNITIES_RETRY_BACKOFF: [Duration; 4] = [
    Duration::from_secs(10),
    Duration::from_secs(30),
    Duration::from_secs(120),
    Duration::from_secs(300),
];

/// Followed channels (SY S7 audit): listed on connect and after a
/// follow; a failed list retries on the same backoff as communities.
pub const CHANNELS_FRESHNESS: Duration = Duration::from_secs(6 * 3600);
pub const CHANNELS_RETRY_BACKOFF: [Duration; 4] = COMMUNITIES_RETRY_BACKOFF;
