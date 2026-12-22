//! Optional room listings, section 11. Only signed, verified events reach
//! the table. Its clock is injected so expiry and replay use the same time.
use crate::{
    Code, Config, Error, check_app,
    crypto::hash,
    nostr::{Bus, now_ms},
    random,
};
use serde::Serialize;
use serde_json::Value;
use std::{
    collections::BTreeMap,
    sync::{Arc, Mutex},
    time::Duration,
};
use tokio::{
    sync::watch,
    time::{Instant, sleep, sleep_until, timeout},
};

const LIFE_MS: u64 = 75_000;
const CAP: usize = 256;
const ANNOUNCE: Duration = Duration::from_secs(30);
const QUIET: Duration = Duration::from_secs(10);

/// Public room details. Listing reveals the code even for a password room.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Listing {
    pub name: String,
    pub players: u8,
    pub max: u8,
    /// Defaults to the presence of a room password.
    pub password: Option<bool>,
    /// Leading zero bits to mine (1..=40, default 18).
    pub pow: u8,
}

fn valid_name(name: &str) -> bool {
    name.chars().count() <= 32 && !name.chars().any(char::is_control)
}

impl Listing {
    pub fn new(max: u8) -> Self {
        Self {
            name: String::new(),
            players: 1,
            max,
            password: None,
            pow: 18,
        }
    }

    pub(crate) fn validate(&self) -> Result<(), Error> {
        if !valid_name(&self.name) {
            return Err(Error::Invalid("invalid listing name"));
        }
        if self.max == 0 || self.players > self.max {
            return Err(Error::Invalid("invalid player count or capacity"));
        }
        if !(1..=40).contains(&self.pow) {
            return Err(Error::Invalid("pow must be 1 to 40"));
        }
        Ok(())
    }
}

/// A discovery hint, not a guarantee that a room is still available.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Room {
    pub code: Code,
    pub name: String,
    pub players: u8,
    pub max: u8,
    pub password: bool,
    /// Actual number of leading zero bits, not the event's claimed target.
    pub pow: u16,
    pub seen: u64,
    pub pubkey: String,
}

fn topic(app: &str) -> String {
    hash(&[b"atyha/1 directory", app.as_bytes()])
}

enum Entry {
    Room(Code, String, u8, u8, bool),
    Gone(Code),
    List,
}

impl Entry {
    fn encode(&self) -> String {
        #[derive(Serialize)]
        struct Announcement<'a> {
            v: u8,
            t: &'a str,
            code: &'a str,
            name: &'a str,
            n: u8,
            max: u8,
            pw: bool,
        }
        match self {
            Self::List => r#"{"v":1,"t":"ls"}"#.into(),
            Self::Gone(code) => format!(r#"{{"v":1,"t":"gone","code":"{}"}}"#, code.as_str()),
            Self::Room(code, name, n, max, pw) => serde_json::to_string(&Announcement {
                v: 1,
                t: "room",
                code: code.as_str(),
                name,
                n: *n,
                max: *max,
                pw: *pw,
            })
            .expect("JSON room announcement"),
        }
    }

    fn parse(content: &str) -> Option<Self> {
        let v: Value = serde_json::from_str(content).ok()?;
        if v["v"].as_f64() != Some(1.) {
            return None;
        }
        let kind = v["t"].as_str()?;
        if kind == "ls" {
            return Some(Self::List);
        }
        let code = Code::canonical(v["code"].as_str()?)?;
        if kind == "gone" {
            return Some(Self::Gone(code));
        }
        let number = |key: &str| {
            let n = v[key].as_f64()?;
            (n.fract() == 0. && (0.0..=255.).contains(&n)).then_some(n as u8)
        };
        let name = v["name"].as_str()?;
        let n = number("n")?;
        let max = number("max")?;
        if kind != "room" || n > max || max == 0 || !valid_name(name) {
            return None;
        }
        Some(Self::Room(code, name.into(), n, max, v["pw"].as_bool()?))
    }
}

