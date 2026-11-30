// The echo contract in a browser: host a room (shows its code) or join one.
import { hostPeers, joinPeer, displayCode, type Host } from '../../src/index.ts';

const app = 'atyha-example';
const $ = (id: string) => document.getElementById(id) as HTMLInputElement;
const log = (line: string) => ($('log').textContent += line + '\n');
let host: Host | null = null;

$('host').onclick = () => {
  host?.close();
  host = hostPeers({
    app,
    password: $('hostPassword').value,
    meta: { name: 'browser host' },
    onOpen: () => {
      $('code').textContent = displayCode(host!.code);
      log('room open');
    },
    onPeer: (peer) => {
      log(`peer joined: ${JSON.stringify(peer.meta ?? null)}`);
      peer.reliable.onmessage = (e) => peer.reliable.send(typeof e.data === 'string' ? 'echo ' + e.data : e.data);
      peer.unreliable.onmessage = (e) => peer.unreliable.send(e.data);
    },
  });
};

$('join').onclick = async () => {
  log('joining…');
  try {
    const peer = await joinPeer({ app, code: $('joinCode').value, password: $('joinPassword').value, meta: { player: 'browser' } });
    log(`connected to ${JSON.stringify(peer.meta ?? null)}`);
    peer.reliable.onmessage = (e) => log(`reliable: ${e.data}`);
    peer.unreliable.onmessage = (e) => log(`unreliable: ${new Uint8Array(e.data).join(',')}`);
    peer.reliable.send('hi');
    peer.unreliable.send(new Uint8Array([1, 2, 3]));
  } catch (e: any) {
    log(`failed: ${e.code ?? ''} ${e.message}`);
  }
};
