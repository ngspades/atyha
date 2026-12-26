#import "../template.typ": *


Atyha lets a program (the *joiner*) reach another (the *host*) by a short *room code* that a person reads
aloud or pastes, and set up a WebRTC connection between them, with no server of its own. The host's address, ICE
servers and SDP travel through *public Nostr relays*; an optional *password* protects the room with a PAKE
(CPace), so the relays and anyone watching them learn nothing that lets them join a password room or tamper with
the connection.

Atyha is signalling only. What it carries is one SDP offer and one SDP answer, both complete (no trickle ICE).
What runs on the WebRTC connection afterwards (DataChannels, media, the application's protocol) is the
application's business; section 9 gives a recommended DataChannel profile.

The key words MUST, SHOULD and MAY are used as in RFC 2119.

This page is the reference text of #repo("spec/atyha-v1.md") in this
repository; the #link(repo-url + "/blob/main/vectors/atyha-v1.json")[test
vectors] beside it are what every implementation reproduces, in TypeScript
(#repo("ts/")), C (#repo("c/")), Go (#repo("go/")), Rust (#repo("rust/")), C\# (#repo("csharp/"))
and Godot (#repo("godot/")).

= 1. Notation <protocol:1-notation>

- `||` is concatenation of byte strings.
- `lv_cat(a, b, ...)` is the length-value concatenation of draft-irtf-cfrg-cpace-21 (A.1): each argument is
  preceded by its length in unsigned LEB128. `lv_cat("1234", "5", "", "678") = 04 31323334 01 35 00 03 363738`.
- Strings are UTF-8 bytes, with no normalization.
- `b64u(x)` is base64url (RFC 4648 section 5) *without padding*. Decoders MUST refuse padding and characters
  outside the alphabet.
- `hex(x)` is lowercase hexadecimal.
- `random(n)` is n bytes from a cryptographically secure generator.

= 2. Parameters <protocol:2-parameters>

#table(
  columns: (auto, 1fr),
  table.header([name], [value]),
  [protocol label `P`], [`atyha/1`],
  [code alphabet `A`], [`ABCDEFHJKMNPRTUVWXYZ34579` (25 symbols)],
  [code length], [8 symbols],
  [Nostr event kind `KIND`], [`21490` (ephemeral range)],
  [hello retry interval], [2 s],
  [join deadline (code to answer)], [25 s],
  [host hello budget], [20 per 60 s per room (section 7.4)],
  [directory announce interval], [30 s (section 11)],
  [directory entry lifetime], [75 s without a new announcement],
  [directory proof of work], [host default 18 bits, lister minimum 16 bits (section 11.3)],
)

An *application id* `app` (a non-empty UTF-8 string, at most 64 bytes, such as `ngspades`; implementations
refuse any other) separates applications: a code in one application never reaches a host of another.

*Choose a random application id.* The id is the only thing that separates your application from the others: its rooms, and above all its directory (section 11), are shared with every program that uses the same string. A short or obvious id (`chess`, `my-game`) puts your lobby next to everyone else's, spam included. Generate a long random id once (16 or more random characters, such as a UUID without dashes, or `my-game-` followed by 16 hex digits) and keep it in your program. It is not a secret and costs nothing to publish: it only has to be yours alone.

= 3. Room codes <protocol:3-room-codes>

A code is 8 symbols from `A`. The alphabet leaves out every symbol people confuse (`I L O Q 0 1`, and `G S 2 6 8`,
which read as `6 5 Z G B`): 25^8 ≈ 1.5 × 10^11 codes.

*Generation.* Draw bytes with `random`; a byte `b < 250` gives the symbol `A[b mod 25]`, any other byte is
discarded (no modulo bias). A host draws a new code for every room.

*Display.* `XXXX-XXXX`, for instance `HK4M-7TRW`.

*Parsing* (what a person typed or pasted):
+ Remove leading and trailing white space (any Unicode White\_Space character).
+ If the text starts with a URI scheme followed by `://` (`[A-Za-z][A-Za-z0-9+.-]*://`), drop it.
+ Drop every `-`, space and tab.
+ Upper-case ASCII letters.
+ The result MUST be exactly 8 symbols, all in `A`; otherwise the text is not a code.

`hk4m 7trw`, `HK4M-7TRW` and `myapp://HK4M7TRW` are the same code, `HK4M7TRW` (its *canonical form*, the one
every computation below uses).

= 4. Topic <protocol:4-topic>

The Nostr tag every message of a room carries:

```
topic = hex(SHA-256(lv_cat("atyha/1 topic", app, code)))
```

64 hex characters. Anyone who knows `app` can compute the topic of every code, so the topic tells an observer
which codes are in use: rooms without a password are open to whoever learns their code, by design. A password
room is protected by section 5, not by the topic.

= 5. Authentication: CPace <protocol:5-authentication-cpace>

CPace with ristretto255 and SHA-512 (CPACE-RISTR255-SHA512) exactly as in draft-irtf-cfrg-cpace-21, in the
*initiator-responder* setting (`transcript_ir`). The joiner is the initiator A, the host the responder B.

#table(
  columns: (auto, 1fr),
  table.header([CPace input], [value]),
  [PRS], [`lv_cat(code, password)`; `password` is the UTF-8 bytes as typed, `""` for a room with none],
  [CI], [`lv_cat("atyha/1", app)`],
  [sid], [`random(16)`, drawn by the joiner for each join attempt, sent in `hello`],
  [ADa, ADb], [`""`],
)

