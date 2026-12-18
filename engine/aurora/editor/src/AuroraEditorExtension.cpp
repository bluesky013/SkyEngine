//
// Aurora editor extension (see AuroraEditorExtension.h).
//

#include <aurora/editor/AuroraEditorExtension.h>

#include <aurora/adaptor/assets/SceneAssets.h>
#include <aurora/adaptor/components/CameraComponent.h>
#include <aurora/adaptor/components/DirectLightComponent.h>
#include <aurora/adaptor/components/EnvironmentComponent.h>
#include <aurora/adaptor/components/PointLightComponent.h>
#include <aurora/adaptor/components/StaticMeshComponent.h>
#include <aurora/editor/AuroraAssetViews.h>
#include <aurora/pipeline/SceneBloom.h>
#include <core/logger/Logger.h>
#include <editor/core/actor/EditorActorCreation.h>
#include <editor/core/asset/AssetPreviewProvider.h>
#include <editor/core/extension/ComponentEditorRegistry.h>
#include <editor/core/preferences/ProjectEditorSettings.h>
#include <editor/core/property/PropertyUiMetaRegistry.h>
#include <framework/asset/AssetDataBase.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/TransformComponent.h>

#include <functional>
#include <vector>

namespace sky::aurora::editor {

    const char *AuroraEditorExtension::GetName() const
    {
        return "AuroraEditor";
    }

