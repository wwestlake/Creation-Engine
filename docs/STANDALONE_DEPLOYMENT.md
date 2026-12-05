# Standalone Windows deployment

ENG-011 adds a Windows x64 player and a dedicated server distribution. Exporting reads the live authored Suite project. Installed games read the exported logical resource paths through a local package and run the same Engine gameplay.

## Author and export

1. Open a writable Suite project. **Game → Create Deployment Lab** adds the example game, authored startup UI, FRust behavior and Debug and Release profiles. For your own game, save the scene, Game UI, input mapping and assets.
2. Build the runtime templates from the canonical Engine checkout. Use the preinstalled Visual Studio 2022 x64 dependencies and run one build at a time.
3. Open **Game → Export Standalone Game** and select or create a profile. Set the title, application ID, publisher, version, deployment target, persistence and resource options. Save the profile to use it again.
4. Validate and review the resource inventory. Export to a new directory. The editor can open that directory or launch the player.

```powershell
Set-Location 'D:\CreationSuite-Workspaces\DjehutiSuite\apps\CreationEngine'
cmake --build build --config Debug --target CreationEngineDistributionTemplates --parallel 1
cmake --build build --config Release --target CreationEngineDistributionTemplates --parallel 1
$editor = (Resolve-Path 'build\CreationEngineEditor_artefacts\Debug\DjehutiEngineEditor.exe').Path
& $editor --export-game --project $projectId --game 'OpenXR Gameplay Lab' --profile verify-combined --validate --result $resultJson
& $editor --export-game --project $projectId --game 'OpenXR Gameplay Lab' --profile verify-combined --output $newDirectory --result $resultJson
```

Use `Start-Process -Wait -PassThru` if PowerShell returns early for the GUI executable. Exit 0 reports success and exit 2 reports failure. The result JSON includes an `ok` field. `--profile-file` accepts equivalent JSON settings for CI. `--templates` overrides the matching template directory and `--version` overrides the version without editing the profile. The editor and CLI both call `ExportGame`.

Available targets are `desktop`, `vr`, `desktop-vr`, `server` and `combined`. Combined packages share application identity, version and content digest. The current combined format copies the resource archive into each role, including common authored UI assets. The dedicated executable has no renderer or OpenXR loader dependency. Developer API access requires an explicitly opted-in Debug profile and local credentials. Release profiles disable it.

## Resources and compatibility

The manifest identifies the package format, runtime and network protocol. The read-only ZIP resource archive retains the project and exact-version pack keys used by the Engine. The authoring VFS volume opens its backing file for writes. Runtime resource access uses the packaged reader so an installed game can resolve the same keys without opening an authoring volume or contacting the VFS service. The export validates authored scenes and their managed dependencies, UI resources and pinned packs. It includes game-owned asset and FRust code roots. Character pack metadata omits absolute authoring-source paths. Add explicit project-relative files, directories ending in `/` or `asset:ID` rules for external roots used by runtime scripts.

The package supports up to 20,000 resource entries, 512 MiB per resource and 3 GiB of uncompressed game resources. Use directory distribution for large games. The optional transfer archive uses standard 32-bit ZIP limits.

The integrity checks identify changes against the SHA-256 manifest. Authenticating a publisher requires a trusted delivery channel. Keep credentials and private configuration outside authored content and exported directories. Windows Release gameplay requires the Microsoft x64 runtime and a compatible graphics driver. Headset gameplay also requires a compatible OpenXR runtime. Debug builds require the developer's Debug runtime. [Microsoft redistributable](https://learn.microsoft.com/en-us/cpp/windows/latest-supported-vc-redist?view=msvc-170) · [JUCE licensing](https://juce.com/legal/) · [Runtime notices](THIRD-PARTY-NOTICES.txt)

## Startup application and FRust

Specify the startup UI and entry scene in the profile. The startup UI uses the same Game UI definitions and FRust host as gameplay. Optional startup hooks are `on_app_start`, `on_app_leave`, `on_app_error` and `on_app_shutdown`. A blank startup UI opens the entry world directly.

Use `engine_ui_call` with `app.inspect`, `app.start-local`, `app.connect`, `app.menu` or `app.quit`. Local launch accepts a world ID and VR preference. Connect accepts host, port, world, player, optional credential and VR preference. `app.audio.play` takes a packaged resource reference and plays a single decoded clip. `app.audio.stop` stops it. FRust compiles packaged script modules through the linked runtime host. Script source is readable in the game archive. Keep private server rules and proprietary source requirements in mind when choosing what to distribute. Runtime signing, source concealment and store entitlements are outside ENG-011.

## Hosting a local dedicated server from the client

A game that lets the player host does not run a server inside the client. It launches the ordinary dedicated server as a separate, detached process (`Source/Hosting/LocalServerHost.h`), which keeps running when the client exits or crashes. The Engine provides configure, launch, monitor and terminate; the game provides the hosting settings and the UI.

