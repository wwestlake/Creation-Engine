# Order 006 — Release Engineering and Distribution: progress

Started 2026-12-03. Target release: **1.0.2** (tag `creation-engine-v1.0.2`). Status: **in progress; nothing published.**

## Work items

| Item | State |
| --- | --- |
| WO-006-01 remove diagnostic tracing (`/VERBOSE`, relink block, relink-log upload); functional fixes, S3 LLVM, build-object cache (rehearsal only) kept | Done (commit on PR 175) |
| WO-006-02 docs: `BUILD.md`, `BUILD_OPTIMIZATION_METHOD.md`, `ORDER_005_PROGRESS.md` (+ `INSTALLER.md`) | Done |
| WO-006-03 version 1.0.2: version is derived from the tag only (installer name/metadata, manifest, Editor/Player/Server version resource via `CREATION_ENGINE_VERSION`, zip name); rehearsal default set to 1.0.2; copyright/company in installer, resources, About, README, LICENSE | Prepared; verified by the post-merge cloud run |
| WO-006-04 integrate into PR 175, review, report | Pushed to PR 175; awaiting Executive Director merge |
| WO-006-05 cloud release verification after merge | Not run |
| WO-006-06 distribution interface | Documented in `docs/INSTALLER.md`; website integration unverified (repository not accessible) |
| WO-006-07 release notes, tag, publication | Awaiting authorization; tag not created |
| WO-006-08 closeout | This file; to be completed after publication |

## Cloud runs

| Run | Branch | Result |
| --- | --- | --- |
| [47235605305](https://github.com/wwestlake/Creation-Engine/actions/runs/47235605305) | `feat/engine-copyright-standard` (rehearsal, 1.0.1) | Success, 35 min: Release Editor/Player/Server/templates, installer, clean-machine install+uninstall check; Setup exe metadata 1.0.1 / LagDaemon Software / © 2026 William W. Westlake, Jr. |

## Files modified (release engineering)

`.github/workflows/release.yml`, `CMakeLists.txt`, `docs/BUILD.md`, `docs/BUILD_OPTIMIZATION_METHOD.md`, `docs/INSTALLER.md`,
`docs/ORDER_005_PROGRESS.md`, `docs/ORDER_006_PROGRESS.md`; copyright standard in installer, `Source/MainComponent.cpp` About text, README, LICENSE.

## Pull requests

PR 173 (build optimization), PR 174 (installer), [PR 175](https://github.com/wwestlake/Creation-Engine/pull/175) (copyright + release pipeline fixes; open).

## Release notes (draft 1.0.2)

First release with the Windows x64 installer (`DjehutiEngine-1.0.2-Windows-x64-Setup.exe`) and portable archive (`creation-engine-v1.0.2.zip`),
built by the cloud pipeline. Copyright © 2026 William W. Westlake, Jr., LagDaemon Software. Unsigned installer (SmartScreen warns).

## Outstanding issues

* Existing unpublished tag `creation-engine-v1.0.1` (points at a broken workflow) is preserved; not deleted.
* Website discovery of the new asset name unverified.
* Editor/Server Release links no longer use `juce_recommended_lto_flags` (performance trade-off).
* Installer unsigned; Editor writes `logs\` beside the exe under Program Files.
* Uncommitted unrelated change in `Source/MainComponent.cpp` (developer-API registry) left out of PR 175.
* Not yet verified: published release, public download, launching a downloaded installer.
