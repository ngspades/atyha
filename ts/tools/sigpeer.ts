// Signalling-only peer for interop tests with implementations that run without WebRTC
// (fake SDP strings): node tools/sigpeer.ts host|join <code> [--app A] [--password P]
// Directory: host --list <name> [--max N] lists the room (players go 1 -> 2 after 20 s);
//            list [--seconds N] prints ROOMS <json> whenever the list changes.
import { Host, join, displayCode, JoinError, listRooms } from '../src/index.ts';

const args = process.argv.slice(2);
const opt = (f: string, d: string) => (args.indexOf(f) >= 0 ? args[args.indexOf(f) + 1] : d);
const app = opt('--app', 'atyha-example');
const password = opt('--password', '');
const t0 = Date.now();

if (args[0] === 'list') {
  const list = listRooms({ app, onChange: (rooms) => console.log('ROOMS', JSON.stringify(rooms.map((r) => ({ code: r.code, name: r.name, players: r.players, max: r.max, password: r.password, pow: r.pow })))) });
  setTimeout(() => { list.close(); process.exit(0); }, Number(opt('--seconds', '60')) * 1000);
} else if (args[0] === 'host') {
  const name = opt('--list', '');
  const host = new Host({
    app, password, meta: { name: 'ts host' },
    listed: name ? { name, max: Number(opt('--max', '4')), players: 1 } : undefined,
    onOpen: () => console.log('CODE', displayCode(host.code)),
    onOffer: ({ sdp, meta }) => {
      console.log('OFFER', JSON.stringify(meta), sdp);
      return { sdp: 'answer-from-ts' };
    },
  });
  if (name) setTimeout(() => host.setListing({ players: 2 }), 20_000);
  setTimeout(() => { host.close(); setTimeout(() => process.exit(0), 3000); }, Number(opt('--seconds', '90')) * 1000);
} else {
  try {
    const r = await join({ app, code: args[1], password, meta: { player: 'ts joiner' }, makeOffer: async (_ice, hostMeta) => {
      console.log('PAKE ok, host meta', JSON.stringify(hostMeta), `after ${Date.now() - t0} ms`);
      return 'offer-from-ts';
    } });
    console.log('ANSWER', r.sdp, `after ${Date.now() - t0} ms`);
    process.exit(0);
  } catch (e) {
    console.log('FAILED', e instanceof JoinError ? e.code : '', (e as Error).message);
    process.exit(2);
  }
}
