//! NIP-01 relay pool (section 8). Each subscription has its own signing key.
use crate::{Error, KIND, random};
use futures_util::{SinkExt, StreamExt};
use rustls::{ClientConfig, RootCertStore};
use secp256k1::{Keypair, SECP256K1};
use serde::{Deserialize, Serialize};
use serde_json::{Value, json};
use sha2::{Digest, Sha256};
use std::{
    collections::{HashSet, VecDeque},
    sync::Arc,
    time::{Duration, SystemTime, UNIX_EPOCH},
};
use tokio::{
    sync::{broadcast, mpsc, watch},
    time::{sleep, timeout},
};
use tokio_tungstenite::{
    Connector, connect_async_tls_with_config,
    tungstenite::{Message, protocol::WebSocketConfig},
};
use tokio_util::sync::CancellationToken;

const DIAL: Duration = Duration::from_secs(10);
const LIMIT: usize = 1 << 20;

pub(crate) fn now_ms() -> u64 {
    SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .unwrap_or_default()
        .as_millis() as u64
}

pub(crate) fn work(id: &[u8; 32]) -> u16 {
    let zero = id.iter().take_while(|&&x| x == 0).count();
    (8 * zero + id.get(zero).map_or(0, |b| b.leading_zeros() as usize)) as u16
}

#[derive(Serialize, Deserialize)]
pub(crate) struct Event {
    pub id: String,
    pub pubkey: String,
    pub created_at: i64,
    kind: u16,
    tags: Vec<Vec<String>>,
    pub content: String,
    sig: String,
}

impl Event {
    fn digest(&self) -> [u8; 32] {
        let encoded = serde_json::to_vec(&(
            0,
            &self.pubkey,
            self.created_at,
            self.kind,
            &self.tags,
            &self.content,
        ))
        .expect("NIP-01 inputs are JSON data");
        Sha256::digest(encoded).into()
    }

    fn verified(&self) -> Option<[u8; 32]> {
        let digest = self.digest();
        if self.id != hex::encode(digest) {
            return None;
        }
        let key = self.pubkey.parse().ok()?;
        // A second spelling of the same key must not bypass directory limits.
        if self.pubkey != format!("{key}") {
            return None;
        }
        let sig = self.sig.parse().ok()?;
        SECP256K1.verify_schnorr(&sig, &digest, &key).ok()?;
        Some(digest)
    }

    // Run on a blocking worker. Only the winning event needs a signature.
    fn mine(&mut self, target: u8, cancel: &CancellationToken) -> Option<[u8; 32]> {
        if target == 0 {
            return Some(self.digest());
        }
        self.tags
            .push(vec!["nonce".to_owned(), String::new(), target.to_string()]);
        let started = std::time::Instant::now();
        for counter in 0u64.. {
            if counter % 1024 == 0
                && (cancel.is_cancelled() || started.elapsed() > Duration::from_secs(55))
            {
                return None;
            }
            self.tags.last_mut().unwrap()[1] = counter.to_string();
            let id = self.digest();
            if work(&id) >= u16::from(target) {
                return Some(id);
            }
        }
        None
    }
}

struct Signer {
    key: Keypair,
    public: String,
    topic: String,
}

impl Signer {
    fn new(topic: String) -> Result<Self, Error> {
        let key = loop {
            if let Ok(k) = Keypair::from_seckey_byte_array(SECP256K1, random()?) {
                break k;
            }
        };
        Ok(Self {
            public: key.x_only_public_key().0.to_string(),
            key,
            topic,
        })
    }

    fn sign(
        &self,
        content: String,
        target: u8,
        cancel: &CancellationToken,
    ) -> Result<Message, Error> {
        let mut event = Event {
            pubkey: self.public.clone(),
            created_at: (now_ms() / 1000) as i64,
            kind: KIND,
            tags: vec![vec!["x".into(), self.topic.clone()]],
            content,
            id: String::new(),
            sig: String::new(),
        };
        let id = event.mine(target, cancel).ok_or(Error::Cancelled)?;
        event.id = hex::encode(id);
        event.sig = SECP256K1
            .sign_schnorr_with_aux_rand(&id, &self.key, &random()?)
            .to_string();
        let frame = serde_json::to_string(&("EVENT", event)).expect("serializable event");
        Ok(Message::Text(frame.into()))
    }
}

pub(crate) struct Bus {
    signer: Arc<Signer>,
    output: broadcast::Sender<Message>,
    events: mpsc::Receiver<Event>,
    seen: HashSet<[u8; 32]>,
    order: VecDeque<[u8; 32]>,
}

