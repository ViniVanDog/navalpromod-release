# Demos as evidence

When somebody says "that player cheated" or "that server cheated", demos of the
same battle can be held against each other. Every player's game records its own
([Demos](../players/Demos.md)), and your server can record one too.

## Recording on the server

Off by default. In `server.cfg`:

```ini
[demos]
record = on
most = 100
megabytes = 2048
```

Each round becomes one file in `state/demos/`: everything the server sent to
each player and everything it received from them. The oldest go first once there
are more than `most` battles or `megabytes` (0: no limit). Files you move to
`state/demos/kept/` are never deleted. If the disk is slow or nearly full the
recording stops and the battle goes on.

The file holds both teams' chat, loadouts and orders. Keep it to yourself and
hand out one player's side of it instead, below.

## The server's signature

Whether it records or not, your server vouches for the players' demos. While
they play, every game sends it a fingerprint of the demo it is making, about
every 15 seconds, and once more for the whole file when the battle is left. The
server signs each one with the time it came and sends everybody's back, and
every demo keeps them. Change one byte of a demo later and it no longer fits
what the server signed. One demo is enough to see it.

There is nothing to set up. At its first start the server makes a key of its
own, `state/demo.key`, and writes the key's short form to its log:

```
demos are signed with the key 1a2b-3c4d-5e6f-7a8b
```

- **Give the short form out**, on your site or in your `motd`. Anybody can sign
  a made-up demo with a key of their own, so a signature is only worth something
  to somebody who knows which key is yours. It is also in
  `http://your-server:27960/promod/info` as `demoKey`.
- **Keep `demo.key` to yourself.** Whoever has it can sign false demos in your
  server's name. If it gets out, delete it and restart: you get a new key, and
  demos signed with the old one prove nothing any more.
- **Keep it in your backup.** With a new key, players' games no longer know your
  server's older demos.
- Several servers of yours can share one key: copy the file, between servers on
  the same kind of system (Linux or Windows).

A Linux server you built without OpenSSL can't sign and says so in its log. The
fingerprints still go round then, and two or more demos can be compared.

## Checking

You need Python 3.9 or newer, and one demo or more of the same battle: from
players, from the server, or both.

```
cd server
python3 tools/demo_check.py --key 1a2b-3c4d-5e6f-7a8b ana.napdemo
python3 tools/demo_check.py --key 1a2b-3c4d-5e6f-7a8b ana.napdemo bea.napdemo state/demos/2026-12-26_201500_1a2b3c4d.napdemo
```

It ends with `nothing contradicts` or the number of contradictions. When it adds
`but nothing vouches for …`, that demo proves nothing: it may have been changed.
Without `--key` it can only say which key signed the demo, not whether that is
the server's.

The things it looks at:

- **Was a demo changed after the battle?** It must fit every fingerprint the
  server signed, in it and in the other demos.
- **Was it told of in time?** The server signs when each part was told. A part
  told of late could have been changed before, and is named.
- **The server against a player.** What the player's demo says it received must
  be what the server's says it sent, byte for byte, and the player's orders
  must be the same in both.
- **Two players against each other.** The position of every ship is the same
  message for everyone, so two demos must show the same.
- **The guns.** With every order the game says where the guns are and where the
  player looks. An unchanged game turns guns only to where the screen aims. Guns
  that went elsewhere were turned by something else. The server doesn't let such
  shots go where they were meant to, but the attempt is in the demo. The player's
  own demo is enough for this, and the best one to have: it also holds the
  pictures the player saw, and the server's doesn't.

## What it proves, and what it doesn't

| Somebody… | Caught? |
| --- | --- |
| edits, cuts, swaps or mixes demos after the battle | Yes, with that demo alone |
| takes signatures out of a demo | It is named as one that nothing vouches for. Another demo of that battle can show the rest |
| signs a made-up demo with a key of their own | Yes, with `--key`. The game shows it as signed with a key it has never met |
| records two demos of one battle, a true one and another | Yes, the second one alone |
| is a host who edits the server's demo, or signs or sends something false | Yes, with the demos of the players it was told to |
| sent impossible orders (a changed game) | The orders are in the demos, unchanged. Whether they are suspicious is for a person to judge |
| recorded something false *during* the battle (a changed game) | Only with another demo of that battle: the server's, or another player's |
| is a host whose server breaks the rules it names | Not by comparing: all demos agree. `fair_play.py` holds the battle against the rules, below |

A signature says that a file has not changed since, not that the game wrote the
truth into it, and the key is the host's own. So:

- **Set `record = on`** if you want to settle disputes: the server's own demo has
  everything it sent and received.
