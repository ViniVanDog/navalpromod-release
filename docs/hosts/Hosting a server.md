# Hosting a Promod server

This guide is for anyone who wants to run a Promod server for their friends,
their community or the public server list. You don't need to be a developer.
If you can open a terminal, copy a command and edit a text file, you can host.

A server is one folder with one program. It runs the lobby (draft, loadout,
careers, bans) and starts the battle server itself. You don't need the game,
a compiler or Python on the server.

## Before you start

You need:

- **A Linux machine that stays on while people play.** A small VPS (a rented
  server in a data centre) is the easiest. A home PC, mini PC or old laptop
  running Linux works too. Any 64-bit Linux from the last few years will do
  (glibc 2.31 or newer: Debian 11, Ubuntu 20.04, RHEL 9 and later), on a
  normal PC processor (x86-64) or on Arm (Oracle's Ampere machines, a
  Raspberry Pi 4 or 5 with a 64-bit OS).
- **1 CPU core and 1 GB of RAM.** That runs one server with room to spare
  (measurements at the end of this page). Disk: under 100 MB.
- **A public IPv4 address.** The game's battle connection only accepts
  IPv4, so players must be able to reach your machine on an IPv4 address.
  A VPS always has one. At home, your router has one unless your internet
  provider shares one address between many customers (CGNAT; common on
  mobile and some fibre plans). Behind CGNAT you can't host from home: use
  a VPS.
- **One port, open for both TCP and UDP.** The default is **27960**. TCP
  carries the lobby, UDP carries the battle. If either is blocked, players
  either can't see the lobby or get stuck loading the battle.

To play with friends on your home network, or over Hamachi, Radmin VPN and
the like, you don't need this guide: the game's **Offline / LAN** tab starts
a server for you, with every setting below on the page.

A Windows build exists (`promod-server-<version>-win-x64.zip`, run
`promod-server.exe` in its `server` folder, nothing to install), but it has
not yet been tried on a real Windows host. This guide covers Linux.

## 1. Download the server

Get the archive for your machine from the project's Releases page:

| Your machine | Archive |
| --- | --- |
| Normal PC or most VPS (x86-64) | `promod-server-<version>-linux-x64.tar.gz` |
| Arm (Oracle Ampere, Raspberry Pi 4/5) | `promod-server-<version>-linux-arm64.tar.gz` |
| Windows (untested) | `promod-server-<version>-win-x64.zip` |

Not sure which you have? Run `uname -m`: `x86_64` means x64, `aarch64`
means Arm.

The files are on the
[Releases page](https://github.com/ViniVanDog/navalpromod-release/releases/latest).

Releases come with a `SHA256SUMS` file. To check your download wasn't
damaged, put both in the same folder and run:

```sh
sha256sum -c SHA256SUMS --ignore-missing
```

It should print your archive's name followed by `OK`.

## 2. First start

Unpack the archive and start the server:

```sh
tar xzf promod-server-<version>-linux-x64.tar.gz
cd promod-server-<version>-linux-x64/server
./promod-server
```

On the first start the server:

- writes `server.cfg`, your settings file, from `server.cfg.example`;
- unpacks the game data it needs from `gamedata.pak` into
  `state/gamedata/` (about 50 MB, a second or two; done again only when a
  new release brings new data).

When it's ready it prints a line like this (after the date and time):

```
My Promod server: HTTP TCP 0.0.0.0:27960, battle UDP 27960, admin 127.0.0.1:27969, ruleset public, nostalgia sailing
```

The server is now running with the default settings: no password, listed on
the project's master server, port 27960, and the **public** ruleset, so a
round starts as soon as each team has one captain. Stop it with **Ctrl+C**,
then set it up as you like (step 4).

## 3. Open the port

Players must reach port 27960 over **both TCP and UDP**. Depending on where
the server runs, up to three things stand in the way.

**The machine's own firewall.** On Ubuntu and Debian with `ufw`:

```sh
sudo ufw allow 27960/tcp
sudo ufw allow 27960/udp
```

On Fedora, RHEL and others with `firewalld`:

```sh
sudo firewall-cmd --permanent --add-port=27960/tcp --add-port=27960/udp
sudo firewall-cmd --reload
```

**The cloud provider's firewall** (VPS only). Most providers have a
firewall in their web console, separate from the machine's own. Add two
inbound rules: TCP port 27960 and UDP port 27960, from anywhere
(`0.0.0.0/0`).

- **Oracle Cloud:** add both rules to the subnet's *Security List* (or the
  instance's *Network Security Group*). Oracle's Ubuntu images also ship
  with their own `iptables` rules that reject everything except SSH, even
  after the console rules are added. Open the port there too, and save so
  it survives a reboot:

  ```sh
  sudo iptables -I INPUT -p tcp --dport 27960 -j ACCEPT
  sudo iptables -I INPUT -p udp --dport 27960 -j ACCEPT
  sudo netfilter-persistent save
  ```

**Your router** (home hosting only). In the router's settings, forward
port 27960 **TCP and UDP** to the server machine's local address (for
example `192.168.1.50`). Give that machine a fixed local address in the
router too, or the forward breaks when the address changes.

**Check it.** From a computer on a *different* network (a phone on mobile
data works), open `http://<your public IP>:27960/promod/info` in a browser.
You should see a short line of text starting with `{"protocol"`. That proves
TCP is open. UDP can't be tested this way: the first battle tests it (step 5).

To find your public IP, run `curl -4 ifconfig.me` on the server.

## 4. Set it up (`server.cfg`)

Open `server.cfg` in a text editor (`nano server.cfg`), change what you
want, save, and restart the server. Lines starting with `;` are comments.
`server.cfg.example` explains every setting too; this is the same list with
advice.

### What players see

| Setting | Default | What it does |
| --- | --- | --- |
| `name` | `My Promod server` | The name in the server list. |
| `motd` | empty | A message of the day shown with the server. |
| `region` | empty | A short tag in the list, such as `BR`, `EU` or `NA`, so players can pick a nearby server. |
| `max_players` | 16 | Players on the server at once: two teams of 5 plus spectators. |

