# Equipment on the body

Worn and held items shown on characters, and the VR and desktop ways a player draws, holsters, stows and drops them.
Built on the item model (`docs/ITEMS_AND_INVENTORY.md`). The Engine provides the general parts; a game defines the
arrangement (which slots a character has, which socket each uses, what fits where, quick keys) and the catalog.

Code: `Source/Items/Equipment.{h,cpp}` (pure logic, juce_core), `Source/Character/Garments.{h,cpp}` (worn garments), `Source/Gameplay/EquipmentAuthority.cpp` (server),
`Source/Character/BodySockets.{h,cpp}` and `Source/Character/EquipmentClient.{h,cpp}` (viewers), the viewport's
equipment pass. Test: `CreationEngineEquipmentSmoke`.

## Sockets

A **socket** is a place on the body: a skeleton joint plus an offset in one of two frames.

- `body`: upright, facing where the character faces (+X right, +Y up, -Z ahead). Belts, hips, back, shoulders and
  chest use it, so looking around or leaning does not swing a belt around the player.
- `hand`: the hand itself, -Z along the fingers and +Y out of the back of the hand (a VR grip's convention), from the
  hand and knuckle joints.

Fields: `name`, `joint`, `frame`, `offset` (m), `rotation` (deg), `estimate` (where it is in the root's space at body
height 1; the server's placement, since the server has no posed body), `reach` (radius a hand must come within; 0 =
not reachable, such as the head), `reachOffset` (where the hand reaches relative to the socket: a pack is reached over
the shoulder) and `hand` (-1 either, 0 left, 1 right: a watch on the left wrist is worked by the right hand).

The standard humanoid set: `hand_l`, `hand_r`, `hip_l`, `hip_r`, `belt_front`, `belt_back`, `thigh_l`, `thigh_r`,
`chest`, `back`, `shoulder_l`, `shoulder_r`, `wrist_l`, `wrist_r`, `head`. A game adds sockets or adjusts them by name
(`engine_item_socket_define`, one object or a list; adjusting keeps the fields it does not name). The game's sockets
replicate to every client with the items message.

## What is shown where

A slot whose role is `equipped` or `held` shows its item at the slot's `socket`, else the definition's `socket`. An
item inside another item is shown only when every item containing it is itself worn: a knife in a belt's sheath slot
shows while the belt is worn, so slots can come from the body or from clothing, harnesses and belts. An item's offset in
its socket is its definition's `grip` when held and `stow` when worn: `{"position":[x,y,z],"rotation":[x,y,z]}`.

The server shows each such item whose definition has an `object` by spawning that object, removing its physics bodies
(equipment is shown, not collided with), and attaching it to the character (`AttachedComponent` with `item`, `socket`
and the item offset) at the socket's estimate. It follows every item change (`ItemWorld::GlobalRevision`), a scene
change and a restore, and never duplicates: existing equipment entities are found by their item. They stream like any
entity, so every player sees everyone's equipment without seeing their inventories.

Every viewer then draws each equipment entity where the posed body puts the socket: after a frame's animation the
viewport records each joint's world matrix (`EvaluatedJoints`) and moves the equipment entity and its parts there. So
equipment follows morphs, crouching, leaning and the VR arms. Equipment at the head socket is hidden for the player who
looks out of that head.

## Worn garments

Clothing is drawn as part of the body, not at a socket. A definition with a `garment` is built from the character that
wears it: each layer cuts the surface of one of the character's parts (the skin, or a clothing layer such as the suit)
where the named joints carry the skin, and pushes it out along its normals by the layer's thickness. Every garment
vertex keeps its source vertex's bind position and bone weights, so the garment is skinned by the same skeleton and
shaped by the same body morphs (`human_morph.glsl`) as the part it covers: it follows height, width, mass, muscle,
proportions, animation, crouching, leaning and the VR arms exactly, and never sinks into the body. Code:
`Source/Character/Garments.{h,cpp}`; the parts are built in `RefreshCharacterBodies` (`Character/CharacterSpawn.cpp`).

```json
"garment": { "layers": [
  { "source": "casualsuit", "joints": ["spine", "neck", "clavicle", "upperarm", "lowerarm"], "exclude": ["hand"],
    "minWeight": 0.5, "offset": 0.005, "uvScale": 4, "material": "M_Wool" } ] }
```

| Field | Meaning |
|---|---|
| `source` | The part it is built from: a part name containing it, case ignored (`casualsuit`, `shoes`, `editor_main`). |
| `joints` | Joint name fragments, case ignored. A triangle is taken when at each corner the weights of matching joints, less those of `exclude`, reach `minWeight`. |
| `exclude` | Joint name fragments subtracted first (a sleeve that stops at the wrist). |
| `minWeight` | 0..1, default 0.5. |
| `offset` | Metres pushed out along the normals, default 0.004 (0..0.1). Later layers sit over earlier ones by a larger offset (a coat over a shirt). |
| `uvScale` | Multiplies the source UVs, for tiled cloth materials; default 1. |
| `material` | The material (by name) it is drawn with; the source part's own when absent or not loaded. |

A worn (equipped, not held) item with a `garment` is not spawned as an object: the server writes the character's worn
garments into its appearance state `garments` (`[{item, layers}]`, saved and replicated with the other appearance
fields), and every viewer fits them to the body it draws. A held or carried garment item is still its `object`.
Clothing slots need no `socket`. Any material dresses a garment, a material graph included: a draw with a bone palette
takes the skinned, morphed variant of its material (`Material::Resolve`), so the same material can be used on a prop and
on a body. `game.client.inspect` with `include:["appearance"]` lists the fitted garments (`appearance.garments`: item,
part, triangles, morphed, animated, visible, and `jointDriftMeters`, how far its posed joints are from those of the part
it was cut from: 0 when it moves with the body), `garmentItems` and the last `garmentProblem`.

## Moving items

Clients send item requests; the server validates and applies them (`item_request` / `item_result` on the control
lane; in process, `WorldSession::SubmitLocalItemRequest`):

- `move`: an item (whole stack, or `qty`) to a container and slot. Draw, holster, equip, stow and transfer are moves.
- `drop`: from the hand (at the tracked hand when there is one, else just ahead at waist height), as the definition's
  object in the world.

The server allows a request only when the item's container, and the destination, belong to the player (their
character's container, everything inside it, and containers opened for them with `engine_item_access`); an item lying
in the world must be within the request distance. The item rules then decide (fits, accept/require/reject tags, mass,
volume, carry limit). The game hears of each through `on_gameplay_request` with names `item.move`, `item.drop` and
`item.pick_up` (target: the item id).

**Hands.** A character's hands are its `held` slots with sockets `hand_l` and `hand_r` (`engine_item_hand_slot`).

**VR** (`items::HandEquipment`, research VR-Body-Relative-Inventory §5). An empty hand within a slot's reach of an
occupied slot makes it the candidate (a short haptic pulse); a grip press draws its item into that hand. A hand holding
an item makes the nearest empty slot that takes the item the candidate; releasing there returns it, releasing anywhere
else drops it. Grip uses press 0.7 and release 0.35 thresholds; a candidate stays until the hand is 4 cm beyond its
reach, and the nearest wins. Nothing starts or completes while the hand is not tracked. A hand busy with equipment does
not also grab world objects; reaching for an item lying in the world with the grab puts it in that hand's held slot
instead of holding it by physics. Thresholds, reach radii and socket offsets are first estimates for headset tuning.

**Desktop** (`EquipmentClient::UpdateDesktop`): input actions, bound by the game's Input Mapping (the Engine pack's
standard mapping binds keys 1-9, H, G, F and I). `EquipSlot1`-`EquipSlot9` act on the slot whose `quick` is that number (the
right hand draws from it, or returns to it), `Holster` holsters the right hand's item in the first empty worn slot that
takes it (quick slots first), `Drop` drops it. The Developer API's `game.client.input` presses them by name. Quick slots and holstering include the worn slots of worn items (a belt's sheath), as VR reach does.

