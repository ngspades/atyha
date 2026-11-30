// The reference peer, for interop tests of the other implementations:
//   node tools/peer.ts host [--app A] [--password P]       prints "CODE XXXX-XXXX", echoes every message
//   node tools/peer.ts join <code> [--app A] [--password P] sends "hi" (reliable) and 3 bytes (unreliable),
//                                                          prints what came back, exits 0 on success
// The echo contract (every atyha example follows it): the host answers a
// text "x" on reliable with "echo x", and sends any binary message back on
// the channel it came by.
import { RTCPeerConnection } from 'node-datachannel/polyfill';
import { hostPeers, joinPeer, displayCode } from '../src/index.ts';

const args = process.argv.slice(2);
const opt = (name: string, d: string) => { const i = args.indexOf('--' + name); return i >= 0 ? args[i + 1] : d; };
const app = opt('app', 'atyha-example');
const password = opt('password', '');
const PC = RTCPeerConnection as any;

if (args[0] === 'host') {
  const host = hostPeers({
    app, password, RTCPeerConnection: PC, meta: { name: 'ts reference host' },
    onOpen: () => console.log(`CODE ${displayCode(host.code)}`),
    onPeer: (peer) => {
      console.log(`PEER ${JSON.stringify(peer.meta ?? null)}`);
      peer.reliable.onmessage = (e) => typeof e.data === 'string' ? peer.reliable.send('echo ' + e.data) : peer.reliable.send(e.data);
      peer.unreliable.onmessage = (e) => peer.unreliable.send(e.data);
    },
  });
  process.on('SIGINT', () => { host.close(); process.exit(0); });
  process.on('SIGTERM', () => { host.close(); process.exit(0); });
} else if (args[0] === 'join' && args[1]) {
  try {
    const peer = await joinPeer({ app, code: args[1], password, RTCPeerConnection: PC, meta: { player: 'ts reference joiner' } });
    console.log(`CONNECTED ${JSON.stringify(peer.meta ?? null)}`);
    const text = await new Promise((r) => { peer.reliable.onmessage = (e) => r(e.data); peer.reliable.send('hi'); });
    const bin = await new Promise<ArrayBuffer>((r) => { peer.unreliable.onmessage = (e) => r(e.data); peer.unreliable.send(new Uint8Array([1, 2, 3])); });
    console.log(`RELIABLE ${text}`);
    console.log(`UNRELIABLE ${Array.from(new Uint8Array(bin)).join(',')}`);
    peer.pc.close();
    setTimeout(() => process.exit(text === 'echo hi' ? 0 : 1), 200);
  } catch (e: any) {
    console.log(`FAILED ${e.code ?? ''} ${e.message}`);
    setTimeout(() => process.exit(2), 200);
  }
} else {
  console.error('usage: peer.ts host|join <code> [--app A] [--password P]');
  process.exit(64);
}
