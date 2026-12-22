#include "SceneCommands.h"

namespace ce::developer
{
namespace
{
Value Kind(const char* type) { return Object({{"type", type}}); }
Value Str(int maxLength = 256) { return Object({{"type", "string"}, {"minLength", 1}, {"maxLength", maxLength}}); }
Value AnyStr() { return Object({{"type", "string"}, {"maxLength", 256}}); }
Value Vector3() { return Object({{"type", "array"}, {"items", Kind("number")}, {"minItems", 3}, {"maxItems", 3}}); }
Value Free() { return Object({{"type", "object"}, {"properties", Object()}, {"required", Array()}, {"additionalProperties", true}}); }
Value Any() { return Kind("any"); }
Value Pick(std::initializer_list<Value> values) { return Object({{"enum", Array(values)}}); }

Value Fields(std::initializer_list<std::pair<const char*, Value>> fields, std::initializer_list<Value> required)
{
    return Object({{"type", "object"}, {"properties", Object(fields)}, {"required", Array(required)}, {"additionalProperties", false}});
}
} // namespace

void SceneCommands::SetProvider(SceneOperations operations)
{
    std::lock_guard lock(mutex_);
    operations_ = std::move(operations);
}

bool SceneCommands::Available() const
{
    std::lock_guard lock(mutex_);
    return static_cast<bool>(operations_);
}

Value SceneCommands::Execute(SceneAction action, const Value& arguments)
{
    SceneOperations operations;
    {
        std::lock_guard lock(mutex_);
        operations = operations_;
    }
    if (!operations) Reject("unsupported", "Scene authoring is available in the editor only.", 404);
    return operations(action, arguments);
}

Value SceneCommands::Parameters(SceneAction action)
{
    const auto detailOpt = [] { return Pick({"summary", "full"}); };
    const auto strList = [] { return Object({{"type", "array"}, {"items", Str(128)}, {"maxItems", 64}}); };
    const auto placement = [&](std::initializer_list<std::pair<const char*, Value>> extra, std::initializer_list<Value> required) {
        auto schema = Fields(extra, required);
        auto properties = Get(schema, "properties");
        Put(properties, "name", Str());
        Put(properties, "parent", AnyStr());
        Put(properties, "position", Vector3());
        Put(properties, "rotationDegrees", Vector3());
        Put(properties, "scale", Vector3());
        Put(properties, "detail", detailOpt());
        return schema;
    };
    switch (action) {
        case SceneAction::list: return Fields({{"gameId", AnyStr()}}, {});
        case SceneAction::open: return Fields({{"sceneId", Str()}, {"gameId", Str()}, {"detail", detailOpt()}}, {"sceneId"});
        case SceneAction::remove: return Fields({{"sceneId", Str()}, {"gameId", Str()}, {"detail", detailOpt()}}, {"sceneId"});
        case SceneAction::create: return Fields({{"name", Str(128)}, {"template", Str()}, {"detail", detailOpt()}}, {"name"});
        case SceneAction::save: return Fields({{"detail", detailOpt()}, {"background", Kind("boolean")}}, {});
        case SceneAction::assets: return Fields({{"kind", Pick({"render", "objectDefinition"})}, {"search", AnyStr()},
                                                 {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 500}})},
                                                 {"offset", Object({{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}})}}, {});
        case SceneAction::entities:
            return Fields({{"name", AnyStr()}, {"under", Str()}, {"component", Str(64)}, {"builtIn", Str(64)},
                           {"rootOnly", Kind("boolean")}, {"fields", strList()},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 500}})},
                           {"offset", Object({{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}})}}, {});
        case SceneAction::entityGet:
            return Fields({{"entity", Str()}, {"detail", detailOpt()}, {"components", strList()},
                           {"attributes", strList()}, {"properties", strList()}}, {"entity"});
        case SceneAction::entityDuplicate:
            return Fields({{"entity", Str()}, {"detail", detailOpt()}}, {"entity"});
        case SceneAction::entityRemove: return Fields({{"entity", Str()}}, {"entity"});
        case SceneAction::select: return Fields({{"entity", AnyStr()}}, {"entity"});
        case SceneAction::entityCreate:
            return placement({{"kind", Pick({"empty", "folder", "spawner", "playerStart", "cameraMarker", "triggerVolume", "waypoint", "audioEmitter", "pointLight", "spotLight", "particleEmitter", "decal", "impactResponse", "audioZone"})}},
                             {"kind"});
        case SceneAction::entityInstantiate: return placement({{"asset", Str()}, {"version", Str()}}, {"asset"});
        case SceneAction::entitySet:
            return Fields({{"entity", Str()}, {"attributes", Free()}, {"components", Free()}, {"parent", Any()},
                           {"position", Vector3()}, {"rotationDegrees", Vector3()}, {"scale", Vector3()},
                           {"detail", detailOpt()}}, {"entity"});
        case SceneAction::components:
            return Fields({{"detail", detailOpt()}, {"component", Str(64)}, {"attribute", Str(64)}}, {});
        case SceneAction::materialAssign: return Fields({{"meshAsset", Str()}, {"material", Str()}}, {"meshAsset", "material"});
        case SceneAction::objectMaterials: return Fields({{"definition", Str()}}, {"definition"});
        case SceneAction::objectMaterialsSet:
            return Fields({{"definition", Str()}, {"component", Str()}, {"material", AnyStr()}, {"surfaces", Free()}, {"replace", Kind("boolean")}},
                          {"definition", "component"});
        case SceneAction::materialSave:
            return Fields({{"name", Str(64)}, {"graph", Object({{"type", "string"}, {"minLength", 1}, {"maxLength", 1048576}})},
                           {"nodes", Object({{"type", "array"}, {"items", Free()}, {"minItems", 1}, {"maxItems", 256}})},
                           {"links", Object({{"type", "array"}, {"items", Free()}, {"maxItems", 1024}})}}, {"name"});
        case SceneAction::presentationSet:
            return Fields({{"sun", Free()}, {"pointLights", Object({{"type", "array"}, {"items", Free()}, {"maxItems", 16}})},
                           {"environment", Free()}, {"shadows", Free()}, {"post", Free()},
                           {"gameplayReferenceGrid", Kind("boolean")}, {"detail", detailOpt()}}, {});
        case SceneAction::particles:
            return Fields({{"entity", Str()}, {"action", Pick({"play", "stop", "burst", "restart", "spawn", "rate"})},
                           {"count", Object({{"type", "integer"}, {"minimum", 0}, {"maximum", 10000}})},
                           {"position", Vector3()}, {"value", Kind("number")}}, {"entity", "action"});
        case SceneAction::textureSet:
            return Fields({{"name", Str(64)}, {"graph", Str()}, {"output", AnyStr()}, {"params", Free()},
                           {"width", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 256}})},
                           {"height", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 256}})},
                           {"pixels", Object({{"type", "array"}, {"items", Kind("number")}, {"maxItems", 262144}})},
                           {"data", Kind("boolean")}}, {"name"});
        case SceneAction::assetReport:
            return Fields({{"kind", AnyStr()}, {"search", AnyStr()}, {"detail", detailOpt()},
                           {"include", Object({{"type", "array"}, {"items", Pick({"assets", "largest", "unused", "missing", "packs",
                                                                                  "editorMemory", "editorTextureStreaming", "textureBuilder"})}})},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 5000}})},
                           {"offset", Object({{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}})}}, {});
        case SceneAction::texturesCompress:
            return Fields({{"everything", Kind("boolean")}, {"wait", Kind("boolean")}}, {});
        case SceneAction::shadersPrepare:
            return Fields({}, {});
        case SceneAction::imageRegister:
            return Fields({{"name", Str(64)}, {"fileName", Str(128)}, {"path", Str(400)},
                           {"base64", Object({{"type", "string"}, {"minLength", 4}, {"maxLength", 12000000}})},
                           {"asset", AnyStr()}, {"description", Object({{"type", "string"}, {"maxLength", 1024}})},
                           {"tags", strList()}}, {"name"});
        case SceneAction::contentLayersSet:
            return Fields({{"enabled", Object({{"type", "array"}, {"items", Kind("string")}, {"maxItems", 256}})}}, {"enabled"});
        case SceneAction::contentLayerWrite:
            return Fields({{"layer", Str(64)}, {"path", Str(400)},
                           {"text", Object({{"type", "string"}, {"maxLength", 1048576}})},
                           {"base64", Object({{"type", "string"}, {"maxLength", 1400000}})}}, {"layer", "path"});
        case SceneAction::contentLayerRemove: return Fields({{"layer", Str(64)}, {"path", AnyStr()}}, {"layer"});
        case SceneAction::graphInspect: case SceneAction::graphUndo: case SceneAction::graphRedo:
            return Fields({{"panel", Pick({"material", "behavior"})}, {"pod", AnyStr()}}, {"panel"});
        case SceneAction::graphReplace:
            return Fields({{"panel", Pick({"material", "behavior"})}, {"pod", AnyStr()},
                           {"graph", Object({{"type", "string"}, {"maxLength", 1000000}})}}, {"panel", "graph"});
        case SceneAction::podOpen: return Fields({{"pod", Str(128)}, {"create", Pick({"graph", "source"})}}, {"pod"});
        case SceneAction::podSource:
            return Fields({{"pod", Str(128)}, {"source", Object({{"type", "string"}, {"maxLength", 200000}})}}, {"pod", "source"});
        case SceneAction::podSave: return Fields({{"pod", Str(128)}}, {"pod"});
        case SceneAction::viewSet:
            return Fields({{"mode", Pick({"perspective", "top", "front", "right"})}, {"position", Vector3()}, {"target", Vector3()},
                           {"halfHeight", Object({{"type", "number"}, {"minimum", 0.05}, {"maximum", 20000}})}}, {});
        case SceneAction::viewFocus: return Fields({{"entity", AnyStr()}}, {});
        case SceneAction::uiDocument:
            return Fields({{"detail", detailOpt()}, {"interface", Str(128)}, {"component", Str(128)}}, {});
        case SceneAction::uiDocumentSet: return Fields({{"document", Any()}, {"detail", detailOpt()}}, {"document"});
        case SceneAction::localization:
            return Fields({{"detail", detailOpt()}, {"language", Str(32)}, {"prefix", AnyStr()},
                           {"limit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 5000}})},
                           {"offset", Object({{"type", "integer"}, {"minimum", 0}, {"maximum", 100000}})}}, {});
        case SceneAction::localizationSet: return Fields({{"table", Any()}, {"detail", detailOpt()}}, {"table"});
        case SceneAction::profile:
            return Fields({{"traceLimit", Object({{"type", "integer"}, {"minimum", 1}, {"maximum", 512}})}, {"function", AnyStr()},
                           {"entity", AnyStr()}, {"open", Kind("boolean")}}, {});
        case SceneAction::snapSet:
            return Fields({{"grid", Kind("boolean")}, {"gridMeters", Object({{"type", "number"}, {"minimum", 0.0001}, {"maximum", 5}})},
                           {"surface", Kind("boolean")}, {"angle", Kind("boolean")},
                           {"angleDegrees", Object({{"type", "number"}, {"minimum", 0.1}, {"maximum", 90}})}}, {});
        case SceneAction::pointer:
            return Fields({{"x", Kind("number")}, {"y", Kind("number")}, {"world", Vector3()}, {"down", Kind("boolean")}}, {"down"});
        default: return Fields({}, {});
    }
}