### Who can join

| Setting | Default | What it does |
| --- | --- | --- |
| `password` | empty | Empty: anyone can join. Set one for a private match and send it to your players. It travels unencrypted, as in Quake or CoD4, so don't reuse a password you care about. |
| `verify_steam` | `off` | `on`: every player must run Steam and own the game, and bans by Steam ID can't be dodged. Needs extra setup (below). |
| `players_per_ip` | 1 | How many players one internet address may bring (0 = no limit). Stops one machine from filling the server with made-up players. Raise it for friends who share a connection (a family, a LAN house). With `verify_steam = on`, more players than this may share an address as long as each has their own Steam account. Players connecting from the server machine itself (127.0.0.1) are not limited, so see "Behind a tunnel or proxy" below. |
| `connections_per_ip` | 16 | Open connections one address may hold. A player's game uses only a few; raise it only if many players share one address. |

### Rounds

| Setting | Default | What it does |
| --- | --- | --- |
| `ruleset` | `public` | How Promod plays on your server: `public` or `match`, or one of your own. See [Rulesets](#rulesets) below. |
| `maps` | empty | Only these arenas, separated by commas. Empty: all of them. |
| `allow_preview` | `on` | Offer arenas marked as preview in the pack's `maps.json`. None of the arenas that come with the server are. |
| `bots` | `off` | `fill`: every drafted hull no captain claims sails with a bot captain (`[BOT] <ship>`, the hull's default fitting), and one seated captain starts a round, whatever the ruleset's minimum per team. A captain whose ship is lost can take over a living bot of their team, and a player who joins during a round can take over a living bot's ship (keeping the teams' players within one of each other). Bots earn no career. How they play is set in the ruleset (`battle.botSkill` and the rest). `off`: every ship is a player's. |
| `visitors_watch` | `off` | Whether players who aren't sailing in the round may watch it live. Off: only captains whose ship sank, and only their own team. A visitor sees every ship and could tell a team where its enemies are, so turn it on only for casters or friendly servers. |
| `network_only` | `off` | On: joins only from this computer and private networks (a LAN), never from a public address. Hamachi (25.x), Radmin VPN (26.x), Tailscale and ZeroTier's usual addresses count as private. The game's own Offline / LAN server turns it on. |
| `networks` | empty | With `network_only = on`: more networks that may join, separated by commas, such as `30.0.0.0/8, 203.0.113.7`. For a VPN that gives out other addresses. The number after the slash is 8 to 32. |
| `ready_up_timeout` | `120` | Under a ready-up ruleset: once both teams are full and at least half the captains are ready, the draft starts after this many seconds even if some never click Ready (0 = wait for everyone; at most 3600). |

The server comes with 54 arenas, 18 for each battle set. Write their short names
in `maps`.

Each is `<map>@<set>`, for example `kingston@frigates` or `santos@coastal`:

| Set | Ends in | Caribbean | South Atlantic |
| --- | --- | --- | --- |
| Line | `@line` | `atwoods`, `carriacou`, `cano-macareo`, `conttoy`, `english-harbour`, `esteros`, `gasparilla`, `la-navasse`, `mugeres`, `pasaje`, `pinar-del-rio`, `san-jose`, `somerset` | `santa-catarina`, `santos`, `guanabara`, `todos-os-santos`, `recife` |
| Frigates | `@frigates` | `amalienborg`, `apalachicola`, `atchafalaya`, `cartagena-de-indias`, `codrington`, `coral-bay`, `cul-de-sac`, `george-town`, `gustavia`, `kingston`, `remedios`, `san-juan`, `spanish-town` | `santa-catarina`, `santos`, `guanabara`, `todos-os-santos`, `recife` |
| Coastal | `@coastal` | `arcas`, `brewers`, `carahatas`, `deadmans-cay`, `frozen-cay`, `la-anguila`, `la-bahia`, `ragged-cay`, `road-rocks`, `san-fernando`, `sandy-point`, `triangulo`, `turtle-cay` | `santa-catarina`, `santos`, `guanabara`, `todos-os-santos`, `sao-luis` |

Arenas made from the game's own Caribbean come without their land, because it
belongs to the game. The first players who join send it from their copy of the
game, by themselves, and the server keeps it in `state/land/`. Until then the
rounds use the South Atlantic ones. A server with only Caribbean arenas in
`maps` waits for its first player, and the lobby says so.

The full list is in `arenas/maps.json`. Rounds only rotate through the
battle sets your arenas have: `maps = santos@coastal,sandy-point@coastal`
makes a Coastal-only server. A name that isn't in the pack stops the server
at start with an error naming it.

### Network

| Setting | Default | What it does |
| --- | --- | --- |
| `port` | 27960 | The port for both TCP and UDP. Change it only if it's taken, and open the new one (step 3). |
| `bind` | `0.0.0.0` | The address to listen on. Leave it. |
| `public_ip` | empty | The IPv4 players' battles connect to. Leave it empty unless players join by a domain name, or the server's own address differs from the public one (home hosting behind a router). Then set your public IPv4. |
| `admin_port` | port + 9 | Where host commands listen, on the machine itself only. |
| `tls_port` | 0 (off) | The same lobby over TLS on this TCP port, so players' joins, keys and chat are encrypted. See [Encryption](#encryption-optional). |
| `steam_game_port` | port + 100 | Ports used by Steam verification (this one and the next). |

#### Behind a tunnel or proxy

The server takes each player's address from the connection itself. It does
not read `X-Forwarded-For` or similar headers, because anyone can write
them. If you put the HTTP port behind a tunnel or reverse proxy on the same
machine (ngrok, cloudflared, an SSH tunnel, nginx), every player seems to
come from 127.0.0.1. Then `players_per_ip` (which never limits 127.0.0.1),
`connections_per_ip`, the join rate limits and the lockout after failed
passwords see one address for everyone: one player can fill the server, and
one player's failed passwords lock everyone out. The server logs a warning
when most players come from 127.0.0.1. Forward the port directly instead
(step 3); if you must use a tunnel, turn on `verify_steam` and set a
`password`.

### Rulesets

How Promod plays isn't in `server.cfg`: it's in a **ruleset**, a folder
under `rulesets/` named after it. You pick one with `ruleset`. The release
comes with two:

- **`public`**: for public servers. A round starts as soon as each team has
  one captain, so 1 v 1, 2 v 3 and 5 v 5 all play. Nobody has to press
  anything before the draft.
- **`match`**: for formal 5 v 5 games, scrims and tournaments. A round waits
  until both teams have 5 captains, and then until **every** captain has
  pressed **Ready**. If someone joins, leaves or changes team, everyone
  readies again. One drawn player of each team, the captain, makes every
  ban (`format.banner = captain`).

Apart from that, both use the same values: the ones the
[Game rules](../players/Game%20rules.md) describe.

A ruleset is a plain text file, `ruleset.json`. The server reads it when it
starts: edit it in any text editor and restart the server. There is nothing
to compile, and players install nothing.

**Teams are five ships unless you say otherwise.** A ruleset can set any size
from 1v1 to 25v25 (see [Bigger and smaller battles](#bigger-and-smaller-battles)).
`max_players` can go up to 64; the players beyond the two teams watch.

A ruleset holds:

- **the format:** captains per team to start a round, whether everyone must
  press Ready, the battle clock, and the seconds of scoreboard between
  rounds;
- **the sailing and battle values:** the sailing model, heel, sail
  handling, leaks, shell flight time, gun spread, the chance of fire and the
  repairs per kit;
- **values for each battle set**, if you want them: the size of the teams,
  the BR limit, bans, the guns ships come with, and how many upgrades, books
  and officer perks a ship takes;
- **item values**, if you want them: how strong a book, upgrade or officer
  perk is, for every set or for one.

A ruleset cannot add items. Every Promod server starts from the same books,
upgrades, officer perks, guns and ships, from the rule files in `data/`. A
ruleset can change how strong a book, upgrade or perk is, or turn it off:
a player who has it in their loadout sails without it on your server, is told
so, and keeps it for other servers.

The server list shows which ruleset a server runs. A server running a
shipped ruleset unchanged is marked as official (✓). Change a single value
and it shows as **modified**, with the changes listed, so players know what
to expect before they join. Their saved loadouts work there as well (what your
rules don't allow is left off). Changes they make to a loadout on a modified
server are saved on their PC for your server only, and are there again on
their next visit, as long as they join by the same address.

#### Making your own ruleset

1. Make a folder for your rulesets outside the server folder, so an update
   doesn't touch it, and name it in `server.cfg`:

   ```ini
   [paths]
   rulesets = /opt/navalpromod/my-rulesets
   ```

2. Copy a shipped ruleset into it under a new name: lower-case letters,
   digits, `-` and `_`, up to 32 characters.

   ```sh
   cp -r /opt/navalpromod/server/rulesets/match /opt/navalpromod/my-rulesets/mycup
   ```

3. Edit `mycup/ruleset.json`: give it a new `label` (what the server list
   shows) and change the values you want. Every value of the first table
   must stay; the others are optional. The server refuses to start on a
   missing one, an unknown one or one out of range, and names it.
4. Set `ruleset = mycup` and restart.

The server also refuses to start if the ruleset's folder holds a rule file
(`class_rules.json`, `draft_rules.json`, `gun_families.json`,
`nostalgia_sailing.tsv`): those can't be replaced any more. Put the values
you changed in them into `ruleset.json` instead.

<!-- rules:ruleset-values -->
| Value in `ruleset.json` | Allowed | Match | Public | What it does |
| --- | --- | --- | --- | --- |
| `format.minPerTeam` | 1–25 | 5 | 1 | Captains each team needs before a round starts, at most the ships of a team (5 unless `teamSize` says otherwise). |
| `format.readyUp` | `true`, `false` | `true` | `false` | `true`: once both teams are full, the draft waits until every captain presses Ready, or, once at least half have, for `[server] ready_up_timeout` seconds. |
| `format.roundMinutes` | 1–60 | 15 | 15 | The battle clock at the start of a round, before extensions. |
| `format.intermission` | 3–300 | 12 | 12 | Seconds of scoreboard between rounds. |
| `sailing.model` | `nostalgia`, `legacy` | `nostalgia` | `nostalgia` | `nostalgia`: the game's retired sailing values. `legacy`: today's client values. |
| `sailing.heelScale` | above 0, up to 10 | 0.5 | 0.5 | How far ships heel. |
| `sailing.sailRateScale` | above 0, up to 10 | 1.25 | 1.25 | How fast sails are set and taken in. |
| `battle.floodingScale` | above 0, up to 10 | 0.2 | 0.2 | How fast leaks take in water. |
| `battle.leakRepairScale` | above 0, up to 100 | 2.5 | 2.5 | How fast the Survival crew closes leaks at full speed (1 = the game's own values). Left out: 2.5. |
| `battle.leakRepairStopped` | 1–20 | 3 | 3 | How many times faster leaks close when the ship is stopped. Left out: 3. |
| `battle.cannonFlightScale` | above 0, up to 5 | 1.5 | 1.5 | Shell flight time. |
| `battle.cannonDispersionScale` | above 0, up to 2 | 0.8 | 0.8 | Gun spread. |
| `battle.fireChanceScale` | 0–10 | 0.25 | 0.25 | Chance a hit starts a fire (0 = no fires). |
| `battle.repairUses` | 0–100 | 3 | 3 | Full repairs in each hull, sail and crew kit. |
<!-- /rules:ruleset-values -->

A factor of 1 means the battle server's own value.

Optional values; left out, the Promod rules' own value
([Game rules](../players/Game%20rules.md)) applies:

<!-- rules:ruleset-optional -->
| Value in `ruleset.json` | Allowed | Match | Public | What it does |
| --- | --- | --- | --- | --- |
| `format.autoGrow` | `true`, `false` | not set | not set | `true`: each round is as big as it takes for everyone connected, from your own team size up to half of `[server] max_players` (at most 25v25), and shrinks back when they leave. See [Bigger and smaller battles](#bigger-and-smaller-battles). Left out: `false`. |
| `format.voteSeconds` | 0–120 | not set | not set | After a round's results, the seated captains vote on the next set, then on one of up to twelve of its maps, by turns a favourite (the most votes on your server when it was offered) and one drawn at random: the seconds each of the two votes may take. A vote ends early once everyone has voted. No votes: the usual rotation. 0: no vote, the rotation always decides. Left out: 15. |
| `format.banSeconds`, `format.pickSeconds`, `format.claimSeconds` | 5–300 | not set | not set | Seconds for each ban, each pick, and each captain to take their ship. |
| `format.loadoutSeconds` | 30–900 | not set | not set | Seconds to fit ships before the battle. |
| `format.hiddenBans` | `true`, `false` | not set | not set | `true`: each team's ban stays hidden until both teams have chosen; a ship both teams banned counts once. Left out: bans are shown as soon as they are chosen. |
| `format.banner` | `captain`, `rotating` | `captain` | not set | `captain`: one player drawn per team bans in every ban round. `rotating`: a new player is drawn each round. Left out: `rotating`. Either way, if that player leaves, the ban passes to the next teammate. |
| `format.banOrder` | `first`, `interleaved` | not set | not set | `first`: every ban round before the picks. `interleaved`: the ban rounds are spread between the picks; with two rounds, ban, two picks each, ban, the last three picks. A ship already picked can't be banned. Left out: `first`. |
| `battle.engageSeconds` | 0–1800 | not set | not set | The engagement countdown: a ship must hit or be hit within this many seconds (0 = off). |
| `battle.engageGrace` | 0–1800 | not set | not set | Seconds from the start before the countdown runs. |
| `battle.engageDamage` | 0–20 | not set | not set | Structure (%) a ship loses every 10 s once its countdown runs out. |
| `battle.mercy` | 0–5 | not set | not set | A team with no captains left that is down to its last ship gives up when the other side has at least this many afloat (0 = never). |
| `battle.daylight` | `sweep`, `hold` | `sweep` | `sweep` | How every round stays in daylight. `sweep`: the clock runs back and forth between 9:00 and 16:00 from a random point, so the sun moves but never sets. `hold`: each round is held at one random hour between them. Left out: `sweep`. |
| `battle.spawnRandom` | `true`, `false` | `true` | `true` | `true`: each round the server draws one starting layout (line ahead, line abreast, echelon, a block or a loose group) and mirrors it for the other team across the wind, so both start equally upwind and at the same angle to the wind. `false`: both teams start in line ahead, side by side. Left out: `true`. |
| `battle.spawnDistanceMin`, `battle.spawnDistanceMax` | 100–5000, min first | 400, 800 | 400, 800 | Metres between the two teams' centres. The server opens it further only if two enemies would start closer than three hull lengths. Left out: 400 and 800. |
| `battle.spawnGapMin`, `battle.spawnGapMax` | 1.5–10, min first | 2, 3 | 2, 3 | Gap between ships in a formation, in lengths of the longest hull. Left out: 2 and 3. |
| `battle.spawnAngle` | 0–90 | 45 | 45 | How far, in degrees, the teams' heading may turn away from straight at the enemy. Left out: 45. |
| `battle.botSkill` | 0–1 | 0.7 | 0.7 | How sharp the bots are (with `[server] bots = fill`): how fast they decide, how far their shots stray, and which tactics they use. Left out: 0.7. |
| `battle.botSkillSpread` | 0–0.5 | 0.1 | 0.1 | Each bot plays at `battle.botSkill` give or take up to this much, so the bots in one battle aren't all alike (0 = all the same). Left out: 0.1. |
| `battle.botMaxOnPlayer` | 0–25 | 0 | 0 | A ceiling on the bots that chase one player. Without one, each player draws their fair share of the bots' side plus one (the bots' ships afloat over their enemies', rounded up: 2 in a 5 v 5, every bot against a last enemy) while another enemy is left (0 = no ceiling). Left out: 0. |
| `battle.botRepairs` | `true`, `false` | `false` | `false` | `true`: bots use their repair kits, with the same kits, cooldowns and rules as players. Left out: `false`. |
| `battle.botMatchAim` | `true`, `false` | `true` | `true` | `true`: once a player has fired five shots, a bot fighting them aims as well as that player does (their median aim gap), if that's better than the bot's own skill; it never aims worse than its skill, so missing on purpose doesn't help. Left out: `true`. |
| `battle.botMaxMiss` | 0–0.2 | 0.02 | 0.02 | The most any bot misses by: its aim error (one sigma, as a share of the range) is never above this, whatever its skill (0 = no limit; never below 0.01). Left out: 0.02. |
<!-- /rules:ruleset-optional -->

Values for one battle set go under `sets`, by the set's id (`line`,
`frigates`, `coastal`):

```json
"sets": {
  "coastal": {"teamCap": 250, "bansPerTeam": 1, "bookSlots": 4}
}
```

| Value in `sets.<set>` | Allowed | What it does |
| --- | --- | --- |
| `teamCap` | 1–10000 | The team's BR limit (or exact BR, in a set that needs it exactly). Left out: the set's own, or one that fits your `teamSize`. The server refuses to start if no team can be drafted under it. |
| `teamSize` | 1–25 | Ships on each team. Left out: 5. See Bigger and smaller battles, below. |
| `shipsPerRate` | rates 1 to 7, 1–25 each | How many ships of each rate a team drafts, such as `{"1": 2, "2": 2, "3": 4}`. They must add up to `teamSize`, and may name rates the set doesn't have today. |
| `copiesPerShip` | 1–25 | How many of the same ship one team may bring. Left out: 1, or what the team size needs. |
| `pickMode` | `"draft"`, `"free"` | `"draft"`: bans, then picks. `"free"`: no bans; everyone picks at once. Left out: `"draft"`. |
| `brSpread` | 1–10000 | How far below `teamCap` a team may be. A higher number allows weaker teams. |
| `bansPerTeam` | 0–6 | Bans each team makes before the picks. |
| `guns` | rates 1 to 7 and `fallback`, each a gun family | The guns ships come with, by rate. See Other guns, below. |
| `upgradeSlots` | 0–3 | Permanent upgrades each ship of the set takes. |
| `bookSlots` | 0–5 | Books each ship takes (never more than the ship has). |
| `perkSlots` | 0–5 | Officer perks each captain takes in the set. |

#### Bigger and smaller battles

Battles are 5v5 unless you say otherwise. You can set anything from 1v1 to
25v25, for each battle set on its own. The bigger the team, the fewer ships
are left to choose from, so a draft only works up to a point:

| Set | Full draft up to | Picks but no bans up to |
| --- | --- | --- |
| Line | 8v8 | 11v11 |
| Line with 4th rates added | 13v13 | 15v15 |
| Frigates | 14v14 | |
| Coastal (it has no bans) | 13v13 | |

These are the sizes where the two teams can still end up with different
ships. The server lets you go past them, and says in its log when a draft is
weak. For 25v25, use free pick.

Three examples to copy. Put the `sets` part into your `ruleset.json`, and in
`server.cfg` set `maps` to maps of that set, such as `maps = santos@line`:
the sets you don't change stay 5v5.

8v8 Line with the full draft:

```json
"sets": {
  "line": {"teamSize": 8, "shipsPerRate": {"1": 2, "2": 2, "3": 4}}
}
```

12v12 Line with 4th rates:

```json
"sets": {
  "line": {"teamSize": 12, "shipsPerRate": {"1": 2, "2": 2, "3": 4, "4": 4}}
}
```

25v25 Line, free pick of any ship:

```json
"sets": {
  "line": {"teamSize": 25, "pickMode": "free"}
}
```

To let the battles grow with your players, set the size you want on a quiet
day and turn on `format.autoGrow`:

```json
"format": {"autoGrow": true}
```

- **What it does:** before each draft the server counts who is connected and
  makes room for everyone, up to half of `max_players` and at most 25v25.
  With `max_players = 50`, 5v5 becomes 6v6 for 11 players and 25v25 for 50.
  When they leave it shrinks again, but never below your own size.
- **People who arrive during a round** take a seat when it ends and sail in
  the next one. A round never changes size once its draft has started.
- **The rules grow too:** more ships of each rate, a higher Battle Rating
  limit, and the same ship more than once where the size needs it, even if
  you set `teamCap`, `brSpread` or `copiesPerShip`. Those count at your own
  size. Your bans and way of picking stay.

- **Sets of different sizes:** everyone keeps their seat when the rounds go on
  to a set with smaller teams, but only as many sail as it has ships. The
  others are told they sit that round out. Those who sat out more often go
  first the next time, then those who joined first; one of them also takes
  over at once if a captain leaves during the draft.
- **Free pick:** everyone picks at the same time and can change ship until
  the time is up (`format.freePickSeconds`, 60 if left out). A ship that
  would leave too little Battle Rating for the rest of the team can't be
  picked. With `shipsPerRate` the rates are fixed; without it, any ship of
  the set will do.
- **Turns in a big draft:** in teams of more than five, several captains of
  a team pick at the same time: two in an 8v8, three in a 12v12, five in a
  25v25. So the picks of a round never take longer than five turns
  (`format.pickSeconds` each). Everyone sees how many picks are before them.
- **Battle Rating:** leave `teamCap` out and the server works out limits that
  fit the size, as strict as the set's own at 5v5. Teams under five ships have
  none. If you name a `teamCap` no team fits, the server doesn't start and
  tells you the lowest and highest Battle Rating a team of that size can have.
- **The same ship twice:** leave `copiesPerShip` out and a team may bring as
  many of the same ship as its size and bans need, which is one while there
  are enough different ones.
- **Bans:** with 1 or 2 bans a team, only the set's usual ships can be banned.
  With 3 or more, any of its ships can. If that many bans would leave a team
  without ships, there are fewer rounds.
- **To see what your settings come to** without starting the server, run
  `promod-server -c server.cfg --check`. For each set it prints the team size,
  the most of the same ship (`copies`), the Battle Rating limits and the bans
  a team, or what is wrong. The game's **Offline / LAN** page shows the same.
- **`max_players`** in `server.cfg` must have room for both teams: 50 for
  25v25. With `bots = fill`, bots sail the ships nobody takes.
- **Rates you add** take the guns and slots of the set's nearest rate, and
  can't be banned unless they are bigger than the set's smallest.
- **Shallow maps:** `sao-luis` takes only 5th to 7th rates.
- **Players and server need the same side of 0.1.2:** 0.1.1 players can't join
  a server from 0.1.2 on, nor 0.1.2 players a 0.1.1 server. The game tells
  them to update.

#### Other guns

Ships come with Medium guns, and with Long guns on the smallest rate of the
set. `guns` gives any rate other ones:

```json
"sets": {
  "line": {"guns": {"1": "navy", "2": "congreve", "fallback": "long"}}
}
```

The families are `medium`, `long`, `navy`, `blomefield`, `congreve`,
`carronade` and `obusier`. Each deck gets the family's biggest gun that fits
it. A deck that takes none of them gets the `fallback`: Medium guns, unless
you name others. Rates you leave out keep their guns. Players can still
switch to carronades, and bots sail with the guns you set.

#### Stronger and weaker items, and items turned off

Item values change how strong a book, upgrade or officer perk is. Name the item by its id and the effect by the game's
name for it (`SHIP_MAX_SPEED`, `CANNON_RELOAD_TIME`, …; `extracted/items/modules.txt`
in the game data lists every item's effects), or `*` for all of its
effects. The factor, 0 to 3, multiplies that effect: 1.5 makes it half
again as strong, 0 removes it. `items` applies to every set; a set's own
`items` wins for that set:

```json
"items": {"1601": {"SHIP_MAX_SPEED": 1.5}},
"sets": {"line": {"items": {"1601": {"*": 0.5}}}}
```

The server refuses to start if an item has no such effect. Your battle
server applies the values to every ship; the players' clients show the same
numbers in their ship screens while they are on your server. At most 200
item values.

To turn an item off, set `offered` to `false`. In a set, `true` brings it
back for that set alone:

```json
"items": {"1601": {"offered": false}},
"sets": {"coastal": {"items": {"1601": {"offered": true}}}}
```

Your ruleset always shows as modified, even if you changed nothing: only the
shipped ones can be official. The server list names the values you changed
only when you edit a shipped ruleset in place; for a ruleset with a name of
its own it says "modified" and nothing more, so say in its `label` or your
`motd` what is different.

### Demos

Your server signs the demos that players' games record, by itself. It can also
record every round for settling disputes; that is off by default.
See [Demos as evidence](Demos%20as%20evidence.md).

| Setting | Default | What it does |
| --- | --- | --- |
| `record` | `off` | `on`: every round is recorded in `state/demos/`. |
| `most` | 100 | The most battles kept; the oldest go first (0: no limit). |
| `megabytes` | 2048 | The most space they may take (0: no limit). |

### Server list

| Setting | Default | What it does |
| --- | --- | --- |
| `[master] urls` | the project's master | The master servers to be listed on, separated by spaces. Empty: not listed; players join by address and keep you in their Favourites. Use `https://` where a master has it. The server checks an `https://` master's certificate and name: on Windows with the system's own HTTPS (the Windows certificate store), on Linux with OpenSSL and the system's certificate authorities (set `SSL_CERT_FILE` to use another bundle). Your own server needs no domain or certificate: players still join it over plain `http://`. |

### Updates

| Setting | Default | What it does |
| --- | --- | --- |
| `[update] auto` | `notify` | `notify`: when the master announces a new Promod release, the server says so in its log, in `admin version`, in the server list and once in battle chat during every battle. `on`: it also updates itself (Linux only; see Updating). `off`: none of this. |
| `[update] delay_days` | `3` | With `auto = on`, how many days after a release the server waits before updating, so players have time to update first. |

Leave the rest of `[paths]` as it is (apart from `rulesets`, above).

## 5. Test with a friend

1. Keep the default `ruleset = public`: a round starts with one player per
   team.
2. Give a friend your public IP and port, for example `203.0.113.5:27960`,
   and the password if you set one. (Players on your own network use the
   server's local address instead.)
3. In the game they choose **Promod**, then **Servers**, then fill in **Direct connect** at the bottom.
   Join yourself too, and take opposite teams. Or send them an invite link
   that opens the game on your server: `https://navalpromod.org/join/#203.0.113.5:27960`
   (players with Promod installed click it, and the game asks for the
   password if you set one). In the game, **Copy invite link** on a selected
   server makes one. See [Server links](../players/Installing%20the%20client.md#server-links).
4. If the lobby opens, TCP works. If the battle loads after the loadout,
   UDP works too.

When it all works, keep `public` for an open server, or set
`ruleset = match` for full 5 v 5 matches where everyone readies up.

## 6. Run it as a service

Running the server in a terminal stops it when you log out. On a VPS, run it
as a system service instead: it starts with the machine and comes back if it
crashes.

Make a user for it and put the server in `/opt/navalpromod`:

```sh
sudo useradd --system --no-create-home --shell /usr/sbin/nologin promod
sudo mkdir -p /opt/navalpromod
sudo tar xzf promod-server-<version>-linux-x64.tar.gz -C /opt/navalpromod --strip-components=1
sudo chown -R promod:promod /opt/navalpromod
```

If you already set up `server.cfg` (and played some rounds) in another
folder, copy it and the `state/` folder into `/opt/navalpromod/server/`
before the `chown`.

Create `/etc/systemd/system/navalpromod.service`
(`sudo nano /etc/systemd/system/navalpromod.service`):

```ini
[Unit]
Description=Naval Action Promod
After=network-online.target
Wants=network-online.target

[Service]
User=promod
WorkingDirectory=/opt/navalpromod/server
ExecStart=/opt/navalpromod/server/promod-server -c server.cfg
Restart=on-failure

[Install]
WantedBy=multi-user.target
```

Start it, and have it start with the machine:

```sh
sudo systemctl daemon-reload
sudo systemctl enable --now navalpromod
```

Everyday commands:

```sh
sudo systemctl status navalpromod      # is it running?
sudo systemctl restart navalpromod     # after editing server.cfg
sudo systemctl stop navalpromod
journalctl -u navalpromod -f           # the server's log, live (Ctrl+C to leave)
```

The server starts its battle server itself and stops it on exit. Players in
a battle are dropped by a restart; careers are kept.

## Running your server

### Host commands

Run these on the server machine, in the `server` folder (with the service
setup above: `cd /opt/navalpromod/server` and put `sudo -u promod` in
front):

```sh
./promod-server admin -c server.cfg players
./promod-server admin -c server.cfg kick <name, account or IP>
./promod-server admin -c server.cfg ban <name, Steam ID or IP> [reason] [--hours N]
./promod-server admin -c server.cfg bans
./promod-server admin -c server.cfg unban <Steam ID, key or IP>
./promod-server admin -c server.cfg version
```

- `players` lists who is on: name, account, IP, flag, team and whether
  they are in the battle.
- `kick` removes a player; they can join again.
- `ban` on an online player bans both their account (Steam ID or client
  key) and their IP. Without `--hours` a ban is permanent. Bans are kept in
  `state/bans.json`.
- `version` shows the version running, the newest release the master
  announced, and your `[update]` settings.

Without `verify_steam`, a ban holds the player's client key and IP. The key
is made from the player's PC, so reinstalling the client or deleting their
profile doesn't get around it; changing the PC's machine ID or using
another PC does. If you need bans nobody can dodge, turn on Steam
verification.

These commands only work on the machine itself: the admin port listens on
127.0.0.1, never on the internet. Each command also needs the admin token:
the server writes a random one to `state/admin.token` (readable by its own
user only) at the first start, and `promod-server admin` reads it from
there and sends it as the `X-Promod-Admin` header. So run the commands as
the server's user (`sudo -u promod`), and keep the file private: anyone who
can read it and reach 127.0.0.1 can kick and ban. Delete it and restart the
server to make a new one. If you script the admin port yourself, send
`Content-Type: application/json`, `Host: 127.0.0.1` (or `localhost`) and
the header; other requests are refused (403, 415, 401).

### Steam verification (optional)

With `verify_steam = on`, every player must run Steam and own the game, and
their Steam ID becomes their identity on your server. It needs a small
helper, the Steam bridge, which you build once. The bridge needs Valve's
`libsteam_api.so`, which the project may not ship: it comes with the
Steamworks SDK (`redistributable_bin/linux64/`).

```sh
sudo apt install g++                      # Debian/Ubuntu; a C++ compiler
cd /opt/navalpromod/server
STEAM_API_DIR=/path/to/sdk/redistributable_bin/linux64 bash steam_bridge/build.sh
cp /path/to/sdk/redistributable_bin/linux64/libsteam_api.so steam_bridge/
```

Then set `verify_steam = on` and restart. The start line then ends with
`Steam verified`. If Valve doesn't answer a check, or the bridge crashes,
that join is refused with "try again" and the bridge is started again; the
player isn't counted as a failed join.

`steam_ticket_ip = on` (the default) also refuses a Steam ticket that was
made on another internet connection than the join it came with. It
can't tell when the join comes from 127.0.0.1 or a private address (a
tunnel, or a player on your own network), and lets those through. Turn it
off only if honest players are refused because their Steam and the game
leave by different connections.

### Encryption (optional)

The lobby's HTTP port is plain. With
`tls_port = 27961` (any free TCP port) the server also serves the lobby
over TLS on that port. Open it in your firewall and router as you did for
`port` (TCP only). Battles themselves (UDP) stay as the game sends them.

On first start the server makes a self-signed certificate in its state
folder (`tls.crt`, and `tls.key`, readable only by you) and logs its key pin:

```
HTTPS TCP 0.0.0.0:27961 (key pin sha256/…)
```

Clients learn the TLS port from the server's info and switch to it after
their first request over it works. From then on they use only TLS there,
and only with that key: keep `tls.key` (and back it up with the rest of the
state folder). If you lose or replace it, every player who joined before
is refused with a warning until they unfavourite your server once.

The game's own TLS client speaks TLS 1.2 only (not 1.3), with AES-128
cipher suites. The server's built-in TLS allows that. If you put the lobby
behind your own reverse proxy instead, keep TLS 1.2 on with
`ECDHE-ECDSA-AES128-GCM-SHA256` or `ECDHE-RSA-AES128-GCM-SHA256`
(most default settings do), or clients stay on plain HTTP.

You can use your own certificate instead (`tls_cert` and `tls_key` in
`[paths]`, PEM). No certificate authority is needed, but if you use a
Let's Encrypt certificate, renew it with the same key
(`certbot renew --reuse-key`), for the reason above. To see a
certificate's pin:

```sh
openssl x509 -in tls.crt -pubkey -noout | openssl pkey -pubin -outform der |
  openssl dgst -sha256 -binary | base64
```

TLS needs a Linux server build (they include OpenSSL); the Windows build
refuses `tls_port`. A reverse proxy in front of the plain port is no
substitute: see [Behind a tunnel or proxy](#behind-a-tunnel-or-proxy).

### Several servers on one machine

Give each server its own folder and its own `port`, at least 10 apart (for
example 27960 and 27970). The admin and Steam ports follow the game port,
so servers 10 apart never collide. Open each port (step 3), and make one
service file per server.

## Updating

When a new release comes out:

1. Stop the server: `sudo systemctl stop navalpromod`.
2. Unpack the new archive over the old folder. Your `server.cfg` and
   `state/` are kept: the archive contains neither. Your own rulesets are
   kept too if they live outside the server folder (`[paths] rulesets`).
   Edits to the shipped `rulesets/` or `data/` are overwritten.

   ```sh
   sudo tar xzf promod-server-<new version>-linux-x64.tar.gz -C /opt/navalpromod --strip-components=1
   sudo chown -R promod:promod /opt/navalpromod
   ```

3. Read the release notes for new settings: they appear in
   `server.cfg.example`, and copying one into your `server.cfg` is enough.
4. Start it: `sudo systemctl start navalpromod`. New game data, if any, is
   unpacked at this start.

Players need a client that speaks the same protocol as your server. The
server browser greys out servers on another version, so update soon after a
release.

### Knowing when to update

Releases are rare and announced on the project page. Your server also hears
of them from the master (`[update] auto = notify`, the default): it logs
"Promod X is out", `admin version` shows it, the server list marks your
server "outdated", and during every battle the players read in chat "This
server runs Promod Y; X is out. Host: please update."

### Automatic updates (optional, Linux)

With `[update] auto = on` the server updates itself, as the steps above do:

- it waits `delay_days` (3) after the release, and until nobody is seated;
  the release date and version it goes by are the ones the project signed,
  and it never installs a release that is not newer than the one running;
- it fetches the release from the master and checks that the project
  signed it (`release-key.pub.pem` in the server folder, with `openssl`),
  then downloads the server archive for your system and checks it against
  the signed list;
- it unpacks the archive into a temporary folder inside the server folder
  first, refusing archives that hold links or anything but plain files and
  folders, then moves the files into place: `server.cfg`, `state/` and
  rulesets outside the folder are kept, as in step 2;
- it stops with exit code 75. The service above (`Restart=on-failure`)
  starts it again on the new release. Run by hand, start it again yourself.

It needs `curl`, `openssl` and `tar`, and the service user must own the
server folder (the `chown` in step 6). A failed check or download changes
nothing; the server logs it, keeps running, and tries again 6 hours later
(`state/update.log` says why). The update runs in a process group of its
own; if it takes longer than its time limit, the whole group (curl, tar,
openssl) is stopped. A download from the master may be sent on once, to an `https://`
address (a release host); the file is checked against the signed list all the same. Read the release notes all the same: a new
setting or a changed default is yours to decide. Not on Windows: there,
keep `notify` and update by hand.

**From a release before rulesets:** the server refuses to start on
`min_per_team`, `round_minutes`, `intermission` and any `[sailing]` or
`[battle]` setting, and says where each one moved. Delete them from
`server.cfg` and set `ruleset` instead. If you had changed any of them, make
your own ruleset with those values (above). A test setup with
`min_per_team = 1` becomes `ruleset = public`.

**From a release where rulesets held rule files:** if your own ruleset's
folder has a `class_rules.json`, `draft_rules.json`, `gun_families.json` or
`nostalgia_sailing.tsv`, the server refuses to start and names it. Delete
the file and put the values you had changed in `ruleset.json` (Rulesets,
above). Which books, perks, upgrades and guns there are can't be changed
any more; how strong they are can.

If Naval Action is ever updated, Promod needs a new release made from
the new game build. Your server's game data comes from one build and every
player's copy from another, so the two must match: the server list greys out
a server on another build, and a join from another build is refused. Players'
Promod copies keep the old build until they update Promod; the new release's
installer then makes their copy again from the new game. Update when that
release comes out: unpack it with the `gamedata.pak` made from the new game.

## Backups

Everything your server remembers is in `state/`:

- `promod.sqlite3`: careers, results and where the map rotation is;
- `bans.json`: your bans;
- `demo.key`: the key that signs demos
  ([Demos as evidence](Demos%20as%20evidence.md)); keep it secret;
- `gamedata/`: unpacked game data (no need to back it up; the server
  unpacks it again).

Players' fittings and officer perks are saved on their own PCs, not on your
server.

To back up, stop the server, copy `state/`, `server.cfg` and your own
rulesets folder, if you have one, somewhere safe, and start it again:

```sh
sudo systemctl stop navalpromod
sudo tar czf ~/promod-backup-$(date +%F).tar.gz -C /opt/navalpromod/server state server.cfg
sudo systemctl start navalpromod
```

## Troubleshooting

Look at the log first: `journalctl -u navalpromod -e` (or the terminal
where the server runs). For more detail, start it with `-v`:
`./promod-server -c server.cfg -v`. The battle server keeps its own log in
`state/battle.log`.

**Nobody can connect.** Check step 3 with the browser test. Is the server
running (`systemctl status navalpromod`)? If the test works from the server
itself (`curl http://127.0.0.1:27960/promod/info`) but not from outside, a
firewall, the cloud console or the router is blocking TCP.

**Players reach the lobby but the battle never finishes loading.** UDP is
blocked: open UDP on the same port in all three places. Behind a router, or
when players join with a domain name, set `public_ip` to your public IPv4.

**My server isn't in the server list.** The master lists a server only after
it can reach it from the internet, so TCP must be open. An empty
`[master] urls` means unlisted. The project's master isn't online yet; until
it is, players join by address (Direct connect) and keep you in Favourites.

**Two players from the same house can't both join.** That's
`players_per_ip`: raise it to the number of players sharing the connection.

**The log says "most players connect from loopback".** The server is behind
a tunnel or proxy on the same machine; see "Behind a tunnel or proxy".

**`admin` says the token is missing or wrong.** Run it as the server's user
in the server folder, with the same `server.cfg`, after the server has
started once (it writes `state/admin.token`).

**The server stops at start with an error.** The message names the cause.
Common ones: the port is used by another program or a second server
(change `port`); a name in `maps` isn't in the pack (check
`arenas/maps.json`); a setting "moved to the ruleset" (see Updating);
`ruleset` names no folder (the error lists the ones it found); a value in
your `ruleset.json` is missing or out of range, or an item value names an
effect the item doesn't have; a rule file in your ruleset's folder (see
Updating); files from the archive are missing (unpack it again).

**Players see "other game build".** Your game data and their copy come from
different Naval Action builds. One of you is on an older Promod release:
update the server and ask them to update the client.

**"Wrong password" or "banned".** Check `password` in `server.cfg`, and
`./promod-server admin -c server.cfg bans` for bans.

## What it needs

Measured on 2026-12-12 on a desktop PC, with the server side (lobby, battle
server, master) pinned to **one CPU core** to stand in for a 1 vCPU VPS:

| Process | Memory | CPU, share of one core |
| --- | --- | --- |
| Lobby (`promod-server`) | 133 MB | about 3 % while 10 clients poll it |
| Battle server, 7 captains sailing and firing (410 hits in 4 min) | 34 MB | 5.8 % average, 7 % peak |
| Master server (only if you run one) | 26 MB | about 0 |

- Each battle client receives about **55 kbit/s**, so a full 5 v 5 sends
  about 0.6 Mbit/s; no client waited more than 133 ms for an update.
- Upper bound: the same battle code with nine AI bots and one probe fighting
  5 v 5 in 3rd rates and frigates used 19 % of the core (peak 22 %), 23 MB.
  The bots' AI is the extra cost: a server with `bots = off` has none.
- A VPS core can be 1.5-2x slower than a desktop's (not measured). Even so,
  **1 vCPU and 1 GB of RAM** run one game server with room to spare; 4 GB
  fits the master and a few game servers. Pick a "dedicated" or
  "CPU-optimised" plan if you can: a busy shared host shows up as lag in
  battle.
- **Free cloud tiers.** Oracle Cloud's Always Free tier is enough, going by
  the numbers above (estimates; no battle has been timed on these machines):
  - Ampere A1 (Arm): the free allowance (about 2 cores and 12 GB; check
    your tenancy's limits) holds several servers. Use the `linux-arm64`
    archive.
  - AMD micro VM (1 GB of RAM, 1/8 of a CPU core, 50 Mbit/s): memory and
    bandwidth fit a server several times over; the small CPU share should
    still carry one 5 v 5, with less headroom than the Arm machines.
- Disk: under 100 MB once unpacked and decoded (about 50 MB of it the
  decoded game data).

## Licence

The server's code is AGPL-3.0-or-later: if you change the code and run
that server for others, you must publish your changes.

Your configuration is not code. Editing `server.cfg`, or making your
own rulesets in `rulesets/` (ship sets, BR limits, bans, maps), is how
hosting is meant to work, and you don't have to publish any of it.
