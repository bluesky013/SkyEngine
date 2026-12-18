//
// Declarative .skymesh recipe parser, evaluator, and incremental node patcher.
//

#pragma once

#include <core/math/GeometryGenerator.h>
#include <core/math/Matrix4.h>
#include <core/math/Vector3.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sky::aurora::cook {

    enum class ProceduralPivotMode : uint8_t {
        ORIGIN = 0,
        BOTTOM_CENTER,
        CENTER,
        END
    };

    constexpr bool IsValidProceduralPivotMode(uint32_t raw)
    {
        return raw < static_cast<uint32_t>(ProceduralPivotMode::END);
    }

    enum class ProceduralRecipeError : uint8_t {
        OK = 0,
        INVALID_JSON,
        INVALID_SCHEMA,
        INVALID_NODE,
        EMPTY_RESULT,
        END
    };

    struct ProceduralRecipeStatus {
        ProceduralRecipeError error = ProceduralRecipeError::OK;
        std::string           message;

        bool Ok() const
        {
            return error == ProceduralRecipeError::OK;
        }

        explicit operator bool() const
        {
            return Ok();
        }

        static ProceduralRecipeStatus Success()
        {
            return {};
        }

        static ProceduralRecipeStatus Error(ProceduralRecipeError code, std::string msg)
        {
            return {code, std::move(msg)};
        }
    };

    struct ProceduralMaterialSlot {
        std::string name;
        std::string assetUuid;
    };

    struct ProceduralMeshPart {
        std::string     name;
        std::string     boneTag;
        GeometryStreams streams;
        uint32_t        materialIndex = 0;
        Matrix4         transform     = Matrix4::Identity();
    };

    struct ProceduralMeshResult {
        std::vector<ProceduralMeshPart>     parts;
        std::vector<ProceduralMaterialSlot> materials;
        Vector3                             boundsMin     = VEC3_ZERO;
        Vector3                             boundsMax     = VEC3_ZERO;
        uint32_t                            vertexCount   = 0;
        uint32_t                            triangleCount = 0;
        bool                                optimize      = true;
        ProceduralPivotMode                 pivot         = ProceduralPivotMode::ORIGIN;
    };

    // Evaluates a .skymesh JSON recipe into transformed GeometryStreams parts, bounds, and material slots.
    ProceduralRecipeStatus EvaluateProceduralMeshRecipe(std::string_view recipeJson, ProceduralMeshResult &outResult);

    // Incrementally patches an existing .skymesh JSON recipe (upsertNodes by id, removeNodeIds, materials, pivot, optimize).
    ProceduralRecipeStatus PatchProceduralMeshRecipeJson(std::string_view existingJson,
                                                         std::string_view patchJson,
                                                         std::string     &outUpdatedJson);

} // namespace sky::aurora::cook