const char* SceneCommands::Describe(SceneAction action)
{
    switch (action) {
        case SceneAction::list: return "The project's games and scenes (optional gameId filter) with which scene is open.";
        case SceneAction::open: return "Opens a scene (of the open game, or of gameId), saving the current one first. Returns concise {gameId,gameName,sceneId,sceneName} (detail:'full' for full list).";
        case SceneAction::create: return "Creates a scene from a template (default DefaultScene) and opens it. Returns concise {gameId,gameName,sceneId,sceneName} (detail:'full' for full list).";
        case SceneAction::save: return "Saves the open scene to the project. Returns concise {saved,gameId,sceneId,sceneName,projectRevision} (detail:'full' for full list).";
        case SceneAction::assets: return "Placeable project assets (render models and object definitions), paginated (limit default 50, offset default 0) with kind/search filters.";
        case SceneAction::entities: return "Paginated summaries of the open scene's entities (limit default 50, offset default 0). Filters: name (substring), under (subtree root), component, builtIn, rootOnly, fields.";
        case SceneAction::entityGet: return "Reads one entity: full by default, detail:'summary' for names/position only, or targeted components:[...], attributes:[...], properties:['Transform.posX',...] slices.";
        case SceneAction::entityCreate: return "Creates an entity (empty, folder, or built-in). Returns concise summary (detail:'full' for full entity).";
        case SceneAction::entityInstantiate: return "Places a render asset or object definition. Returns concise summary (detail:'full' for full entity).";
        case SceneAction::entityDuplicate: return "Duplicates an entity and its descendants with fresh instance ids. Returns concise summary (detail:'full' for full entity).";
        case SceneAction::entityRemove: return "Removes an entity and its descendants.";
        case SceneAction::entitySet: return "Edits an entity: attributes, components (object merges, null removes), parent and transform (undoable). Returns concise ack (detail:'full' for full entity).";
        case SceneAction::components: return "Persisted component/attribute catalog: concise name lists by default, targeted component/attribute schema, or detail:'full' for the full catalog.";
        case SceneAction::materials: return "The materials the editor has installed and the project's material library diagnostics.";
        case SceneAction::materialAssign: return "Points a mesh asset's material slot at a named material, as the Material Graph panel's Assign does.";
        case SceneAction::objectMaterials: return "An Object Definition's mesh parts with their production materials: each part's componentInstanceId, node, material (whole part), surfaceMaterials, and the surfaces its model has (stable surface ids, e.g. a DjehutiCAD export's <body>/surface:<n>) once the model is loaded.";
        case SceneAction::objectMaterialsSet: return "Assigns production materials to one mesh part (component: componentInstanceId or node name) of an Object Definition and saves the definition: material names an installed material graph for the whole part (empty clears), surfaces {surfaceId: material | null} per surface (null clears; replace:true drops the others first). Placed instances of the definition in the open scene update at once; the Player and server read the saved definition.";
        case SceneAction::materialSave: return "Saves a named material graph asset into the open game's project (materials/<name>.material) and installs it, as the Material Graph panel's Compile and Save does: the graph must compile and its textures (asset:<id>) resolve. Give graph (the shared .frgraph text) or nodes [{id, type, values: {pin: number | bool | string | [r, g, b]}}] with links [{from: \"node.outputPin\", to: \"node.inputPin\"}]. Set an entity's materialName attribute to use it.";
        case SceneAction::presentationGet: return "The editor's presentation state: sun, point lights, outdoor environment and the editor camera.";
        case SceneAction::presentationSet: return "Sets the editor lighting and post-processing. gameplayReferenceGrid configures the current level and is stored by scene.save.";
        case SceneAction::capture: return "Writes the editor viewport's next drawn frame to logs/captures/editor-*.png beside the executable and returns its path, as game.client.capture does for a client.";
        case SceneAction::particles: return "Controls a particle emitter in the editor's live preview: play, stop, burst count, restart, spawn a one-shot copy at position, or set the rate to value.";
        case SceneAction::shadersPrepare: return "Build-time shader preparation: links every program the installed materials need and stores the driver binaries in shader-cache/ with a manifest.json (GPU, driver, files). Run after the project's materials are resolved; ship the folder with a game build.";
        case SceneAction::textures: return "The editor viewport's runtime textures (runtime:<name>): size, revision, source, state and timing.";
        case SceneAction::textureSet: return "Makes the runtime texture name: from graph (an Image Graph asset, asset:<id>) with params and output, or from width x height linear RGBA pixels (data = not colour). Graphs run on a worker thread; poll scene.textures.";
        case SceneAction::select: return "Selects an entity in the editor (empty clears the selection).";
        case SceneAction::assetReport: return "Project asset size, memory and dependency report: concise summary by default (totals, counts, memory summary); use include:[assets,largest,unused,missing,packs,editorMemory,editorTextureStreaming,textureBuilder] with limit/offset, or detail:'full'.";
        case SceneAction::imageRegister: return "Registers an image (PNG, JPEG, TGA or BMP): base64 bytes with fileName (its format), or path, an entry already in the project (a file a Suite tool wrote; requests are small, so large images go this way) as an image asset of the open game: kind texture, category Image, at images/<name>.<ext>. Every use that names an image by asset:<id> reads it: UI images, item icons, material texture slots. A name already registered, or asset (an image asset id), gets a new revision of that asset, keeping its id. Returns assetId, versionId, reference, width, height and created.";
        case SceneAction::texturesCompress: return "Builds the compressed (BC1/BC3/BC4, full mip chain) form of every texture asset that lacks an up-to-date one (everything: all of them). wait: build now on the editor thread and return the results; otherwise queue for the background builder and return its state.";
        case SceneAction::contentLayers: return "The open game's content layers (engine/games/<game>/layers/<id>/: layer.json and files/<logical path>): every layer found, the saved load order (lowest priority first), conflicts (paths two enabled layers provide, with the winner), base resources replaced, resources added, problems (any refuses the stack) and the content identity the network check uses.";
        case SceneAction::contentLayersSet: return "Saves the open game's load order (enabled layer ids, lowest priority first) after composing it: an order with an unknown, invalid or out-of-order layer is refused with its problems. Takes effect at the next play or client start; nothing is rebuilt.";
        case SceneAction::contentLayerWrite: return "Writes one file of a content layer: path is layer.json or files/<logical path> (the game resource it replaces or adds), as text or base64. Returns the composed report.";
        case SceneAction::contentLayerRemove: return "Removes one file of a content layer (path), or the whole layer (no path). Returns the composed report.";
        case SceneAction::undo: return "Undoes the last scene edit (any entity change: transforms, properties, components, parenting, entities created or removed), as Edit > Undo does with the viewport focused. Returns done and the history.";
        case SceneAction::redo: return "Redoes the last undone scene edit.";
        case SceneAction::history: return "The editor's undo histories: the scene's (steps, labels, bytes, limits, the last capture's cost) and each open graph panel's.";
        case SceneAction::graphInspect: return "A node-graph panel's graph (the material graph panel, or the behavior Pod editor named pod, else the newest) as .frgraph text, with its undo history.";
        case SceneAction::graphReplace: return "Replaces a node-graph panel's graph with .frgraph text, recorded as one undoable graph edit (as an edit made on the canvas is).";
        case SceneAction::graphUndo: return "Undoes the last edit in a node-graph panel, as Edit > Undo does while that panel has the focus.";
        case SceneAction::graphRedo: return "Redoes the last undone edit in a node-graph panel.";
        case SceneAction::podOpen: return "Opens a Behavior Pod in the Pod editor, as opening it from the Content Browser does; create (graph or source) makes the Pod first when the project has none of that name.";
        case SceneAction::podSource: return "Replaces the open Source Pod's FRust text in its editor, as typing it does (Save persists it).";
        case SceneAction::uiDocument: return "The open game's interface package (ui/interfaces.json): concise interface summaries by default, targeted interface/component lookup, or detail:'full' for the complete JSON.";
        case SceneAction::uiDocumentSet: return "Validates and saves the open game's interface package. Returns concise ack (detail:'full' to echo full document).";
        case SceneAction::localization: return "The open game's string table (localization/strings.json): summary (languages, keyCount, problems) by default; filter by language/prefix with limit/offset, or detail:'full'.";
        case SceneAction::localizationSet: return "Validates and saves the open game's string table. Returns concise ack with problems (detail:'full' to echo table).";
        case SceneAction::profile: return "The Profiler window's data: frame times, the cost of each pass of a drawn frame (render) and of each stretch of a simulation tick with every script module's own cost (tick, while the game runs), and the graph trace: the newest world-changing calls scripts made, with module, hook, entity and node (filter by function substring or entity). open true also opens the window.";
        case SceneAction::viewGet: return "The editor view: mode (perspective, top, front, right), position (the eye, or a parallel view's centre), forward, up, halfHeight (a parallel view's half size in metres), whether it is still gliding, the snap settings, and the last surface snap.";
        case SceneAction::viewSet: return "Sets the editor view: mode, and optionally position with target (perspective) or halfHeight (parallel).";
        case SceneAction::viewFocus: return "Frame Selected: glides the view to frame the entity (the selection when omitted) over 0.3 s; returns the bounds it framed.";
        case SceneAction::snapSet: return "Sets the transform snapping: grid (and gridMeters), surface (free-move rests on the surface under the pointer), angle (and angleDegrees).";
        case SceneAction::pointer: return "A desktop mouse press (down true), drag, or release (down false) in the viewport at pixel x, y -- or at where the world point is drawn -- handled exactly as the mouse: selection, gizmo handles, snapping.";
        case SceneAction::podSave: return "Saves the Pod open in the Pod editor, as its Save button does: the Pod is persisted to the project and a running game takes it as a live patch (docs/LIVE_PATCHING.md).";
        case SceneAction::remove: return "Deletes a scene (of the open game, or of gameId), as Delete in the Content Browser does; a game keeps at least one scene.";
    }
    return "";
}
} // namespace ce::developer
