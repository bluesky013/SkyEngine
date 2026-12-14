#include <usd/UsdComponentAdapter.h>

#include <core/hash/Fnv1a.h>
#include <core/math/Quaternion.h>
#include <core/math/Vector3.h>
#include <framework/serialization/Any.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/ComponentFactory.h>
#include <framework/world/TransformComponent.h>
#include <usd/UsdReflectionBridge.h>
#include <usd/UsdSceneStage.h>

#include <algorithm>
#include <cmath>

namespace sky::usd {
    namespace {
        constexpr float DEG_TO_RAD = 0.017453292519943295F;
        constexpr float RAD_TO_DEG = 57.29577951308232F;

        bool CheckStatus(const Status &status, std::string &error)
        {
            if (status)
                return true;
            error = status.message;
            return false;
        }

        template <typename T>
        bool GetReflectedMember(const TypeNode &node, const Any &obj, std::string_view name, T &out)
        {
            const auto it = node.members.find(name);
            if (it == node.members.end() || !it->second.getterConstFn)
                return false;
            const Any val = it->second.getterConstFn(obj.Data());
            if (const auto *v = val.GetAsConst<T>()) {
                out = *v;
                return true;
            }
            return false;
        }

        bool SetReflectedMember(const TypeNode &node, Any &obj, std::string_view name, const Any &value)
        {
            const auto it = node.members.find(name);
            if (it == node.members.end() || !it->second.setterFn || !value.Data())
                return false;
            return it->second.setterFn(obj.Data(), value.Data());
        }

        bool ConstructPersistentData(const Uuid &componentTypeId, const char *componentName, const TypeNode *&outNode, Any &outObj, std::string &error)
        {
            const auto *dataType = ComponentFactory::Get()->GetPersistentDataType(componentTypeId);
            if (!dataType) {
                error = std::string(componentName) + " persistent schema is not registered (load Aurora.Metadata)";
                return false;
            }
            outNode = GetTypeNode(dataType->registeredId);
            outObj  = MakeAny(dataType->registeredId);
            if (!outNode || !outObj) {
                error = std::string(componentName) + " persistent data cannot be constructed";
                return false;
            }
            return true;
        }

        bool ReadOptionalBoolAttr(const UsdSceneStage &stage, const std::string &primPath, const std::string &attrName, bool &hasAttr, bool &out)
        {
            hasAttr = false;
            UsdAttributeInfo info;
            if (!stage.ReadAttribute(primPath, attrName, info) || !info.exists)
                return false;
            if (const auto *b = std::get_if<bool>(&info.value)) {
                hasAttr = true;
                out     = *b;
                return true;
            }
            return false;
        }

        bool EnsureComponentVisible(UsdSceneStage &stage, const std::string &primPath, const std::string &presentAttr, std::string &error)
        {
            if (!CheckStatus(stage.ClearAttribute(primPath, presentAttr), error))
                return false;
            // If a weaker sublayer still suppresses this component with present=false, override explicitly.
            bool hasPresent = false;
            bool presentVal = true;
            if (ReadOptionalBoolAttr(stage, primPath, presentAttr, hasPresent, presentVal) && !presentVal)
                return CheckStatus(stage.SetAttribute(primPath, presentAttr, true), error);
            return true;
        }

        const char *TransformOpForProperty(std::string_view propertyName)
        {
            if (propertyName == "translation")
                return "xformOp:translate";
            if (propertyName == "rotation")
                return "xformOp:orient";
            if (propertyName == "scale")
                return "xformOp:scale";
            return "";
        }

        std::string CameraAttrForProperty(bool hasCamera, std::string_view propertyName)
        {
            if (hasCamera)
                return propertyName == "fov" ? "focalLength" : "clippingRange";
            return "sky:comp:CameraComponent:" + std::string(propertyName);
        }

        std::string DirectLightAttrForProperty(bool hasDistantLight, std::string_view propertyName)
        {
            if (hasDistantLight) {
                if (propertyName == "color")
                    return "inputs:color";
                if (propertyName == "intensity")
                    return "inputs:intensity";
            }
            return "sky:comp:DirectLightComponent:" + std::string(propertyName);
        }

