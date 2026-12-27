# Architecture

```
 player's PC                                      host (Linux)
 ┌──────────────────────────────┐                ┌───────────────────────────────┐
 │ NavalPromod copy of the game │  HTTP (TCP)    │ promod-server (C++ lobby)     │
 │  Assembly-CSharp (patched)   │ ─────────────► │  lobby, draft, loadout,       │
 │  Promod.Client.dll (loader)  │  /promod/*     │  sessions, bans, careers      │
 │   browser, Captain, panel    │                │  writes the round's roster    │
 │   arena terrain              │  RakNet (UDP)  │                               │
 │  stock battle code           │ ─────────────► │ promod-battle (C++, RakNet)   │
 └──────────────────────────────┘  same port     │  the whole battle, authority  │
            │                                    └───────────────────────────────┘
            │ GET /v1/servers                              │ register, heartbeat
            ▼                                              ▼
                   master server (master.navalpromod.org, private code)
```

## Server (`src/server/`)

- `lobby/` (`promod-server`, C++17) is the only TCP listener
  ([HTTP protocol](HTTP%20protocol.md)) and the one releases ship. It runs
  the round: seats → bans → picks → loadout → battle → results, then the
  next battle set and map. How it plays comes from the host's
  [ruleset](#rulesets). Releases include an encoded data pack decoded at startup;
  developers can instead extract `gamedata/` with `tools/prepare.py`.
- `promod_server/` holds the Python modules the tools use: game data
  readers (`game/`), the data pack, rulesets, the draft and class rules.
  The lobby itself is C++ only.
- For each round the lobby writes a **roster** (ships, captains, fittings, perks,
  teams, generation) and the battle listener `native/bin/promod-battle`
  plays it: sailing (NOSTALGIA table by default), gunnery, damage, leaks,
  fire, repairs, surrender, results. The listener writes a result file
  stamped with the round's generation; a stale result is ignored.
- The battle server rolls every shot's spread and flies every ball; a
  client only sends its aim, and the server checks that too. Every helm
  message says which side is being turned, its angle and height, and where the
  captain looks (the client's `GunAim`, `AimReport`; the stock game reports only
  the mortars), and one more goes out just before a shot or when the full
  broadside keys are pressed. The server moves the guns itself (`CaptainGuns`,
  `captain_guns.h`): only toward the look and at the guns' own speed. Every shot
  leaves from there: its angle, and its range from the guns' height with the
  game's own arithmetic (`zone_distance_at`, muzzle heights from
  `extracted/combat/muzzles.txt`). What the shot itself asks for is corrected to
  that, and a client that reports nothing fires level and straight out. How
  settled the guns are is kept by the server too (`GunSpread`). `Eyesight` holds
  the look against the picture drawn, and a demo keeps both (`demo_check.py`).
  Single shots keep to the hull's `SHIP_SINGLE_SHOT_COOLDOWN` (1 s).
- What other players are not sent: a ship's upgrades, books and officer perks,
  its repair kits left, crew focus and crew effects, its leaks and the water in its hull, its
  guns' reload and ammunition, and the path of each ball it fires (their game
  draws the broadside from the shot itself). Hit points raised by upgrades go
  out on the plain hull's scale, so the bars are right and the bonus isn't
  shown, and masts as one share of them all, as the game shows them, not which
  section is about to fall. Sails go out as they are set, never as ordered.
  Still sent, as one total with no item named: armour thickness, wood,
  and the guns' penetration and spread; other clients draw bounces and
  broadsides from them (`shown_modifiers`, `local_battle.cpp`). Spectators
  aboard get the same, plus the water gauge and the balls' paths.
- A hull no captain claims is left out unless `[server] bots = fill` seats a
  bot captain in it (below); a captain's uncontrolled ship keeps its helm.
- State in `state/`: careers, settled rounds and rotation (SQLite), plus
  `bans.json`. Each ship's loadout (wood, guns, modules, books, officer
  perks) stays in the client's `NAPromod/profile.json`; the server validates
  it and holds it only for the session. Servers never write it: the client
  takes over only what the player changes in the lobby of a server with
  unmodified rules (`Profile.Learn`). The Loadouts (Captain tab) offers the
  official Promod set, `src/client/loader/official_loadouts.json`, embedded
  in the loader; the lobby's own rules code writes it (`promod-server
  loadout-pool --write`) and the `loadout-pool` test fails when it falls
  behind the rule files.
- Rulesets change values and can turn items off, never add any: `ruleset.json` holds the format,
  sailing and battle values, optional timers and engagement numbers, values
  per battle set (BR limit, bans, upgrade/book/perk slots) and item values
  (a factor per item effect). The rule files in `data/` can't be replaced.
  Item values follow Quake's rule: the lobby writes them into the roster
  (`#item <id> <EFFECT> <factor>`), the battle server scales those effects
  on every ship, and the state's `itemScales` lets clients show the same
  numbers (`ItemScales.cs`); a client never decides them.