Every room runs CPace, with or without a password: the code alone then authenticates, which stops a relay from
replacing the SDP (and so the DTLS fingerprint) of a room it does not know the code of, and costs one scalar
multiplication per side.

Both sides compute `ISK` (64 bytes). Each side MUST abort the attempt if the peer's share does not decode or `K` is
the identity (CPace's `scalar_mult_vfy`).

*Keys.* HKDF-SHA-256 (RFC 5869) with `IKM = ISK`, `salt = sid`, `L = 32`:

```
k_hj = HKDF(ISK, sid, "atyha/1 host to joiner")
k_jh = HKDF(ISK, sid, "atyha/1 joiner to host")
```

*Sealing.* ChaCha20-Poly1305 (RFC 8439). The nonce is 11 zero bytes followed by the message's *number* in its
direction (one byte); the additional data is `lv_cat("atyha/1", t, sid)` where `t` is the message type. A key never
seals two different plaintexts under one number: a message sent again is the same ciphertext.

#table(
  columns: (auto, auto, 1fr),
  table.header([direction], [number], [message]),
  [host to joiner], [0], [`pake`],
  [host to joiner], [1], [`answer` or `reject` (one of them, never both)],
  [joiner to host], [0], [`offer`],
)

A sealed payload is a UTF-8 JSON object; `c = b64u(ciphertext || tag)`.

= 6. Messages <protocol:6-messages>

Every message is a UTF-8 JSON object with:

#table(
  columns: (auto, 1fr),
  table.header([field], []),
  [`v`], [`1`],
  [`t`], [the type: `hello`, `pake`, `offer`, `answer`, `reject`],
  [`sid`], [`b64u(sid)`],
  [`from`], [`b64u(random(16))`, the sender's peer id, drawn per room (host) or per attempt (joiner)],
  [`to`], [the receiver's peer id; absent in `hello`],
)

and by type:

#table(
  columns: (auto, auto, auto, 1fr),
  table.header([t], [from], [extra fields], [sealed payload]),
  [`hello`], [joiner], [`Y`: `b64u(Ya)`], [none],
  [`pake`], [host], [`Y`: `b64u(Yb)`, `c`], [`{"ice": [...]?, "meta": {...}?}`],
  [`offer`], [joiner], [`c`], [`{"sdp": "<offer>", "meta": {...}?}`],
  [`answer`], [host], [`c`], [`{"sdp": "<answer>"}`],
  [`reject`], [host], [`c`], [`{"reason": "<text>"}`],
)

- `ice` is the host's ICE server list, as `RTCIceServer` objects (`urls` a string or an array of strings, optional
  `username` and `credential`), so the joiner can use the host's TURN. A joiner uses it in place of its own list
  when it is present and non-empty.
