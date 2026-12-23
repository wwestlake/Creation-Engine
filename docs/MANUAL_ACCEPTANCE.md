# Manual acceptance steps (closeout 2026-12-22)

VR testing is NOT part of this and remains unauthorised. Nothing here blocks other work.

Review pack: `D:\0000-VRGame\tech-research\closeout-2026-12-22\review.html` (also `review.md`),
regenerated with `python D:\0000-VRGame\tools\build_acceptance_review.py`.

1. Six candidate warehouse renders: open `review.html`, mark each approve / reject. Approved ones are copied into
   `tech-research/` as versioned regression references.
2. 19 materials (16 materials + 3 artworks): compare each against its reference, including the seam check result listed beside it.
3. Normal-map convention: in the reference-geometry render check that the lit side faces the light for DirectX-tagged maps
   (automated check passes; this confirms it by eye).
4. Multiplayer avatar visibility: launch the exported client and server, connect two clients, confirm each sees the other's avatar.
   Camera positions for the six renders and the capture method are in `D:\0000-VRGame\tech-research\closeout-2026-12-22\renders-final\README.md`; the final set (Release editor, tagged normals) was captured 2026-12-22 and is in the review page.
