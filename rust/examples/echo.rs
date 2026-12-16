//! The same CODE, CONNECTED, RELIABLE, UNRELIABLE exchange as go/examples/echo.
use atyha::{
    Config, Error,
    rtc::{
        self,
        Channel::{Reliable, Unreliable},
    },
};
use std::{env, process::ExitCode, time::Duration};
use tokio::time::timeout;

#[tokio::main(flavor = "current_thread")]
async fn main() -> ExitCode {
    match run().await {
        Ok(()) => ExitCode::SUCCESS,
        Err(e) => {
            eprintln!("FAILED {} {e}", e.code());
            ExitCode::from(2)
        }
    }
}

async fn run() -> Result<(), Error> {
    let mut args = env::args().skip(1);
    let code = match args.next().as_deref() {
        Some("host") => None,
        Some("join") => Some(args.next().ok_or(Error::BadCode)?),
        _ => {
            return Err(Error::Invalid(
                "use host or join CODE [--app ID] [--password PW] [--relays URLS] [--loopback]",
            ));
        }
    };
    let mut config = Config::new("atyha-example");
    while let Some(arg) = args.next() {
        let mut value = || args.next().ok_or(Error::Invalid("missing option value"));
        match arg.as_str() {
            "--app" => config.app = value()?,
            "--password" => config.password = value()?,
            "--relays" => config.relays = value()?.split(',').map(str::to_owned).collect(),
            "--loopback" => config.loopback = true,
            _ => return Err(Error::Invalid("unknown option")),
        }
    }
    if let Some(code) = code {
        config.meta = Some(
            [("player".into(), "rust joiner".into())]
                .into_iter()
                .collect(),
        );
        let mut peer = rtc::join(config, &code).await?;
        println!("CONNECTED {}", serde_json::json!(peer.meta));
        // DataChannels can open locally before the remote program installs
        // its handlers. Only the example's idempotent readiness probe repeats.
        let text = timeout(Duration::from_secs(10), async {
            loop {
                peer.send_text(Reliable, "hi").await?;
                if let Ok(packet) = timeout(Duration::from_millis(500), peer.recv()).await {
                    return packet.ok_or(Error::Rtc("peer closed".into()));
                }
            }
        })
        .await
        .map_err(|_| Error::Rtc("no reliable echo".into()))??;
        if text.channel != Reliable || !text.text || text.data != b"echo hi" {
            return Err(Error::Rtc("incorrect reliable echo".into()));
        }
        println!("RELIABLE echo hi");
        peer.send(Unreliable, [1, 2, 3]).await?;
        let bin = timeout(Duration::from_secs(10), async {
            loop {
                let pkt = peer.recv().await?;
                if pkt.channel != Reliable || pkt.data != b"echo hi" {
                    return Some(pkt);
                }
            }
        })
        .await
        .ok()
        .flatten()
        .ok_or(Error::Rtc("no unreliable echo".into()))?;
        if bin.channel != Unreliable || bin.text || bin.data != [1, 2, 3] {
            return Err(Error::Rtc("incorrect unreliable echo".into()));
        }
        println!("UNRELIABLE 1,2,3");
        return peer.close().await;
    }

    config.meta = Some(
        [("name".into(), "rust echo host".into())]
            .into_iter()
            .collect(),
    );
    let mut server = rtc::host(config, |_| Ok(())).await?;
    println!("CODE {}", server.room.code());
    loop {
        let result = tokio::select! {
            _ = tokio::signal::ctrl_c() => break,
            item = server.accept() => item,
        };
        let Some(result) = result else {
            break;
        };
        let mut peer = match result {
            Ok(peer) => peer,
            Err(e) => {
                eprintln!("peer error: {e}");
                continue;
            }
        };
        println!("PEER {}", serde_json::json!(peer.meta));
        tokio::spawn(async move {
            while let Some(packet) = peer.recv().await {
                let sent = if packet.text {
                    let Ok(text) = String::from_utf8(packet.data) else {
                        break;
                    };
                    let text = if packet.channel == Reliable {
                        format!("echo {text}")
                    } else {
                        text
                    };
                    peer.send_text(packet.channel, text).await
                } else {
                    peer.send(packet.channel, packet.data).await
                };
                if sent.is_err() {
                    break;
                }
            }
            let _ = peer.close().await;
        });
    }
    server.close().await
}
