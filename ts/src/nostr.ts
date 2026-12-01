// The Nostr transport (spec section 8): one topic on several public relays at
// once. Publishes events signed by a key drawn for this bus, and hands every
// new event of the topic over. Two buses share the relay pool: the room's
// (protocol messages, nostrBus) and the directory's (raw text with proof of
// work, nostrDirBus, spec section 11).

import { schnorr } from '@noble/curves/secp256k1.js';
import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex, hexToBytes, randomBytes } from '@noble/hashes/utils.js';
import { KIND, parseMessage, type Message } from './protocol.ts';

export const DEFAULT_RELAYS = [
  'wss://nos.lol',
  'wss://relay.primal.net',
  'wss://relay.nostr.net',
  'wss://relay.snort.social',
  'wss://nostr.mom',
  'wss://nostr.overmind.lol',
  'wss://bucket.coracle.social',
];

/** what the session layer needs of a transport; tests use an in-memory one */
export interface Bus {
  publish(message: Message): void;
  close(): void;
}

export interface BusHandlers {
  message(message: Message): void;
  /** the first relay confirmed the subscription: messages published now will be heard */
  ready(): void;
  /** for logs: relay url and what happened */
  log?(relay: string, what: string): void;
}

export type BusFactory = (topic: string, handlers: BusHandlers) => Bus;

export interface NostrOptions {
  relays?: string[];
  /** a WebSocket constructor where there is no global one */
  WebSocket?: typeof WebSocket;
}

const enc = new TextEncoder();
const SKEW_S = 60;
const HEX64 = /^[0-9a-f]{64}$/;

// ---------------------------------------------------------------- events (NIP-01, NIP-13)

/** the fields of an event that its id commits to */
export interface EventFields {
  pubkey: string;
  created_at: number;
  kind: number;
  tags: string[][];
  content: string;
}

/** NIP-01: sha256 of the serialization [0, pubkey, created_at, kind, tags, content], in hex */
export function eventId(ev: EventFields): string {
  return bytesToHex(sha256(enc.encode(JSON.stringify([0, ev.pubkey, ev.created_at, ev.kind, ev.tags, ev.content]))));
}

/** the number of leading zero bits of a hex id (0 for an empty or odd one) */
export function leadingZeroBits(idHex: string): number {
  let n = 0;
  for (let i = 0; i + 1 < idHex.length; i += 2) {
    const b = parseInt(idHex.slice(i, i + 2), 16);
    if (b === 0) {
      n += 8;
      continue;
    }
    return n + Math.clz32(b) - 24;
  }
  return n;
}

/** an event being mined: its last tag is ["nonce", counter, bits] */
type Mined = { ev: EventFields; id: string; counter: number };

function nonceEvent(base: EventFields, bits: number): { ev: EventFields; slot: string[] } {
  const slot = ['nonce', '0', String(bits)];
  return { ev: { ...base, tags: [...base.tags, slot] }, slot: slot as string[] };
}

/**
 * NIP-13 (spec 11.3), synchronously: the smallest counter from 0 whose event id has `bits` leading zero bits.
 * `base.tags` carries no nonce tag; the nonce tag is appended.
 */
export function mineSync(base: EventFields, bits: number): Mined {
  const { ev, slot } = nonceEvent(base, bits);
  for (let counter = 0; ; counter++) {
    slot[1] = String(counter);
    const id = eventId(ev);
    if (leadingZeroBits(id) >= bits) return { ev, id, counter };
  }
}

/**
 * The same search in slices of about `sliceMs`: between slices it yields to the event loop (setTimeout 0), so a
 * host that draws frames is not blocked.
 */
export async function mine(base: EventFields, bits: number, sliceMs = 15): Promise<Mined> {
  const { ev, slot } = nonceEvent(base, bits);
  let t0 = Date.now();
  for (let counter = 0; ; counter++) {
    slot[1] = String(counter);
    const id = eventId(ev);
    if (leadingZeroBits(id) >= bits) return { ev, id, counter };
    if ((counter & 63) === 63 && Date.now() - t0 >= sliceMs) {
      await new Promise<void>((resolve) => setTimeout(resolve, 0));
      t0 = Date.now();
    }
  }
}

