// The directory (spec section 11): hosts list their rooms under a per-app topic, listers see the open rooms.
// Messages and their checks, the host's announcer, and listRooms(). Proof of work is in nostr.ts (NIP-01 ids,
// NIP-13 nonces) and re-exported here.

import { sha256 } from '@noble/hashes/sha2.js';
import { bytesToHex } from '@noble/hashes/utils.js';
import { lvCat } from './cpace.ts';
import { ALPHABET, CODE_LENGTH } from './code.ts';
import { nostrDirBus, type DirBus, type DirBusFactory, type NostrOptions, type RawInfo } from './nostr.ts';

export { eventId, leadingZeroBits, mine, mineSync, checkRawEvent, nostrDirBus, memoryDirHub, type DirBus, type DirBusFactory, type DirHandlers, type RawInfo } from './nostr.ts';

const enc = new TextEncoder();

/** the host's default proof of work, bits (spec 11.3) */
export const HOST_POW = 18;
/** the lister's default minimum, bits */
export const LISTER_MIN_POW = 16;
/** the largest proof of work a listing takes, and the largest minimum a lister takes (mining grows as 2^bits) */
export const MAX_POW = 40;
const ANNOUNCE_MS = 30_000;
const REPLY_GAP_MS = 10_000;
const REPLY_JITTER_MS = 2_000;
const LS_MS = 20_000;
const LIFETIME_MS = 75_000;
const SKEW_S = 60;
const MAX_ENTRIES = 256;
const MAX_PER_PUBKEY = 4;
const MAX_TOMBSTONES = 256;

/** spec 11.1: the topic of the directory of an application */
export function dirTopicOf(app: string): string {
  return bytesToHex(sha256(lvCat(enc.encode('atyha/1 directory'), enc.encode(app))));
}

// ---------------------------------------------------------------- messages (spec 11.2)

export interface RoomMessage {
  t: 'room';
  code: string;
  name: string;
  /** players now */
  n: number;
  max: number;
  pw: boolean;
}
export interface GoneMessage {
  t: 'gone';
  code: string;
}
export interface LsMessage {
  t: 'ls';
}
export type DirMessage = RoomMessage | GoneMessage | LsMessage;

const CODE_RE = new RegExp(`^[${ALPHABET}]{${CODE_LENGTH}}$`);

/** a name: at most 32 code points, no control character U+0000 to U+001F and U+007F to U+009F (empty is fine) */
export function validName(name: string): boolean {
  // with the u flag the class matches only a LONE surrogate (a valid pair is one astral code point)
  return [...name].length <= 32 && !/\p{Cc}/u.test(name) && !/[\ud800-\udfff]/u.test(name);
}

function isInt(v: unknown): v is number {
  return typeof v === 'number' && Number.isInteger(v);
}

/** a received directory message, checked field by field; null when it is not one */
export function parseDirMessage(text: string): DirMessage | null {
  let m: any;
  try {
    m = JSON.parse(text);
  } catch {
    return null;
  }
  if (!m || typeof m !== 'object' || Array.isArray(m) || m.v !== 1) return null;
  if (m.t === 'ls') return { t: 'ls' };
  if (m.t === 'gone') {
    return typeof m.code === 'string' && CODE_RE.test(m.code) ? { t: 'gone', code: m.code } : null;
  }
  if (m.t === 'room') {
    if (typeof m.code !== 'string' || !CODE_RE.test(m.code)) return null;
    if (typeof m.name !== 'string' || !validName(m.name)) return null;
    if (!isInt(m.n) || !isInt(m.max) || m.max < 1 || m.max > 255 || m.n < 0 || m.n > m.max) return null;
    if (typeof m.pw !== 'boolean') return null;
    return { t: 'room', code: m.code, name: m.name, n: m.n, max: m.max, pw: m.pw };
  }
  return null;
}

