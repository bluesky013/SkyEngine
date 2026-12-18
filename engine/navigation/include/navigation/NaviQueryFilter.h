//
// Created by blues on 2024/11/3.
//

#pragma once

#include <core/template/ReferenceObject.h>
#include <memory>

namespace sky::ai {

    using AreaId      = uint8_t;
    using FilterFlags = uint16_t;

    // Urban navigation surface area IDs (exclusive END boundary).
    enum class NaviArea : AreaId {
        UNWALKABLE = 0,
        GROUND     = 1,
        ROAD       = 2,
        SIDEWALK   = 3,
        CROSSWALK  = 4,
        WATER      = 5,
        END        = 6
    };

    namespace NaviAreaFlags {
        inline constexpr FilterFlags WALKABLE  = 1u << 0;
        inline constexpr FilterFlags ROAD      = 1u << 1;
        inline constexpr FilterFlags SIDEWALK  = 1u << 2;
        inline constexpr FilterFlags CROSSWALK = 1u << 3;
        inline constexpr FilterFlags WATER     = 1u << 4;
        inline constexpr FilterFlags ALL       = WALKABLE | ROAD | SIDEWALK | CROSSWALK | WATER;
    } // namespace NaviAreaFlags

    class NaviQueryFilter : public RefObject {
    public:
        // Serialize edits with synchronous queries and asynchronous submission; queued requests use their snapshot.
        NaviQueryFilter()           = default;
        ~NaviQueryFilter() override = default;

        virtual void        SetAreaCost(AreaId id, float cost) = 0;
        virtual void        SetIncludeFlags(FilterFlags flags) = 0;
        virtual void        SetExcludeFlags(FilterFlags flags) = 0;
        virtual float       GetAreaCost(AreaId id) const       = 0;
        virtual FilterFlags GetIncludeFlags() const            = 0;
        virtual FilterFlags GetExcludeFlags() const            = 0;

    private:
    };
    using NaviQueryFilterPtr = CounterPtr<NaviQueryFilter>;

    inline void ConfigurePedestrianFilter(NaviQueryFilter &filter)
    {
        filter.SetIncludeFlags(NaviAreaFlags::WALKABLE | NaviAreaFlags::SIDEWALK | NaviAreaFlags::CROSSWALK | NaviAreaFlags::ROAD);
        filter.SetExcludeFlags(NaviAreaFlags::WATER);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::GROUND), 1.5f);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::SIDEWALK), 1.0f);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::CROSSWALK), 1.1f);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::ROAD), 6.0f);
    }

    inline void ConfigureVehicleFilter(NaviQueryFilter &filter)
    {
        filter.SetIncludeFlags(NaviAreaFlags::ROAD | NaviAreaFlags::CROSSWALK);
        filter.SetExcludeFlags(NaviAreaFlags::SIDEWALK | NaviAreaFlags::WATER);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::ROAD), 1.0f);
        filter.SetAreaCost(static_cast<AreaId>(NaviArea::CROSSWALK), 1.2f);
    }

} // namespace sky::ai
