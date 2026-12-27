# Third-party sources

Vendored so the server builds offline, from pinned sources, on Linux and
Windows. Each keeps its own licence file.

| Folder | What | Version / source | Licence |
|---|---|---|---|
| `RakNet/` | `Source/` of RakNet (the game's network library) | commit `1a169895a900c9fc4841c556e16514182b75faf8` of github.com/facebookarchive/RakNet (archived) | BSD, plus `PATENTS` grant |
| `httplib/` | `httplib.h` (cpp-httplib, the lobby's HTTP server and master client) | v0.70.0, sha256 `afeedaf2711c84793bfd09c9a20abf1b67747163f9b0be72f860e93de8ddba55` | MIT |
| `json/` | `json.hpp` (nlohmann/json, the lobby's JSON) | v3.12.0 release asset, sha256 `aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63` | MIT |
| `sqlite/` | `sqlite3.c`, `sqlite3.h` (the lobby's ledger) | SQLite 3.55.0, `sqlite-amalgamation-3550000.zip` SHA3-256 `d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214` (as published on sqlite.org) | public domain |
| `doctest/` | `doctest.h` (the lobby's and the battle server's unit tests only) | v2.5.3, sha256 `cfd518a3ef90f67e1f3ba514df23fb3627437de1a2feeba78cf5062a40021421` | MIT |
| `zlib/` | inflate (`adler32 crc32 inffast inflate inftrees zutil`) and, for the battle server's demos, deflate (`deflate trees`) | zlib 1.3.1, `zlib-1.3.1.tar.gz` sha256 `9a93b2b7dfdac77ceba5a558a580e74667dd6fede4585b91eefb60f03b72df23` | zlib |

Everything here is as upstream except the RakNet patches listed below and a
comment-only wording change in `sqlite/sqlite3.c`. To update one, replace the
folder from its upstream release, re-apply its patches and update this table.

## RakNet patches

The battle server (`native/`) is the only user of RakNet. Each patch is
marked "Promod patch" (or "not stock RakNet") at the code; the tests are in
`native/tests/`. Upstream could not be diffed here (the commit above is
archived and was vendored with these changes already in), so the list is of
the patches known to this repo.

| File | Patch |
|---|---|
| `RakPeer.h/.cpp`, `RakPeerInterface.h` | Incoming allow-list: `SetIncomingConnectionsRestricted`, `AddAllowedIncomingAddress`, `ClearAllowedIncomingAddresses`, `IsIncomingAddressAllowed`; checked in `ProcessOfflineNetworkPacket` before any slot is created (loopback always allowed, empty list = off). |
| same | `AddAllowedIncomingAddress(ip, maxConnections)`: a per-IP slot limit for a listed address (re-adding updates it). |
| same | `SetMaxConnectionsPerIP(n)` (0 = unlimited, the stock behaviour): `AssignSystemAddressToRemoteSystemList` refuses (as `ID_IP_RECENTLY_CONNECTED`) a new slot for an IP already holding n, pending or connected; loopback and our own addresses exempt. |
| same | `SetLimitIPConnectionFrequency`'s 100 ms rule also leaves 127.0.0.1 and ::1 alone, as the per-IP limit does. |
| same | `Get64BitUniqueRandomNumber` (the GUID) mixes `std::random_device` into its time-based number: on Linux it was the wall clock in microseconds alone, so two peers started in the same microsecond shared a GUID and the battle server refused the second as `ID_ALREADY_CONNECTED`. |
| same | `ProcessOfflineNetworkPacket`: a connection whose GUID another address already holds is accepted under a substitute GUID (`UnusedRemoteGUID`) instead of refused as `ID_ALREADY_CONNECTED`; the substitute comes from a `std::mt19937_64` seeded once with `std::random_device` and the clock, not `Get64BitUniqueRandomNumber`, which sleeps 8 times on Windows (on the network thread); `RemoteSystemStruct::claimedGuid` keeps the GUID it sent, so its repeated handshake packets are still its own. `SetMyGUIDForTesting` sets a peer's GUID for `native/tests/raknet_tests.cpp`. |
| same | `MAX_AGREED_MTU` (1400): the largest packet agreed with a client, stock 1492, which lines of 1480 bytes and less lose. |
| same | `SetIncomingHandshakeTimeout(ms)`: half-open incoming slots (`UNVERIFIED_SENDER`, `HANDLING_CONNECTION_REQUEST`) time out after ms instead of the hard-coded 10000; outgoing attempts keep 10000. |
| `ReliabilityLayer.cpp` | `kMaxSplitPacketCount` 160 (was 100000, itself a patch over stock's unlimited): the largest client frame, 65,547 bytes, needs 129 fragments at MTU 576. |
| `ReliabilityLayer.h/.cpp` | `InsertIntoSplitPacketList` returns false and drops the fragment when the peer already has `kMaxSplitChannels` (8) messages mid-reassembly, the fragment's count differs from its message's, or its index is already held. |
| same | `DeleteOldSplitPackets`: split messages idle for `kSplitChannelExpiryMs` (15 s) are freed, for every reliability (stock had an unreliable-only version commented out). |
| `ReliabilityLayer.cpp` | `BuildPacketFromSplitPacketList` sorts fragments by index and allocates the sum of the fragments' byte sizes. |
| `ReliabilityLayer.h/.cpp` | Ordering heap capped at `kMaxOrderingHeapSize` (4096) messages per channel; past it the connection is killed. |
