// spec section 10: fixed inputs, every intermediate value. Every
// implementation reproduces this file.
import { bytesToHex, hexToBytes } from '@noble/hashes/utils.js';
import { calculateGenerator, generatorString, lvCat, scalarMultVfy, share, isk } from '../src/cpace.ts';
import { b64u, ciOf, keysOf, prsOf, seal, topicOf } from '../src/protocol.ts';
import { parseCode } from '../src/code.ts';

const enc = new TextEncoder();
const app = 'ngspades';
const code = 'HK4M7TRW';
const out: any = { protocol: 'atyha/1', note: 'hex unless named b64u; strings are UTF-8', cases: [] };

out.lv_cat = { args: ['1234', '5', '', '678'], hex: bytesToHex(lvCat(...['1234', '5', '', '678'].map((s) => enc.encode(s)))) };
out.parse = [
  ['HK4M-7TRW', 'HK4M7TRW'], ['hk4m 7trw', 'HK4M7TRW'], ['ngspades://HK4M7TRW', 'HK4M7TRW'], ['\tHK4M - 7TRW ', 'HK4M7TRW'],
  ['HK4M-7TR', null], ['HK4M-7TRW9', null], ['HK4M-7TR0', null], ['HK4M-7TRG', null], ['HK4M_7TRW', null], ['', null],
].map(([text, canonical]) => {
  if (parseCode(text as string) !== canonical) throw new Error('parse vector ' + text);
  return { text, canonical };
});

for (const password of ['', '123', 'senha com acentuação ✓']) {
  const sid = hexToBytes('00112233445566778899aabbccddeeff');
  const ya = hexToBytes('da3d23700a9e5699258aef94dc060dfda5ebb61f02a5ea77fad53f4ff0976d08');
  const yb = hexToBytes('d2316b454718c35362d83d69df6320f38578ed5984651435e2949762d900b80d');
  const prs = prsOf(code, password), ci = ciOf(app);
  const A = share(prs, ci, sid, ya), B = share(prs, ci, sid, yb);
  const K = scalarMultVfy(ya, B.Y)!;
  const I = isk(sid, K, A.Y, new Uint8Array(0), B.Y, new Uint8Array(0));
  const keys = keysOf(I, sid);
  // sealed payloads: the plaintext is given as text, since JSON writers differ
  const sealText = (key: Uint8Array, n: number, t: string, text: string) => {
    const c = seal(key, n, t, sid, JSON.parse(text));
    if (JSON.stringify(JSON.parse(text)) !== text) throw new Error('vector plaintext must be compact JSON');
    return { key: key === keys.hj ? 'k_hj' : 'k_jh', n, t, plaintext: text, c_b64u: c };
  };
  out.cases.push({
    app, code, password,
    topic: topicOf(app, code),
    prs: bytesToHex(prs), ci: bytesToHex(ci), sid: bytesToHex(sid), sid_b64u: b64u(sid),
    generator_string: bytesToHex(generatorString(prs, ci, sid)),
    g: bytesToHex(calculateGenerator(prs, ci, sid)),
    ya, yb: undefined,
    Ya: bytesToHex(A.Y), Yb: bytesToHex(B.Y), K: bytesToHex(K), ISK: bytesToHex(I),
    k_hj: bytesToHex(keys.hj), k_jh: bytesToHex(keys.jh),
    sealed: [
      sealText(keys.hj, 0, 'pake', '{"ice":[{"urls":"stun:stun.l.google.com:19302"}],"meta":{"name":"Sala do Gustavo"}}'),
      sealText(keys.jh, 0, 'offer', '{"sdp":"v=0\\r\\n","meta":{"player":"p1"}}'),
      sealText(keys.hj, 1, 'answer', '{"sdp":"v=0\\r\\n"}'),
      sealText(keys.hj, 1, 'reject', '{"reason":"server full"}'),
    ],
  });
  const c = out.cases[out.cases.length - 1];
  c.ya = bytesToHex(ya);
  c.yb = bytesToHex(yb);
}

