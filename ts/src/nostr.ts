// The Nostr transport (spec section 8): one room's topic on several public
// relays at once. Publishes atyha messages as ephemeral events signed by a
// key drawn for this bus, and hands every new message of the topic over.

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

export function nostrBus(options: NostrOptions = {}): BusFactory {
  return (topic, handlers) => new NostrBus(topic, handlers, options);
}

class NostrBus implements Bus {
  private sk = schnorr.utils.randomSecretKey();
  private pubkey = bytesToHex(schnorr.getPublicKey(this.sk));
  private sub = bytesToHex(randomBytes(8));
  private sockets = new Map<string, WebSocket>();
  private seen = new Set<string>();
  private closed = false;
  private isReady = false;
  private WS: typeof WebSocket;
  private topic: string;
  private handlers: BusHandlers;

  constructor(topic: string, handlers: BusHandlers, options: NostrOptions) {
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
        this.event(m[2]);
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

  private event(ev: any) {
    if (!ev || typeof ev !== 'object' || typeof ev.id !== 'string' || typeof ev.content !== 'string') return;
    if (ev.kind !== KIND || this.seen.has(ev.id)) return;
    if (!Array.isArray(ev.tags) || !ev.tags.some((t: any) => Array.isArray(t) && t[0] === 'x' && t[1] === this.topic)) return;
    if (typeof ev.created_at !== 'number' || Math.abs(ev.created_at - Date.now() / 1000) > SKEW_S) return;
    this.seen.add(ev.id);
    if (this.seen.size > 4096) this.seen = new Set([...this.seen].slice(-1024));
    if (ev.pubkey === this.pubkey) return; // our own, echoed back
    const message = parseMessage(ev.content);
    if (message) this.handlers.message(message);
  }

  publish(message: Message) {
    if (this.closed) return;
    const content = JSON.stringify(message);
    const created_at = Math.floor(Date.now() / 1000);
    const tags = [['x', this.topic]];
    const id = bytesToHex(sha256(enc.encode(JSON.stringify([0, this.pubkey, created_at, KIND, tags, content]))));
    const sig = bytesToHex(schnorr.sign(hexToBytes(id), this.sk));
    const text = JSON.stringify(['EVENT', { id, pubkey: this.pubkey, created_at, kind: KIND, tags, content, sig }]);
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
