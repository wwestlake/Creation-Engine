# Editor views, framing and surface snap

## Views

**View > Perspective / Top / Front / Right** (Alt+1 .. Alt+4), or `editor.view.set {mode}`.

* **Perspective** is the free camera: right-drag looks, WASD moves, Q/E down and up, the wheel changes speed.
* **Top** looks straight down (-Y), **Front** looks along -Z, **Right** along -X. These are parallel (orthographic) views:
  * right-drag and WASD pan, Q/E and the wheel zoom (the view's half height, 0.05 m to 5000 m);
  * mouse look is off;
  * picking and the gizmos cast parallel rays, and reach 10 km instead of 8 m. A parallel view has no near plane, so a wall
    in front of a room hides (and is picked before) what is inside it;
  * there is no sky; shadows and lighting are computed from a perspective eye behind the view, so they look as they do in
    perspective.
* Leaving a parallel view restores the perspective camera where it was.

## Frame selected

**F**, **View > Frame Selected**, or `editor.view.focus {entity}`. The camera glides (0.3 s, smoothstep) to frame the
entity's world bounds: every mesh in its subtree, with its imported model space. A perspective view keeps its direction
and backs off until the bounding sphere fits; a parallel view centres on it and fits its half height.

`editor.view.set {position, target}` places the camera directly, for scripted shots.

## Surface snap

**Transform panel > Surface** (or `editor.snap.set {surface:true}`). While an object is dragged with the free move handle,
it lands on whatever is under the pointer:

* the terrain, with its surface facing up;
* any other mesh's oriented bounding box (the dragged object and its children are ignored), with that face's normal.

The object is placed so its own bounds rest on the surface along that normal, keeping its pivot offset. Grid and angle
snap still apply to the other handles. `editor.view` returns the last surface snap (point, normal, what was hit).

`editor.pointer {x, y | world, down}` drives the viewport pointer, so these paths can be exercised from the Developer API.
