#import "../template.typ": *

Atyha sends its messages through relays nobody in the room controls, so it is
built on the assumption that every relay, and anyone subscribed to it, reads
and may rewrite every message. This page says what that lets them do.

= Who can see what <security:see>

#table(
  columns: (auto, 1fr),
  table.header([Party], [What it learns]),
  [A relay, or anyone subscribed to the kind],
  [That a room with a given topic exists, when, and the public keys (fresh for
   every room and every attempt) and network addresses of the WebSocket
   connections. The topic is a hash of the application id and the code: anyone
   who knows the application id can hash every code and so learn *which codes
   are in use*. Nothing of the SDP, the ICE servers or the application's `meta`:
   they are sealed.],
  [Someone who knows the code of a room *without* a password],
  [Everything a joiner learns: they can join. A room without a password is
   open to whoever has its code, by design.],
  [Someone who knows the code of a room *with* a password],
  [One password guess per attempt, checked by the host (below). No way to test
   guesses offline.],
  [The host, about a joiner], [Its `meta`, then its address once ICE connects.],
  [The joiner, about the host], [The host's `meta` and ICE servers (TURN
   credentials included) once its code and password are right; the host's
   address once ICE connects.],
)

= What the PAKE gives <security:pake>

Every room runs CPace (draft-irtf-cfrg-cpace-21, ristretto255 and SHA-512),
with the code and the password as the secret, even when the password is empty:

- *No offline guessing.* Nothing a relay sees lets it test a password: CPace
  is designed so that each run of the protocol tests one guess, and only by
  taking part in it. A password like `123` is therefore much stronger here
  than as a hash someone could steal.
- *No tampering.* The offer and the answer are sealed with keys only the two
  ends hold. WebRTC's DTLS fingerprints are inside the SDP, so a relay cannot
  swap in its own and sit in the middle of the connection.
- *No replay across rooms.* The session id is fresh for every attempt and
  bound into the keys; the application id is part of the CPace context.

= Guessing a password <security:guessing>

A host answers at most *20 hellos a minute* per room (configurable) and
ignores the rest. A person typing the right password never meets the limit; a
script trying a list gets 20 guesses a minute, about an hour for the thousand
most common passwords. A password keeps strangers out of a game; it is not
meant for secrets.

The same limit means that someone who floods a room with hellos can keep
others from joining it until they stop. A host that sees it can draw a new
code.

= Codes <security:codes>

Codes are 8 symbols of a 25 symbol alphabet with no look-alikes (no `I L O Q
0 1 G S 2 6 8`): 25#super[8] ≈ 1.5 × 10#super[11] codes, drawn from the
system's secure generator. Guessing an open room's code is not practical;
learning it from the relays is (see above), which is why a room that matters
has a password.

= The directory <security:directory>

A room is listed only when its host asks for it (#xref("protocol", anchor: "11-directory")[section 11]). Listing
publishes the code, the name, the player count and whether there is a password, to everyone who reads the
application's directory: a listed room is open to anyone who can pass its password check, and a room without a
password to anyone. The directory is not a place for rooms that should stay private.
Unlisting a room does not make its code secret again: whoever saw it can still join while the room is open.

*Use a random application id.* The directory of an application is read and written by every program that uses the same
`app` string, so an id like `chess` or `my-game` shares your lobby with strangers and their spam. Generate a long random
id once (a UUID without dashes, or your game's name and 16 random hex digits) and keep it in your program. It is not a
secret; it only has to be yours alone.

The directory is public and anyone can publish to it, so it can be filled with fake rooms. Atyha makes that cost
work instead of pretending to prevent it:

- Each `room` and `gone` carries a *proof of work* (NIP-13). A host mines 18 bits by default (a second or two on a
  phone, in small slices so a game keeps drawing); a lister ignores anything under 16 bits, or under the minimum it
  chose.
- Entries expire 75 s after the last announcement, so a fake room vanishes unless it keeps paying.
- A lister keeps at most 256 entries and at most 4 per public key. When the list is full, a new entry replaces the
  weakest only if it carries more proof of work.
- A lister remembers each `gone` for 75 s (at most 256 of them) and ignores any `room` of that code and key that is
  not newer: relays replay stored events newest first, so a room's `gone` can arrive before its older `room`s, which
  would otherwise bring the closed room back for up to 75 s.
- The first key to list a code owns the entry: only that key can update or remove it. Someone who copies a fresh
  listing quickly can still win that race and show a different name or count for the code; the join, which the PAKE
  authenticates, is not affected.
- Receivers check the event id and the Schnorr signature, so the key means something.

A listing is a hint: the room may be full or gone by the time someone joins, and a failed join (`no_room`,
`rejected`) is normal.

= Relays <security:relays>

A relay can refuse to carry a room, delay its messages or drop them: that
stops a join, nothing more. Atyha uses several relays at once, so a single one
going down or misbehaving is not noticed. The default list is in
#xref("protocol", anchor: "8-nostr-transport")[the protocol], and applications
can give their own, including a relay of their own.
