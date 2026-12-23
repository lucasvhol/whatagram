//! System notes in a chat ("Ana added Bruno", "Ana changed the group name"),
//! from live group events and from the stubs in the phone's history.
//!
//! People are written as `@number` mentions: the app shows the name it has
//! for them now, not the one known when the note was stored.
// SPDX-License-Identifier: GPL-3.0-or-later

use whatsapp_rust::wacore::stanza::groups::GroupNotificationAction as Action;
use whatsapp_rust::waproto::whatsapp::web_message_info::StubType;

/// Notes made here (not by the phone) have ids starting with this: the phone
/// doesn't know them, so older messages can't be asked for from one.
pub const LOCAL_ID: &str = "NOTICE-";

/// Names more people than this are only counted.
const MAX_NAMED: usize = 4;

/// Who did it and to whom, as canonical JIDs; `me` is ours.
struct People<'a> {
    actor: Option<&'a str>,
    me: &'a str,
}

impl People<'_> {
    fn name(&self, jid: &str) -> String {
        if jid == self.me {
            return "you".into();
        }
        format!("@{}", jid.split(['@', ':']).next().unwrap_or_default())
    }

    /// "Ana, Bruno and you".
    fn list(&self, jids: &[String]) -> String {
        if jids.len() > MAX_NAMED {
            return format!("{} people", jids.len());
        }
        let names: Vec<_> = jids.iter().map(|jid| self.name(jid)).collect();
        match names.split_last() {
            Some((last, [])) => last.clone(),
            Some((last, rest)) => format!("{} and {last}", rest.join(", ")),
            None => String::new(),
        }
    }

    /// "Ana changed …", or `passive` when nobody is named.
    fn did(&self, active: &str, passive: &str) -> String {
        match self.actor {
            Some(actor) => sentence(&format!("{} {active}", self.name(actor))),
            None => sentence(passive),
        }
    }

    /// Only the actor themselves: joining or leaving on their own.
    fn alone(&self, jids: &[String]) -> bool {
        matches!(jids, [one] if self.actor.is_none_or(|actor| actor == one))
    }

    fn added(&self, jids: &[String]) -> Option<String> {
        if jids.is_empty() {
            return None;
        }
        let who = self.list(jids);
        Some(if self.alone(jids) {
            sentence(&format!("{who} joined"))
        } else {
            self.did(&format!("added {who}"), &format!("{who} joined"))
        })
    }

    fn removed(&self, jids: &[String]) -> Option<String> {
        if jids.is_empty() {
            return None;
        }
        let who = self.list(jids);
        Some(if self.alone(jids) {
            sentence(&format!("{who} left"))
        } else {
            self.did(&format!("removed {who}"), &format!("{who} left"))
        })
    }

    fn admins(&self, jids: &[String], now: bool) -> Option<String> {
        if jids.is_empty() {
            return None;
        }
        let one = jids.len() == 1;
        let verb = if one && jids[0] != self.me { "is" } else { "are" };
        let role = if one { "an admin" } else { "admins" };
        let state = if now { "now" } else { "no longer" };
        Some(sentence(&format!("{} {verb} {state} {role}", self.list(jids))))
    }

    fn disappearing(&self, secs: u32) -> String {
        if secs == 0 {
            return self.did("turned off disappearing messages", "disappearing messages were turned off");
        }
        let time = match secs {
            86_400 => "24 hours".to_owned(),
            s if s.is_multiple_of(86_400) => format!("{} days", s / 86_400),
            s => format!("{} hours", s.div_ceil(3600)),
        };
        self.did(
            &format!("set new messages to disappear after {time}"),
            &format!("new messages now disappear after {time}"),
        )
    }

    fn info_locked(&self, on: bool) -> String {
        let who = if on { "only admins" } else { "all members" };
        self.did(&format!("allowed {who} to edit this group's info"), &format!("{who} can now edit this group's info"))
    }

    fn announce(&self, on: bool) -> String {
        let who = if on { "only admins" } else { "all members" };
        self.did(&format!("allowed {who} to send messages"), &format!("{who} can now send messages"))
    }

    fn approval(&self, on: bool) -> String {
        let state = if on { "on" } else { "off" };
        self.did(&format!("turned {state} admin approval to join"), &format!("admin approval to join was turned {state}"))
    }

    fn add_mode(&self, admins_only: bool) -> String {
        let who = if admins_only { "only admins" } else { "all members" };
        self.did(&format!("allowed {who} to add others"), &format!("{who} can now add others"))
    }

    fn renamed(&self, subject: &str) -> String {
        self.did(&format!("changed the group name to “{subject}”"), &format!("the group name is now “{subject}”"))
    }
}

fn sentence(text: &str) -> String {
    let mut chars = text.chars();
    chars.next().map(|first| first.to_uppercase().chain(chars).collect()).unwrap_or_default()
}

