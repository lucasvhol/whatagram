//! Interprets only the send outcomes the pinned SDK makes available.
// SPDX-License-Identifier: GPL-3.0-or-later

use whatsapp_rust::{SendError, client::ClientError, request::IqError};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub(crate) enum Failure {
    Disconnected,
    Retry { code: Option<u16>, backoff_secs: u32 },
    Rejected(Option<u16>),
}

impl Failure {
    pub(crate) fn nack(code: &str) -> Self {
        match code.parse::<u16>().ok() {
            Some(code) => Self::server(code, 0),
            None => Self::Rejected(None),
        }
    }

    fn server(code: u16, backoff_secs: u32) -> Self {
        if matches!(code, 408 | 429 | 500..=599) {
            Self::Retry { code: Some(code), backoff_secs }
        } else if code == 421 {
            // A group send addressed with a stale member list: the library
            // rolls its group state back on this answer, so a later try can pass.
            Self::Retry { code: Some(code), backoff_secs: backoff_secs.max(5) }
        } else {
            Self::Rejected(Some(code))
        }
    }

    fn iq(error: &IqError) -> Self {
        match error {
            IqError::ServerError { code, backoff, .. } => Self::server(*code, backoff.unwrap_or_default()),
            IqError::NotConnected | IqError::Disconnected(_) => Self::Disconnected,
            _ => Self::Retry { code: None, backoff_secs: 0 },
        }
    }

    pub(crate) fn send(error: &SendError) -> Self {
        match error {
            SendError::MessageRef(_) | SendError::InvalidSecret(_) | SendError::InvalidRequest(_)
            | SendError::StatusRecipients(_) => Self::Rejected(None),
            SendError::NotLoggedIn | SendError::Client(ClientError::NotConnected | ClientError::NotLoggedIn
                | ClientError::StaleConnectionGeneration) => Self::Disconnected,
            SendError::Iq(error) | SendError::Client(ClientError::Iq(error)) => Self::iq(error),
            _ => Self::Retry { code: None, backoff_secs: 0 },
        }
    }

    pub(crate) fn user_message(self) -> String {
        match self {
            Self::Rejected(Some(code)) => format!("WhatsApp rejected the message ({code})."),
            Self::Rejected(None) => "WhatsApp could not accept this message or its recipient.".into(),
            _ => "The message could not be confirmed. You can retry it from the chat.".into(),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn distinguishes_temporary_and_permanent_protocol_outcomes() {
        assert_eq!(Failure::nack("429"), Failure::Retry { code: Some(429), backoff_secs: 0 });
        assert_eq!(Failure::nack("479"), Failure::Rejected(Some(479)));
        assert_eq!(Failure::nack("421"), Failure::Retry { code: Some(421), backoff_secs: 5 });
        assert_eq!(Failure::nack("unknown"), Failure::Rejected(None));
        assert_eq!(Failure::send(&SendError::NotLoggedIn), Failure::Disconnected);
        assert_eq!(Failure::send(&SendError::InvalidRequest("synthetic".into())), Failure::Rejected(None));
    }
}
