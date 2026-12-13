# Content layers, mods and patches

A game runs on its base content plus any number of layers: official patches, DLC, community mods and local tweaks. Layers combine
when the game loads. No base file changes. The same composition runs in Play in Editor, the editor-launched game client, a
`--project` server, the installed Player and the installed server (`Source/Content/ContentLayers.h`).

## A layer

A layer is a folder named by its id:

```
<layer id>/
  layer.json
  files/<logical path>      one file per game resource it replaces or adds
```

```json
{"format":1,"id":"blue-sky","name":"Blue Sky","version":"1.0.0","kind":"mod",
 "description":"Bluer weather.","requires":["patch-1"],"assets":[ ...catalog entries... ]}
```

- `kind` is `patch`, `dlc`, `mod` or `user`. `id` must match the folder name. `version` is a portable identifier.
- `files/` mirrors the game's logical resource paths, for example `files/engine/games/<game>/code/plugins/rules.frust` or
  `files/engine/games/<game>/scenes/<scene>.xml`. A file at a base path replaces that resource. A file at a new path adds one, such
  as a new plugin, sound or texture.
- `assets` adds catalog entries (`AssetDescriptor` JSON). An entry with the id of a base asset replaces it. Its `logicalPath` must
  be provided by a layer or by the base.
- A layer may not replace another layer, a `layer.json` or a load order.

## Load order and conflicts

The load order lists the enabled layers, lowest priority first. When two enabled layers provide the same path, the later one wins.
Every such path is reported as a conflict, with the winner and the layers it overrides. Nothing is chosen silently. The whole stack
is refused, and the game does not start, when:

- the load order names a layer that is not installed, or names one twice;
- a layer's `requires` is not enabled before it;
- a layer is invalid (bad `layer.json`, unsafe path, unreadable file, an asset entry naming a missing path);
- two installed layers have the same id.

Layer files are hashed when the stack is composed. A file that changes on disk after that is refused when read.

## In the editor

Layers of a game live in its project at `engine/games/<game>/layers/<id>/`. The saved load order is
`engine/games/<game>/layers/load-order.json` (`{"format":1,"enabled":[...]}`). No file means the base game only.

- **View → Content Layers** lists every layer, the enabled ones first in load order. Tick a layer to enable it, move it up or down,
  then **Save load order**. The panel shows the conflicts, the replaced and added paths, and any problem. The next Play or game
  client start uses the combination. Nothing is rebuilt.
- Developer API: `content.layers` (report), `content.layers.set {enabled}` (composes, then saves the order or refuses it),
  `content.layer.write {layer, path, text|base64}` and `content.layer.remove {layer, path?}`. See `DEVELOPER_API.md`.
- Every start writes one line to the log, for example
  `Content layers: a 1.0, b 2.0; 2 replaced, 1 added, 1 conflict(s): .../rules.frust (b over a).`
  `game.client.inspect` returns the full report as `contentLayers`.
- A `--project` server and the console client take `--layers a,b` (or `none`) to try a combination for one run without changing
  the saved order. The editor's `--join` client uses the saved order.

## Installed games (patches for client and server)

Ship a patch as a layer folder. The base package is never re-exported or replaced.

- `<install>/layers/<id>/`: patches and DLC shipped with the client or server distribution. Put the same layer in both.
- `<data>/layers/<id>/`: the player's own mods, in the game's data directory (`--data-dir`).
- The order is `--layers a,b` (or `none`) when given, else the first `load-order.json` found (data directory first, then install),
  else none.
- The server also takes `--layer-dir <folder>`. A Player that hosts a server passes its data directory's `layers/` and its own load
  order, so the hosted server runs the same content.
- A saved world stays bound to the base content id (`CheckWorldVersion`). Adding or removing layers does not lock a world out.

## Version check on connect

The challenge and hello messages carry the game identity: application, version, content identity and the enabled layers
(`id@version#digest`, in load order). The content identity is the base content id combined with every layer identity. With no layer
it is the base content id unchanged. A client refuses a server whose identity differs before it sends anything else, and it names
the difference: `Content layers do not match: missing here: b@2.0` or `different: b (2.1 here, 2.0 there)`. The server refuses a
mismatched hello with `incompatible_game_content` and logs the same sentence. An authored game (a `--project` server and the
editor's `--join` client) uses `project:<project>/<game>`, version `authoring`, as its application.

## Limits

- A layer cannot add a new scene to the game's scene list: the game document is not layered. A layer can replace an existing
  scene's content.
- Game databases (`GAME_DATA.md`) and Game UI documents read the base content, not the layers.
- Asset packs (`packs/<id>/<version>/`) are not layered.
- Up to 256 layers and 20,000 files per layer; 512 MiB per file.
