#pragma once

#include <content/scene/SceneTypes.h>

#include <string>
#include <string_view>

namespace sky::scene {

    // Fast path-convention check for non-primary scene layers (sublayers under layers/ or *.layer.world, and *.prefab.world).
    bool IsAuxiliarySceneLayerPath(std::string_view relativePath);

    // Inspects file path conventions and header/JSON text to classify a .world file without full stage composition.
    WorldFileKind DetectWorldFileKind(std::string_view headerOrJson, std::string_view relativePath = {});

    // Bounded JSON serialization / deserialization for skySceneVersion=1 layers; parse failures leave out untouched.
    SceneStatus ParseSceneLayerJson(std::string_view jsonText, SceneLayerData &out);
    SceneStatus SerializeSceneLayerJson(const SceneLayerData &layer, std::string &outJson, bool pretty = true);

    SceneStatus LoadSceneLayerFile(const std::string &filePath, SceneLayerData &out);
    SceneStatus SaveSceneLayerFileAtomic(const std::string &filePath, const SceneLayerData &layer);

    // Builds default Assembly Root metadata referencing baseRelPath (no prim opinions in root to avoid LIVRPS shadowing).
    SceneLayerData MakeAssemblyRootLayer(const std::string &baseRelPath);
    SceneLayerData MakeEmptySubLayer();
    SceneLayerData MakeEmptyPrefabLayer(const std::string &defaultPrim = "/World");

} // namespace sky::scene
