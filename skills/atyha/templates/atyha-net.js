// atyha-net.js: a drop-in multiplayer layer on top of Atyha, for any JavaScript game
// (PixiJS, Phaser, Three.js, Babylon.js, Kaplay, plain canvas, Node). Copy this file
// into the game and adapt it; it depends only on the `atyha` package.
//
// Topology: a star. The host keeps one WebRTC connection per joiner and relays
// messages between joiners, so every player can talk to every other one.
//
//   const net = createNet({ app: 'my-game-<random>', onMessage, onPeerJoin, onPeerLeave });
//   const code = await net.host({ maxPlayers: 4 });     // show `code` to the player
//   await net.join('HK4M-7TRW');                        // on the other machines
//   net.send({ type: 'chat', text: 'hi' });              // everyone, reliable
//   net.send({ type: 'pos', x, y }, { reliable: false }); // everyone, unreliable (state that goes stale)
//   net.send({ type: 'hit' }, { to: someId });           // one player
//
// Messages are JSON values. Every message has a sender id that the host checks,
// so a joiner cannot pretend to be someone else.

import { hostPeers, joinPeer, displayCode, JoinError } from 'atyha';

export { JoinError };

const GRACE_MS = 3000; // how long a "disconnected" connection may take to come back

export function createNet(options) {
  const {
    app,
    password = '',
    ice,
    RTCPeerConnection, // only needed outside browsers (node-datachannel/polyfill)
    onMessage = () => {}, // (data, fromId, { reliable }) => void
    onPeerJoin = () => {}, // (id, meta) => void
    onPeerLeave = () => {}, // (id) => void
    onHostLeft = () => {}, // () => void, joiners only: the game is over
    log,
  } = options;
  if (!app) throw new Error('atyha-net: pass `app`, a long random id of your own');

  const id = options.id ?? randomId();
  const links = new Map(); // host: joiner id -> Peer; joiner: host id -> Peer
  const ready = new Set(); // host: joiners that said hello (they listen, so they can be written to)
  const players = new Map(); // every other player: id -> meta
  let role = null; // 'host' | 'joiner'
  let room = null; // the Host object, host only
  let hostId = null;
  let closed = false;

  const rtc = RTCPeerConnection ? { RTCPeerConnection } : {};

  function channel(peer, reliable) {
    return reliable ? peer.reliable : peer.unreliable;
  }

  function write(peer, reliable, envelope) {
    const ch = channel(peer, reliable);
    if (ch.readyState === 'open') ch.send(JSON.stringify(envelope));
  }

  function addPlayer(pid, meta) {
    if (pid === id || players.has(pid)) return;
    players.set(pid, meta ?? {});
    onPeerJoin(pid, meta ?? {});
  }

  function removePlayer(pid) {
    if (!players.delete(pid)) return;
    if (!closed) onPeerLeave(pid);
  }

  function readyLinks(except) {
    const out = [];
    for (const pid of ready) if (pid !== except) out.push(links.get(pid));
    return out;
  }

  // Watch one connection; call `gone` once when it is lost for good.
  function watch(peer, gone) {
    let timer = null;
    let done = false;
    const finish = () => {
      if (done) return;
      done = true;
      clearTimeout(timer);
      gone();
    };
    peer.pc.addEventListener('connectionstatechange', () => {
      const state = peer.pc.connectionState;
      if (state === 'connected') clearTimeout(timer);
      else if (state === 'disconnected') {
        clearTimeout(timer);
        timer = setTimeout(finish, GRACE_MS);
      } else if (state === 'failed' || state === 'closed') finish();
    });
    peer.reliable.addEventListener('close', finish);
  }

  // Host: one message from joiner `from` (its id comes from the link, never from the message).
  function hostReceive(from, envelope, reliable) {
    if (envelope.k === 'hello' && !ready.has(from)) {
      // The joiner listens now: tell it who is here, and everyone else about it.
      const peer = links.get(from);
      write(peer, true, {
        k: 'roster',
        players: [...players].map(([oid, ometa]) => ({ id: oid, meta: ometa })),
      });
      const meta = players.get(from);
      for (const other of readyLinks(from)) write(other, true, { k: 'join', id: from, meta });
      ready.add(from);
      return;
    }
    if (envelope.k !== 'm' || !ready.has(from)) return;
    const out = { k: 'm', f: from, t: envelope.t ?? null, d: envelope.d };
    if (out.t === null) {
      onMessage(out.d, from, { reliable });
      for (const peer of readyLinks(from)) write(peer, reliable, out);
    } else if (out.t === id) {
      onMessage(out.d, from, { reliable });
    } else {
      if (ready.has(out.t)) write(links.get(out.t), reliable, out);
    }
  }

  // Joiner: one message from the host.
  function joinerReceive(envelope, reliable) {
    switch (envelope.k) {
      case 'm':
        onMessage(envelope.d, envelope.f, { reliable });
        break;
      case 'roster':
        for (const p of envelope.players) addPlayer(p.id, p.meta);
        break;
      case 'join':
        addPlayer(envelope.id, envelope.meta);
        break;
      case 'leave':
        removePlayer(envelope.id);
        break;
    }
  }

  function listen(peer, handler) {
    for (const reliable of [true, false]) {
      channel(peer, reliable).onmessage = (e) => {
        if (typeof e.data !== 'string') return;
        let envelope;
        try {
          envelope = JSON.parse(e.data);
        } catch {
          return;
        }
        if (envelope && typeof envelope === 'object') handler(envelope, reliable);
      };
    }
  }

  return {
    id,
    get isHost() {
      return role === 'host';
    },
    get hostId() {
      return hostId;
    },
    /** every other player in the room: id -> meta */
    get players() {
      return players;
    },
    /** the Host object of atyha (host only), for setListing(), unlist() and list() */
    get room() {
      return room;
    },

    /** Opens a room. Resolves with the code to show ("HK4M-7TRW") once it is reachable. */
    host({ maxPlayers = 8, meta = {}, listed } = {}) {
      if (role) throw new Error('atyha-net: already hosting or joined');
      role = 'host';
      hostId = id;
      return new Promise((resolve) => {
        room = hostPeers({
          app,
          password,
          ice,
          ...rtc,
          log,
          listed,
          meta: { ...meta, id },
          onOpen: () => resolve(displayCode(room.code)),
          admit: (joinerMeta) => {
            if (typeof joinerMeta?.id !== 'string') return 'bad player id';
            if (joinerMeta.id === id || links.has(joinerMeta.id)) return 'player id already in the room';
            if (links.size + 1 >= maxPlayers) return 'room full';
            return null;
          },
          onPeer: (peer) => {
            const pid = peer.meta.id;
            if (closed || links.has(pid)) return peer.pc.close();
            const { id: _, ...pmeta } = peer.meta;
            // Nothing is sent to the joiner before its hello: until then it may not listen yet.
            links.set(pid, peer);
            listen(peer, (envelope, reliable) => hostReceive(pid, envelope, reliable));
            watch(peer, () => {
              if (links.get(pid) !== peer) return;
              links.delete(pid);
              const wasReady = ready.delete(pid);
              peer.pc.close();
              if (wasReady) for (const other of readyLinks()) write(other, true, { k: 'leave', id: pid });
              removePlayer(pid);
            });
            addPlayer(pid, pmeta);
          },
        });
      });
    },

    /** Joins a room by code. Rejects with a JoinError (e.code: no_room, wrong_password, rejected...). */
    async join(code, { meta = {}, signal } = {}) {
      if (role) throw new Error('atyha-net: already hosting or joined');
      role = 'joiner';
      let peer;
      try {
        peer = await joinPeer({ app, code, password, ice, ...rtc, log, signal, meta: { ...meta, id } });
      } catch (e) {
        role = null;
        throw e;
      }
      const { id: hid, ...hmeta } = peer.meta ?? {};
      hostId = hid;
      links.set(hid, peer);
      listen(peer, joinerReceive);
      write(peer, true, { k: 'hello' });
      watch(peer, () => {
        links.delete(hid);
        peer.pc.close();
        for (const pid of [...players.keys()]) removePlayer(pid);
        if (!closed) onHostLeft();
      });
      addPlayer(hid, hmeta);
    },

    /** Sends `data` (any JSON value) to everyone, or to one player with `to`. */
    send(data, { reliable = true, to = null } = {}) {
      const envelope = { k: 'm', f: id, t: to, d: data };
      if (role === 'host') {
        if (to === null) for (const peer of readyLinks()) write(peer, reliable, envelope);
        else if (ready.has(to)) write(links.get(to), reliable, envelope);
      } else if (role === 'joiner') {
        const peer = links.get(hostId);
        if (peer) write(peer, reliable, envelope);
      }
    },

    /** Leaves the room (and closes it, for the host). */
    close() {
      closed = true;
      room?.close();
      for (const peer of links.values()) peer.pc.close();
      links.clear();
      ready.clear();
    },
  };
}

function randomId() {
  const bytes = new Uint8Array(8);
  crypto.getRandomValues(bytes);
  return Array.from(bytes, (b) => b.toString(16).padStart(2, '0')).join('');
}
