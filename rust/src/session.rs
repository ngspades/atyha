//! Section 7. One owner of each attempt; retries always reuse cached bytes.
use crate::{
    Code, Config, Error, IceServer, Listing, Meta,
    crypto::{Id, Keys, Role, Sealed, Share},
    directory::{Listed, announce},
    nostr::Bus,
    random,
    wire::{self, Body, Message, parse_payload},
};
use futures_util::{StreamExt, stream::FuturesUnordered};
use serde_json::json;
use std::{
    collections::{HashMap, VecDeque},
    time::Duration,
};
use tokio::{
    sync::watch,
    task::JoinHandle,
    time::{Instant, sleep_until, timeout},
};

const RETRY: Duration = Duration::from_secs(2);
const DEADLINE: Duration = Duration::from_secs(25);
const GRACE: Duration = Duration::from_secs(4);
const KEEP: Duration = Duration::from_secs(60);

/// An authenticated, complete WebRTC offer received by the host.
pub struct Offer {
    pub sdp: String,
    pub meta: Option<Meta>,
    pub joiner: [u8; 16],
}
/// Only one of these can be sent for a given request.
pub enum Reply {
    Answer(String),
    Reject(String),
}
/// Host settings received after authentication. If `ice` is empty use
/// your own servers. Gather candidates for at most five seconds.
pub struct Challenge {
    pub ice: Vec<IceServer>,
    pub meta: Option<Meta>,
}
/// Install `sdp` as the remote description on the offering connection.
pub struct Joined {
    pub sdp: String,
    pub host_meta: Option<Meta>,
}

/// A subscribed room. Drop it to end signalling, or use [`Host::close`]
/// to wait for the optional signed `gone` publication.
pub struct Host {
    code: Code,
    updates: watch::Sender<Listed>,
    task: JoinHandle<Result<(), Error>>,
}

impl Host {
    pub fn code(&self) -> Code {
        self.code
    }

    /// Whether the room is listed in the directory now.
    pub fn is_listed(&self) -> bool {
        !self.is_closed() && self.updates.borrow().on
    }

    /// List the open room (section 11.4), whether it was listed before or
    /// not. `None` repeats the last listing, with the changes made by
    /// [`Host::set_listing`] since; it does nothing if already listed.
    /// Every listing uses a new directory subscription and key.
    ///
    /// Fails if a value is out of range, if there is nothing to repeat, if
    /// the room is closed, or if it is already listed and `listing` is
    /// `Some`: use [`Host::set_listing`], or [`Host::unlist`] first.
    pub fn list(&self, listing: Option<Listing>) -> Result<(), Error> {
        self.change(|listed| {
            if listed.on {
                return match listing {
                    Some(_) => Err(Error::Invalid(
                        "listed already: use set_listing, or unlist first",
                    )),
                    None => Ok(false),
                };
            }
            let listing = listing
                .or_else(|| listed.listing.clone())
                .ok_or(Error::Invalid("nothing to list: pass a listing"))?;
            listing.validate()?;
            listed.start(listing);
            Ok(true)
        })
    }

    /// Stop listing the room and keep it open: joining by code still works.
    /// Publishes a signed `gone` in the background (best effort) and closes
    /// the directory subscription. Does nothing if the room is not listed.
    pub fn unlist(&self) {
        self.updates
            .send_if_modified(|listed| std::mem::take(&mut listed.on));
    }

    /// Start the first listing, or update just the name and player counts.
    /// Password indication and proof target stay as they were listed. After
    /// [`Host::unlist`] nothing is published: the change is kept for the
    /// next `list(None)`. Fails if a value is out of range.
    pub fn set_listing(&self, mut listing: Listing) -> Result<(), Error> {
        self.change(|listed| {
            listing.validate()?;
            let Some(previous) = &mut listed.listing else {
                listed.start(listing);
                return Ok(true);
            };
            listing.pow = previous.pow;
            listing.password = previous.password;
            if *previous == listing {
                return Ok(false);
            }
            *previous = listing;
            Ok(true)
        })
    }