- `meta` is the application's own object (a player name, a server name, a protocol version), at most 2 KB once
  encoded (a sender's duty; receivers need not check it). Atyha passes it through.
- Unknown fields MUST be ignored. A message with another `v`, a field of the wrong type or a value that does not
  decode MUST be ignored.

= 7. The exchange <protocol:7-the-exchange>

```
joiner                                          host
  hello {sid, from=J, Y=Ya}            ──►        (computes Yb, ISK)
                                        ◄──       pake {sid, from=H, to=J, Y=Yb, c=seal(k_hj, 0, {ice, meta})}
  (computes ISK, opens c: the password
   is right; makes its peer connection
   with ice, gathers every candidate)
  offer {sid, from=J, to=H, c=seal(k_jh, 0, {sdp, meta})}  ──►
                                        ◄──       answer {.., c=seal(k_hj, 1, {sdp})}   or   reject {..}
  (sets the answer; ICE and DTLS follow, peer to peer)
```

== 7.1 Joiner <protocol:joiner>

+ Parse the code (section 3; *bad\_code* when it is not one); compute `topic`; draw `sid`, its peer id and `ya`; subscribe (section 8). No relay confirms the subscription within 10 s: report *no\_relay*.
+ Send `hello` once subscribed on at least one relay, and again every 2 s (a new Nostr event each time) until a `pake` for its `sid` arrives.
+ On the first `pake` with its `sid` and `to`: compute `K` and `ISK`, open `c` with `k_hj`, number 0. If it does not open, the password is wrong (or someone else answered): keep waiting 4 s more for another `pake`, then report *wrong\_password* (or at the 25 s deadline of step 6, whichever comes first). If it opens, keep this host's peer id and ignore every other host.
+ Make the peer connection (with `ice` when present; entries without a usable `urls` are skipped), wait for ICE gathering to complete (at most 5 s), send `offer`, and again every 2 s until an `answer` or `reject` arrives. An offer not made within 25 s of the `pake` is reported as *no\_answer*.
+ `answer`: open it (number 1), set it as the remote description. `reject`: open it, report *rejected* with its `reason`.
+ No `pake` within 25 s of the first `hello`: report *no\_room*. No `answer` or `reject` within 25 s of the first `offer`: report *no\_answer*. The application may give up at any time (*cancelled*).

The error names above (`bad_code`, `no_relay`, `no_room`, `wrong_password`, `rejected`, `no_answer`, `cancelled`) are
what every implementation reports, so applications can translate them the same way.

== 7.2 Host <protocol:host>

+ Draw the code and its peer id; compute `topic`; subscribe. The room is *open* once at least one relay has confirmed the subscription (EOSE).
+ `hello` with a `sid` not seen before (and within the budget, 7.4): draw `yb`, compute `Yb`, `K`, `ISK`; keep the attempt (sid, joiner id, keys) for 60 s; send `pake`. A `hello` with a known `sid` and the same `from` gets the same `pake` again.
+ `offer` for a kept attempt, from its joiner: open it (number 0). If it does not open, ignore it (wrong password, or forged). If it opens, hand the SDP and `meta` to the application, which returns an answer SDP or a refusal; send `answer` or `reject` and keep it, so that the same `offer` again gets the same reply.
+ Close the subscription when the room ends.

== 7.3 Timing <protocol:timing>

A relay delivers in well under a second, so a join takes about two relay round trips plus ICE gathering. Both sides
accept messages whose Nostr `created_at` is within 60 s of their clock.

== 7.4 Guessing <protocol:guessing>

Each `hello` lets its sender test *one* password against the host, and no observer can test any offline. A host
answers at most 20 `hello` per 60 s per room (sliding window; MAY be configured) and ignores the rest: a person typing
the right password never meets the limit, a script trying a list of passwords gets 20 guesses a minute. A room
whose password is in the first thousand of a list therefore stands for about an hour against a determined
attacker: a password is for keeping strangers out of a game, not for secrets.

= 8. Nostr transport <protocol:8-nostr-transport>

Messages travel as Nostr events (NIP-01) of kind `KIND` (ephemeral: relays forward them to subscribers and do not
store them).

- `content`: the message JSON text. `tags`: `[["x", topic]]`. `created_at`: the sender's clock in seconds.
- `pubkey`, `id`, `sig`: NIP-01, signed with BIP-340 Schnorr by a secp256k1 key drawn for the room (host) or the
  attempt (joiner) and never reused. The relay checks the signature; receivers MAY skip checking it, since every
  message that matters is authenticated by section 5.
- Subscribe with `["REQ", <sub id>, {"kinds": [KIND], "#x": [topic], "since": <now - 60>}]`, publish with
  `["EVENT", <event>]`, end with `["CLOSE", <sub id>]`.
- Use several relays at once (default: all of the list below that connect; at least 3 SHOULD be tried); publish
  every event to every connected relay; drop an event whose `id` was seen. A message repeated in a new event (the
  2 s resends) is NOT dropped by the transport: section 7 says what each side does with a repeat.
- A relay connection that closes is opened again after 2 s, doubling up to 30 s.
- A relay that answers `["OK", id, false, "rate-limited: ..."]` or `["CLOSED", sub, "rate-limited: ..."]` is
  closed and opened again after 60 s; one that answers `blocked:`, `restricted:`, `auth-required:` or `pow:` is
  closed and not opened again for the session.
- Applications SHOULD let the relay list be configured.

Default relays (section 10 records when they were last checked):

```
wss://nos.lol
wss://relay.primal.net
wss://relay.nostr.net
wss://relay.snort.social
wss://nostr.mom
wss://nostr.overmind.lol
wss://bucket.coracle.social
```

Each of these took a kind 21490 event from a fresh key and delivered it to a subscriber in 230 to 600 ms (from
Brazil) on the date of section 10. Some well-known relays do not: `purplepag.es` and `relay.nos.social` refuse the
kind, `nostr.wine` takes only its members, `offchain.pub` refuses keys outside its web of trust (with no
machine-readable prefix), and `nostr.data.haus` refuses the TLS key exchange libdatachannel offers (P-256 only). A refusal without one of the prefixes above leaves the relay connected (it may take a
later event), but an implementation SHOULD stop publishing to a relay that refused every event it sent.

= 9. Recommended DataChannel profile <protocol:9-recommended-datachannel-profile>

Not part of the exchange; what the Atyha libraries open by default, which suits a game:

#table(
  columns: (auto, auto, 1fr),
  table.header([label], [options], [meaning]),
  [`reliable`], [ordered, reliable (the defaults)], [channel 0],
  [`unreliable`], [`ordered: false`, `maxRetransmits: 0`], [channel 1],
)