        // TransformComponent <-> standard UsdGeomXformable (xformOp:translate/orient/scale).
        class TransformAdapter final : public IUsdComponentAdapter {
        public:
            std::string ComponentName() const override
            {
                return "TransformComponent";
            }
            Uuid ComponentTypeId() const override
            {
                return ResolveComponentTypeByName("TransformComponent");
            }
            bool IsPresent(const UsdSceneStage &, const UsdPrimInfo &) const override
            {
                return true;
            }
            bool ReadPersistent(const UsdSceneStage &, const UsdPrimInfo &prim, Any &outData, std::string &) const override
            {
                TransformData data;
                data.local  = prim.local;
                data.global = prim.local;
                outData     = Any(data);
                return true;
            }
            bool WritePersistent(UsdSceneStage &stage, const std::string &primPath, const Any &data, bool, std::string &error) const override
            {
                const auto *tr = data.GetAsConst<TransformData>();
                if (!tr) {
                    error = "TransformAdapter expects TransformData";
                    return false;
                }
                return CheckStatus(stage.SetTransform(primPath, tr->local), error);
            }
            bool AddToPrim(UsdSceneStage &, const std::string &, std::string &error) const override
            {
                error = "TransformComponent is always present on every USD actor";
                return false;
            }
            bool RemoveFromPrim(UsdSceneStage &, const std::string &, std::string &error) const override
            {
                error = "TransformComponent cannot be removed";
                return false;
            }
            bool CanEditProperty(std::string_view propertyName) const override
            {
                return *TransformOpForProperty(propertyName) != '\0';
            }
            bool IsPropertyAuthoredInEditLayer(const UsdSceneStage &stage,
                                               const std::string   &primPath,
                                               std::string_view     propertyName) const override
            {
                const char *op = TransformOpForProperty(propertyName);
                if (!*op)
                    return false;
                UsdAttributeInfo info;
                return stage.ReadAttribute(primPath, op, info) && info.authoredInEditLayer;
            }
            bool EditProperty(UsdSceneStage     &stage,
                              const std::string &primPath,
                              std::string_view   propertyName,
                              const Any         &value,
                              std::string       &error) const override
            {
                if (propertyName == "translation") {
                    const auto *v = value.GetAsConst<Vector3>();
                    if (!v) {
                        error = "translation expects Vector3";
                        return false;
                    }
                    return CheckStatus(stage.SetTranslate(primPath, *v), error);
                }
                if (propertyName == "rotation") {
                    Quaternion q;
                    if (const auto *euler = value.GetAsConst<Vector3>()) {
                        q.FromEulerYZX(*euler);
                    } else if (const auto *quat = value.GetAsConst<Quaternion>()) {
                        q = *quat;
                    } else {
                        error = "rotation expects Vector3 Euler or Quaternion";
                        return false;
                    }
                    return CheckStatus(stage.SetOrient(primPath, q), error);
                }
                if (propertyName == "scale") {
                    const auto *v = value.GetAsConst<Vector3>();
                    if (!v) {
                        error = "scale expects Vector3";
                        return false;
                    }
                    return CheckStatus(stage.SetScale(primPath, *v), error);
                }
                error = "Unsupported TransformComponent property: " + std::string(propertyName);
                return false;
            }
            bool ClearProperty(UsdSceneStage     &stage,
                               const std::string &primPath,
                               std::string_view   propertyName,
                               std::string       &error) const override
            {
                const char *op = TransformOpForProperty(propertyName);
                if (!*op) {
                    error = "Unsupported TransformComponent property";
                    return false;
                }
                return CheckStatus(stage.ClearTransformOp(primPath, op), error);
            }
        };