impl Bus {
    pub async fn open(topic: String, relays: &[String]) -> Result<Self, Error> {
        if relays.is_empty() {
            return Err(Error::NoRelay);
        }
        let signer = Arc::new(Signer::new(topic.clone())?);
        let (output, _) = broadcast::channel(64);
        let (events, rx) = mpsc::channel(512);
        let (ready, mut confirmed) = watch::channel(false);
        // Pick a provider explicitly; do not change the embedding program's
        // process-wide TLS settings, even if another library uses ring.
        let roots = RootCertStore::from_iter(webpki_roots::TLS_SERVER_ROOTS.iter().cloned());
        let tls = ClientConfig::builder_with_provider(
            rustls::crypto::aws_lc_rs::default_provider().into(),
        )
        .with_safe_default_protocol_versions()
        .map_err(|_| Error::Invalid("TLS configuration"))?
        .with_root_certificates(roots)
        .with_no_client_auth();
        let relay = Arc::new(Subscription {
            topic,
            sub: hex::encode(random::<8>()?),
            ready,
            events,
            tls: Arc::new(tls),
        });
        for url in relays {
            tokio::spawn(relay.clone().run(url.clone(), output.subscribe()));
        }
        drop(relay);
        timeout(DIAL, confirmed.wait_for(|v| *v))
            .await
            .map_err(|_| Error::NoRelay)?
            .map_err(|_| Error::NoRelay)?;
        Ok(Self {
            signer,
            output,
            events: rx,
            seen: HashSet::new(),
            order: VecDeque::new(),
        })
    }

    pub fn send(&self, content: &str) -> Result<(), Error> {
        let frame = self
            .signer
            .sign(content.to_owned(), 0, &CancellationToken::new())?;
        self.broadcast(frame)
    }

    pub fn broadcast(&self, frame: Message) -> Result<(), Error> {
        self.output
            .send(frame)
            .map(|_| ())
            .map_err(|_| Error::NoRelay)
    }

    /// Dropping this future stops a running miner, including on a timeout.
    pub fn proof(
        &self,
        content: String,
        pow: u8,
    ) -> impl Future<Output = Result<Message, Error>> + Send + 'static {
        let signer = self.signer.clone();
        async move {
            let token = CancellationToken::new();
            let _guard = token.clone().drop_guard();
            tokio::task::spawn_blocking(move || signer.sign(content, pow, &token))
                .await
                .map_err(|_| Error::Cancelled)?
        }
    }

    pub async fn recv(&mut self) -> Result<(Event, u16), Error> {
        while let Some(event) = self.events.recv().await {
            if event.kind != KIND
                || event.pubkey == self.signer.public
                || event.created_at.abs_diff((now_ms() / 1000) as i64) > 60
                || !event
                    .tags
                    .iter()
                    .any(|t| t.len() >= 2 && t[0] == "x" && t[1] == self.signer.topic)
            {
                continue;
            }
            let Ok(raw_id) = hex::decode(&event.id) else {
                continue;
            };
            if self.seen.contains(raw_id.as_slice()) {
                continue;
            }
            let Some(id) = event.verified() else { continue };
            if self.order.len() == 4096 {
                self.seen.remove(&self.order.pop_front().unwrap());
            }
            self.order.push_back(id);
            self.seen.insert(id);
            return Ok((event, work(&id)));
        }
        Err(Error::NoRelay)
    }
}

struct Subscription {
    topic: String,
    sub: String,
    ready: watch::Sender<bool>,
    events: mpsc::Sender<Event>,
    tls: Arc<ClientConfig>,
}

#[derive(Debug, PartialEq, Eq)]
enum Retry {
    Normal,
    Limited,
    Retire,
}

fn refusal(reason: &str) -> Option<Retry> {
    if reason.starts_with("rate-limited:") {
        return Some(Retry::Limited);
    }
    ["blocked:", "restricted:", "auth-required:", "pow:"]
        .iter()
        .any(|prefix| reason.starts_with(prefix))
        .then_some(Retry::Retire)
}

impl Subscription {
    async fn run(self: Arc<Self>, url: String, mut out: broadcast::Receiver<Message>) {
        let mut backoff = 2;
        loop {
            let delay = match self.session(&url, &mut out, &mut backoff).await {
                Retry::Retire => return,
                Retry::Limited => 60,
                Retry::Normal => backoff,
            };
            if self.events.is_closed() {
                return;
            }
            tokio::select! {
                _ = self.events.closed() => return,
                _ = sleep(Duration::from_secs(delay)) => {}
            }
            backoff = (backoff * 2).min(30);
            // A relay that was down should not replay expired traffic.
            out = out.resubscribe();
        }
    }

