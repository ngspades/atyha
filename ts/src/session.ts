// The exchange (spec section 7), over any Bus: a host that answers offers,
// and join(), which turns a code and a password into the host's answer SDP.
// Nothing here knows WebRTC: the caller makes the offer and uses the answer.

import { randomBytes } from '@noble/hashes/utils.js';
import { generateCode, parseCode } from './code.ts';
import { b64u, hostRespond, joinerFinish, joinerStart, open, seal, topicOf, unb64u, type Keys, type Message } from './protocol.ts';
import { nostrBus, nostrDirBus, type BusFactory } from './nostr.ts';
import { checkListing, DirAnnouncer, HOST_POW, type Listed, type ListingState } from './directory.ts';

export interface IceServer {
  urls: string | string[];
  username?: string;
  credential?: string;
}

export type Meta = Record<string, unknown>;

// ---------------------------------------------------------------- host

export interface OfferInfo {
  sdp: string;
  meta?: Meta;
  /** the joiner's peer id for this attempt */
  joiner: string;
}

/** an answer SDP, or a refusal the joiner is shown */
export type OfferReply = { sdp: string } | { reject: string };

export interface HostOptions {
  app: string;
  /** canonical or typed; a fresh one when absent */
  code?: string;
  /** "" or absent: the code alone opens the room */
  password?: string;
  /** sent to joiners so they use the same STUN/TURN */
  ice?: IceServer[];
  /** sent to every joiner whose password was right (a server name, a version) */
  meta?: Meta;
  /** the application's answer to an offer */
  onOffer(offer: OfferInfo): Promise<OfferReply> | OfferReply;
  /** the room is reachable (a relay confirmed the subscription) */
  onOpen?(): void;
  /** hellos answered per minute (spec 7.4) */
  helloBudget?: number;
  bus?: BusFactory;
  /** list the room in the directory of the app (spec 11): it is listed once the room is open */
  listed?: Listed;
  log?(line: string): void;
}

/** the part of a listing a host may change while it is open */
export type ListingChange = Partial<Pick<ListingState, 'name' | 'max' | 'players'>>;

interface Attempt {
  joiner: string;
  keys: Keys;
  pake: Message;
  reply?: Message;
  busy?: boolean;
  at: number;
}

function checkApp(app: string) {
  const n = new TextEncoder().encode(app).length;
  if (n < 1 || n > 64) throw new Error('atyha: the app id is 1 to 64 bytes');
}

export class Host {
  readonly code: string;
  private password: string;
  private id = b64u(randomBytes(16));
  private bus;
  private attempts = new Map<string, Attempt>();
  private hellos: number[] = [];
  private sweeper;
  private opened = false;
  private closed = false;
  private options: HostOptions;
  private announcer?: DirAnnouncer;
  private listing?: ListingState;
  private dirBus?: Listed['dirBus'];
  /** settles when the `gone` of the last listing was sent (or given up) */
  private gone: Promise<void> = Promise.resolve();

  constructor(options: HostOptions) {
    this.options = options;
    checkApp(options.app);
    const code = options.code === undefined ? generateCode() : parseCode(options.code);
    if (!code) throw new Error('atyha: not a room code');
    this.code = code;
    this.password = options.password ?? '';
    if (options.listed) this.list(options.listed);
    const factory = options.bus ?? nostrBus();
    this.bus = factory(topicOf(options.app, code), {
      message: (m) => this.onMessage(m),
      ready: () => {
        if (!this.opened && !this.closed) {
          this.opened = true;
          options.onOpen?.();
          this.announcer?.start();
        }
      },
      log: (relay, what) => options.log?.(`${relay}: ${what}`),
    });
    this.sweeper = setInterval(() => {
      const old = Date.now() - 60_000;
      for (const [sid, a] of this.attempts) if (a.at < old) this.attempts.delete(sid);
    }, 10_000);
  }

  get open(): boolean {
    return this.opened;
  }

  /** whether the room is listed in the directory now (or will be, once it opens) */
  get listed(): boolean {
    return this.announcer !== undefined;
  }

  /**
   * Lists the room in the directory (spec 11.4): now when the room is open, else when it opens. With no argument
   * it lists again what was listed before `unlist()`, with the changes `setListing` made meanwhile. Each listing
   * is a new directory subscription with a new key. Throws when the listing is out of range, when there is
   * nothing to list again, when the room is listed already and a listing is passed (use `setListing`, or
   * `unlist()` first), and after `close()`.
   */
  list(listed?: Listed) {
    if (this.closed) throw new Error('atyha: the room is closed');
    if (this.announcer) {
      if (listed) throw new Error('atyha: the room is listed already (use setListing, or unlist first)');
      return;
    }
    if (listed) {
      const listing: ListingState = {
        name: listed.name ?? '',
        max: listed.max,
        players: listed.players ?? 1,
        password: listed.password ?? (this.password !== ''),
        pow: listed.pow ?? HOST_POW,
      };
      checkListing(listing);
      this.listing = listing;
      this.dirBus = listed.dirBus;
    } else if (!this.listing) {
      throw new Error('atyha: nothing to list (pass a listing)');
    }
    this.announcer = new DirAnnouncer({
      app: this.options.app,
      code: this.code,
      bus: this.dirBus ?? nostrDirBus(),
      pow: this.listing!.pow,
      state: () => this.listing!,
      log: (line) => this.options.log?.(line),
    });
    // the gone of the listing before goes first: a lister that got the new room first would keep the old entry
    const announcer = this.announcer;
    void this.gone.then(() => {
      if (this.announcer === announcer && this.opened) announcer.start();
    });
  }

