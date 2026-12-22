import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { Host, memoryHub, memoryDirHub, listRooms, dirTopicOf, parseDirMessage, roomText, goneText, checkListing } from '../src/index.ts';
import { DirAnnouncer, LS_TEXT } from '../src/directory.ts';
import type { DirBusFactory, DirHandlers, RawInfo, RoomEntry } from '../src/index.ts';
import { checkRawEvent, eventId, leadingZeroBits, mine, mineSync } from '../src/nostr.ts';
import { ALPHABET } from '../src/code.ts';

// The vectors of spec section 11 (vectors/atyha-v1.json, key "directory"): every case runs here.
const vectors = JSON.parse(readFileSync(new URL('../../vectors/atyha-v1.json', import.meta.url), 'utf8'));
const D = vectors.directory;
const APP = 'ngspades';

/** the i-th distinct canonical code */
function codeFor(i: number): string {
  let s = '';
  for (let k = 0; k < 8; k++) {
    s = ALPHABET[i % 25] + s;
    i = Math.floor(i / 25);
  }
  return s;
}

const pk = (i: number) => i.toString(16).padStart(64, '0');

/** a bus that records what is published and lets the test feed the handlers, with no relays and no signatures */
function fakeBus() {
  let handlers: DirHandlers | undefined;
  const published: string[] = [];
  const factory: DirBusFactory = (_topic, h) => {
    handlers = h;
    return {
      async publish(content) {
        published.push(content);
      },
      close() {},
    };
  };
  return {
    factory,
    published,
    feed(content: string, info: Omit<RawInfo, 'id'> & { id?: string }) {
      handlers!.message(content, { id: '0'.repeat(64), ...info });
    },
  };
}

function lister(now: () => number, minPow = 16) {
  const fb = fakeBus();
  const list = listRooms({ app: APP, minPow, bus: fb.factory, now });
  return { fb, list };
}

// ---------------------------------------------------------------- vectors: topic, messages, proof of work

test('the directory topic of the vectors', () => {
  assert.equal(dirTopicOf(D.app), D.dirtopic);
});

test('the messages of the vectors are written as the spec shows them', () => {
  assert.equal(roomText({ code: 'HK4M7TRW', name: 'Sala do Gustavo', n: 1, max: 2, pw: false }), D.messages[0]);
  assert.equal(goneText('HK4M7TRW'), D.messages[1]);
  assert.equal(LS_TEXT, D.messages[2]);
  assert.deepEqual(parseDirMessage(D.messages[0]), { t: 'room', code: 'HK4M7TRW', name: 'Sala do Gustavo', n: 1, max: 2, pw: false });
});

test('the proof of work vector: id, bits, and the nonce from 0', () => {
  const p = D.pow;
  const ev = { pubkey: p.pubkey, created_at: p.created_at, kind: 21490, tags: [['x', D.dirtopic]], content: p.content };
  assert.equal(eventId({ ...ev, tags: p.tags }), p.id);
  assert.equal(leadingZeroBits(p.id), 16);
  const mined = mineSync(ev, 16);
  assert.equal(mined.counter, p.nonce);
  assert.equal(mined.id, p.id);
  assert.deepEqual(mined.ev.tags, p.tags);
});

test('the pow_below vector has one bit, and a lister with minPow 16 refuses it', () => {
  const below = D.pow_below;
  const ev = { id: below.id, pubkey: D.pow.pubkey, created_at: D.pow.created_at, kind: 21490, tags: below.tags, content: D.pow.content };
  const info = checkRawEvent(ev, D.dirtopic, false);
  assert.ok(info);
  assert.equal(info.pow, below.bits);
  assert.equal(info.id, below.id);

  const now = () => D.pow.created_at * 1000;
  const { fb, list } = lister(now);
  fb.feed(D.pow.content, { pubkey: D.pow.pubkey, pow: below.bits, createdAt: D.pow.created_at });
  assert.deepEqual(list.rooms(), []);
  fb.feed(D.pow.content, { pubkey: D.pow.pubkey, pow: D.pow.bits, createdAt: D.pow.created_at });
  assert.equal(list.rooms().length, 1, 'the vector that meets the minimum is listed');
  list.close();
});