    /// Apply `edit` in one step; it returns whether it changed anything.
    fn change(&self, edit: impl FnOnce(&mut Listed) -> Result<bool, Error>) -> Result<(), Error> {
        if self.is_closed() {
            return Err(Error::Cancelled);
        }
        let mut result = Ok(());
        self.updates.send_if_modified(|listed| {
            edit(listed).unwrap_or_else(|e| {
                result = Err(e);
                false
            })
        });
        result
    }

    pub fn is_closed(&self) -> bool {
        self.task.is_finished() || self.updates.is_closed()
    }

    pub async fn close(self) -> Result<(), Error> {
        drop(self.updates);
        self.task.await.map_err(|_| Error::Cancelled)?
    }
}

/// Generate a fresh room code, subscribe and handle offers concurrently.
/// The room is reachable when the first relay confirms the subscription.
/// A repeated offer never calls `answer` twice.
pub async fn host<F, Fut>(mut config: Config, answer: F) -> Result<Host, Error>
where
    F: Fn(Offer) -> Fut + Send + 'static,
    Fut: Future<Output = Reply> + Send + 'static,
{
    config.validate()?;
    if let Some(listing) = &config.listed {
        listing.validate()?;
    }
    if config.hello_budget == 0 {
        return Err(Error::Invalid("hello_budget must be positive"));
    }
    let code = Code::generate()?;
    let id = random()?;
    let bus = tokio::select! {
        _ = config.cancel.cancelled() => return Err(Error::Cancelled),
        b = Bus::open(code.topic(&config.app)?, &config.relays) => b?,
    };

    let mut listed = Listed::default();
    if let Some(listing) = config.listed.take() {
        listed.start(listing);
    }
    let (updates, mut changes) = watch::channel(listed);
    let task = tokio::spawn(async move {
        // The second sender lives only as long as the room's signalling.
        // Closing, cancelling, and losing every relay all stop its listing.
        let (active, rx) = watch::channel(changes.borrow_and_update().clone());
        let announcer = tokio::spawn(announce(
            config.app.clone(),
            config.relays.clone(),
            code,
            !config.password.is_empty(),
            rx,
        ));
        let result = tokio::select! {
            _ = config.cancel.cancelled() => Err(Error::Cancelled),
            _ = async {
                while changes.changed().await.is_ok() {
                    active.send_replace(changes.borrow_and_update().clone());
                }
            } => Ok(()),
            result = serve(bus, &config, code, id, answer) => result,
        };
        drop(active);
        drop(changes);
        let _ = announcer.await;
        result
    });
    Ok(Host {
        code,
        updates,
        task,
    })
}

struct Attempt {
    joiner: Id,
    keys: Keys,
    pake: String,
    at: Instant,
    state: State,
}

enum State {
    Awaiting,
    Answering,
    Sent(String),
}

struct Budget {
    limit: usize,
    recent: VecDeque<Instant>,
}

impl Budget {
    fn take(&mut self, now: Instant) -> bool {
        while self
            .recent
            .front()
            .is_some_and(|at| now.duration_since(*at) >= KEEP)
        {
            self.recent.pop_front();
        }
        if self.recent.len() >= self.limit {
            return false;
        }
        self.recent.push_back(now);
        true
    }
}

