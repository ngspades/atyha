import { test } from 'node:test';
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { Host, memoryHub, memoryDirHub, listRooms, dirTopicOf, parseDirMessage, roomText, goneText } from '../src/index.ts';
import { LS_TEXT } from '../src/directory.ts';
import type { DirBusFactory, DirHandlers, RawInfo, RoomEntry } from '../src/index.ts';
import { checkRawEvent, eventId, leadingZeroBits, mine, mineSync } from '../src/nostr.ts';
import { ALPHABET } from '../src/code.ts';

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

/** a bus that records what is published and lets the test feed the handlers */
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
    feed(content: string, info: Partial<RawInfo> & { pubkey: string; pow: number; at: number }) {
      handlers!.message(content, { id: '0'.repeat(64), createdAt: Math.floor(info.at / 1000), ...info });
    },
  };
}

function lister(now: () => number, minPow = 16) {
  const fb = fakeBus();
  const list = listRooms({ app: APP, minPow, bus: fb.factory, now });
  return { fb, list };
}

// ---------------------------------------------------------------- vectors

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
  assert.equal(mined.counter, 16868);
  assert.equal(mined.id, p.id);
  assert.deepEqual(mined.ev.tags, p.tags);
});

test('the pow_below vector has one bit, and a lister with minPow 16 refuses it', () => {
  const below = D.pow_below;
  const ev = { id: below.id, pubkey: D.pow.pubkey, created_at: D.pow.created_at, kind: 21490, tags: below.tags, content: D.pow.content };
  const info = checkRawEvent(ev, D.dirtopic, false);
  assert.ok(info);
  assert.equal(info.pow, 1);
  assert.equal(info.id, below.id);

  const now = () => D.pow.created_at * 1000;
  const { fb, list } = lister(now);
  fb.feed(D.pow.content, { pubkey: D.pow.pubkey, pow: 1, at: now() });
  assert.deepEqual(list.rooms(), []);
  // the vector that meets the minimum is listed
  fb.feed(D.pow.content, { pubkey: D.pow.pubkey, pow: 16, at: now() });
  assert.equal(list.rooms().length, 1);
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

// ---------------------------------------------------------------- parsing

test('valid messages', () => {
  assert.deepEqual(parseDirMessage('{"v":1,"t":"ls"}'), { t: 'ls' });
  assert.deepEqual(parseDirMessage('{"t":"ls","v":1,"extra":[1]}'), { t: 'ls' }); // any order, unknown fields ignored
  assert.deepEqual(parseDirMessage('{"v":1,"t":"gone","code":"HK4M7TRW"}'), { t: 'gone', code: 'HK4M7TRW' });
  assert.deepEqual(parseDirMessage('{"v":1,"t":"room","code":"HK4M7TRW","name":"","n":0,"max":255,"pw":true}'), {
    t: 'room',
    code: 'HK4M7TRW',
    name: '',
    n: 0,
    max: 255,
    pw: true,
  });
  // 32 code points, though 64 UTF-16 units
  const emoji = '\u{1F600}'.repeat(32);
  assert.ok(parseDirMessage(roomText({ code: 'HK4M7TRW', name: emoji, n: 1, max: 2, pw: false })));
});

test('invalid messages are refused', () => {
  const room = (over: Record<string, unknown>) => JSON.stringify({ v: 1, t: 'room', code: 'HK4M7TRW', name: 'x', n: 1, max: 2, pw: false, ...over });
  const bad = [
    'not json',
    '[]',
    'null',
    '{"v":2,"t":"ls"}',
    '{"v":"1","t":"ls"}',
    '{"t":"ls"}',
    '{"v":1,"t":"hello"}',
    '{"v":1,"t":"gone","code":"hk4m7trw"}', // not canonical
    '{"v":1,"t":"gone","code":"HK4M7TR"}', // short
    '{"v":1,"t":"gone","code":"HK4M7TRO"}', // O is not in the alphabet
    '{"v":1,"t":"gone","code":"HK4M7TR0"}',
    '{"v":1,"t":"gone"}',
    room({ code: 'hk4m7trw' }),
    room({ code: 'HK4M7TRG' }),
    room({ name: 'a\nb' }), // a control character
    room({ name: 'tab\there' }),
    room({ name: 'a'.repeat(33) }), // 33 code points
    room({ name: undefined }),
    room({ name: 5 }),
    room({ n: 3 }), // n > max
    room({ n: -1 }),
    room({ n: 1.5 }),
    room({ n: '1' }),
    room({ max: 0 }),
    room({ max: 256 }),
    room({ max: 2.5 }),
    room({ pw: 'false' }),
    room({ pw: undefined }),
  ];
  for (const text of bad) assert.equal(parseDirMessage(text), null, text);
});

// ---------------------------------------------------------------- the lister (spec 11.5)

test('first seen wins, and gone only from the same pubkey', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  const code = codeFor(1);
  fb.feed(roomText({ code, name: 'first', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  fb.feed(roomText({ code, name: 'second', n: 2, max: 2, pw: false }), { pubkey: pk(2), pow: 30, at: t });
  assert.equal(list.rooms()[0].name, 'first');
  fb.feed(goneText(code), { pubkey: pk(2), pow: 16, at: t });
  assert.equal(list.rooms().length, 1, 'gone from another pubkey is ignored');
  fb.feed(goneText(code), { pubkey: pk(1), pow: 16, at: t });
  assert.deepEqual(list.rooms(), []);
  list.close();
});

test('the same pubkey replaces its entry', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  fb.feed(roomText({ code: codeFor(2), name: 'a', n: 1, max: 4, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  fb.feed(roomText({ code: codeFor(2), name: 'b', n: 3, max: 4, pw: true }), { pubkey: pk(1), pow: 17, at: t });
  assert.deepEqual(list.rooms().map(({ name, players, password, pow }) => ({ name, players, password, pow })), [
    { name: 'b', players: 3, password: true, pow: 17 },
  ]);
  list.close();
});

test('an entry expires 75 s after its last room', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  fb.feed(roomText({ code: codeFor(3), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  t += 70_000;
  fb.feed(roomText({ code: codeFor(3), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  t += 74_999;
  assert.equal(list.rooms().length, 1);
  t += 1;
  assert.equal(list.rooms().length, 0, 'gone 75 s after the last room');
  list.close();
});

test('the lowest proof of work is refused below the minimum, and the clock skew is 60 s', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  const msg = roomText({ code: codeFor(4), name: '', n: 1, max: 2, pw: false });
  fb.feed(msg, { pubkey: pk(1), pow: 15, at: t });
  assert.equal(list.rooms().length, 0);
  fb.feed(msg, { pubkey: pk(1), pow: 16, createdAt: t / 1000 - 61, at: t });
  assert.equal(list.rooms().length, 0, 'created 61 s ago');
  fb.feed(msg, { pubkey: pk(1), pow: 16, createdAt: t / 1000 - 59, at: t });
  assert.equal(list.rooms().length, 1);
  list.close();
});

test('at most 4 entries per pubkey, the lowest proof of work is evicted by a higher one only', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  for (let i = 0; i < 4; i++) fb.feed(roomText({ code: codeFor(10 + i), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  assert.equal(list.rooms().length, 4);
  fb.feed(roomText({ code: codeFor(20), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 16, at: t });
  assert.equal(list.rooms().length, 4, 'an equal one does not evict');
  assert.ok(!list.rooms().some((r) => r.code === codeFor(20)));
  fb.feed(roomText({ code: codeFor(20), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1), pow: 17, at: t });
  assert.equal(list.rooms().length, 4);
  assert.ok(list.rooms().some((r) => r.code === codeFor(20)));
  list.close();
});

test('at most 256 entries, evicted by proof of work', () => {
  let t = 1_000_000;
  const { fb, list } = lister(() => t);
  for (let i = 0; i < 256; i++) fb.feed(roomText({ code: codeFor(100 + i), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(1000 + i), pow: 16, at: t });
  assert.equal(list.rooms().length, 256);
  fb.feed(roomText({ code: codeFor(999), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(5000), pow: 16, at: t });
  assert.equal(list.rooms().length, 256, 'full, and not more bits: ignored');
  fb.feed(roomText({ code: codeFor(999), name: '', n: 1, max: 2, pw: false }), { pubkey: pk(5000), pow: 19, at: t });
  assert.equal(list.rooms().length, 256);
  assert.ok(list.rooms().some((r) => r.code === codeFor(999)));
  list.close();
});

test('ls is not a room; the lister publishes ls once subscribed', () => {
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
  assert.equal(got[1].info.pow >= 0, true);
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

  host.close();
  await waitFor(() => mine() === undefined, 4_000);
  list.close();
});

test('the listing is checked when it is made', () => {
  const dir = memoryDirHub();
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 0, dirBus: dir }, onOffer: ({ sdp }) => ({ sdp }) }), /max/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { max: 2, players: 3, dirBus: dir }, onOffer: ({ sdp }) => ({ sdp }) }), /players/);
  assert.throws(() => new Host({ app: APP, bus: memoryHub(), listed: { name: 'a\tb', dirBus: dir }, onOffer: ({ sdp }) => ({ sdp }) }), /name/);
  const host = new Host({ app: APP, bus: memoryHub(), onOffer: ({ sdp }) => ({ sdp }) });
  assert.throws(() => host.setListing({ players: 1 }), /not listed/);
  host.close();
});