/** the text of a room message, fields in the order of spec 11.2 */
export function roomText(r: Omit<RoomMessage, 't'>): string {
  return JSON.stringify({ v: 1, t: 'room', code: r.code, name: r.name, n: r.n, max: r.max, pw: r.pw });
}

export function goneText(code: string): string {
  return JSON.stringify({ v: 1, t: 'gone', code });
}

export const LS_TEXT = JSON.stringify({ v: 1, t: 'ls' });

// ---------------------------------------------------------------- the host's listing

/** what a host lists; `players` counts the host */
export interface ListingState {
  name: string;
  max: number;
  players: number;
  password: boolean;
  pow: number;
}

/** throws when the listing cannot be sent (spec 11.2 and 11.3 ranges); nothing is clamped */
export function checkListing(s: ListingState): void {
  if (typeof s.name !== 'string' || !validName(s.name)) throw new Error('atyha: the listed name is at most 32 characters, with no control characters');
  if (!isInt(s.max) || s.max < 1 || s.max > 255) throw new Error('atyha: the listed max is an integer from 1 to 255');
  if (!isInt(s.players) || s.players < 0 || s.players > s.max) throw new Error('atyha: the listed players are an integer from 0 to max');
  if (typeof s.password !== 'boolean') throw new Error('atyha: the listed password is a boolean');
  if (!isInt(s.pow) || s.pow < 1 || s.pow > MAX_POW) throw new Error(`atyha: the listing proof of work is an integer from 1 to ${MAX_POW} bits`);
}

/** the options of Host: what it lists, and where (a directory bus, the relays by default) */
export interface Listed {
  /** up to 32 code points, no control characters; default "" */
  name?: string;
  /** the room's size: an integer from 1 to 255. Required */
  max: number;
  /** players now, the host included; default 1 */
  players?: number;
  /** default: whether the host was given a password */
  password?: boolean;
  /** bits of proof of work, 1 to 40; default 18 (spec 11.3) */
  pow?: number;
  dirBus?: DirBusFactory;
}

export interface AnnouncerOptions {
  app: string;
  code: string;
  bus: DirBusFactory;
  pow: number;
  state(): ListingState;
  log?(line: string): void;
}

/**
 * The host's side (spec 11.4): announces the room on open, every 30 s, on every change, answers `ls` after a
 * random 0 to 2 s unless a `room` was published in the 10 s before (checked again when the delay ends), and says
 * `gone` when the room closes. Publishing is queued: one event is mined at a time, and a change while one waits
 * is sent once, with the latest state.
 */
export class DirAnnouncer {
  private opts: AnnouncerOptions;
  private bus?: DirBus;
  private active = false;
  private closed = false;
  private queue: Promise<void> = Promise.resolve();
  private roomQueued = false;
  private lastSent = 0;
  private timer?: ReturnType<typeof setInterval>;
  private replyTimer?: ReturnType<typeof setTimeout>;

  constructor(opts: AnnouncerOptions) {
    this.opts = opts;
  }

  /** the room is open: start listing */
  start() {
    if (this.bus || this.closed) return;
    this.active = true;
    this.bus = this.opts.bus(dirTopicOf(this.opts.app), {
      message: (content) => {
        const m = parseDirMessage(content);
        if (m?.t === 'ls') this.scheduleReply();
      },
      ready: () => this.room(),
      log: (relay, what) => this.opts.log?.(`directory ${relay}: ${what}`),
    });
    this.timer = setInterval(() => this.room(), ANNOUNCE_MS);
    this.room();
  }

  /** the listing changed */
  changed() {
    this.room();
  }

  /**
   * The room closes or stops being listed: `gone` (best effort), then the directory subscription ends. Resolves
   * once the `gone` was handed to the relays or given up.
   */
  close(): Promise<void> {
    this.closed = true;
    if (!this.bus || !this.active) return Promise.resolve();
    this.active = false;
    clearInterval(this.timer);
    clearTimeout(this.replyTimer);
    const bus = this.bus;
    const text = goneText(this.opts.code);
    this.enqueue(async () => {
      await bus.publish(text, { pow: this.opts.pow }).catch(() => {});
      bus.close();
    });
    return this.queue;
  }

