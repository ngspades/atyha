#import "../template.typ": *

This repository ships an *agent skill* for AI coding agents: a short,
checked-in instruction set that teaches an agent how to add Atyha
multiplayer to a game — which package to install, how the lobby flow goes,
what to send over the connection (netcode), and the pitfalls that bite
every implementation the first time. The skill is #repo("skills/atyha/SKILL.md")
in this repository (MIT, like everything here), with one reference file per
platform and a tested drop-in network module for JavaScript games. It
triggers on requests like "add multiplayer", "online co-op", "play with a
friend", "invite codes" or "room codes" — and it is also honest about when
Atyha is the wrong tool (below).

= Install it <agents:install>

In Claude Code, from this repository as a plugin marketplace:

```
/plugin marketplace add ngspades/atyha
/plugin install atyha@atyha
```

(the marketplace declaration is #repo(".claude-plugin/marketplace.json")
in this repository).

With other agents, through the skills CLI:

```
npx skills add ngspades/atyha
```

or by hand: copy #repo("skills/atyha/")[`skills/atyha/`] into the game's
repository at the folder your agent reads skills from — for example
`.claude/skills/` or `.agents/skills/`. That is the whole installation;
the skill carries its references and template with it, so it still works
copied into a game whose checkout has no Atyha clone.

= What it teaches <agents:what-it-teaches>

The skill starts by looking at the project (a `package.json`, a
`project.godot`, a `go.mod`, a `Cargo.toml`...) and reading the one reference that applies,
then the netcode reference, before writing a line:

#table(
  columns: (auto, auto, auto),
  table.header([The game is in], [The agent reads], [It installs]),
  [a browser (any JS/TS engine), Electron, Node], [#repo("skills/atyha/references/javascript.md")], [`npm i atyha`],
  [Unity (C\#) or another .NET program], [#repo("skills/atyha/references/unity-csharp.md")], [`com.ngspades.atyha` by git URL],
  [Godot 4], [#repo("skills/atyha/references/godot.md")], [`godot/addons/atyha` + the WebRTC plugin],
  [C or C++ (own engine, SDL, raylib, Emscripten)], [#repo("skills/atyha/references/c.md")], [CMake, `atyha/c`],
  [Go], [#repo("skills/atyha/references/go.md")], [`go get github.com/ngspades/atyha/go`],
  [Rust], [#repo("skills/atyha/references/rust.md")], [Cargo Git dependency with `rtc`],
  [any platform: choosing what to send], [#repo("skills/atyha/references/netcode.md")], [—],
)

From there it integrates in a fixed order: install the package and set a
random *app id* constant; build the lobby UI (a Host button showing the
code big and copyable, a code field and Join button, an optional password,
a status line, every join error mapped to a plain sentence); put one
network module between the game and Atyha (host, join, send, join/leave
callbacks, close); give every message a type and choose reliable or
unreliable per type, with a protocol version in the joiner's meta so old
builds are refused with "update the game" instead of desyncing; then wire
the game loop (fixed send rate, interpolation, removing departed players,
the host closing the room when the match ends) and test with two instances
on one machine, then across two networks.

The concepts it enforces are the ones that decide whether rooms work
across builds: a long random app id, generated once and never changed
(short or guessed ids collide with strangers' rooms); the star topology
(joiners reach the host only, and the host relays if they need each other);
the two channels (`reliable` for what must arrive once, `unreliable` for
state that is stale a moment later); the optional CPace password; the
opt-in directory; and TURN servers for strict NATs. The same error names
everywhere (`bad_code`, `no_room`, `wrong_password`, `rejected`,
`no_answer`...) come with the sentences to show the player.

For JavaScript games the skill starts from
#repo("skills/atyha/templates/atyha-net.js") — a tested, engine-agnostic
module (host and join, relaying through the host, a player roster,
messages to everyone or to one player, leave detection) to copy into the
game rather than rewrite. Each platform's page here is the same material
written for a human reader: #xref("typescript")[TypeScript],
#xref("c")[C], #xref("go")[Go], #xref("rust")[Rust], #xref("csharp")[C\# / Unity] and
#xref("godot")[Godot]; #xref("start")[Getting started] shows the same host
and join in each.

= What it will warn about <agents:warnings>

The skill carries the failure modes of real integrations, and makes the
agent check for them instead of discovering them in play:

- Do not trust joiners: they run their own code, so the host validates what
  they send and decides scores, hits and anything that matters.
- The unreliable channel delivers out of order: state messages need a
  sequence number or timestamp, and older ones are dropped.
- "Disconnected" is often a hiccup: wait for "failed"/"closed" before
  treating a player as gone; browsers also throttle hidden tabs, which
  slows a host running in a background tab.
- Unity's WebRTC does not run on WebGL builds (the reference uses the
  browser's own WebRTC there); strict NATs need a TURN server after the
  handshake succeeds.

And it says when *not* to use Atyha: a game that must keep running when
the host leaves, an MMO or a room of dozens, a competitive game that needs
a trusted server against cheating, or matchmaking with strangers at scale
(the directory lists open rooms, but there is no ranking or skill
matching). For a co-op or versus game for friends, a party game, a jam or
prototype — small real-time, turn-based, or anything where "send your
friend a code" is the whole lobby — it is the right tool, and the agent
will say so.

= Then ask as usual <agents:ask>

With the skill installed the request is the ordinary one:

```
add online co-op with room codes to this game
add a versus mode where a friend joins by code
let players invite a friend with a room code and an optional password
```

The agent reads the project's platform, picks the reference above, and
lands the lobby, the network module and the message sync — tested against
the vectors and the other implementations, which is how every shipped
Atyha library was checked.
