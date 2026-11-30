// Which public Nostr relays forward an ephemeral atyha event to a subscriber, and how fast.
import { schnorr } from '@noble/curves/secp256k1.js';
import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex, hexToBytes, randomBytes } from '@noble/hashes/utils.js';

const relays = process.argv.slice(2);
const KIND = 21490;
const topic = bytesToHex(randomBytes(32));

function makeEvent(content: string) {
  const sk = schnorr.utils.randomSecretKey();
  const pubkey = bytesToHex(schnorr.getPublicKey(sk));
  const created_at = Math.floor(Date.now() / 1000);
  const tags = [['x', topic]];
  const id = bytesToHex(sha256(new TextEncoder().encode(JSON.stringify([0, pubkey, created_at, KIND, tags, content]))));
  const sig = bytesToHex(schnorr.sign(hexToBytes(id), sk));
  return { id, pubkey, created_at, kind: KIND, tags, content, sig };
}

function check(url: string): Promise<string> {
  return new Promise((resolve) => {
    const t0 = Date.now();
    let sub: WebSocket, pub: WebSocket, sent = 0, okMsg = '';
    const done = (s: string) => { try { sub.close(); pub.close(); } catch {} resolve(`${url}  ${s}`); };
    const timer = setTimeout(() => done(`TIMEOUT ${okMsg}`), 8000);
    sub = new WebSocket(url);
    sub.onerror = () => { clearTimeout(timer); done('ERROR sub'); };
    sub.onopen = () => sub.send(JSON.stringify(['REQ', 's1', { kinds: [KIND], '#x': [topic], since: Math.floor(Date.now() / 1000) - 60 }]));
    sub.onmessage = (m) => {
      const msg = JSON.parse(String(m.data));
      if (msg[0] === 'EOSE') {
        pub = new WebSocket(url);
        pub.onerror = () => { clearTimeout(timer); done('ERROR pub'); };
        pub.onmessage = (p) => { const r = JSON.parse(String(p.data)); if (r[0] === 'OK') okMsg = `ok=${r[2]} ${r[3] || ''}`; };
        pub.onopen = () => { sent = Date.now(); pub.send(JSON.stringify(['EVENT', makeEvent('{"v":1,"t":"hello"}')])); };
      } else if (msg[0] === 'EVENT') {
        clearTimeout(timer);
        done(`DELIVERED ${Date.now() - sent} ms (connect+eose ${sent - t0} ms) ${okMsg}`);
      } else if (msg[0] === 'CLOSED' || msg[0] === 'NOTICE') {
        okMsg += ` ${msg[0]}:${msg[2] || msg[1]}`;
      }
    };
  });
}

for (const r of await Promise.all(relays.map(check))) console.log(r);