  /**
   * Stops listing the room and keeps it open (spec 11.4): publishes a `gone` (best effort) and closes the
   * directory subscription. Joining by code still works. Nothing happens when the room is not listed.
   */
  unlist() {
    if (!this.announcer) return;
    // chained: an announcer that never started resolves at once, and must not hide a gone still on its way
    const closing = this.announcer.close();
    this.gone = this.gone.then(() => closing);
    this.announcer = undefined;
  }

  /**
   * Changes what the directory shows: name, players and max only (spec 11.4; password and pow stay). Throws when
   * the host never had a listing or the new listing is out of range. Publishes at once when the room is open and
   * listed; while it is not listed the change is kept for the next `list()`.
   */
  setListing(change: ListingChange) {
    if (!this.listing) throw new Error('atyha: this host has no listing (pass listed, or call list)');
    const next: ListingState = {
      ...this.listing,
      name: change.name ?? this.listing.name,
      players: change.players ?? this.listing.players,
      max: change.max ?? this.listing.max,
    };
    checkListing(next);
    this.listing = next;
    this.announcer?.changed();
  }

  close() {
    this.closed = true;
    clearInterval(this.sweeper);
    this.unlist();
    this.bus.close();
  }

  private onMessage(m: Message) {
    if (m.t === 'hello') this.onHello(m);
    else if (m.t === 'offer' && m.to === this.id) void this.onOffer(m);
  }

  private onHello(m: Message) {
    const known = this.attempts.get(m.sid);
    if (known) {
      if (known.joiner === m.from) this.bus.publish(known.pake);
      return;
    }
    const now = Date.now();
    this.hellos = this.hellos.filter((t) => t > now - 60_000);
    if (this.hellos.length >= (this.options.helloBudget ?? 20)) {
      this.options.log?.('hello ignored: over the budget');
      return;
    }
    this.hellos.push(now);
    const sid = unb64u(m.sid)!;
    const r = hostRespond(this.options.app, this.code, this.password, sid, unb64u(m.Y!)!);
    if (!r) return;
    const payload: Record<string, unknown> = {};
    if (this.options.ice?.length) payload.ice = this.options.ice;
    if (this.options.meta) payload.meta = this.options.meta;
    const pake: Message = { v: 1, t: 'pake', sid: m.sid, from: this.id, to: m.from, Y: b64u(r.Yb), c: seal(r.keys.hj, 0, 'pake', sid, payload) };
    this.attempts.set(m.sid, { joiner: m.from, keys: r.keys, pake, at: now });
    this.bus.publish(pake);
  }

  private async onOffer(m: Message) {
    const a = this.attempts.get(m.sid);
    if (!a || a.joiner !== m.from) return;
    if (a.reply) {
      this.bus.publish(a.reply);
      return;
    }
    if (a.busy) return;
    const sid = unb64u(m.sid)!;
    const p = open(a.keys.jh, 0, 'offer', sid, m.c!);
    if (!p || typeof p.sdp !== 'string') return; // wrong password, or forged
    a.busy = true;
    const meta = p.meta && typeof p.meta === 'object' && !Array.isArray(p.meta) ? (p.meta as Meta) : undefined;
    let reply: OfferReply;
    try {
      reply = await this.options.onOffer({ sdp: p.sdp, meta, joiner: m.from });
    } catch (e) {
      reply = { reject: 'the host could not answer' };
      this.options.log?.(`onOffer failed: ${e}`);
    }
    const base = { v: 1 as const, sid: m.sid, from: this.id, to: m.from };
    a.reply =
      'sdp' in reply
        ? { ...base, t: 'answer', c: seal(a.keys.hj, 1, 'answer', sid, { sdp: reply.sdp }) }
        : { ...base, t: 'reject', c: seal(a.keys.hj, 1, 'reject', sid, { reason: reply.reject }) };
    a.at = Date.now();
    this.bus.publish(a.reply);
  }
}

// ---------------------------------------------------------------- joiner

export type JoinErrorCode = 'bad_code' | 'no_relay' | 'no_room' | 'wrong_password' | 'rejected' | 'no_answer' | 'cancelled';

export class JoinError extends Error {
  readonly code: JoinErrorCode;
  constructor(code: JoinErrorCode, message: string) {
    super(message);
    this.code = code;
  }
}