  /** a `room` was published in the last REPLY_GAP_MS */
  private recent(): boolean {
    return Date.now() - this.lastSent < REPLY_GAP_MS;
  }

  private scheduleReply() {
    if (!this.active || this.replyTimer || this.recent()) return;
    this.replyTimer = setTimeout(() => {
      this.replyTimer = undefined;
      if (!this.recent()) this.room();
    }, Math.random() * REPLY_JITTER_MS);
  }

  private room() {
    if (!this.active || this.roomQueued) return;
    this.roomQueued = true;
    this.enqueue(async () => {
      this.roomQueued = false;
      if (!this.active || !this.bus) return;
      const s = this.opts.state();
      const text = roomText({ code: this.opts.code, name: s.name, n: s.players, max: s.max, pw: s.password });
      await this.bus.publish(text, { pow: this.opts.pow });
      this.lastSent = Date.now();
    });
  }

  private enqueue(job: () => Promise<void>) {
    this.queue = this.queue.then(job).catch((e) => this.opts.log?.(`directory: ${e}`));
  }
}

// ---------------------------------------------------------------- the lister (spec 11.5)

/** an open room as a lister sees it */
export interface RoomEntry {
  code: string;
  name: string;
  /** players now */
  players: number;
  max: number;
  /** a password is needed (the code alone is not enough) */
  password: boolean;
  /** leading zero bits of the room's last event id */
  pow: number;
  /** when its last room message was received (ms since the epoch, on the lister's clock) */
  seen: number;
}

interface Entry extends RoomEntry {
  pubkey: string;
}

/** spec 11.5: an accepted `gone`, kept 75 s so that older `room`s of the same key (replayed newest first) stay out */
interface Tombstone {
  code: string;
  pubkey: string;
  createdAt: number;
  seen: number;
}

export interface ListOptions {
  app: string;
  /** bits of proof of work a message needs, 1 to 40; default 16. Anything else throws */
  minPow?: number;
  /** the directory bus; by default the relays of nostrDirBus */
  bus?: DirBusFactory;
  relays?: string[];
  WebSocket?: NostrOptions['WebSocket'];
  log?(line: string): void;
  /** called whenever the list changes (a room added, changed, gone or expired) */
  onChange?(rooms: RoomEntry[]): void;
  /** the clock in ms, for tests; the lister never lets its time go back */
  now?(): number;
}

export interface RoomList {
  /** the open rooms now, sorted by code (byte order) */
  rooms(): RoomEntry[];
  close(): void;
}