/** a raw event, as a receiver sees it: its id is checked against its fields, and its proof of work counted */
export interface RawInfo {
  id: string;
  pubkey: string;
  createdAt: number;
  /** leading zero bits of the id */
  pow: number;
}

/**
 * Checks a raw event of `topic` (kind KIND, the x tag, the recomputed id, the clock skew is the caller's). With
 * `verifySig`, also the BIP-340 signature. Null when it is not one.
 */
export function checkRawEvent(ev: any, topic: string, verifySig: boolean): RawInfo | null {
  if (!ev || typeof ev !== 'object') return null;
  if (ev.kind !== KIND || typeof ev.id !== 'string' || !HEX64.test(ev.id)) return null;
  if (typeof ev.pubkey !== 'string' || !HEX64.test(ev.pubkey) || typeof ev.content !== 'string') return null;
  if (!Number.isSafeInteger(ev.created_at)) return null;
  if (!Array.isArray(ev.tags) || !ev.tags.every((t: unknown) => Array.isArray(t) && t.every((s) => typeof s === 'string'))) return null;
  if (!ev.tags.some((t: string[]) => t[0] === 'x' && t[1] === topic)) return null;
  const fields: EventFields = { pubkey: ev.pubkey, created_at: ev.created_at, kind: ev.kind, tags: ev.tags, content: ev.content };
  if (eventId(fields) !== ev.id) return null;
  if (verifySig) {
    try {
      if (typeof ev.sig !== 'string' || !schnorr.verify(hexToBytes(ev.sig), hexToBytes(ev.id), hexToBytes(ev.pubkey))) return null;
    } catch {
      return null;
    }
  }
  return { id: ev.id, pubkey: ev.pubkey, createdAt: ev.created_at, pow: leadingZeroBits(ev.id) };
}

// ---------------------------------------------------------------- relay pool

interface PoolHandlers {
  event(ev: any): void;
  ready(): void;
  log?(relay: string, what: string): void;
}

/** the relay connections of one topic: subscribe, reconnect, refusals (spec 8); every event once */
class RelayPool {
  private sockets = new Map<string, WebSocket>();
  private seen = new Set<string>();
  private sub = bytesToHex(randomBytes(8));
  private closed = false;
  private isReady = false;
  private WS: typeof WebSocket;
  private topic: string;
  private handlers: PoolHandlers;

  constructor(topic: string, options: NostrOptions, handlers: PoolHandlers) {
    this.topic = topic;
    this.handlers = handlers;
    const WS = options.WebSocket ?? (globalThis as any).WebSocket;
    if (!WS) throw new Error('atyha: no WebSocket here (pass options.WebSocket)');
    this.WS = WS;
    for (const url of options.relays ?? DEFAULT_RELAYS) this.connect(url, 0);
  }

  private log(url: string, what: string) {
    this.handlers.log?.(url, what);
  }

