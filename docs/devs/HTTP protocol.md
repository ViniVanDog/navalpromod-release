# HTTP protocol

The game server has one TCP listener: plain HTTP/1.1 with JSON bodies, on the
server port (default 27960). The battle is RakNet over UDP on the **same port
number**. Code: `src/server/lobby/web.cpp`, `auth.cpp`, `service.cpp`.

All bodies are UTF-8 JSON, at most 64 KiB, nested at most 32 arrays or
objects deep (a deeper body is refused before it is parsed). Every JSON
reply has `ok`. A
refusal adds `error` (text for the player) and `code` (for the client):

| HTTP | `code` | Meaning |
| --- | --- | --- |
| 400 | `error` | the request was understood but not allowed (wrong phase, bad hull, …) |
| 401 | `session` | no session or an expired one: join again |
| 403 | `name`, `flag`, `request`, `protocol`, `build`, `password`, `banned`, `steam`, `full`, `address`, `slow` | join refused (`address`: that IP already has `players_per_ip` players; more only with verified Steam accounts; `build`: the client's game build differs from the server's) |
| 429 | `slow` | rate limit (per address, or per session for `equipment`, `fit`, `perks`, `watch`, `seat`, `unseat`) |
| 500 | `error` | server bug (logged) |

A refusal a player can meet also carries `errorId` (and `errorArgs`, a
list of strings, when the text has values in it): the client shows its own
text `server.<errorId>` in the player's language, with `{0}`, `{1}`… filled
from `errorArgs`, and `error` when it doesn't know the id. The ids are the
`client_text("…")` calls in `lobby/`; the client's tests check that each
has its text in `src/client/loader/lang/`. A left-off item
(`loadout.leftOff`, below) has `reasonId` and `reasonArgs` the same way, and so does a failed round in `state` (`error` with `errorId` and `errorArgs`).

The protocol number is `kProtocol = 5` (`lobby/auth.h`; 1 before rulesets
and game-build checks, 2 before per-server keys, below, 3 up to 0.1.1, 4 in
0.1.2, 5 from 0.1.3 on, whose helm messages report where the guns point). A client with another number is refused at join with
`code: protocol`; the browser greys out servers whose `/promod/info` reports
another number.

**Game build.** `gameBuild` is the SHA-256 of the pristine
`Assembly-CSharp.dll` of the Naval Action build the data comes from: on the
server, the one `gamedata.pak` (or `gamedata/BUILD`) was made from; in the
client, the copy's `Assembly-CSharp.pristine.dll`. When both sides know
theirs and they differ, the join is refused with `code: build` and the
browser greys the server out. Either side unknown (`""`): no check.

## `GET /promod/info`

Public, no session. The browser's ping and the master's reachability check.

```json
{"protocol": 5, "version": "0.1.3", "name": "My Promod server", "motd": "",
 "region": "BR", "port": 27960, "players": 3, "maxPlayers": 16, "seated": [2, 1],
 "password": false, "verifiedSteam": false, "minPerTeam": 5, "teamSize": 5,
 "roundMinutes": 15.0, "readyUp": true,
 "ruleset": {"id": "match", "label": "Match 5v5", "hash": "<sha256>",
             "modified": false, "changed": []},
 "gameBuild": "<sha256>",
 "sailingModel": "nostalgia", "phase": "draft", "map": "…", "mapId": "…",
 "mode": "frigates", "modeLabel": "…",
 "arenaPack": "<sha256>", "arenaPackBytes": 28412}
```