test('an event whose id does not match its fields is no event', () => {
  const p = D.pow;
  const ev = { id: p.id, pubkey: p.pubkey, created_at: p.created_at, kind: 21490, tags: p.tags, content: p.content.replace('"n":1', '"n":2') };
  assert.equal(checkRawEvent(ev, D.dirtopic, false), null);
});

test('mining yields to the event loop in slices', async () => {
  let ticked = false;
  setTimeout(() => (ticked = true), 0);
  const base = { pubkey: D.pow.pubkey, created_at: 1, kind: 21490, tags: [['x', D.dirtopic]], content: 'slices' };
  const m = await mine(base, 16, 1);
  assert.ok(leadingZeroBits(m.id) >= 16);
  assert.ok(ticked, 'a timer ran while the search went on');
});

// ---------------------------------------------------------------- vectors: parsing (spec 11.2)

test('every parse vector is accepted or refused as its valid flag says', () => {
  assert.ok(D.parse.length >= 48);
  for (const p of D.parse) {
    const got = parseDirMessage(p.text) !== null;
    assert.equal(got, p.valid, `${p.note}: ${JSON.stringify(p.text)}`);
  }
});

// ---------------------------------------------------------------- vectors: the host's listing (spec 11.2, 11.3, 11.4)

test('every listing_valid vector is accepted by the host listing check', () => {
  for (const e of D.listing_valid) {
    assert.doesNotThrow(() => checkListing({ name: e.name, players: e.players, max: e.max, password: false, pow: e.pow }), JSON.stringify(e));
  }
});

test('every listing_invalid vector throws in the host listing check', () => {
  for (const e of D.listing_invalid) {
    assert.throws(() => checkListing({ name: e.name, players: e.players, max: e.max, password: false, pow: e.pow }), /atyha/, e.note);
  }
});

// ---------------------------------------------------------------- vectors: the lister's scenarios (spec 11.5)

interface Scenario {
  name: string;
  min_pow: number;
  events: { at: number; pubkey: string; pow: number; offset: number; text: string }[];
  checks: { at: number; rooms?: Record<string, unknown>[]; count?: number; has?: string[]; missing?: string[] }[];
}

/** runs one scenario: events in order at their local times, the clock at each check's time, then the asserts */
function runScenario(s: Scenario) {
  let clock = 0;
  const fb = fakeBus();
  const list = listRooms({ app: APP, minPow: s.min_pow, bus: fb.factory, now: () => clock });
  try {
    let next = 0;
    for (const c of s.checks) {
      while (next < s.events.length && s.events[next].at <= c.at) {
        const e = s.events[next++];
        clock = e.at;
        // created_at is the local time in seconds plus the offset (vectors: offset = created_at minus local time)
        fb.feed(e.text, { pubkey: e.pubkey, pow: e.pow, createdAt: Math.floor(e.at / 1000) + e.offset });
      }
      clock = c.at;
      const where = `${s.name} @${c.at}`;
      const rooms = list.rooms();
      const codes = rooms.map((r) => r.code);
      if (c.rooms !== undefined) {
        // each row shows the fields the expected row has (name may be absent in the vector)
        const got = rooms.map((r, i) => {
          const all: Record<string, unknown> = { code: r.code, name: r.name, players: r.players, max: r.max, password: r.password, pow: r.pow };
          const out: Record<string, unknown> = {};
          for (const k of Object.keys(c.rooms![i] ?? {})) out[k] = all[k];
          return out;
        });
        assert.deepEqual(got, c.rooms, where);
      }
      if (c.count !== undefined) assert.equal(rooms.length, c.count, `${where} count`);
      for (const code of c.has ?? []) assert.ok(codes.includes(code), `${where} has ${code}`);
      for (const code of c.missing ?? []) assert.ok(!codes.includes(code), `${where} missing ${code}`);
    }
  } finally {
    list.close();
  }
}

test('every directory scenario of the vectors holds', () => {
  assert.ok(D.scenarios.length >= 8);
  for (const s of D.scenarios as Scenario[]) runScenario(s);
});

// ---------------------------------------------------------------- the lister: the rules the vectors do not spell out

