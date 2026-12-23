# VR acceptance, 2026-12-23

## Done without a headset (Release build)

| Check | Result |
| --- | --- |
| `CreationEngineVrGameplaySmoke` (tracking, actions, snap, stick tuning, room scale, new stick-scroll cases) | pass |
| `CreationEngineOpenXRRuntimeSmoke` (link defect fixed: zlib) | real Oculus runtime found, HMD system discovered, eye target 1440x1600 |
| `VrGameplayIntegration.py` (simulated VR in the editor, mixed VR and desktop clients, despawn of a disconnected player) | pass; select to authority 156-281 ms, peer pose 360 ms, 2556+ stereo frames |
| Real runtime probe (`--vr`) | session ready, stage space, nothing presented because the headset is not worn |
| `GameplayIntegration.py` (memory, sqlite, rocksdb, desktop clients), `SpatialIntegration.py`, `ObjectIntegration.py`, `GameUiIntegration.py`, `DeveloperApiConformance` | pass |

Fixed: a player who disconnects is no longer shown to other clients; the character and its state stay in the world and return on rejoin. The right stick scrolls a pointed-at list on Y while it is not turning (it had been disabled since the system-menu change, against this document). Tests that had gone stale (compact `vr.inspect`, two game requests per select, compressed surface sizes, 90 s load allowance after a resync, headset-ready state) were updated.

## Needs a person in the headset (one session, about 15 minutes)

Prepare: wake the headset, start Link, open the editor on project VRGame, scene Strataforge Reception, then **Game > Run in VR**.

1. Both eyes show the scene with correct depth; turn the desktop mirror off and the headset keeps displaying.
2. Walk around the room, recenter, cover the headset sensor: tracking loss and recovery.
3. Right stick moves, left stick turns or scrolls a list (per the game's `VR_CONTROLS.md`), comfortable speed.
4. Point at a door glow word and select it with the trigger; grab and release an object with the grip; one haptic pulse on each.
5. Open the system menu with the left menu button; operate a list and the keyboard.
6. Exit VR and reopen twice; desktop play still works with the headset off.
7. With a second client on a server: the other player appears, and disappears when they disconnect.

Record runtime version, headset model, refresh rate and `logs/openxr-diagnostics.log`.