  private connect(url: string, attempt: number) {
    if (this.closed) return;
    let ws: WebSocket;
    try {
      ws = new this.WS(url);
    } catch {
      return;
    }
    this.sockets.set(url, ws);
    let retired = false;
    let wait = Math.min(30_000, 2_000 * 2 ** attempt);
    ws.onopen = () => {
      attempt = 0;
      const since = Math.floor(Date.now() / 1000) - SKEW_S;
      ws.send(JSON.stringify(['REQ', this.sub, { kinds: [KIND], '#x': [this.topic], since }]));
    };
    ws.onmessage = (e) => {
      let m: any;
      try {
        m = JSON.parse(String(e.data));
      } catch {
        return;
      }
      if (!Array.isArray(m)) return;
      if (m[0] === 'EOSE' && m[1] === this.sub) {
        this.log(url, 'subscribed');
        if (!this.isReady) {
          this.isReady = true;
          this.handlers.ready();
        }
      } else if (m[0] === 'EVENT' && m[1] === this.sub) {
        const ev = m[2];
        if (!ev || typeof ev !== 'object' || typeof ev.id !== 'string') return;
        if (this.seen.has(ev.id)) return;
        this.seen.add(ev.id);
        if (this.seen.size > 4096) this.seen = new Set([...this.seen].slice(-1024));
        this.handlers.event(ev);
      } else if (m[0] === 'OK' && m[2] === false) {
        const why = String(m[3] ?? '');
        this.log(url, `refused: ${why}`);
        if (/^(blocked|restricted|auth-required|pow):/.test(why)) {
          retired = true;
          ws.close();
        } else if (/^rate-limited:/.test(why)) {
          wait = 60_000;
          ws.close();
        }
      } else if (m[0] === 'CLOSED' && m[1] === this.sub) {
        const why = String(m[2] ?? '');
        this.log(url, `subscription closed: ${why}`);
        if (/^(blocked|restricted|auth-required|pow):/.test(why)) retired = true;
        if (/^rate-limited:/.test(why)) wait = 60_000;
        ws.close();
      }
    };
    ws.onclose = () => {
      if (this.sockets.get(url) === ws) this.sockets.delete(url);
      if (this.closed || retired) return;
      setTimeout(() => this.connect(url, attempt + 1), wait);
    };
    ws.onerror = () => {
      this.log(url, 'connection error');
    };
  }

  /** every connected relay gets the text */
  send(text: string) {
    if (this.closed) return;
    for (const ws of this.sockets.values()) {
      if (ws.readyState === 1) ws.send(text);
    }
  }

  close() {
    if (this.closed) return;
    this.closed = true;
    for (const ws of this.sockets.values()) {
      try {
        if (ws.readyState === 1) ws.send(JSON.stringify(['CLOSE', this.sub]));
        ws.close();
      } catch {}
    }
    this.sockets.clear();
  }
}

/** the EVENT message for an event signed with `sk` (BIP-340) */
function signedEvent(sk: Uint8Array, pubkey: string, ev: EventFields, id: string): string {
  const sig = bytesToHex(schnorr.sign(hexToBytes(id), sk));
  return JSON.stringify(['EVENT', { id, pubkey, created_at: ev.created_at, kind: ev.kind, tags: ev.tags, content: ev.content, sig }]);
}

// ---------------------------------------------------------------- the room's protocol bus

export function nostrBus(options: NostrOptions = {}): BusFactory {
  return (topic, handlers) => new NostrBus(topic, handlers, options);
}

class NostrBus implements Bus {
  private sk = schnorr.utils.randomSecretKey();
  private pubkey = bytesToHex(schnorr.getPublicKey(this.sk));
  private pool: RelayPool;
  private topic: string;

  constructor(topic: string, handlers: BusHandlers, options: NostrOptions) {
    this.topic = topic;
    this.pool = new RelayPool(topic, options, {
      event: (ev) => this.event(ev, handlers),
      ready: () => handlers.ready(),
      log: (url, what) => handlers.log?.(url, what),
    });
  }

  private event(ev: any, handlers: BusHandlers) {
    if (typeof ev.content !== 'string') return;
    if (ev.kind !== KIND) return;
    if (!Array.isArray(ev.tags) || !ev.tags.some((t: any) => Array.isArray(t) && t[0] === 'x' && t[1] === this.topic)) return;
    if (typeof ev.created_at !== 'number' || Math.abs(ev.created_at - Date.now() / 1000) > SKEW_S) return;
    if (ev.pubkey === this.pubkey) return; // our own, echoed back
    const message = parseMessage(ev.content);
    if (message) handlers.message(message);
  }

  publish(message: Message) {
    const content = JSON.stringify(message);
    const ev: EventFields = { pubkey: this.pubkey, created_at: Math.floor(Date.now() / 1000), kind: KIND, tags: [['x', this.topic]], content };
    const id = eventId(ev);
    this.pool.send(signedEvent(this.sk, this.pubkey, ev, id));
  }

  close() {
    this.pool.close();
  }
}

// ---------------------------------------------------------------- the directory bus (raw text, proof of work)