        // CameraComponent <-> UsdGeomCamera (via reflection, zero link dependency on Aurora).
        class CameraAdapter final : public IUsdComponentAdapter {
        public:
            std::string ComponentName() const override
            {
                return "CameraComponent";
            }
            Uuid ComponentTypeId() const override
            {
                return ResolveComponentTypeByName("CameraComponent");
            }
            bool IsPresent(const UsdSceneStage &stage, const UsdPrimInfo &prim) const override
            {
                bool hasPresent = false;
                bool presentVal = false;
                ReadOptionalBoolAttr(stage, prim.path, "sky:comp:CameraComponent:present", hasPresent, presentVal);
                return hasPresent ? presentVal : prim.hasCamera;
            }
            bool ReadPersistent(const UsdSceneStage &stage, const UsdPrimInfo &prim, Any &outData, std::string &error) const override
            {
                const TypeNode *node = nullptr;
                Any             obj;
                if (!ConstructPersistentData(ComponentTypeId(), "CameraComponent", node, obj, error))
                    return false;

                UsdCameraData cam = prim.camera;
                if (!prim.hasCamera) {
                    const auto readFloat = [&](const char *attrName, float &target, bool scaleToDeg) -> bool {
                        UsdAttributeInfo a;
                        if (!CheckStatus(stage.ReadAttribute(prim.path, attrName, a), error))
                            return false;
                        if (!a.exists)
                            return true;
                        const auto *f = std::get_if<float>(&a.value);
                        if (!f) {
                            error = std::string("CameraComponent attribute '") + attrName + "' expects float";
                            return false;
                        }
                        target = scaleToDeg ? (*f * RAD_TO_DEG) : *f;
                        return true;
                    };
                    if (!readFloat("sky:comp:CameraComponent:fov", cam.fovY, true) ||
                        !readFloat("sky:comp:CameraComponent:nearZ", cam.nearPlane, false) ||
                        !readFloat("sky:comp:CameraComponent:farZ", cam.farPlane, false)) {
                        return false;
                    }
                }
                if (!SetReflectedMember(*node, obj, "fov", Any(cam.fovY * DEG_TO_RAD)) ||
                    !SetReflectedMember(*node, obj, "nearZ", Any(cam.nearPlane)) ||
                    !SetReflectedMember(*node, obj, "farZ", Any(cam.farPlane))) {
                    error = "CameraComponent persistent data setter failed";
                    return false;
                }
                outData = std::move(obj);
                return true;
            }
            bool WritePersistent(UsdSceneStage     &stage,
                                 const std::string &primPath,
                                 const Any         &data,
                                 bool,
                                 std::string       &error) const override
            {
                const TypeNode *node = GetTypeNode(data);
                if (!node || !data.Data()) {
                    error = "CameraComponent data lacks reflection metadata";
                    return false;
                }
                UsdCameraData cam;
                float         fovRad = 0.785398F;
                if (GetReflectedMember(*node, data, "fov", fovRad))
                    cam.fovY = fovRad * RAD_TO_DEG;
                GetReflectedMember(*node, data, "nearZ", cam.nearPlane);
                GetReflectedMember(*node, data, "farZ", cam.farPlane);

                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (info.typeName.empty() || info.typeName == "Xform") {
                    if (!CheckStatus(stage.SetPrimType(primPath, "Camera"), error))
                        return false;
                    info.hasCamera = true;
                }
                if (info.hasCamera) {
                    return CheckStatus(stage.SetCamera(primPath, cam), error) &&
                           EnsureComponentVisible(stage, primPath, "sky:comp:CameraComponent:present", error);
                }
                return CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:present", true), error) &&
                       CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:fov", cam.fovY * DEG_TO_RAD), error) &&
                       CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:nearZ", cam.nearPlane), error) &&
                       CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:farZ", cam.farPlane), error);
            }
            bool AddToPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const override
            {
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (info.typeName.empty() || info.typeName == "Xform") {
                    return CheckStatus(stage.SetPrimType(primPath, "Camera"), error) &&
                           CheckStatus(stage.SetCamera(primPath, {45.0F, 16.0F / 9.0F, 0.1F, 1000.0F}), error) &&
                           EnsureComponentVisible(stage, primPath, "sky:comp:CameraComponent:present", error);
                }
                return CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:present", true), error);
            }
            bool RemoveFromPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const override
            {
                return CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:present", false), error);
            }
            bool CanEditProperty(std::string_view propertyName) const override
            {
                return propertyName == "fov" || propertyName == "nearZ" || propertyName == "farZ";
            }
            bool IsPropertyAuthoredInEditLayer(const UsdSceneStage &stage,
                                               const std::string   &primPath,
                                               std::string_view     propertyName) const override
            {
                UsdPrimInfo info;
                if (!stage.ReadPrim(primPath, info))
                    return false;
                UsdAttributeInfo a;
                return stage.ReadAttribute(primPath, CameraAttrForProperty(info.hasCamera, propertyName), a) && a.authoredInEditLayer;
            }
            bool EditProperty(UsdSceneStage     &stage,
                              const std::string &primPath,
                              std::string_view   propertyName,
                              const Any         &value,
                              std::string       &error) const override
            {
                const auto *f = value.GetAsConst<float>();
                if (!f || !std::isfinite(*f)) {
                    error = "CameraComponent property expects a finite float";
                    return false;
                }
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (propertyName == "fov") {
                    const float fovDeg = *f * RAD_TO_DEG;
                    if (!std::isfinite(fovDeg) || fovDeg <= 0.0F || fovDeg >= 180.0F) {
                        error = "Camera fov must be in (0, pi)";
                        return false;
                    }
                    if (!info.hasCamera)
                        return CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:fov", *f), error);
                    float            vAper = 24.0F;
                    UsdAttributeInfo vAttr;
                    if (stage.ReadAttribute(primPath, "verticalAperture", vAttr) && vAttr.exists) {
                        if (const auto *va = std::get_if<float>(&vAttr.value); va && std::isfinite(*va) && *va > 0.0F)
                            vAper = *va;
                    }
                    const float focal = vAper / (2.0F * std::tan(fovDeg * 0.5F * DEG_TO_RAD));
                    return CheckStatus(stage.SetAttribute(primPath, "focalLength", focal), error);
                }
                if (propertyName == "nearZ" || propertyName == "farZ") {
                    float nearP = info.camera.nearPlane;
                    float farP  = info.camera.farPlane;
                    if (!info.hasCamera) {
                        UsdAttributeInfo a;
                        if (stage.ReadAttribute(primPath, "sky:comp:CameraComponent:nearZ", a) && a.exists) {
                            if (const auto *v = std::get_if<float>(&a.value))
                                nearP = *v;
                        }
                        if (stage.ReadAttribute(primPath, "sky:comp:CameraComponent:farZ", a) && a.exists) {
                            if (const auto *v = std::get_if<float>(&a.value))
                                farP = *v;
                        }
                    }
                    if (propertyName == "nearZ")
                        nearP = *f;
                    else
                        farP = *f;
                    if (!std::isfinite(nearP) || !std::isfinite(farP) || nearP <= 0.0F || farP <= nearP) {
                        error = "Invalid camera clipping range";
                        return false;
                    }
                    if (info.hasCamera)
                        return CheckStatus(stage.SetAttribute(primPath, "clippingRange", Vector2(nearP, farP)), error);
                    return CheckStatus(stage.SetAttribute(primPath, "sky:comp:CameraComponent:" + std::string(propertyName), *f), error);
                }
                error = "Unknown CameraComponent property";
                return false;
            }
            bool ClearProperty(UsdSceneStage     &stage,
                               const std::string &primPath,
                               std::string_view   propertyName,
                               std::string       &error) const override
            {
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                return CheckStatus(stage.ClearAttribute(primPath, CameraAttrForProperty(info.hasCamera, propertyName)), error);
            }
        };

