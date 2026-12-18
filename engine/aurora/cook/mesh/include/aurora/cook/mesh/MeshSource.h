//
// Mesh source import via assimp (see MeshProcess.h for the data model).
//

#pragma once

#include <animation/core/AnimationClip.h>
#include <animation/core/Skeleton.h>
#include <aurora/cook/mesh/MeshProcess.h>

#include <string>
#include <vector>

namespace sky::aurora::cook {

    // Import retains one entry per original binding. Static primitives share one entry.
    MeshCookStatus LoadMeshSources(const std::vector<uint8_t> &bytes, const std::string &ext, std::vector<CookMeshSource> &out);
    bool           LoadMeshSource(const std::vector<uint8_t> &bytes, const std::string &ext, CookMeshSource &out);

    // Extract Assimp animation takes compatible with `skeleton` from `.gltf/.glb/.fbx` payloads.
    MeshCookStatus LoadMeshAnimationClips(const std::vector<uint8_t> &bytes,
                                          const std::string          &ext,
                                          const Skeleton             &skeleton,
                                          std::vector<AnimClipPtr>   &outClips);

} // namespace sky::aurora::cook
