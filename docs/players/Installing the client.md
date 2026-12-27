# Installing the client

You need Naval Action from Steam. Promod never changes the Steam folder: it
plays from its own copy.

> [!IMPORTANT]
> Install from the **normal, up-to-date Naval Action** in your Steam library,
> **not the Nostalgia client**. Promod sails with Nostalgia-style handling, but
> it runs on the current game; the installer refuses any other version.

Before you install:

- let Steam finish updating Naval Action;
- in Steam, right-click Naval Action, then **Properties**, then **Betas**, and
  make sure no beta is chosen;
- if the installer says "this Naval Action is not the version Promod knows", it
  found another version, or the game's files are damaged. Check the two points
  above, then use **Properties**, **Installed Files**, **Verify integrity of
  game files** and run the installer again. With more than one copy of the
  game, name the right folder with `--game` (see
  [Installer options](#installer-options)).

1. Download the installer for your system from the project page:
   `promod-install-win-x64.exe` for Windows, or `promod-install-linux-x64` for
   Linux (you play through Proton).
2. Run it. It finds Naval Action in your Steam libraries by itself.
   - **Windows** may say "Windows protected your PC", because the installer has no
     paid Microsoft signature. Click **More info**, then **Run anyway**.
   - **Linux:** open a terminal in the folder you downloaded it to and run
     `chmod +x promod-install-linux-x64`, then `./promod-install-linux-x64`.
3. Confirm the language it found with Enter, or type the number of another one.
   Promod's own screens use it too.
4. Choose whether Promod may update itself. You can change this later in the game
   (see [Updates](#updates)).
5. Wait for the bar to reach 100%. It copies the whole game, so this can take
   several minutes.
6. Start the game from the new **Naval Action Promod** shortcut on your desktop
   (Windows), or as shown under [Linux](#linux).

The installer makes a separate copy of the game in `Games\NavalPromod` on Windows or
`~/Games/NavalPromod` on Linux. Your Steam install is left as it is. The copy's files
are its own, so a Steam update never changes them: the copy keeps playing the
game build Promod knows. The copy needs as much free space as the game
unless your disk can clone files (on Linux, btrfs or XFS; on Windows, a Dev Drive or
ReFS), where it takes almost none. With too little free space the installer shares
the files with Steam's folder instead and says so.

Running the installer again checks the copy against Steam's folder and repairs it:
missing or damaged files are taken again, and files still shared with Steam's
folder become the copy's own. If Steam has a new game build that this installer
knows, the copy is made again from it in the same folder, keeping your profile,
fittings, settings and any files of your own you put there. A build this installer doesn't know yet is left alone: the
copy keeps the build Promod knows (see [When Naval Action updates](#when-naval-action-updates)).

How a round plays (draft, loadout, battle, careers) is in
[Game rules](Game%20rules.md).

## Installer options

You don't need any of these for a normal install. Add them after the installer's name
in a terminal:

- `--game <folder>`: where Naval Action is, if the installer can't find it.
- `--target <folder>`: where to put the Promod copy.
- `--no-shortcut`: no desktop shortcut.
- `--yes`: ask nothing (automatic updates stay off, and Promod follows the game's
  language).
- `--workers N`: on Linux the installer limits the game's background workers to 4,
  which keeps the frame rate up under Proton. This sets another number.
- `--no-engine-patch`: leaves out the installer's frame rate fixes for the game engine.
- `--no-link`: leaves `navalpromod://` server links as they are (see
  [Server links](#server-links)).
- `--remove-link --target <folder>`: takes the server links away from that copy.
- `--share-files`: shares the game's data files with Steam's folder (hard links:
  no extra disk). A Steam update then changes them in the copy too; the game warns
  you, and running the installer again repairs the copy. Updates keep this choice;
  running the installer yourself without it gives the copy its own files.
- `--allow-unknown-build`: installs on a Naval Action build this installer doesn't
  know, at your own risk. Promod may not work on it, only the frame rate fixes it
  can find safely are made, and servers on the build Promod knows refuse you.

What it did is written to `NAPromod/install.log` in the copy. What the installer does, step by step, is in
[Architecture](../devs/Architecture.md#the-installer).

## Linux

Add `Client.exe` in the copy to Steam as a non-Steam game and run it with
Proton (GE-Proton works); the installer prints the exact path. Keep Steam
running for servers with Steam checks.

## Connecting to a server

1. Launch the prepared copy: it opens on the server browser. It plays
   Promod only; for the standard game, start Naval Action from Steam as
   always (the copy never changes it).
2. Under **Captain**, set your nickname and flag, and on the same tab your
   loadouts: wood, guns, modules, books and officer perks for each ship.
3. Under **Servers**, double-click a server to join it (or point at it and
   press **Join**). The star at its left makes it a favourite, yellow when it
   is one; **Favourites only** hides the others. The flag is the country the
   server is in, drawn with the flags you can pick (its two letters when
   there is none). **Refresh** asks the masters again. A server you joined
   before shows while it answers, also when no master lists it. To join by
   address, fill in **Direct connect** at the bottom with the address and
   password your host gave you.

## Offline / LAN

The **Offline / LAN** tab runs a battle on your own computer, against bots
or not, and anyone on your network may join it. A Hamachi or Radmin VPN
network counts as your network. It shows up by itself in
their server list, marked *on your network*, a few seconds after it starts;
**Direct connect** with the address the tab shows works too, for a network
that doesn't pass the announcement on (some guest or office Wi-Fi keeps
devices apart, and a firewall can drop it). A friend who joins during a
round can take over a bot's ship at once. Nobody joins from the internet, password or not. The password is
optional. With no network it still runs, for you alone. The first time, Windows may
ask to let `promod-server.exe` and `promod-battle.exe` through: allow
private networks, or friends can't join (you still can). For Hamachi or
Radmin, allow public networks too: Windows usually treats them as public.
Promod still refuses anyone from the internet. The game itself
listens for games on the network (UDP port 27955): Windows may ask about
Naval Action once too; without it you won't see others' games in the
list, and can still join them by address.

Choose the ships and the map, then **Start the battle**. The server runs
until you press **Stop the server** or close the game. It is never shown in
the server list; for a public server, see
[Hosting a server](../hosts/Hosting%20a%20server.md). Its careers and its log
are in the copy's `NAPromod/local`.

The other parts of the page change the battle: its size from 1v1 to 25v25,
bans and picks or a free pick, how many ships of each rate, the usual guns,
and which upgrades, books and perks players may fit. **Copy settings** puts
all of it on the clipboard as one line of text to send to a friend, who
presses **Paste settings** on the same page. Your password, port and allowed
networks are not in it.

### Play with friends over Hamachi or Radmin VPN

1. Everyone joins the same network in Hamachi or Radmin VPN.
2. One of you starts the battle in **Offline / LAN**.
3. The others look for it in their server list. If it isn't there, press
   **Copy the address**, send it to them, and they paste it in **Direct
   connect**.

ZeroTier and Tailscale work too, but the game may not show up in the list
by itself: use the address. If another VPN's players are refused, put its
network in **Other networks that may join**, on the **Server** part of the
page, such as `30.0.0.0/8`.

### Change the rules of your own game

The page has every setting a server host has, in parts: **Rounds**, **Teams
and draft**, **Guns**, **Battle**, **Bots**, **Item strength** and
**Server**.

- An empty box shows the usual value in grey. Type in it to change it, and
  empty it to go back.
- **Teams and draft** has ready battle sizes from 1v1 to 25v25, or set your
  own number of ships of each rate. Each battle set (Line, Frigates,
  Coastal) has its own.
- The size is the most players a team can have, not how many you need. With
  bots on, you alone are enough and bots sail the rest. With bots off, a
  battle starts once each team has a player, and only ships with a player
  sail. To wait for more, change **Players each team needs to start**.
- **Guns** changes the guns ships come with.
- Your changes are kept for the next time, except the password. **Back to
  the defaults** drops them all.
- To change something while the server runs, press **Stop the server**
  first.

What each setting does is in [Rulesets](../hosts/Hosting%20a%20server.md#rulesets).
If the server doesn't start, the page says why. Loadouts you
change in a game with changed rules are saved for your own games only. Friends need the
same version of Promod as you to join.

## Settings

**Settings**, at the top of the browser and in the battle panel (F8), changes
the graphics quality, resolution, window, V-Sync, FPS limit, sound and
language. Key bindings and the finer graphics options are in the game's own
options, in a battle: **Settings**, then **Key bindings and all options**.

## Server links

A link such as `navalpromod://203.0.113.7:27960` opens the game and offers
to join that server, as `cod4x://` links do for CoD4X. Chat apps such as
Discord don't make those clickable, so hosts post the invite page instead:
`https://navalpromod.org/join/#203.0.113.7:27960`. Clicking it opens the
page, which opens the game. The **Join** button beside each server on the
website's server browser does the same.

- The game always asks first: **Join** or **Cancel**, with the server's
  address shown (and a warning when it is on your own computer or network).
- A server with a password shows a password box in the same window; a wrong
  password asks again. A link never carries a password.
- If the game is already open, the link brings it to the front and the
  question appears there. If you are on another server, a line at the top
  offers **Leave and join**; in a battle the link waits until you leave it.
- A link is good for 10 minutes: one you clicked yesterday never joins today.
  While the question is open, another link is ignored: cancel, then click it.
- To share a server, select it in **Servers** and press **Copy invite link**,
  then paste it in Discord or a chat.

The installer sets the links up for your own account, nothing system-wide:

- **Windows:** `NAPromod\promod-join.exe` in the copy, registered under
  `HKEY_CURRENT_USER\Software\Classes\navalpromod`. The browser asks
  whether to open "Naval Action Promod server" the first time.
- **Linux:** `NAPromod/promod-join.sh` in the copy, with a desktop entry
  (`~/.local/share/applications/navalpromod-join.desktop`) made the default
  for `navalpromod://`. The game runs through Steam and Proton, which the
  link can't start: it shows a notice, and the game asks to join once you
  start it (or switch to it) within 10 minutes.

The newest install takes the links. `--no-link` leaves them where they are;
`--remove-link --target <folder>` takes them away from a copy.

A link can only name a server: a host name or IP address and a port, nothing
else. The handler refuses anything more (a path, a query, a password, spaces
or quotes) and never puts the link on the game's command line: it writes the
address alone to `NAPromod/join-link.txt`, and the game checks it again
before asking you.

## Updates

Promod releases are few and far between. When one is out, the server browser
opens a window you have to answer: "Promod X is out", with the release
notes, whatever you chose. Close it and the blinking "Promod X is out"
button at the top of the browser opens it again. Servers that haven't
updated yet show "outdated" in the list.

With **Automatic updates** on (the installer asks once; the tick box at the
top of the server browser changes it any time, and asks you to confirm
before it turns on):

- the game downloads the new installer in the background and checks it
  against the release's list, which the Promod project signs: a download
  that doesn't match, or a release signed by anyone else, is thrown away;
- it then asks **Install now** or **Later**. Nothing is installed without
  that click, and never during a battle. Install now closes the game,
  patches your copy again in its own window (your profile, fittings and
  engine settings are kept) and starts the game again. What it did is in
  your copy's `NAPromod/update/install.log`. Later asks again at the next
  start;
- if Naval Action itself was updated, the new release is for the new game
  build: the browser says so, and you run the new installer from its
  download. It makes your copy again from Steam's folder, keeping your profile
  and settings.

With it off, update by downloading the new installer from the project page
and running it: it patches your existing copy again.

Promod is free software (AGPL 3.0) and comes with no warranty.

### When Naval Action updates

Nothing changes for you at first: your copy keeps the game build Promod knows
and keeps playing on servers. Steam's own Naval Action has the new build, which
Promod servers don't take until there is a Promod release for it.

When that release is out, update Promod (above). Its installer sees the new build
in Steam's folder and makes your copy again from it, in the same place. Servers
update at their own pace: the browser shows a server on another build as
"other game build" until it does.

## Language

Promod's screens use the language you confirmed in the installer. The game's own
texts keep the language set in Naval Action. If you later change the language in
the game's options, Promod follows that one. To pick again, use **Settings**.

## Your profile

Your nickname, flag, favourites and each ship's loadout (in the browser's
Captain tab) are saved in the copy's `NAPromod/profile.json`. Loadouts you
change on a server with its own rules are saved there too, for that server only
(the last 50 servers; it is known by the address you join it by). Each server keeps its own careers and
results.

In Loadouts, the lists on top of the ship pick its rate, the ship and its wood;
the list under its numbers picks its guns.
Every ship has its own loadout. Click a slot to choose a module, a book or a
perk for it. Point at one in the list, or at a wood, to see what it would change
on the ship, green for better and red for worse, and click to pick it. The × empties a slot. Some perks work only in battle and change no
number on the ship; what they do stands under their name.

On servers without Steam verification you are known by your client key,
a random key kept in `profile.json`. A key saved by an older client is
replaced once by a random one and kept as `retiredKey`. Servers that
check keys already see every player as new after this update, so this
costs no career. The key itself never leaves your PC: each server gets its own
key made from it and the server's address as you joined it, so no server
can pass as you on another. Joining the same server by another name or
address (its IP instead of its name) makes you a new player there. To keep
your careers on a new PC or after deleting `profile.json`, copy the `key`
line from the old `profile.json` into the new one. Treat that line like a
password. Deleting that line while the game is closed makes a new key at the
next start: on servers without Steam verification your careers then start over.

The master servers the browser asks are the `masters` list in the same file
(addresses starting with `http://` or `https://`; change it while the game is
closed). The default is `https://master.navalpromod.org`. An empty list (`[]`)
asks none, and leaves Direct connect and your favourites.

Your Steam ticket goes only to servers that say they verify Steam, and is
cancelled a few seconds after the join.

Servers can offer an encrypted (TLS) lobby port. The client switches to it
by itself once it has worked, and from then on remembers the server's key
(in `profile.json`, under `tls`). If that key ever changes, the client
refuses the server and says so. If the
server's host says they replaced the key, unfavourite the server once to
forget the old one. Official servers get their keys from the signed update
instead. The project's master server has a public certificate, which the
client checks as a web browser does; if your PC's date is wrong, that check
fails and the browser says so.

On Windows the installer lets only your account, SYSTEM and the
Administrators change a new copy's folder, so other accounts on the PC
cannot change the game or a downloaded update.

## Uninstall

Run the installer with `--remove-link --target <copy>` (or leave it: a link
to a copy that is gone only shows an error), then delete the copy's folder
and the shortcut. The Steam install is untouched.