async fn serve<F, Fut>(
    mut bus: Bus,
    config: &Config,
    code: Code,
    id: Id,
    answer: F,
) -> Result<(), Error>
where
    F: Fn(Offer) -> Fut,
    Fut: Future<Output = Reply>,
{
    let mut attempts: HashMap<Id, Attempt> = HashMap::new();
    let mut budget = Budget {
        limit: config.hello_budget,
        recent: VecDeque::new(),
    };
    let mut pending = FuturesUnordered::new();
    let mut sweep = tokio::time::interval(Duration::from_secs(5));
    let mut greeting = wire::with_meta(json!({}), &config.meta);
    if !config.ice.is_empty() {
        greeting["ice"] = json!(config.ice);
    }
    loop {
        let incoming = tokio::select! {
            _ = sweep.tick() => {
                attempts.retain(|_, a| a.at.elapsed() < KEEP);
                continue;
            }
            Some((sid, started, reply)) = pending.next(), if !pending.is_empty() => {
                let Some(a) = attempts.get_mut(&sid) else { continue };
                // A very late callback cannot reply to a later reuse of this sid.
                if a.at != started || a.at.elapsed() >= KEEP || !matches!(a.state, State::Answering) {
                    continue;
                }
                let (kind, payload) = match reply {
                    Reply::Answer(sdp) => (Sealed::Answer, json!({ "sdp": sdp })),
                    Reply::Reject(reason) => (Sealed::Reject, json!({ "reason": reason })),
                };
                let reply = wire::sealed(sid, id, a.joiner, &a.keys, kind, payload, None);
                bus.send(&reply)?;
                a.state = State::Sent(reply);
                continue;
            }
            r = bus.recv() => r?.0,
        };
        let Some(Message {
            sid,
            from,
            to,
            body,
        }) = Message::parse(&incoming.content)
        else {
            continue;
        };
        if attempts.get(&sid).is_some_and(|a| a.at.elapsed() >= KEEP) {
            attempts.remove(&sid);
        }
        match body {
            Body::Hello(ya) => {
                if let Some(a) = attempts.get(&sid) {
                    if a.joiner == from {
                        bus.send(&a.pake)?;
                    }
                    continue;
                }
                let now = Instant::now();
                if !budget.take(now) {
                    continue;
                }
                let b = Share::new(&config.app, code, &config.password, &sid)?;
                let Some(keys) = b.keys(Role::Host, &sid, ya) else {
                    continue;
                };
                let pake = wire::sealed(
                    sid,
                    id,
                    from,
                    &keys,
                    Sealed::Pake,
                    greeting.clone(),
                    Some(b.public),
                );
                bus.send(&pake)?;
                attempts.insert(
                    sid,
                    Attempt {
                        joiner: from,
                        keys,
                        pake,
                        at: now,
                        state: State::Awaiting,
                    },
                );
            }
            Body::Offer(ct) if to == Some(id) => {
                let Some(a) = attempts.get_mut(&sid) else {
                    continue;
                };
                if a.joiner != from {
                    continue;
                }
                let Some(v) = a
                    .keys
                    .open(Sealed::Offer, &ct)
                    .and_then(|plain| parse_payload(&plain))
                else {
                    continue;
                };
                let Some(sdp) = v["sdp"].as_str() else {
                    continue;
                };
                match &a.state {
                    State::Answering => continue,
                    State::Sent(reply) => {
                        bus.send(reply)?;
                        continue;
                    }
                    State::Awaiting => a.state = State::Answering,
                }
                let future = answer(Offer {
                    sdp: sdp.into(),
                    meta: v["meta"].as_object().cloned(),
                    joiner: from,
                });
                let started = a.at;
                pending.push(async move {
                    let reply = timeout(DEADLINE, future)
                        .await
                        .unwrap_or_else(|_| Reply::Reject("host timed out".into()));
                    (sid, started, reply)
                });
            }
            _ => {}
        }
    }
}

enum Check<T> {
    Ignore,
    BadPassword,
    Accept(T),
}

async fn exchange<T>(
    bus: &mut Bus,
    sid: Id,
    me: Id,
    request: String,
    expiry: Error,
    mut check: impl FnMut(Id, Body) -> Check<T>,
) -> Result<T, Error> {
    bus.send(&request)?;
    let mut resend = Instant::now() + RETRY;
    let mut deadline = Instant::now() + DEADLINE;
    let mut wrong = false;
    loop {
        let event = tokio::select! {
            biased;
            _ = sleep_until(deadline) => return Err(if wrong { Error::WrongPassword } else { expiry }),
            _ = sleep_until(resend) => {
                bus.send(&request)?;
                resend = Instant::now() + RETRY;
                continue;
            }
            msg = bus.recv() => msg?.0,
        };
        let Some(m) = Message::parse(&event.content) else {
            continue;
        };
        if m.sid != sid || m.to != Some(me) {
            continue;
        }
        match check(m.from, m.body) {
            Check::Accept(result) => return Ok(result),
            Check::BadPassword if !wrong => {
                wrong = true;
                deadline = deadline.min(Instant::now() + GRACE);
            }
            _ => {}
        }
    }
}

