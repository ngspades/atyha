use atyha::{
    Config, Error,
    rtc::{self, Channel::Reliable},
};
use tokio::time::{Duration, timeout};

#[tokio::main(flavor = "current_thread")]
async fn main() -> Result<(), Error> {
    // Generate your own stable app ID once. Share it across builds.
    let mut config = Config::new("demo-b47a53ac76b286ce");
    config.password = std::env::var("ROOM_PASSWORD").unwrap_or_default();

    if let Ok(relay) = std::env::var("LOCAL_RELAY") {
        config.relays = vec![relay];
        config.loopback = true;
    }

    let wait = Duration::from_secs(10);
    if let Some(code) = std::env::args().nth(1) {
        let mut peer = rtc::join(config, &code).await?;
        peer.send_text(Reliable, "ready").await?;
        let reply = timeout(wait, peer.recv())
            .await
            .ok()
            .flatten()
            .ok_or_else(|| Error::Rtc("no welcome".into()))?;
        println!("{}", String::from_utf8_lossy(&reply.data));
        peer.close().await?;
    } else {
        let mut server = rtc::host(config, |_| Ok(())).await?;
        println!("Share this code: {}", server.room.code());
        if let Some(result) = server.accept().await {
            let mut peer = result?;
            if let Ok(Some(packet)) = timeout(wait, peer.recv()).await
                && packet.channel == Reliable
                && packet.text
                && packet.data == b"ready"
            {
                peer.send_text(Reliable, "welcome").await?;
                // Let the client read the reply and close first.
                let _ = timeout(wait, peer.recv()).await;
            }
            peer.close().await?;
        }
        server.close().await?;
    }
    Ok(())
}