- Host commands on 127.0.0.1 (`promod-server admin …`).
- Optional `steam_bridge/` checks Steam tickets with Valve.
- The lobby registers with the masters in `[master] urls` and keeps the
  listing alive with heartbeats (`lobby/web.cpp`).

## Rulesets

A ruleset is everything that decides how Promod plays, picked with
`[server] ruleset` (`lobby/ruleset.cpp`; `promod_server/ruleset.py` reads
the same files for the tools). Each is a folder `rulesets/<id>/` with a `ruleset.json`:

- `format`: `minPerTeam` (1–25, at most the largest `teamSize`), `readyUp` (the draft waits until every
  seated captain sends `ready`), `roundMinutes`, `intermission`;
- `sailing`: `model`, `heelScale`, `sailRateScale`;
- `battle`: `floodingScale`, `leakRepairScale`, `leakRepairStopped`, `cannonFlightScale`, `cannonDispersionScale`,
  `fireChanceScale`, `repairUses` (passed to `promod-battle` as flags).

- `sets` (optional), per battle set: `teamSize`, `shipsPerRate`,
  `copiesPerShip`, `pickMode`, `teamCap`, `brSpread`, `bansPerTeam`, `guns`
  (families by rate, used by `Promod::gun_families`) and the item slots. `draft_with_values` puts them into the draft rules; when
  `shipsPerRate` changes the rates, the set's own three stay in `places`,
  which decides guns, slots and bans (`place_index`). `DraftValidator`
  counts the legal teams by rate and BR instead of listing them, so any size
  up to 25 is quick. `lobby/tests/fixtures/standard_drafts.json` holds
  drafts made by 0.1.1: the standard sets must still draft the same.

