# Game file changes

What Promod changes in its copy of the game, and whether a loader that
patches at run time could change less. Steam's own folder is never changed:
the installer only reads it, and the copy's files are its own
([Architecture](Architecture.md#client-srcclient)).

## What changes in the copy

- `Client_Data/Managed/Assembly-CSharp.dll`, patched from
  `Assembly-CSharp.pristine.dll` (`src/client/patcher`). Every change finds
  its method by name and checks its shape first (`PatchVerifier`):
  - hooks into the loader (`PromodPatches.cs`):
    `ClientApplicationStateManager.Start` (attach the loader),
    `LoginUUI.Start` (the server browser instead of the shard list and the
    Steam login), `BackendBattleAdapter.DoLeaveBattle` and
    `BackendMonitorAdapter.KickMe` (back to the browser, no backend),
    `FlagController.LoadDLCFlag` (any nation's flag, Promod's own flags),
    the two battle HUD `Update`s (the lobby panel owns the mouse),
    `ClientShipController.SendInputContent`, `ClientShipInput.UpdateInput`,
    `ClientShipInput.MakeForceFire` and `ClientShipsManager.SendEventImpl`
    (each helm message, shot and broadside key says where the guns point and
    where the captain looks, for the server's limits on both; `GunAim.cs`), and
    `BattleDispatcher.Deliver`, `RakNetClientConnectionManager.SendData` and
    `RakNetClientConnectionManager.Connect` (demos: battle messages are
    recorded, and a demo played back opens no connection; `DemoHooks.cs`);
  - `ShipFiringSmoke.Spawn` made to do nothing (`PromodPatches.cs`): no
    lingering cloud after a broadside; each gun keeps its own smoke;
  - the paths that report to the game's own servers, made to do nothing
    (`PhoneHomePatches.cs`): the bug reporter and its window, the Jira
    sender, `DxDiag`, and the localization sync.
- `Client_Data/Managed/Promod.Client.dll`: the loader itself, added. It
  is built against the known build's assemblies and calls the game
  directly; on another build `LoaderReferences` lists what it uses that the
  build lacks (the installer prints it with `--allow-unknown-build`).
- `Client.exe`: the engine fixes and the worker cap (`EnginePatch.cs`), with
  the stock file kept beside it.
- `steam_appid.txt`, and Promod's own folder `NAPromod/`.

## A loader instead of patched files

The usual way to mod a Unity game without editing its files is a proxy DLL
(Unity Doorstop: a `winhttp.dll` beside `Client.exe` that starts a managed
entry point before the game) and a run-time detour library (Harmony 2 or
HarmonyX) that rewrites those methods in memory.

What it would save: `Assembly-CSharp.dll` stays stock, so a Steam update
can be played by the copy at once, and nothing needs patching again after a
rebuild. What it would cost:

- The hooks still find their methods by name and shape. A new build that
  renames or reshapes one breaks a run-time patch exactly as it breaks the
  patcher, but at game start, in the player's log, rather than in the
  installer with a clear message.
- The report paths must be cut before the bug reporter starts. In memory
  that is a race with the game's own start; in the file it is not.
- `Client.exe`'s fixes are native code; they stay a file change (or move
  into the proxy DLL, which would then write the game's memory).
- Proton loads a proxy `winhttp.dll` only with a launch option
  (`WINEDLLOVERRIDES="winhttp=n,b" %command%`), one more step for Linux
  players. Proxy DLLs are also a common reason for antivirus warnings.
- A native DLL to build and sign, and Harmony to check on the game's old
  Mono (Unity 5.6, `Client_Data/Mono`): neither can be built or tried
  without the game.

## The choice for now

Keep the patched files. The copy is Promod's own, so its changes never
reach Steam's folder; the installer refuses a reshaped method before the
player plays; and a new game build is handled by the installer making the
copy again and patching it (`Clone.Rebuild`). Revisit the loader if
the game starts getting builds often enough that waiting for a Promod
release matters, starting with the hooks that only change behaviour
(`DoLeaveBattle`, `KickMe`, the HUD `Update`s, `LoadDLCFlag`) and keeping
`Attach` and the report cuts in the file.
