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
    g: bytesToHex(calculateGenerator(prs, ci, sid).toBytes()),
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
console.log(JSON.stringify(out, null, 2));
