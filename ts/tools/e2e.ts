// A host and a joiner in one process, over the public Nostr relays and real
// WebRTC (node-datachannel): the code, the password, both channels.
import { RTCPeerConnection } from 'node-datachannel/polyfill';
import { hostPeers, joinPeer, displayCode } from '../src/index.ts';

const t0 = Date.now();
const ms = () => `${Date.now() - t0} ms`;
const password = process.argv[2] ?? '123';
const tryPassword = process.argv[3] ?? password;

const host = hostPeers({
  app: 'atyha-e2e',
  password,
  RTCPeerConnection: RTCPeerConnection as any,
  meta: { name: 'e2e room' },
  onOpen: () => console.log(`host: room ${displayCode(host.code)} open at ${ms()}`),
  onPeer: (peer) => {
    console.log(`host: peer ${JSON.stringify(peer.meta)} connected at ${ms()}`);
    peer.reliable.onmessage = (e) => peer.reliable.send('echo ' + e.data);
    peer.unreliable.onmessage = (e) => peer.unreliable.send(e.data);
  },
});

await new Promise<void>((r) => { const i = setInterval(() => host.open && (clearInterval(i), r()), 50); });
const j0 = Date.now();
try {
  const peer = await joinPeer({ app: 'atyha-e2e', code: displayCode(host.code), password: tryPassword, meta: { player: 'tester' }, RTCPeerConnection: RTCPeerConnection as any });
  console.log(`joiner: connected in ${Date.now() - j0} ms, host meta ${JSON.stringify(peer.meta)}`);
  const echo = await new Promise((r) => { peer.reliable.onmessage = (e) => r(e.data); peer.reliable.send('hi'); });
  const bin = await new Promise<ArrayBuffer>((r) => { peer.unreliable.onmessage = (e) => r(e.data); peer.unreliable.send(new Uint8Array([1, 2, 3])); });
  console.log(`joiner: reliable said "${echo}", unreliable echoed ${new Uint8Array(bin).length} bytes`);
  peer.pc.close();
} catch (e: any) {
  console.log(`joiner: failed after ${Date.now() - j0} ms: ${e.code} ${e.message}`);
}
host.close();
setTimeout(() => process.exit(0), 300);
