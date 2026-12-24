# Steam integration plugin

A reusable Steam plugin for any Djehuti Engine game: Steamworks start-up, the player's identity, ownership, session tickets and
dedicated-server validation, a configuration page, a development launch, and production SteamPipe build and upload. Nothing in it
is specific to one game. A game that does not enable it never loads Steam.

## How it is built

| Layer | Where | Role |
| --- | --- | --- |
| Native SDK access | `Source/Steam/SteamRuntime.{h,cpp}` | Loads `steam_api64.dll` at run time and calls the Steamworks **flat C API**. No SDK headers or libraries are needed to build the Engine. Detects the Steam client, user and SDK DLL. |
| FRust host functions | `engine_steam_*` (`Source/Frust/EngineFrustHost.cpp`, `SteamBridge.h`) | Thin wrappers over the native layer; a host with no bridge answers "unavailable". |
| Plugin | `steam` (client) and `steam-server` (server) FRust modules, written into the game's `code/plugins/` folder | Lifecycle: initialize on the client baseline, pump Steam callbacks every frame, retry; start the dedicated-server interface on world start. |
| Local play | `gameplay::ClientPresentation` (the player and Play in Editor) | Local play runs client plugins through the same host as a remote client, so the `steam` plugin owns the lifecycle there too. There is no native Steam lifecycle in the Engine; the host only configures the runtime from `steam.config.json` and writes the reached state to `steam-status.json` (or `DJEHUTI_STEAM_STATUS`) for a development launch. |
| Tooling | `Source/Steam/EditorSteamService.{h,cpp}` | Configuration, plugin installation, launch, build preparation and upload. The editor page and the Developer API both drive it. |

Steam identity reads (`engine_steam_user_id`, `engine_steam_user_name`, `engine_steam_app_id`, `engine_steam_state`,
`engine_steam_owns_app`, ...) are available to client, server and shared scripts. The lifecycle and ticket calls are client-side;
`engine_steam_server_*` is server-side only.

## Initial development setup

