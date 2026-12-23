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

## Making a pack

A guide to making your own arena pack will come later. For now, use the pack
that comes with the server: it is already in place and needs no setup.

`src/server/tools/arena_pack.py` built the released pack, but it starts from
a map of the whole coast that isn't published.

The coast heights come from GEBCO and Copernicus DEM GLO-30. See [NOTICE](../NOTICE).
