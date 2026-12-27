# Game rules

Everything on this page can be tuned or changed, and new game modes can be made.
The ship sets, BR limits, bans, loadout limits, the clock and the
battle settings all live in the server's files, not in the game, so a change
doesn't wait for a game update. The next version is built from what you
report.

- **Tell us which values feel off:** leaks too fast, fires too rare, a
  clock too short, a BR cap that makes a set dull.
- **Criticise the rules:** bans, picks, the loadout cut, the engagement
  countdown, anything you would do differently.
  
## Teams

- **Choosing a team.** Pick a team in the lobby. A team holds at most 5
  players (a server can choose another size, from 1v1 to 25v25; the server
  list shows it), and the two teams can't differ by more than one: a move that
  would make it 3 v 1 is refused.
- **Teams change between rounds.** While a round loads or is fought, nobody
  can join or leave a team. If you arrive then, you wait for the next draft.
- **Only ships with a player sail.** The draft always fills every ship of a
  team, but a team with three players sails three of them: the ones its
  players picked. The others stay ashore, unless a player who joins during
  the loadout takes one.

## Battle sets

<!-- rules:rotation -->
Rounds rotate through Line (up to 1,075 BR), Frigates (570 to 595 BR) and Coastal (240 to 265 BR), each on its own map, unless the captains vote for another battle after a round. Every team fields two ships of the set's largest rate, two of the middle one and one of the smallest.
<!-- /rules:rotation -->

<!-- rules:sets -->
| Set | Ships per team | Team Battle Rating | Bans per team |
| --- | --- | --- | --- |
| Line | 2 × 1st, 2 × 2nd, 1 × 3rd rate | up to 1,075 | 2, on 1st and 2nd rates |
| Frigates | 2 × 3rd, 2 × 4th, 1 × 5th rate | 570 to 595 | 2, among the 8 highest-BR 3rd and 4th rates |
| Coastal | 2 × 5th, 2 × 6th, 1 × 7th rate | 240 to 265 | none |
<!-- /rules:sets -->

<!-- rules:excluded -->
Never offered in any draft: the Victory (the Victory 1765 is offered) and the Mortar Brig. Left out of Frigates: the Hercules, the Pandora and the Surprise.
<!-- /rules:excluded -->


## Strat Time
Each round goes through bans, picks, loadout, battle and the scoreboard, then the next set and map.

<!-- rules:timings -->
| Phase | Time |
| --- | --- |
| Each ban round | 30 s |
| Each pick | 20 s |
| A late joiner's choice of a free ship | 15 s |
| Loadout | 180 s, or less once everyone is ready |
| Battle clock | 15 min, plus extensions (below) |
| Scoreboard before the next draft | 12 s; then the captains vote on the next set and on its map, up to 15 s each |
<!-- /rules:timings -->

1. **Bans.** In each ban round, one player of each team, drawn at random,
   bans a ship for the team. In Match 5v5, one drawn player, the team's
   captain, bans every round instead. If the player who bans leaves, the ban
   passes to the next teammate in the drawn order.
A ban takes the ship off the board for both teams. Both teams ban at the
same time, in one round per ban, and see each other's ban as soon as it is
chosen. A server can hide bans until both teams have chosen; then a ship
that both teams banned counts as one ban. A server can also put the second
ban round between the picks: ban, two picks each, ban, the last three
picks. A ship already picked can't be banned then.
A ban that would leave a team no legal fleet, or that repeats an earlier
ban, is refused. A player who doesn't ban in time gets a random ban made
for the team, among the ships that can be banned. With hidden bans, if both
bans work alone but not together, one of them is kept, drawn at random.
Unused Battle Rating is allowed, but a set with a range also has a minimum:
once the team has picked small ships, the others that would leave it under
the minimum are locked. Both teams may field the same ship, but a
team can't take the same ship twice.
If one team has nobody left during the draft, the draft stops and the
server waits for players again.
2. **Picks.**
   <!-- rules:pick-order -->
   Each player picks the ship they will sail, in an order drawn at random inside the team; both teams pick at the same time, 20 s per pick. A player who runs out of time gets the highest-BR ship that still fits, and so does a seat with no player.
   <!-- /rules:pick-order -->
   The lobby shows how many picks are left before your turn, and when it
   comes at the latest. On servers with bigger teams several players of a
   team pick at once.
   Every pick must still leave a legal fleet under the set's BR
   rule. Watch the team's BR as you pick: an expensive first pick limits
   what fits later. A player who joins during the loadout takes, in turn,
   one of the team's ships that nobody sails yet.
