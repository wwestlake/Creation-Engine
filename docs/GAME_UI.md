# Game UI and visual interface design

Open a game in the Engine, then choose **Game → Interface Designer**. The designer edits the game UI package in the project's VFS. **New Canvas** starts a definition. **Load Demo** fills the workspace with a neutral main menu, HUD, settings dialog, script-populated list, a reusable signal card, and an interactive world-space panel. **Save** writes the definitions and installs the demonstration script if the package uses it. **Reopen** reloads the committed package.

Drag a component from the palette or double-click it to insert it. Select a component in the canvas or hierarchy. Drag the component to move it and use its lower-right handle to resize it. The design view snaps drags to an eight-unit grid and displays alignment guides. The hierarchy and inspector support reparenting, ordering, duplication, deletion, and creating a reusable composite from a selection. Undo and redo include layout and property edits.

## Properties, styles, and bindings

Choose a property and enter a typed value in the inspector. The selected key also determines the target property for **Set Binding**. Numeric values use decimal notation. Boolean fields accept true or false. Item lists in the inspector use the vertical bar as a separator. **Assign** applies the parent, style, and optional VFS resource selections.

A style can define foreground and background colors, borders, round corners, opacity, font, image, margins, padding, and gaps. The inspector edits named styles and their hovered, pressed, focused, selected, and disabled variants. Values entered through the color picker are committed by **Set Property** or **Set Style**. Canvas defaults, class styles, named component styles, and component overrides combine in that order. To style a class, set the component class property before applying a named style. The designer records the association in the package. A canvas can select its own style in **Canvas settings**.

Use **Canvas settings** for startup visibility, canvas style, layer, script, scale mode, and world coordinates. The width and height fields set logical size. Screen and HUD canvases scale into the game viewport. A world canvas uses an origin and two vectors spanning its horizontal and vertical axes. An optional stable entity ID makes the vectors local to that entity. Removing the entity evicts the presentation resources. The interface state can be reused if a streamed entity returns.

The layout engine handles absolute and proportional positioning, edge anchors, horizontal and vertical groups, grids, nested margins and padding, alignment, and minimum and maximum sizes. Scrolling and canvas clipping apply consistently to pointer hit tests and presentation. The reusable controls include panels, labels, images, buttons, text entry, checkboxes, toggles, radio groups, sliders, progress bars, lists, scrolling containers, dropdowns, tabs, dialogs, and tooltips.

## Runtime ownership

Each game window owns one runtime and script context. The saved package describes canvases and controls. A runtime clones definitions into independent instances, manages input and local data bindings, and issues presentation changes through the shared renderer. The designer's interactive preview runs this same runtime in a separate context. It previews a selected world canvas flat and has no gameplay request capability.

The dedicated server sends only its existing synchronized gameplay values and responses. A remote UI request uses the authenticated gameplay client. A local UI request enters the local authority's validated request path. UI code has no host bindings for writing server state. Synchronized values are exposed to bindings as read-only numbers under the published prefix. Local FRust state supports text, Boolean, and numeric values. Resource-valued UI properties accept portable VFS references.

World canvases rasterize their controls using the same renderer as screen canvases. The OpenGL viewport owns the depth-tested textured planes and releases their textures when unused. Screen hit tests and world rays convert into the same canvas coordinates and feed the same pointer event model. Desktop keyboard focus, pointer capture, and modal dialogs can suppress gameplay input. ENG-010 can use the world-plane coordinates and pointer model with an OpenXR input source.

## VFS resources

The package lives under the selected game's asset root at ui/interfaces.json. It includes the version, canvas definitions, reusable composites, style and class maps, and an optional FRust script reference. When installed, the example's FRust source is stored beside the package at ui/demo.frust.

A relative reference resolves under the current game's asset root. An asset: reference resolves through the existing project catalog by version ID or asset ID. A pack reference has the form pack/ID/VERSION/PATH and resolves only against an exact content pack pinned by the game. Use the designer resource picker for project entries and catalog assets. The standalone pipeline can supply the same resource reader when it is implemented.

## FRust interface

A UI script declares engine_ui_call(operation, arguments) and engine_ui_event(). The call takes a JSON object encoded as a String and returns a JSON string with ok, value, or error fields. Handlers exported by the script take one i64 event sequence and return i64. The runtime calls an exported on_ui_open with the same signature when a package opens, if it is present. The event query provides the instance ID, component ID, event name, and typed value during an event. Events bubble from the originating component to registered ancestor handlers.

| Operation | Arguments |
| --- | --- |
| instantiate | definition and optional instance |
| dispose | instance |
| show | instance and visible |
| focus | instance and component |
| create | instance, component, kind, optional parent, style, and properties |
| remove | instance and component |
| get, set | instance, component, property, and value for set |
| style | instance, style, and optional component |
| options | instance, component, and newline-separated value |
| listen | instance, component, event, and exported handler |
| bind | instance, component, property, and binding |
| state.read | key |
| state.write | key, value, and optional editable |
| submit | action, target (an entity id, or `self` for the requesting player's own character), and optional typed arguments array (`arguments` or `args`; supports `$event.value`, `$event.int`, `$event.component`, and `$state.<key>` placeholders) |

Bindings name a source and a type. Writable bindings must match the destination property type and refer to an editable local source. Explicit text conversion supports displaying a numeric or Boolean source in a text property. Local interfaces can also dispatch a normal gameplay request by assigning action and target to a button in the designer. The authority still checks player permissions, request target, and other gameplay rules.

## Developer API

The available UI clients expose ui.inspect and ui.input on the existing authenticated loopback Developer API. Read access can inspect canvases, component properties, layout time, bindings, event registration, focus, counters, validation errors, and resource usage. If the package itself is rejected (for example one component ID used twice in a canvas), the client shows none of the game's interfaces and both inspections report the reason, naming the canvas and component, as `packageError`. Input requires the existing control token. It accepts desktop click coordinates, key descriptions, or a world ray with origin and direction. Both the input automation and ordinary input route through the same runtime. The headless build exposes no game UI operations.

## Limits and follow-up

Each package supports up to 32 interface definitions, 64 reusable composites, and 512 expanded components per canvas. Each runtime supports 32 instances. World textures are capped at 16 surfaces and a maximum edge of 1,024 pixels. Composite definitions contain nested standard controls. Text input supports keyboard text and deletion. Composition input, accessibility provider integration, and headset-specific input require further work. OpenXR hardware and standalone packaging are outside this work order.

## Verification measurements

Windows 10 Pro 22H2, Intel Core i5-6500 at 3.20 GHz, 16 GiB RAM, Radeon RX 480, and Windows Debug builds. Both builds were idle for the targeted test run. The desktop fixture opened four canvas definitions containing 16 expanded controls. The settings dialog was instantiated on demand.

| Measurement | Observed result |
| --- | ---: |
| Last interface instantiation | 112 us |
| Last layout per instance | hud 360 us, main 450 us, settings 1 us, world 474 us |
| Last UI input processing | 320 us |
| Last binding update | 55 us |
| Last desktop UI paint | 1939 us |
| World canvas CPU raster | 422,400 bytes (480 by 220) |
| Two-client request to synchronized HUD update | 250 ms |
| 500 native instantiation, layout, and destruction cycles | 395.3 ms total |

The render measurement is CPU time for the screen and HUD paint pass. The world fixture separately verified that the viewport created its OpenGL texture and released it, along with the raster, when the anchor entity was removed. The latency includes the input command, the server request and publication, and polling both clients. The native workload kept the number of live instances constant after 500 cycles with eight expanded controls per cycle. These measurements describe the fixture.
