# Items and inventories

`Source/Items/ItemSystem.h` is the Engine's generic item and inventory model. The Engine owns the model and enforces the
rules a game gives it. The game owns the content and meaning: its catalog, which entities are containers, what slots
are called and accept, and what an item does when used. Nothing in the Engine knows any one game.

## Model

**Definition** (from the game's catalog, JSON): `id`, `name`, `category`, `description`, `icon`, `tags`, `maxStack`,
`mass` (kg), `volume` (l), `object` (the object definition spawned when the item is placed in the world, which supplies
visuals, physics and collision), `durability`, `fits` (slot kinds it can be worn or held in), `socket` (preferred
attachment socket), `grip`, `container` (when the item holds other items), `properties` (functional attributes) and
`behaviors` (event to game request name). `properties`, `grip` and `behaviors` are opaque to the Engine.

**Instance**: id (64-bit, stable across save and reload), definition, quantity, condition, instance `properties`
(overrides; `Property()` falls back to the definition) and its one **Location**: a container and an optional slot.

**Containers**
- `entity:<instanceId>`: a game attaches a container to any entity (character, chest, horse, wagon, building).
- `item:<itemId>`: the inside of an item whose definition has `container` (backpack, pouch, saddlebag). Nesting is
  unlimited; an item can never go inside itself or anything it holds.
- `world:<instanceId>`: the item lies in the world as that entity. Holds exactly one item; its contents go with it.

A container spec has general `storage` (with rules), named `slots`, and an optional `totalMass` carry limit that counts
everything inside it however deeply nested. A **slot** has a `name`, a `kind` (matched against an item's `fits`), a
`role` (`stored`, `equipped` or `held`) and a `socket` (the visual attachment point on the rig, separate from the
logical slot). **Rules** (storage or slot): `maxEntries` (stacks; a slot defaults to 1), `maxMass`, `maxVolume`,
`accept` (any of these tags), `require` (all of these), `reject` (none of these), `acceptContainers`. There is no
universal grid or dimensional storage; a game that wants one builds it from these rules or its own checks.

**States** follow from the location: in an `equipped` slot the item is equipped, in a `held` slot it is held, in a
`world:` place it is placed, anywhere else in a container it is stored. Every transition is one `Move`.

**Stacking**: identical items (same definition, condition and instance properties) merge up to `maxStack`; a move of
part of a stack splits it. Container items never stack.

## Authority, persistence and replication

The server's `WorldSession` owns the `ItemWorld`. Every change goes through it, so a modified client cannot bypass
the rules. Each checkpoint writes one row per changed container (`engine.items.<container>`, beside the game's keyed
arrays) in the same transaction as the world; a restored world reloads them, so inventories survive save and reload.

Each client is sent, reliably and only on change, the containers it may see: its character's container and everything
inside it, plus containers opened for it (`engine_item_access`). It also gets the definitions those items need.
`GameplayClient::Items()` is a read-only replica with the same query API. What other players see on a character
(worn clothing, a holstered knife) is the attached entity visuals, which stream like any entity.

## Item content

Items are game content, not code. When a world starts, the Engine reads the game's `content/items/` folder (under the
game's code root, `engine/games/<id>/code/content/items/`) and defines, in path order:

1. every `*.sockets.json` (a socket array, or `{"sockets":[...]}`), then
2. every `*.item.json` (one definition) and `*.items.json` (`[...]` or `{"items":[...]}`).

A bad file refuses the world start and names the file. Content layers compose these files path by path: a layer adds
items with new files and replaces an item (an artistic variation, a rebalance) by shipping the same path. An item's art
is its `object` (an Object Definition naming the model asset) and its `icon` (an image asset for inventory views), so
art is replaced by republishing those assets, with no code change. Plugins may still define items at
`on_world_started` (a server administrator's own items, for example).

`engine_content_text(name) -> text` (shared) returns any document under `content/` as text ("" if missing), for a
plugin's own tables such as a body's container layout or a default shop offer.

## FRust API (server)

| Function | Purpose |
|---|---|
| `engine_item_define(json) -> bool` | Define one item, or a catalog (`[...]` or `{"items":[...]}`). |
| `engine_item_container_attach(entity, spec_json) -> bool` / `_detach(entity)` | Make an entity a container, or stop (must be empty). |
| `engine_item_entity_container(entity) -> text`, `engine_item_inside(item) -> text` | Container names. |
| `engine_item_create(def, qty, container, slot) -> id` | 0 on refusal; `engine_item_last_error()` says why. |
| `engine_item_move(id, qty, container, slot) -> id` | Transfer, equip, hold, store; qty 0 = whole stack. Returns the stack at the destination. |
| `engine_item_can_move(id, qty, container, slot) -> bool` | Check without moving. |
| `engine_item_drop(id, x, y, z) -> entity` | Spawn the definition's object and place the item in the world as it. |
| `engine_item_pick_up(id, container, slot) -> id` | Move a placed item into a container and remove its world entity. |
| `engine_item_destroy(id)`, `engine_item_set_quantity(id, n)` | Remove or consume (0 destroys). |
| `engine_item_quantity / _definition / _container / _slot / _state / _condition / _mass` | Read an instance. State: 0 none, 1 stored, 2 equipped, 3 held, 4 world. |
| `engine_item_set_condition(id, value)` | Clamped to 0..durability. |
| `engine_item_property_number / _property_json / _set_property_json` | Instance properties, falling back to the definition. |
| `engine_item_definition_json(def) -> text` | A definition as JSON. |
| `engine_item_contents_count / _contents_at / _in_slot / _count / _contents_mass` | Query containers. `_count(container, def, nested)`. |
| `engine_item_access(player, container, open) -> bool` | Let a player see a container that is not theirs (a chest they stand at). |

## Not yet here

- Equipment on the body (sockets, shown items, VR draw/holster, desktop keys, item requests) is in `docs/EQUIPMENT.md`.
- Client-side FRust access to the replica. (Outfitting is game content: a game builds it from the server API, reading
  its server administrator's settings from session parameters with the `engine_json_*` queries.)
- A world entity destroyed by other means leaves its `world:` item behind; the game should pick it up or destroy it.
