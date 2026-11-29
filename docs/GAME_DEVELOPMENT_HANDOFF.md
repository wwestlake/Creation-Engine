# Djehuti Engine game development handoff

**For Claude Code. Review only until the Executive Director authorizes building, running, or editing.** Claude owns the first game's implementation and content. Codex owns Engine and shared runtime changes.

## Workspace and ownership

| Location | Use |
| --- | --- |
| `D:\0000-VRGame` | First game's local Git repository on `main`. The checkout contains `CGEF_Software_Design.tex`, `Game_Concept_Overview.tex`, the notebook and design directories. No remote was configured when inspected. |
| `D:\CreationSuite-Workspaces\DjehutiSuite` | Canonical Suite checkout. Read `AGENTS.md` and `docs\MULTI_AGENT_WORKFLOW.md`. |
| `D:\CreationSuite-Workspaces\DjehutiSuite\apps\CreationEngine` | Engine submodule. Source, `EngineCore` contracts, `docs`, `tests`, `BuiltInPlugins`, `assets\EnginePack` and canonical `build`. |
| `D:\CreationSuite-Workspaces\DjehutiSuite\shared` | Shared AssetSystem, VFS, FrustPluginRuntime, NodeSystem, MaterialSystem and UI libraries. |
| `D:\CreationSuite-Workspaces\DjehutiSuite\services\VfsService` | VFS service. Read and write projects through the service or normal Engine authoring tools. |
| `D:\CreationSuite-Workspaces\DjehutiSuite\third_party\FrustLang` | Suite-pinned FRust source and runtime libraries. |

After authorization, work in the game repository and the Executive Director's designated game VFS project. No live VFS ID for the first game has been confirmed. Suggested new source directories are `D:\0000-VRGame\game\frust`, `D:\0000-VRGame\game\assets` and `D:\0000-VRGame\game\config`. Commit source scripts, asset source and licence metadata, portable config, and reproducible import or export inputs. The authored VFS project is the runtime source of truth. Its logical game roots are `engine/games/<game-id>/code/`, `assets/` and `scenes/` beneath the same game directory.

Keep credentials, diagnostic tokens, machine paths, caches, export binaries and world data outside Git. `Secrets/`, Engine source, Suite shared source, dependency installations, other apps and Suite settings are outside Claude's write scope. Use the single shared Engine checkout and build. Avoid dependency installation or updates during game work.

## Build and test

The configured Windows x64 build uses Visual Studio 2022 MSVC, Windows SDK 10.0.19041.0, CMake, PowerShell, Git and Python 3. The canonical `build\CMakeCache.txt` has the installed dependencies.

| Dependency | Path |
| --- | --- |
| Visual Studio 2022 Enterprise | `D:\Program Files\Microsoft Visual Studio\2022\Enterprise` |
| CMake | `C:\Program Files\CMake\bin\cmake.exe` |
| Git | `C:\Program Files\Git\cmd\git.exe` |
| Installed Suite VFS service | `D:\Program Files\Djehuti Suite\Services\DjehutiSuiteVfsService.exe` |
| JUCE | `D:\JUCE2\JUCE` |
| Existing LLVM 18.1.6 CMake package | `D:\000 Creation Suite\apps\CreationEngine\vcpkg_installed\x64-windows\share\llvm` |
| Jolt | `D:\vcpkg\packages\joltphysics_x64-windows` |
| OpenXR SDK and loader | `D:\CreationSuite-Workspaces\openxr-deps\x64-windows` |
| zlib and ixwebsocket | `D:\CreationSuite-Workspaces\vcpkg\packages` |
| FRust grammar tools | `D:\tools\winflexbison` |
| Python used by current CTest | `C:\Users\wwestlake\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe` |

Use one active build, one core and Debug for development. The editor uses its incremental build entry point. A clean or full editor build requires separate approval. Use these commands only once authorization covers Engine verification.

```powershell
Set-Location 'D:\CreationSuite-Workspaces\DjehutiSuite\apps\CreationEngine'
$env:TMP = (New-Item -ItemType Directory -Force 'build\game-dev-tmp').FullName
$env:TEMP = $env:TMP
.\scripts\Build-EditorIncremental.ps1 -Configuration Debug
cmake --build build --config Debug --target CreationEngineDistributionTemplates --parallel 1

ctest --test-dir build -C Debug -R '^creation_engine_(headless_ticks_smoke|vr_gameplay_smoke|game_ui_smoke)$' --output-on-failure
ctest --test-dir build -C Debug -R '^creation_engine_(authoritative_gameplay|spatial_streaming|game_ui_desktop|vr_gameplay_desktop|standalone_distribution)$' --output-on-failure
ctest --test-dir build -C Debug -R '^creation_engine_' -j 2 --output-on-failure
```

