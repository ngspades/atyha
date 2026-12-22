//! Atyha/1: WebRTC signalling by room code, on Tokio.
//!
//! [`host`] accepts offers and [`join`] delivers a complete answer. Supply your
//! own WebRTC callbacks, or enable the `rtc` feature for two DataChannels.
//! Rooms are unlisted by default; [`Listing`] publishes the code. Treat
//! rooms without a password as open. The test suite uses loopback only.
#![forbid(unsafe_code)]
mod crypto;
mod directory;
mod nostr;
mod session;
mod wire;

#[cfg(feature = "rtc")]
pub mod rtc;

pub use directory::{Directory, Listing, Room};
use serde_json::{Map, Value};
pub use session::{Challenge, Host, Joined, Offer, Reply, host, join};
use std::{fmt, str::FromStr};
pub use tokio_util::sync::CancellationToken;
pub use wire::IceServer;

/// ASCII label used in the wire protocol.
pub const PROTOCOL: &str = "atyha/1";
/// NIP-01 ephemeral kind used for rooms and directories.
pub const KIND: u16 = 21490;
/// The relay set in section 8 of the specification.
pub const DEFAULT_RELAYS: &[&str] = &[
    "wss://nos.lol",
    "wss://relay.primal.net",
    "wss://relay.nostr.net",
    "wss://relay.snort.social",
    "wss://nostr.mom",
    "wss://nostr.overmind.lol",
    "wss://bucket.coracle.social",
];

/// Application metadata, at most 2048 bytes of compact JSON.
pub type Meta = Map<String, Value>;

/// Protocol errors and local setup failures. Use [`Error::code`] for translation.
#[derive(Debug, thiserror::Error, PartialEq, Eq)]
#[non_exhaustive]
pub enum Error {
    #[error("not a room code")]
    BadCode,
    #[error("no relay confirmed the subscription")]
    NoRelay,
    #[error("nobody is hosting that code")]
    NoRoom,
    #[error("wrong password")]
    WrongPassword,
    #[error("rejected: {0}")]
    Rejected(String),
    #[error("could not obtain a complete offer or answer")]
    NoAnswer,
    #[error("cancelled")]
    Cancelled,
    #[error("invalid configuration: {0}")]
    Invalid(&'static str),
    #[error("operating system randomness unavailable")]
    Random,
    #[error("WebRTC: {0}")]
    Rtc(String),
}

impl Error {
    /// Stable join error name (section 7.1), or a local setup error.
    pub fn code(&self) -> &'static str {
        match self {
            Self::BadCode => "bad_code",
            Self::NoRelay => "no_relay",
            Self::NoRoom => "no_room",
            Self::WrongPassword => "wrong_password",
            Self::Rejected(_) => "rejected",
            Self::NoAnswer => "no_answer",
            Self::Cancelled => "cancelled",
            Self::Invalid(_) => "invalid_config",
            Self::Random => "random",
            Self::Rtc(_) => "rtc",
        }
    }
}

fn random<const N: usize>() -> Result<[u8; N], Error> {
    let mut bytes = [0; N];
    getrandom::fill(&mut bytes).map_err(|_| Error::Random)?;
    Ok(bytes)
}

const ALPHABET: &[u8; 25] = b"ABCDEFHJKMNPRTUVWXYZ34579";

/// An eight-symbol room code. `Display` includes a dash; [`Code::as_str`] does not.
///
/// ```
/// let code: atyha::Code = "myapp://hk4m 7trw".parse()?;
/// assert_eq!(code.as_str(), "HK4M7TRW");
/// assert_eq!(code.to_string(), "HK4M-7TRW");
/// # Ok::<(), atyha::Error>(())
/// ```
#[derive(Debug, Clone, Copy, PartialEq, Eq, Hash, PartialOrd, Ord)]
pub struct Code([u8; 8]);

