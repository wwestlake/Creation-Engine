# OpenXR gameplay

ENG-010 adds OpenXR presentation to the game client. Local **Run in VR** submits input to the same in-process authority as **Run Client**. Remote clients submit to the dedicated server. Desktop and VR participants share the same world and each has a separate camera, input state and Game UI session.

## Run the OpenXR Gameplay Lab

1. Open a writable Suite project and select **Game > Create OpenXR Gameplay Lab**. This creates a game and scene, possession slots, a UI definition and FRust scripts in the project VFS.
2. To enable streaming in local play, set `DJEHUTI_LOCAL_REGION_SIZE=8` and `DJEHUTI_LOCAL_STREAM_RADIUS=1` when launching the editor. Use **Game > Run Client** or **Game > Run in VR**. **Game > Gameplay Presentation** controls the default presentation settings.
3. For mixed play, start a dedicated server with the same Suite project and game. Start two independent game clients with different credentials and add `--vr` to the headset client's arguments. Use the appropriate player secret in each client shell. The example uses the default loopback bind. [Authoritative gameplay](AUTHORITATIVE_GAMEPLAY.md)

```powershell
& $server --project $projectId --game 'OpenXR Gameplay Lab' --world openxr-lab --provider memory --gameplay-port 27640 --credentials $accountFile --max-players 2 --region-size 8 --stream-radius 1
& $editor --join 127.0.0.1 --gameplay-port 27640 --world openxr-lab --player $player --project $projectId --game 'OpenXR Gameplay Lab' --vr --client-output $diagnosticsFile
```

The Lab includes a practice floor, a secondary region, a movable block, a world console, a player-relative HUD and a controller panel. The authoritative FRust Pod creates render surfaces and a marker through the generated geometry API. Its interaction callback publishes a count to Game UI. The UI FRust script can request a haptic pulse after an interaction.

The default controller bindings use trigger for selection and UI, grip to grab and release, and primary button to teleport. The left menu button opens the system menu. Use the left stick to move and the right stick to turn or scroll a targeted list. A game can move these to other hands (see **Hands and the system menu** below). Available controls vary with the OpenXR interaction profile.

## Presentation and gameplay ownership