/** what a directory bus hands over: the text of the event and what its id shows */
export interface DirHandlers {
  message(content: string, info: RawInfo): void;
  /** the first relay confirmed the subscription */
  ready(): void;
  log?(relay: string, what: string): void;
}

export interface DirBus {
  /**
   * Sends `content` as an event of the topic. With `pow`, the event carries a NIP-13 nonce tag and its id has at
   * least `pow` leading zero bits (mined in slices, spec 11.3). Resolves once the event is handed to the relays.
   */
  publish(content: string, options?: { pow?: number }): Promise<void>;
  close(): void;
}

export type DirBusFactory = (topic: string, handlers: DirHandlers) => DirBus;

export function nostrDirBus(options: NostrOptions = {}): DirBusFactory {
  return (topic, handlers) => new NostrDirBus(topic, handlers, options);
}

class NostrDirBus implements DirBus {
  private sk = schnorr.utils.randomSecretKey();
  private pubkey = bytesToHex(schnorr.getPublicKey(this.sk));
  private pool: RelayPool;
  private closed = false;
  private topic: string;

  constructor(topic: string, handlers: DirHandlers, options: NostrOptions) {
    this.topic = topic;
    this.pool = new RelayPool(topic, options, {
      event: (ev) => {
        const info = checkRawEvent(ev, topic, true);
        if (!info || info.pubkey === this.pubkey) return;
        handlers.message(ev.content, info);
      },
      ready: () => handlers.ready(),
      log: (url, what) => handlers.log?.(url, what),
    });
  }

  async publish(content: string, options: { pow?: number } = {}): Promise<void> {
    if (this.closed) return;
    const base: EventFields = { pubkey: this.pubkey, created_at: Math.floor(Date.now() / 1000), kind: KIND, tags: [['x', this.topic]], content };
    let mined: { ev: EventFields; id: string };
    if (options.pow === undefined) {
      mined = { ev: base, id: eventId(base) };
    } else {
      mined = await mine(base, options.pow);
    }
    if (this.closed) return;
    this.pool.send(signedEvent(this.sk, this.pubkey, mined.ev, mined.id));
  }

  close() {
    this.closed = true;
    this.pool.close();
  }
}

/** an in-memory bus for tests: every bus made by one hub hears the others */
export function memoryHub(): BusFactory {
  const members = new Set<{ topic: string; handlers: BusHandlers }>();
  return (topic, handlers) => {
    const me = { topic, handlers };
    members.add(me);
    queueMicrotask(() => handlers.ready());
    return {
      publish(message) {
        const text = JSON.stringify(message);
        for (const m of members) {
          if (m !== me && m.topic === topic) {
            const copy = parseMessage(text);
            if (copy) setTimeout(() => m.handlers.message(copy), 1);
          }
        }
      },
      close() {
        members.delete(me);
      },
    };
  };
}

/**
 * An in-memory directory bus for tests: no relays, no signatures. Each event is built as an unsigned event with
 * the same id and the same proof of work as on the relays, and checked the same way before it is handed over.
 */
export function memoryDirHub(): DirBusFactory {
  const members = new Set<{ topic: string; handlers: DirHandlers }>();
  return (topic, handlers) => {
    const me = { topic, handlers };
    members.add(me);
    queueMicrotask(() => handlers.ready());
    const sk = schnorr.utils.randomSecretKey();
    const pubkey = bytesToHex(schnorr.getPublicKey(sk));
    return {
      async publish(content, options = {}) {
        const base: EventFields = { pubkey, created_at: Math.floor(Date.now() / 1000), kind: KIND, tags: [['x', topic]], content };
        const mined = options.pow === undefined ? { ev: base, id: eventId(base) } : await mine(base, options.pow);
        const ev = { id: mined.id, pubkey, created_at: base.created_at, kind: KIND, tags: mined.ev.tags, content };
        for (const m of members) {
          if (m === me || m.topic !== topic) continue;
          const info = checkRawEvent(ev, topic, false);
          if (info) setTimeout(() => m.handlers.message(content, info), 1);
        }
      },
      close() {
        members.delete(me);
      },
    };
  };
}
