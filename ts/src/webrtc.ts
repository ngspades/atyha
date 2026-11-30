// The recommended DataChannel profile (spec section 9) on the standard
// RTCPeerConnection: a browser's, or a polyfill's in Node
// (node-datachannel/polyfill). No trickle ICE: every candidate is in the SDP.

import { Host, join, type HostOptions, type IceServer, type JoinOptions, type Meta } from './session.ts';

export const DEFAULT_ICE: IceServer[] = [{ urls: 'stun:stun.l.google.com:19302' }];

export interface Peer {
  pc: RTCPeerConnection;
  /** channel 0: ordered and reliable */
  reliable: RTCDataChannel;
  /** channel 1: unordered, no retransmits */
  unreliable: RTCDataChannel;
  /** the other side's meta (the host's, for a joiner; the joiner's, for a host) */
  meta?: Meta;
}

interface Rtc {
  RTCPeerConnection?: typeof RTCPeerConnection;
}

function ctor(o: Rtc): typeof RTCPeerConnection {
  const C = o.RTCPeerConnection ?? (globalThis as any).RTCPeerConnection;
  if (!C) throw new Error('atyha: no RTCPeerConnection here (pass options.RTCPeerConnection)');
  return C;
}

function gathered(pc: RTCPeerConnection, ms: number): Promise<void> {
  return new Promise((resolve) => {
    if (pc.iceGatheringState === 'complete') return resolve();
    const t = setTimeout(resolve, ms);
    pc.addEventListener('icegatheringstatechange', () => {
      if (pc.iceGatheringState === 'complete') {
        clearTimeout(t);
        resolve();
      }
    });
  });
}

function opened(channels: RTCDataChannel[], pc: RTCPeerConnection, ms: number): Promise<void> {
  return new Promise((resolve, reject) => {
    let n = 0;
    const t = setTimeout(() => reject(new Error('the connection did not open')), ms);
    for (const ch of channels) {
      const ok = () => {
        if (++n === channels.length) {
          clearTimeout(t);
          resolve();
        }
      };
      if (ch.readyState === 'open') ok();
      else ch.addEventListener('open', ok, { once: true });
    }
    pc.addEventListener('connectionstatechange', () => {
      if (pc.connectionState === 'failed') {
        clearTimeout(t);
        reject(new Error('the connection failed (no route between the two: a TURN server may be needed)'));
      }
    });
  });
}

export interface JoinPeerOptions extends Omit<JoinOptions, 'makeOffer'>, Rtc {
  /** ICE servers when the host sends none */
  ice?: IceServer[];
}

/** joins a room and returns the open connection */
export async function joinPeer(options: JoinPeerOptions): Promise<Peer> {
  const PC = ctor(options);
  let pc: RTCPeerConnection | null = null;
  let reliable!: RTCDataChannel, unreliable!: RTCDataChannel;
  try {
    const joined = await join({
      ...options,
      async makeOffer(ice) {
        pc = new PC({ iceServers: ice ?? options.ice ?? DEFAULT_ICE });
        reliable = pc.createDataChannel('reliable');
        unreliable = pc.createDataChannel('unreliable', { ordered: false, maxRetransmits: 0 });
        reliable.binaryType = unreliable.binaryType = 'arraybuffer';
        await pc.setLocalDescription(await pc.createOffer());
        await gathered(pc, 5_000);
        return pc.localDescription!.sdp;
      },
    });
    await pc!.setRemoteDescription({ type: 'answer', sdp: joined.sdp });
    await opened([reliable, unreliable], pc!, 20_000);
    return { pc: pc!, reliable, unreliable, meta: joined.hostMeta };
  } catch (e) {
    (pc as RTCPeerConnection | null)?.close();
    throw e;
  }
}

export interface HostPeersOptions extends Omit<HostOptions, 'onOffer'>, Rtc {
  /** a new joiner, its channels open */
  onPeer(peer: Peer): void;
  /** refuse a joiner before any connection is made (room full...): return the reason */
  admit?(meta: Meta | undefined): string | null;
}

/** hosts a room; every joiner whose code and password are right becomes a Peer */
export function hostPeers(options: HostPeersOptions): Host {
  const PC = ctor(options);
  return new Host({
    ...options,
    async onOffer({ sdp, meta }) {
      const refusal = options.admit?.(meta) ?? null;
      if (refusal) return { reject: refusal };
      const pc = new PC({ iceServers: options.ice ?? DEFAULT_ICE });
      const channels: Record<string, RTCDataChannel> = {};
      const both = new Promise<void>((resolve) => {
        pc.addEventListener('datachannel', (e) => {
          const ch = e.channel;
          ch.binaryType = 'arraybuffer';
          if (ch.label === 'reliable' || ch.label === 'unreliable') channels[ch.label] = ch;
          else ch.close();
          if (channels.reliable && channels.unreliable) resolve();
        });
      });
      await pc.setRemoteDescription({ type: 'offer', sdp });
      await pc.setLocalDescription(await pc.createAnswer());
      await gathered(pc, 5_000);
      const answer = pc.localDescription!.sdp;
      const timer = setTimeout(() => pc.close(), 30_000);
      both
        .then(() => opened([channels.reliable, channels.unreliable], pc, 20_000))
        .then(() => {
          clearTimeout(timer);
          options.onPeer({ pc, reliable: channels.reliable, unreliable: channels.unreliable, meta });
        })
        .catch(() => pc.close());
      return { sdp: answer };
    },
  });
}