export interface JoinOptions {
  app: string;
  code: string;
  password?: string;
  /** sent to the host with the offer (a player name, a version) */
  meta?: Meta;
  /** makes the peer connection with the host's ICE servers (or none) and returns its complete offer SDP */
  makeOffer(ice: IceServer[] | undefined, hostMeta: Meta | undefined): Promise<string>;
  timeoutMs?: number;
  signal?: AbortSignal;
  bus?: BusFactory;
  log?(line: string): void;
}

export interface Joined {
  sdp: string;
  hostMeta?: Meta;
}

export function join(options: JoinOptions): Promise<Joined> {
  try {
    checkApp(options.app);
  } catch (e) {
    return Promise.reject(e);
  }
  const code = parseCode(options.code);
  if (!code) return Promise.reject(new JoinError('bad_code', 'that is not a room code'));
  const password = options.password ?? '';
  const deadline = options.timeoutMs ?? 25_000;

  return new Promise<Joined>((resolve, reject) => {
    const sidBytes = randomBytes(16);
    const sid = b64u(sidBytes);
    const me = b64u(randomBytes(16));
    const A = joinerStart(options.app, code, password, sidBytes);
    const hello: Message = { v: 1, t: 'hello', sid, from: me, Y: b64u(A.Y) };
    let host: string | null = null;
    let keys: Keys | null = null;
    let offer: Message | null = null;
    let badPake = false;
    let hostMeta: Meta | undefined;
    let ready = false;
    let finished = false;
    const timers: ReturnType<typeof setTimeout>[] = [];
    let repeat: ReturnType<typeof setInterval> | undefined;

    const finish = (err: JoinError | null, value?: Joined) => {
      if (finished) return;
      finished = true;
      for (const t of timers) clearTimeout(t);
      clearInterval(repeat);
      bus.close();
      options.signal?.removeEventListener('abort', onAbort);
      if (err) reject(err);
      else resolve(value!);
    };
    const onAbort = () => finish(new JoinError('cancelled', 'cancelled'));
    options.signal?.addEventListener('abort', onAbort);

    const every = (m: Message) => {
      clearInterval(repeat);
      bus.publish(m);
      repeat = setInterval(() => bus.publish(m), 2_000);
    };

    const factory = options.bus ?? nostrBus();
    const bus = factory(topicOf(options.app, code), {
      ready: () => {
        if (ready || finished) return;
        ready = true;
        every(hello);
        timers.push(
          setTimeout(() => {
            if (!host) finish(badPake ? new JoinError('wrong_password', 'wrong password') : new JoinError('no_room', 'nobody is hosting that code'));
          }, deadline),
        );
      },
      message: (m) => {
        if (finished || m.sid !== sid || m.to !== me) return;
        if (m.t === 'pake' && !host) onPake(m);
        else if ((m.t === 'answer' || m.t === 'reject') && m.from === host && keys) onReply(m);
      },
      log: (relay, what) => options.log?.(`${relay}: ${what}`),
    });
    timers.push(
      setTimeout(() => {
        if (!ready) finish(new JoinError('no_relay', 'no relay could be reached'));
      }, 10_000),
    );

    function onPake(m: Message) {
      const k = joinerFinish(A, sidBytes, unb64u(m.Y!)!);
      const p = k ? open(k.hj, 0, 'pake', sidBytes, m.c!) : null;
      if (!k || !p) {
        if (!badPake) {
          badPake = true;
          timers.push(setTimeout(() => !host && finish(new JoinError('wrong_password', 'wrong password')), 4_000));
        }
        return;
      }
      host = m.from;
      keys = k;
      clearInterval(repeat);
      const ice = Array.isArray(p.ice) && p.ice.length ? (p.ice as IceServer[]) : undefined;
      hostMeta = p.meta && typeof p.meta === 'object' && !Array.isArray(p.meta) ? (p.meta as Meta) : undefined;
      Promise.resolve(options.makeOffer(ice, hostMeta)).then(
        (sdp) => {
          if (finished) return;
          const payload: Record<string, unknown> = { sdp };
          if (options.meta) payload.meta = options.meta;
          offer = { v: 1, t: 'offer', sid, from: me, to: host!, c: seal(keys!.jh, 0, 'offer', sidBytes, payload) };
          every(offer);
          timers.push(setTimeout(() => finish(new JoinError('no_answer', 'the host did not answer')), deadline));
        },
        (e) => finish(new JoinError('no_answer', `could not make the offer: ${e}`)),
      );
    }

    function onReply(m: Message) {
      if (!offer) return;
      const p = open(keys!.hj, 1, m.t, sidBytes, m.c!);
      if (!p) return;
      if (m.t === 'answer' && typeof p.sdp === 'string') finish(null, { sdp: p.sdp, hostMeta });
      else if (m.t === 'reject') finish(new JoinError('rejected', typeof p.reason === 'string' ? p.reason : 'refused'));
    }
  });
}
