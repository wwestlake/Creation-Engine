# Editor undo and redo

Edit > Undo (Ctrl+Z) and Edit > Redo (Ctrl+Y) cover every scene edit and every node-graph edit. Undo goes to the node-graph panel
that holds the keyboard focus (the material graph or a Behavior Pod graph); anywhere else it goes to the scene.

## Scene

`Interaction/SceneHistory` keeps the scene as the last checkpoint left it: every entity exactly as a scene save writes it
(`EngineSceneSerializer::writeEntity`). A checkpoint compares the scene with that baseline and records each entity that changed,
appeared or went, before and after, as one step. Undo puts those entities back as they were; redo applies the step again. Because
the record is the saved form of the entity, every persisted property is covered (transform, name, flags, lights, physics, audio,
particles, decals, behaviors, materials, parenting...) whichever path made the edit:

- a gizmo drag, with the mouse or a VR controller (one step per drag);
- the inspector panels, the scene graph (rename, reparent, delete, duplicate), the Create menu, drag and drop into the viewport;
- Developer API scene commands (one step per command).

Checkpoints are taken when an edit has been made: a mouse release or a focus change anywhere in the editor, the end of a gizmo
drag, each scene command, once a second while a text field is typed into, and before Play starts. An entity a step removed is
created again with its old identity, so references to it hold. Opening or creating a scene starts a new history; Play does not
touch it (the scene comes back from Play as it was).

Bounds: 200 steps and 64 MiB of recorded entity data; the oldest steps go first. `editor.history` reports the depth, bytes, the
baseline size and what the last capture cost.

## Node graphs

`Interaction/GraphHistory` keeps each graph panel's graph as its .frgraph text (ids preserved), checkpointed whenever the canvas
changes the graph (wiring, nodes added, removed or dropped), when a drag on the canvas ends (nodes moved) and when an inspector
value changes. Undo and redo restore a recorded text. Opening or creating a graph starts a new history. Bounds: 100 steps and
16 MiB per panel. A Source Pod's FRust text uses the code editor's own undo.

## Developer API

`scene.undo` / `scene.redo`, `editor.history`, `editor.graph.inspect`, `editor.graph.replace`, `editor.graph.undo` /
`editor.graph.redo` (docs/DEVELOPER_API.md).