/// The note for a live group event; `None` for one WhatsApp shows none for.
/// `targets`: the event's participants as canonical JIDs.
pub fn from_group_action(action: &Action, actor: Option<&str>, targets: &[String], me: &str) -> Option<String> {
    let people = People { actor, me };
    Some(match action {
        Action::Create { .. } => people.did("created the group", "the group was created"),
        Action::Add { .. } => people.added(targets)?,
        Action::Remove { .. } => people.removed(targets)?,
        Action::Promote { .. } => people.admins(targets, true)?,
        Action::Demote { .. } => people.admins(targets, false)?,
        Action::Subject { subject, .. } => people.renamed(subject),
        Action::Description { description, .. } if description.as_deref().is_none_or(str::is_empty) => {
            people.did("removed the group description", "the group description was removed")
        }
        Action::Description { .. } => {
            people.did("changed the group description", "the group description was changed")
        }
        Action::Locked { .. } => people.info_locked(true),
        Action::Unlocked => people.info_locked(false),
        Action::Announce => people.announce(true),
        Action::NotAnnounce => people.announce(false),
        Action::Ephemeral { expiration, .. } => people.disappearing(*expiration),
        Action::MembershipApprovalMode { enabled, .. } => people.approval(*enabled),
        Action::MemberAddMode { mode, .. } => people.add_mode(mode == "admin_add"),
        Action::RevokeInvite => people.did("reset the group's invite link", "the group's invite link was reset"),
        _ => return None,
    })
}

/// The note for a new or removed group photo.
pub fn group_photo(removed: bool, actor: Option<&str>, me: &str) -> String {
    let people = People { actor, me };
    if removed {
        people.did("removed the group photo", "the group photo was removed")
    } else {
        people.did("changed the group photo", "the group photo was changed")
    }
}

/// The note for a stub in the phone's history. `canonical` resolves the JIDs
/// in its parameters.
pub fn from_stub(
    kind: StubType,
    params: &[String],
    actor: Option<&str>,
    me: &str,
    canonical: impl Fn(&str) -> String,
) -> Option<String> {
    use StubType as S;
    let people = People { actor, me };
    let jids = || -> Vec<String> {
        params.iter().filter_map(|p| stub_jid(p)).map(|jid| canonical(&jid)).collect()
    };
    let on = || params.first().is_some_and(|p| p == "on");
    Some(match kind {
        S::GROUP_CREATE => people.did("created the group", "the group was created"),
        S::GROUP_CHANGE_SUBJECT => people.renamed(params.first().filter(|s| !s.is_empty())?),
        S::GROUP_CHANGE_ICON => group_photo(false, actor, me),
        S::GROUP_CHANGE_INVITE_LINK => {
            people.did("reset the group's invite link", "the group's invite link was reset")
        }
        S::GROUP_CHANGE_DESCRIPTION => {
            people.did("changed the group description", "the group description was changed")
        }
        S::GROUP_CHANGE_RESTRICT => people.info_locked(on()),
        S::GROUP_CHANGE_ANNOUNCE => people.announce(on()),
        S::GROUP_PARTICIPANT_ADD => people.added(&jids())?,
        S::GROUP_PARTICIPANT_INVITE | S::GROUP_PARTICIPANT_ADD_REQUEST_JOIN | S::GROUP_PARTICIPANT_LINKED_GROUP_JOIN => {
            let who = jids();
            if who.is_empty() {
                return None;
            }
            sentence(&format!("{} joined", people.list(&who)))
        }
        S::GROUP_PARTICIPANT_REMOVE => people.removed(&jids())?,
        S::GROUP_PARTICIPANT_LEAVE => {
            let who = jids();
            if who.is_empty() {
                return None;
            }
            sentence(&format!("{} left", people.list(&who)))
        }
        S::GROUP_PARTICIPANT_PROMOTE => people.admins(&jids(), true)?,
        S::GROUP_PARTICIPANT_DEMOTE => people.admins(&jids(), false)?,
        S::GROUP_PARTICIPANT_CHANGE_NUMBER | S::INDIVIDUAL_CHANGE_NUMBER => {
            people.did("changed their phone number", "this person changed their phone number")
        }
        S::CHANGE_EPHEMERAL_SETTING => people.disappearing(params.first()?.parse().ok()?),
        S::GROUP_MEMBERSHIP_JOIN_APPROVAL_MODE => people.approval(on()),
        S::GROUP_MEMBER_ADD_MODE => {
            people.add_mode(params.first().is_some_and(|p| p == "admin_add"))
        }
        S::E2E_IDENTITY_CHANGED => "Your security code with this contact changed.".into(),
        S::CALL_MISSED_VOICE | S::CALL_MISSED_GROUP_VOICE => "Missed voice call".into(),
        S::CALL_MISSED_VIDEO | S::CALL_MISSED_GROUP_VIDEO => "Missed video call".into(),
        _ => return None,
    })
}

