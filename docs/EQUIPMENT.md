# Equipment on the body

Worn and held items shown on characters, and the VR and desktop ways a player draws, holsters, stows and drops them.
Built on the item model (`docs/ITEMS_AND_INVENTORY.md`). The Engine provides the general parts; a game defines the
arrangement (which slots a character has, which socket each uses, what fits where, quick keys) and the catalog.

Code: `Source/Items/Equipment.{h,cpp}` (pure logic, juce_core), `Source/Gameplay/EquipmentAuthority.cpp` (server),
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
standard mapping binds keys 1-9, H and G). `EquipSlot1`-`EquipSlot9` act on the slot whose `quick` is that number (the
right hand draws from it, or returns to it), `Holster` holsters the right hand's item in the first empty worn slot that
takes it (quick slots first), `Drop` drops it. The Developer API's `game.client.input` presses them by name. Quick slots and holstering include the worn slots of worn items (a belt's sheath), as VR reach does.

`game.client.inspect` with `include:["items"]` lists every item of the local world: definition, quantity, condition,
container, slot, state, and the position of a world-placed item.

## FRust (server)

| Function | Purpose |
|---|---|
| `engine_item_socket_define(json) -> bool` | Add or adjust sockets (an object or a list). |
| `engine_item_hand_slot(container, hand) -> text` | The held slot of hand 0 (left) or 1 (right). |

Slots take `quick` (1-9). Definitions take `stow` beside `grip`.

## Not yet here

- Clothing drawn as skinned meshes fitted to the morphed body (equipment today is rigid objects at sockets).
- Body-frame sockets on a limb (thigh) do not turn with the limb; hand-frame sockets do.
- Desktop cannot pick up an item lying in the world (VR grab can; a game plugin can with `engine_item_pick_up`).
- Remote players' grip values are not replicated, so remote hands do not curl around held items.