Every key is required and range-checked (the listener's own limits); an
unknown key is refused. The rule files (`draft_rules.json`,
`class_rules.json`, `gun_families.json`, `nostalgia_sailing.tsv`) are read
from the ruleset's folder when it has its own copy, else from `data/`
(`rule_file()`). A host keeps their own rulesets in `[paths] rulesets`,
searched before the shipped `rulesets/`. `server.cfg` keeps only how the
server runs (name, ports, password, limits, maps); a server.cfg that still
has a setting that moved is refused at start, naming its new place.

Four keys of `draft_rules.json` don't change how a draft plays; the lobby
checks them on load (`load_rules`, `lobby/draft.cpp`) and the rest is fixed
in code:

- `pickOrder`: must hold five picks per team, but is not used. Each team's
  players pick in an order drawn at random, and both teams pick at the
  same time (`RoundDraft::picking`, `tick`).
- `distinctBans`: must be true. A ship can't be banned twice, nor the ship
  the other team has nominated in the same round (`ban_feasible`), whatever
  the value.
- `sharedBansPerTeam`: must be 1. It is the ban count only for a set with
  no `bans` block of its own (with `banPool`); every shipped set has one.
- `crossTeamMirrors`: not read. Both teams may always pick the same ship;
  a team can't take one ship twice.

The Python draft module the tools use (`promod_server/drafting.py`) still
reads `pickOrder`, so the key stays.

Shipped: `public` (1 per team, no ready-up) and `match` (5 per team,
ready-up). Bots are a server setting, not a ruleset: `[server] bots = fill`
seats a bot captain (the battle server's ship AI, `bot_*` in
`native/local_battle.cpp`) in every drafted hull nobody claims. The bots'
code is public by design, so no part of it turns what a client sees into an
aim a client could send: a bot sends the server an intent (a side and an
enemy, `BotVolley`), never an aim, and the server resolves it with a
bot-only shot model (`resolve_bot_aim`) from what only the server holds:
the enemy stepped ahead on its captain's own helm, sail and yard commands
(`server_lookahead`; clients get positions, headings, speed, the rudder's
angle, sail level and yard angles, never the commands) and an error drawn
from the server's own random stream. The shells fly the same physics as a
player's, so every client draws them where they land, and the resolved FIRE
passes the same aim checks as a player's (`enforce_aim`).

A bot steers clear of other hulls (`bot_collision_cost`) by following each
course it could take 48 s ahead, with the time its own hull needs to turn,
against where every other hull will be. Each ship takes up its whole length
with the bowsprit and its beam (`ship_reach`), and a bot wants 10 m of water
plus a tenth of both hull lengths between them. Foul of another ship, it
stops sailing for its enemy and works free (`plan_bot_break_away`): it tries
going astern with the sails aback and the jibs furled, swinging, and drawing
ahead on the server's own motion model, and holds the quickest way out until
it has 12 m of water. It reads nothing of the others but where they are and
how they move, and gives only commands a player has: sail, jibs, rudder and
yards. `native/tests/bot_sailing.sh` steps whole battles without the game's
data and tests both; with `--measure` it prints collisions, time stuck,
broadsides and CPU, to compare two versions by.

The ruleset hash is SHA-256 over sorted lines `name\0sha256(file)\n` for
`ruleset.json` and each rule file used, with CRLF read as LF. Raw bytes, so
both lobbies compute the same hash without sharing a JSON writer.
`rulesets/official.json` records each shipped ruleset's hash, values and
file hashes; `python3 src/server/tools/ruleset.py --write` regenerates it
and `--check` (in `test_all.sh`) fails when a ruleset or a rule file in
`data/` changed without it. A server reports `ruleset {id, label, hash,
modified, changed}` in `/promod/info`; the master compares the hash with its
own copy of `official.json` and alone decides `official`.

## Versions

Four numbers, each checked where it matters:

- **Game build**: SHA-256 of the pristine `Assembly-CSharp.dll`. The patcher
  and installer accept only the known one; `gamedata.pak` records the one it
  was made from; `/promod/info` and the join carry it, and a mismatch is
  refused (`code: build`).
- **Protocol** (`kProtocol`, `Version.Protocol`): the HTTP join and lobby
  shape. Bumped when a client and server of different versions would
  misunderstand each other.
- **Release version** (`0.1.3`, `/promod/info` `version`): what hosts and
  players download. Shown, not checked; updates (below) compare it.
- **Ruleset hash**: which rules a server plays (above).

The client also guards its copy. Its files are its own (clones or copies),
so a Steam update never reaches it. A copy that shares files with the Steam
install (hard links: `--share-files`, a disk with too little room, or a copy
from an older installer) has them listed with size and time in
`NAPromod-copy.json`, and the loader warns when one changed (Steam rewrote it
in place). The manifest also records the Steam folder the copy came from, its
game build, the game's files and whether the player chose `--share-files`
(format 2), which an update reads to repair the copy.

## Releases and updates

`src/tools/release.sh` builds the files, then `src/tools/sign_release.py`
writes `release.json` (version, protocol, game build, date, notes, and every
file's sha256 and size) and signs it with the project's release key (RSA
3072, PKCS#1 v1.5 over SHA-256: the game's Mono has nothing newer). The
private key stays on the maintainer's machine; the public half is
`src/server/release-key.pub.pem` and `src/client/loader/ReleaseKey.cs`. A
master given the folder serves it (`/v1/release`, `/v1/download/<name>`)
and tells lobbies `latest` in its replies. Signed with `--download-base`
(`PROMOD_DOWNLOAD_BASE` in `release.sh`), the manifest also gives each file's
address in a GitHub release; clients and servers download from there first
and from the master when that fails or the bytes don't match ([Master server
protocol](Master%20server%20protocol.md#releases)).

- **Client:** `Updater` asks the masters at start and every 6 hours outside
  battle; `UpdateChecks` (no Unity, no crypto library: plain modular
  exponentiation, tested against .NET's RSA and openssl) verifies the
  signature and that the version is newer. Every player sees the notice;
  with automatic updates on (`NAPromod/update.json`, asked by the installer)
  the installer is downloaded, checked, and run with `--update` only when
  the player clicks Install now (started through the shell, in its own
  window: started as a plain child process under Proton it never updated
  the copy, and left no trace; it logs to `NAPromod/update/install.log`). A release from another game build is never
  installed this way.
- **Server:** `lobby/update.cpp` reads `latest` from the master
  (`[update] auto`, default `notify`): a log line, `updateAvailable`, `admin
  version`, and a battle-chat line through the battle server's `say`
  command. With `on` (Linux), once the release is `delay_days` old and
  nobody is seated, `tools/update.sh` checks the signature with openssl,
  downloads and checks the archive, unpacks it over the install, and the
  lobby exits 75 for its service to restart it.

Nothing is fetched from anywhere but the configured masters, and nothing
runs that the project's key did not sign.

## Client (`src/client/`)

- `patcher/` (Mono.Cecil) changes a few stock methods of the copy's
  `Assembly-CSharp.dll`, each checked for its expected shape, and refuses
  an unknown build:
  - `ClientApplicationStateManager.Start`: attach the loader;
  - `LoginUUI.Start`: opens the server browser; the rest of the stock
    `Start` (shard list, Steam login) is taken out;
  - `BackendBattleAdapter.DoLeaveBattle`, `BackendMonitorAdapter.KickMe`:
    back to the browser (no backend to tell);
  - `FlagController.LoadDLCFlag`: any nation's flag (`Flags.cs`: nation×1000 +
    id; 90000 + nation, an older code for its national flag, still works), and
    Promod's own for Portugal, 20000 up (`OwnFlags.cs`: the designs in
    `art/flags` painted onto the plain flag of the player's game);
  - `BattleDispatcher.Deliver`, `RakNetClientConnectionManager.SendData` and
    `Connect`, `ClientShipInput.UpdateInput`: demos (`DemoHooks.cs`, below);
  - the two battle HUD `Update`s: the panel owns the mouse while open (F8; Esc once the captain's ship is out of the fight: `GameMenu` re-registers a GUIManager final escape handler every frame, since the game clears them at each scene change).
- `loader/` (`Promod.Client.dll`, net35, uses the game's own BestHTTP,
  Newtonsoft, Ionic.Zip, Steamworks.NET) holds the menu:
  - `Lang`: every Promod text is in the language confirmed in the installer
    (`LanguageChoice.cs`, `NAPromod/language.txt`) until the player changes the
    game's own, and without one in the game's language (its I2 code,
    read once a frame; a switch rebuilds the panel). The texts are in
    `loader/lang/<code>.json`, one file per language with English as the
    fallback (`lang/README.md`): `Lang.T("key")`, or `Lang.T("key", values…)`
    for a whole sentence with `{0}`, `{1}`…; `Lang.Server` for the lobby's
    refusals and reasons (`errorId`, `reasonId`), `Lang.SlotLabel` for a
    fitting slot (its kind, index and deck);
  - `QuitWatchdog`: once the game quits, ends the process (a Windows timer, no managed thread) after 10 s if
    Unity's shutdown hangs (it held the launch terminal under Proton);
  - `Driver`: the session, polling, entering and leaving battles;
  - `PromodBrowserView`, `DriverBrowser`: the full-screen browser in uGUI (pieces in `UiKit`): Servers (list, stars, country flags, double click to join, Favourites only, Refresh, Direct connect) and Captain (nickname, flag, and the loadouts: `DriverLoadouts` holds the data, `PromodLoadoutView` draws the rate, ship and wood drop-downs (`WoodPick`), the module, book and perk slots and the list of what fits a slot, `PromodShipCard` the ship and what an item would change on it, with `ShipNumbers`: the game's own calculation (`InventoryCurrentShip`) read as `BaseShipInfoUUI` reads it, perks included. Nothing of the port screens is used here, only the game's pictures, names and effects; the lobby still uses them; `official_loadouts.json` lists the ships each set drafts, by rate, what fits each of their slots, the items that can't go together and the woods). Both pages are built while the login scene loads (`Driver.Prepare`; the log has the times) and then shown and hidden by alpha (`UiKit.Show`), not by `Canvas.enabled`: in Unity 5.6 a canvas once disabled no longer counts as the parent of those inside it, such as an opened drop-down;
  - `PromodBrowserLocal`, `DriverLocal`, `LocalServer`, `LocalGame`: the browser's Offline / LAN page. It runs the Windows server the installer puts in `NAPromod/server` (`installer/local-server.sh`) with a `server.cfg` written to `NAPromod/local`: offline on 127.0.0.1 with bots, LAN on every address. The file never names a master, so these games are never listed. `--parent` ends the server with the game's process, and the join is the ordinary one (`server/tools/e2e_local.py`);
  - `SettingsWindow`, `SettingsRules`: Promod's settings, over the browser and the battle panel. They change the game's own saved options through its `GameOptions`, which lives from the first scene; the game's options window belongs to its battle menu;
  - `DriverGui`: what is still IMGUI: the update windows, and the plain lobby used when the lobby panel can't be built;
  - `Tls`, `PublicCertificate`: servers' TLS ports by pinned key; the project's master by its public certificate, checked up to Let's Encrypt's two roots (`public_roots.pem`) with the BouncyCastle inside the game's BestHTTP;
  - `PromodPanel`, `PromodPanelView`: the lobby. `PromodTeamPick` is its first page (the two sides, with our own pictures from `art/`); a ship is fitted with the Captain tab's parts: `PromodShipCard` and `FittingSlots` (modules, books, perks), and `GunPick` (the battery, with a picture of each deck's gun);
  - `ItemRules`, `ItemFixes`: the lobby's changes to the game's item list (S/M/L upgrades and Elite guns merged, NOSTALGIA's modules and books restored from the same `nostalgia_items.tsv`), made once, before the browser opens; `server/tools/item_audit.py` holds both sides together;
  - demos ([for players](../players/Demos.md)). `DemoRecorder` copies every battle
    message in and out, with its time, and `DemoView` the view of every frame:
    camera, zoom, aim, helm, firing arc, spread, target (`DemoLook`).
    `DemoTape` packs and writes them on a thread of its own; a fault there ends
    the recording, never the battle. `DemoPlayer` enters a battle that connects
    nowhere, gives the recorded messages to the game's own dispatcher when their
    time comes and draws between two recorded views, in place of the game's input
    step; `DemoCamera` has the other two cameras. `DemoFile` is the format: a
    JSON header (`DemoHeader`: no address, token, password, Steam ID or key), the
    arena pack, then deflated blocks with checksums, so a file cut short plays up
    to its last whole block. `DemoStore` keeps the folder and its limits,
    `DemoShelf` reads the list, `DriverDemos`, `PromodBrowserDemos` and `DemoBar`
    are the page and the bar. A demo is somebody else's file: sizes are limited,
    only the battle's message handlers are fed, texts are shown plain, and only
    the same build of the game plays it. Demos also settle disputes
    ([for hosts](../hosts/Demos%20as%20evidence.md)): `DemoWriter` keeps a seal of
    the file so far, `DemoNotary` tells it to the lobby (`lobby/demos.h`), and
    everyone's come back into the demo, signed with the server's key
    (`lobby/demo_key.h`; RSA, checked by `UpdateChecks`' plain code). The answer to
    the last one goes at the end of the file (`DemoProof`), and `DemoShelf` checks
    kept demos against it. `DemoFeed` holds a demo to 64 MB waiting and a tenth
    of a second a frame. With `[demos] record` the battle server
    writes a demo of its own (`native/battle_demo.h`): each message once, with
    whom it went to, and every message received. `tools/demo_check.py` (on
    `demo_file.py`, which reads and writes the format) compares
    them and takes one player's side out of the server's, which plays without a view
    but with the arc of fire from the player's own helm messages (`DemoAim`).
    The signed answers also name the round's rules and the caller's own ship (its
    roster line). `tools/fair_play.py` holds the demo against them
    (`demo_battle.py` reads the battle out of it), with the battle server as the
    judge (`battle_judge.py`, `native/ship_judge.h`): `--describe-ships` prints what each ship of a
    roster can do, `--check-shots` where in its spread each ball left and where it
    flew. A change to damage, reload, flight or sailing has to go into those two
    as well, or honest servers look like liars. Where a ball falls in its spread
    is drawn from a secret of the round (`native/common/shot_luck.h`): the lobby
    makes it, signs a commitment to it into the demos and shows it when the round
    is over (`Demos::over`). The battle server gets only a key made from it, in
    the roster's `#luck` line. A change to the order or number
    of the draws has to go into `fair_play.py`'s `Luck` as well;
  - `Arenas`: downloads the arena pack and installs it as the battle terrain;
  - `Updater`, `UpdateChecks`: the release notice and the optional updater (above);
  - `SteamIdentity`: a Steam ticket for the join, when Steam runs;
  - `JoinLink`, `DriverLink`: `navalpromod://host:port` server links (below).
- `joinlink/` is `promod-join.exe`, the Windows handler for server links
  (.NET Framework 4.8, windowless, about 12 KB); the installer embeds it.
- `uiexport/` (AssetsTools.NET) exports the port fitting and officer-perk
  screens, and the icons of the items Promod restores, from the player's own
  game files into `NAPromod/ui/`. No game art is in the repository or a release.
- `installer/` copies the Steam install, patches it, runs the exporter and
  makes a shortcut ([Installing the client](../players/Installing%20the%20client.md));
  `--update --target <copy>` patches an existing copy again for the updater.

The stock battle code runs unchanged: it connects to our listener as it
would to the official one, with `ForceSetState(Battle, …)` from the loader.
Promod sessions need no stock login, AMQP or XMPP backend, and the copy has no
way into the standard game; stock background endpoint lookups are left intact.

## The installer

Run `promod-install-win-x64.exe` on Windows or `promod-install-linux-x64` on
Linux (Proton). It asks its two questions first: the language (`Texts.cs`
offers the game's, else Steam's, else the system's) and, once per copy, automatic
updates. Then it shows one bar (`Screen.cs`, `Progress.cs`: bytes copied are
90 %), any warning under it, and the end. What each step did goes to
`NAPromod/install.log` in the copy (a failed install's to `promod-install.log`
in the temporary folder). With the output sent to a file or a pipe it prints
those lines instead, in English. It:

1. finds Naval Action in your Steam libraries (or `--game <folder>`);
2. checks the game build (the SHA-256 of the shipped `Assembly-CSharp.dll`)
   is the one Promod knows. Another build is refused unless the copy already
   there has the known build (it is then repaired and kept, below) or
   `--allow-unknown-build` is given (a warning; the patches are made where
   their checks still pass, `Client.exe` gets only the fixes found by
   pattern: `EnginePatch.ApplyFound`, and `LoaderReferences` lists every game
   type, method and field the loader uses that the build lacks (the private
   ones it reaches by name too: `loader/HiddenMembers.cs`), before the
   game starts; `promod-patcher --check-loader` runs the same check);
3. copies the game to `%USERPROFILE%\Games\NavalPromod` on Windows when
   your user folder is on the game's drive and its path has only plain
   (ASCII) letters, else to `<game drive>\Games\NavalPromod`, and to
   `~/Games/NavalPromod` on Linux (or `--target <folder>`). A complete copy
   already at `<game drive>\Games\NavalPromod` is kept there. Every file is
   the copy's own (`Clone.cs`, `FileClone.cs`): a clone where the file
   system has them (Linux `FICLONE`: btrfs, XFS; Windows clones by itself
   on ReFS and Dev Drives), else a plain copy. Data files are hard links to
   Steam's only with `--share-files` or when the disk has no room for a
   copy; the game's code (every `.exe` and `.dll`, `Client_Data/Mono/`,
   `Client_Data/Plugins/`), `Client_Data/Managed/` and `Config/` are never
   linked. On Windows only you, SYSTEM and the Administrators may change the
   copy; the installer warns when it could
   not limit that or when the folder above the copy lets other accounts add
   or remove folders (then, if others use the PC, reinstall with `--target`
   in a folder of your own). Running it again over a copy made by an older
   version turns that copy's linked code files into its own and limits it
   the same way;
4. keeps the copy's original `Assembly-CSharp.dll` as
   `Assembly-CSharp.pristine.dll` and patches from it. Running the installer
   again over a copy (and `--update`, from the Steam folder in the manifest)
   repairs it first (`Clone.Repair`): with the same build in Steam's folder,
   files missing or changed are taken again and shared files become the
   copy's own, leaving `Client.exe`, `Client_Data/Managed/`, `Config/` and
   `NAPromod/` alone. With another build that the installer knows (or allows),
   `Clone.Rebuild` makes the copy again in place: every Steam file taken
   again (`Config/` only where missing), the old build's files that are gone
   from the new one removed (by the manifest's list: `NAPromod/` and any file
   of the player's stay, and links are not followed), a marker file (`NAPromod-copy.rebuilding`) until it is
   done so a rerun finishes a stopped one (an update that cannot refuses). With a build it does not know,
   the copy is left as it is and patched again;
5. patches the copy's `Client.exe` with the engine fixes (one
   `ReleaseSemaphore` per signal, no idle spin, batched particle jobs; the
   old Unity's job workers otherwise eat the frame rate, worst under
   Proton) and, on Linux, caps the job workers at 4. Every byte is checked
   against the known build; the stock exe stays as
   `Client.exe.before-engine-perf`. `--no-engine-patch` puts it back to
   stock, `--workers N` sets the cap (128 = the game's own count);
6. writes `steam_appid.txt` (311310) so Steam knows the game;
7. exports the game's port fitting and officer-perk screens, and the icons
   of the restored items, into `NAPromod/ui/` (the lobby panel uses them);
8. puts a "Naval Action Promod" shortcut on the desktop (Windows;
   `--no-shortcut` skips it);
9. sets up `navalpromod://` server links for the installing user (see below;
   `--no-link` skips it);
10. saves both answers (`NAPromod/language.txt`, `NAPromod/update.json`; see [Updates](../players/Installing%20the%20client.md#updates)).

Run it again after a Promod update, or to repair a copy. `--yes` answers its
questions (and says no to automatic updates). The tests for the copy logic
are `src/client/tests/installer-logic` (fake game folders; set
`PROMOD_CLONE_DIR` to a btrfs or XFS folder to check clones too).
What Promod changes in its copy, and why that is patched files rather
than a loader that patches at run time: [Game file changes](Game%20file%20changes.md).

### Server links

`navalpromod://host:port` opens the game on a server, as `cod4x://` does
for CoD4X; `https://navalpromod.org/join/#host:port` (the website's invite page) is the
same link in a form chat apps make clickable. Any web page can fire a
custom link, so the path from the click to the join is narrow:

1. The handler gets the link as one argument. `promod-join.exe` (Windows,
   registered in `HKEY_CURRENT_USER\Software\Classes\navalpromod` as
   `"<copy>\NAPromod\promod-join.exe" "%1"`) or `promod-join.sh` (Linux,
   a desktop entry for `x-scheme-handler/navalpromod`) accepts only
   `navalpromod://` followed by a host (letters, digits, dots and hyphens;
   a dotted IPv4 address; an IPv6 address in brackets), an optional port
   1-65535 and an optional final slash (`JoinLink.Parse`). No user name or
   password, path, query, fragment, percent-escape, space, quote or second
   argument: anything else is refused.
2. The link never reaches the game's command line (Unity reads flags such as
   `-logFile <path>` there). The handler writes the checked address alone
   to `NAPromod/join-link.txt`, with the time, then starts `Client.exe` with
   no arguments, or brings the running game to the front (Windows). On
   Linux the game runs through Steam and Proton, which the handler can't
   start: it shows a desktop notice.
3. The game looks for that file once a second outside a battle, deletes it,
   and checks it again (`JoinLink.ReadPending`): the header, a time in the
   last 10 minutes, and the address by the same rules.
4. A dialog asks **Join** or **Cancel** and shows the address (with a
   warning for a loopback or private address). Nothing is sent to the
   server before **Join**. Then the server's `/promod/info`; if it has a
   password, a password box in the same dialog. A refused join with code
   `password` asks again; any other refusal is shown with **Try again**.
   The join itself is the browser's (`Driver.Join`), with the same checks
   and the server's own limit on failed passwords.

In a session the link waits behind a **Leave and join** line, and in a
battle until the player is back in the lobby or browser. In the standard
game (not Promod) links are not read and expire.

## Master (`master.navalpromod.org`)

Lists servers and serves the signed release. Its code is private; the
protocol is open: [Master server protocol](Master%20server%20protocol.md).
A server with no master is joined by IP and hears of no release.

## Independence

The Promod backend is independent of the official game's backend and other
projects' servers. Its outside services are configured masters and optional
Valve verification. The client retains the standard-game path and stock
background lookups described above.

## Building from source

The repository has no game data. Build the battle listener with
`src/server/native/build.sh` (g++ with C++17; RakNet and zlib are in
`src/server/third_party/`) and the lobby with `src/server/lobby/build.sh`.
Make `gamedata/` from a Naval Action install with `tools/prepare.py`
(Python venv with `tools/requirements-extract.txt`; see the top of
`prepare.py`). A complete `gamedata/` folder is used instead of
`gamedata.pak`; `python3 -m promod_server.datapack` packs it into
`gamedata.pak`, and `src/tools/release.sh` does that for releases.

If the game is ever updated, `gamedata/` must be made again from the
new build and a new release shipped: the pack records the game build it came
from, the client patcher refuses other builds, and servers and clients on
different builds don't join each other ([Versions](#versions)).