        // DirectLightComponent <-> UsdLuxDistantLight (via reflection, zero link dependency on Aurora).
        class DirectLightAdapter final : public IUsdComponentAdapter {
        public:
            std::string ComponentName() const override
            {
                return "DirectLightComponent";
            }
            Uuid ComponentTypeId() const override
            {
                return ResolveComponentTypeByName("DirectLightComponent");
            }
            bool IsPresent(const UsdSceneStage &stage, const UsdPrimInfo &prim) const override
            {
                bool hasPresent = false;
                bool presentVal = false;
                ReadOptionalBoolAttr(stage, prim.path, "sky:comp:DirectLightComponent:present", hasPresent, presentVal);
                return hasPresent ? presentVal : prim.hasDistantLight;
            }
            bool ReadPersistent(const UsdSceneStage &stage, const UsdPrimInfo &prim, Any &outData, std::string &error) const override
            {
                const TypeNode *node = nullptr;
                Any             obj;
                if (!ConstructPersistentData(ComponentTypeId(), "DirectLightComponent", node, obj, error))
                    return false;

                Vector3 color      = prim.distantLight.color;
                float   intensity  = prim.distantLight.intensity;
                bool    castShadow = true;
                if (!prim.hasDistantLight) {
                    UsdAttributeInfo a;
                    if (!CheckStatus(stage.ReadAttribute(prim.path, "sky:comp:DirectLightComponent:color", a), error))
                        return false;
                    if (a.exists) {
                        const auto *v = std::get_if<Vector3>(&a.value);
                        if (!v) {
                            error = "DirectLightComponent attribute 'color' expects Vector3";
                            return false;
                        }
                        color = *v;
                    }
                    if (!CheckStatus(stage.ReadAttribute(prim.path, "sky:comp:DirectLightComponent:intensity", a), error))
                        return false;
                    if (a.exists) {
                        const auto *f = std::get_if<float>(&a.value);
                        if (!f) {
                            error = "DirectLightComponent attribute 'intensity' expects float";
                            return false;
                        }
                        intensity = *f;
                    }
                }
                UsdAttributeInfo shadowAttr;
                if (!CheckStatus(stage.ReadAttribute(prim.path, "sky:comp:DirectLightComponent:castShadow", shadowAttr), error))
                    return false;
                if (shadowAttr.exists) {
                    const auto *b = std::get_if<bool>(&shadowAttr.value);
                    if (!b) {
                        error = "DirectLightComponent attribute 'castShadow' expects bool";
                        return false;
                    }
                    castShadow = *b;
                }
                if (!SetReflectedMember(*node, obj, "color", Any(color)) ||
                    !SetReflectedMember(*node, obj, "intensity", Any(intensity)) ||
                    !SetReflectedMember(*node, obj, "castShadow", Any(castShadow))) {
                    error = "DirectLightComponent persistent data setter failed";
                    return false;
                }
                outData = std::move(obj);
                return true;
            }
            bool WritePersistent(UsdSceneStage     &stage,
                                 const std::string &primPath,
                                 const Any         &data,
                                 bool               sparse,
                                 std::string       &error) const override
            {
                const TypeNode *node = GetTypeNode(data);
                if (!node || !data.Data()) {
                    error = "DirectLightComponent data lacks reflection metadata";
                    return false;
                }
                Vector3 color{1.0F, 1.0F, 1.0F};
                float   intensity  = 1.0F;
                bool    castShadow = true;
                GetReflectedMember(*node, data, "color", color);
                GetReflectedMember(*node, data, "intensity", intensity);
                GetReflectedMember(*node, data, "castShadow", castShadow);

                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (info.typeName.empty() || info.typeName == "Xform") {
                    if (!CheckStatus(stage.SetPrimType(primPath, "DistantLight"), error))
                        return false;
                    info.hasDistantLight = true;
                }
                if (info.hasDistantLight) {
                    if (!CheckStatus(stage.SetDistantLight(primPath, {color, intensity}), error) ||
                        !EnsureComponentVisible(stage, primPath, "sky:comp:DirectLightComponent:present", error)) {
                        return false;
                    }
                } else {
                    if (!std::isfinite(color.x) || !std::isfinite(color.y) || !std::isfinite(color.z) ||
                        !std::isfinite(intensity) || intensity < 0.0F) {
                        error = "DirectLightComponent color and intensity must be finite and non-negative";
                        return false;
                    }
                    if (!CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:present", true), error) ||
                        !CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:color", color), error) ||
                        !CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:intensity", intensity), error)) {
                        return false;
                    }
                }
                if (!sparse || !castShadow) {
                    return CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:castShadow", castShadow), error);
                }
                return true;
            }
            bool AddToPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const override
            {
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (info.typeName.empty() || info.typeName == "Xform") {
                    return CheckStatus(stage.SetPrimType(primPath, "DistantLight"), error) &&
                           CheckStatus(stage.SetDistantLight(primPath, {{1.0F, 1.0F, 1.0F}, 1.0F}), error) &&
                           EnsureComponentVisible(stage, primPath, "sky:comp:DirectLightComponent:present", error);
                }
                return CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:present", true), error);
            }
            bool RemoveFromPrim(UsdSceneStage &stage, const std::string &primPath, std::string &error) const override
            {
                return CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:present", false), error);
            }
            bool CanEditProperty(std::string_view propertyName) const override
            {
                return propertyName == "color" || propertyName == "intensity" || propertyName == "castShadow";
            }
            bool IsPropertyAuthoredInEditLayer(const UsdSceneStage &stage,
                                               const std::string   &primPath,
                                               std::string_view     propertyName) const override
            {
                UsdPrimInfo info;
                if (!stage.ReadPrim(primPath, info))
                    return false;
                UsdAttributeInfo a;
                return stage.ReadAttribute(primPath, DirectLightAttrForProperty(info.hasDistantLight, propertyName), a) &&
                       a.authoredInEditLayer;
            }
            bool EditProperty(UsdSceneStage     &stage,
                              const std::string &primPath,
                              std::string_view   propertyName,
                              const Any         &value,
                              std::string       &error) const override
            {
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                if (propertyName == "castShadow") {
                    const auto *b = value.GetAsConst<bool>();
                    if (!b) {
                        error = "castShadow expects bool";
                        return false;
                    }
                    return CheckStatus(stage.SetAttribute(primPath, "sky:comp:DirectLightComponent:castShadow", *b), error);
                }
                if (propertyName == "color") {
                    const auto *c = value.GetAsConst<Vector3>();
                    if (!c || !std::isfinite(c->x) || !std::isfinite(c->y) || !std::isfinite(c->z)) {
                        error = "color expects a finite Vector3";
                        return false;
                    }
                    return CheckStatus(stage.SetAttribute(primPath, DirectLightAttrForProperty(info.hasDistantLight, "color"), *c), error);
                }
                if (propertyName == "intensity") {
                    const auto *f = value.GetAsConst<float>();
                    if (!f || !std::isfinite(*f) || *f < 0.0F) {
                        error = "intensity expects a finite non-negative float";
                        return false;
                    }
                    return CheckStatus(stage.SetAttribute(primPath, DirectLightAttrForProperty(info.hasDistantLight, "intensity"), *f), error);
                }
                error = "Unknown DirectLightComponent property";
                return false;
            }
            bool ClearProperty(UsdSceneStage     &stage,
                               const std::string &primPath,
                               std::string_view   propertyName,
                               std::string       &error) const override
            {
                UsdPrimInfo info;
                if (!CheckStatus(stage.ReadPrim(primPath, info), error))
                    return false;
                return CheckStatus(stage.ClearAttribute(primPath, DirectLightAttrForProperty(info.hasDistantLight, propertyName)), error);
            }
        };
    } // namespace

