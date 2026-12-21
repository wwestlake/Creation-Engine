#pragma once

#include "Json.h"

#include <functional>
#include <mutex>

namespace ce::developer
{
// Scene authoring over the Developer API: the editor's own scene, game, entity, component, material and presentation operations.
// They run on the editor's message thread (the engine-owner queue), through the same code the editor's panels call, and change
// the open scene the way an edit by hand does: scene.save writes it to the project. Editor only.
enum class SceneAction {
    list, open, create, save, assets,
    entities, entityGet, entityCreate, entityInstantiate, entityDuplicate, entityRemove, entitySet,
    components, materials, materialAssign, presentationGet, presentationSet, select, undo, redo, remove, particles, capture,
    textures, textureSet, assetReport, texturesCompress, imageRegister, materialSave,
    contentLayers, contentLayersSet, contentLayerWrite, contentLayerRemove,
    shadersPrepare,
    history, graphInspect, graphReplace, graphUndo, graphRedo, podOpen, podSource, podSave,
    viewGet, viewSet, viewFocus, snapSet, pointer, profile, uiDocument, uiDocumentSet, localization, localizationSet,
    objectMaterials, objectMaterialsSet
};

// Executes one action with validated arguments and returns its result. Throws Failure (Reject) with a sentence on failure.
using SceneOperations = std::function<Value(SceneAction action, const Value& arguments)>;

class SceneCommands {
public:
    void SetProvider(SceneOperations operations);
    [[nodiscard]] bool Available() const;
    Value Execute(SceneAction action, const Value& arguments);
    [[nodiscard]] static Value Parameters(SceneAction action);
    [[nodiscard]] static const char* Describe(SceneAction action);

private:
    SceneOperations operations_;
    mutable std::mutex mutex_;
};
} // namespace ce::developer