3. **Loadout.** Choose wood, guns, upgrades, books and officer perks (below).
   Press **Ready** when you're done. Loadouts are saved on your game per
   ship and offered again on every server; the server checks them every
   time.

## Loadout

What each ship can fit depends on its class in the set:

<!-- rules:loadout -->
| Class | Upgrades | Books | Officer perks | Blocked |
| --- | --- | --- | --- | --- |
| Largest (the two biggest ships) | 3 | 5 | 5, every perk at level 4 | – |
| Middle (the next two) | 3 | 5 | 5, every perk at level 4 | – |
| Smallest (the fifth ship) | 3 | 5 | 5, every perk at level 4 | range upgrades |
<!-- /rules:loadout -->

- The default battery follows the ship's place in the set: Medium guns on the four largest ships and Long guns on the smallest. A deck the family cannot fit takes Medium guns.
- The gun switch offers the default battery, carronades on the upper deck, or carronades wherever one fits. Mortars keep their own gun.
- Only the **Promod cut** is offered: for each slot, the upgrades and books
  that are the best at least at one battle effect. Every size variant is
  offered to every hull, so the cut picks the best one.
- Not offered: upgrades that burn your own ship (Fireship, Open Magazine, the
  Phoenix bow figures), Floating Battery and the Christmas items.
- Officer perks are the ones with a battle effect, chosen in the officer
  panel below the ship.
- **Every ship has its own loadout:** wood, guns, upgrades, books and officer
  perks. Prepare them at leisure in the browser's **Captain** tab (Loadouts),
  before joining any server: it offers the Promod set, the same items as the
  lobby, with the same number of slots. A ship that sails in two battle sets
  has the same loadout in both. What a server's rules don't allow on a ship is
  left off there: the lobby says what and why, and your loadout stays as it
  is. On a server that fixes every perk at one level, a perk of any level
  counts as that level.
- **Changes in a lobby are saved.** With the official rules they go to your own
  loadouts, on every server. A server with its own rules gets loadouts of its
  own: the first time you sail with yours, and what you change there is there
  again on your next visit, without touching your own.
- **Every server has the same items.** A server's ruleset can change how
  many upgrades, books and perks a ship takes, how strong an item is, or
  which guns ships come with,
  but never which items there are. The server list names every value a
  server changed, and while you play there your ship screens show its
  numbers.

### Wood

Pick one wood per ship, a pair of frame and planking, in the **Hull** list.
Without a choice a ship sails **Danzic Oak / Danzic Oak**, and so do bots.
Point at one in the Captain tab to see what it changes. Both teams and spectators see it, from the loadout to the
scoreboard, and it is fixed once the round starts. Wood costs no BR and takes
no upgrade or book slot.

| Frame | Planking | Best at |
| --- | --- | --- |
| Riga Fir | Riga Fir | speed, for a weaker hull |
| African Oak | Rangoon Teak | hull hit points |
| African Oak | Danzic Oak | bow hit points |
| Danzic Oak | Danzic Oak | side hit points |
| Danzic Oak | Rangoon Teak | stern hit points |
| Rangoon Teak | Rangoon Teak | armour thickness |
| Rangoon Teak | Danzic Oak | armour repair |
| Rangoon Teak | New England Fir | crew |
| New England Fir | Rangoon Teak | stopping leaks |

## Battle

- **No lingering smoke clouds.** The big cloud that stayed in the air for up
  to 45 seconds after a broadside is gone for everyone. Each gun still
  flashes and smokes as it fires.
