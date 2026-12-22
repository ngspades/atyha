//! Use a local WebSocket relay, including real subscriptions, signed events,
//! retries, and CLOSE. No public relay, STUN or TURN service is involved.
use atyha::{Config, Directory, Error, IceServer, Listing, Reply, host, join};
use futures_util::{SinkExt, StreamExt};
use serde_json::{Value, json};
use std::{
    collections::HashSet,
    sync::{
        Arc, Mutex,
        atomic::{AtomicUsize, Ordering},
    },
    time::Duration,
};
use tokio::{
    net::TcpListener,
    sync::broadcast,
    task::JoinHandle,
    time::{sleep, timeout},
};
use tokio_tungstenite::{accept_async, tungstenite::Message};

#[derive(Default)]
struct History {
    skip: HashSet<String>,
    events: Vec<Value>,
    close: usize,
}
struct Relay {
    url: String,
    observed: Arc<Mutex<History>>,
    task: JoinHandle<()>,
}

impl Drop for Relay {
    fn drop(&mut self) {
        self.task.abort();
    }
}

impl Relay {
    async fn start(skip: &[&str]) -> Self {
        let listener = TcpListener::bind("127.0.0.1:0").await.unwrap();
        let url = format!("ws://{}", listener.local_addr().unwrap());
        let observed = Arc::new(Mutex::new(History {
            skip: skip.iter().map(|s| s.to_string()).collect(),
            ..History::default()
        }));
        let state = observed.clone();
        let task = tokio::spawn(async move {
            let (events, _) = broadcast::channel::<Value>(256);
            while let Ok((tcp, _)) = listener.accept().await {
                let history = state.clone();
                let tx = events.clone();
                let mut rx = tx.subscribe();
                tokio::spawn(async move {
                    let mut ws = accept_async(tcp).await.unwrap();
                    let first = ws.next().await.unwrap().unwrap();
                    let req: Value = serde_json::from_str(first.to_text().unwrap()).unwrap();
                    assert_eq!(req[0], "REQ");
                    assert_eq!(req[2]["kinds"], json!([21490]));
                    let sub = &req[1];
                    let topic = &req[2]["#x"][0];
                    let ready = json!(["EOSE", sub]).to_string();
                    ws.send(Message::Text(ready.into())).await.unwrap();
                    loop {
                        let inbound = tokio::select! {
                            msg = ws.next() => msg,
                            event = rx.recv() => {
                                let Ok(e) = event else { break };
                                if e["tags"][0][1] != *topic { continue; }
                                let frame = json!(["EVENT", sub, e]).to_string();
                                if ws.send(Message::Text(frame.into())).await.is_err() { break; }
                                continue;
                            }
                        };
                        let Some(Ok(Message::Text(frame))) = inbound else {
                            break;
                        };
                        let m: Value = serde_json::from_str(&frame).unwrap();
                        if m[0] == "CLOSE" {
                            assert_eq!(m[1], *sub);
                            history.lock().unwrap().close += 1;
                            break;
                        }
                        assert_eq!(m[0], "EVENT");
                        let e = &m[1];
                        assert_eq!(e["kind"], 21490);
                        assert_eq!(e["tags"][0], json!(["x", topic]));
                        let content: Value =
                            serde_json::from_str(e["content"].as_str().unwrap()).unwrap();
                        let mut h = history.lock().unwrap();
                        h.events.push(e.clone());
                        if h.skip.remove(content["t"].as_str().unwrap()) {
                            continue;
                        }
                        let _ = tx.send(e.clone());
                    }
                });
            }
        });
        Self {
            url,
            observed,
            task,
        }
    }
    fn options(&self, pw: &str) -> Config {
        let mut c = Config::new("atyha-loopback-test");
        c.password = pw.into();
        c.relays = vec![self.url.clone()];
        #[cfg(feature = "rtc")]
        {
            c.loopback = true;
        }
        c
    }
}

async fn eventually(condition: impl Fn() -> bool) {
    timeout(Duration::from_secs(5), async {
        while !condition() {
            sleep(Duration::from_millis(10)).await;
        }
    })
    .await
    .expect("condition not reached");
}

