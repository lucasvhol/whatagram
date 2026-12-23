//! Whatagram core. The UI never sees protocol types; it reads flat rows from the
//! store and sends commands. See docs/architecture.md.
// SPDX-License-Identifier: GPL-3.0-or-later

pub mod account;
pub mod arriving;
pub mod calls;
pub mod video;
pub mod actions;
pub mod content;
mod call_history;
mod deep_history;
mod notices;
mod full_history;
mod history;
mod inbox;
pub mod keystore;
pub mod media;
mod outgoing;
mod privacy;
mod refresh;
mod session;
mod sync_policy;
pub(crate) mod transport;
pub mod store;

pub use whatsapp_rust;
