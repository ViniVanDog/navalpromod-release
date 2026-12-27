# Demos

Promod records every battle you sail in. You can watch it again later in the
game, or send the file to a friend.

## Watching one

Open **Demos** in the server browser and press **Watch**. It plays at normal
speed, through the eyes of the player who recorded it: the same camera, the
same aim, the same spyglass, the same chat.

| Key | |
| --- | --- |
| 1 | the recorder's own view |
| 2 | follow a ship; the mouse turns the camera, the wheel moves it closer |
| 3 | free camera: W A S D to move, Q and E for down and up, Shift for faster |
| mouse buttons | next or previous ship, of either team |
| H | hide the bar, or show it again |
| Esc | the game's menu, where you can leave |

You can't pause, skip or change the speed yet.

## Keeping them

Promod keeps your last 50 battles, up to 1 GB, and deletes the oldest ones by
itself. You can change both limits in **Settings**, or turn recording off.

**Keep** protects a demo: it is never deleted unless you delete it. The files
are in `NAPromod/demos` in your Promod folder, the kept ones in
`NAPromod/demos/kept`. To watch a friend's demo, put it in `kept`.

## Before you share one

**A demo shows everything your game showed you.** That means your loadout, your
reloads, your repairs and your team's chat. It does not hold your Steam ID, any
password or the server's address.

## When one won't play

- **Another version of the game:** a demo only plays in the version of Naval
  Action it was recorded with. After a game update, older ones stop working.
- **Cut short:** the game closed in the middle of the battle. It plays up to
  there.
- **Damaged file:** it can't be read.
- **It ends early:** a file that holds far more at once than any battle is
  stopped, so that it can't freeze your game.

## As evidence

During the battle your game tells the server a fingerprint of your demo, and the
server signs it. A demo that somebody changes afterwards no longer fits. A
fingerprint says nothing about what is in the demo.

For the demos in `NAPromod/demos/kept`, which is where friends' demos go, the
**Demos** page shows what became of that when you point at one:

| It says | |
| --- | --- |
| as recorded, signed by … | not one byte has changed since the battle, by the word of a server you have played on |
| signed with a key you have never met | as above, but anyone can make a key: ask the server's host whether it is theirs |
| no server vouches for all of it | the game closed in the battle, the server can't sign, or somebody took the signature off |
| **Changed after the battle** | don't trust it |

A signature can't show that the game that recorded the demo was an honest one.
When something looked wrong, keep your demo and ask another player for theirs:
[Demos as evidence](../hosts/Demos%20as%20evidence.md) says how to compare them
and what that can prove.