The joiner creates both before its offer. A text message is control, a binary one is the application's data. Some
stacks cannot tell the two apart (com.unity.webrtc) or need the unreliable flag spelled out (libdatachannel:
`unreliable = true` with `maxRetransmits = 0`); an application that has to run on them keeps its own framing.

= 10. Test vectors and status <protocol:10-test-vectors-and-status>

`vectors/atyha-v1.json` holds the code, topic, CPace, key and sealing values for fixed inputs; every
implementation MUST reproduce them. The relays of section 8 were checked on 2026-11-30. The same file holds the
vectors of section 11: the directory topic, a mined event, 52 messages to accept or refuse, the listing checks and
sixteen lister scenarios; every implementation runs all of them.

= 11. Directory: listing open rooms <protocol:11-directory>

Optional. A host MAY list its room in a *directory* so that people can see the rooms of an application without
knowing a code. A room that is not listed behaves exactly as before. The directory is a second topic of the same
Nostr transport (section 8); it does not touch the exchange of section 7.

Listing makes a code public: anyone who can read the directory can join a listed room, and a password room is
listed too (with `pw` true; the password still decides who gets in, section 5). This is why it is opt-in.

== 11.1 Directory topic <protocol:directory-directory-topic>

```
dirtopic = hex(SHA-256(lv_cat("atyha/1 directory", app)))
```

Events of the directory carry `["x", dirtopic]` and the same `KIND`, are signed by a key drawn for the directory
subscription (never the key of the room's own topic), and follow section 8 in everything else (skew, relays, `seen`).

== 11.2 Messages <protocol:directory-messages>

The `content` is compact UTF-8 JSON. Writers emit the fields in the order shown; readers accept any order and
ignore unknown fields. A message that does not satisfy every rule below is ignored.

#table(
  columns: (auto, auto, 1fr),
  table.header([t], [fields], [sent by]),
  [`room`], [`v`:1, `t`, `code`, `name`, `n`, `max`, `pw`], [a listed host],
  [`gone`], [`v`:1, `t`, `code`], [a listed host, when its room closes or stops being listed],
  [`ls`], [`v`:1, `t`], [whoever wants the list],
)

