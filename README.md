<p align="center">
  <img src="docs/images/promod-banner.png" alt="Naval Promod">
</p>

<p align="center">
  <img alt="Licence: AGPL-3.0" src="https://img.shields.io/badge/licence-AGPL--3.0-blue">
  <img alt="Platforms: Windows and Linux" src="https://img.shields.io/badge/platforms-Windows%20%7C%20Linux-lightgrey">
  <img alt="Status: in development" src="https://img.shields.io/badge/status-in%20development-orange">
  <a href="https://discord.gg/3YDV6JZDGm"><img alt="Discord" src="https://img.shields.io/badge/discord-join-5865F2?logo=discord&logoColor=white"></a>
</p>

<p align="center">
  <a href="docs/players/Installing%20the%20client.md">Play</a> ·
  <a href="docs/hosts/Hosting%20a%20server.md">Host</a> ·
  <a href="docs/players/Game%20rules.md">Rules</a> ·
  <a href="docs/devs/Architecture.md">Develop</a> ·
  <a href="docs">All docs</a> ·
  <a href="https://discord.gg/3YDV6JZDGm">Discord</a>
</p>

---


> [!NOTE]
> This page is the technical side of Promod: how it's built, tested and laid out. If you only want to play, the [website](https://navalpromod.org) and the [player guides](docs/players/) have everything you need.

## Hosting

A small VPS is plenty: 1 vCPU and 1 GB of RAM run a server. That fits **free cloud** tiers such as Oracle Cloud's Always Free machines. → [DETAILS](docs/hosts/Hosting%20a%20server.md)

## Building and testing

Only if you building from source, will need g++ (C++17), the .NET 8 SDK, Python 3 and xz. Docker is only for the
release builds. The client parts compile against the game's own assemblies, so
they need `NA_GAME_DIR` set to a Steam copy of Naval Action.

```sh
src/server/lobby/build.sh                     # promod-server, the lobby
src/server/native/build.sh                    # promod-battle, the battle server
NA_GAME_DIR="/path/to/Naval Action" src/client/build.sh             # loader, patcher, link handler, UI export
NA_GAME_DIR="/path/to/Naval Action" src/client/installer/publish.sh # the player installers
```

The server needs game data made once from your own install
(`src/server/tools/prepare.py`, see its header) and an arena pack in
`src/server/arenas/` ([Arena packs](docs/devs/Arena%20packs.md)).

```sh
bash src/tools/test_all.sh --quick            # unit tests and checks, a few minutes
bash src/tools/test_all.sh                    # the full suite
NA_GAME_DIR="/path/to/Naval Action" bash src/tools/test_all.sh   # plus the 6 steps that need the game
```

Each step's log is in `var/test/logs/`. `src/tools/release.sh` builds the
release files into `dist/`.

## Test Suite Coverage

Line coverage measured on 20 December 2026: the C++ under the full suite
(gcovr), the C# under its tests and the game-file checks (coverlet), the
Python under its tests and the suite's checks (coverage.py); vendored
libraries and the tests themselves left out. The game-file checks ran on the
stock Steam build's `Client.exe` and `Client_Data/Managed`. Code that runs only
inside the game, on Windows or against the game's full data can't be measured
here, and the cell says so. Each table is ranked by coverage.

### Client

| Path | Language | What it is | Tests | Coverage |
| --- | --- | --- | --- | --- |
| [`src/client/loader/`](src/client/loader/) | C# | The client mod that runs inside the game: server browser, lobby, draft and loadout screens, chat, profile, self-updates. | 1,112 logic checks, a live lobby session, 26 certificate checks; `--check-loader` on the stock game | 97% of its plain logic (16 of 53 files); the screens need the game running |
| [`src/client/patcher/`](src/client/patcher/) | C# | Patches the copy's `Assembly-CSharp.dll` with the loader hooks, and `Client.exe` with the frame-rate fixes. | `patcher.sh` and `engine.sh` on the stock game, plus checks on made-up files | 93% |
| [`src/client/joinlink/`](src/client/joinlink/) | C# | The Windows handler for `navalpromod://` server links. | The client checks | 74% |
| [`src/client/installer/`](src/client/installer/) | C# | `promod-install`: makes, repairs and patches the player's Promod copy of the game. | 175 copy-logic and text checks; `installer.sh` and `installer-builds.sh` on the full game | 63% (the copy logic 84%); the Windows parts need Windows |
| [`src/client/uiexport/`](src/client/uiexport/) | C# | Exports the port fitting screens and item icons from the player's own game files. | `installer.sh`, on the full game | Needs the game's scene files |
| [`src/client/dev/`](src/client/dev/) | Python, shell | Developer tools: a sparring captain, a test copy of the game, Proton helpers. | – | Not measured |