// spec section 11: the directory topic and a mined event (NIP-13)
{
  const { sha256 } = await import('@noble/hashes/sha2.js');
  const dirtopic = bytesToHex(sha256(lvCat(enc.encode('atyha/1 directory'), enc.encode(app))));
  const pubkey = '79be667ef9dcbbac55a06295ce870b07029bfcdb2dce28d959f2815b16f81798';
  const created_at = 1764547200;
  const content = '{"v":1,"t":"room","code":"HK4M7TRW","name":"Sala do Gustavo","n":1,"max":2,"pw":false}';
  const eventId = (tags: string[][]) => bytesToHex(sha256(enc.encode(JSON.stringify([0, pubkey, created_at, 21490, tags, content]))));
  const bitsOf = (hex: string) => { let n = 0; for (const ch of hex) { const v = parseInt(ch, 16); if (v === 0) n += 4; else { n += Math.clz32(v) - 28; break; } } return n; };
  const target = 16;
  let nonce = 0;
  let tags: string[][] = [];
  for (;; nonce++) { tags = [['x', dirtopic], ['nonce', String(nonce), String(target)]]; if (bitsOf(eventId(tags)) >= target) break; }
  const id = eventId(tags);
  out.directory = {
    app, dirtopic,
    messages: [
      content,
      '{"v":1,"t":"gone","code":"HK4M7TRW"}',
      '{"v":1,"t":"ls"}',
    ],
    note: 'event id = hex(sha256(utf8(json([0, pubkey, created_at, kind, tags, content])))) as in NIP-01; pow is the count of leading zero bits of the id; nonce is the smallest counter from 0 that reaches the target',
    pow: { pubkey, created_at, kind: 21490, tags, content, id, bits: bitsOf(id), target, nonce },
    pow_below: { tags: [['x', dirtopic], ['nonce', '0', String(target)]], id: eventId([['x', dirtopic], ['nonce', '0', String(target)]]), bits: bitsOf(eventId([['x', dirtopic], ['nonce', '0', String(target)]])) },
  };
}

