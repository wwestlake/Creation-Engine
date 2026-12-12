# Runtime textures

A game can make textures while it runs, from its own data: a map of a generated world, a heat or damage map, a
procedural pattern with values the player chose. Requirement C-2 in the Engine requirements baseline.

## Referencing one

`runtime:<name>` works anywhere an image texture reference does:

- a material graph's Texture Sample slot,
- a Decal's `texture`,
- a Particle Emitter's sprite `texture`.

The name is 1 to 64 letters, digits, `-`, `_` or `.`. A runtime texture needs no asset. Until the game makes it, it samples as
plain white. One texture exists per name per view, so every material, decal and particle that names it changes together
when it is replaced. A material that uses one saves and exports normally: it depends on no asset. Layer sets (texture
arrays) take texture assets only.

## Making one

There are two sources. Both replace the image the next time it is drawn. The upload happens on the render thread.

1. **Pixels the game computed.** Width × height linear-light RGBA values, top row first, straight alpha. Colour is stored
   sRGB-encoded, like an imported PNG. With `data` set, the values are stored as they are (normals, heights, masks).
2. **An Image Graph asset** made in Djehuti Texture, evaluated with params set from game data. The Engine runs it with
   Djehuti Texture's own Image Lab library (`apps/CreationTexture/ImageLab`, linked into the Engine). It uses the same
   nodes and the same FRust pixel routines, so a graph renders here as it does in Texture. Graphs run on a worker thread,
   one request per name: a newer request replaces one still waiting. The FRust routines compile on the first graph and are
   kept. Params are set by symbol id. Each takes the kind of value the param holds (integer, float or switch). A graph
   that loads a project image or uses another graph reads it from the same game content.

### From a client plugin (FRust)

| Function | Effect |
|---|---|
| `engine_client_texture_pixels(name, width, height, values: Vec<f32>, data: bool) -> bool` | Replaces the image now. Width and height are 1 to 512, and `values` holds width × height × 4 entries. |
| `engine_client_texture_param(name, key, value: f64) -> bool` | Stages a graph param for the next graph request of `name`. |
| `engine_client_texture_graph(name, graph, output) -> bool` | Queues the Image Graph `graph` (`asset:<id or version id>`; a Suite id that already starts with `asset:` is its own reference, and a doubled `asset:asset:` is refused). Its output is chosen by `output`; empty means the first. |
| `engine_client_texture_generated(name) -> i64` | Counts the finished images. It is -1 when the last request failed. |

These are presentation calls. Each player's client makes its own textures, and nothing is replicated. To give every
player the same texture, a server sends the inputs (a seed, a few values) as an event, and each client generates the
texture from them.

### From the Developer API

- `scene.texture.set {name, graph, output?, params?}` queues a graph on the editor viewport.
- `scene.texture.set {name, width, height, pixels, data?}` sets pixels on the editor viewport. Width and height are at most
  256.
- `scene.textures` lists the runtime textures. Each entry gives size, revision, source, state (`queued`, `ready`, `failed`,
  or `unmade` when sampled but never generated), generation count and milliseconds.
- `game.client.inspect` includes the client's `runtimeTextures`.