- `ruleset`: the ruleset the server runs (`[server] ruleset`; see
  [Architecture](Architecture.md#rulesets)). `hash` covers its
  `ruleset.json` and every rule file it uses. `modified` is false only when
  the hash is the one `rulesets/official.json` records for that id.
  `changed` lists what differs from that record, at most 16 entries, such
  as `battle.cannonFlightScale 1.5→1.0` or `file class_rules.json`; it is
  empty for a ruleset that isn't in the record (a host's own). The server's
  word is only a hint: the master decides `official` (see
  [Master server protocol](Master%20server%20protocol.md)).
- `minPerTeam`, `roundMinutes`, `readyUp`, `sailingModel`: the ruleset's
  format and sailing model, for the browser.
- `teamSize`: ships per team in this round's set (from 0.1.2; 5 without it).
- `tlsPort`: only when the host set `tls_port`: the same lobby over TLS on
  that TCP port. The client learns it from a plain answer, tries
  `https://host:tlsPort` for every later request (plain HTTP again only
  while it has never answered), and pins the certificate's
  SubjectPublicKeyInfo SHA-256 on first use (`src/client/loader/Tls.cs`;
  the signed release can give official servers' and the master's pins
  instead, see `src/tools/sign_release.py`). The per-server client key
  still comes from the plain address, so the switch keeps the player's
  identity.
- `demoKey`: the short form of the key the server signs demos with
  ([Demos as evidence](../hosts/Demos%20as%20evidence.md)): the first 16 hex digits
  of the SHA-256 of its modulus, in fours. Absent when it can't sign.
- `updateAvailable`: only when the server's master announced a newer Promod
  release than the server runs (and `[update] auto` is not `off`); the
  browser marks the server "outdated".

## `POST /promod/join`

```json
{"protocol": 5, "name": "Nickname", "flag": 0, "key": "<16-64 chars [A-Za-z0-9_-]>",
 "gameBuild": "<sha256>", "password": "", "steamId": "7656…", "steamTicket": "<hex>",
 "profile": {"perShip": true,
             "fittings": {"<preset>": {"wood": "<build>", "cannons": […], "modules": […], "books": […], "perks": […]}},
             "sets": {"<battle set>": {"perks": [<perk id>, …], "books": [<book id>, …]}}}}
```

- `protocol`: 5 from 0.1.3 on. Any other gets `code: protocol`
  (`errorId: other_protocol`), so 0.1.2 and 0.1.3 don't play together.
- `gameBuild`: optional; the client's game build (above).
- `battleSizes`: `true` from 0.1.2 on: this client shows teams of any size,
  the same ship twice and free pick. Without it, a server whose ruleset uses
  any of them answers `code: protocol` (`errorId: battle_size_update`).
- `name`: 1–24 characters after cleaning; a name already on the server gets `#2`, `#3`, ….
- `flag`: 0 is the team's flag; otherwise `nation*1000 + flagId`, at most 99 999
  (the game's own `FlagsData`).
- `key`: from protocol 3, a key derived for this server, never the client's
  own key. The client keeps its raw key in `NAPromod/profile.json` (a new
  profile makes it from the PC, so deleting the profile gives the same key
  back; a key already saved is kept) and sends, for each server,

  ```
  key = lowercase hex of HMAC-SHA256(key     = UTF-8 bytes of the raw key,
                                     message = "NAPromod server key 1\n"
                                               + lowercase(host as dialled)
                                               + ":" + port)
  ```

  (64 hex characters; `host` exactly as the player or the browser dialled
  it, lowercased, `port` in decimal). So a server sees only its own key and
  cannot use it elsewhere. Without Steam it is the identity:
  account `key:` + SHA-256 hex of the key sent. **Careers recorded under a
  protocol 2 client's raw key do not carry over**: the derived key is a new
  account on every server. A server reached under another name (an IP
  instead of a domain, a tunnel) is also another account.
- `steamId`, `steamTicket`: optional. On a server with `verify_steam = on`
  both are required and checked with Valve (`steam_bridge/`); the account is
  then `steam:<id>`. The ticket must have the layout of
  `GetAuthSessionTicket` (its exact length) and carry `steamId` in it;
  other tickets are refused with `code: steam` before Valve is asked. A
  ticket is accepted once: the replay key is its GC token and SteamID (the
  hash of the whole ticket when it has no GC section), so changing its
  bytes does not make it new.
- The password travels in the clear, as in Quake/CoD4. Compared in constant
  time.
- `profile`: optional. The player's saved loadouts, kept in the client's
  `NAPromod/profile.json` (not on servers). With `perShip: true`, `fittings`
  holds a whole loadout per hull (at most 200): the `wood` by its name,
  `cannons`, `modules` and `books` by slot (0 empty) and officer `perks`. On
  each hull the server keeps what its slots and rules take, dropping the last
  perks that don't fit the class's points or slots, and the later of two
  items that can't be fitted together. Where the rules fix perks at one
  `level`, a perk of a levelled group counts as that level. The server holds
  it for the session only and checks it when it uses it; entries of the wrong
  shape are dropped, a fitting it cannot use sails with the default.
  `sets` is for servers older than `perShip`, and ignored with it: books and
  perks per battle set (`line`, `frigates`, `coastal`; at most 16 sets),
  whatever the hull. Without `perShip` (an older client) the server does the
  same. Before 0.2 clients sent `perks` per ship class and books inside each
  fitting: the first perk list and the first fitting with books are taken,
  for every set.
- A second join of the same account replaces its older session. It does
  not count against `maxPlayers` or the per-address limit of its own
  session, from whatever address it comes; every other session counts.

Reply:

```json
{"ok": true, "token": "<session>", "name": "Nickname", "flag": 0,
 "account": "key:…", "protocol": 5, "arenaPack": "<sha256>", "info": { …/promod/info… }}
```

## `POST /promod/call`

Header `X-Promod-Session: <token>`. Body `{"action": "<name>", …}`; no action
means `state`. The client polls `state` every 0.75–2 s; a session silent for
60 s is dropped. Every reply except the equipment ones is the lobby state
(below).

| Action | Fields | When |
| --- | --- | --- |
| `state` | | any time |
| `seat` | `team` 0/1 | join a team: at most 5, and never more than one ahead of the other; refused while a round loads or runs |
| `unseat` | | become a spectator; refused to this round's drafted captains while it loads or runs |
| `ban`, `pick`, `claim` | `hull` (preset) | draft, on your team's turn |
| `ready` | `ready` false to take it back (optional) | waiting, with a ready-up ruleset: ready for the draft. Loadout: done fitting; the loadout ends early when all are ready |
| `equipment` | `preset` | fittings, cannon modes, perks for a hull |
| `fit` | `preset`, any of `values {modules, books}`, `cannonMode`, `wood` | before the battle; locked once you enter |
| `perks` | `preset`, `perks` | officer perks for a hull |
| `resume` | | re-enter the running battle (your ship or spectating) |
| `watch` | `slot` (optional) | spectate the running battle; a drafted captain only their own team's ships |
| `take` | `slot` | take over a living bot's ship of your own team, once your own ship is lost; or, with no ship this round (joined after it began), a living bot's ship of either team, with your own fitting of that hull, as long as the teams' players stay within one of each other; shares `watch`'s pace |
| `left` | | the client left the battle scene |
| `concede` | `vote` true/false | your team's captains vote to strike |
| `vote` | `set`, or `map` (id), as in the state's `vote.choices` | after a round, while the state has a `vote`: your vote, or your new one; seated captains only |

Any call may carry the seal of the demo the client is making, which the lobby
passes to the others ([Demos as evidence](../hosts/Demos%20as%20evidence.md)):

```json
{"demo": {"generation": "<the round's>", "id": "<16 hex, which file>", "from": 9, "n": 12,
          "seal": "<64 hex>", "blocks": ["<64 hex>", "<64 hex>", "<64 hex>"]}}
```

`n` is the number of blocks the seal covers, `blocks` the SHA-256 of each one
after `from`, a number told and answered before (at most 512 in a call). With
`from` 0 there is also `start`, the seal before any block, whose first 16 digits
are the `id`. A seal is the SHA-256 of the last seal and the block's own SHA-256,
both as hex text, so the server sees whether it continues what it was told of
that file and takes it only then. `"last": true` says that the file is whole: no
more of it is taken.

The signed text of the answer (`demoSeals`) also holds `rules` (`id`, `label`,
`hash`, `values`, the `set` being played and the scaled `items`) and `ship`, the
caller's own: its `slot` and its `line` as the battle server got it.

`luck` settles where the round's shots fall in their spread before the first is
fired: `{"commit": "<64 hex>"}`, and once the round is over also `"secret"`,
which was drawn for it when it began. `commit` is the SHA-256 of `NAPromod luck 1`, a
line feed, `battle`, a line feed and the secret. `luckBefore` is the same of the
round before, once it was played to its end: `battle`, `commit` and `secret`,
for who left it early. How a ball is drawn from the secret is in
`native/common/shot_luck.h`. A server without `luck` is an older one.

Only who sailed or watched this round is heard, until the next one begins. A
file is closed once its captain tells of another, and no new file is taken once
the battle is over. A seal that is not taken gets no answer. Otherwise the next
state reply has `demoSeals`:

```json
{"text": "<JSON>", "signature": "<base64>", "key": "<base64>"}
```

`text` holds `battle`, `server`, `map`, `date`, `at` (ms since the battle began)
and `seals`, everyone's latest, the caller's own first:

```json
{"name": "Ana", "who": 1, "id": "…", "n": 12, "seal": "…", "at": 61200, "file": 1,
 "marks": [[1, 5100], [4, 21000], [12, 61200]], "last": true}
```

`who` numbers the round's captains, since a name can change hands; `file` says
how manieth demo of theirs this is, and from the second on `since` when the one
before was last told of. `marks`, only in one's own, are all the `n` told and when. The
server's own demo has `"server": true` in place of `name`. The signature is
RSA (PKCS#1 v1.5, SHA-256, exponent 65537) of `NAPromod demo seals 1`, a line
feed and `text`; `key` is the modulus. Both are empty when the server can't sign.
The client sends a seal about every 15 s and the last one when the battle is left,
keeps each answer in its demo and puts the last at the file's end
(`src/client/loader/DemoProof.cs`).

After a round's results come two votes, first on the next set, then on one of its
maps. While one runs, the state has `vote: {on, choices, voted, voters, canVote}`:
`on` is `set` (choices: `{set, setLabel, rates, votes, yours}`) or `map` (up to twelve:
`{set, setLabel, map, name, why, votes, yours}`). The most votes win and a tie goes to
the one listed first; with no votes the rotation decides. `phaseSecondsLeft` is the
time left to vote. `why` is `favourite`, `random` or empty: the server keeps, per set
and arena, the votes and the votes cast when it was offered. A set or a map that is
the only one is not voted on.

The equipment replies (`equipment`, `fit`, `perks`) carry `equipment`,
`equipmentPreset`, `equipmentLocked`, `perks` and `loadout: {set,
setLabel, leftOff: [{kind, id, name, reason, reasonId, reasonArgs}], perShip}`: what of the
player's loadout (`kind`: `modules`, `books`, `perks`) this hull leaves off,
and why; `perShip: true` when the server uses the hull's own loadout.
`equipment.wood` is the hull's build and `equipment.woodBuilds` every build:
name to `[frame, planking]` ids. A server without them has no woods. A ship
nobody chose a wood for sails `broadside`; an unknown name in `fit` is
refused.

The client keeps what the player changed: it compares the reply to a `fit` or
`perks` with the equipment reply before it and takes the slots that differ,
only from a server whose `ruleset.modified` is false. So what a server leaves
off is never lost. After `fit` and `perks` the reply also carries `saved:
{preset, fitting, shipClass, set, perks, books}`, which clients older than
`perShip` store instead. In its own copy, for the session, the server does the
same: a slot left as shown keeps an item its rules hide there.
Each of `equipment.slots` has `kind`, `index`, `nativeSlot`, `choices`, a
Portuguese `label` for older clients and, on a cannon slot, its `deck`
(`DECK_1`…, `DECK_FRONT`, `DECK_2_BACK`, `DECK_CENTRAL`): the client names
the slot from these.

Lobby state, main fields:

- `phase`: `waiting`, `draft-bans`, `draft-picks`, `loadout`, `loading`, `active`, `intermission`;
  `phaseSecondsLeft`.
- `minPerTeam`, `readyUp`; `lobbyReady`: while `waiting` under a ready-up
  ruleset, `{ready, count, needed, teamsFull}` (this player ready, how many
  seated captains are, how many must be, and whether both teams have
  `minPerTeam`), plus `secondsLeft` once teams are full and at least half
  are ready (`null` otherwise); `null` outside. The draft starts once teams
  are full and `count == needed`, or when `secondsLeft` runs out
  (`[server] ready_up_timeout`, 120 s by default). A player's seat change
  clears their own ready only.
- `map`, `mapId`, `mode`, `modeLabel`, `brRule`, `rates`, `teamNations`,
  `teams[{team, nation, br, aliveBR, maxBR, seated, humans, alive, canSeat}]`.
  Teams sail under no nation: `teamNations` is `[0, 0]` and each `nation`
  is 0 (the game's Neutral), whatever the map.
- `seat`, `ownSlot`, `watching`, `inBattle`, `name`, `flag`, `xp`, `career`.
- `sitsOut` (0.1.2): `true` for a seated player this round has no ship for (the
  last set had bigger teams); absent otherwise. They see the draft as a
  spectator does, and `ban`, `pick`, `claim` and `ready` are refused.
- `draft`: the draft as this player may see it (`null` outside the draft).
  With hidden bans (`format.hiddenBans`), while they run, `teams[t].nomination` is shown to team
  `t` only (spectators see none); once both teams have nominated, to all.
  Two different nominations that together leave no legal draft keep one,
  drawn at random. `teams[t].woods`: each claimed hull's wood, for everyone.
  `teams[t].captains` and `teams[t].pickWoods` (0.1.2) list who sails each
  entry of `picks` and their wood, in the same order, null for nobody yet: a
  team may bring a ship twice, which `claims` and `woods` (by ship) can't
  show. `teamSize`, `copiesPerShip` and `pickMode` (`draft` or `free`) say
  how this round drafts; in free pick `youPick` is true until the player has
  a ship, and `pick` again changes it.
- `teamSize`: ships per team this round.
- `slots`: the battle's rows (ship, captain, wood, alive, damage) once it runs.
  `commander` on a bot's row: the sunk captain who steers it now.
- `careers` (0.1.2): only when the call has a `careers` field; names the
  `career`s of the `slots`. A client sends back the last one it was given (an
  empty text at first), and while it still holds the current ones the rows
  come without `career`. They are most of a big battle's state and change
  about once a round. A call without the field gets them every time.
- `secondsLeft`, `lastExtension`, `sinkCount`, `timerRule`, `engageLeft`.
- `roundResult`: the last round's scoreboard during the intermission, with
  the wood each ship sailed.
- `battle`: present while this player should be in the battle (below).
- `error`: a round that failed to start.
- `itemScales`: only when the server's ruleset tunes items for this round's
  set: `{"<item id>": {"<EFFECT>" or "*": factor}}`. The battle server
  applies them (the roster's `#item` lines); the client puts them into the
  game's item templates so its ship screens show the same numbers, and puts
  the game's own back when the reply has none or it leaves.

### Entering the battle

When `battle` is present the client enters it:

```json
{"host": "203.0.113.5", "port": 27960, "instanceId": "…", "campaignId": "<round secret>",
 "scene": "level1SUN_OWI_Solo", "name": "Nickname", "generation": "<round id>",
 "terrainCentre": [x, z], "seq": 3, "joinToken": "<32 hex>"}
```

- `host` is a literal IPv4: the server's `public_ip`, else the address the
  client joined with when that was an IPv4, else the server's local address.
- `campaignId` is a secret of the round that the battle server checks; a
  new round has a new one, so a client of an older round cannot connect.
- `joinToken` is the captain's own seat's token (null for a spectator). The
  client joins the battle as `<name>` U+001F `<token>`; the roster lists each
  seat's token and requires it (`#token`, `#require-token`), so a captain's
  seat can't be taken by someone else from the same address. A captain who
  joins the lobby again gets the same token for the round.
- `seq` grows at each hand-off. The client enters only a `seq` it has not
  entered, so a battle it left is not re-entered by the next poll.
- Before entering, the client makes sure it holds the arena pack `arenaPack`
  (below).

## `POST /promod/leave`

Header `X-Promod-Session`. Ends the session. Always `{"ok": true}`.

## `GET /promod/content/<sha256>`

The arena pack zip, only under its own sha256 (from `info.arenaPack`); any
other name is 404. `Cache-Control: immutable`. The client keeps it in
`NAPromod/cache/<sha256>.zip` and checks the hash. Format: [Arena packs](Arena%20packs.md).

## `POST /promod/land`

Header `X-Promod-Session`. Sends arena land from the player's own game to a
server that lacks it ([Arena packs](Arena%20packs.md)). The join reply lists
what is missing as `landWanted` (piece numbers); without the field nothing is.

```json
{"pieces": [{"id": 3, "heights": "<base64, one byte a pixel, rows from the north>"}]}
```

Reply: `{"ok": true, "taken": 1, "landWanted": [4, 5]}`. A piece whose size
or hash is not the pack's is not taken. A request holds 64 KB, about 40,000
heights; the client sends one request at a time and no piece twice.

## Limits

Each IP address (an IPv6 /64 counts as one address) has a request rate limit, a cap on requests in flight and a
join rate limit; over them the server answers 429 `slow`. Repeated failed
joins (password, ban, Steam) lock that address out of joins for a while.

Each session also has its own pace: `equipment`, `fit` and `perks`
together a burst of 10 then 2 a second; `watch` and `take` together a burst of 3 then 1 a
second; `seat` and `unseat` a burst of 3 then one every 5 s. Over it the
server answers 429 `slow`.

The server does not read `X-Forwarded-For`: behind a proxy or a tunnel every
player has the proxy's address (see Hosting a server).

The client trusts no server either. What it reads of an answer must be of
the kind this page gives (`LobbyShape.cs` and `ServerInfo.cs` in
`src/client/loader/`): a part that isn't is left out, text is cut at 300
characters (200 in `/promod/info`) and a list at 256 items. It waits for a
whole JSON answer, however slowly it comes, 12 seconds past the call's own
time limit (8 seconds, 30 for a join), and for an arena pack 15 minutes. A
new field the screens read needs its place in `LobbyShape.cs`:
`ShapeTests.cs` in `src/client/tests/` fails while it is missing.