test('minPow must be 1 to 40 bits', () => {
  const fb = fakeBus();
  for (const bad of [0, 41, 16.5, NaN]) {
    assert.throws(() => listRooms({ app: APP, minPow: bad, bus: fb.factory }), /minPow/, String(bad));
  }
  const ok = listRooms({ app: APP, minPow: 40, bus: fb.factory });
  ok.close();
});

test('rooms() is sorted by code, byte order', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  for (const c of ['ZZZZZZZZ', 'AAAAAAAA', 'MMMMMMMM']) {
    fb.feed(roomText({ code: c, name: '', n: 1, max: 2, pw: false }), { pubkey: pk(c.charCodeAt(0)), pow: 16, createdAt: t / 1000 });
  }
  assert.deepEqual(list.rooms().map((r) => r.code), ['AAAAAAAA', 'MMMMMMMM', 'ZZZZZZZZ']);
  list.close();
});

test('a lister sees gone only from the key that listed the room, and the entry leaves the list', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  const code = codeFor(1);
  fb.feed(roomText({ code, name: 'a', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, createdAt: t / 1000 });
  fb.feed(goneText(code), { pubkey: pk(2), pow: 16, createdAt: t / 1000 });
  assert.equal(list.rooms().length, 1);
  fb.feed(goneText(code), { pubkey: pk(1), pow: 16, createdAt: t / 1000 });
  assert.deepEqual(list.rooms(), []);
  list.close();
});

test('an ls is not a room', () => {
  const { fb, list } = lister(() => 1_000_000);
  fb.feed(LS_TEXT, { pubkey: pk(1), pow: 30, createdAt: 1000 });
  assert.deepEqual(list.rooms(), []);
  list.close();
});

test('the lister publishes ls once subscribed', () => {
  const fb = fakeBus();
  const handlers: { ready?: () => void } = {};
  const list = listRooms({
    app: APP,
    bus: (topic, h) => {
      handlers.ready = h.ready;
      return fb.factory(topic, h);
    },
    now: () => 1_000_000,
  });
  handlers.ready!();
  assert.deepEqual(fb.published, [LS_TEXT]);
  list.close();
});

test('a host answers ls once: not again within 10 s of its last room (spec 11.4)', async () => {
  const fb = fakeBus();
  const ann = new DirAnnouncer({
    app: APP,
    code: codeFor(9),
    bus: fb.factory,
    pow: 1,
    state: () => ({ name: 'x', max: 2, players: 1, password: false, pow: 1 }),
  });
  ann.start();
  await new Promise((r) => setTimeout(r, 10));
  assert.equal(fb.published.length, 1, 'the room is published when it opens');
  fb.feed(LS_TEXT, { pubkey: pk(9), pow: 0, createdAt: 0 });
  await new Promise((r) => setTimeout(r, 2_200));
  assert.equal(fb.published.length, 1, 'the ls is not answered: a room went out a moment ago');
  ann.close();
});

// ---------------------------------------------------------------- the Nostr directory bus, with a fake relay socket

class FakeWS {
  static made: FakeWS[] = [];
  readyState = 0;
  sent: string[] = [];
  onopen?: () => void;
  onmessage?: (e: { data: string }) => void;
  onclose?: () => void;
  onerror?: () => void;
  constructor(_url: string) {
    FakeWS.made.push(this);
    queueMicrotask(() => {
      this.readyState = 1;
      this.onopen?.();
    });
  }
  send(text: string) {
    this.sent.push(text);
  }
  close() {
    this.readyState = 3;
  }
}

