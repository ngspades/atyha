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
console.log(JSON.stringify(out, null, 2));
