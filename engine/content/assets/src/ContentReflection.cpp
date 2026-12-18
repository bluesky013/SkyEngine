#include <content/assets/ContentReflection.h>

#include <content/assets/CurveAsset.h>
#include <content/assets/SpatialPathSource.h>
#include <content/assets/WorldAsset.h>

namespace sky::content {
    void RegisterContentAssets(SerializationContext *context)
    {
        RegisterWorldAssets(context);
        curve::RegisterCurveAssets(context);
        RegisterSpatialPathSource(context);
    }
} // namespace sky::content
