# Asset pipeline: compressed textures, streaming, reports

## Image assets

A standalone image (PNG, JPEG, TGA, BMP) becomes an image asset of the open game: kind texture, category "Image", at
`images/<name>.<ext>` under the game's asset root (`Assets/ProjectContentAssetStore::registerImage`). One asset serves every use
that names an image by `asset:<id>`: game UI `image`/`icon` properties, an item definition's `icon`, material texture slots,
decals. Registering the same name again (or naming the asset) saves a new revision of the same asset, so its id and every
reference to it stay the same; there is no duplicate. Three routes, one rule:
- the Import panel (drop or browse an image file; Reimport updates it),
- a Suite tool's drop into the project's VFS `Imports/` folder (result in `Imports/.results/<file>.json`, as for glTF),
- the Developer API `assets.image.register` (base64 bytes, or the path of an entry already in the project).

Step 8 of the Engine completion order (baseline item 18: O-5.3-b, c, d).

## Compressed textures

Every image texture asset of a project (`AssetKind::texture`, an image, not a texture set) gets a compressed form:

- **Formats.** BC1 for opaque colour, BC3 for colour with any alpha below 255 (and grey plus alpha), BC4 for one channel. One
  channel still samples as red only, as the uncompressed image did. BC1 and BC4 take 8 bytes per 4 x 4 block, BC3 16: video
  memory is a sixth to an eighth of the RGBA8 image with mips (four to eight times less).
- **Mips.** The full chain down to 1 x 1 is made once, at build time (2 x 2 box filter), not by the driver at load.
- **Where it lives.** A *computed* asset of the project (docs/architecture/Suite-Asset-Pipeline-Model.md): kind texture, media
  type `application/x-djehuti-gpu-texture`, category "Compressed texture", one dependency (the image's id and version), at
  `Derived/textures/<source id>.djgt`. There is one per source; a rebuild replaces it. Deleting the image in the Content
  Browser deletes it too, and it does not count as a "user" of the image. Image pickers do not list it.
- **Payload (DJGT, version 1).** "DJGT", version, format, width, height, level count, the source's revision, CRC-32 and size, the
  source's channel count, then a 16-byte record (width, height, offset, size) per level and the block data. A reader checks
  every level's size and bounds; a truncated or foreign file is refused.
- **When it is made.** Images arrive in a project from Djehuti Texture (or another Suite tool), not through an Engine import,
  so the editor watches for them: on opening a project and whenever the project's revision changes, the background builder
  (`Assets/TextureDerivatives`) finds every image without an up-to-date compressed form, compresses one at a time on a worker
  thread and saves each on the message thread. **Game > Export** builds whatever is still missing before it reads the project.
  `assets.textures.compress` (Developer API) queues them, or builds them at once with `wait`.
- **Up to date** means the compressed asset depends on the image's current version id and its header's source revision is the
  image's current revision (a re-saved image keeps its version id and gets a new revision).
- **Use.** Material texture slots, decals and particle sprites read the compressed form when it is up to date
  (`material::ReadTextureForGpu`) and fall back to the image otherwise, never to nothing. Layer sets (Layer Texture Sample,
  Triplanar) still use the images. An export ships each texture's compressed form with it.
- **No S3TC in the driver.** BC4 is core OpenGL; BC1 and BC3 need `GL_EXT_texture_compression_s3tc`. Without it the levels are
  decoded on the CPU and uploaded as RGBA8 (logged once).

## Streaming

Compressed material textures stream by mip level (`Render/TextureStreamer`, one per view):

- A texture starts with only its **tail** in video memory: the levels at most 64 pixels across (`DJEHUTI_TEXTURE_TAIL`).
- Each frame, every draw notes on each texture it binds how many pixels across the object covers (its bounds, scale,
  distance and the projection). The finest level any frame asked for is **held** for 3 s (`DJEHUTI_TEXTURE_KEEP_SECONDS`).
- Finer levels are read again from the project or package **on a worker thread** (at most two reads at once) and uploaded at
  the next bind, as a new texture object holding exactly the levels needed.
- A texture nobody needs any more falls back to its tail, which is kept in memory, so that costs no read.
- **Budget.** When the textures' targets together pass the budget (512 MB, `DJEHUTI_TEXTURE_BUDGET_MB`), the least recently
  needed ones are held one level coarser at a time until they fit.
- `game.client.inspect` → `textureStreaming` lists each texture: format, size, tail, resident, wanted and target level,
  bytes resident and full, reads, evictions; with totals (resident, full, budget, reads, evictions, budget holds, bytes read).

## Reports

`assets.report` (editor, read) and `game.client.inspect` → `assetMemory`:

- **Size.** Every asset (latest version): stored bytes, number of versions; totals by kind, for the latest versions and for all
  versions; the 15 largest; image bytes against compressed bytes.
- **Compressed state.** For each image: its compressed asset, format, size, levels, whether it is up to date, the RGBA8 video
  memory it would take and the saving.
- **Dependencies.** What each asset depends on and what uses it: declared dependencies plus every asset id or version id found
  in the text of the project's documents (scenes, games, materials, object definitions, UI, metadata, scripts, pods). A
  reference that names nothing in the catalog is listed under `missing`. Assets nothing uses are listed under `unused` (games,
  scenes, audio, scripts and pods are reached from outside the catalog and are not listed).
- **Packs.** The pack assets the open scene places, with instance counts and payload bytes (packs live in the Suite's pack
  store, not the project catalog).
- **Memory.** What a view holds in video memory: each mesh (vertices, indices, bytes) and texture (size, compressed, resident
  level, bytes), with totals. `assets.report` gives the editor view's; `game.client.inspect` the game client's.

## Not done

- Textures inside glTF/GLB models (base colour embedded in a model) are not compressed or streamed.
- Layer sets (texture arrays) are not compressed.
- Meshes are not optimised at import (vertex cache order, quantisation) and do not stream; only world regions stream.
- The Engine's own image import (Import panel) makes a placeable textured cube (kind render), not a texture asset, so it does
  not produce a compressed form; texture assets come from Djehuti Texture.
- No BC5 (two-channel normal maps), BC6H/BC7, or ASTC (mobile); colour is compressed in the stored (sRGB-encoded) space, as the
  image uploads today.
- The report is a Developer API result, not an editor panel.