    Uuid ResolveComponentTypeByName(std::string_view componentName)
    {
        if (const auto *node = SerializationContext::Get()->FindType(componentName); node && node->info)
            return node->info->registeredId;
        return Uuid::CreateWithSeed(Fnv1a32(componentName));
    }

    std::string ResolveComponentNameByType(const Uuid &componentType)
    {
        if (const auto *info = ComponentFactory::Get()->Find(componentType); info && !info->name.empty())
            return info->name;
        if (const auto *adapter = UsdComponentAdapterRegistry::Get()->FindByType(componentType))
            return adapter->ComponentName();
        if (const auto *node = GetTypeNode(componentType); node && node->info && !node->info->name.empty())
            return std::string(node->info->name);
        // When only metadata modules are loaded (e.g. headless AssetTool), derive the verified component name from its Data type.
        if (const auto *dataType = ComponentFactory::Get()->GetPersistentDataType(componentType); dataType && !dataType->name.empty()) {
            const std::string_view dataName = dataType->name;
            if (dataName.size() > 4 && dataName.ends_with("Data")) {
                const std::string stem(dataName.substr(0, dataName.size() - 4));
                if (Uuid::CreateWithSeed(Fnv1a32(stem)) == componentType)
                    return stem;
                const std::string withComp = stem + "Component";
                if (Uuid::CreateWithSeed(Fnv1a32(withComp)) == componentType)
                    return withComp;
            }
        }
        return componentType.ToString();
    }