test('the Nostr directory bus: signed events with proof of work, checked by the other side', async () => {
  const { nostrDirBus } = await import('../src/index.ts');
  const topic = dirTopicOf(APP);
  const opts = { relays: ['wss://one.example'], WebSocket: FakeWS as any };
  const got: { content: string; info: RawInfo }[] = [];
  const a = nostrDirBus(opts)(topic, { message() {}, ready() {} });
  const b = nostrDirBus(opts)(topic, { message: (content, info) => got.push({ content, info }), ready() {} });
  await new Promise((r) => setTimeout(r, 5));
  const [wsA, wsB] = FakeWS.made;
  // b subscribes: the relay confirms, then delivers a's event
  const sub = JSON.parse(wsB.sent[0]);
  assert.equal(sub[0], 'REQ');
  assert.deepEqual(sub[2]['#x'], [topic]);
  wsB.onmessage!({ data: JSON.stringify(['EOSE', sub[1]]) });

  await a.publish(roomText({ code: codeFor(7), name: 'n', n: 1, max: 2, pw: false }), { pow: 8 });
  await a.publish(LS_TEXT); // no proof
  const events = wsA.sent.filter((s) => s.startsWith('["EVENT"')).map((s) => JSON.parse(s)[1]);
  assert.equal(events.length, 2);
  assert.ok(events[0].tags.some((t: string[]) => t[0] === 'nonce' && t[2] === '8'));
  for (const ev of events) wsB.onmessage!({ data: JSON.stringify(['EVENT', sub[1], ev]) });
  assert.equal(got.length, 2);
  assert.ok(got[0].info.pow >= 8);
  assert.equal(got[0].info.pubkey, events[0].pubkey);

  // a tampered content is not delivered
  wsB.onmessage!({ data: JSON.stringify(['EVENT', sub[1], { ...events[0], content: events[0].content.replace('"n":1', '"n":2') }]) });
  // a forged signature is not delivered either
  wsB.onmessage!({ data: JSON.stringify(['EVENT', sub[1], { ...events[1], sig: '00'.repeat(64) }]) });
  assert.equal(got.length, 2);
  a.close();
  b.close();
});

// ---------------------------------------------------------------- end to end on the in-memory hubs

async function waitFor(check: () => boolean, ms = 8_000): Promise<void> {
  const until = Date.now() + ms;
  while (!check()) {
    if (Date.now() > until) throw new Error('timed out');
    await new Promise((r) => setTimeout(r, 20));
  }
}

test('a listed host is seen by a lister, updates, and goes at close', async () => {
  const dir = memoryDirHub();
  const host = new Host({
    app: APP,
    password: 'pw',
    bus: memoryHub(),
    listed: { name: 'Sala', max: 2, pow: 8, dirBus: dir },
    onOffer: ({ sdp }) => ({ sdp }),
  });
  const list = listRooms({ app: APP, minPow: 8, bus: dir });
  const mine = (): RoomEntry | undefined => list.rooms().find((r) => r.code === host.code);

  await waitFor(() => mine() !== undefined);
  const first = mine()!;
  assert.equal(first.name, 'Sala');
  assert.equal(first.players, 1);
  assert.equal(first.max, 2);
  assert.equal(first.password, true, 'a password was given');
  assert.ok(first.pow >= 8);

  host.setListing({ players: 2, name: 'Sala 2' });
  await waitFor(() => mine()?.players === 2 && mine()?.name === 'Sala 2');

  // password and pow cannot be changed by setListing: the room keeps its password flag
  (host as unknown as { setListing(c: object): void }).setListing({ password: false, players: 1, name: 'Sala 3' });
  await waitFor(() => mine()?.name === 'Sala 3');
  assert.equal(mine()!.password, true);

  host.close();
  await waitFor(() => mine() === undefined, 4_000);
  list.close();
});

test('the listing is checked when it is made', () => {
  const dir = memoryDirHub();
  const onOffer = ({ sdp }: { sdp: string }) => ({ sdp });
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 0, dirBus: dir }, onOffer }), /max/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: {} as any, onOffer }), /max/, 'max is required');
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 2, players: 3, dirBus: dir }, onOffer }), /players/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 2, pow: 0, dirBus: dir }, onOffer }), /proof of work/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 2, pow: 41, dirBus: dir }, onOffer }), /proof of work/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { name: 'a\tb', max: 2, dirBus: dir }, onOffer }), /name/);
  const host = new Host({ app: APP, bus: memoryHub(), onOffer });
  assert.throws(() => host.setListing({ players: 1 }), /no listing/);
  host.close();
});

test('setListing refuses a value out of range and leaves the listing as it was', () => {
  const dir = memoryDirHub();
  const host = new Host({ app: APP, bus: memoryHub(), listed: { max: 2, dirBus: dir }, onOffer: ({ sdp }) => ({ sdp }) });
  assert.throws(() => host.setListing({ max: 256 }), /max/);
  assert.throws(() => host.setListing({ players: 3 }), /players/);
  assert.throws(() => host.setListing({ name: 'x'.repeat(33) }), /name/);
  host.setListing({ max: 4, players: 3 }); // in range: accepted
  host.close();
});

