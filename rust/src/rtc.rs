//! Optional native WebRTC helpers (section 9). Enable the `rtc` Cargo feature.
//! The joiner creates ordered reliable and unordered zero-retransmit channels.
use crate::{CancellationToken, Config, Error, Host, IceServer, Meta, Reply, session};
use std::{sync::Arc, time::Duration};
use tokio::{sync::mpsc, time::timeout};
use webrtc::{
    api::{APIBuilder, setting_engine::SettingEngine},
    data_channel::{RTCDataChannel, data_channel_init::RTCDataChannelInit},
    ice::{mdns::MulticastDnsMode, network_type::NetworkType},
    ice_transport::ice_server::RTCIceServer,
    peer_connection::{
        RTCPeerConnection, configuration::RTCConfiguration,
        peer_connection_state::RTCPeerConnectionState as State,
        sdp::session_description::RTCSessionDescription as Sdp,
    },
};

impl From<webrtc::Error> for Error {
    fn from(err: webrtc::Error) -> Self {
        Self::Rtc(err.to_string())
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Channel {
    Reliable,
    Unreliable,
}

/// A complete DataChannel message. `text` distinguishes control from binary data.
#[derive(Debug, PartialEq, Eq)]
pub struct Packet {
    pub channel: Channel,
    pub text: bool,
    pub data: Vec<u8>,
}

type DataChannel = Arc<RTCDataChannel>;

// A failed or cancelled handshake must also close its ICE/DTLS tasks.
struct Connection(Option<Arc<RTCPeerConnection>>);
impl Connection {
    fn pc(&self) -> &RTCPeerConnection {
        self.0.as_ref().unwrap()
    }
    async fn close(mut self) -> Result<(), Error> {
        self.pc().close().await?;
        self.0.take();
        Ok(())
    }
}
impl Drop for Connection {
    fn drop(&mut self) {
        if let (Some(pc), Ok(runtime)) = (self.0.take(), tokio::runtime::Handle::try_current()) {
            runtime.spawn(async move {
                let _ = pc.close().await;
            });
        }
    }
}

/// A connected peer, independent of the signalling room after admission.
pub struct Peer {
    pub meta: Option<Meta>,
    connection: Connection,
    reliable: DataChannel,
    unreliable: DataChannel,
    incoming: mpsc::Receiver<Packet>,
    closed: CancellationToken,
}

impl Peer {
    fn channel(&self, c: Channel) -> &RTCDataChannel {
        match c {
            Channel::Reliable => &self.reliable,
            Channel::Unreliable => &self.unreliable,
        }
    }

    pub async fn send_text(&self, channel: Channel, text: impl Into<String>) -> Result<(), Error> {
        self.channel(channel).send_text(text).await?;
        Ok(())
    }
    pub async fn send(&self, channel: Channel, data: impl Into<Vec<u8>>) -> Result<(), Error> {
        let bytes = data.into();
        self.channel(channel).send(&bytes.into()).await?;
        Ok(())
    }

    /// Receive the next packet on either channel; `None` once disconnected.
    pub async fn recv(&mut self) -> Option<Packet> {
        tokio::select! {
            biased;
            packet = self.incoming.recv() => packet,
            _ = self.closed.cancelled() => None,
        }
    }

    pub async fn close(self) -> Result<(), Error> {
        self.closed.cancel();
        drop(self.incoming);
        self.connection.close().await
    }
}

#[derive(Clone)]
struct Handlers {
    open: mpsc::Sender<(Channel, DataChannel)>,
    packets: mpsc::Sender<Packet>,
    closed: CancellationToken,
}

impl Handlers {
    fn register(&self, ch: DataChannel) {
        let channel = match ch.label() {
            "reliable" => Channel::Reliable,
            "unreliable" => Channel::Unreliable,
            _ => {
                tokio::spawn(async move {
                    let _ = ch.close().await;
                });
                return;
            }
        };
        // Install receivers before reporting the channel open: a fast peer
        // may send its first message before the application calls accept().
        let packets = self.packets.clone();
        ch.on_message(Box::new(move |m| {
            let tx = packets.clone();
            Box::pin(async move {
                let _ = tx
                    .send(Packet {
                        channel,
                        text: m.is_string,
                        data: m.data.to_vec(),
                    })
                    .await;
            })
        }));
        let closed = self.closed.clone();
        ch.on_close(Box::new(move || {
            closed.cancel();
            Box::pin(async {})
        }));
        let ready = self.open.clone();
        let weak = Arc::downgrade(&ch);
        ch.on_open(Box::new(move || {
            Box::pin(async move {
                if let Some(dc) = weak.upgrade() {
                    let _ = ready.try_send((channel, dc));
                }
            })
        }));
    }
}

struct Pending {
    conn: Connection,
    opened: mpsc::Receiver<(Channel, DataChannel)>,
    incoming: mpsc::Receiver<Packet>,
    closed: CancellationToken,
}

impl Pending {
    async fn create(mut ice: Vec<IceServer>, loopback: bool, offerer: bool) -> Result<Self, Error> {
        let mut settings = SettingEngine::default();
        if loopback {
            ice.clear();
            settings.set_include_loopback_candidate(true);
            settings.set_ip_filter(Box::new(|ip| ip.is_loopback()));
            settings.set_network_types(vec![NetworkType::Udp4]);
            settings.set_ice_multicast_dns_mode(MulticastDnsMode::Disabled);
        } else if ice.is_empty() {
            ice.push(IceServer::new("stun:stun.l.google.com:19302"));
        }
        let api = APIBuilder::new().with_setting_engine(settings).build();
        let ice_servers = ice
            .into_iter()
            .map(|s| RTCIceServer {
                urls: s.urls,
                username: s.username,
                credential: s.credential,
            })
            .collect();
        let pc = api
            .new_peer_connection(RTCConfiguration {
                ice_servers,
                ..Default::default()
            })
            .await?;
        let conn = Connection(Some(Arc::new(pc)));
        let pc = conn.pc();
        let (open, opened) = mpsc::channel(4);
        let (packets, incoming) = mpsc::channel(128);
        let closed = CancellationToken::new();
        let failure = closed.clone();
        pc.on_peer_connection_state_change(Box::new(move |state| {
            if matches!(state, State::Failed | State::Closed) {
                failure.cancel();
            }
            Box::pin(async {})
        }));
        let handlers = Handlers {
            open,
            packets,
            closed: closed.clone(),
        };
        if offerer {
            handlers.register(pc.create_data_channel("reliable", None).await?);
            let init = RTCDataChannelInit {
                ordered: Some(false),
                max_retransmits: Some(0),
                ..Default::default()
            };
            handlers.register(pc.create_data_channel("unreliable", Some(init)).await?);
        } else {
            pc.on_data_channel(Box::new(move |ch| {
                handlers.register(ch);
                Box::pin(async {})
            }));
        }
        Ok(Self {
            conn,
            opened,
            incoming,
            closed,
        })
    }

    async fn local(&self, desc: Sdp) -> Result<String, Error> {
        let pc = self.conn.pc();
        let mut done = pc.gathering_complete_promise().await;
        pc.set_local_description(desc).await?;
        let _ = timeout(Duration::from_secs(5), done.recv()).await;
        pc.local_description()
            .await
            .map(|s| s.sdp)
            .ok_or(Error::NoAnswer)
    }

    async fn ready(mut self, meta: Option<Meta>) -> Result<Peer, Error> {
        let mut reliable = None;
        let mut unreliable = None;
        let wait = async {
            while reliable.is_none() || unreliable.is_none() {
                let item = tokio::select! {
                    r = self.opened.recv() => r,
                    _ = self.closed.cancelled() => None,
                };
                match item {
                    Some((Channel::Reliable, ch)) => reliable = Some(ch),
                    Some((Channel::Unreliable, ch)) => unreliable = Some(ch),
                    None => return Err(Error::Rtc("connection failed".into())),
                }
            }
            Ok(())
        };
        timeout(Duration::from_secs(20), wait)
            .await
            .map_err(|_| Error::Rtc("channels timed out".into()))??;
        Ok(Peer {
            meta,
            connection: self.conn,
            reliable: reliable.unwrap(),
            unreliable: unreliable.unwrap(),
            incoming: self.incoming,
            closed: self.closed,
        })
    }
}

/// A room with a bounded queue of inbound peer connections.
pub struct Server {
    pub room: Host,
    peers: mpsc::Receiver<Result<Peer, Error>>,
}

impl Server {
    /// Wait for a connection or an ICE failure. `None` means the room closed.
    pub async fn accept(&mut self) -> Option<Result<Peer, Error>> {
        self.peers.recv().await
    }

    pub async fn close(self) -> Result<(), Error> {
        drop(self.peers);
        self.room.close().await
    }
}

/// Open a room. Return `Err(reason)` from `admit` to reject a joiner before
/// allocating a WebRTC connection.
pub async fn host(
    config: Config,
    admit: impl Fn(Option<&Meta>) -> Result<(), String> + Send + 'static,
) -> Result<Server, Error> {
    let (tx, peers) = mpsc::channel(32);
    let ice = config.ice.clone();
    let loopback = config.loopback;
    let room = session::host(config, move |offer| {
        let allowed = admit(offer.meta.as_ref());
        let tx = tx.clone();
        let ice = ice.clone();
        async move {
            if let Err(reason) = allowed {
                return Reply::Reject(reason);
            }
            let Ok(permit) = tx.clone().try_reserve_owned() else {
                return Reply::Reject("host busy".into());
            };
            let answer = async {
                let pending = Pending::create(ice, loopback, false).await?;
                let pc = pending.conn.pc();
                pc.set_remote_description(Sdp::offer(offer.sdp)?).await?;
                let sdp = pending.local(pc.create_answer(None).await?).await?;
                Ok::<_, Error>((sdp, pending))
            }
            .await;
            match answer {
                Err(e) => {
                    permit.send(Err(e));
                    Reply::Reject("the host could not answer".into())
                }
                Ok((sdp, pending)) => {
                    tokio::spawn(async move {
                        tokio::select! {
                            _ = tx.closed() => {},
                            peer = pending.ready(offer.meta) => { permit.send(peer); }
                        }
                    });
                    Reply::Answer(sdp)
                }
            }
        }
    })
    .await?;
    Ok(Server { room, peers })
}

/// Join and wait until both channels are open. The authenticated host's
/// non-empty ICE list takes precedence over the joiner's configured list.
pub async fn join(config: Config, code: &str) -> Result<Peer, Error> {
    let ice = config.ice.clone();
    let loopback = config.loopback;
    let cancel = config.cancel.clone();
    let (joined, pending) = session::join_with(config, code, |challenge| async move {
        let servers = if challenge.ice.is_empty() {
            ice
        } else {
            challenge.ice
        };
        let pending = Pending::create(servers, loopback, true).await?;
        let desc = pending.conn.pc().create_offer(None).await?;
        Ok((pending.local(desc).await?, pending))
    })
    .await?;
    tokio::select! {
        _ = cancel.cancelled() => Err(Error::Cancelled),
        result = async move {
            pending.conn.pc().set_remote_description(Sdp::answer(joined.sdp)?).await?;
            pending.ready(joined.host_meta).await
        } => result
    }
}
