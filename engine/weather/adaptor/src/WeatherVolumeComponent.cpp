//
// Created on 2026/12/13.
//

#include <weather/world/WeatherVolumeComponent.h>

#include <framework/asset/AssetManager.h>
#include <framework/serialization/PropertyCommon.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <weather/assets/WeatherPresetAsset.h>

#include <cmath>

namespace sky::weather {
    namespace {
        bool InRange(double value, double min, double max)
        {
            return std::isfinite(value) && value >= min && value <= max;
        }
    } // namespace

    WeatherStatus ValidateWeatherVolumeSettings(const WeatherVolumeSettings &settings)
    {
        if (static_cast<uint32_t>(settings.shape) >= static_cast<uint32_t>(WeatherVolumeShape::END))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Invalid Weather volume shape"};
        if (settings.shape == WeatherVolumeShape::BOX) {
            if (!InRange(settings.halfExtents.x, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT) ||
                !InRange(settings.halfExtents.y, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT) ||
                !InRange(settings.halfExtents.z, 1.e-4, WeatherVolumeLimits::MAX_HALF_EXTENT)) {
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather box volume half-extents must be positive and within limits"};
            }
        } else if (!InRange(settings.radius, 1.e-4, WeatherVolumeLimits::MAX_RADIUS)) {
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather sphere volume radius must be positive and within limits"};
        }
        if (!InRange(settings.blendDistance, 0.0, WeatherVolumeLimits::MAX_BLEND_DISTANCE) || !InRange(settings.weight, 0.0, 1.0))
            return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "Weather volume blend distance or weight is outside supported limits"};
        return ValidateWeatherState(settings.state);
    }

    bool WeatherVolumeRegistry::Attach(const Uuid &world, const Uuid &actor, const WeatherVolumeComponent &component)
    {
        return world && actor && bindings[world].emplace(actor, &component).second;
    }

    void WeatherVolumeRegistry::Detach(const Uuid &world, const Uuid &actor, const WeatherVolumeComponent &component)
    {
        const auto found = bindings.find(world);
        if (found == bindings.end())
            return;
        const auto entry = found->second.find(actor);
        if (entry != found->second.end() && entry->second == &component)
            found->second.erase(entry);
        if (found->second.empty())
            bindings.erase(found);
    }

    void WeatherVolumeRegistry::CollectVolumes(const Uuid &world, std::vector<WeatherVolume> &out, std::vector<WeatherError> *errors) const
    {
        out.clear();
        const auto found = bindings.find(world);
        if (found == bindings.end())
            return;
        for (const auto &[actorId, component] : found->second) {
            if (!component || !component->GetSettings().enabled)
                continue;
            WeatherVolume built;
            if (const auto status = component->BuildVolume(built)) {
                if (errors)
                    errors->push_back(*status);
                continue;
            }
            out.push_back(std::move(built));
        }
    }

    WeatherVolumeComponent::~WeatherVolumeComponent()
    {
        OnDetachFromWorld();
    }

    void WeatherVolumeComponent::Reflect(SerializationContext *context)
    {
        constexpr auto label      = static_cast<uint32_t>(CommonPropertyKey::LABEL);
        constexpr auto tooltip    = static_cast<uint32_t>(CommonPropertyKey::TOOLTIP);
        constexpr auto order      = static_cast<uint32_t>(CommonPropertyKey::ORDER);
        constexpr auto min        = static_cast<uint32_t>(CommonPropertyKey::RANGE_MIN);
        constexpr auto max        = static_cast<uint32_t>(CommonPropertyKey::RANGE_MAX);
        constexpr auto step       = static_cast<uint32_t>(CommonPropertyKey::RANGE_STEP);
        constexpr auto assetType  = static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE);
        constexpr auto persistDef = static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT);

        context->Register<WeatherVolumeSettings>("WeatherVolumeSettings")
            .Member<&WeatherVolumeSettings::enabled>("enabled")
            .Property(label, Any(std::string_view("Enabled")))
            .Property(order, Any(0))
            .Member<&WeatherVolumeSettings::shape>("shape")
            .Property(label, Any(std::string_view("Volume Shape")))
            .Property(persistDef, Any(WeatherVolumeShape::BOX))
            .Property(order, Any(1))
            .Member<&WeatherVolumeSettings::halfExtents>("halfExtents")
            .Property(label, Any(std::string_view("Box Half Extents (m)")))
            .Property(order, Any(2))
            .Member<&WeatherVolumeSettings::radius>("radius")
            .Property(label, Any(std::string_view("Sphere Radius (m)")))
            .Property(min, Any(1.e-4f))
            .Property(max, Any(WeatherVolumeLimits::MAX_RADIUS))
            .Property(step, Any(1.f))
            .Property(order, Any(3))
            .Member<&WeatherVolumeSettings::blendDistance>("blendDistance")
            .Property(label, Any(std::string_view("Blend Distance (m)")))
            .Property(min, Any(0.f))
            .Property(max, Any(WeatherVolumeLimits::MAX_BLEND_DISTANCE))
            .Property(step, Any(0.5f))
            .Property(order, Any(4))
            .Member<&WeatherVolumeSettings::priority>("priority")
            .Property(label, Any(std::string_view("Priority")))
            .Property(tooltip, Any(std::string_view("Higher priority volumes blend over lower priority volumes")))
            .Property(order, Any(5))
            .Member<&WeatherVolumeSettings::weight>("weight")
            .Property(label, Any(std::string_view("Blend Weight")))
            .Property(min, Any(0.f))
            .Property(max, Any(1.f))
            .Property(step, Any(0.05f))
            .Property(order, Any(6))
            .Member<&WeatherVolumeSettings::presetAsset>("presetAsset")
            .Property(label, Any(std::string_view("Weather Preset Asset")))
            .Property(tooltip, Any(std::string_view("Optional cooked WeatherPreset asset; overrides inline state when set")))
            .Property(assetType, Any(std::string_view("WeatherPreset")))
            .Property(order, Any(7))
            .Member<&WeatherVolumeSettings::state>("state")
            .Property(label, Any(std::string_view("Inline Weather State")))
            .Property(order, Any(8));

        context->Register<WeatherVolumeComponent>("WeatherVolumeComponent")
            .Member<&WeatherVolumeComponent::SetSettings, &WeatherVolumeComponent::GetSettings>("volume");
        ComponentFactory::Get()->RegisterComponent<WeatherVolumeComponent>(
            "Weather", {Name("Weather")}, [](const void *value, std::string &error) {
                if (!value) {
                    error = "Missing WeatherVolumeSettings value";
                    return false;
                }
                if (const auto invalid = ValidateWeatherVolumeSettings(*static_cast<const WeatherVolumeSettings *>(value))) {
                    error = invalid->message;
                    return false;
                }
                return true;
            });
    }

    void WeatherVolumeComponent::LoadJson(JsonInputArchive &archive)
    {
        WeatherVolumeSettings loaded;
        archive.LoadValueObject(loaded);
        if (!archive.GetError().empty())
            return;
        if (const auto invalid = ValidateWeatherVolumeSettings(loaded)) {
            archive.SetError(invalid->message);
            return;
        }
        data = loaded;
    }

    bool WeatherVolumeComponent::SetSettings(const WeatherVolumeSettings &value)
    {
        if (ValidateWeatherVolumeSettings(value))
            return false;
        data = value;
        return true;
    }

    void WeatherVolumeComponent::ResetPresetCache() const
    {
        cachedPresetId      = {};
        cachedProductSerial = 0;
        cachedPresetAsset.reset();
        pendingPresetRequest.reset();
        presetLoadFailed = false;
        cachedPresetError.clear();
    }

    WeatherVolumeComponent::PresetResolveState WeatherVolumeComponent::ResolvePresetAsync(WeatherState &outState, std::string &outError) const
    {
        if (!data.presetAsset) {
            ResetPresetCache();
            outState = data.state;
            outError.clear();
            return PresetResolveState::Ready;
        }

        auto *manager = AssetManager::Get();
        if (!manager) {
            outError = "AssetManager is unavailable";
            return PresetResolveState::Failed;
        }

        const Name     presetType(std::string(AssetTraits<WeatherPresetAsset>::ASSET_TYPE).c_str());
        const uint64_t serial = manager->GetProductChangeSerial();
        if (cachedPresetId != data.presetAsset) {
            ResetPresetCache();
            cachedPresetId = data.presetAsset;
        } else if (cachedProductSerial != serial) {
            if (cachedPresetAsset && cachedPresetAsset->IsLoaded() && manager->FindAsset(data.presetAsset) == cachedPresetAsset) {
                cachedProductSerial = serial;
            } else {
                cachedPresetAsset.reset();
                pendingPresetRequest.reset();
                presetLoadFailed = false;
                cachedPresetError.clear();
            }
        }

        if (!cachedPresetAsset && !pendingPresetRequest && !presetLoadFailed) {
            cachedProductSerial = serial;
            if (auto existing = manager->FindAsset(data.presetAsset); existing && existing->GetType() == presetType) {
                cachedPresetAsset = std::move(existing);
            } else {
                pendingPresetRequest = manager->LoadAssetAsync(data.presetAsset, AssetLoadPolicy::ProductsOnly);
            }
        }

        if (pendingPresetRequest) {
            if (!pendingPresetRequest->IsResolved()) {
                outError = "WeatherPreset asset is loading";
                return PresetResolveState::Loading;
            }
            AssetPtr raw = pendingPresetRequest->GetAsset();
            pendingPresetRequest.reset();
            if (!raw || raw->GetType() != presetType) {
                presetLoadFailed  = true;
                cachedPresetError = "WeatherPreset asset could not be loaded";
                outError          = cachedPresetError;
                return PresetResolveState::Failed;
            }
            cachedPresetAsset = std::move(raw);
        }

        if (cachedPresetAsset) {
            const auto status = cachedPresetAsset->GetStatus();
            if (status == AssetBase::Status::INITIAL || status == AssetBase::Status::LOADING) {
                outError = "WeatherPreset asset is loading";
                return PresetResolveState::Loading;
            }
            if (status != AssetBase::Status::LOADED) {
                presetLoadFailed  = true;
                cachedPresetError = "WeatherPreset asset product is invalid or incomplete";
                cachedPresetAsset.reset();
                outError = cachedPresetError;
                return PresetResolveState::Failed;
            }
            const auto &typed = *static_cast<const Asset<WeatherPresetAsset> *>(cachedPresetAsset.get());
            if (!typed.Data().IsLoadValid()) {
                presetLoadFailed  = true;
                cachedPresetError = "WeatherPreset asset product is invalid or incomplete";
                cachedPresetAsset.reset();
                outError = cachedPresetError;
                return PresetResolveState::Failed;
            }
            if (const auto invalid = ValidateWeatherState(typed.Data().state)) {
                presetLoadFailed  = true;
                cachedPresetError = invalid->message;
                cachedPresetAsset.reset();
                outError = cachedPresetError;
                return PresetResolveState::Failed;
            }
            outState = typed.Data().state;
            outError.clear();
            return PresetResolveState::Ready;
        }

        outError = presetLoadFailed && !cachedPresetError.empty() ? cachedPresetError : "WeatherPreset asset could not be loaded";
        return PresetResolveState::Failed;
    }

    ComponentPreparation WeatherVolumeComponent::PrepareForWorld(World &, std::string &error)
    {
        if (const auto invalid = ValidateWeatherVolumeSettings(data)) {
            error = invalid->message;
            return ComponentPreparation::Failed;
        }
        return PollWorldPreparation(error);
    }

    ComponentPreparation WeatherVolumeComponent::PollWorldPreparation(std::string &error)
    {
        if (!data.presetAsset) {
            error.clear();
            return ComponentPreparation::Ready;
        }
        WeatherState state;
        switch (ResolvePresetAsync(state, error)) {
        case PresetResolveState::Ready: return ComponentPreparation::Ready;
        case PresetResolveState::Loading: return ComponentPreparation::Preparing;
        case PresetResolveState::Failed: return ComponentPreparation::Failed;
        }
        return ComponentPreparation::Failed;
    }

    void WeatherVolumeComponent::CancelPreparation()
    {
        ResetPresetCache();
    }

    bool WeatherVolumeComponent::TryAttachToWorld(std::string &error)
    {
        if (const auto invalid = ValidateWeatherVolumeSettings(data)) {
            error = invalid->message;
            return false;
        }
        const auto *actor = GetActor();
        const auto *world = actor ? actor->GetWorld() : nullptr;
        if (!world) {
            error = "WeatherVolumeComponent requires an attached World";
            return false;
        }
        if (attachedWorld == world->GetRuntimeId() && attachedActor == actor->GetUuid())
            return true;
        const Uuid previousWorld = attachedWorld;
        const Uuid previousActor = attachedActor;
        if (!WeatherVolumeRegistry::Get()->Attach(world->GetRuntimeId(), actor->GetUuid(), *this)) {
            error = "Duplicate WeatherVolumeComponent binding for this actor";
            return false;
        }
        if (previousWorld)
            WeatherVolumeRegistry::Get()->Detach(previousWorld, previousActor, *this);
        attachedWorld = world->GetRuntimeId();
        attachedActor = actor->GetUuid();
        return true;
    }

    void WeatherVolumeComponent::OnDetachFromWorld()
    {
        if (attachedWorld)
            WeatherVolumeRegistry::Get()->Detach(attachedWorld, attachedActor, *this);
        attachedWorld = {};
        attachedActor = {};
        ResetPresetCache();
    }

    WeatherStatus WeatherVolumeComponent::BuildVolume(WeatherVolume &out) const
    {
        if (const auto invalid = ValidateWeatherVolumeSettings(data))
            return invalid;
        auto *actor = GetActor();
        if (!actor)
            return WeatherError{WeatherErrorCode::NOT_READY, "WeatherVolumeComponent has no owning actor"};
        Matrix4 worldToLocal = Matrix4::Identity();
        if (const auto *transform = actor->GetComponent<TransformComponent>()) {
            const Matrix4 worldMatrix = transform->GetWorldMatrix();
            const float   det         = worldMatrix.Determinant();
            if (!std::isfinite(det) || std::abs(det) <= 1.e-12f)
                return WeatherError{WeatherErrorCode::INVALID_ARGUMENT, "WeatherVolumeComponent has a singular world transform"};
            worldToLocal = worldMatrix.Inverse();
        }
        WeatherState resolvedState = data.state;
        if (data.presetAsset) {
            std::string loadError;
            if (ResolvePresetAsync(resolvedState, loadError) != PresetResolveState::Ready)
                return WeatherError{WeatherErrorCode::NOT_READY, std::move(loadError)};
        } else if (cachedPresetId) {
            ResetPresetCache();
        }
        WeatherVolume volume;
        volume.id            = actor->GetUuid();
        volume.shape         = data.shape;
        volume.worldToLocal  = worldToLocal;
        volume.halfExtents   = data.halfExtents;
        volume.radius        = data.radius;
        volume.blendDistance = data.blendDistance;
        volume.priority      = data.priority;
        volume.weight        = data.weight;
        volume.state         = resolvedState;
        if (const auto status = ValidateWeatherVolume(volume))
            return status;
        out = std::move(volume);
        return {};
    }
} // namespace sky::weather