test('unlist takes an open room off the directory and list puts it back with a new key (spec 11.4)', async () => {
  const dir = memoryDirHub();
  const hub = memoryHub();
  const host = new Host({ app: APP, bus: hub, listed: { name: 'Sala', max: 2, pow: 8, dirBus: dir }, onOffer: ({ sdp }) => ({ sdp }) });
  const list = listRooms({ app: APP, minPow: 8, bus: dir });
  const mine = (): RoomEntry | undefined => list.rooms().find((r) => r.code === host.code);

  await waitFor(() => mine() !== undefined);
  assert.equal(host.listed, true);

  host.unlist();
  assert.equal(host.listed, false);
  await waitFor(() => mine() === undefined, 4_000);
  assert.equal(host.open, true, 'the room itself stays open');
  host.unlist(); // not listed: nothing happens

  // while it is not listed a change is kept and nothing is published
  host.setListing({ players: 2 });
  await new Promise((r) => setTimeout(r, 300));
  assert.equal(mine(), undefined);

  // at once, in the same second as the gone: the new key is not hidden by the tombstone
  host.list();
  assert.equal(host.listed, true);
  await waitFor(() => mine() !== undefined, 4_000);
  assert.equal(mine()!.players, 2, 'the change made while unlisted is listed');
  assert.equal(mine()!.name, 'Sala');
  host.list(); // listed, no values: nothing happens
  assert.throws(() => host.list({ max: 4, dirBus: dir }), /listed already/);

  host.close();
  await waitFor(() => mine() === undefined, 4_000);
  assert.throws(() => host.list(), /closed/);
  list.close();
});

test('a host that was never listed can be listed later, and list checks its values', async () => {
  const dir = memoryDirHub();
  const host = new Host({ app: APP, password: 'pw', bus: memoryHub(), onOffer: ({ sdp }) => ({ sdp }) });
  const list = listRooms({ app: APP, minPow: 8, bus: dir });
  const mine = (): RoomEntry | undefined => list.rooms().find((r) => r.code === host.code);

  assert.equal(host.listed, false);
  assert.throws(() => host.list(), /nothing to list/);
  assert.throws(() => host.list({ max: 0, dirBus: dir }), /max/);
  assert.equal(host.listed, false, 'a refused listing lists nothing');

  host.list({ name: 'Depois', max: 4, pow: 8, dirBus: dir });
  await waitFor(() => mine() !== undefined, 4_000);
  assert.equal(mine()!.name, 'Depois');
  assert.equal(mine()!.password, true, 'the default is whether the room has a password');

  // a new listing may set password and pow again
  host.unlist();
  await waitFor(() => mine() === undefined, 4_000);
  host.list({ name: 'Outra', max: 2, password: false, pow: 8, dirBus: dir });
  await waitFor(() => mine()?.name === 'Outra', 4_000);
  assert.equal(mine()!.password, false);
  host.close();
  list.close();
});

test('the gone of a listing goes out before the first room of the next one, however list and unlist interleave', async () => {
  // a directory bus whose gone is slow to publish: the order of arrival is what a lister would get
  const sent: string[] = [];
  const slow: DirBusFactory = () => ({
    async publish(content) {
      const t = parseDirMessage(content)!.t;
      if (t === 'gone') await new Promise((r) => setTimeout(r, 150));
      sent.push(t);
    },
    close() {},
  });
  const host = new Host({ app: APP, bus: memoryHub(), listed: { max: 2, pow: 1, dirBus: slow }, onOffer: ({ sdp }) => ({ sdp }) });
  await waitFor(() => sent.includes('room'));
  host.unlist();
  host.list();
  host.unlist(); // the second listing never started: its close must not let the third overtake the first gone
  host.list();
  await waitFor(() => sent.filter((t) => t === 'room').length >= 2, 4_000);
  const gone = sent.indexOf('gone');
  assert.ok(gone > 0, 'the gone was sent');
  assert.ok(sent.slice(0, gone).every((t) => t === 'room'), 'only rooms of the first listing before it');
  assert.equal(sent.filter((t) => t === 'gone').length, 1, 'a listing that never started sends no gone');
  host.close();
});
