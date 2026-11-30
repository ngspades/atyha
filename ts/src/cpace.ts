// CPace over ristretto255 with SHA-512 (CPACE-RISTR255-SHA512), as
// draft-irtf-cfrg-cpace-21 defines it, initiator-responder setting.
// Only what atyha needs: the generator, one share, the shared ISK.

import { ristretto255, ristretto255_hasher } from '@noble/curves/ed25519.js';
import { sha512 } from '@noble/hashes/sha2.js';
import { randomBytes } from '@noble/hashes/utils.js';

const Point = ristretto255.Point;
const ORDER = Point.Fn.ORDER;
const enc = new TextEncoder();

export const DSI = enc.encode('CPaceRistretto255');
const DSI_ISK = enc.encode('CPaceRistretto255_ISK');
const S_IN_BYTES = 128; // SHA-512's input block

export function concat(...parts: Uint8Array[]): Uint8Array {
  let n = 0;
  for (const p of parts) n += p.length;
  const out = new Uint8Array(n);
  let at = 0;
  for (const p of parts) {
    out.set(p, at);
    at += p.length;
  }
  return out;
}

export function leb128(n: number): Uint8Array {
  const out: number[] = [];
  do {
    let b = n & 0x7f;
    n = Math.floor(n / 128);
    if (n > 0) b |= 0x80;
    out.push(b);
  } while (n > 0);
  return Uint8Array.from(out);
}

export function prependLen(data: Uint8Array): Uint8Array {
  return concat(leb128(data.length), data);
}

export function lvCat(...args: Uint8Array[]): Uint8Array {
  return concat(...args.map(prependLen));
}

export function generatorString(prs: Uint8Array, ci: Uint8Array, sid: Uint8Array): Uint8Array {
  const zpad = Math.max(0, S_IN_BYTES - 1 - prependLen(prs).length - prependLen(DSI).length);
  return lvCat(DSI, prs, new Uint8Array(zpad), ci, sid);
}

function generatorPoint(prs: Uint8Array, ci: Uint8Array, sid: Uint8Array) {
  return ristretto255_hasher.deriveToCurve!(sha512(generatorString(prs, ci, sid)));
}

/** the encoded generator g (32 bytes) */
export function calculateGenerator(prs: Uint8Array, ci: Uint8Array, sid: Uint8Array): Uint8Array {
  return generatorPoint(prs, ci, sid).toBytes();
}

function scalarFromLE(bytes: Uint8Array): bigint {
  let n = 0n;
  for (let i = bytes.length - 1; i >= 0; i--) n = (n << 8n) | BigInt(bytes[i]);
  return n;
}

// the draft's recommended sampling: 32 random bytes, bits above 252 cleared,
// little endian; 0 (probability 2^-252) is drawn again
export function sampleScalar(): Uint8Array {
  for (;;) {
    const b = randomBytes(32);
    b[31] &= 0x0f;
    const s = scalarFromLE(b);
    if (s !== 0n && s < ORDER) return b;
  }
}

export interface Share {
  y: Uint8Array; // the secret scalar, 32 bytes little endian
  Y: Uint8Array; // the public share, 32 bytes
}

export function share(prs: Uint8Array, ci: Uint8Array, sid: Uint8Array, y: Uint8Array = sampleScalar()): Share {
  const g = generatorPoint(prs, ci, sid);
  return { y, Y: g.multiply(scalarFromLE(y) % ORDER).toBytes() };
}

// K = y * X, or null when X does not decode or K is the identity (abort)
export function scalarMultVfy(y: Uint8Array, X: Uint8Array): Uint8Array | null {
  let P;
  try {
    P = Point.fromBytes(X);
  } catch {
    return null;
  }
  const s = scalarFromLE(y) % ORDER;
  if (s === 0n) return null;
  const K = P.multiply(s);
  if (K.equals(Point.ZERO)) return null;
  return K.toBytes();
}

export function transcriptIR(Ya: Uint8Array, ADa: Uint8Array, Yb: Uint8Array, ADb: Uint8Array): Uint8Array {
  return concat(lvCat(Ya, ADa), lvCat(Yb, ADb));
}

export function isk(sid: Uint8Array, K: Uint8Array, Ya: Uint8Array, ADa: Uint8Array, Yb: Uint8Array, ADb: Uint8Array): Uint8Array {
  return sha512(concat(lvCat(DSI_ISK, sid, K), transcriptIR(Ya, ADa, Yb, ADb)));
}