`PickUp` (F) picks up the item lying in the world that the view is on: within 2.2 m of the eye and about 12 degrees of
the view's centre (a small item close by counts within 0.25 m of the line of sight). It goes to an empty hand that takes
it (right first), else the first empty worn slot that takes it (a coat is put on), else storage (`items::PickUp`). The
server checks reach and ownership as for any move.

**Inventory view** (`character::InventoryView`, `Inventory`, key I). Every game's interface definition gets the Engine's
screen canvas `engine-inventory`: everything the player carries (hands, worn slots, then storage), each row with the
item's `icon`, name and place, a button that wears, takes off, holds or puts it away (`items::Wear`, `Stow`, `Hold`;
storage is a worn container's storage or a `stored` slot such as pockets) and Drop. Its buttons become ordinary item
requests. A game supplies its own look by defining a canvas with that id and the same component ids (`row-N`,
`icon-N`, `name-N`, `place-N`, `act-N`, `drop-N`, `carrying`, `close`, `previous`, `next`). While it is open it holds
the keyboard; I or Close shuts it.

`game.client.inspect` with `include:["items"]` lists every item of the local world: definition, quantity, condition,
container, slot, state, and the position of a world-placed item; `pickCandidate`, the item F would pick up now; and
`inventory`, the inventory view's rows while it is open.

## FRust (server)

| Function | Purpose |
|---|---|
| `engine_item_socket_define(json) -> bool` | Add or adjust sockets (an object or a list). |
| `engine_item_hand_slot(container, hand) -> text` | The held slot of hand 0 (left) or 1 (right). |

Slots take `quick` (1-9). Definitions take `stow` beside `grip`.

## Not yet here

- Garments are shells of the body's own parts: no cloth simulation, so a coat does not swing free of the legs, and a
  garment cannot be larger in shape than the part it is cut from (a wide skirt, a cape).
- Body-frame sockets on a limb (thigh) do not turn with the limb; hand-frame sockets do.
- The inventory view has no drag and drop between slots and no split of a stack; it shows ten rows a page.
- Desktop shows no prompt naming the item F would pick up.
- Remote players' grip values are not replicated, so remote hands do not curl around held items.
