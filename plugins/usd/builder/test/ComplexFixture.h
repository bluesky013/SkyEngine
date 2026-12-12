#pragma once

#include <core/hash/Fnv1a.h>
#include <core/math/Color.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector3.h>
#include <core/math/Vector4.h>
#include <core/util/Uuid.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Component.h>
#include <framework/world/ComponentFactory.h>

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace sky::usd::test_fixture {

    enum class WaypointMode : uint8_t { LINEAR = 0, SMOOTH = 1, STEP = 2, END = 3 };

    struct Waypoint {
        std::string  label;
        Vector3      offset{0.0F, 0.0F, 0.0F};
        WaypointMode mode = WaypointMode::LINEAR;
    };

    struct NestedBounds {
        float   radius = 1.0F;
        Vector3 center{0.0F, 0.0F, 0.0F};
    };

    struct ComplexFixtureData {
        NestedBounds              bounds;
        std::vector<Uuid>         materials;
        std::vector<WaypointMode> modes;
        std::vector<uint8_t>      channels;
        std::vector<Color>        palette;
        std::deque<bool>          flags;
        std::vector<Vector4>      weights;
        std::vector<Quaternion>   orientations;
        std::vector<double>       timestamps;
        std::vector<Waypoint>     waypoints;
    };

    class ComplexFixtureComponent final : public ComponentAdaptor<ComplexFixtureData> {
    public:
        COMPONENT_RUNTIME_INFO(ComplexFixtureComponent)

        const NestedBounds              &GetBounds() const { return data.bounds; }
        void                             SetBounds(const NestedBounds &v) { data.bounds = v; }
        const std::vector<Uuid>         &GetMaterials() const { return data.materials; }
        void                             SetMaterials(const std::vector<Uuid> &v) { data.materials = v; }
        const std::vector<WaypointMode> &GetModes() const { return data.modes; }
        void                             SetModes(const std::vector<WaypointMode> &v) { data.modes = v; }
        const std::vector<uint8_t>      &GetChannels() const { return data.channels; }
        void                             SetChannels(const std::vector<uint8_t> &v) { data.channels = v; }
        const std::vector<Color>        &GetPalette() const { return data.palette; }
        void                             SetPalette(const std::vector<Color> &v) { data.palette = v; }
        const std::deque<bool>          &GetFlags() const { return data.flags; }
        void                             SetFlags(const std::deque<bool> &v) { data.flags = v; }
        const std::vector<Vector4>      &GetWeights() const { return data.weights; }
        void                             SetWeights(const std::vector<Vector4> &v) { data.weights = v; }
        const std::vector<Quaternion>   &GetOrientations() const { return data.orientations; }
        void                             SetOrientations(const std::vector<Quaternion> &v) { data.orientations = v; }
        const std::vector<double>       &GetTimestamps() const { return data.timestamps; }
        void                             SetTimestamps(const std::vector<double> &v) { data.timestamps = v; }
        const std::vector<Waypoint>     &GetWaypoints() const { return data.waypoints; }
        void                             SetWaypoints(const std::vector<Waypoint> &v) { data.waypoints = v; }

        void CollectAssetReferences(std::vector<ComponentAssetReference> &out) const override
        {
            for (const auto &id : data.materials) {
                if (id)
                    out.push_back({id, "Material"});
            }
        }
    };

    inline void RegisterComplexFixtureMetadata(SerializationContext *context)
    {
        context->Register<WaypointMode>("WaypointMode")
            .Enum(WaypointMode::LINEAR, "LINEAR")
            .Enum(WaypointMode::SMOOTH, "SMOOTH")
            .Enum(WaypointMode::STEP, "STEP");

        context->Register<Waypoint>("Waypoint")
            .Member<&Waypoint::label>("label")
            .Member<&Waypoint::offset>("offset")
            .Member<&Waypoint::mode>("mode");

        context->Register<NestedBounds>("NestedBounds")
            .Member<&NestedBounds::radius>("radius")
            .Member<&NestedBounds::center>("center");

        context->Register<ComplexFixtureData>("ComplexFixtureData")
            .Member<&ComplexFixtureData::bounds>("bounds")
            .Member<&ComplexFixtureData::materials>("materials")
            .Member<&ComplexFixtureData::modes>("modes")
            .Member<&ComplexFixtureData::channels>("channels")
            .Member<&ComplexFixtureData::palette>("palette")
            .Member<&ComplexFixtureData::flags>("flags")
            .Member<&ComplexFixtureData::weights>("weights")
            .Member<&ComplexFixtureData::orientations>("orientations")
            .Member<&ComplexFixtureData::timestamps>("timestamps")
            .Member<&ComplexFixtureData::waypoints>("waypoints");

        context->Register<ComplexFixtureComponent>("ComplexFixtureComponent")
            .Member<&ComplexFixtureComponent::SetBounds, &ComplexFixtureComponent::GetBounds>("bounds")
            .Member<&ComplexFixtureComponent::SetMaterials, &ComplexFixtureComponent::GetMaterials>("materials")
            .Member<&ComplexFixtureComponent::SetModes, &ComplexFixtureComponent::GetModes>("modes")
            .Member<&ComplexFixtureComponent::SetChannels, &ComplexFixtureComponent::GetChannels>("channels")
            .Member<&ComplexFixtureComponent::SetPalette, &ComplexFixtureComponent::GetPalette>("palette")
            .Member<&ComplexFixtureComponent::SetFlags, &ComplexFixtureComponent::GetFlags>("flags")
            .Member<&ComplexFixtureComponent::SetWeights, &ComplexFixtureComponent::GetWeights>("weights")
            .Member<&ComplexFixtureComponent::SetOrientations, &ComplexFixtureComponent::GetOrientations>("orientations")
            .Member<&ComplexFixtureComponent::SetTimestamps, &ComplexFixtureComponent::GetTimestamps>("timestamps")
            .Member<&ComplexFixtureComponent::SetWaypoints, &ComplexFixtureComponent::GetWaypoints>("waypoints");

        ComponentFactory::Get()->RegisterComponent<ComplexFixtureComponent>(*context, "Test");
        ComponentFactory::Get()->RegisterPersistentDataType(
            TypeInfo<ComplexFixtureComponent>::RegisteredId(), TypeInfoObj<ComplexFixtureData>::Get()->RtInfo(),
            [](const void *value, std::vector<ComponentAssetReference> &out, std::string &error) {
                if (!value) {
                    error = "Missing ComplexFixtureData";
                    return false;
                }
                const auto &d = *static_cast<const ComplexFixtureData *>(value);
                for (const auto &id : d.materials) {
                    if (id)
                        out.push_back({id, "Material"});
                }
                return true;
            });
    }

} // namespace sky::usd::test_fixture