    bool UsdComponentAdapterRegistry::Register(std::shared_ptr<IUsdComponentAdapter> adapter)
    {
        if (!adapter)
            return false;
        const std::string name = adapter->ComponentName();
        const Uuid        id   = adapter->ComponentTypeId();
        if (name.empty() || !id)
            return false;
        std::unique_lock<std::shared_mutex> lock(mutex);
        if (byName.contains(name) || byType.contains(id))
            return false;
        byName.emplace(name, adapter);
        byType.emplace(id, std::move(adapter));
        return true;
    }

    bool UsdComponentAdapterRegistry::Unregister(const std::string &componentName)
    {
        std::unique_lock<std::shared_mutex> lock(mutex);
        const auto                          it = byName.find(componentName);
        if (it == byName.end())
            return false;
        byType.erase(it->second->ComponentTypeId());
        byName.erase(it);
        return true;
    }

    const IUsdComponentAdapter *UsdComponentAdapterRegistry::FindByName(std::string_view componentName) const
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto                          it = byName.find(std::string(componentName));
        return it == byName.end() ? nullptr : it->second.get();
    }

    const IUsdComponentAdapter *UsdComponentAdapterRegistry::FindByType(const Uuid &componentTypeId) const
    {
        std::shared_lock<std::shared_mutex> lock(mutex);
        const auto                          it = byType.find(componentTypeId);
        return it == byType.end() ? nullptr : it->second.get();
    }

    std::vector<const IUsdComponentAdapter *> UsdComponentAdapterRegistry::ListAll() const
    {
        std::shared_lock<std::shared_mutex>       lock(mutex);
        std::vector<const IUsdComponentAdapter *> out;
        out.reserve(byName.size());
        for (const auto &[name, adapter] : byName) {
            out.push_back(adapter.get());
        }
        std::sort(out.begin(), out.end(),
                  [](const IUsdComponentAdapter *a, const IUsdComponentAdapter *b) { return a->ComponentName() < b->ComponentName(); });
        return out;
    }

    void UsdComponentAdapterRegistry::EnsureBuiltinAdapters()
    {
        std::unique_lock<std::shared_mutex> lock(mutex);
        auto                                addIfMissing = [&](std::shared_ptr<IUsdComponentAdapter> adapter) {
            const std::string name = adapter->ComponentName();
            const Uuid        id   = adapter->ComponentTypeId();
            if (!name.empty() && id && !byName.contains(name) && !byType.contains(id)) {
                byName.emplace(name, adapter);
                byType.emplace(id, std::move(adapter));
            }
        };
        addIfMissing(std::make_shared<TransformAdapter>());
        addIfMissing(std::make_shared<CameraAdapter>());
        addIfMissing(std::make_shared<DirectLightAdapter>());
    }

    bool ReadGenericComponentFromUsd(const UsdSceneStage &stage,
                                     const std::string   &primPath,
                                     const std::string   &componentName,
                                     Uuid                &outComponentType,
                                     Any                 &outData,
                                     std::string         &error)
    {
        auto             *factory  = ComponentFactory::Get();
        outComponentType           = ResolveComponentTypeByName(componentName);
        const TypeInfoRT *dataType = factory->GetPersistentDataType(outComponentType);
        if (!dataType) {
            const Uuid seeded = Uuid::CreateWithSeed(Fnv1a32(componentName));
            dataType          = factory->GetPersistentDataType(seeded);
            if (dataType)
                outComponentType = seeded;
        }
        if (!dataType) {
            error = "Unknown persistent component '" + componentName + "' on prim " + primPath +
                    " -- ensure its metadata module is loaded";
            return false;
        }
        const std::string prefix = std::string(COMP_PREFIX) + componentName + ":";
        return CheckStatus(ReadReflectedObjectFromUsd(stage, primPath, prefix, dataType, outData, MakeProjectReflectionOptions()), error);
    }

    bool WriteGenericComponentToUsd(UsdSceneStage     &stage,
                                    const std::string &primPath,
                                    const std::string &componentName,
                                    const Any         &data,
                                    bool               sparse,
                                    std::string       &error)
    {
        const std::string prefix = std::string(COMP_PREFIX) + componentName + ":";
        return CheckStatus(stage.SetAttribute(primPath, prefix + "present", true), error) &&
               CheckStatus(WriteReflectedObjectToUsd(stage, primPath, prefix, data, MakeProjectReflectionOptions(sparse)), error);
    }

} // namespace sky::usd