```
{"v":1,"t":"room","code":"HK4M7TRW","name":"Sala do Gustavo","n":1,"max":2,"pw":false}
{"v":1,"t":"gone","code":"HK4M7TRW"}
{"v":1,"t":"ls"}
```

- Every field shown is required for its type (`room` without `pw` is not a message). `v` is a JSON number whose value
  is 1 (spelled like `n` and `max` below: `1.0` counts).
- `code`: a string in canonical form (section 3: exactly 8 symbols of `A`; no dash, no lower case, no spaces).
- `name`: a string of at most 32 Unicode code points (not UTF-16 units: an emoji counts as one) with no control
  character (Unicode category Cc: U+0000 to U+001F and U+007F to U+009F). It must be made of Unicode scalar values:
  a lone surrogate (such as the JSON escape `\ud800` alone) makes the message invalid. It may be empty.
- `n`, `max`: JSON numbers whose value is an integer, whatever the spelling (`1`, `1.0` and `1e0` are the same
  number; `1.5` is not). `1 <= max <= 255`, `0 <= n <= max`.
- `pw`: the JSON boolean `true` or `false` (not a number or a string).
- `meta` is not carried: a listing is a hint, the room's own `meta` comes with the `pake` when a joiner joins.

== 11.3 Proof of work (NIP-13) <protocol:directory-proof-of-work-nip-13>

`room` and `gone` events MUST carry a proof of work, as in NIP-13: a tag `["nonce", "<counter>", "<target>"]`
(both decimal strings) and an event `id` (NIP-01) with at least `target` leading zero bits. The writer searches
`counter` from 0 upward until the `id` has the bits, then signs. A receiver counts the leading zero bits of the
`id` itself (not the `target`) and ignores the event if the count is below its minimum, for `gone` as for `room`.
`ls` carries no proof.

A host mines `pow` bits and a lister accepts from `minPow` bits. Both are integers from 1 to 40; the defaults are
18 for a host and 16 for a lister. Mining is plain SHA-256 over the serialized event, a few hundred thousand
hashes at 18 bits: an implementation SHOULD NOT mine on the thread that draws frames (a worker, a thread, or small
slices per poll).

On a relay transport a receiver MUST recompute the `id` from the event (NIP-01 serialization) and verify the BIP-340
signature, and ignore the event if either fails: the rules of 11.5 are keyed on `pubkey`, which means nothing
without the signature. An in-memory transport used for tests has no signatures and skips that check.

== 11.4 Host <protocol:directory-host>

A host lists its room by giving, when it opens (or later, before opening): `name` (default empty), `players` (the
`n`; default 1), `max` (required), `pw` (default: whether the room has a password) and `pow` (default 18). A value
outside the ranges of 11.2 and 11.3 is an error reported to the caller (never clamped or truncated). After opening,
the host can change `name`, `players` and `max` (`setListing`), which publishes a `room` at once; `pw` and `pow`
are fixed when the listing starts and a later call cannot change them (an API whose call carries them ignores them;
they are still range-checked). `pow` 0 is not a value: it is an error like any other out of range.

1. When the room is open (section 7.2, step 1), subscribe to the directory and publish a `room`; publish it again
   every 30 s, and whenever `setListing` changes something.
2. On an `ls`, publish a `room` after a random delay of 0 to 2 s, unless a `room` was published in the 10 s before
   (checked when the `ls` arrives and again when the delay ends). A `room` sent for any reason counts.
3. When the room closes, publish a `gone` (best effort) and close the directory subscription.
4. A host may stop listing a room that stays open (`unlist`): it does what step 3 does, and nothing else changes:
   the room still answers the exchange of section 7, so joining by code works as before. It stops publishing
   `room`s and stops answering `ls`. A room that is not listed is left alone by `unlist`.
5. A host may list an open room that is not listed (`list`), whether it was listed before or never was: this is
   a new listing, started as in step 1, on a *new directory subscription with a new key*, so the tombstone a
   lister keeps for the earlier `gone` (11.5, step 4) does not hide it. With no values, `list` uses those of the
   last listing, including what `setListing` changed since; with values, they are checked as above and may set
   `pw` and `pow` again. The first `room` of the new listing is published only after the `gone` of the listing before it was handed to the relays (or given up): a lister that received them the other way round would keep the old entry and ignore the new key until that entry expired. While the room is not listed, `setListing` changes the values kept for the next `list`
   and publishes nothing. Listing a room that is listed already with new values is an error (`setListing`
   changes a listing); with no values it does nothing. A lister that missed the `gone` keeps the old entry until
   it expires and ignores the new key until then (11.5, step 3.2): a listing is a hint.

