#pragma once

namespace ce::scene
{
// What a scene document is for. full: everything (editor saves, tools). persistent: a world save or region record, without
// reconstructible generated geometry (ReconstructibleGeometry). replication: what a client draws: generated surfaces in the
// compact encoding (encoded once per mesh and reused while the mesh lives), no generated colliders.
enum class SceneWriteMode { full, persistent, replication };
} // namespace ce::scene
