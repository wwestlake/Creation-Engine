# Material graph assets

Order 003, Step 11 of 13. A material graph is a named asset in the project's VFS. It is saved by the editor, reopened by the editor, and read by the Player and the Server from a package or a project, through one loader. Textures are project assets referenced by id, never file paths, so an export carries everything and runs without the development filesystem.

## The asset

- Kind `AssetKind::material`, media type `application/x-creation-engine-material-graph`, stored at `<game asset root>materials/<name>.material` (`ce::material::MaterialLogicalPath`). The Engine also reads material assets published by Djehuti Texture: media type `application/x-creation-node-graph`, the bare shared `.frgraph` text, named by the asset's display name (`ce::material::IsMaterialGraphAsset`, `DecodeMaterialAsset`). Both forms use the one shared MaterialSystem node set. The Engine writes only its own form, so opening a Texture material in the Materials panel and saving it creates an Engine material.
- The document is JSON: `format`, `version` (1), `name` and `graph`, the graph in the shared `.frgraph` text form (node layout, wiring and values; ids round-trip exactly). A newer document version is reported, not guessed at.
- Names are 1 to 64 letters, digits, spaces, `-`, `_` and `.`; not starting or ending with a space or a dot.
- Saving a name again replaces the asset (same id and version id, revision bumped), as for every generated asset.

## Texture references

Wherever a graph names an image (`layers` of Layer Texture Sample and Triplanar Sample, a `;`-separated list; `texture` of Texture Sample) the value is `asset:<id or version id>`, the same form the game UI documents use. A reference must name an asset of kind `texture` whose payload exists in the project and is an image. Texture sets (media type `application/x-djehuti-texture-set+json`) are registered as `texture` assets but are manifests, not images: the Materials panel does not offer them and a reference to one is a problem that says to reference one of the set's images (`ce::material::IsImageTextureAsset`). A file path, an empty slot, a missing asset, an asset of another kind and a listed asset with no payload each produce a problem sentence that says which.

The material asset records its textures as its `dependencies`. The exporter follows dependencies, so a material's textures travel with it; the exporter also loads every material of the game and stops the export, naming the material and the reference, if one does not resolve.

## One loader everywhere

`ce::material::LoadMaterialLibrary(GameResources)` (`Source/Material/MaterialAssets.h`, library `engine_material_assets`, no GL) reads every material graph asset, compiles each graph and resolves each reference, returning a `MaterialLibrary` of `LoadedMaterial` with its problems. `GameResources` is the one content view every host already has: the editor's project, a package, the isolated export fixture.

| Host | What it does with the library |
|---|---|
| Editor | The Materials panel saves with `SaveMaterialAsset`, lists and reopens saved graphs, and picks textures from the project's texture assets (no file dialog). Saving reads the material back through `LoadMaterialLibrary` and installs it as the named material (`ViewportComponent::ResolveMaterialAssets`, `AssetCatalog::InstallMaterial`), so the editor shows what a package will load. Opening a project or scene installs every saved material the same way. |
| Player | Same viewport path over the package's resources. |
| Server | `RuntimeWorldRunner` loads the library when a world starts (`RuntimeGameSource::loadMaterials`). It renders nothing; it compiles every graph and resolves every reference so a broken material is reported at the authority. |

Problems never stop a world. They are logged and reported in diagnostics: `materials` in `runtime.inspect` (the runner: `materials`, `usable`, `failed`, `problems`) and `installedMaterials` in a client's report (the viewport, including texture decode failures).

## On a placed part

A part drawn from a mesh asset (an entity with `meshAssetId`) may name a material with its `materialName` attribute. Once a material
of that name is installed, the part draws with it instead of its asset's own material; until then, or if the name is unknown, it draws
with the asset's. The attribute is saved with the scene, so the editor, the Player and every client draw the same thing. Other parts
of the same asset are unaffected. A compiled material graph owns the surface colour, so a `Tint` does not apply to a part drawn with one.

## From FRust

A generated surface names its material (`engine_field_mesh`, `engine_geometry_submit_blended`); the name resolves to the installed material asset of that name.

## Verified

- `creation_engine_material_assets_smoke` (no VFS, no GL): document round trip, the shared loader over differently built views of one project (editor lists entries, a package may not) reporting identically, and each diagnostic.
- `creation_engine_material_assets_project`: against a real project, saves two texture assets and a material, refuses graphs with a file path and with a missing asset (leaving the project unchanged), closes and reopens the project, loads the material back with the same graph and the same textures and reads a texture, then saves again and checks it replaced the first.
- `creation_engine_standalone_distribution`: the isolated export fixture now carries a triplanar material over two texture assets. The exported package runs without the VFS and the Player's runtime and viewport, the Server and a joined client each report the material loaded with no problems.
- `CreationEngineLayeredMaterialRenderSmoke`: the layered and triplanar render tests now read their images through asset references; the pixel results are unchanged (blend 185/114, 163/166, 114/185; triplanar range 111..188 against a flat 187..188; compiled constant colour and the fixed PBR path still render).
- Runtime parity (headless and desktop) and the desktop clients test pass with the runner change.

## Limitations

- Texture assets must already be in the project (the Import Hub); the Materials panel only picks from them.
- A graph with a Texture Sample or layer node must have its textures resolvable to be saved; a work-in-progress graph with an unresolvable reference is not saved (compile errors and bad references are reported).
- A material is keyed by name within a project; two games in one project share the name space of their own asset roots only.
- Materials derived from imported glTF models are still built at load from files extracted to a cache and are not material graph assets.
- The Server validates materials but has no GPU path; it cannot report a texture that decodes badly, only one that is missing or unreadable.
- A texture asset replaced in place keeps its version id; the installed texture follows its revision.