impl Code {
    pub fn generate() -> Result<Self, Error> {
        let mut out = [0; 8];
        let mut i = 0;
        loop {
            for b in random::<16>()? {
                if b < 250 {
                    out[i] = ALPHABET[(b % 25) as usize];
                    i += 1;
                    if i == 8 {
                        return Ok(Self(out));
                    }
                }
            }
        }
    }

    pub fn as_str(&self) -> &str {
        std::str::from_utf8(&self.0).expect("codes contain only ASCII")
    }

    fn canonical(input: &str) -> Option<Self> {
        let bytes = input.as_bytes().try_into().ok()?;
        input
            .bytes()
            .all(|b| ALPHABET.contains(&b))
            .then_some(Self(bytes))
    }

    /// The Nostr x tag for this application and code.
    pub fn topic(&self, app: &str) -> Result<String, Error> {
        check_app(app)?;
        Ok(crypto::hash(&[b"atyha/1 topic", app.as_bytes(), &self.0]))
    }
}

impl fmt::Display for Code {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        let (a, b) = self.as_str().split_at(4);
        write!(f, "{a}-{b}")
    }
}

impl FromStr for Code {
    type Err = Error;
    fn from_str(input: &str) -> Result<Self, Self::Err> {
        let mut input = input.trim();
        if let Some((scheme, rest)) = input.split_once("://") {
            if !scheme.starts_with(|c: char| c.is_ascii_alphabetic())
                || !scheme
                    .bytes()
                    .all(|b| b.is_ascii_alphanumeric() || b"+.-".contains(&b))
            {
                return Err(Error::BadCode);
            }
            input = rest;
        }
        let mut symbols = input.bytes().filter(|c| !b"- \t".contains(c));
        let mut out = [0; 8];
        for item in &mut out {
            *item = symbols.next().ok_or(Error::BadCode)?.to_ascii_uppercase();
            if !ALPHABET.contains(item) {
                return Err(Error::BadCode);
            }
        }
        if symbols.next().is_some() {
            return Err(Error::BadCode);
        }
        Ok(Self(out))
    }
}

fn check_app(app: &str) -> Result<(), Error> {
    if (1..=64).contains(&app.len()) {
        Ok(())
    } else {
        Err(Error::Invalid("app must be 1 to 64 UTF-8 bytes"))
    }
}

/// Configuration shared by host and joiner. Use an application-specific
/// random identifier generated once, not a fresh one on every launch.
/// `Debug` deliberately omitted: this can contain passwords and TURN secrets.
#[derive(Clone)]
pub struct Config {
    pub app: String,
    pub password: String,
    pub meta: Option<Meta>,
    /// Host-provided STUN/TURN, or a joiner's fallback list.
    pub ice: Vec<IceServer>,
    /// Overrides the relay list. Use `wss://` except in local tests.
    pub relays: Vec<String>,
    /// New hellos per rolling minute. Host only.
    pub hello_budget: usize,
    /// Opt in to public discovery from the start. Host only. An open room
    /// can also be listed and unlisted later: [`Host::list`], [`Host::unlist`].
    pub listed: Option<Listing>,
    /// Cancel in-flight signalling. Cloned configurations share this token.
    pub cancel: CancellationToken,
    /// Restrict the built-in WebRTC helper to loopback ICE (does not change relays).
    #[cfg(feature = "rtc")]
    pub loopback: bool,
}

impl Config {
    pub fn new(app: impl Into<String>) -> Self {
        Self {
            app: app.into(),
            password: String::new(),
            meta: None,
            ice: Vec::new(),
            relays: DEFAULT_RELAYS.iter().map(|s| s.to_string()).collect(),
            hello_budget: 20,
            listed: None,
            cancel: CancellationToken::new(),
            #[cfg(feature = "rtc")]
            loopback: false,
        }
    }

    fn validate(&self) -> Result<(), Error> {
        check_app(&self.app)?;
        if let Some(meta) = &self.meta
            && serde_json::to_vec(meta)
                .map_err(|_| Error::Invalid("invalid meta"))?
                .len()
                > 2048
        {
            return Err(Error::Invalid("meta exceeds 2048 bytes"));
        }
        Ok(())
    }
}