Run `creation_engine_vr_gameplay_desktop` for headset-free stereo through the desktop mirror. The working example `tests\VrGameplayIntegration.py` enables `DJEHUTI_DEV_VR_FIXTURE=1`, launches `--vr-sim` and sends poses and controls to `vr.input`. `creation_engine_openxr_runtime_smoke` is the separate physical probe. [OpenXR gameplay guide](https://github.com/wwestlake/Creation-Engine/blob/master/docs/VR_GAMEPLAY.md)

## Editor and gameplay

Use the canonical Engine directory to launch the editor or run a headless smoke test.

```powershell
$editor = (Resolve-Path 'build\CreationEngineEditor_artefacts\Debug\DjehutiEngineEditor.exe').Path
$server = (Resolve-Path 'build\CreationEngineServer_artefacts\Debug\CreationEngineServer.exe').Path
& $editor
& $server --ticks 8
```

In the editor, open the designated Suite project. **Game → Run Client** starts local play. **Game → Run in VR** uses the same game and authority with OpenXR. Enable **Game → Gameplay Presentation** for both desktop and VR as appropriate. To explore a generic sample, use **Game → Create OpenXR Gameplay Lab** in a disposable project. **Game → Create Deployment Lab** supplies startup UI and export profiles when ENG-011 is available.

```powershell
& $server --project $projectId --game 'OpenXR Gameplay Lab' --world lab --provider sqlite --store $serverStore --gameplay-port 27640 --credentials $accountFile --region-size 4 --stream-radius 1
& $editor --join 127.0.0.1 --gameplay-port 27640 --world lab --player alice --project $projectId --game 'OpenXR Gameplay Lab'
& $editor --join 127.0.0.1 --gameplay-port 27640 --world lab --player bob --project $projectId --game 'OpenXR Gameplay Lab' --vr
```

Set `$projectId` to the saved Suite project ID. Set `$serverStore` to a writable directory outside the checkout, and `$accountFile` to the external account JSON file. Run the server in its own shell. Set each player's distinct credential as `DJEHUTI_GAMEPLAY_SECRET` in that player's shell. Follow [authoritative gameplay](https://github.com/wwestlake/Creation-Engine/blob/master/docs/AUTHORITATIVE_GAMEPLAY.md) for the credentials file schema and local durable-world settings.

The Debug template build stages `build\runtime-templates\Debug\client` and `server`. Use **Game → Export Standalone Game**, or run the following against a saved Deployment Lab profile. Assign `$projectId` to the disposable Suite project ID first.

```powershell
$distribution = Join-Path (Resolve-Path 'build') 'deployment-lab-export'
$exportLog = Join-Path (Resolve-Path 'build') 'deployment-lab-export.json'
& $editor --export-game --project $projectId --game 'OpenXR Gameplay Lab' --profile verify-combined --output $distribution --result $exportLog
& "$distribution\client\DjehutiGamePlayer.exe" --play --world lab --data-dir "$distribution-user"
& "$distribution\server\CreationEngineServer.exe" --data-dir "$distribution-server-data" --world lab --gameplay-port 27640 --credentials $accountFile
& "$distribution\client\DjehutiGamePlayer.exe" --join 127.0.0.1 --gameplay-port 27640 --world lab --player alice --data-dir "$distribution-user"
```

Choose a fresh destination. Use `--play --vr` or add `--vr` to the join command for OpenXR. Saves and logs go under a writable `--data-dir` outside the distribution. The [deployment guide](https://github.com/wwestlake/Creation-Engine/blob/feat/eng-011-standalone-deployment/docs/STANDALONE_DEPLOYMENT.md) covers GUI executable exit handling, runtime dependencies, simulation and verification limits.

## Game APIs and examples

| Capability | Start here |
| --- | --- |
| FRust behavior, lifecycle and app isolation | [FRust behavior lifecycle](https://github.com/wwestlake/Creation-Engine/blob/master/docs/FRUST_BEHAVIOR_LIFECYCLE.md), `Source\Frust\EngineFrustHost.cpp` and `tests\RuntimeParityFixture\runtime-probe.frust`. Attach a Behavior Pod to scene entities. |
| Entities, spatial streaming, generated mesh and collision | [Spatial world](https://github.com/wwestlake/Creation-Engine/blob/master/docs/SPATIAL_WORLD.md), `Source\Gameplay\SpatialBindings.cpp` and `tests\SpatialFixture\gameplay-probe.frust`. Submit geometry through the FRust host and use stable Instance IDs. |
| Physics and shared interactions | [Authoritative gameplay](https://github.com/wwestlake/Creation-Engine/blob/master/docs/AUTHORITATIVE_GAMEPLAY.md), `Source\Physics\PhysicsWorld.h` and `tests\GameplayFixture\gameplay-probe.frust`. Route game requests through authority and let Jolt own simulation. |
| Persistent sessions and queries | [SQLite](https://github.com/wwestlake/Creation-Engine/blob/master/docs/SQLITE_PERSISTENCE.md), [RocksDB](https://github.com/wwestlake/Creation-Engine/blob/master/docs/ROCKSDB_PERSISTENCE.md), [portable queries](https://github.com/wwestlake/Creation-Engine/blob/master/docs/PORTABLE_PERSISTENCE_QUERIES.md) and `EngineCore\include\engine\persistence.h`. FRust gameplay uses the documented application state calls. |
| Assets and VFS | [Object model](https://github.com/wwestlake/Creation-Engine/blob/master/docs/OBJECT_MODEL.md), [model import](https://github.com/wwestlake/Creation-Engine/blob/master/docs/MODEL_IMPORT_CONTRACT.md) and `Source\Project\EngineGameDocument.h`. Reference stable scoped IDs or exact pack versions. |
| Game UI and Interface Designer | [Game UI](https://github.com/wwestlake/Creation-Engine/blob/master/docs/GAME_UI.md), `Source\GameUi\GameUiDemo.cpp` and `tests\GameUiIntegration.py`. Author UI in the game VFS and use the existing FRust events and bindings. |
| VR and mixed sessions | [OpenXR gameplay](https://github.com/wwestlake/Creation-Engine/blob/master/docs/VR_GAMEPLAY.md), `EngineCore\include\engine\vr_gameplay.h` and `tests\VrGameplayIntegration.py`. Keep gameplay rules presentation-independent. |
| Developer API | [Developer API](https://github.com/wwestlake/Creation-Engine/blob/master/docs/DEVELOPER_API.md), `scripts\developer_api.py` and `tests\DeveloperApiIntegration.py`. Use authenticated loopback discovery, inspect the command schema, and use control privileges only for approved automation. |

For authorized Developer API work, start the host with `DJEHUTI_DEV_ENABLE=1`, `DJEHUTI_DEV_PORT` and distinct read and control credentials as described in the Developer API guide. Set `DJEHUTI_DEV_URL` to the selected loopback endpoint and inject a single credential as `DJEHUTI_DEV_TOKEN` in the client shell. Run the commands from the Engine directory.

```powershell
$python = 'C:\Users\wwestlake\.cache\codex-runtimes\codex-primary-runtime\dependencies\python\python.exe'
& $python -B scripts/developer_api.py discover
& $python -B scripts/developer_api.py run runtime.inspect
```

## Git and escalation

Create focused game branches from `D:\0000-VRGame` after authorization. Review and stage exact paths. The game repo has no configured remote, so agree on a remote and review workflow before publishing. Keep Engine defects out of game commits. Record the Engine ref, exact command, fixture, expected and observed results, and a sanitized log. Report the issue in [Creation-Engine](https://github.com/wwestlake/Creation-Engine/issues) and link it to the [Creation Suite Road Map](https://github.com/users/wwestlake/projects/19). Codex uses a task branch from clean Engine `master`, pushes a focused PR, and the Executive Director reviews and merges. The Suite gitlink update follows the reviewed Engine merge.

## Current acceptance

A Debug Deployment Lab client, server and `distribution.zip` are staged at `D:\CreationSuite-Workspaces\DjehutiSuite\apps\CreationEngine\build\eng011-distribution\Djehuti-Deployment-Lab-Debug`. Use the [deployment guide](https://github.com/wwestlake/Creation-Engine/blob/feat/eng-011-standalone-deployment/docs/STANDALONE_DEPLOYMENT.md) for the scope of Windows package verification.

The installed Suite VFS service rejected the current Engine's saved-project manifest transaction while creating the Deployment Lab. The source version supports the required manifest compare-and-swap operation. The installed service needs a compatible update before verifying editor profile save and reuse or authoring in a live project on this machine. The standalone package uses its own read-only resource reader.

ENG-010 Windows Debug and software VR regression passed. Oculus 1.208.0 was detected, but headset discovery returned `XR_ERROR_FORM_FACTOR_UNAVAILABLE`. Stereo hardware presentation, controller profiles, haptics and physical performance still need verification. Production account integration, public Internet transport protection and storefront integration are separate deliverables. See the [Engine readiness report](https://github.com/wwestlake/Creation-Engine/blob/feat/eng-011-standalone-deployment/docs/ENGINE_READINESS.md) and the [standalone verification status](https://github.com/wwestlake/Creation-Engine/blob/feat/eng-011-standalone-deployment/docs/STANDALONE_DEPLOYMENT.md) before assuming a deployment configuration is ready.
