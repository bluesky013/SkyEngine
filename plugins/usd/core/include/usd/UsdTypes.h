#pragma once

#include <core/math/Quaternion.h>
#include <core/math/Transform.h>
#include <core/math/Vector2.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/platform/Platform.h>
#include <core/util/Uuid.h>

#include <cstdint>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#if defined(SKY_USD_CORE_BUILD)
    #define SKY_USD_API SKY_EXPORT
#else
    #define SKY_USD_API SKY_IMPORT
#endif

namespace sky {
    class Environment;
}

namespace sky::usd {

    enum class Error : uint32_t {
        NONE,
        SDK_NOT_READY,
        INVALID_INPUT,
        NOT_FOUND,
        ALREADY_EXISTS,
        IO_ERROR,
        COMPOSITION_FAILED,
        UNSUPPORTED,
        END
    };

    struct Status {
        Error       code = Error::NONE;
        std::string path;
        std::string message;

        explicit operator bool() const
        {
            return code == Error::NONE;
        }
    };

    struct UsdAssetPath {
        std::string path;
        bool        operator==(const UsdAssetPath &) const = default;
    };

    using UsdValue = std::variant<bool,
                                  int32_t,
                                  uint32_t,
                                  int64_t,
                                  uint64_t,
                                  float,
                                  double,
                                  std::string,
                                  Vector2,
                                  Vector3,
                                  Vector4,
                                  Quaternion,
                                  UsdAssetPath,
                                  std::vector<bool>,
                                  std::vector<int32_t>,
                                  std::vector<uint32_t>,
                                  std::vector<int64_t>,
                                  std::vector<uint64_t>,
                                  std::vector<float>,
                                  std::vector<double>,
                                  std::vector<std::string>,
                                  std::vector<Vector2>,
                                  std::vector<Vector3>,
                                  std::vector<Vector4>,
                                  std::vector<Quaternion>,
                                  std::vector<UsdAssetPath>>;

    struct UsdAttributeInfo {
        bool        exists              = false;
        bool        authoredInEditLayer = false;
        std::string resolvedLayerPath;
        UsdValue    value = false;
    };

    struct UsdTransformData {
        Transform local;
        bool      hasTranslate = false;
        bool      hasOrient    = false;
        bool      hasScale     = false;
    };

    struct UsdCameraData {
        float fovY      = 60.0F;
        float aspect    = 16.0F / 9.0F;
        float nearPlane = 0.1F;
        float farPlane  = 1000.0F;
    };

    struct UsdDistantLightData {
        Vector3 color{1.0F, 1.0F, 1.0F};
        float   intensity = 1.0F;
    };

    struct UsdSphereLightData {
        Vector3 color{1.0F, 1.0F, 1.0F};
        float   intensity    = 1.0F;
        float   radius       = 0.1F;
        bool    hasShaping   = false;
        float   coneAngleDeg = 45.0F;
        float   coneSoftness = 0.0F;
    };

    struct UsdReferenceSpec {
        std::string assetPath;
        std::string primPath;
        bool        operator==(const UsdReferenceSpec &) const = default;
    };

    struct UsdMeshSubsetData {
        std::string          name;
        std::vector<int32_t> faceIndices;
        std::string          materialPath;
    };

    struct UsdMeshGeometryData {
        std::vector<Vector3>           points;
        std::vector<int32_t>           faceVertexCounts;
        std::vector<int32_t>           faceVertexIndices;
        std::vector<Vector3>           normals;
        std::vector<Vector2>           uvs;
        std::vector<Vector3>           displayColors;
        Vector3                        extentMin{0.0F, 0.0F, 0.0F};
        Vector3                        extentMax{0.0F, 0.0F, 0.0F};
        bool                           hasExtent = false;
        std::string                    defaultMaterialPath;
        std::vector<UsdMeshSubsetData> subsets;
        // Optional skinning payload (UsdSkelBindingAPI).
        std::vector<int32_t>           jointIndices;
        std::vector<float>             jointWeights;
        std::string                    skeletonPath;
    };

    struct UsdPreviewMaterialData {
        Vector3     diffuseColor{0.8F, 0.8F, 0.8F};
        float       opacity   = 1.0F;
        float       roughness = 0.5F;
        float       metallic  = 0.0F;
        Vector3     emissiveColor{0.0F, 0.0F, 0.0F};
        std::string diffuseTexturePath;
        std::string normalTexturePath;
        std::string roughnessTexturePath;
        std::string metallicTexturePath;
        std::string emissiveTexturePath;
    };

    struct UsdPrimInfo {
        std::string                   path;
        std::string                   parentPath;
        std::string                   name;
        std::string                   typeName;
        Uuid                          uuid;
        Transform                     local;
        bool                          hasCamera       = false;
        UsdCameraData                 camera;
        bool                          hasDistantLight = false;
        UsdDistantLightData           distantLight;
        bool                          hasSphereLight  = false;
        UsdSphereLightData            sphereLight;
        std::vector<UsdReferenceSpec> references;
    };

    struct UsdReloadResult {
        bool                     changed        = false;
        bool                     editLayerReset = false;
        std::vector<std::string> reloadedLayers;
        std::vector<std::string> skippedDirtyLayers;
    };

    struct UsdChangeNotice {
        std::vector<std::string> resyncedPaths;
        std::vector<std::string> changedPropertyPaths;
        bool                     reloaded = false;
    };

    // Bind on the host startup thread before opening stages; Environment remains valid for the process lifetime.
    SKY_USD_API Status      InitializeSdkResources(Environment *environment, const std::string &pluginDirectory);
    SKY_USD_API Status      CheckSdkReady();
    SKY_USD_API std::string GetSdkIdentity();

    // Deterministic SHA-256 derived UUID for external USD prims lacking an authored sky:uuid.
    SKY_USD_API Uuid DeriveDeterministicPrimUuid(std::string_view primPath);

} // namespace sky::usd