- **Ask for more than one demo**, and for the player's own.
- **One word against another stays that**, when only one player and the host
  disagree. The tool can't see through players and a host who all agree on a lie.
- **When the game crashed or lost the connection**, nothing vouches for the last
  seconds. The tool says how many.

A game played offline, or on a server a player runs, is signed with that
player's own key: it proves nothing to others.

The server also measures every aimed shot against the perfect one and writes a
line for each captain to its log at the end of a battle:

```
Aim accuracy: Ana shots=31 median=3.2% of range, 24 aimed: along 0.4% +-2.2%, across -0.3% +-1.4%
```

A line that begins with `Aim to look into` names a captain whose guns were laid
more exactly than people manage. It is a reason to watch that captain's demo,
not a proof, and its absence proves nothing either.

## Did the server play by its rules?

With every signature the server also names the rules of the round and the ship it
gave that player. `fair_play.py` works out from them what could happen in the
battle, with an unchanged battle server, and names what couldn't:

```
python3 tools/fair_play.py --key 1a2b-3c4d-5e6f-7a8b ana.napdemo
```

A demo that was changed after the battle says nothing of the server and is not
judged. `--key` is the server's key, as above: without it, somebody could change
their demo, sign it with a key of their own and blame the host.

It needs a battle server you trust: one you built yourself or took from the
official download, not the one of the host in question. Say where it is with
`--battle-server`, if it isn't in its usual place.

| What it looks at | For the player whose demo it is | For the others in it |
| --- | --- | --- |
| Rules | Are they the official ones, if the server says so? Did they stay the same all round? | |
| Ship | Did the player get the ship the server says they got, with no more in it than fits? | |
| Shots | Were they fired as they were ordered? | Not known: only the server's demo has their orders |
| Balls | Did every gun send its ball, within the spread and at the right speed? Did each fall where the server had settled it before the battle? | Not known: no game is told of others' balls |
| Hits | Did each fly to where it struck, go through or bounce, and do the damage the rules give? | Only: could all guns together have done this much? |
| Reload, speed | Against the player's own ship | Against the best ship anybody could have fitted out, because upgrades of others are secret |

So **the demo of the player who gained by it shows the most**, and the demo of
one who suffered shows less. In the server's own demo it looks at everybody in
turn, but only at orders, reload and speed: what the server signed about rules
and ships is in the players' demos.

### The luck of the shots

Where a ball falls within its spread is chance. The server draws it from a
secret, a new one for every round, made before the battle. It shows a
fingerprint of the secret from the start, signed into every player's demo, and
the secret itself once the round is over. With both, `fair_play.py` works out
where each ball had to fall, and names the balls that fell elsewhere.

There is nothing to set up, and the spread is what it always was.

- **Who left early** has no secret in their demo, because the round was still
  going. It is in the demo of anybody who stayed, and in every demo of the next
  round: give both to the tool. It is also in the server's log, after
  `can be checked`; give it with `--secret`.
- **A server that keeps the secret back** after a round is named.
- **A round that was broken off**, by a restart or a crash, never shows its
  secret and can't be checked.
- **Servers older than this** settle nothing beforehand. The tool says so and
  judges by averages. That is no sign of cheating.

It proves that the server couldn't change a shot's luck once the battle had
begun, for anybody whose demo you have. It doesn't prove that the secret itself
was left to chance, that the host told nobody of it, or that the battle's other
chances (the crew lost, fires, leaks and masts) were fair.

The tool finds what the rules rule out, not every favour. A small advantage, above
all to somebody whose demo you don't have, or in a short battle, can go unseen.
When it finds nothing, nothing contradicts the rules; that is not a word on
whether the host is honest.

A server that changes a shot is not always the liar: it does so too when a game
lies about its aim. `demo_check.py` tells which of the two it was.

## Watching one player's side

```
python3 tools/demo_check.py --take Ana state/demos/2026-12-26_201500_1a2b3c4d.napdemo ana-side.napdemo
```

Put the new file in `NAPromod/demos/kept` and it is in the game's Demos page.
It shows what the server sent Ana, with Ana's **aim** on the water: the arc of
fire as Ana's game reported it to the server with every picture drawn, with the
side, how far the guns had turned and their height, and the helm and sail orders
on the panel. You follow ships or fly free: the view is not the player's own.
The spread of the guns is not in it, because no game sends it; your game works
it out again. For the player's own eyes you need their own demo.

The aim is what the game *said*. The server doesn't let the guns turn faster
than they can, and fires every shot from where it has the guns. So a changed
game's shot can have gone elsewhere than the arc shows.
