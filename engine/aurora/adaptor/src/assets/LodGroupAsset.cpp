//
// LodGroupAssetData Bin save/load (versioned ordered levels of screenSize + mesh Uuid).
//

#include <aurora/adaptor/assets/LodGroupAsset.h>

#include <core/logger/Logger.h>

#include <cmath>
#include <string>

static const char *TAG = "AuroraLodGroupAsset";

namespace sky::aurora {

    namespace {
        constexpr uint32_t MAX_LOD_LEVELS      = 64;
        constexpr uint64_t MIN_LOD_LEVEL_BYTES = sizeof(float) + sizeof(uint32_t);
    } // namespace

    void LodGroupAssetData::Save(BinaryOutputArchive &ar) const
    {
        if (version != CURRENT_VERSION || levels.size() > MAX_LOD_LEVELS) {
            ar.Invalidate();
            return;
        }
        ar.SaveValue(version);
        ar.SaveValue(static_cast<uint32_t>(levels.size()));
        for (const auto &level : levels) {
            ar.SaveValue(level.screenSize);
            ar.SaveValue(level.mesh.ToString());
        }
    }

    void LodGroupAssetData::Load(BinaryInputArchive &ar)
    {
        LodGroupAssetData candidate;
        ar.LoadValue(candidate.version);
        if (!ar.IsValid() || candidate.version != CURRENT_VERSION) {
            LOG_E(TAG, "unsupported lod group asset version: %u (expected %u)", candidate.version, CURRENT_VERSION);
            ar.Invalidate();
            return;
        }

        uint32_t count = 0;
        ar.LoadValue(count);
        const uint64_t remaining = ar.GetRemainingBytes();
        if (!ar.IsValid() || count > MAX_LOD_LEVELS || count > remaining / MIN_LOD_LEVEL_BYTES) {
            ar.Invalidate();
            return;
        }
        candidate.levels.resize(count);
        for (auto &level : candidate.levels) {
            ar.LoadValue(level.screenSize);
            if (!ar.IsValid() || !std::isfinite(level.screenSize)) {
                ar.Invalidate();
                return;
            }
            uint32_t meshLen = 0;
            ar.LoadValue(meshLen);
            const uint64_t meshRemaining = ar.GetRemainingBytes();
            if (!ar.IsValid() || meshLen > 256 || meshLen > meshRemaining) {
                ar.Invalidate();
                return;
            }
            std::string meshStr(meshLen, '\0');
            if (meshLen > 0) {
                ar.LoadValue(meshStr.data(), meshLen);
            }
            if (!ar.IsValid()) {
                return;
            }
            level.mesh = Uuid::CreateFromString(meshStr);
        }
        *this = std::move(candidate);
    }

    void LodGroupAssetData::clear()
    {
        levels.clear();
    }

} // namespace sky::aurora