- **The clock.** Each ship sunk adds half the time since the previous sinking (the first one counts from the start); ships sunk together share one extension. Struck ships add nothing. For example, if the first ship sinks six minutes in, the clock gains three minutes.
<!-- rules:start -->
- **Starting positions.** Each round starts from a new formation the server draws: line ahead, line abreast, echelon, a block or a loose group, with ships 2 to 3 hull lengths apart and the teams 400 to 800 m apart. The other team gets the same layout mirrored across the wind, so neither side starts upwind of the other. Where in the arena the battle starts is drawn too, from up to eight places the arena pack lists.
- **Daylight.** Every round is fought in daylight. The sun moves between 9:00 and 16:00 and turns back before it sets, from a starting hour the server picks.
<!-- /rules:start -->
- **Winning.** Sinking every enemy ship wins at once. When the clock runs out, the team that lost fewer ships wins; with equal losses, the team that dealt more damage to enemy ships (hull, sails and masts; crew doesn't count), as the scoreboard shows it in whole points. A round with no ship lost, or with equal losses and equal damage on the scoreboard, is a draw.
- **No friendly fire.** Your shots pass through allied ships without
  harming them, and allies who collide do each other no damage.
- **Giving up.** A team concedes when every one of its captains still
  connected votes to, including those whose ship is lost.
<!-- rules:engagement -->
- **Engagement countdown.** Every ship must hit an enemy, or be hit by one, within 180 s. The first countdown lasts at least 300 s from the start, while the fleets close. Once it runs out the ship loses 2 % of its structure every 10 s until it engages again. Hits from allies don't count.
- **Mercy.** A team with no captain left, down to its last ship against 3 or more enemies afloat, gives the round up at once.
<!-- /rules:engagement -->
- **Leaving and watching.** You can't leave while your ship is fighting.
  Once it is lost you can watch a teammate finish the round; your next ship
  comes in the next draft. Players who aren't in the round can watch it
  only on servers that allow visitors (`visitors_watch`); a visitor sees
  every ship.
- **Taking over a bot.** On servers with bots, once your ship is lost you can
  take over a living bot of your team: open the Promod panel and press
  **Take over** on its row. You get the ship as it is, damage included. Its
  kills count for the bot, not for your career. You can't strike its
  colours; leave, watch a teammate or lose the connection, and the bot
  sails it again.
- **Joining during a round.** On servers with bots, a player who joins
  while a round is on needn't wait for the next one: press **Take over**
  on a living bot's row. They get that hull with their own fitting for it,
  where the bot was, and from then on sail it as a captain of the round
  (their kills are their own). The teams' players stay within one of each
  other, so the button may only work on the side with fewer players. They
  stay on that team for the next round.
- **Losing your connection.** Your ship stays in the battle, holding its
  last helm and sails, and only its crew fights back (fires, leaks, pumps).
  Your seat is kept for the whole round: join the server again to take
  your ship back.
- **A round that fails to start** (the battle server stops, a map doesn't
  load) is sailed once more with the same draft. If it fails again, the
  server moves on to the next set.

Battle settings, as shipped (a host can change them in their own ruleset, below):

<!-- rules:battle-settings -->
| Setting | Default |
| --- | --- |
| Sailing model | NOSTALGIA (the game's retired sailing values), heel ×0.5, sail handling ×1.25 |
| Repairs per kit (hull, sails, crew) | 3 |
| Chance of fire | ×0.25 |
| Leaks | ×0.2 |
| Shell flight time | ×1.5 |
| Gun dispersion | ×0.8 |
| Captains per team to start a round | Match: 5, then everyone presses Ready (or 120 s after half are ready); Public: 1 |
| Players on the server | 16 |
| Bots, where a server has them | skill 0.7 of 1, give or take 0.1; each player draws a fair share of them plus one; they aim as well as the player they fight, when that player aims better; their aim is never off by more than 2 % of the range (one sigma); they never repair |
<!-- /rules:battle-settings -->

### Where these numbers come from

The game client carries only part of the battle rules, so some of these
settings scale the game's own values and others scale values we had to
choose ourselves. Those are rough values, set by play, and the first to be
tuned:

- **Sailing:** the NOSTALGIA values are the game's own, from its retired
  sailing model. The heel and sail-handling factors on top are ours.
- **Leaks:** the client has no flooding rules at all, only a stub. How fast
  water comes in, and the factor in the table, are ours.
- **Chance of fire:** whether a shot starts a fire uses each gun's own
  value from the game, times our factor in the table. How a fire spreads to
  other ships and how far a magazine blast reaches are ours.
- **Repairs per kit:** the game's kits hold almost nothing in this mode; the
  full repairs in each kit are ours.
- **Shell flight time** and **gun dispersion:** the game's own values,
  scaled by our factors.
- **Engagement countdown, mercy and the clock** (above) are Promod rules,
  not the game's; their numbers are ours.

What the battle server rebuilds of the game, and what it doesn't, is in
[Battle coverage](Battle%20coverage.md).

## Arenas

Which maps a server rotates through is the host's choice (`maps` in
`server.cfg`). There are 54 arenas, 18 for each battle set: 39 in the
Caribbean, and Santa Catarina, Santos, Guanabara Bay, Baía de Todos os Santos,
Recife and São Luís in the South Atlantic.
Teams don't sail for a nation, whatever the map's history: both fly the
neutral flag, and each captain flies the flag picked under **Captain** in
the server browser: every flag the game has for ships, and 17 of Portugal and
colonial and imperial Brazil that Promod adds, sorted by name.

## PUB, PUG and WAR

Players call the three kinds of game by these names. The rules of a round are the same in all of
them; what changes is who plays and when a round starts.

- **PUB** (public server): anyone joins, and a round starts as soon as each team has
  one captain, so 1 v 1, 2 v 3 and 5 v 5 all play. These servers run the `public` ruleset.
- **PUG** (pick-up game): the players on the server make two full teams of 5, and
  mix the teams up again every round, or whenever they like. The round waits for both teams to be full
  and for the captains to press Ready (see [Rulesets](#rulesets)). These servers run the `match` ruleset.
- **WAR**: a set game between two organised teams or clans, usually arranged ahead and
  played on a private server with a password, on the `match` ruleset.

## Rulesets

Each server runs a **ruleset**, shown in the server list. Two come with
Promod, and they play the same rules this page describes. They differ only
in how a round starts:

- **Public:** a round starts as soon as each team has one captain, so
  anything from 1 v 1 to 5 v 5 plays. Nobody has to press anything before
  the draft.
- **Match:** a formal 5 v 5. The round waits until both teams have 5
  captains, then until every captain presses **Ready**. If anyone joins,
  leaves or changes team, they ready again; the others stay ready.
  <!-- rules:ready-up -->
  One captain can't hold the round up: once both teams are full and at least half the captains are ready, the draft starts 120 s later even if some never press Ready (the host can change this, or set it to wait for everyone).
  <!-- /rules:ready-up -->

A host can also run a ruleset of their own: different values, a longer
clock, other ship sets. The server list then shows it as **modified**, and
selecting the server lists what changed. A ✓ next to the ruleset means the
server reports a shipped ruleset, unchanged, and the master server checked
that report. The master can only go by what the server says: a host who
changes their own server's code still gets the ✓, so it tells you the rules
a server claims, not that its host plays fair.

The server list also greys out servers you can't join: ones on another
Promod version, and ones whose game data comes from another Naval Action
build than your copy.

## Careers

Each server keeps a career per captain: XP from the game's own combat XP
rules, the game's twelve-rank ladder, and rounds, wins, losses, draws, kills,
assists and hull damage. Careers are cosmetic: a rank unlocks nothing, and every captain
drafts from the same ships and upgrades. A career belongs to that server;
your loadouts travel with you.

## Disclaimer 

 Every number on
this page comes from the server's own files (`src/server/data/`,
`src/server/rulesets/` and `server.cfg.example`); `src/server/tools/rules_doc.py` writes it here, and the test
suite fails if they disagree.
