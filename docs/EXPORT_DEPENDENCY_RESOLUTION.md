# Export dependency resolution (CE order 2026-12-22, section 3)

The exporter packages what the game needs. It used to include only assets reachable through scenes, the game document, UI and packs, plus the game's own folders. Anything a game names only by data (an item catalog saying `"object": "SF_Item_Belt"`, an object definition saying `materialName="M_Leather"`, a script spawning a definition by name) was left out, and the packaged game logged "Object definition ... was not found", "no material M_Wool" and "Packaged model is unavailable". Strataforge worked around it with 411 hand-listed `asset:` include rules. They are no longer needed.

## What the resolver does

After the existing roots are collected (scenes, game document, game folders, audio, material graphs, UI, explicit include rules), `Discovery::resolveReferences` (Source/Deployment/Exporter.cpp) runs a worklist over every packaged text resource (`.json .objdef .frgraph .xml .scene .frust .txt`):

1. **Catalog references.** `asset:<32 hex>` with an optional `@<version>` found in a document must resolve in the project catalog. The asset is added with its own dependencies (`AssetDescriptor::dependencies`, compressed GPU textures, glTF buffers and images, neighbouring files) and its text is scanned in turn. A reference that does not resolve stops the export and names the reference and the document that holds it. Required assets are never dropped silently.
2. **Name references.** Gameplay data addresses object definitions and materials by name. Every identifier-like token in a scanned document (3 to 96 characters of letters, digits, `_`, `-`, compared case-insensitively) that equals the display name or file name of a registered object definition or material adds that asset. Tokens that match nothing are ordinary text and cost nothing. A name that does not exist is not an error, because most text is not a reference.
3. **Cycles and duplicates.** The worklist is keyed by asset identity (`assetsSeen`) and resource key (`scanned`), so cycles end, and an asset reached many ways is packaged once.
4. **Explicit rules stay.** Profile `include` rules (`asset:<id>[@<version>]`, a VFS path, or a directory ending in `/`) still work for dependencies that no document names, such as a reference built by script from parts. Rules are processed before resolution, so what they add is scanned too.

The scanning rules are in `Source/Deployment/ReferenceScan.h` and tested in isolation by `CreationEngineReferenceScanSmoke` (reference forms, near-misses, name extraction, linear time on megabyte documents).

## Exclusions (CE order 2026-12-22, closeout section 5)

A profile may carry `"exclude": [...]` with the same rule forms as `include`: `asset:<id>[@<version>]`, one VFS path, or a directory ending in `/`. Rules are validated with the profile (same limits and path checks) and edited in the export dialog.

Precedence, identical on every export of the same project and profile (`Source/Deployment/ExportRules.h`):

1. **Required content always ships.** Anything a packaged scene, the game document, UI, pack, asset dependency, `asset:` reference or name reference needs is required. An exclusion that matches required content is a **conflict** and fails the export. The error lists every conflict: the item, what required it ("required by name reference in <document>") and the rule.
2. Otherwise `exclude` wins over `include` directory rules, the authored-folder sweep, and the neighbour files swept in beside a model. Each skipped item is recorded in `metadata/export-manifest.json` under `excluded` (path and rule).
3. An exact `include` (an `asset:` rule or a single path) that an `exclude` rule also matches is a conflict, never a silent loss.

Because the verdict depends only on whether anything required the item, not on the order things were discovered, the manifest stays reproducible (resources and `excluded` are both ordered by key; no times or machine paths).

Verified on the Strataforge project (`--export-game --validate`, 2026-12-22 Debug editor): see `docs/CLOSEOUT_2026_12_22.md`.

## The export manifest

Every package contains `metadata/export-manifest.json`: for each packaged resource its path, the asset identity (id and version) when it is a catalog asset, and its origin, the first thing that needed it ("authored game content", "reference in <document>", "name reference in <document>", "explicit include rule <rule>"). It is ordered by resource key and holds no times or machine paths, so the same project and profile produce the same file. `metadata/shader-cache.json` records where the packaged shader binaries came from.

## Strataforge result

| Export | Manual include rules | Resources | Result |
| --- | --- | --- | --- |
| Interim reference (`game/export/strataforge-release-profile.json`, game repo) | 411 | 1,117 | warnings gone |
| Automatic (`strataforge-release-auto.json`) | 0 | 1,114 | equipment, garments, item models and materials present; the exported game logs none of the earlier warnings |

The automatic package omits 25 object definitions the interim profile listed (`sf-floor`, the `sf-wall-*` set, `ce-shadowgrate`, ... : definitions no scene, script or catalog names) and adds one asset the hand list had missed (`SF_Workshop_Console.glb`). The 411-rule profile is kept as the known-good reference.

## Limits

- A reference assembled by code at run time (`"SF_" + kind`) cannot be seen. Declare it with an include rule or list the assets in a game data document that the game ships.
- Names are matched against object definitions and materials only. Other kinds are reached by catalog reference.
- Exclusions never remove required content (next section). The built-in `PrivatePath` exclusions for secrets, credentials and binaries remain in force.