#[tokio::test]
async fn empty_password_and_reject() {
    let relay = Relay::start(&[]).await;
    let c = relay.options("");
    let room = host(c.clone(), |o| async move {
        if o.sdp == "deny" {
            Reply::Reject("full".into())
        } else {
            Reply::Answer("answer".into())
        }
    })
    .await
    .unwrap();
    let code = room.code().to_string().to_lowercase();
    let j = join(c.clone(), &code, |_| async { Ok("offer".into()) })
        .await
        .unwrap();
    assert_eq!(j.sdp, "answer");
    assert!(
        matches!(join(c, &code, |_| async { Ok("deny".into()) }).await, Err(Error::Rejected(s)) if s == "full")
    );
    room.close().await.unwrap();
    eventually(|| relay.observed.lock().unwrap().close == 3).await;
}

#[tokio::test]
async fn resend_exact_ciphertexts_and_answer_only_once() {
    let relay = Relay::start(&["pake", "answer"]).await;
    let calls = Arc::new(AtomicUsize::new(0));
    let answers = calls.clone();
    let mut c = relay.options("floresta 🌳");
    c.hello_budget = 1;
    c.meta = Some([("name".into(), json!("sala"))].into_iter().collect());
    c.ice.push(IceServer::new("stun:localhost:1234"));
    let room = host(c, move |o| {
        answers.fetch_add(1, Ordering::SeqCst);
        async move {
            assert_eq!(o.meta.unwrap()["player"], "joiner");
            assert_eq!(o.sdp, "offer-sdp");
            Reply::Answer("answer-sdp".into())
        }
    })
    .await
    .unwrap();
    let mut j = relay.options("floresta 🌳");
    j.meta = Some([("player".into(), json!("joiner"))].into_iter().collect());
    let result = timeout(
        Duration::from_secs(10),
        join(j, room.code().as_str(), |h| async move {
            assert_eq!(h.meta.unwrap()["name"], "sala");
            assert_eq!(h.ice[0].urls, ["stun:localhost:1234"]);
            Ok("offer-sdp".into())
        }),
    )
    .await
    .unwrap()
    .unwrap();
    assert_eq!(result.sdp, "answer-sdp");
    assert_eq!(result.host_meta.unwrap()["name"], "sala");
    assert_eq!(calls.load(Ordering::SeqCst), 1);
    room.close().await.unwrap();
    let history = relay.observed.lock().unwrap();
    for kind in ["hello", "pake", "offer", "answer"] {
        let sent: Vec<_> = history
            .events
            .iter()
            .filter(|e| {
                serde_json::from_str::<Value>(e["content"].as_str().unwrap()).unwrap()["t"] == kind
            })
            .collect();
        assert!(sent.len() >= 2, "{kind} was not repeated");
        assert_ne!(sent[0]["id"], sent[1]["id"]);
        assert_eq!(sent[0]["content"], sent[1]["content"]);
        assert_eq!(sent[0]["pubkey"], sent[1]["pubkey"]);
    }
}

#[tokio::test]
async fn wrong_password_never_offers() {
    let relay = Relay::start(&[]).await;
    let room = host(relay.options("right"), |_| async {
        panic!("invalid offer")
    })
    .await
    .unwrap();
    let code = room.code();
    let j = join(relay.options("wrong"), code.as_str(), |_| async {
        panic!("wrong password")
    });
    assert!(matches!(
        timeout(Duration::from_secs(9), j).await.unwrap(),
        Err(Error::WrongPassword)
    ));
    room.close().await.unwrap();
}

#[tokio::test]
async fn bad_input_and_cancellation() {
    let mut cfg = Config::new("sample");
    cfg.relays.clear();
    assert!(matches!(
        join(cfg.clone(), "GK4M-7TRW", |_| async { unreachable!() }).await,
        Err(Error::BadCode)
    ));
    assert!(matches!(
        join(cfg.clone(), "HK4M-7TRW", |_| async { unreachable!() }).await,
        Err(Error::NoRelay)
    ));
    assert!(matches!(
        host(Config::new("á".repeat(33)), |_| async { unreachable!() }).await,
        Err(Error::Invalid(_))
    ));
    cfg.meta = Some(
        [("test".into(), json!("x".repeat(2048)))]
            .into_iter()
            .collect(),
    );
    assert!(matches!(
        host(cfg, |_| async { unreachable!() }).await,
        Err(Error::Invalid(_))
    ));
    let relay = Relay::start(&[]).await;
    let cfg = relay.options("");
    let cancel = cfg.cancel.clone();
    let pending =
        tokio::spawn(async move { join(cfg, "HK4M7TRW", |_| async { unreachable!() }).await });
    eventually(|| !relay.observed.lock().unwrap().events.is_empty()).await;
    cancel.cancel();
    assert!(matches!(pending.await.unwrap(), Err(Error::Cancelled)));
    eventually(|| relay.observed.lock().unwrap().close == 1).await;
}

