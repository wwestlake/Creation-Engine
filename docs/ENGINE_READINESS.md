# Engine readiness for game development

The foundational orders delivered the capabilities below. The referenced guides describe protocol, storage and application limits and the relevant examples.

| Order | Capability | Verification and guide |
| --- | --- | --- |
| ENG-001 | Native game-neutral records, schemas, transactions, revisions and the in-memory reference provider | Native provider conformance. [Persistence contract](SQLITE_PERSISTENCE.md) |
| ENG-002 | SQLite durable sessions, WAL, journals and backup | Conformance, restart recovery and injected write failure. [SQLite](SQLITE_PERSISTENCE.md) |
| ENG-003 | RocksDB durability, provider-neutral interchange, retention and snapshots | Conformance, restart recovery and comparative measurements. [RocksDB](ROCKSDB_PERSISTENCE.md) |
| ENG-004 | Authenticated Developer API, jobs, discovery and persistence inspection | Native conformance and local HTTP lifecycle tests. [Developer API](DEVELOPER_API.md) |
| ENG-005 | Portable queries, index planning and bounded execution | Cross-provider results and partial update recovery. [Query guide](PORTABLE_PERSISTENCE_QUERIES.md) |
| ENG-006 | Editor and server runtime parity and FRust context isolation | Common fixtures in independent processes. [Runtime parity](RUNTIME_PARITY.md) |
| ENG-007 | Authoritative multiplayer, player admission, replication and durable worlds | Independent clients, physics, reconnection and restart recovery. [Authoritative gameplay](AUTHORITATIVE_GAMEPLAY.md) |
| ENG-008 | Spatial addressing, streaming, runtime entities and generated geometry | Headless and desktop streaming, eviction, rendering and collision checks. [Spatial world](SPATIAL_WORLD.md) |
| ENG-009 | Game UI, visual authoring, world panels and FRust callbacks | Native controls, desktop events, VFS and multiplayer UI. [Game UI](GAME_UI.md) |
| ENG-010 | Stereo gameplay, tracking, Jolt interaction, immersive UI and mixed multiplayer | Windows Debug and 37 passing software tests across regression and focused runs. Physical acceptance remains open. [VR gameplay](VR_GAMEPLAY.md) |
| ENG-011 | Standalone packages and independent Windows runtime | [Standalone deployment and verification status](STANDALONE_DEPLOYMENT.md) |

## Operating limits

- The installed Suite VFS service on the development machine is version 0.9.1 and lacks manifest compare-and-swap support. Live authoring and saved export-profile verification need a compatible service.
- Run one authoritative host per durable world. Keep SQLite or RocksDB on a supported local filesystem. Power-loss behavior depends on the storage stack.
- Keep development credentials and the loopback Developer API under operator control. Gameplay transport requires a trusted network or encrypted tunnel. Production accounts, store entitlements, DRM and automatic updates remain separate.
- The last ENG-010 physical probe discovered Oculus 1.208.0 and reported `XR_ERROR_FORM_FACTOR_UNAVAILABLE`. Physical display, controller profiles, haptics and headset performance require compatible hardware and the acceptance checklist.
- Native providers and archived game packages have explicit format versions. Author-controlled data migrations and in-place package upgrades need game requirements and a separate verification pass.
- Package validation checks recorded hashes. It does not authenticate publishers or conceal assets or packaged FRust source.
- Game design, procedural rules, runtime game modules and content live in the game project. File Engine defects against observed failures in playable slices. [Game development handoff](GAME_DEVELOPMENT_HANDOFF.md)
