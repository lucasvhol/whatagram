//! Reconciles the terminal outcomes shown in existing one-to-one call rows.
// SPDX-License-Identifier: GPL-3.0-or-later

use whatsapp_rust::Jid;
use whatsapp_rust::waproto::whatsapp::{CallLogRecord, call_log_record::CallResult};

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(i64)]
pub(crate) enum Outcome {
    Cancelled = 1,
    Missed = 2,
    Declined = 3,
    DeclinedElsewhere = 4,
    AnsweredElsewhere = 5,
    Connected = 6,
}

impl Outcome {
    pub(crate) fn from_record(record: &CallLogRecord) -> Option<Self> {
        Some(match record.call_result? {
            CallResult::CONNECTED => Self::Connected,
            CallResult::ACCEPTEDELSEWHERE => Self::AnsweredElsewhere,
            CallResult::REJECTED => Self::Declined,
            CallResult::MISSED => Self::Missed,
            CallResult::CANCELLED | CallResult::UNAVAILABLE | CallResult::FAILED | CallResult::ABANDONED => Self::Cancelled,
            _ => return None,
        })
    }

    pub(crate) fn label(self, outgoing: bool, video: bool) -> String {
        let what = if video { "video call" } else { "voice call" };
        match self {
            Self::Missed => format!("Missed {what}"),
            Self::Declined => format!("Declined {what}"),
            Self::DeclinedElsewhere => format!("Declined {what} on another device"),
            Self::AnsweredElsewhere => format!("Answered {what} on another device"),
            _ if outgoing => format!("Outgoing {what}"),
            _ => format!("Incoming {what}"),
        }
    }
}

pub(crate) fn direct_peer(
    record: &CallLogRecord, creator: Option<&Jid>, outgoing: bool, is_me: impl Fn(&Jid) -> bool,
) -> Option<Jid> {
    use whatsapp_rust::wacore_binary::Server;
    let is_user = |jid: &Jid| !jid.user.is_empty() && matches!(jid.server, Server::Pn | Server::Lid);

    if record.group_jid.is_some() || record.is_call_link == Some(true) { return None; }
    if !outgoing {
        return creator.filter(|jid| is_user(jid) && !is_me(jid)).cloned();
    }
    let mut peers = record.participants.iter().filter_map(|participant| participant.user_jid.as_deref()?.parse::<Jid>().ok())
        .filter(|jid| is_user(jid) && !is_me(jid)).map(|jid| jid.to_non_ad());
    let peer = peers.next()?;
    peers.all(|candidate| candidate == peer).then_some(peer)
}

/// Keep the typed direct call fields needed by the archive projector. The
/// SDK's raw record may also contain call-link or guest data.
pub(crate) fn for_history(mut record: CallLogRecord) -> Option<CallLogRecord> {
    if record.group_jid.is_some() || record.is_call_link == Some(true) || Outcome::from_record(&record).is_none() {
        return None;
    }
    record.call_link_token = None;
    record.scheduled_call_id = None;
    for participant in &mut record.participants { participant.guest_info = Default::default(); }
    Some(record)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn call_history_uses_terminal_typed_state_and_never_invents_direction() {
        let mut record = CallLogRecord::default();
        let peer: Jid = "15550000002@s.whatsapp.net".parse().unwrap();
        record.call_result = Some(CallResult::ONGOING);
        assert_eq!(Outcome::from_record(&record), None);
        record.call_result = Some(CallResult::ACCEPTEDELSEWHERE);
        record.is_incoming = Some(false);
        assert_eq!(Outcome::from_record(&record), Some(Outcome::AnsweredElsewhere));
        assert_eq!(direct_peer(&record, Some(&peer), false, |_| false), Some(peer.clone()));
        assert_eq!(direct_peer(&record, None, false, |_| false), None);
        record.group_jid = Some("120@g.us".into());
        assert_eq!(direct_peer(&record, Some(&peer), false, |_| false), None);
        assert!(for_history(record).is_none());
    }
}