### Server

| Path | Language | What it is | Tests | Coverage |
| --- | --- | --- | --- | --- |
| [`src/server/lobby/`](src/server/lobby/) | C++ | `promod-server`: HTTP API, seats, draft, loadouts, careers, rulesets, master registration, TLS. | 90 test cases and the end-to-end rounds; clean under ASan and UBSan | 90.1% |
| [`src/server/native/`](src/server/native/) | C++ | `promod-battle`, the battle's authority: sailing, gunnery, damage, leaks, fire, repairs, bots. | 41 test cases and the end-to-end rounds; 12.5 million fuzzed packets, no crash | 87.7% |
| [`src/server/promod_server/`](src/server/promod_server/) | Python | The game data readers, data pack, rulesets and draft rules the tools use. | 62 Python tests | 73% |
| [`src/server/tools/`](src/server/tools/) | Python, C++ | Game data extraction, arena packs, the end-to-end tests, the battle probe, the item audit. | The end-to-end tests themselves, and the suite's checks | 46% of the non-test tools; `prepare.py` needs the full game |
| [`src/server/steam_bridge/`](src/server/steam_bridge/) | C++ | Optional helper that checks Steam tickets with Valve. | The lobby's side, against a stand-in | Needs Valve's Steam library |
| [`src/server/third_party/`](src/server/third_party/) | C++, C | Vendored, pinned: RakNet (patched), cpp-httplib, nlohmann/json, SQLite, zlib, doctest. | The RakNet patches have their own tests | Not measured (vendored) |
| [`src/tools/`](src/tools/) | Shell, Python | The full test suite, release building and signing, the Arm test. | `sign_release.py` in the client checks | Not measured |

### Data

| Path | What it is | Checks |
| --- | --- | --- |
| [`src/server/data/`](src/server/data/), [`src/server/rulesets/`](src/server/rulesets/) | The shipped rule data and the official rulesets. | Checked against the rules doc and the official hashes |
| [`src/client/loader/lang/`](src/client/loader/lang/) | The client's text in 7 languages. | The client tests check that every language has every text |
| [`docs/`](docs/) | Guides for players, hosts and developers. | – |

See the [architecture guide](docs/devs/Architecture.md) for how these pieces communicate.

## Status

The battle server is the game's authority: a feature works in battle only if the server has rebuilt it.

### ✅ Covered

- **Sailing:** wind shifts, heel, grounding on the coast
- **Guns:** every gun type and ammunition, reloads per deck
- **Damage:** armour penetration, sails and masts, crew and reload shock
- **Leaks:** flooding, pumps and sinking
- **Fire:** spreading fires and magazine explosions
- **Ship:** crew focus, repairs, upgrades, books and officer perks
- **Round:** striking colours, results, chat, reconnecting, watching

### 🚧 Not built yet

- **Boarding** and capturing ships

> [!NOTE]
> Leaks, fire spread and reload shock are our rough reconstructions where the client ships only part of the rules. 
> More details on this → [Battle coverage](docs/players/Battle%20coverage.md)

---

<p align="center">
  <sub>Independent community project, not affiliated with any company. You need your own copy of Naval Action.<br>
  <a href="LICENSE">AGPL-3.0</a> · <a href="docs/NOTICE">Credits</a></sub>
</p>
