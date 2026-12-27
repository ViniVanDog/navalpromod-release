# Arena packs

An arena pack is the land of every battle a server runs. The server grounds
ships on it, and every client draws the same land, so a hull touches bottom
where the player sees the coast.

## What is in a pack

```
arenas/
  maps.json                          the arenas: names, battle sets, starts
  server/height_terrain_navigation.png   the height map the battle listener reads
  server/manifest.json               its profile and scale
  client/promod-arenas.zip           what clients download
```

The height map is an 8192 × 8192 canvas that is all sea, except for one
piece of real coast around each arena. One pixel is 768 m of real coast
before the world scale (0.4288), so 329.3 world units.

`client/promod-arenas.zip` (format `NAPROMOD1`, base `ocean`) holds:
- a manifest with the canvas size, the units per pixel and each piece's box;
- each piece's heights, one byte per pixel, rows top-down.

It is about 30 KB.

## How a client gets it

1. `POST /promod/join` and `GET /promod/info` give the zip's SHA-256 as `arenaPack`.
2. The client fetches `GET /promod/content/<sha256>` once, checks the hash
   and keeps it in `NAPromod/cache/<sha256>.zip`. Every server with the same
   pack uses that one copy; a copy that no longer matches its hash is
   fetched again.
3. In each battle scene the client builds the all-sea canvas, pastes the
   pieces and draws it instead of the game's own height map
   (`src/client/loader/ArenaPack.cs`, `Arenas.cs`).

A client does not enter a battle until it has the pack. A failed download
stays shown in the lobby and is retried at most every 5 s.

## Arenas from the game's own Caribbean

The Caribbean terrain belongs to the game, so a pack never holds it. Such a
pack (format `NAPROMOD2`) says where each piece is in the game's height map
(`fromX`, `fromY`) and the SHA-256 of its heights, once cut. It has no
`height_terrain_navigation.png`; `server/manifest.json` lists every piece
under `land`.

- **Players** cut the pieces from their own `resources.assets`
  (`GameLand.cs`). If a game update changed the coast of an arena, its hash
  no longer matches: that player can't enter battles there, and the rest of
  the arenas still work.
- **The server** has no Caribbean when it is new. The join reply's
  `landWanted` lists the pieces it lacks, and the player's game sends them
  (`POST /promod/land`). A piece is taken only when its hash is the pack's,
  so nobody can change a coast. It is kept in the server's `state/land/` and
  never asked for again, and never given to anyone.
- Rounds only use arenas whose land is there. While there is none, the lobby
  says it is waiting for the first player's game to send it.

The 178 Caribbean arenas are about 7 MB of land altogether, up to 40,000
heights each: nearly a request apiece, about 9.5 MB for the first player to
send. The server writes the battle server's file at most every 2 s meanwhile.

A pack can mix both: pieces with their heights in the zip (and in
`server/land/<sha256>.alpha`) and pieces cut from the game. A release ships
the first and never the second (`tools/ship_arenas.py`). With `land` in the
manifest, a `height_terrain_navigation.png` beside it is ignored: updating a
server leaves the last pack's there. All arenas of a
pack share one scale, the Caribbean's 200 world units a pixel, so the others
are redrawn at that scale.

The heights fade to sea over the 6 pixels at a piece's edge: each is
multiplied by its distance to the edge (0 to 6) and divided by 6, rounded
down. The client and the arena maker must do the same sum, or no hash matches.

## Making a pack

A guide to making your own arena pack will come later. For now, use the pack
that comes with the server: it is already in place and needs no setup.

`src/server/tools/arena_pack.py` built the released pack, but it starts from
a map of the whole coast that isn't published.

The coast heights come from GEBCO and Copernicus DEM GLO-30. See [NOTICE](../NOTICE).