    void AuroraEditorExtension::Register()
    {
        creationSettings = {};
        if (const auto source = AssetDataBase::Get()->FindAsset("engine", FilePath(scene_assets::LIT)))
            creationSettings.material = source->uuid;
        const auto plane = AssetDataBase::Get()->FindAsset("engine", FilePath(scene_assets::PLANE));
        if (!plane || !sky::editor::AssetPreviewProviderRegistry::Get()->SetGroundAssets(plane->uuid, creationSettings.material))
            LOG_W("AuroraEditor", "Preview ground assets are unavailable.");
        auto                       &pages = sky::editor::ProjectEditorSettings::Get()->Pages();
        sky::editor::PreferencePage page{"aurora.creation", "Object Creation / Mesh", &creationSettings,
                                         GetTypeNode(TypeInfo<MeshCreationSettings>::RegisteredId())};
        page.validate = [](const sky::editor::PreferencePage &value) {
            return ValidateMeshCreationSettings(*static_cast<const MeshCreationSettings *>(value.object));
        };
        settingsRegistration               = pages.Add(std::move(page));
        creationLifetime                   = std::make_shared<char>();
        const std::weak_ptr<void> lifetime = creationLifetime;
        for (const bool cube : {true, false}) {
            const char *id = cube ? "cube" : "plane";
            if (sky::editor::EditorActorCreation::Get()->RegisterCreation(
                    {id, cube ? "Cube" : "Plane", "Scene", cube ? 1 : 2, [this, cube, lifetime](Actor &actor) {
                         if (lifetime.expired())
                             return false;
                         if (!sky::editor::ProjectEditorSettings::Get()->IsReady()) {
                             LOG_E("AuroraEditor", "Repair the project editor settings and restart the editor before creating meshes.");
                             return false;
                         }
                         const auto status = ValidateMeshCreationSettings(creationSettings);
                         if (!status.Succeeded()) {
                             LOG_E("AuroraEditor", "Cannot create mesh: %s", status.message.c_str());
                             return false;
                         }
                         const auto source = AssetDataBase::Get()->FindAsset("engine", FilePath(cube ? scene_assets::CUBE : scene_assets::PLANE));
                         if (!source) {
                             LOG_E("AuroraEditor", "Missing mesh asset: %s", cube ? scene_assets::CUBE : scene_assets::PLANE);
                             return false;
                         }
                         actor.SetName(cube ? "Cube" : "Plane");
                         auto *mesh = actor.AddComponent<StaticMeshComponent>();
                         mesh->SetMeshUuid(source->uuid);
                         mesh->SetMaterialUuid(creationSettings.material);
                         mesh->SetCastShadow(true);
                         mesh->SetReceiveShadow(true);
                         if (!cube) {
                             auto *transform = actor.GetComponent<TransformComponent>();
                             if (!transform)
                                 transform = actor.AddComponent<TransformComponent>();
                             transform->SetLocalTranslation({0, -.5f, 0});
                         }
                         return true;
                     }}))
                creators.emplace_back(id);
        }
        const auto add = [&](const char *id, const char *label, int order, std::function<bool(Actor &)> create) {
            if (sky::editor::EditorActorCreation::Get()->RegisterCreation(
                    {id, label, "Scene", order,
                     [lifetime, create = std::move(create)](Actor &actor) { return !lifetime.expired() && create(actor); }}))
                creators.emplace_back(id);
        };
        add("point-light", "Point Light", 3, [](Actor &actor) {
            actor.SetName("Point Light");
            actor.AddComponent<PointLightComponent>();
            actor.GetComponent<TransformComponent>()->SetLocalTranslation({2, 2, 2});
            return true;
        });
        add("directional-light", "Directional Light", 4, [](Actor &actor) {
            actor.SetName("Directional Light");
            actor.AddComponent<DirectLightComponent>()->SetCastShadow(true);
            actor.GetComponent<TransformComponent>()->SetLocalRotationEuler({-40, 30, 0});
            return true;
        });
        add("camera", "Camera", 5, [](Actor &actor) {
            actor.SetName("Camera");
            actor.AddComponent<CameraComponent>();
            actor.GetComponent<TransformComponent>()->SetLocalTranslation({0, 0, 5});
            return true;
        });
        add("environment", "Environment", 6, [](Actor &actor) {
            actor.SetName("Environment");
            return actor.AddComponent<EnvironmentComponent>() != nullptr;
        });

        using sky::editor::PropertyUiMeta;
        sky::editor::PropertyUiMetaRegistry::Get()
            ->ForType<EnvironmentData>()
            .Member("intensity", PropertyUiMeta{.rangeMin = 0.0, .rangeMax = 64.0})
            .Member("exposure", PropertyUiMeta{.rangeMin = -16.0, .rangeMax = 32.0})
            .Member("lensTransmittance", PropertyUiMeta{.rangeMin = 0.01, .rangeMax = 1.0})
            .Member("atmosphereMultipleScattering", PropertyUiMeta{.label = "Atmosphere Multiple Scattering"})
            .Member("cloudMultipleScattering", PropertyUiMeta{.label = "Cloud Multiple Scattering"})
            .Member("groundAlbedo", PropertyUiMeta{.label = "Average Ground Albedo", .rangeMin = 0.0, .rangeMax = 1.0})
            .Member("bloom", PropertyUiMeta{.label = "Bloom"})
            .Member("gi", PropertyUiMeta{.label = "Dynamic Diffuse GI"});

        sky::editor::PropertyUiMetaRegistry::Get()
            ->ForType<SceneBloomSettings>()
            .Member("enabled", PropertyUiMeta{.label = "Enabled"})
            .Member("threshold", PropertyUiMeta{.label = "Threshold", .rangeMin = 0.0, .rangeMax = 64.0})
            .Member("softKnee", PropertyUiMeta{.label = "Soft Knee", .rangeMin = 0.0, .rangeMax = 1.0})
            .Member("intensity", PropertyUiMeta{.label = "Intensity", .rangeMin = 0.0, .rangeMax = 8.0})
            .Member("scatter", PropertyUiMeta{.label = "Scatter", .rangeMin = 0.05, .rangeMax = 0.95})
            .Member("clamp", PropertyUiMeta{.label = "Clamp", .rangeMin = 0.0, .rangeMax = 1024.0})
            .Member("anamorphicRatio", PropertyUiMeta{.label = "Anamorphic Ratio", .rangeMin = 0.0, .rangeMax = 1.0})
            .Member("anamorphicTint", PropertyUiMeta{.label = "Anamorphic Tint", .rangeMin = 0.0, .rangeMax = 4.0});

        auto      *compRegistry = sky::editor::ComponentEditorRegistry::Get();
        const auto registerComp = [&](std::string_view name, int32_t order) {
            const Uuid id = MakeComponentTypeId(name);
            if (compRegistry->Register({.componentTypeId = id, .menuCategory = "Aurora", .menuOrder = order})) {
                registeredComponentEditors.push_back(id);
            }
        };
        registerComp("StaticMeshComponent", 0);
        registerComp("SkeletalMeshComponent", 1);
        registerComp("LodGroupComponent", 2);
        registerComp("DirectLightComponent", 3);
        registerComp("PointLightComponent", 4);
        registerComp("SpotLightComponent", 5);
        registerComp("CameraComponent", 6);
        registerComp("EnvironmentComponent", 7);

        RegisterAuroraAssetViews();
    }

    void AuroraEditorExtension::Unregister()
    {
        auto *compRegistry = sky::editor::ComponentEditorRegistry::Get();
        for (const auto &id : registeredComponentEditors) {
            compRegistry->Unregister(id);
        }
        registeredComponentEditors.clear();
        sky::editor::PropertyUiMetaRegistry::Get()->UnregisterType(TypeInfo<SceneBloomSettings>::RegisteredId());
        sky::editor::PropertyUiMetaRegistry::Get()->UnregisterType(TypeInfo<EnvironmentData>::RegisteredId());

        sky::editor::AssetPreviewProviderRegistry::Get()->SetGroundAssets({}, {});
        creationLifetime.reset();
        for (const auto &id : creators)
            sky::editor::EditorActorCreation::Get()->UnRegisterCreation(id);
        creators.clear();
        UnregisterAuroraAssetViews();
        sky::editor::ProjectEditorSettings::Get()->Pages().RemoveRegistration(settingsRegistration);
        settingsRegistration = 0;
    }

    std::vector<std::string> AuroraEditorExtension::GetIconDirectories() const
    {
        return {"icons/aurora"};
    }

} // namespace sky::aurora::editor