- From the game UI: `engine_ui_call("app.server.launch", {world, port, maxPlayers, provider, bind, trustedNetwork, credentials, arguments, waitMs})`, then `app.connect` to `127.0.0.1` on the reported `port`. `app.server.status {world}` reports `state` (`absent`, `starting`, `running`, `stopping`, `stopped`, `failed`, `unresponsive`), `port`, `pid`, `tick` and `error`. `app.server.stop {world, force}` asks the server to checkpoint and exit, and force-terminates it only if it does not exit in 15 seconds (or at once with `force`).
- The server distribution is the `server` folder beside the client (a `combined` export) or `--server-package <dir>`. It must belong to the same application.
- Each hosted world has a run directory under the data directory, `hosted-servers/<world>/`, holding `server.status.json` (written by the server), `server.stop` and `server.log`. A client that starts later finds and adopts a server that is still running. Worlds are stored under `hosted-worlds/`.
- The server side of the contract is two launch options of the dedicated server: `--status-file <path>` (state, process id, port, tick, heartbeat about once a second; a final `stopped` or `failed`) and `--log-file <path>` (standard output and error). `--stop-file <path>` already requested a graceful stop.
- C++ hosts use `ce::hosting::LocalServerHost` directly. `CreationEngineLocalServerHostSmoke` covers launch, a server outliving its host, adoption, graceful stop and force-termination.

## Run client and server

Transfer the `client` and `server` folders independently. Pass `--data-dir` to choose a separate writable data location. By default the game uses the user's application data directory and the application ID. Saves, logs and caches stay outside the install directory.

```powershell
& "$distribution\client\DjehutiGamePlayer.exe" --data-dir $playerData
& "$distribution\client\DjehutiGamePlayer.exe" --play --world demo --data-dir $playerData
& "$distribution\client\DjehutiGamePlayer.exe" --play --vr --world demo --data-dir $playerData
& "$distribution\server\CreationEngineServer.exe" --data-dir $serverData --world demo --gameplay-port 27640 --credentials $externalCredentials
& "$distribution\client\DjehutiGamePlayer.exe" --data-dir $playerData --join 127.0.0.1 --gameplay-port 27640 --world demo --player alice
```

Provide each client its own operator-provisioned credential via `DJEHUTI_GAMEPLAY_SECRET` or the authored connection form. Set `--provider memory|sqlite|rocksdb` or `--store` on the server as needed. Keep the original package for a saved world. When data has a different application or content identity, startup requires the original game build or a new world. Future package migrations can extend this compatibility check.

The server defaults to loopback. A non-loopback bind requires `--trusted-network`. Use a trusted network or encrypted tunnel for plaintext gameplay. Internet-facing transport protection, production accounts, store entitlements and matchmaking require separate work. [Authoritative gameplay and development credentials](AUTHORITATIVE_GAMEPLAY.md)

For an offline backup, stop the server, then copy the complete provider store and world marker files. Keep operator credentials separately. Restore into a separate writable directory and select it with `--store`. [SQLite backup](SQLITE_PERSISTENCE.md) · [RocksDB checkpoint](ROCKSDB_PERSISTENCE.md)

For headset-free Debug verification, use `--vr-sim` with `DJEHUTI_DEV_VR_FIXTURE=1`, an opted-in profile and the `vr.input` Developer API. A combined game can fall back to desktop when OpenXR is unavailable. [Physical headset procedure](VR_GAMEPLAY.md)

## Deployment Lab verification

Run `ctest --test-dir build -C Debug -R '^creation_engine_standalone_distribution$' -V` after building Debug templates and the Debug editor. The isolated fixture authoring path uses the same game scene, FRust, UI and exporter used by the editor's Deployment Lab. It uses an ephemeral resource adapter because this workstation's installed Suite VFS service 0.9.1 lacks manifest compare-and-swap support. Live profile save/reuse and export from a current Suite service still require verification. The installed runtime uses its own packaged resource adapter.

The prepared Debug directory and transfer archive are under `build\eng011-distribution\Djehuti-Deployment-Lab-Debug` in the canonical Engine workspace. The export took 175.9 seconds and wrote 327,734,029 bytes across the two launch directories, including 267,795,371 bytes of runtime files. The uncompressed game resources totalled 35,208,681 bytes. The optional `distribution.zip` is 133,583,703 bytes. This is a single development-host measurement during a Debug smoke build. The host is Windows 10 Pro 22H2 build 19045 with a Core i5-6500, Radeon RX 480 and 16 GB RAM.

Verification moved the launch directories to a separate working location, checked archive integrity and exercised the authored startup menu. This test host has the developer runtime and graphics components. A clean Windows installation and a physical OpenXR headset require separate acceptance.
