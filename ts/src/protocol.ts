// atyha v1 (spec/atyha-v1.md): the topic, CPace inputs, keys, sealing and
// the message format. Pure functions; no I/O.

import { sha256 } from '@noble/hashes/sha2.js';
import { hkdf } from '@noble/hashes/hkdf.js';
import { bytesToHex } from '@noble/hashes/utils.js';
import { chacha20poly1305 } from '@noble/ciphers/chacha.js';
import { lvCat, share, scalarMultVfy, isk, type Share } from './cpace.ts';

export const PROTOCOL = 'atyha/1';
export const KIND = 21490;

const enc = new TextEncoder();
const dec = new TextDecoder('utf-8', { fatal: true });
const EMPTY = new Uint8Array(0);

export function topicOf(app: string, code: string): string {
  return bytesToHex(sha256(lvCat(enc.encode('atyha/1 topic'), enc.encode(app), enc.encode(code))));
}

export function prsOf(code: string, password: string): Uint8Array {
  return lvCat(enc.encode(code), enc.encode(password));
}

export function ciOf(app: string): Uint8Array {
  return lvCat(enc.encode(PROTOCOL), enc.encode(app));
}

export interface Keys {
  hj: Uint8Array; // host to joiner
  jh: Uint8Array; // joiner to host
}

export function keysOf(iskBytes: Uint8Array, sid: Uint8Array): Keys {
  return {
    hj: hkdf(sha256, iskBytes, sid, enc.encode('atyha/1 host to joiner'), 32),
    jh: hkdf(sha256, iskBytes, sid, enc.encode('atyha/1 joiner to host'), 32),
  };
}

function nonce(n: number): Uint8Array {
  const out = new Uint8Array(12);
  out[11] = n;
  return out;
}

function aad(t: string, sid: Uint8Array): Uint8Array {
  return lvCat(enc.encode(PROTOCOL), enc.encode(t), sid);
}

export function seal(key: Uint8Array, n: number, t: string, sid: Uint8Array, payload: unknown): string {
  const plain = enc.encode(JSON.stringify(payload));
  return b64u(chacha20poly1305(key, nonce(n), aad(t, sid)).encrypt(plain));
}

/** the payload object, or null when it does not open or is not a JSON object */
export function open(key: Uint8Array, n: number, t: string, sid: Uint8Array, c: string): Record<string, unknown> | null {
  const bytes = unb64u(c);
  if (!bytes || bytes.length < 16) return null;
  try {
    const plain = chacha20poly1305(key, nonce(n), aad(t, sid)).decrypt(bytes);
    const v = JSON.parse(dec.decode(plain));
    return v && typeof v === 'object' && !Array.isArray(v) ? v : null;
  } catch {
    return null;
  }
}

// ---- the two CPace sides ----

export function joinerStart(app: string, code: string, password: string, sid: Uint8Array, ya?: Uint8Array): Share {
  return share(prsOf(code, password), ciOf(app), sid, ya);
}

/** host: its share and the keys for a hello's Ya; null when Ya is no point */
export function hostRespond(app: string, code: string, password: string, sid: Uint8Array, Ya: Uint8Array, yb?: Uint8Array) {
  const B = share(prsOf(code, password), ciOf(app), sid, yb);
  const K = scalarMultVfy(B.y, Ya);
  if (!K) return null;
  return { Yb: B.Y, keys: keysOf(isk(sid, K, Ya, EMPTY, B.Y, EMPTY), sid) };
}

/** joiner: the keys once Yb arrived; null when Yb is no point */
export function joinerFinish(A: Share, sid: Uint8Array, Yb: Uint8Array): Keys | null {
  const K = scalarMultVfy(A.y, Yb);
  if (!K) return null;
  return keysOf(isk(sid, K, A.Y, EMPTY, Yb, EMPTY), sid);
}

// ---- messages ----

export type MessageType = 'hello' | 'pake' | 'offer' | 'answer' | 'reject';

export interface Message {
  v: 1;
  t: MessageType;
  sid: string;
  from: string;
  to?: string;
  Y?: string;
  c?: string;
}

const B64U = /^[A-Za-z0-9_-]*$/;

/** a received message, checked field by field (spec section 6); null when it is not one */
export function parseMessage(text: string): Message | null {
  let m: any;
  try {
    m = JSON.parse(text);
  } catch {
    return null;
  }
  if (!m || typeof m !== 'object' || m.v !== 1) return null;
  if (!['hello', 'pake', 'offer', 'answer', 'reject'].includes(m.t)) return null;
  const id16 = (s: unknown) => typeof s === 'string' && unb64u(s)?.length === 16;
  if (!id16(m.sid) || !id16(m.from)) return null;
  if (m.t !== 'hello' && !id16(m.to)) return null;
  if (m.t === 'hello' && m.to !== undefined) return null;
  if (m.t !== 'hello' && m.t !== 'pake' && m.Y !== undefined) return null;
  if (m.t === 'hello' && m.c !== undefined) return null;
  if ((m.t === 'hello' || m.t === 'pake') && !(typeof m.Y === 'string' && unb64u(m.Y)?.length === 32)) return null;
  if (m.t !== 'hello' && !(typeof m.c === 'string' && unb64u(m.c) !== null)) return null;
  const out: Message = { v: 1, t: m.t, sid: m.sid, from: m.from };
  if (m.to !== undefined) out.to = m.to;
  if (m.Y !== undefined) out.Y = m.Y;
  if (m.c !== undefined) out.c = m.c;
  return out;
}

// ---- base64url without padding ----

export function b64u(bytes: Uint8Array): string {
  let s = '';
  for (const b of bytes) s += String.fromCharCode(b);
  return btoa(s).replace(/\+/g, '-').replace(/\//g, '_').replace(/=+$/, '');
}

export function unb64u(s: string): Uint8Array | null {
  if (!B64U.test(s) || s.length % 4 === 1) return null;
  try {
    const bin = atob(s.replace(/-/g, '+').replace(/_/g, '/') + '='.repeat((4 - (s.length % 4)) % 4));
    const out = new Uint8Array(bin.length);
    for (let i = 0; i < bin.length; i++) out[i] = bin.charCodeAt(i);
    // canonical: the trailing bits must be zero
    return b64u(out) === s ? out : null;
  } catch {
    return null;
  }
}