#[tokio::test]
async fn list_update_and_close() {
    let relay = Relay::start(&[]).await;
    let c = relay.options("pw");
    let directory = Directory::open(&c, 4).await.unwrap();
    let room = host(c, |_| async { Reply::Reject("closed".into()) })
        .await
        .unwrap();
    assert!(directory.rooms().is_empty());
    let mut details = Listing::new(3);
    details.pow = 5;
    details.name = "Sala 🏖".into();
    assert!(!room.is_listed());
    room.set_listing(details.clone()).unwrap(); // The first one starts it.
    assert!(room.is_listed());
    eventually(|| directory.rooms().len() == 1).await;
    let entry = directory.rooms().remove(0);
    assert_eq!(entry.code, room.code());
    assert_eq!(entry.name, details.name);
    assert!(entry.password);
    assert!(entry.pow >= 5);
    let mut bad = details.clone();
    bad.pow = 0;
    assert!(room.set_listing(bad).is_err());
    details.players = 2;
    details.password = Some(false);
    details.pow = 40;
    room.set_listing(details).unwrap();
    eventually(|| {
        directory
            .rooms()
            .first()
            .is_some_and(|e| e.players == 2 && e.password)
    })
    .await;
    room.close().await.unwrap();
    eventually(|| directory.rooms().is_empty()).await;
}

#[tokio::test]
async fn unlist_and_list_an_open_room() {
    let relay = Relay::start(&[]).await;
    let mut c = relay.options("");
    let directory = Directory::open(&c, 4).await.unwrap();
    let mut details = Listing::new(2);
    details.pow = 5;
    details.name = "Sala".into();
    c.listed = Some(details.clone());
    // Not the token the directory was opened with.
    c.cancel = Default::default();
    let cancel = c.cancel.clone();
    let room = host(c, |_| async { Reply::Answer("answer".into()) })
        .await
        .unwrap();
    assert!(room.is_listed());
    eventually(|| directory.rooms().len() == 1).await;
    let first = directory.rooms().remove(0);

    room.unlist();
    assert!(!room.is_listed());
    eventually(|| directory.rooms().is_empty()).await;
    room.unlist(); // Not listed: nothing happens.
    eventually(|| relay.observed.lock().unwrap().close == 1).await;

    // Joining by code still works.
    assert!(!room.is_closed());
    let joined = join(relay.options(""), room.code().as_str(), |_| async {
        Ok("offer".into())
    })
    .await
    .unwrap();
    assert_eq!(joined.sdp, "answer");

    // A change is checked and kept, and nothing is published.
    let sent = relay.observed.lock().unwrap().events.len();
    let mut bad = details.clone();
    bad.players = 3;
    assert!(room.set_listing(bad).is_err());
    details.players = 2;
    room.set_listing(details.clone()).unwrap();
    sleep(Duration::from_millis(300)).await;
    assert_eq!(relay.observed.lock().unwrap().events.len(), sent);
    assert!(directory.rooms().is_empty());

    room.list(None).unwrap();
    assert!(room.is_listed());
    eventually(|| directory.rooms().len() == 1).await;
    let again = directory.rooms().remove(0);
    assert_eq!((again.name.as_str(), again.players), ("Sala", 2));
    assert_ne!(again.pubkey, first.pubkey);
    room.list(None).unwrap(); // Listed, no values: nothing happens.
    assert!(matches!(
        room.list(Some(details)),
        Err(Error::Invalid(s)) if s.starts_with("listed already")
    ));

    cancel.cancel();
    eventually(|| directory.rooms().is_empty()).await;
    assert!(!room.is_listed());
    assert_eq!(room.list(None), Err(Error::Cancelled));
}