1. Install and sign in to the **Steam client** on the development machine.
2. Get `steam_api64.dll`: download the Steamworks SDK from partner.steamgames.com (sign in, accept Valve's SDK agreement yourself)
   and unpack it to a folder on a non-system drive. Set **Steamworks SDK location** to that folder (the SDK root, its
   `redistributable_bin\win64` folder or the DLL itself). `DJEHUTI_STEAM_SDK` overrides it at run time.
3. In the editor open **View → Steam**, tick **Enable Steam for this game**, keep **development** mode, press **Save**, then **Launch**.

Development mode uses Valve's public test application **480 (Spacewar)**: no AppID, no publisher key and no purchase are needed.
Launch exports the game, writes `steam_appid.txt` (480) and copies `steam_api64.dll` beside the player, starts it, and reports
whether Steamworks initialized with the signed-in user's SteamID and display name.

The same through the Developer API:

```python
c = Client(endpoint, control_token)
c.run("steam.plugin.enable", {"enabled": True, "mode": "development"})
c.run("steam.config.set", {"config": {"sdkPath": r"D:\SteamworksSDK"}})
op = c.run("steam.launch", {"closeAfter": True})        # returns an operation
c.run("steam.operation", {"id": op["id"]})              # poll until state is succeeded or failed
```

## Configuration fields

Two files in the game's VFS project. Only the first is packaged with the game.

| File | Field | Meaning |
| --- | --- | --- |
| `code/plugins/steam.config.json` (runtime) | `enabled` | The game uses Steam. |
| | `mode` | `development` (AppID 480) or `production` (the game's own AppID). |
| | `appId` | The game's Steam AppID (production). |
| | `serverAppId` | Separate dedicated-server application; `0` = same as the client. |
| | `gamePort`, `queryPort`, `serverVersion` | Steam game server settings (defaults 27640, 27641, 1.0.0). |
| `config/steam-tooling.json` (authoring, never exported) | `sdkPath` | Where `steam_api64.dll` comes from. |
| | `steamCmdPath`, `steamUser` | SteamCMD executable and the Steam account with upload rights. The password is **never stored**. |
| | `buildOutput`, `buildDescription` | SteamPipe output folder and build description. |
| | `depots` | `[{"id","name","target":"client"\|"server"}]`; each depot ships the package's `client` or `server` folder. |
| | `exportProfile` | Deployment profile whose package is built (blank: a generated Steam profile). |

The **Web API key** is entered on the page (or `steam.secret.set`) and stored encrypted for the current Windows user under the
Suite cache `Secrets\Steam` folder, outside the project and any package. Missing or wrong information is listed per action
(`launch`, `build`, `upload`) on the page and by `steam.validate`.

## FRust interface

```
extern fn engine_steam_init() -> bool;            // client: start Steamworks (idempotent)
extern fn engine_steam_pump() -> i64;             // client: run callbacks
extern fn engine_steam_state() -> String;         // "uninitialized" | "ready" | "unavailable" | "failed"
extern fn engine_steam_error() -> String;         // one sentence when not ready
extern fn engine_steam_user_id() -> String;       // SteamID64 (decimal text)
extern fn engine_steam_user_name() -> String;     // display name
extern fn engine_steam_app_id() -> i64;           // the identity Steam reports
extern fn engine_steam_logged_on() -> bool;
extern fn engine_steam_owns_app(app_id: i64) -> bool;     // entitlement
extern fn engine_steam_ticket_create() -> String;         // client: hex session ticket to send to a server
extern fn engine_steam_ticket_cancel() -> i64;
extern fn engine_steam_events() -> String;                // JSON array: connected, connect_failed, disconnected, ticket_ready
extern fn engine_steam_mode() -> String;
extern fn engine_steam_configured_app_id() -> i64;
extern fn engine_steam_status() -> String;                // JSON status

extern fn engine_steam_server_init() -> bool;             // server: start the game server interface
extern fn engine_steam_server_validate(steam_id: String, ticket: String) -> i64;   // 0 = accepted for validation
extern fn engine_steam_server_end(steam_id: String) -> i64;
extern fn engine_steam_server_events() -> String;         // JSON array incl. "validate" verdicts
extern fn engine_steam_server_ready() -> bool;
extern fn engine_steam_server_error() -> String;
extern fn engine_steam_server_pump() -> i64;
extern fn engine_steam_server_shutdown() -> i64;
```

Declare each function you use in your plugin's `capabilities`. Example, a client script that links a game-defined profile to Steam
without imposing a profile schema:

```
extern fn engine_steam_user_id() -> String;
extern fn engine_steam_user_name() -> String;
extern fn engine_data_put(...) -> bool;      // your own profile table (see GAME_DATA.md)
```

Dedicated-server flow: the client sends `engine_steam_ticket_create()` and its SteamID with its join request (the transport for that
is the game's choice); the server calls `engine_steam_server_validate` and reads the final verdict from `engine_steam_server_events()`
(`kind: "validate"`, `code: 0` accepted). Direct and LAN connections are unaffected: nothing requires Steam matchmaking or a
central directory, and a server without Steam credentials keeps admitting players the way it does today.

## Developer API

| Command | Permission | Purpose |
| --- | --- | --- |
| `steam.status` / `steam.config.get` | read | Plugin installed/enabled, configuration, issues per action, Steam client and user detected, stored credential names, operations. |
| `steam.validate` {action} | read | What is missing for `launch`, `build` or `upload`. |
| `steam.plugin.enable` {enabled, mode?} | control | Install the plugin into the game and enable or disable it. |
| `steam.config.set` {config} | control | Change any subset of the fields above. |
| `steam.secret.set` {name:"webApiKey", value} / `steam.secret.clear` | control | Credential storage outside the project. |
| `steam.launch` {vr?, profile?, closeAfter?} | control | Development launch; returns an operation. |
| `steam.build.prepare` {profile?} | control | Production export plus SteamPipe scripts, no upload. |
| `steam.build.upload` {profile?, interactive?} | control | Prepare and upload with SteamCMD; never publishes. |
| `steam.operation` {id?} / `steam.operation.cancel` {id} | read / control | Poll or cancel. States: running, succeeded, failed, needs_input, cancelled. |

## Production build and upload

1. Register the app and its depots in Steamworks (partner.steamgames.com); note the AppID and each depot ID. Add them in
   production mode (`appId`, `depots`), set `steamCmdPath` (Valve's SteamCMD download) and `steamUser`.
2. **Prepare build** exports a combined package (client and server) with the Release templates, copies `steam_api64.dll` into each
   role folder, generates `app_build_<appid>.vdf` and `depot_build_<id>.vdf` under `<work>\Steam\<game>\build\scripts`, and reports
   the exact SteamCMD command line. Inspect the scripts before uploading.
3. **Build and upload** runs `steamcmd +login <account> +run_app_build <script> +quit`. Interactive mode (the page default) opens
   SteamCMD in its own console so you can type your password and Steam Guard code; SteamCMD then caches the login, and later
   non-interactive runs (`interactive: false`, used by agents) work until Steam asks again, in which case the operation ends in
   `needs_input`. A Web API key alone cannot upload builds and is not used for it.
4. **An upload never publishes.** The generated build script has no `SetLive`; assign the build to a branch in Steamworks yourself.

Logs: each operation's progress is kept in `<work>\Steam\<game>\logs\<operation>.log`; SteamPipe writes its own logs to the build
output folder.

## Requirements you must provide

* The Steam client signed in (development launch and identity).
* The Steamworks SDK (for `steam_api64.dll`), downloaded and accepted by you.
* For release: a Steamworks partner account, the game's AppID and depot IDs, SteamCMD, and a Steam account with build rights.
* A Web API key only if your own server-side code calls the Steam Web API.

## Known limitations

* `steam_api64.dll` older than SDK 1.59 has no `SteamAPI_InitFlat`; the runtime falls back to the legacy `SteamAPI_Init` and the per-interface flat accessors, so older DLLs work for development checks. Use the current SDK DLL for release.
* Verified here: build, config save/reload, plugin enable, validation, development launch export and Steam client/SDK detection. A live Steamworks init (SteamID, display name) was not completed because the Steam client on the test machine could not sign in (Steam servers unreachable at the time). Production prepare needs Release runtime templates (`CreationEngineDistributionTemplates` in Release); upload needs a registered app.

* Windows x64 only.
* The dedicated-server interface (`engine_steam_server_*`) follows Valve's flat API but was not exercised against a live Steam
  backend; ticket validation reports Steam's verdict through events. The ticket exchange between client and server is the game's
  protocol; the Engine's gameplay protocol has no Steam field yet.
* Local play (player, Play in Editor) starts Steam through the packaged configuration instead of the FRust plugin, because client
  plugins run only in remote clients.
* Interactive upload shows SteamCMD in its own window; its result is the process exit code and SteamCMD's logs.
* Packaging uses the existing exporter and its runtime templates; Release templates must be built for a production package.

## Test entitlement (development only)

Automated and unattended tests of a game's ownership paths need a Steam identity without the Steam client or a login. In
`plugins/steam.config.json` a **development-mode** configuration may carry:

```json
"testEntitlement": {"state": "owned", "steamId": "76561198000000001", "displayName": "Test Player"}
```

`state` is `owned` (signed in, owns the game), `unowned` (signed in, does not own it) or `unavailable` (Steam not reachable).
With it present the host's `engine_steam_*` functions answer from this configuration and the Steam client is never started.
It is configuration only (there is no environment variable), and production mode refuses it three ways: the configuration does
not load, `Validate` reports an error for every action, and `RuntimeJson` never packages it. A production build therefore
cannot carry one, and a development export that does is not an upload candidate (uploads require production mode).
Covered by `CreationEngineSteamSmoke`.