// spec section 11: what every implementation must accept, refuse and list the same way
{
  const room = (o: Record<string, unknown>) => JSON.stringify({ v: 1, t: 'room', code: 'HK4M7TRW', name: 'x', n: 1, max: 2, pw: false, ...o });
  const raw = (t: string) => t;
  const cp = (n: number) => 'a'.repeat(n);
  const parse: Array<{ text: string; valid: boolean; note: string }> = [
    [room({}), true, 'plain room'],
    [room({ name: '' }), true, 'empty name'],
    [room({ name: cp(32) }), true, '32 code points'],
    [room({ name: '😀'.repeat(32) }), true, '32 emoji are 32 code points'],
    [room({ name: cp(33) }), false, '33 code points'],
    [room({ name: '😀'.repeat(33) }), false, '33 emoji'],
    [room({ name: 'a\u0007b' }), false, 'control character U+0007'],
    [room({ name: 'a\u007fb' }), false, 'control character U+007F'],
    [room({ name: 'a\u0085b' }), false, 'control character U+0085'],
    [room({ name: 'ação ✓' }), true, 'non-ASCII name'],
    [room({ code: 'hk4m7trw' }), false, 'lower case code'],
    [room({ code: 'HK4M-7TRW' }), false, 'code with a dash'],
    [room({ code: 'HK4M7TR' }), false, '7 symbols'],
    [room({ code: 'HK4M7TRW9' }), false, '9 symbols'],
    [room({ code: 'HK4M7TR0' }), false, 'symbol outside the alphabet'],
    [room({ n: 0, max: 1 }), true, 'empty room'],
    [room({ n: 2, max: 2 }), true, 'full room'],
    [room({ n: 3, max: 2 }), false, 'n above max'],
    [room({ n: -1 }), false, 'negative n'],
    [room({ max: 0 }), false, 'max 0'],
    [room({ max: 255, n: 255 }), true, 'max 255'],
    [room({ max: 256 }), false, 'max 256'],
    [room({ n: 1.5 }), false, 'fractional n'],
    [room({ n: '1' }), false, 'n as string'],
    [room({ n: null }), false, 'n null'],
    [room({ pw: 0 }), false, 'pw as number'],
    [room({ pw: 'true' }), false, 'pw as string'],
    [room({ pw: true }), true, 'password room'],
    [room({ v: 2 }), false, 'wrong version'],
    [room({ v: '1' }), false, 'version as string'],
    [room({ t: 'rooms' }), false, 'unknown type'],
    [room({ extra: 1 }), true, 'unknown fields are ignored'],
    ['{"pw":false,"max":2,"n":1,"name":"x","code":"HK4M7TRW","t":"room","v":1}', true, 'any field order'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","name":"x","n":1.0,"max":2e0,"pw":false}', true, 'integer values spelled 1.0 and 2e0'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","name":"x","n":1,"max":2}', false, 'missing pw'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","n":1,"max":2,"pw":false}', false, 'missing name'],
    ['{"v":1,"t":"room","name":"x","n":1,"max":2,"pw":false}', false, 'missing code'],
    ['{"v":1.0,"t":"ls"}', true, 'version spelled 1.0'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","name":"\\ud800","n":1,"max":2,"pw":false}', false, 'lone high surrogate in the name'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","name":"\\udc00x","n":1,"max":2,"pw":false}', false, 'lone low surrogate in the name'],
    ['{"v":1,"t":"room","code":"HK4M7TRW","name":"\\ud83d\\ude00","n":1,"max":2,"pw":false}', true, 'a surrogate pair is one code point'],
    ['{"v":1,"t":"gone","code":"HK4M7TRW"}', true, 'gone'],
    ['{"v":1,"t":"gone","code":"HK4M7TRW","extra":true}', true, 'gone with an unknown field'],
    ['{"v":1,"t":"gone"}', false, 'gone without code'],
    ['{"v":1,"t":"gone","code":"hk4m7trw"}', false, 'gone with a lower case code'],
    ['{"v":1,"t":"ls"}', true, 'ls'],
    ['{"v":1,"t":"ls","code":"HK4M7TRW"}', true, 'ls with an unknown field'],
    ['{"v":1}', false, 'no type'],
    ['[]', false, 'an array'],
    ['"room"', false, 'a string'],
    ['not json', false, 'not JSON'],
    ['', false, 'empty'],
  ].map(([text, valid, note]) => ({ text: raw(text as string), valid: valid as boolean, note: note as string }));

  const listing_valid = [
    { name: '', players: 0, max: 1, pow: 1 },
    { name: cp(32), players: 255, max: 255, pow: 40 },
    { name: '😀'.repeat(32), players: 1, max: 2, pow: 18 },
  ];
  const listing_invalid = [
    { name: 'x', players: 1, max: 0, pow: 18, note: 'max 0' },
    { name: 'x', players: 1, max: 256, pow: 18, note: 'max 256' },
    { name: 'x', players: 3, max: 2, pow: 18, note: 'players above max' },
    { name: 'x', players: -1, max: 2, pow: 18, note: 'negative players' },
    { name: cp(33), players: 1, max: 2, pow: 18, note: 'name of 33 code points' },
    { name: 'a\u0007', players: 1, max: 2, pow: 18, note: 'name with a control character' },
    { name: 'x', players: 1, max: 2, pow: 0, note: 'pow 0' },
    { name: 'x', players: 1, max: 2, pow: 41, note: 'pow 41' },
  ];

  // events arrive in order; `at` is the lister's local time in ms from the start; `offset` is created_at minus
  // the local time in seconds. A check at time T happens after delivering every event with at <= T.
  const pk = (n: number) => n.toString(16).padStart(64, '0');
  const A = 'ABCDEFHJKMNPRTUVWXYZ34579';
  const code = (i: number) => 'AAAAAA' + A[Math.floor(i / 25)] + A[i % 25];
  const msg = (t: string, c: string, o: Record<string, unknown> = {}) => t === 'gone' ? JSON.stringify({ v: 1, t: 'gone', code: c }) : JSON.stringify({ v: 1, t: 'room', code: c, name: 'n', n: 1, max: 2, pw: false, ...o });
  const ev = (at: number, pubkey: number, pow: number, text: string, offset = 0) => ({ at, pubkey: pk(pubkey), pow, offset, text });
  const row = (c: string, name: string, n: number, max: number, pw: boolean, pow: number) => ({ code: c, name, players: n, max, password: pw, pow });
  const scenarios: any[] = [
    {
      name: 'first seen wins; the same key replaces; gone only from the same key',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA', { name: 'one' })),
        ev(1000, 2, 20, msg('room', 'AAAAAAAA', { name: 'evil' })),
        ev(2000, 1, 17, msg('room', 'AAAAAAAA', { name: 'uno', n: 2, pw: true })),
        ev(3000, 2, 20, msg('gone', 'AAAAAAAA')),
        ev(4000, 1, 16, msg('gone', 'AAAAAAAA')),
        ev(5000, 2, 16, msg('room', 'AAAAAAAA', { name: 'new owner' })),
      ],
      checks: [
        { at: 0, rooms: [row('AAAAAAAA', 'one', 1, 2, false, 16)] },
        { at: 1000, rooms: [row('AAAAAAAA', 'one', 1, 2, false, 16)] },
        { at: 2000, rooms: [row('AAAAAAAA', 'uno', 2, 2, true, 17)] },
        { at: 3000, rooms: [row('AAAAAAAA', 'uno', 2, 2, true, 17)] },
        { at: 4000, rooms: [] },
        { at: 5000, rooms: [row('AAAAAAAA', 'new owner', 1, 2, false, 16)] },
      ],
    },
    {
      name: 'proof of work minimum, clock skew of 60 s, gone needs its proof too',
      min_pow: 16,
      events: [
        ev(0, 1, 15, msg('room', 'BBBBBBBB')),
        ev(0, 1, 16, msg('room', 'CCCCCCCC'), 61),
        ev(0, 1, 16, msg('room', 'DDDDDDDD'), -61),
        ev(0, 1, 16, msg('room', 'EEEEEEEE'), 60),
        ev(0, 1, 16, msg('room', 'FFFFFFFF'), -60),
        ev(100, 1, 15, msg('gone', 'EEEEEEEE')),
      ],
      checks: [{ at: 100, rooms: [row('EEEEEEEE', 'n', 1, 2, false, 16), row('FFFFFFFF', 'n', 1, 2, false, 16)] }],
    },
    {
      name: 'an entry lives 75 s from the last room; a new room from the same key refreshes it',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA', { name: 'old' })),
        ev(0, 2, 16, msg('room', 'BBBBBBBB', { name: 'refreshed' })),
        ev(50000, 2, 16, msg('room', 'BBBBBBBB', { name: 'refreshed' })),
      ],
      checks: [
        { at: 74999, rooms: [row('AAAAAAAA', 'old', 1, 2, false, 16), row('BBBBBBBB', 'refreshed', 1, 2, false, 16)] },
        { at: 75000, rooms: [row('BBBBBBBB', 'refreshed', 1, 2, false, 16)] },
        { at: 124999, rooms: [row('BBBBBBBB', 'refreshed', 1, 2, false, 16)] },
        { at: 125000, rooms: [] },
      ],
    },
    {
      name: 'a code whose entry expired can be taken by another key',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA', { name: 'first' })),
        ev(75000, 2, 16, msg('room', 'AAAAAAAA', { name: 'second' })),
      ],
      checks: [{ at: 75000, rooms: [row('AAAAAAAA', 'second', 1, 2, false, 16)] }],
    },
    {
      name: 'at most 4 entries per key',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA')), ev(1, 1, 16, msg('room', 'BBBBBBBB')), ev(2, 1, 16, msg('room', 'CCCCCCCC')), ev(3, 1, 16, msg('room', 'DDDDDDDD')),
        ev(4, 1, 30, msg('room', 'EEEEEEEE')),
        ev(5, 1, 16, msg('room', 'AAAAAAAA', { name: 'updated' })),
        ev(6, 2, 16, msg('room', 'EEEEEEEE')),
      ],
      checks: [
        { at: 4, count: 4, has: ['AAAAAAAA', 'BBBBBBBB', 'CCCCCCCC', 'DDDDDDDD'], missing: ['EEEEEEEE'] },
        { at: 5, count: 4, rooms: [row('AAAAAAAA', 'updated', 1, 2, false, 16), row('BBBBBBBB', 'n', 1, 2, false, 16), row('CCCCCCCC', 'n', 1, 2, false, 16), row('DDDDDDDD', 'n', 1, 2, false, 16)] },
        { at: 6, count: 5, has: ['EEEEEEEE'] },
      ],
    },
    {
      name: 'at most 256 entries: a new one needs strictly more proof than the weakest, and replaces the oldest of those',
      min_pow: 16,
      events: [
        ...Array.from({ length: 256 }, (_, i) => ev(i, 1 + Math.floor(i / 4), 16, msg('room', code(i), { name: 'r' + i }))),
        ev(300, 100, 16, msg('room', code(256))),
        ev(301, 100, 17, msg('room', code(257))),
        ev(302, 101, 17, msg('room', code(258))),
      ],
      checks: [
        { at: 299, count: 256, has: [code(0), code(255)] },
        { at: 300, count: 256, has: [code(0)], missing: [code(256)] },
        { at: 301, count: 256, has: [code(257), code(1)], missing: [code(0), code(256)] },
        { at: 302, count: 256, has: [code(257), code(258)], missing: [code(0), code(1)] },
      ],
    },
    {
      name: 'gone and ls are ignored outside the 60 s window too; gone with its proof inside it removes the entry',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA')),
        ev(100, 1, 16, msg('gone', 'AAAAAAAA'), 61),
        ev(200, 1, 16, msg('gone', 'AAAAAAAA'), -61),
        ev(300, 1, 16, msg('gone', 'AAAAAAAA'), 60),
      ],
      checks: [{ at: 250, rooms: [row('AAAAAAAA', 'n', 1, 2, false, 16)] }, { at: 300, rooms: [] }],
    },
    (() => {
      // byte order puts digits before letters ('AAAAAAA3' < 'AAAAAAAA'): the tie goes to the first of this list
      const all = Array.from({ length: 256 }, (_, i) => code(i));
      const byBytes = [...all].sort();
      return {
        name: 'a tie on proof and on time is broken by the smallest code (byte order)',
        min_pow: 16,
        events: [
          ...all.map((c, i) => ev(0, 1 + Math.floor(i / 4), 16, msg('room', c))),
          ev(10, 100, 17, msg('room', code(300))),
          ev(11, 101, 17, msg('room', code(301))),
        ],
        checks: [
          { at: 10, count: 256, has: [byBytes[1], byBytes[255], code(300)], missing: [byBytes[0]] },
          { at: 11, count: 256, has: [byBytes[2], code(300), code(301)], missing: [byBytes[0], byBytes[1]] },
        ],
      };
    })(),
    {
      name: 'the list is sorted by code',
      min_pow: 16,
      events: [ev(0, 1, 16, msg('room', 'CCCCCCCC')), ev(1, 2, 16, msg('room', 'AAAAAAAA')), ev(2, 3, 16, msg('room', 'BBBBBBBB'))],
      checks: [{ at: 2, rooms: [row('AAAAAAAA', 'n', 1, 2, false, 16), row('BBBBBBBB', 'n', 1, 2, false, 16), row('CCCCCCCC', 'n', 1, 2, false, 16)] }],
    },
    {
      name: 'a lister with a higher minimum ignores weaker proofs',
      min_pow: 20,
      events: [ev(0, 1, 19, msg('room', 'AAAAAAAA')), ev(1, 2, 20, msg('room', 'BBBBBBBB'))],
      checks: [{ at: 1, rooms: [row('BBBBBBBB', 'n', 1, 2, false, 20)] }],
    },
    {
      name: 'a gone replayed before its rooms (newest first) leaves a tombstone: older rooms of that key are ignored, other codes and keys are not',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('gone', 'AAAAAAAA')),
        ev(1, 1, 16, msg('room', 'AAAAAAAA', { name: 'ghost' }), -10),
        ev(2, 1, 16, msg('room', 'AAAAAAAA', { name: 'ghost' }), -40),
        ev(3, 1, 16, msg('room', 'BBBBBBBB', { name: 'other code' }), -10),
        ev(4, 2, 16, msg('room', 'AAAAAAAA', { name: 'other key' }), -5),
      ],
      checks: [
        { at: 2, rooms: [] },
        { at: 4, rooms: [row('AAAAAAAA', 'other key', 1, 2, false, 16), row('BBBBBBBB', 'other code', 1, 2, false, 16)] },
      ],
    },
    {
      name: 'a gone that removes an entry leaves a tombstone too; a room of the same second is ignored, a later second is accepted',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('room', 'AAAAAAAA', { name: 'live' })),
        ev(500, 1, 16, msg('gone', 'AAAAAAAA')),
        ev(600, 1, 16, msg('room', 'AAAAAAAA', { name: 'same second' })),
        ev(700, 1, 16, msg('room', 'AAAAAAAA', { name: 'late replay' }), -30),
        ev(1000, 1, 16, msg('room', 'AAAAAAAA', { name: 'later' })),
      ],
      checks: [
        { at: 0, rooms: [row('AAAAAAAA', 'live', 1, 2, false, 16)] },
        { at: 700, rooms: [] },
        { at: 1000, rooms: [row('AAAAAAAA', 'later', 1, 2, false, 16)] },
      ],
    },
    {
      name: 'a tombstone lives 75 s from its gone',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('gone', 'AAAAAAAA'), 60),
        ev(74999, 1, 16, msg('room', 'AAAAAAAA', { name: 'too soon' }), -14),
        ev(75000, 1, 16, msg('room', 'AAAAAAAA', { name: 'after' }), -15),
      ],
      checks: [
        { at: 74999, rooms: [] },
        { at: 75000, rooms: [row('AAAAAAAA', 'after', 1, 2, false, 16)] },
      ],
    },
    {
      name: 'a repeated gone keeps the larger created_at and refreshes the tombstone',
      min_pow: 16,
      events: [
        ev(0, 1, 16, msg('gone', 'AAAAAAAA'), 60),
        ev(1000, 1, 16, msg('gone', 'AAAAAAAA')),
        ev(2000, 1, 16, msg('room', 'AAAAAAAA', { name: 'older than the first gone' }), 58),
        ev(75500, 1, 16, msg('room', 'AAAAAAAA', { name: 'still held' }), -15),
        ev(76000, 1, 16, msg('room', 'AAAAAAAA', { name: 'after' }), -16),
      ],
      checks: [
        { at: 2000, rooms: [] },
        { at: 75500, rooms: [] },
        { at: 76000, rooms: [row('AAAAAAAA', 'after', 1, 2, false, 16)] },
      ],
    },
    {
      name: 'at most 256 tombstones: a new one pushes out the one received first',
      min_pow: 16,
      events: [
        ...Array.from({ length: 256 }, (_, i) => ev(i, 1000 + i, 16, msg('gone', code(255 - i)))),
        ev(300, 2000, 16, msg('gone', code(256))),
        ev(301, 1001, 16, msg('room', code(254))),
        ev(302, 1000, 16, msg('room', code(255))),
      ],
      checks: [
        { at: 301, rooms: [] },
        { at: 302, rooms: [row(code(255), 'n', 1, 2, false, 16)] },
      ],
    },
    (() => {
      // every tombstone received at the same time: the smallest code goes first, then the smallest pubkey
      const byBytes = Array.from({ length: 256 }, (_, i) => code(i)).sort();
      return {
        name: 'a tie among tombstones is broken by the smallest code, then the smallest pubkey (byte order)',
        min_pow: 16,
        events: [
          ev(0, 2, 16, msg('gone', byBytes[0])),
          ev(0, 1, 16, msg('gone', byBytes[0])),
          ...byBytes.slice(2).map((c, i) => ev(0, 10 + i, 16, msg('gone', c))),
          ev(10, 500, 16, msg('gone', code(300))),
          ev(11, 2, 16, msg('room', byBytes[0], { name: 'held' })),
          ev(12, 1, 16, msg('room', byBytes[0], { name: 'freed' })),
        ],
        checks: [
          { at: 11, rooms: [] },
          { at: 12, rooms: [row(byBytes[0], 'freed', 1, 2, false, 16)] },
        ],
      };
    })(),
  ];
  out.directory.parse = parse;
  out.directory.listing_valid = listing_valid;
  out.directory.listing_invalid = listing_invalid;
  out.directory.scenarios = scenarios;
  out.directory.scenario_note = 'events are delivered in order; at = local time in ms from the start; offset = created_at minus local time, in seconds; pow = leading zero bits already verified; a check happens after delivering every event with at <= check.at, with the clock at check.at; rooms lists every field except name when absent, sorted by code; created_at = floor(at / 1000) + offset';
}
console.log(JSON.stringify(out, null, 2));