#[tokio::test]
async fn relist_without_waiting_for_the_gone() {
    let relay = Relay::start(&[]).await;
    let mut c = relay.options("");
    let directory = Directory::open(&c, 4).await.unwrap();
    let mut details = Listing::new(2);
    details.pow = 5;
    c.listed = Some(details);
    let room = host(c, |_| async { Reply::Reject("closed".into()) })
        .await
        .unwrap();
    let mut keys = HashSet::new();
    for _ in 0..4 {
        eventually(|| {
            directory
                .rooms()
                .first()
                .is_some_and(|r| !keys.contains(&r.pubkey))
        })
        .await;
        keys.insert(directory.rooms().remove(0).pubkey);
        // The announcer sees only the final state of these two calls.
        room.unlist();
        room.list(None).unwrap();
    }
    // A pending start is dropped when the room is unlisted again.
    room.unlist();
    eventually(|| directory.rooms().is_empty()).await;
    room.close().await.unwrap();

    // Every `gone` reaches a lister before the `room` with the next key.
    let history = relay.observed.lock().unwrap();
    let mut live = None;
    let mut ended = 0;
    for event in &history.events {
        let content: Value = serde_json::from_str(event["content"].as_str().unwrap()).unwrap();
        let key = event["pubkey"].as_str().unwrap();
        match content["t"].as_str().unwrap() {
            "room" => assert_eq!(*live.get_or_insert(key), key, "room before the gone"),
            "gone" => {
                assert_eq!(live.take(), Some(key));
                ended += 1;
            }
            _ => {}
        }
    }
    assert!(live.is_none());
    assert!(ended >= 4);
}

#[tokio::test]
async fn list_a_room_that_never_was() {
    let relay = Relay::start(&[]).await;
    let c = relay.options("pw");
    let directory = Directory::open(&c, 4).await.unwrap();
    let room = host(c, |_| async { Reply::Reject("closed".into()) })
        .await
        .unwrap();
    assert!(!room.is_listed());
    assert!(matches!(room.list(None), Err(Error::Invalid(_))));
    assert!(matches!(
        room.list(Some(Listing::new(0))),
        Err(Error::Invalid(_))
    ));
    assert!(!room.is_listed());
    assert!(matches!(room.list(None), Err(Error::Invalid(_))));

    let mut details = Listing::new(4);
    details.pow = 5;
    details.name = "Depois".into();
    room.list(Some(details.clone())).unwrap();
    eventually(|| directory.rooms().len() == 1).await;
    let entry = directory.rooms().remove(0);
    assert_eq!(entry.name, "Depois");
    assert!(entry.password);

    // A new listing may set the password flag and proof of work again.
    room.unlist();
    eventually(|| directory.rooms().is_empty()).await;
    details.name = "Outra".into();
    details.password = Some(false);
    details.pow = 9;
    room.list(Some(details)).unwrap();
    eventually(|| directory.rooms().len() == 1).await;
    let entry = directory.rooms().remove(0);
    assert_eq!(entry.name, "Outra");
    assert!(!entry.password);
    assert!(entry.pow >= 9);
    room.close().await.unwrap();
    eventually(|| directory.rooms().is_empty()).await;
}

#[cfg(feature = "rtc")]
mod data_channels {
    use super::*;
    use atyha::rtc::{
        self,
        Channel::{Reliable, Unreliable},
    };

    #[tokio::test]
    async fn both_channels_and_rejection() {
        let relay = Relay::start(&[]).await;
        let mut server = rtc::host(relay.options("pw"), |meta| {
            if meta.is_some() {
                Err("full".into())
            } else {
                Ok(())
            }
        })
        .await
        .unwrap();
        let code = server.room.code().to_string();
        let mut banned = relay.options("pw");
        banned.meta = Some([("mode".into(), json!("deny"))].into_iter().collect());
        assert!(matches!(rtc::join(banned, &code).await, Err(Error::Rejected(s)) if s == "full"));
        let mut client = rtc::join(relay.options("pw"), &code).await.unwrap();
        client.send_text(Reliable, "olá").await.unwrap();
        let mut host = server.accept().await.unwrap().unwrap();
        let packet = timeout(Duration::from_secs(4), host.recv())
            .await
            .unwrap()
            .unwrap();
        assert!(packet.text);
        assert_eq!(packet.channel, Reliable);
        assert_eq!(packet.data, "olá".as_bytes());
        server.close().await.unwrap();
        host.send(Unreliable, [1, 2, 3]).await.unwrap();
        let reply = timeout(Duration::from_secs(4), client.recv())
            .await
            .unwrap()
            .unwrap();
        assert!(!reply.text);
        assert_eq!(reply.channel, Unreliable);
        assert_eq!(reply.data, [1, 2, 3]);
        client.close().await.unwrap();
        host.close().await.unwrap();
    }