    async fn session(
        &self,
        url: &str,
        out: &mut broadcast::Receiver<Message>,
        backoff: &mut u64,
    ) -> Retry {
        let config = WebSocketConfig::default()
            .max_message_size(Some(LIMIT))
            .max_frame_size(Some(LIMIT));
        let connect = connect_async_tls_with_config(
            url,
            Some(config),
            false,
            Some(Connector::Rustls(self.tls.clone())),
        );
        let mut ws = tokio::select! {
            _ = self.events.closed() => return Retry::Retire,
            result = timeout(DIAL, connect) => match result {
                Ok(Ok((socket, _))) => socket,
                _ => return Retry::Normal,
            }
        };
        let since = (now_ms() / 1000).saturating_sub(60);
        let req = json!(["REQ",self.sub,{"kinds":[KIND],"#x":[self.topic],"since":since}]);
        if !matches!(
            timeout(DIAL, ws.send(Message::Text(req.to_string().into()))).await,
            Ok(Ok(()))
        ) {
            return Retry::Normal;
        }
        let mut refused = 0;
        let mut accepted = false;
        loop {
            let text = tokio::select! {
                outgoing = out.recv() => match outgoing {
                    Ok(frame) => {
                        if !matches!(timeout(DIAL, ws.send(frame)).await, Ok(Ok(()))) {
                            return Retry::Normal;
                        }
                        continue;
                    }
                    Err(broadcast::error::RecvError::Lagged(_)) => continue,
                    Err(broadcast::error::RecvError::Closed) => {
                        // Drain queued publications (notably gone) before CLOSE.
                        let msg = Message::Text(json!(["CLOSE", self.sub]).to_string().into());
                        let _ = timeout(Duration::from_secs(1), ws.send(msg)).await;
                        return Retry::Retire;
                    }
                },
                next = ws.next() => match next {
                    Some(Ok(Message::Text(text))) => text,
                    Some(Ok(Message::Close(_))) | None | Some(Err(_)) => return Retry::Normal,
                    _ => continue,
                }
            };
            let Ok(m) = serde_json::from_str::<Value>(&text) else {
                continue;
            };
            let mine = m[1] == self.sub;
            match m[0].as_str() {
                Some("EOSE") if mine => {
                    *backoff = 2;
                    self.ready.send_replace(true);
                }
                Some("EVENT") if mine => {
                    if let Ok(event) = serde_json::from_value(m[2].clone()) {
                        let _ = self.events.try_send(event);
                    }
                }
                Some("OK") if m[2] == false => {
                    if let Some(status) = refusal(m[3].as_str().unwrap_or_default()) {
                        return status;
                    }
                    refused += 1;
                    if refused >= 3 && !accepted {
                        return Retry::Retire;
                    }
                }
                Some("OK") if m[2] == true => accepted = true,
                Some("CLOSED") if mine => {
                    return refusal(m[2].as_str().unwrap_or_default()).unwrap_or(Retry::Normal);
                }
                _ => {}
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn refuse_and_backoff() {
        assert_eq!(refusal("rate-limited: busy"), Some(Retry::Limited));
        for reason in ["blocked:", "restricted: x", "auth-required:", "pow:"] {
            assert_eq!(refusal(reason), Some(Retry::Retire));
        }
        assert_eq!(refusal("something else"), None);
    }

    #[test]
    fn signature() {
        // TypeScript fixture from go/event_test.go, including NIP-01 escaping.
        let mut e:Event=serde_json::from_str(r#"{"id":"6f0d011afa1b9d5b7411d76656c44483a4bca14589744e23ed237e5c890e513d","pubkey":"f9308a019258c31049344f85f89d5229b531c845836f99b08601f113bce036f9","created_at":1764500000,"kind":21490,"tags":[["x","abc"],["e","<&>"]],"content":"a\"b\\c\n\r\t\b\f\u0001\u001f<>&\u2028\u2029é✓😀 {\"v\":1}","sig":"cf92595a8bd4d6e8b413b6e6f23bd214a8cfbcfc9282b5da6be7f73cb77890d8ab69d986aef4fa7cb39a0654a464f8effdfbcf00740e1e456dc34df7ba31d0d7"}"#).unwrap();
        assert!(e.verified().is_some());
        e.content.push(' ');
        assert!(e.verified().is_none());
    }

    #[test]
    fn directory_proof() {
        let data: Value =
            serde_json::from_str(include_str!("../../vectors/atyha-v1.json")).unwrap();
        let v = &data["directory"]["pow"];
        let mut e = Event {
            pubkey: v["pubkey"].as_str().unwrap().into(),
            created_at: v["created_at"].as_i64().unwrap(),
            kind: KIND,
            tags: vec![vec![
                "x".into(),
                data["directory"]["dirtopic"].as_str().unwrap().into(),
            ]],
            content: v["content"].as_str().unwrap().into(),
            id: String::new(),
            sig: String::new(),
        };
        let target = v["target"].as_u64().unwrap() as u8;
        let id = e.mine(target, &CancellationToken::new()).unwrap();
        assert_eq!(hex::encode(id), v["id"]);
        assert_eq!(work(&id) as u64, v["bits"]);
        assert_eq!(json!(e.tags), v["tags"]);
        let below = &data["directory"]["pow_below"];
        e.tags = serde_json::from_value(below["tags"].clone()).unwrap();
        assert_eq!(hex::encode(e.digest()), below["id"]);
        assert_eq!(work(&e.digest()) as u64, below["bits"]);
        assert_eq!(work(&[0; 32]), 256);
    }
}