/** lists the rooms of an application; the list is a hint: a room may be gone or full */
export function listRooms(options: ListOptions): RoomList {
  const minPow = options.minPow ?? LISTER_MIN_POW;
  if (!isInt(minPow) || minPow < 1 || minPow > MAX_POW) throw new Error(`atyha: minPow is an integer from 1 to ${MAX_POW} bits`);
  const readNow = options.now ?? Date.now;
  let last = -Infinity;
  const clock = (): number => {
    last = Math.max(last, readNow());
    return last;
  };
  const entries = new Map<string, Entry>();
  /** keyed by code + ' ' + pubkey */
  const tombstones = new Map<string, Tombstone>();
  const bus = (options.bus ?? nostrDirBus({ relays: options.relays, WebSocket: options.WebSocket }))(dirTopicOf(options.app), {
    message: (content, info) => receive(content, info),
    ready: () => {
      send();
      lsTimer = setInterval(send, LS_MS);
    },
    log: (relay, what) => options.log?.(`directory ${relay}: ${what}`),
  });
  let lsTimer: ReturnType<typeof setInterval> | undefined;
  const sweep = setInterval(() => {
    if (expire(clock())) notify();
  }, 5_000);
  let closed = false;

  const send = () => {
    if (!closed) void bus.publish(LS_TEXT).catch(() => {});
  };

  const notify = () => options.onChange?.(list());

  /** drops the entries whose last room is 75 s old or more (and the tombstones as old); true when an entry went */
  function expire(t: number): boolean {
    for (const [k, d] of tombstones) if (t - d.seen >= LIFETIME_MS) tombstones.delete(k);
    let any = false;
    for (const [code, e] of entries) {
      if (t - e.seen >= LIFETIME_MS) {
        entries.delete(code);
        any = true;
      }
    }
    return any;
  }

  /** the entry with the fewest bits; among equals the oldest (smallest seen) */
  function weakest(list: Entry[]): Entry {
    let low = list[0];
    for (const e of list) if (e.pow < low.pow || (e.pow === low.pow && (e.seen < low.seen || (e.seen === low.seen && e.code < low.code)))) low = e;
    return low;
  }

  function receive(content: string, info: RawInfo) {
    if (closed) return;
    const m = parseDirMessage(content);
    if (!m || m.t === 'ls') return;
    if (info.pow < minPow) return;
    const t = clock();
    if (Math.abs(info.createdAt - t / 1000) > SKEW_S) return;
    expire(t);

    if (m.t === 'gone') {
      bury(m.code, info.pubkey, info.createdAt, t);
      const e = entries.get(m.code);
      if (e && e.pubkey === info.pubkey) {
        entries.delete(m.code);
        notify();
      }
      return;
    }

    // the room closed after this was sent: its gone came first (a relay replays newest first), or in the same second
    const dead = tombstones.get(m.code + ' ' + info.pubkey);
    if (dead && info.createdAt <= dead.createdAt) return;

    const cur = entries.get(m.code);
    if (cur) {
      if (cur.pubkey !== info.pubkey) return; // first seen wins
      Object.assign(cur, { name: m.name, players: m.n, max: m.max, password: m.pw, pow: info.pow, seen: t });
      notify();
      return;
    }

    // a new code: a key holds at most 4 entries (no eviction inside the key), and the list at most 256
    if ([...entries.values()].filter((e) => e.pubkey === info.pubkey).length >= MAX_PER_PUBKEY) return;
    let evict: Entry | undefined;
    if (entries.size >= MAX_ENTRIES) {
      const low = weakest([...entries.values()]);
      if (info.pow <= low.pow) return;
      evict = low;
    }
    if (evict) entries.delete(evict.code);
    entries.set(m.code, {
      code: m.code,
      name: m.name,
      players: m.n,
      max: m.max,
      password: m.pw,
      pow: info.pow,
      seen: t,
      pubkey: info.pubkey,
    });
    notify();
  }

  /** records a tombstone for a gone; at most 256, the one received first (then smallest code, pubkey) goes */
  function bury(code: string, pubkey: string, createdAt: number, t: number) {
    const key = code + ' ' + pubkey;
    const old = tombstones.get(key);
    if (old) {
      old.createdAt = Math.max(old.createdAt, createdAt);
      old.seen = t;
      return;
    }
    if (tombstones.size >= MAX_TOMBSTONES) {
      let low: Tombstone | undefined;
      for (const d of tombstones.values()) {
        if (!low || d.seen < low.seen || (d.seen === low.seen && (d.code < low.code || (d.code === low.code && d.pubkey < low.pubkey)))) low = d;
      }
      tombstones.delete(low!.code + ' ' + low!.pubkey);
    }
    tombstones.set(key, { code, pubkey, createdAt, seen: t });
  }

  function list(): RoomEntry[] {
    expire(clock());
    return [...entries.values()]
      .sort((a, b) => (a.code < b.code ? -1 : a.code > b.code ? 1 : 0))
      .map(({ pubkey: _pubkey, ...e }) => ({ ...e }));
  }

  return {
    rooms: list,
    close() {
      if (closed) return;
      closed = true;
      clearInterval(sweep);
      clearInterval(lsTimer);
      bus.close();
    },
  };
}