/// Exchange a room code for a complete SDP answer. The callback supplies
/// a non-trickle SDP offer after authentication. Drop the future to cancel
/// silently, or cancel `config.cancel` to receive [`Error::Cancelled`].
pub async fn join<F, Fut>(config: Config, code: &str, make_offer: F) -> Result<Joined, Error>
where
    F: FnOnce(Challenge) -> Fut,
    Fut: Future<Output = Result<String, Error>>,
{
    let (joined, ()) = join_with(config, code, |challenge| async move {
        Ok((make_offer(challenge).await?, ()))
    })
    .await?;
    Ok(joined)
}

// Keep the peer connection local to the attempt and drop it on cancellation.
pub(crate) async fn join_with<F, Fut, P>(
    config: Config,
    code: &str,
    make_offer: F,
) -> Result<(Joined, P), Error>
where
    F: FnOnce(Challenge) -> Fut,
    Fut: Future<Output = Result<(String, P), Error>>,
{
    let code: Code = code.parse()?;
    config.validate()?;
    let attempt = async {
        let sid = random()?;
        let me = random()?;
        let a = Share::new(&config.app, code, &config.password, &sid)?;
        let mut bus = Bus::open(code.topic(&config.app)?, &config.relays).await?;
        let hello = wire::hello(sid, me, a.public);
        let (host, keys, challenge) =
            exchange(&mut bus, sid, me, hello, Error::NoRoom, |from, body| {
                let Body::Pake(yb, ct) = body else {
                    return Check::Ignore;
                };
                let Some(keys) = a.keys(Role::Joiner, &sid, yb) else {
                    return Check::Ignore;
                };
                let Some(plain) = keys.open(Sealed::Pake, &ct) else {
                    return Check::BadPassword;
                };
                let Some(v) = parse_payload(&plain) else {
                    return Check::Ignore;
                };
                let Some(ice) = wire::ice(&v) else {
                    return Check::Ignore;
                };
                let challenge = Challenge {
                    ice,
                    meta: v["meta"].as_object().cloned(),
                };
                Check::Accept((from, keys, challenge))
            })
            .await?;
        let host_meta = challenge.meta.clone();
        let (sdp, extra) = timeout(DEADLINE, make_offer(challenge))
            .await
            .map_err(|_| Error::NoAnswer)??;
        let payload = wire::with_meta(json!({"sdp":sdp}), &config.meta);
        let offer = wire::sealed(sid, me, host, &keys, Sealed::Offer, payload, None);
        let sdp = exchange(&mut bus, sid, me, offer, Error::NoAnswer, |from, body| {
            if from != host {
                return Check::Ignore;
            }
            let (kind, ct, field) = match body {
                Body::Answer(ct) => (Sealed::Answer, ct, "sdp"),
                Body::Reject(ct) => (Sealed::Reject, ct, "reason"),
                _ => return Check::Ignore,
            };
            let Some(payload) = keys.open(kind, &ct).and_then(|p| parse_payload(&p)) else {
                return Check::Ignore;
            };
            let Some(v) = payload[field].as_str() else {
                return Check::Ignore;
            };
            Check::Accept(if kind == Sealed::Answer {
                Ok(v.to_owned())
            } else {
                Err(Error::Rejected(v.into()))
            })
        })
        .await??;
        Ok((Joined { sdp, host_meta }, extra))
    };
    tokio::select! {
        biased;
        _ = config.cancel.cancelled() => Err(Error::Cancelled),
        result = attempt => result,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn rolling_budget() {
        let start = Instant::now();
        let mut budget = Budget {
            limit: 2,
            recent: VecDeque::new(),
        };
        assert!(budget.take(start));
        assert!(budget.take(start + RETRY));
        assert!(!budget.take(start + KEEP - RETRY));
        assert!(budget.take(start + KEEP));
        assert!(!budget.take(start + KEEP));
        assert!(budget.take(start + KEEP + RETRY));
    }
}