struct Tombstone {
    created: i64,
    seen: u64,
}

struct Table {
    entries: BTreeMap<Code, Room>,
    tombstones: BTreeMap<(Code, String), Tombstone>,
    now: u64,
    min_pow: u8,
}

impl Table {
    fn new(min_pow: u8) -> Self {
        Self {
            entries: BTreeMap::new(),
            tombstones: BTreeMap::new(),
            now: 0,
            min_pow,
        }
    }

    fn expire(&mut self, at: u64) {
        self.now = self.now.max(at);
        self.entries.retain(|_, r| self.now - r.seen < LIFE_MS);
        self.tombstones.retain(|_, t| self.now - t.seen < LIFE_MS);
    }

    fn apply(&mut self, at: u64, created: i64, key: String, pow: u16, text: &str) {
        self.expire(at);
        if created.abs_diff((self.now / 1000) as i64) > 60 || pow < u16::from(self.min_pow) {
            return;
        }
        let Some(entry) = Entry::parse(text) else {
            return;
        };
        match entry {
            Entry::List => {}
            Entry::Gone(code) => {
                if self.entries.get(&code).is_some_and(|old| old.pubkey == key) {
                    self.entries.remove(&code);
                }
                let id = (code, key);
                if let Some(t) = self.tombstones.get_mut(&id) {
                    t.created = t.created.max(created);
                    t.seen = self.now;
                    return;
                }
                if self.tombstones.len() >= CAP {
                    // BTreeMap order gives the specified code/pubkey tie-break.
                    let oldest = self
                        .tombstones
                        .iter()
                        .min_by_key(|(_, t)| t.seen)
                        .unwrap()
                        .0
                        .clone();
                    self.tombstones.remove(&oldest);
                }
                self.tombstones.insert(
                    id,
                    Tombstone {
                        created,
                        seen: self.now,
                    },
                );
            }
            Entry::Room(code, name, players, max, password) => {
                if self
                    .tombstones
                    .get(&(code, key.clone()))
                    .is_some_and(|t| created <= t.created)
                {
                    return;
                }
                if let Some(old) = self.entries.get(&code) {
                    if old.pubkey != key {
                        return;
                    }
                } else {
                    if self.entries.values().filter(|r| r.pubkey == key).count() >= 4 {
                        return;
                    }
                    if self.entries.len() >= CAP {
                        let weakest = self
                            .entries
                            .values()
                            .min_by_key(|r| (r.pow, r.seen, r.code))
                            .unwrap();
                        if pow <= weakest.pow {
                            return;
                        }
                        let evict = weakest.code;
                        self.entries.remove(&evict);
                    }
                }
                self.entries.insert(
                    code,
                    Room {
                        code,
                        name,
                        players,
                        max,
                        password,
                        pow,
                        seen: self.now,
                        pubkey: key,
                    },
                );
            }
        }
    }
}

/// A live directory updated in the background. Drop it to unsubscribe.
pub struct Directory {
    table: Arc<Mutex<Table>>,
    task: tokio::task::JoinHandle<()>,
}

impl Drop for Directory {
    fn drop(&mut self) {
        self.task.abort();
    }
}

impl Directory {
    /// Listen for rooms of this app. The recommended minimum is 16 bits.
    pub async fn open(config: &Config, min_pow: u8) -> Result<Self, Error> {
        check_app(&config.app)?;
        if !(1..=40).contains(&min_pow) {
            return Err(Error::Invalid("min_pow must be 1 to 40"));
        }
        let cancel = config.cancel.clone();
        let mut bus = tokio::select! {
            _ = cancel.cancelled() => return Err(Error::Cancelled),
            b = Bus::open(topic(&config.app), &config.relays) => b?,
        };
        let table = Arc::new(Mutex::new(Table::new(min_pow)));
        let state = table.clone();
        bus.send(&Entry::List.encode())?;
        let task = tokio::spawn(async move {
            let mut next = Instant::now() + Duration::from_secs(20);
            loop {
                tokio::select! {
                    _ = cancel.cancelled() => break,
                    _ = sleep_until(next) => {
                        if bus.send(&Entry::List.encode()).is_err() { break; }
                        next = Instant::now() + Duration::from_secs(20);
                    }
                    msg = bus.recv() => {
                        let Ok((event, pow)) = msg else { break };
                        state.lock().unwrap().apply(
                            now_ms(), event.created_at, event.pubkey, pow, &event.content
                        );
                    }
                }
            }
        });
        Ok(Self { table, task })
    }

