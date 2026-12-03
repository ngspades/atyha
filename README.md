<p align="center"><img src="docs/banner.png" alt="NEXGEN SPADES Atyha"></p>

# Atyha

Join a friend's match by a short room code, `HK4M-7TRW`, over WebRTC. The two sides find each other through
**public Nostr relays**: no server of your own. An optional **password** protects the room with a PAKE (CPace),
so the relays and anyone watching them learn nothing that lets them join a password room or tamper with the
connection.

_Atyha_ is Guarani: _aty_, a gathering, and _-ha_, the place: **the meeting place**.

**Documentation: [ngspades.github.io/atyha](https://ngspades.github.io/atyha/)**
([PDF](https://ngspades.github.io/atyha/pdf/atyha.pdf)) · **npm: [`atyha`](https://www.npmjs.com/package/atyha)**
(`npm i atyha`; in a page, `https://unpkg.com/atyha/dist/atyha.global.js` defines the global `Atyha`)

| Folder | What |
| --- | --- |
| [`spec/`](spec/atyha-v1.md) | The protocol, version 1 |
| [`vectors/`](vectors/atyha-v1.json) | Test vectors every implementation reproduces |
| [`ts/`](ts/) | TypeScript, browsers and Node: the reference |
| [`c/`](c/) | C, poll driven, native and Emscripten |
| [`go/`](go/) | Go, with pion/webrtc |
| [`csharp/`](csharp/) | C#, pure managed, and a Unity package |
| [`gdscript/`](gdscript/) | Godot 4 in pure GDScript: no native code, every export platform (web included), RPCs by room code |
| [`godot/`](godot/) | Godot 4: a GDExtension and GDScript helpers |
| [`docs/`](docs/) | The documentation site (Typst) |
| [`skills/`](skills/atyha/SKILL.md) | An agent skill: coding agents add Atyha to a game |

Every implementation has been run against the others over the real public relays, with and without a password.
It was written for [Nexgen Spades](https://github.com/ngspades), whose players host matches on their own machines
and invite friends by code.

## For AI coding agents

[`skills/atyha`](skills/atyha/SKILL.md) is an agent skill that teaches a coding agent to add Atyha multiplayer to a
game in any of the supported platforms: which package to use, the lobby flow, what to send (netcode), the pitfalls,
and a tested drop-in network module for JavaScript games ([`atyha-net.js`](skills/atyha/templates/atyha-net.js)).

Claude Code:

```
/plugin marketplace add ngspades/atyha
/plugin install atyha@atyha
```

Other agents: `npx skills add ngspades/atyha`, or copy `skills/atyha/` into the agent's skills folder (for
example `.claude/skills/` or `.agents/skills/` of the game's repository). Then ask for multiplayer as usual
("add online co-op with room codes to this game").

Licence: MIT.
