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
/** the lister's minimum, bits */
export const LISTER_MIN_POW = 16;
/** the largest proof of work a listing takes (mining grows as 2^bits) */
export const MAX_POW = 40;
const ANNOUNCE_MS = 30_000;
const REPLY_GAP_MS = 10_000;
const REPLY_JITTER_MS = 2_000;
const LS_MS = 20_000;
const LIFETIME_MS = 75_000;
const SKEW_S = 60;
const MAX_ENTRIES = 256;
const MAX_PER_PUBKEY = 4;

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

/** a name: at most 32 code points, no control characters, no lone surrogates (empty is fine) */
export function validName(name: string): boolean {
  return [...name].length <= 32 && !/[\p{Cc}\p{Cs}]/u.test(name);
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

/** throws when the listing cannot be sent (spec 11.2 ranges) */
export function checkListing(s: ListingState): void {
  if (!validName(s.name)) throw new Error('atyha: the listed name is at most 32 characters, with no control characters');
  if (!isInt(s.max) || s.max < 1 || s.max > 255) throw new Error('atyha: the listed max is an integer from 1 to 255');
  if (!isInt(s.players) || s.players < 0 || s.players > s.max) throw new Error('atyha: the listed players are an integer from 0 to max');
  if (typeof s.password !== 'boolean') throw new Error('atyha: the listed password is a boolean');
  if (!isInt(s.pow) || s.pow < 0 || s.pow > MAX_POW) throw new Error(`atyha: the listing proof of work is an integer from 0 to ${MAX_POW} bits`);
}

/** the options of Host: what it lists, and where (a directory bus, the relays by default) */
export interface Listed {
  name?: string;
  /** 1 to 255; default 2 */
  max?: number;
  /** players now, the host included; default 1 */
  players?: number;
  /** default: whether the host was given a password */
  password?: boolean;
  /** bits of proof of work, default 18 (spec 11.3) */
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
 * random 0 to 2 s (at most once per 10 s), and says `gone` when the room closes. Publishing is queued: one
 * event is mined at a time, and a change while one waits is sent once, with the latest state.
 */
export class DirAnnouncer {
  private opts: AnnouncerOptions;
  private bus?: DirBus;
  private active = false;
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
    if (this.bus) return;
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

  /** the room closes: `gone` (best effort), then the directory subscription ends */
  close() {
    if (!this.bus || !this.active) return;
    this.active = false;
    clearInterval(this.timer);
    clearTimeout(this.replyTimer);
    const bus = this.bus;
    const text = goneText(this.opts.code);
    this.enqueue(async () => {
      await bus.publish(text, { pow: this.opts.pow }).catch(() => {});
      bus.close();
    });
  }

  private scheduleReply() {
    if (!this.active || this.replyTimer) return;
    const wait = Math.max(Math.random() * REPLY_JITTER_MS, this.lastSent + REPLY_GAP_MS - Date.now());
    this.replyTimer = setTimeout(() => {
      this.replyTimer = undefined;
      this.room();
    }, wait);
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
  /** when its last room message was received (ms since the epoch) */
  seen: number;
}

interface Entry extends RoomEntry {
  pubkey: string;
}

export interface ListOptions {
  app: string;
  /** bits of proof of work a message needs, default 16 */
  minPow?: number;
  /** the directory bus; by default the relays of nostrDirBus */
  bus?: DirBusFactory;
  relays?: string[];
  WebSocket?: NostrOptions['WebSocket'];
  log?(line: string): void;
  /** called whenever the list changes (a room added, changed, gone or expired) */
  onChange?(rooms: RoomEntry[]): void;
  /** the clock in ms, for tests */
  now?(): number;
}

export interface RoomList {
  /** the open rooms now */
  rooms(): RoomEntry[];
  close(): void;
}

/** lists the rooms of an application; the list is a hint: a room may be gone or full */
export function listRooms(options: ListOptions): RoomList {
  const minPow = options.minPow ?? LISTER_MIN_POW;
  const now = options.now ?? Date.now;
  const entries = new Map<string, Entry>();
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
    if (expire(now())) notify();
  }, 5_000);
  let closed = false;

  const send = () => {
    if (!closed) void bus.publish(LS_TEXT).catch(() => {});
  };

  const notify = () => options.onChange?.(list());

  function expire(t: number): boolean {
    let any = false;
    for (const [code, e] of entries) {
      if (t - e.seen >= LIFETIME_MS) {
        entries.delete(code);
        any = true;
      }
    }
    return any;
  }

  function lowest(list: Entry[]): Entry {
    let low = list[0];
    for (const e of list) if (e.pow < low.pow || (e.pow === low.pow && e.seen < low.seen)) low = e;
    return low;
  }

  function receive(content: string, info: RawInfo) {
    if (closed) return;
    const m = parseDirMessage(content);
    if (!m || m.t === 'ls') return;
    if (info.pow < minPow) return;
    const t = now();
    if (Math.abs(info.createdAt - t / 1000) > SKEW_S) return;
    expire(t);

    if (m.t === 'gone') {
      const e = entries.get(m.code);
      if (e && e.pubkey === info.pubkey) {
        entries.delete(m.code);
        notify();
      }
      return;
    }

    const cur = entries.get(m.code);
    if (cur) {
      if (cur.pubkey !== info.pubkey) return; // first seen wins
      Object.assign(cur, { name: m.name, players: m.n, max: m.max, password: m.pw, pow: info.pow, seen: t });
      notify();
      return;
    }

    const all = [...entries.values()];
    const mine = all.filter((e) => e.pubkey === info.pubkey);
    let evict: Entry | undefined;
    if (mine.length >= MAX_PER_PUBKEY) {
      const low = lowest(mine);
      if (info.pow <= low.pow) return;
      evict = low;
    } else if (all.length >= MAX_ENTRIES) {
      const low = lowest(all);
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

  function list(): RoomEntry[] {
    expire(now());
    return [...entries.values()].map(({ pubkey: _pubkey, ...e }) => ({ ...e }));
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