    /// Return a snapshot sorted by canonical code, expiring stale entries first.
    pub fn rooms(&self) -> Vec<Room> {
        let mut table = self.table.lock().unwrap();
        table.expire(now_ms());
        table.entries.values().cloned().collect()
    }
}

/// What the host asks of its announcer. A watch channel keeps only the last
/// value, so `round` tells a new listing from the one it replaced.
#[derive(Clone, Default)]
pub(crate) struct Listed {
    /// The last listing, kept while the room is not listed.
    pub listing: Option<Listing>,
    pub on: bool,
    round: u64,
}

impl Listed {
    pub fn start(&mut self, listing: Listing) {
        self.listing = Some(listing);
        self.on = true;
        self.round += 1;
    }

    fn is(&self, round: u64) -> bool {
        self.on && self.round == round
    }
}

/// Serve one listing after another. A new one waits for the `gone` of the
/// last: a lister ignores a new key while it still holds the old entry. The
/// host owns the sole watch sender, so closing it also cancels pending work.
pub(crate) async fn announce(
    app: String,
    relays: Vec<String>,
    code: Code,
    password: bool,
    mut updates: watch::Receiver<Listed>,
) {
    loop {
        let round = match updates.wait_for(|l| l.on).await {
            Ok(listed) => listed.round,
            Err(_) => return,
        };
        announce_round(&app, &relays, code, password, &mut updates, round).await;
        // After losing every relay, stay quiet until this listing ends.
        if updates.wait_for(|l| !l.is(round)).await.is_err() {
            return;
        }
    }
}

