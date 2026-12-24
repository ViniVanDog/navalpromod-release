# Master server protocol

The in-game browser reads its server list from one or more **master servers**.
The project's master is `https://master.navalpromod.org` (the same in plain
http on port 27950, for lobbies and clients from before 2026-12-18). Its code is not part of
this repository, but the protocol is short and open, so anyone can run a
compatible master. A server with no `[master] urls` is simply unlisted: players
join it by IP and password, and the client keeps it in Favourites and History.

All bodies are JSON (`Content-Type: application/json`), UTF-8, at most a few
KiB. Every reply has `ok` (true/false); a refusal adds `error`.

## Game server → master

`POST /v1/register`

```json
{"port": 27960, "info": { …what GET /promod/info returns… }}
```

- The master lists the server under the **source address of this request**
  (IPv4 only; the game client takes no other), never an address the server
  claims.
- Before listing, the master fetches `http://<source>:<port>/promod/info`
  itself and lists what that answers. A server players cannot reach is never
  listed; a name that differs from the claimed one is refused.
- Reply: `{"ok": true, "id": "…", "token": "…", "address": "203.0.113.5", "ttl": 90}`,
  plus `latest` when the master serves a release (below).
- A server registering again from the same address and port replaces its
  old listing. A master may cap listings per address (ours: 4).

`POST /v1/heartbeat` every 30 s

```json
{"id": "…", "token": "…", "info": { …current /promod/info… }}
```

- Keeps the listing for another `ttl` seconds and refreshes its info.
- `{"ok": false, "error": "unknown"}` (HTTP 404): the master forgot the
  server (restart, missed heartbeats, new address); the server registers again.
- A master may fetch `/promod/info` again from time to time (ours: every 10 min).
- With a release, both replies carry
  `"latest": {"version": "0.2.0", "protocol": 4, "published": "2026-12-20T10:00:00Z"}`,
  copied from the signed manifest. The server uses it only for its notice
  ("X is out") and to decide whether to run its own updater, which checks the
  signature itself.

`POST /v1/unregister` on shutdown

```json
{"id": "…", "token": "…"}
```

## Client → master

`GET /v1/servers`

```json
{"ok": true, "servers": [
  {"id": "…", "address": "203.0.113.5", "port": 27960,
   "protocol": 4, "name": "…", "players": 7, "maxPlayers": 16, "password": false,
   "ruleset": {"id": "match", "label": "Match 5v5", "hash": "…", "modified": false, "changed": []},
   "official": true, "country": "BR", …}
]}
```

`official` is the master's verdict, not the server's: true when the
listing's `ruleset.hash` equals the hash the master's official list gives for
that `ruleset.id`. The list is a release's `rulesets/official.json`, passed
with `--official`; without it nothing is official. A server can't make
itself official by what it reports, only by running a shipped ruleset
unchanged. (A server that changes its code can still report the official
hash: the mark is information for players, not anti-cheat.)

`official` takes the hashes of every list given: a master passes the
current and the previous release's lists, so servers still on the previous
release keep their mark while they update.

`country` is also the master's: the two-letter code (ISO 3166) of the
listing's address, looked up in an offline IP-to-country table that the
master keeps (`--countries`), so a list can show a flag. It is left out when
the master has no table or the address has no country; a server can't set
it. The game client doesn't use it.

`GET /v1/stats?days=7` (1 to 90 days, default 7): how many servers and
players the master listed, sampled every 5 minutes, and the peak:

```json
{"ok": true, "interval": 300, "days": 7, "samples": [[1765000000, 3, 21], …],
 "peak": {"servers": 4, "players": 27}}
```

Each sample is `[unix time, servers, players]`.
`GET /v1/health` answers `{"ok": true, "uptime": …, "servers": …, "players": …,
"release": "0.2.0"}` (`release` null without one), for uptime monitors.

The client then asks each listed server's `/promod/info` directly; that request
is also its ping. The master never relays game traffic and never sees
passwords, players or Steam IDs.

## Releases

A master started with `--release <folder>` serves the project's latest
release, as `src/tools/sign_release.py` signed it:

`GET /v1/release`

```json
{"ok": true, "manifest": "{\n \"format\": 1,\n \"version\": \"0.2.0\", …}\n", "signature": "base64…"}
```

`manifest` is `release.json` as text, exactly the bytes that were signed:

```json
{"format": 1, "version": "0.2.0", "protocol": 4, "gameBuild": "<sha256>",
 "published": "2026-12-20T10:00:00Z", "notes": ["…"],
 "files": {"promod-install-win-x64.exe": {"sha256": "…", "size": 46000000}, …}}
```

A release whose files are also published elsewhere, such as a GitHub
release, lists each file's address there in the signed manifest
(`sign_release.py --download-base`):

```json
"downloads": {"promod-install-win-x64.exe": "https://github.com/OWNER/REPO/releases/download/v0.2.0/promod-install-win-x64.exe", …}
```

The game's updater and the server's `tools/update.sh` try that address first
(https only, following its redirects to https only), and fetch the same file
from the master's `/v1/download/<name>` when it fails, times out, is too large
or does not match the signed sha256. Without `downloads` the master serves
everything. Only the signed addresses are used: a list a master gives beside
the manifest (for its website) is ignored by clients and servers.

`signature` is RSA PKCS#1 v1.5 over SHA-256 of those bytes, with the
project's release key (3072 bits; the public half is
`src/server/release-key.pub.pem`, and `ReleaseKey.cs` in the loader). No
release yet: HTTP 404.

`GET /v1/download/<name>` serves a file the manifest lists, or
`release.json` / `release.json.sig` themselves; any other name is 404.
A master that is the fallback for a release with `downloads` keeps every
file in its folder and serves the bytes itself. (A master started with
`--files-url <https address>` answers 302 to that address plus the name
instead, and needs only `release.json` and its `.sig`; it is then no
fallback.) A
master caps downloads at once (ours: 32; 503 above it).

These are plain http: the bytes are trusted for their signature, not for the
connection. Clients and servers accept a manifest only if the signature
matches their built-in key and its version is newer than their own, so an
old release replayed is ignored. A master with `--release-key` also checks
the signature when it loads the folder; it reads the folder again when
`release.json` changes.

## The `info` fields a master keeps

`protocol, version, name, motd, region, players, maxPlayers, seated [a, b],
password, verifiedSteam, minPerTeam, roundMinutes, readyUp, gameBuild,
ruleset {id, label, hash, modified, changed}, sailingModel, phase, map,
mapId, mode, modeLabel`. Text is trimmed to printable characters and
bounded; `gameBuild` and `ruleset.hash` must be 64 lower-case hex digits or
are emptied; `changed` keeps at most 16 entries; other fields are dropped.
The master lists protocols 1, 2 and 3; the browser greys out the ones it can't
join.