== 11.5 Lister <protocol:directory-lister>

1. Subscribe to the directory with `since` of 60 s ago. Once subscribed on one relay, publish an `ls`, and again
   every 20 s while listing.
2. An entry is `{code, name, players, max, password, pow, seen, pubkey}`; `seen` is the local time (milliseconds) at
   which the last accepted `room` for the code was received. The lister's clock is the wall clock (Unix time) used
   both for `seen` and for the 60 s rule below. An entry *expires* when `now - seen >= 75 s`: it is checked
   before every operation below and every time the list is read. Time moves only forward.
   A *tombstone* is `{code, pubkey, created_at, seen}`: the `created_at` of an accepted `gone` and the local time
   at which it was received. A tombstone expires like an entry, when `now - seen >= 75 s`, checked at the same
   moments.
3. Every directory event (`room`, `gone` and `ls`) is ignored unless its `created_at` is within 60 s of the lister's
   clock (a difference of exactly 60 s is accepted, 61 s is not). A `room` is accepted only if it also satisfies 11.2
   and its `id` has at least `minPow` bits (11.3). Then, in order:
   1. If a tombstone for `code` and the event's `pubkey` exists and the event's `created_at` is not greater than
      the tombstone's (equal included), ignore the event: the room closed after it was sent (step 4).
   2. If an unexpired entry for `code` exists: when its `pubkey` differs from the event's, ignore the event
      (first seen wins); otherwise replace `name`, `players`, `max`, `password`, `pow` and `seen`.
   3. Otherwise (a new code): if the event's `pubkey` already holds 4 entries, ignore the event.
   4. Otherwise, if the list holds 256 entries, find the entry with the fewest `pow` bits (among equals, the one
      with the smallest `seen`, the oldest; among those still equal, the smallest `code` in byte order): the new entry replaces it only if its `pow` is strictly greater;
      otherwise ignore the event.
   5. Otherwise add the entry.
4. A `gone` (with its proof of work, 11.3) removes the entry for its `code` only when the event's `pubkey` is the
   entry's. Whether or not it removed anything, the lister then records a tombstone for its `code` and `pubkey`:
   if one exists already, its `created_at` becomes the larger of the two and its `seen` becomes now; otherwise, if
   256 tombstones are held, the one with the smallest `seen` goes first (among equals, the smallest `code`, then
   the smallest `pubkey`, in byte order), and the new one is added.

   Relays answer the subscription of step 1 by replaying their stored events *newest first* (NIP-01), so a
   lister that subscribes just after a room closed gets its `gone` before the older `room`s it ends. Without a
   tombstone that `gone` finds no entry, and the older `room`s then create one that lives up to 75 s for a room
   that no longer exists. The tombstone lives as long as an entry would, which, when the clocks agree, outlasts every
   older `room` the 60 s rule still lets in. `created_at` has a resolution of 1 s, and a `room` sent in the same second as its `gone` is
   ignored on purpose: a host sends `gone` last and then stops publishing with that key (11.4, step 3; the key is
   drawn for one directory subscription), so every `room` of that key is older than its `gone`, even when their
   seconds are equal. A `room` of a later second is accepted as usual.
5. The list is read sorted by `code`, ascending (byte order).
6. A listing is a hint: the room may be gone or full. The lister joins through the normal exchange, and a failure
   (`no_room`, `rejected`) is expected.

== 11.6 Limits <protocol:directory-limits>

A directory on public relays cannot stop spam, only make it cost. Proof of work prices each fake entry; the
per-`pubkey` limit, the size cap with eviction by work, and the 75 s lifetime bound what one source can hold.
Tombstones are capped at 256 for the same reason; a `gone` costs the same proof of work as a `room`, and a flood
of them that pushes out a real tombstone only brings back the ghost listing it was there to stop. A
first-seen `pubkey` can be raced by someone who copies a fresh listing, and then controls the `name` and `n` shown
for that code; the join, which section 5 authenticates, is unaffected.