/// One listing: a directory subscription with its own key, opened after the
/// room and ended by a `gone` when the room is unlisted or closes.
async fn announce_round(
    app: &str,
    relays: &[String],
    code: Code,
    password: bool,
    updates: &mut watch::Receiver<Listed>,
    round: u64,
) {
    let mut bus = loop {
        if updates.has_changed().is_err() || !updates.borrow_and_update().is(round) {
            return;
        }
        let connected = tokio::select! {
            change = updates.changed() => if change.is_err() { return; } else { continue; },
            b = Bus::open(topic(app), relays) => b,
        };
        if let Ok(b) = connected {
            break b;
        }
        tokio::select! {
            change = updates.changed() => if change.is_err() { return; },
            _ = sleep(Duration::from_secs(2)) => {}
        }
    };
    let mut pow = 0;
    let mut last = None;
    let mut due = Instant::now();
    loop {
        tokio::select! {
            changed = updates.changed() => if changed.is_err() { break; },
            _ = sleep_until(due) => {},
            msg = bus.recv() => {
                let Ok((event, _)) = msg else { return };
                if matches!(Entry::parse(&event.content), Some(Entry::List))
                    && last.is_none_or(|t: Instant| t.elapsed() >= QUIET)
                {
                    let ms = u16::from_le_bytes(random().unwrap_or([0; 2])) as u64 % 2001;
                    due = due.min(Instant::now() + Duration::from_millis(ms));
                }
                continue;
            }
        }
        let listing = {
            let listed = updates.borrow_and_update();
            match &listed.listing {
                Some(listing) if listed.is(round) => listing.clone(),
                _ => break,
            }
        };
        pow = listing.pow;
        let content = Entry::Room(
            code,
            listing.name.clone(),
            listing.players,
            listing.max,
            listing.password.unwrap_or(password),
        )
        .encode();
        tokio::select! {
            changed = updates.changed() => {
                if changed.is_err() { break; }
                due = Instant::now();
            },
            result = bus.proof(content, pow) => {
                if let Ok(frame) = result {
                    if bus.broadcast(frame).is_err() { return; }
                    last = Some(Instant::now());
                }
                due = Instant::now() + ANNOUNCE;
            }
        }
    }
    if last.is_some() {
        let gone = bus.proof(Entry::Gone(code).encode(), pow);
        if let Ok(Ok(frame)) = timeout(QUIET, gone).await {
            let _ = bus.broadcast(frame);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn shared_vectors() {
        let d: Value = serde_json::from_str(include_str!("../../vectors/atyha-v1.json")).unwrap();
        let v = &d["directory"];
        assert_eq!(topic(v["app"].as_str().unwrap()), v["dirtopic"]);
        for s in v["messages"].as_array().unwrap() {
            assert_eq!(Entry::parse(s.as_str().unwrap()).unwrap().encode(), *s);
        }
        for case in v["parse"].as_array().unwrap() {
            assert_eq!(
                Entry::parse(case["text"].as_str().unwrap()).is_some(),
                case["valid"],
                "{}",
                case["note"]
            );
        }
        for (list, valid) in [("listing_valid", true), ("listing_invalid", false)] {
            for case in v[list].as_array().unwrap() {
                let result = (|| {
                    let entry = Listing {
                        name: case["name"].as_str()?.into(),
                        max: case["max"].as_u64()?.try_into().ok()?,
                        players: case["players"].as_u64()?.try_into().ok()?,
                        pow: case["pow"].as_u64()?.try_into().ok()?,
                        password: None,
                    };
                    entry.validate().ok()
                })();
                assert_eq!(result.is_some(), valid, "{case}");
            }
        }
        for scenario in v["scenarios"].as_array().unwrap() {
            let mut table = Table::new(scenario["min_pow"].as_u64().unwrap() as u8);
            let mut events = scenario["events"].as_array().unwrap().iter().peekable();
            for check in scenario["checks"].as_array().unwrap() {
                let now = check["at"].as_u64().unwrap();
                while let Some(e) = events.next_if(|e| e["at"].as_u64().unwrap() <= now) {
                    let at = e["at"].as_u64().unwrap();
                    table.apply(
                        at,
                        (at / 1000) as i64 + e["offset"].as_i64().unwrap(),
                        e["pubkey"].as_str().unwrap().into(),
                        e["pow"].as_u64().unwrap() as u16,
                        e["text"].as_str().unwrap(),
                    );
                }
                table.expire(now);
                if let Some(count) = check["count"].as_u64() {
                    assert_eq!(table.entries.len() as u64, count);
                    for (name, want) in [("has", true), ("missing", false)] {
                        if let Some(codes) = check[name].as_array() {
                            for id in codes {
                                let code = id.as_str().unwrap().parse::<Code>().unwrap();
                                assert_eq!(
                                    table.entries.contains_key(&code),
                                    want,
                                    "{name}: {code}"
                                );
                            }
                        }
                    }
                }
                let Some(expected) = check["rooms"].as_array() else {
                    continue;
                };
                assert_eq!(
                    table.entries.len(),
                    expected.len(),
                    "{} at {now}",
                    scenario["name"]
                );
                for (room, r) in table.entries.values().zip(expected) {
                    assert_eq!(room.code.as_str(), r["code"]);
                    if let Some(name) = r.get("name") {
                        assert_eq!(room.name, *name);
                    }
                    assert_eq!(
                        json!([room.players, room.max, room.password, room.pow]),
                        json!([r["players"], r["max"], r["password"], r["pow"]])
                    );
                }
            }
        }
    }
}
