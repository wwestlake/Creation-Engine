# Impact Feedback: physical materials, contacts, impact response, haptics

When two bodies hit, the server decides what every player sees, hears and feels, from the materials of the two
surfaces. Game code can also read each contact and add its own response.

## Physical materials

A collider has a `material` (Collider component, Physics section of the inspector): a short id such as `stone`,
`wood`, `metal`, `rubber`. Empty means `default`. The id is free text: a game chooses its own set. It does not change
friction or bounce (those stay on the RigidBody); it says what the surface *is* for impact response and game code.

## Contacts

Jolt reports each new contact between two bodies (sensors excepted). For each the Engine records:

| Value | Meaning |
| --- | --- |
| point | World position of the contact (on the first body). |
| normal | Unit normal at the contact, from the second body toward the first. |
| speed | Closing speed along the normal, metres per second, at the contact point (rotation included). |
| impulse | Speed times the reduced mass of the pair (newton seconds): a heavy crate hits harder than a pebble at the same speed. A static or kinematic side counts as infinitely heavy. |
| materials | The two colliders' material ids. |

### Reading a contact in FRust (server)

| Function | Returns |
| --- | --- |
| `engine_contact_other()` | The other entity of the contact. |
| `engine_contact_point(axis)` | Contact point, axis 0/1/2 = x/y/z. |
| `engine_contact_normal(axis)` | Normal pointing *toward this side* (out of the other body). |
| `engine_contact_speed()`, `engine_contact_impulse()` | As above. |
| `engine_contact_material()`, `engine_contact_other_material()` | This side's and the other side's material ("default" when empty). |

They answer inside two hooks, and return zeros/empty anywhere else:

- An object behaviour's `on_collision_enter` (the Pod on one of the two entities): "this side" is that entity.
- A game plugin's `on_impact(tick)`: called once for every new contact that closed at 5 cm/s or more; "this side"
  is the first body.

These functions are server capabilities (`engine_contact_*`), so only server plugins and object behaviours may declare
them.

## Impact Response (built-in)

An **Impact Response** entity (Built-ins panel, or `scene.entity.create` kind `impactResponse`) says what happens when
a surface of one material is hit. Place it anywhere; only its component matters.

| Field | Meaning |
| --- | --- |
| `material` | The material it answers for (`default` for colliders without one). |
| `minSpeed` | Closing speed (m/s) below which nothing happens. |
| `effect`, `effectCount` | A particle emitter (name or instance id) whose settings are copied for a one-shot burst at the contact, and how many particles. |
| `decal`, `decalSize` | A decal (name or instance id) used as the template of an impact mark at the contact, and a size factor. The template's `lifetime` decides how long marks last (DECALS.md). |
| `sound`, `volume` | A sound (as `engine_client_audio_play` takes it) played at the contact on every client. |
| `hapticAmplitude`, `hapticSeconds` | A controller pulse for the player who caused the hit. |

For each new contact the server looks up both materials. The struck surface's response is used (the second body),
and the first body's too when its material differs; so a wooden crate on a stone floor raises stone dust, and adds
splinters if `wood` has a response. Harder hits do more: with strength `s = speed / minSpeed`, the particle count is
scaled by `clamp(s/2, 0.25, 2)`, sound volume and haptic amplitude by `clamp(s/4, 0.2, 1)`, mark size by
`clamp(0.6 + 0.2 s, 0.6, 1.4)`. One pair responds at most once every 6 ticks (resting bodies chatter), and at most
16 responses are made per tick.

The server then:

- sends `engine.impact` to players within 60 m: materials, point, normal, speed, impulse, effect, count, sound, volume.
  Each client spawns the particles and plays the sound, whether or not the game has client plugins, and client
  plugins receive the event too (to add their own response);
- places an impact mark (DECALS.md, "Impact marks") for every player, late joiners included;
- sends `engine.haptic` to the player whose body made the contact, or who holds the object that did (an attached
  object up to five levels deep).

The server decides once, so every player sees the same burst and mark at the same place.

## Haptics API

| Function | Where | Effect |
| --- | --- | --- |
| `engine_gameplay_haptic(player, hand, amplitude, seconds)` | server | Sends a pulse to that player's client: hand 0 left, 1 right, -1 both. |
| `engine_client_haptic(hand, amplitude, seconds)` | client plugin | Pulses this client's controllers directly. |

Amplitude is 0 to 1, seconds up to 2. In VR the pulse goes to the OpenXR controller (when the VR settings allow
haptics); on a desktop client it is counted and dropped. `game.client.inspect` reports
`presentation.events.hapticEvents` (received) and `hapticsPlayed` (sent to a controller).

## Diagnostics

`game.client.inspect` (and the remote client's diagnostics) report, under `presentation.events`: `impacts` (impact
events handled), `impactSounds` (sounds started for them), `marks` (marks received), `hapticEvents`,
`hapticsPlayed`; and `impactMarks`, the marks the client holds.

## Not implemented yet

- Character-controller contacts (a player walking into a wall) carry no impact data: the character is not a Jolt body
  contact, so it produces no `on_impact`, no response and no haptic pulse.
- Which hand holds an object is not known to the server, so an impact on a held object pulses both hands.
- Contact positions are sent in world coordinates; the large-world frame origin (SPATIAL_WORLD.md) is not applied to them.
- Material ids do not change friction or restitution per pair.