The graphics thread owns the OpenXR session, action spaces, frame acquisition and submission. The renderer draws the shared snapshot twice with runtime-supplied eye poses, asymmetric frusta and per-eye resolutions. Each eye has its own depth attachment. Both eyes share render resources including mesh uploads, materials, lights, textures and Game UI rasters. The optional desktop mirror copies the selected eye to the desktop framebuffer. The dedicated server excludes the OpenXR loader and renderer. [OpenXR 1.0 reference guide](https://registry.khronos.org/OpenXR/specs/1.0/refguide/openxr-10-reference-guide.pdf), [Khronos Hello XR](https://github.com/KhronosGroup/OpenXR-SDK-Source/blob/main/src/tests/hello_xr/openxr_program.cpp)

OpenXR and Engine world positions use meters and +Y up. The view looks along local −Z. Apply `worldPosition = trackingOrigin + yawRotation * trackingPosition` and `worldRotation = yawRotation * trackingRotation`. The origin starts from the authoritative player entity's world position. In room-scale mode the play-space origin is a world-space stage: physical steps move the view, and the authoritative body walks under the head (follow velocity, 0.03 m deadzone, rate 4/s, at most 2.5 m/s, through normal movement and collision). A wall holds the view within 0.45 m of the body. An anchor jump over 1.5 m (scene arrival, teleport) re-places the stage so the view sits on the body. Turning pivots around the headset. The rig recenters when the headset session starts running (headset put on). Standing uses STAGE when available. Seated or LOCAL fallback calibrates to the configured height. VIEW provides the head pose. Recenter calibrates horizontal origin and heading. The same transform applies to all tracked poses independent of streamed cell membership.

The client owner thread bridges tracking into abstract actions, Game UI rays and gameplay requests. It publishes the origin and pointer positions back to the render thread. Losing tracking clears pointer capture and releases manipulation when samples expire. Physical steps move the local view first and the authoritative body follows through movement requests. Stick movement and teleport use authoritative movement and collision checks. Optional peer poses are anchor-relative, bounded, rate-limited, filtered by interest, and kept outside durable world records.

A sequenced control message carries select, grab, release or teleport plus its bounded tracking sample. The authority resolves targets with Jolt, checks player permissions and spatial interest, and acts on its normal tick. Close interaction can use a configurable sphere centered on the grip pose. The authority moves held dynamic objects with a capped linear velocity toward their controller-relative hold offset. Jolt still owns collision. Teleport checks range, floor slope, resident interest, permissions and capsule clearance. Interaction offsets, reach, near reach, pointer visibility and haptics are configurable.

## Application and Game UI authoring

Game catalogs may contain `GameplayPresentation` with `presentation` set to `desktop`, `vr` or `both`. Older games default to desktop. The catalog supports seating, room-scale offsets, smooth or snap turn, head/controller/world movement orientation, stick feel, teleport and remapping of the select, grab, teleport and system menu buttons. Field names and validation bounds are in `Source/VR/PresentationConfig.h`.

### First-person eye

`eyeHeight` (default 1.55, range 0.5 to 2.5) and `eyeForward` (default 0, range -0.5 to 0.6) place the first-person view relative to the possessed character, in metres. On the desktop the camera is `eyeHeight` above the feet and `eyeForward` ahead along the level view direction. In VR the headset's real height is kept, and the rig holds the view `eyeForward` ahead of the body's centre the way the headset faces (placement, the body's follow and the head-reach limit all measure from that eye point). A game sets them for its avatar so the view sits just in front of the face, not inside the head, and looking down shows the body.

### Stick feel

The Engine owns these settings and their defaults. A game sets its own values as attributes of its `GameplayPresentation`; **Game > Gameplay Presentation** edits them with their accepted ranges, and values outside a range are clamped when the catalog is read. Client UI FRust can change them for the local player with the `locomotion` operation below, which helps when tuning in the headset.

| Attribute | Default | Range | Meaning |
| --- | ---: | --- | --- |
| `moveSpeed` | 1.5 | 0.25 to 5.5 | Top stick speed in metres per second. The character's run speed (5.5) is the ceiling. |
| `moveDeadzone` | 0.2 | 0 to 0.6 | Movement-stick travel ignored around centre. |
| `moveCurve` | 1.6 | 1 to 3 | Response exponent past the deadzone. 1 is linear; higher values give finer control near centre. |
| `accelerationTime` | 0.25 | 0 to 2 | Seconds from rest to `moveSpeed`. 0 is instant. |
| `decelerationTime` | 0.15 | 0 to 2 | Seconds from `moveSpeed` to rest. 0 is instant. |
| `turnDegrees` | 30 | 10 to 90 | Snap turn angle. |
| `snapThreshold` | 0.75 | 0.3 to 0.95 | Turn-stick deflection that triggers a snap. It re-arms below half this value. |
| `snapCooldown` | 0.3 | 0 to 1 | Minimum seconds between snaps. |
| `turnRate` | 60 | 15 to 180 | Smooth turn degrees per second at full deflection. |
| `turnDeadzone` | 0.25 | 0 to 0.6 | Turn-stick travel ignored for smooth turning. |
| `turnCurve` | 1.5 | 1 to 3 | Smooth turn response exponent. |
| `pressThreshold` | 0.65 | 0.3 to 0.95 | Analog trigger or grip value that presses. |
| `releaseThreshold` | 0.45 | 0.05 to 0.9 | Value it must fall below to release (hysteresis: a pull near one threshold cannot chatter and drop a held object). |
| `hapticStrength` | 1 | 0 to 1 | Player vibration intensity scale for every pulse; 0 is off. A slider in the system menu. |
| `comfortMove` | 0 | 0 to 1 | Comfort vignette strength while moving with the stick, scaled by speed. 0 is off. |
| `comfortTurn` | 0 | 0 to 1 | Vignette while smooth turning (a snap turn gives a brief pulse). |
| `comfortTeleport` | 0 | 0 to 1 | A short vignette blink as a teleport lands. |
| `comfortOnset` | 0.15 | 0.02 to 1 | Seconds for the vignette to close in. |
| `comfortRecovery` | 0.45 | 0.05 to 2 | Seconds for it to open back out. The vignette uses the scene's post-processing stack, which it switches on if the scene has it off. |

Other `GameplayPresentation` attributes added with the interaction work:

| Attribute | Default | Meaning |
| --- | --- | --- |
| `teleportPreview` | true | Teleport is aim-and-release: hold the teleport button to draw a ballistic arc and a landing ring (green when the landing passes slope, step and travel checks, red when not), release over a valid landing to go. False teleports on the button press. The authority resolves the same arc from the aim pose, then applies its own checks. |
| `interactionHaptics` | true | The Engine pulses on acquiring a target, pressing UI, grab, release and teleport. A game scripting its own haptics sets this false. |
| `actions` | empty | Game-declared semantic actions: `name=button[:left\|right]` separated by `;`, buttons `trigger`, `grip`, `primary` (X/A), `secondary` (Y/B), `menu`. A press reaches the game's FRust `on_gameplay_request` as `vr.action.<name>` with the hand as its first argument. Up to 16, names are letters, digits and underscores. |

Input notes. `secondary` is the second face button (Touch Y and right B, Index B); the left menu button stays the system menu. Capacitive touch (trigger, thumbstick, thumbrest, face buttons), thumbstick click, the hand's grip-pose velocity (`XrSpaceVelocity`, with a pose-difference fallback) and the active controller profile are sampled every frame. An input that is inactive for less than half a second (focus loss, profile switch) holds its last state instead of releasing. A released held object leaves with `v = v_hand + omega x r`, clamped to 12 m/s and 20 rad/s, and held objects follow the hand's orientation as well as its position, with speed limits that scale down with the object's mass.

### Desktop play

| Attribute | Default | Values | Meaning |
| --- | --- | --- | --- |
| `desktopCamera` | `first` | `first`, `follow` | Desktop play looks out of the player's eyes (their own body is not drawn) or follows behind them. The CameraMode action cycles modes. |
| `lookSensitivity` | 0.15 | 0.02 to 1 | Degrees of turn per mouse count. Click the game view to look with the mouse; Escape or switching apps releases it. |

WASD moves relative to where the camera looks.

### Heading

The headset faces the way the player character faced when the session starts, on **Recenter view** and after a scene change. After that only snap or smooth turning changes the view's heading. It does not follow the character's facing every frame: the character turns to face where it walks, and with head-relative movement that feedback spun the player whenever the head was turned (the 2026-12-09 headset test).

### Hands and the system menu

| Attribute | Default | Values | Meaning |
| --- | --- | --- | --- |
| `moveHand` | `left` | `left`, `right` | Stick that moves the player. |
| `moveStyle` | `strafe` | `strafe`, `turn` | What sideways on the movement stick does. `strafe` steps sideways and the other stick turns. `turn` turns the player and the movement stick has no strafe. |
| `pointerHand` | `both` | `left`, `right`, `both` | Hands whose pointer selects, grabs and teleports. Releasing a held object still works on either hand. Only a pointing hand that does not move the player scrolls a list. |
| `systemMenu` | `menu` | any button | Left-controller button that opens and closes the system menu. |

The system menu is an Engine-supplied Game UI canvas, `engine-system-menu`, added to every VR session. It is a modal panel 1 m in front of the headset with two tabs. **Controls** describes what each control does with the current settings and has a **Recenter view** button. **Settings** lets the player choose the movement stick, sideways behaviour, smooth or snap turning, pointer hand, move speed and turn speed. **Game defaults** returns to the catalog values. Its buttons call handlers named `engine.system.*`, which the Engine handles, so they need no game script.

A game can restyle the menu by including its own canvas with the id `engine-system-menu` in its Game UI, for example as a scroll held in the left hand. The Engine keeps the game's canvas and its VR attachment and adds only missing styles. Keep the control ids from `Source/VR/SystemMenu.cpp`.

The player's choices are saved per player and loaded at the next session. In the editor they are the project entry `engine/games/<gameId>/player/vr-controls.xml`. A deployed player keeps them in `player/vr-controls.xml` under its data folder. They override the catalog values until the player chooses **Game defaults**.
Earlier catalogs used `speed` as a fraction of run speed. It is no longer read. Use `moveSpeed`. Runtime discovery reports errors while leaving the client window available. A game configured for both modes can continue in desktop play. A VR-only game waits for an active headset before accepting player movement.

The Interface Designer's **Canvas** settings include VR attachment, scale and pointer interaction. Use **Default** with a world canvas for fixed placement with an optional scene anchor. For **Player**, **Headset**, and either controller, the canvas origin and the two size vectors use the attachment's coordinate frame. Controller canvases use the grip pose. Screen and HUD canvases default to a floating head-relative surface. A focused text input uses the existing text events and data binding. Set its `virtualKeyboard` property to false to provide a different text-entry UI.

## FRust and Developer API

Client UI FRust may declare `extern fn engine_vr_call(operation: String, args: String) -> String;` in its isolated script context. Pass an object encoded as JSON. `inspect` reports session, tracking, actions, pointer and interaction state. `recenter` requests calibration. `haptic` accepts `hand` (0 or 1), `amplitude` and `seconds`. `locomotion` changes local `heading`, `continuous`, `roomScale`, `snap`, `teleport` any stick-feel attribute above, `moveHand`, `moveStyle` or `pointerHand`. Optional `on_vr_frame` and `on_vr_interaction` callbacks execute on the client owner thread. Use the existing `engine_ui_call` with operation `vr.layout` and an `instance` plus optional `attachment`, `origin`, `across`, `down`, `scale` and `interactive`.

Authoritative Pods read the existing `on_gameplay_request` context. The Engine resolves the target before calling the relevant Pod. Request names include `vr.select`, `vr.deselect`, `vr.grab`, `vr.release` and `vr.teleport`.

Developer API `vr.inspect` reports discovery, reference space, tracking, eye configuration, timing, actions, interaction receipts and UI resources. `vr.input` requires control access and an opted-in simulation launch. Set `DJEHUTI_DEV_VR_FIXTURE=1` with the local Developer API runtime fixture or a remote `--vr-sim` client. A `sample` accepts optional `head`, `left`, `right` and grip transforms in `[x,y,z,qx,qy,qz,qw]` order and the controller states shown in command discovery. Use `lost` for an interrupted sample and `resetSpace` for a reference-space change.

## Physical OpenXR acceptance

1. Install and select a Windows OpenXR runtime with PC OpenGL graphics support. Update the headset and display driver using the vendor's procedure.
2. Connect and wake the headset and controllers. If applicable, start Link or the vendor's PC streaming mode. Confirm positional tracking and the play boundary in the vendor runtime.
3. Open the Lab in a writable Suite project and verify the world console in local desktop play.
4. Close desktop play and select **Game > Run in VR**. Record runtime, state, reference space and eye dimensions from `vr.inspect` or client diagnostics. Allow a retry interval after waking the headset.
5. Compare both eye views, depth, and both desktop mirror choices. Turn the mirror off and verify the headset continues to display.
6. Move and rotate the head and controllers separately. Verify aim and grip, standing origin, seated height, recenter and tracking loss.
7. Test room-scale offsets, continuous movement, snap and smooth turn. Cross streamed cells. Teleport to clear floor, then try blocked, out-of-range and steep placements.
8. Aim at the block, select it twice, grab at close range and at a distance, drag around an obstacle and release. Verify Jolt collision, gravity and one haptic acknowledgment. Then disable haptics.
9. Activate the world console, open the settings panel, scroll the list, use the virtual keyboard, adjust the slider and dismiss the modal. Check the player HUD and controller panel follow the selected frames.
10. Start one dedicated server and two independent clients. Cross a streamed cell with one client. Verify VR object manipulation on desktop. Reconnect one participant while the other continues playing.
11. Exit and reopen VR twice. Check that input and resource counts reset. Suspend or disconnect the headset and resume. Confirm desktop play works with the headset off.
12. Save the runtime name/version, headset model and refresh rate, OS, driver, CPU/GPU/RAM, resolutions, build, mirror setting, scene and region complexity, client diagnostics, server diagnostics and `openxr-diagnostics.log`. Compare Engine timing with the runtime's own compositor and reprojection counters.

## Timing and limits

`prepareUs` includes CPU preparation and GL calls after OpenXR frame wait and image acquisition. `submitUs` covers the compositor submission call. `gpuUs` samples asynchronous draw timing for both eyes. `processUs` covers the client owner-thread tracking update. `missed` estimates overruns of the predicted display period. Actual missed presents require runtime compositor measurements. Rendering shares the scene snapshot and graphics resources. Each eye issues its own draws and uses independent depth. The software fixture uses two 512 × 512 render targets and nominal 90 Hz predicted timing. It measures the software paths and cannot establish physical headset performance.

Replicated head and hand poses are available to native client code and in remote client diagnostics. Avatar presentation can be authored independently. Room-scale offsets move the local view and controller rays. The authoritative capsule follows stick movement, teleport and the physical head (body follow). The built-in keyboard uses letters, numbers, space and backspace. The mirror supports either eye. Physical headset acceptance remains a separate gate.

## Software verification on Windows

The Windows Debug editor and dedicated server builds passed. The Engine CTest sweep and focused rerun covered 37 passing software tests. The focused rerun passed on the final binaries after correcting stale diagnostic output in the reconnect fixture. It covered local simulated stereo, desktop fallback, recenter and tracking recovery, Game UI and virtual text input, FRust callbacks, VFS demo creation and reopening, procedural render geometry, independent region residency, close and ray interaction, shared physics, valid and invalid teleport, access denial and reconnect. It also repeated the desktop Game UI and authoritative persistence regressions.

The test ran on Windows 10 Pro 22H2 with an Intel Core i5-6500 at 3.20 GHz, 16 GiB RAM and a Radeon RX 480 with driver 31.0.21921.1000. One dedicated server and two independently launched clients ran over loopback. The fixture used seven authored entities, one runtime-generated mesh, 4 m cells, interest radius one and two 512 × 512 software eye buffers. The elapsed observations below include Developer API and diagnostic polling intervals. The per-update rows are medians of eight samples.

| Measure | Software run |
| --- | ---: |
| CPU frame preparation | 0.179 ms |
| GPU stereo draws | 0.247 ms |
| Client tracking and input processing | 0.193 ms |
| Controller sample to peer observation | 203 ms |
| Select input to authority receipt | 328 ms |
| Grab movement to peer physics observation | 500 ms |
| Resident UI raster memory | 3,302,400 bytes |
| Rendered stereo frames | 3,330 |
| Estimated frame-budget overruns | 1 |

The timing run had no physical compositor submission. The real-runtime probe discovered Oculus 1.208.0, then reported `XR_ERROR_FORM_FACTOR_UNAVAILABLE`. Actual headset presentation, controller bindings, haptics, frame submission and runtime recovery still require the physical procedure. The runtime diagnostic log is under `logs` beside the executable.