    // tests/interop.sh builds both CLIs with Go's default public STUN disabled.
    #[tokio::test]
    #[ignore = "run sh tests/interop.sh to build the two echo binaries first"]
    async fn go_interop() {
        use std::process::Stdio;
        use tokio::{
            io::{AsyncBufReadExt, BufReader},
            process::Command,
        };
        let rust = std::env::var("ATYHA_RUST_ECHO").unwrap();
        let go = std::env::var("ATYHA_GO_ECHO").unwrap();
        let room = std::env::var("ATYHA_ROOM").unwrap();
        let relay = Relay::start(&[]).await;
        let mut demo = Command::new(&room)
            .env("LOCAL_RELAY", &relay.url)
            .env("ROOM_PASSWORD", "loopback")
            .stdout(Stdio::piped())
            .kill_on_drop(true)
            .spawn()
            .unwrap();
        let mut lines = BufReader::new(demo.stdout.take().unwrap()).lines();
        let ready = timeout(Duration::from_secs(10), lines.next_line())
            .await
            .unwrap()
            .unwrap()
            .unwrap();
        let code = ready.strip_prefix("Share this code: ").unwrap();
        let result = timeout(
            Duration::from_secs(32),
            Command::new(&room)
                .arg(code)
                .env("LOCAL_RELAY", &relay.url)
                .env("ROOM_PASSWORD", "loopback")
                .kill_on_drop(true)
                .output(),
        )
        .await
        .unwrap()
        .unwrap();
        assert!(result.status.success(), "{result:?}");
        assert_eq!(String::from_utf8(result.stdout).unwrap().trim(), "welcome");
        assert!(
            timeout(Duration::from_secs(10), demo.wait())
                .await
                .unwrap()
                .unwrap()
                .success()
        );
        for (host, joiner) in [(&go, &rust), (&rust, &go)] {
            for password in ["", "frase com acento: ipê"] {
                let relay = Relay::start(&[]).await;
                let args = ["--loopback", "--relays", &relay.url, "--password", password];
                let mut child = Command::new(host)
                    .arg("host")
                    .args(args)
                    .stdout(Stdio::piped())
                    .kill_on_drop(true)
                    .spawn()
                    .unwrap();
                let mut lines = BufReader::new(child.stdout.take().unwrap()).lines();
                let ready = timeout(Duration::from_secs(10), lines.next_line())
                    .await
                    .unwrap()
                    .unwrap()
                    .unwrap();
                let code = ready.strip_prefix("CODE ").unwrap();
                let result = timeout(
                    Duration::from_secs(32),
                    Command::new(joiner)
                        .args(["join", code])
                        .args(args)
                        .kill_on_drop(true)
                        .output(),
                )
                .await
                .unwrap()
                .unwrap();
                child.kill().await.unwrap();
                let out = String::from_utf8(result.stdout).unwrap();
                assert!(
                    result.status.success(),
                    "{host} -> {joiner}: {out} {}",
                    String::from_utf8_lossy(&result.stderr)
                );
                assert!(
                    out.contains("CONNECTED ")
                        && out.contains("RELIABLE echo hi")
                        && out.contains("UNRELIABLE 1,2,3"),
                    "{out}"
                );
            }
        }
    }
}

#[tokio::test]
async fn wrong_app_times_out_without_reaching_the_host() {
    let relay = Relay::start(&[]).await;
    let host = host(relay.options(""), |_| async { panic!("cross-app offer") })
        .await
        .unwrap();
    let code = host.code();
    let mut other = relay.options("");
    other.app.push_str("-other");
    let task = tokio::spawn(async move {
        join(other, code.as_str(), |_| async {
            panic!("cross-app challenge")
        })
        .await
    });
    // Advance the simulated clock only after the real socket has subscribed.
    eventually(|| !relay.observed.lock().unwrap().events.is_empty()).await;
    tokio::time::pause();
    tokio::time::advance(Duration::from_secs(26)).await;
    assert!(matches!(task.await.unwrap(), Err(Error::NoRoom)));
    tokio::time::resume();
    host.close().await.unwrap();
}

#[tokio::test]
async fn a_stalled_offer_has_its_own_deadline() {
    let relay = Relay::start(&[]).await;
    let host = host(relay.options(""), |_| async { panic!("no SDP expected") })
        .await
        .unwrap();
    let code = host.code();
    let cfg = relay.options("");
    let (making, started) = tokio::sync::oneshot::channel();
    let task = tokio::spawn(async move {
        join(cfg, code.as_str(), |_| async move {
            making.send(()).unwrap();
            std::future::pending().await
        })
        .await
    });
    timeout(Duration::from_secs(10), started)
        .await
        .unwrap()
        .unwrap();
    tokio::time::pause();
    tokio::time::advance(Duration::from_secs(26)).await;
    assert!(matches!(task.await.unwrap(), Err(Error::NoAnswer)));
    tokio::time::resume();
    host.close().await.unwrap();
}