/// A stub's participant: a JID, or a JSON object with one (newer phones).
fn stub_jid(param: &str) -> Option<String> {
    if !param.starts_with('{') {
        return param.contains('@').then(|| param.to_owned());
    }
    let value: serde_json::Value = serde_json::from_str(param).ok()?;
    ["phoneNumber", "id", "jid", "lid"]
        .iter()
        .find_map(|key| value.get(key)?.as_str().filter(|jid| jid.contains('@')))
        .map(str::to_owned)
}

#[cfg(test)]
mod tests {
    use super::*;

    const ANA: &str = "15550000001@s.whatsapp.net";
    const BRUNO: &str = "15550000002@s.whatsapp.net";
    const ME: &str = "15550009999@s.whatsapp.net";

    fn stub(kind: StubType, params: &[&str], actor: Option<&str>) -> Option<String> {
        let params: Vec<_> = params.iter().map(|p| p.to_string()).collect();
        from_stub(kind, &params, actor, ME, str::to_owned)
    }

    #[test]
    fn names_who_did_what_to_whom() {
        use StubType as S;
        let note = |kind, params: &[&str], actor| stub(kind, params, actor).unwrap();
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[BRUNO], Some(ANA)), "@15550000001 added @15550000002");
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[BRUNO, ME], Some(ANA)), "@15550000001 added @15550000002 and you");
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[BRUNO], Some(ME)), "You added @15550000002");
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[ANA], Some(ANA)), "@15550000001 joined");
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[BRUNO], None), "@15550000002 joined");
        assert_eq!(note(S::GROUP_PARTICIPANT_REMOVE, &[ME], Some(ANA)), "@15550000001 removed you");
        assert_eq!(note(S::GROUP_PARTICIPANT_REMOVE, &[ANA], Some(ANA)), "@15550000001 left");
        assert_eq!(note(S::GROUP_PARTICIPANT_LEAVE, &[ME], Some(ME)), "You left");
        assert_eq!(note(S::GROUP_PARTICIPANT_PROMOTE, &[ME], Some(ANA)), "You are now an admin");
        assert_eq!(note(S::GROUP_PARTICIPANT_DEMOTE, &[ANA], None), "@15550000001 is no longer an admin");
        assert_eq!(note(S::GROUP_PARTICIPANT_PROMOTE, &[ANA, BRUNO], None),
            "@15550000001 and @15550000002 are now admins");
        assert_eq!(note(S::GROUP_PARTICIPANT_ADD, &[ANA, BRUNO, "3@lid", "4@lid", "5@lid"], Some(ME)), "You added 5 people");
        assert_eq!(note(S::GROUP_CHANGE_SUBJECT, &["Trip"], Some(ANA)), "@15550000001 changed the group name to “Trip”");
        assert_eq!(note(S::GROUP_CHANGE_SUBJECT, &["Trip"], None), "The group name is now “Trip”");
        assert_eq!(note(S::GROUP_CHANGE_ANNOUNCE, &["on"], Some(ME)), "You allowed only admins to send messages");
        assert_eq!(note(S::CHANGE_EPHEMERAL_SETTING, &["604800"], Some(ANA)),
            "@15550000001 set new messages to disappear after 7 days");
        assert_eq!(note(S::CHANGE_EPHEMERAL_SETTING, &["0"], None), "Disappearing messages were turned off");
        assert_eq!(note(S::CALL_MISSED_VIDEO, &[], None), "Missed video call");
    }

    #[test]
    fn reads_json_participants_and_skips_what_it_cannot_say() {
        use StubType as S;
        let json = r#"{"id":"77@lid","phoneNumber":"15550000002@s.whatsapp.net"}"#;
        assert_eq!(stub(S::GROUP_PARTICIPANT_ADD, &[json], Some(ANA)).unwrap(), "@15550000001 added @15550000002");
        assert_eq!(stub(S::GROUP_PARTICIPANT_ADD, &[], Some(ANA)), None);
        assert_eq!(stub(S::GROUP_PARTICIPANT_ADD, &["{broken", "no jid"], Some(ANA)), None);
        assert_eq!(stub(S::CHANGE_EPHEMERAL_SETTING, &["soon"], None), None);
        assert_eq!(stub(S::UNKNOWN, &[], None), None);
        assert_eq!(stub(S::CIPHERTEXT, &[], None), None);
    }

    #[test]
    fn live_events_read_the_same() {
        let targets = [BRUNO.to_owned()];
        assert_eq!(from_group_action(&Action::Announce, Some(ANA), &[], ME).unwrap(),
            "@15550000001 allowed only admins to send messages");
        assert_eq!(from_group_action(&Action::RevokeInvite, None, &targets, ME).unwrap(),
            "The group's invite link was reset");
        assert_eq!(from_group_action(&Action::GrowthUnlocked, Some(ANA), &[], ME), None);
    }
}
