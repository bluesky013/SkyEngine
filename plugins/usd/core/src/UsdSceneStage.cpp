#include <usd/UsdSceneStage.h>

#include "UsdValueCodec.h"

#include <core/file/FileSystem.h>
#include <core/hash/Sha256.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <span>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/rotation.h>
#include <pxr/base/gf/transform.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/references.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/mesh.h>
#include <pxr/usd/usdGeom/metrics.h>
#include <pxr/usd/usdGeom/primvarsAPI.h>
#include <pxr/usd/usdGeom/subset.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdGeom/xform.h>
#include <pxr/usd/usdGeom/xformable.h>
#include <pxr/usd/usdLux/distantLight.h>
#include <pxr/usd/usdLux/shapingAPI.h>
#include <pxr/usd/usdLux/sphereLight.h>
#include <pxr/usd/usdShade/material.h>
#include <pxr/usd/usdShade/materialBindingAPI.h>
#include <pxr/usd/usdShade/shader.h>
#include <pxr/usd/usdSkel/bindingAPI.h>
#include <pxr/usd/usdSkel/skeleton.h>

namespace sky::usd {
    namespace fs = std::filesystem;
    using namespace pxr;

    namespace {
        constexpr const char *ATTR_UUID           = "sky:uuid";
        constexpr const char *ATTR_DISPLAY_NAME   = "sky:displayName";
        constexpr const char *LAYER_ROLE_KEY      = "skyRole";
        constexpr const char *LAYER_ROLE_SUBLAYER = "sublayer";
        constexpr float       DEFAULT_APERTURE_MM = 24.0F;
        constexpr float       RAD_TO_DEG          = 57.29577951308232F;
        constexpr float       DEG_TO_RAD          = 0.017453292519943295F;

        bool IsFiniteTransform(const Transform &t)
        {
            const float values[] = {t.translation.x, t.translation.y, t.translation.z, t.rotation.w, t.rotation.x,
                                    t.rotation.y,    t.rotation.z,    t.scale.x,       t.scale.y,    t.scale.z};
            for (const float v : values) {
                if (!std::isfinite(v))
                    return false;
            }
            return t.scale.x != 0.0F && t.scale.y != 0.0F && t.scale.z != 0.0F;
        }

        bool IsInternalScopePath(const SdfPath &path)
        {
            const std::string text = path.GetString();
            return text.rfind("/__", 0) == 0;
        }

        Transform DecomposeMatrix(const GfMatrix4d &matrix)
        {
            Transform         out;
            const GfTransform decomposed(matrix);
            const GfVec3d     t = decomposed.GetTranslation();
            const GfQuatd     q = decomposed.GetRotation().GetQuat();
            const GfVec3d     s = decomposed.GetScale();
            out.translation     = Vector3(static_cast<float>(t[0]), static_cast<float>(t[1]), static_cast<float>(t[2]));
            out.rotation =
                Quaternion(static_cast<float>(q.GetReal()), static_cast<float>(q.GetImaginary()[0]),
                           static_cast<float>(q.GetImaginary()[1]), static_cast<float>(q.GetImaginary()[2]));
            out.rotation.Normalize();
            out.scale = Vector3(static_cast<float>(s[0]), static_cast<float>(s[1]), static_cast<float>(s[2]));
            return out;
        }

        GfMatrix4d ComposeTransformMatrix(const Transform &t)
        {
            GfTransform gf;
            gf.SetTranslation(GfVec3d(t.translation.x, t.translation.y, t.translation.z));
            Quaternion q = t.rotation;
            q.Normalize();
            gf.SetRotation(GfRotation(GfQuatd(q.w, GfVec3d(q.x, q.y, q.z))));
            gf.SetScale(GfVec3d(t.scale.x, t.scale.y, t.scale.z));
            return gf.GetMatrix();
        }

        Status ResolveExistingPrim(const UsdStageRefPtr &stage, const std::string &primPath, UsdPrim &outPrim)
        {
            const SdfPath path(primPath);
            if (path.IsEmpty() || !path.IsPrimPath())
                return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
            outPrim = stage->GetPrimAtPath(path);
            if (!outPrim || !outPrim.IsValid())
                return {Error::NOT_FOUND, primPath, "USD prim not found"};
            return {};
        }

        void StampSubLayerMetadata(const SdfLayerHandle &layer)
        {
            if (!layer)
                return;
            VtDictionary custom    = layer->GetCustomLayerData();
            custom[LAYER_ROLE_KEY] = VtValue(std::string(LAYER_ROLE_SUBLAYER));
            layer->SetCustomLayerData(custom);
        }

        Status AtomicSaveLayer(const SdfLayerHandle &layer)
        {
            if (!layer || layer->IsAnonymous())
                return {Error::INVALID_INPUT, {}, "Cannot save anonymous USD layer"};
            const std::string realPath = layer->GetRealPath();
            if (realPath.empty())
                return {Error::IO_ERROR, layer->GetIdentifier(), "USD layer has no file path"};

            std::string serialized;
            if (!layer->ExportToString(&serialized))
                return {Error::IO_ERROR, realPath, "Failed to serialize USD layer"};

            const fs::path  target(realPath);
            const fs::path  parentDir = target.parent_path().empty() ? fs::current_path() : target.parent_path();
            std::error_code ec;
            fs::create_directories(parentDir, ec);
            if (ec)
                return {Error::IO_ERROR, realPath, ec.message()};

            const NativeFileSystem         parentFs(FilePath(parentDir.string()));
            const FilePath                 fileName(target.filename().string());
            const FilePath                 tempName(target.filename().string() + ".sky-tmp-" + Uuid::Create().ToString());
            const std::span<const uint8_t> bytes(reinterpret_cast<const uint8_t *>(serialized.data()), serialized.size());
            if (const auto written = parentFs.WriteFileExclusive(tempName, bytes); !written)
                return {Error::IO_ERROR, realPath, written.message};
            if (const auto flushed = parentFs.FlushFile(tempName); !flushed && flushed.error != FileOperationError::Unsupported) {
                parentFs.RemoveFile(tempName);
                return {Error::IO_ERROR, realPath, flushed.message};
            }
            if (const auto replaced = parentFs.ReplaceFileAtomic(tempName, fileName); !replaced) {
                parentFs.RemoveFile(tempName);
                return {Error::IO_ERROR, realPath, "Atomic replace failed: " + replaced.message};
            }
            if (!layer->Reload(true))
                return {Error::IO_ERROR, realPath, "Saved USD layer could not be synchronized"};
            return {};
        }

        Status EnsureParentDir(const std::string &filePath)
        {
            const fs::path  target(filePath);
            const fs::path  parentDir = target.parent_path();
            std::error_code ec;
            if (!parentDir.empty()) {
                fs::create_directories(parentDir, ec);
                if (ec)
                    return {Error::IO_ERROR, filePath, ec.message()};
            }
            return {};
        }

        void EnsureXformOpOrder(const UsdPrim &prim, const char *opName)
        {
            const UsdGeomXformable xformable(prim);
            bool                   resets = false;
            const auto             ops    = xformable.GetOrderedXformOps(&resets);
            std::vector<TfToken>   order;
            order.reserve(ops.size() + 1);
            bool found = false;
            for (const auto &op : ops) {
                order.push_back(op.GetOpName());
                if (op.GetOpName() == opName) {
                    found = true;
                }
            }
            if (!found) {
                static const char *CANONICAL[] = {"xformOp:translate", "xformOp:orient", "xformOp:scale"};
                std::vector<TfToken> sorted;
                for (const char *c : CANONICAL) {
                    if (std::strcmp(c, opName) == 0 ||
                        std::find(order.begin(), order.end(), TfToken(c)) != order.end()) {
                        sorted.emplace_back(c);
                    }
                }
                for (const auto &tok : order) {
                    if (std::find(sorted.begin(), sorted.end(), tok) == sorted.end()) {
                        sorted.push_back(tok);
                    }
                }
                prim.CreateAttribute(TfToken("xformOpOrder"), SdfValueTypeNames->TokenArray, false)
                    .Set(VtTokenArray(sorted.begin(), sorted.end()));
            }
        }
    } // namespace

    struct UsdSceneStage::Impl {
        UsdStageRefPtr stage;

        Status CheckErrorMark(TfErrorMark &mark, const std::string &path, Error fallbackCode = Error::COMPOSITION_FAILED) const
        {
            if (mark.IsClean())
                return {};
            std::string message;
            for (const auto &err : mark) {
                if (!message.empty())
                    message += "; ";
                message += err.GetCommentary();
            }
            mark.Clear();
            return {fallbackCode, path, message};
        }
    };

    Uuid DeriveDeterministicPrimUuid(std::string_view primPath)
    {
        const auto digest = sky::Sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(primPath.data()), primPath.size()));
        uint8_t    bytes[16]{};
        std::memcpy(bytes, digest.data(), sizeof(bytes));
        bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0Fu) | 0x50u);
        bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3Fu) | 0x80u);
        Uuid result;
        std::memcpy(result.word, bytes, sizeof(bytes));
        return result;
    }

    std::string UsdSceneStage::SanitizePrimName(const std::string &name)
    {
        std::string out;
        out.reserve(name.size() + 1);
        for (const unsigned char ch : name) {
            out.push_back((std::isalnum(ch) || ch == '_') ? static_cast<char>(ch) : '_');
        }
        if (out.empty())
            return "Prim";
        if (std::isdigit(static_cast<unsigned char>(out.front())))
            out.insert(out.begin(), '_');
        return out;
    }

    UsdSceneStage::UsdSceneStage(std::unique_ptr<Impl> value) : impl(std::move(value)) {}
    UsdSceneStage::~UsdSceneStage() = default;

    Status UsdSceneStage::CreateAssemblyRoot(const std::string              &filePath,
                                             const std::string              &defaultPrimPath,
                                             const std::vector<std::string> &subLayerRelPaths,
                                             std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        if (filePath.empty())
            return {Error::INVALID_INPUT, {}, "USD assembly root file path is empty"};
        if (const auto dirStatus = EnsureParentDir(filePath); !dirStatus)
            return dirStatus;

        TfErrorMark mark;
        if (const auto existing = SdfLayer::Find(filePath)) {
            existing->Clear();
        }
        const auto layer = SdfLayer::CreateNew(filePath);
        if (!layer)
            return {Error::IO_ERROR, filePath, "Could not create USD assembly root layer"};
        for (const auto &sub : subLayerRelPaths) {
            if (!sub.empty()) {
                layer->InsertSubLayerPath(sub);
            }
        }
        const auto stage = UsdStage::Open(layer, UsdStage::LoadNone);
        if (!stage)
            return {Error::COMPOSITION_FAILED, filePath, "Could not open USD assembly root stage"};
        UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
        UsdGeomSetStageMetersPerUnit(stage, 1.0);
        if (!defaultPrimPath.empty()) {
            const SdfPath defPath(defaultPrimPath);
            if (!defPath.IsEmpty() && defPath.IsPrimPath()) {
                layer->SetDefaultPrim(defPath.GetNameToken());
            }
        }
        auto state   = std::make_unique<Impl>();
        state->stage = stage;
        if (const auto status = state->CheckErrorMark(mark, filePath); !status)
            return status;
        if (const auto saved = AtomicSaveLayer(layer); !saved)
            return saved;
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::CreateSubLayerFile(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        if (filePath.empty())
            return {Error::INVALID_INPUT, {}, "USD sublayer file path is empty"};
        if (const auto dirStatus = EnsureParentDir(filePath); !dirStatus)
            return dirStatus;

        TfErrorMark mark;
        if (const auto existing = SdfLayer::Find(filePath)) {
            existing->Clear();
        }
        const auto layer = SdfLayer::CreateNew(filePath);
        if (!layer)
            return {Error::IO_ERROR, filePath, "Could not create USD sublayer file"};
        StampSubLayerMetadata(layer);
        const auto stage = UsdStage::Open(layer, UsdStage::LoadNone);
        if (!stage)
            return {Error::COMPOSITION_FAILED, filePath, "Could not open USD sublayer stage"};
        UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
        UsdGeomSetStageMetersPerUnit(stage, 1.0);
        auto state   = std::make_unique<Impl>();
        state->stage = stage;
        if (const auto status = state->CheckErrorMark(mark, filePath); !status)
            return status;
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::CreateAssetLayer(const std::string              &filePath,
                                           const std::string              &defaultPrimPath,
                                           std::unique_ptr<UsdSceneStage> &out)
    {
        return CreateAssemblyRoot(filePath, defaultPrimPath, {}, out);
    }

    Status UsdSceneStage::OpenReadOnly(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        if (filePath.empty())
            return {Error::INVALID_INPUT, {}, "USD file path is empty"};
        TfErrorMark mark;
        if (const auto existing = SdfLayer::Find(filePath)) {
            existing->Reload(true);
        }
        const auto stage = UsdStage::Open(filePath, UsdStage::LoadAll);
        if (!stage) {
            mark.Clear();
            return {Error::COMPOSITION_FAILED, filePath, "Could not open USD stage"};
        }
        for (const auto &layer : stage->GetLayerStack(false)) {
            if (layer && !layer->IsAnonymous()) {
                layer->Reload(true);
            }
        }
        auto state   = std::make_unique<Impl>();
        state->stage = stage;
        if (const auto status = state->CheckErrorMark(mark, filePath); !status)
            return status;
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::Save()
    {
        return AtomicSaveLayer(impl->stage->GetRootLayer());
    }

    Status UsdSceneStage::DefinePrimAtPath(const std::string &primPath, const std::string &typeName, bool isOver)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
        TfErrorMark mark;
        UsdPrim     prim;
        if (isOver) {
            prim = impl->stage->OverridePrim(path);
            if (prim && !typeName.empty()) {
                prim.SetTypeName(TfToken(typeName));
            }
        } else {
            prim = impl->stage->DefinePrim(path, TfToken(typeName.empty() ? "Xform" : typeName));
        }
        if (!prim) {
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Could not author USD prim at path"} : diag;
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::EnsureScope(const std::string &scopePath)
    {
        const SdfPath path(scopePath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, scopePath, "Invalid USD scope path"};
        TfErrorMark mark;
        if (!impl->stage->GetPrimAtPath(path)) {
            impl->stage->DefinePrim(path, TfToken("Scope"));
        }
        return impl->CheckErrorMark(mark, scopePath);
    }

    Status UsdSceneStage::SetDefaultPrim(const std::string &primPath)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid default prim path"};
        impl->stage->GetRootLayer()->SetDefaultPrim(path.GetNameToken());
        return {};
    }

    Status UsdSceneStage::SetDisplayName(const std::string &primPath, const std::string &displayName)
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark mark;
        prim.CreateAttribute(TfToken(ATTR_DISPLAY_NAME), SdfValueTypeNames->String, true).Set(displayName);
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetPrimUuid(const std::string &primPath, const Uuid &uuid)
    {
        if (!uuid)
            return {Error::INVALID_INPUT, primPath, "Empty UUID"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark mark;
        prim.CreateAttribute(TfToken(ATTR_UUID), SdfValueTypeNames->String, true).Set(uuid.ToString());
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetPrimActive(const std::string &primPath, bool active)
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark mark;
        prim.SetActive(active);
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::AddReference(const std::string &primPath, const std::string &assetPath, const std::string &targetPrimPath)
    {
        if (assetPath.empty() && targetPrimPath.empty())
            return {Error::INVALID_INPUT, primPath, "Reference requires an asset path or target prim path"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark   mark;
        const SdfPath targetPath = targetPrimPath.empty() ? SdfPath() : SdfPath(targetPrimPath);
        if (!prim.GetReferences().AddReference(assetPath, targetPath)) {
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Failed to add USD reference"} : diag;
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetTransform(const std::string &primPath, const Transform &local)
    {
        if (!IsFiniteTransform(local))
            return {Error::INVALID_INPUT, primPath, "Transform contains non-finite or zero scale values"};
        if (const auto s = SetTranslate(primPath, local.translation); !s)
            return s;
        if (const auto s = SetOrient(primPath, local.rotation); !s)
            return s;
        return SetScale(primPath, local.scale);
    }

    Status UsdSceneStage::SetTranslate(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
            return {Error::INVALID_INPUT, primPath, "Translation contains non-finite values"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark mark;
        prim.CreateAttribute(TfToken("xformOp:translate"), SdfValueTypeNames->Double3, false).Set(GfVec3d(value.x, value.y, value.z));
        if (prim.GetSpecifier() != SdfSpecifierOver) {
            EnsureXformOpOrder(prim, "xformOp:translate");
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetOrient(const std::string &primPath, const Quaternion &value)
    {
        if (!std::isfinite(value.w) || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
            return {Error::INVALID_INPUT, primPath, "Orientation contains non-finite values"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        Quaternion q = value;
        q.Normalize();
        TfErrorMark mark;
        prim.CreateAttribute(TfToken("xformOp:orient"), SdfValueTypeNames->Quatf, false).Set(GfQuatf(q.w, GfVec3f(q.x, q.y, q.z)));
        if (prim.GetSpecifier() != SdfSpecifierOver) {
            EnsureXformOpOrder(prim, "xformOp:orient");
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetScale(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || value.x == 0.0F || value.y == 0.0F ||
            value.z == 0.0F)
            return {Error::INVALID_INPUT, primPath, "Scale contains non-finite or zero values"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark mark;
        prim.CreateAttribute(TfToken("xformOp:scale"), SdfValueTypeNames->Float3, false).Set(GfVec3f(value.x, value.y, value.z));
        if (prim.GetSpecifier() != SdfSpecifierOver) {
            EnsureXformOpOrder(prim, "xformOp:scale");
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetCamera(const std::string &primPath, const UsdCameraData &camera)
    {
        if (!std::isfinite(camera.fovY) || !std::isfinite(camera.aspect) || !std::isfinite(camera.nearPlane) ||
            !std::isfinite(camera.farPlane) || camera.fovY <= 0.0F || camera.fovY >= 180.0F || camera.aspect <= 0.0F ||
            camera.nearPlane <= 0.0F || camera.farPlane <= camera.nearPlane)
            return {Error::INVALID_INPUT, primPath, "Invalid camera parameters"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        TfErrorMark         mark;
        const UsdGeomCamera cam(prim);
        const float         vAper = DEFAULT_APERTURE_MM;
        const float         hAper = vAper * camera.aspect;
        const float         focal = vAper / (2.0F * std::tan(camera.fovY * 0.5F * DEG_TO_RAD));
        cam.CreateFocalLengthAttr().Set(focal);
        cam.CreateHorizontalApertureAttr().Set(hAper);
        cam.CreateVerticalApertureAttr().Set(vAper);
        cam.CreateClippingRangeAttr().Set(GfVec2f(camera.nearPlane, camera.farPlane));
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetDistantLight(const std::string &primPath, const UsdDistantLightData &light)
    {
        if (!std::isfinite(light.color.x) || !std::isfinite(light.color.y) || !std::isfinite(light.color.z) ||
            !std::isfinite(light.intensity) || light.intensity < 0.0F)
            return {Error::INVALID_INPUT, primPath, "Invalid distant light parameters"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        TfErrorMark              mark;
        const UsdLuxDistantLight dst(prim);
        dst.CreateColorAttr().Set(GfVec3f(light.color.x, light.color.y, light.color.z));
        dst.CreateIntensityAttr().Set(light.intensity);
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetSphereLight(const std::string &primPath, const UsdSphereLightData &light)
    {
        if (!std::isfinite(light.color.x) || !std::isfinite(light.color.y) || !std::isfinite(light.color.z) ||
            !std::isfinite(light.intensity) || light.intensity < 0.0F || !std::isfinite(light.radius) || light.radius < 0.0F)
            return {Error::INVALID_INPUT, primPath, "Invalid sphere light parameters"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        TfErrorMark             mark;
        const UsdLuxSphereLight dst(prim);
        dst.CreateColorAttr().Set(GfVec3f(light.color.x, light.color.y, light.color.z));
        dst.CreateIntensityAttr().Set(light.intensity);
        dst.CreateRadiusAttr().Set(light.radius);
        if (light.hasShaping) {
            const auto shaping = UsdLuxShapingAPI::Apply(prim);
            shaping.CreateShapingConeAngleAttr().Set(light.coneAngleDeg);
            shaping.CreateShapingConeSoftnessAttr().Set(light.coneSoftness);
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::WriteMesh(const std::string &primPath, const UsdMeshGeometryData &mesh)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD mesh prim path"};
        if (mesh.points.empty() || mesh.faceVertexCounts.empty() || mesh.faceVertexIndices.empty())
            return {Error::INVALID_INPUT, primPath, "USD mesh requires non-empty points and topology"};

        TfErrorMark mark;
        auto        geom = UsdGeomMesh::Define(impl->stage, path);
        if (!geom) {
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Could not define UsdGeomMesh"} : diag;
        }

        geom.CreateSubdivisionSchemeAttr().Set(UsdGeomTokens->none);

        VtVec3fArray points;
        points.reserve(mesh.points.size());
        GfVec3f autoMin(mesh.points[0].x, mesh.points[0].y, mesh.points[0].z);
        GfVec3f autoMax = autoMin;
        for (const auto &p : mesh.points) {
            const GfVec3f v(p.x, p.y, p.z);
            points.push_back(v);
            autoMin[0] = std::min(autoMin[0], v[0]);
            autoMin[1] = std::min(autoMin[1], v[1]);
            autoMin[2] = std::min(autoMin[2], v[2]);
            autoMax[0] = std::max(autoMax[0], v[0]);
            autoMax[1] = std::max(autoMax[1], v[1]);
            autoMax[2] = std::max(autoMax[2], v[2]);
        }
        geom.CreatePointsAttr().Set(points);

        VtIntArray counts(mesh.faceVertexCounts.begin(), mesh.faceVertexCounts.end());
        VtIntArray indices(mesh.faceVertexIndices.begin(), mesh.faceVertexIndices.end());
        geom.CreateFaceVertexCountsAttr().Set(counts);
        geom.CreateFaceVertexIndicesAttr().Set(indices);

        const VtVec3fArray extent = mesh.hasExtent
                                        ? VtVec3fArray{GfVec3f(mesh.extentMin.x, mesh.extentMin.y, mesh.extentMin.z),
                                                       GfVec3f(mesh.extentMax.x, mesh.extentMax.y, mesh.extentMax.z)}
                                        : VtVec3fArray{autoMin, autoMax};
        geom.CreateExtentAttr().Set(extent);

        if (!mesh.normals.empty()) {
            VtVec3fArray normals;
            normals.reserve(mesh.normals.size());
            for (const auto &n : mesh.normals) {
                normals.emplace_back(n.x, n.y, n.z);
            }
            geom.CreateNormalsAttr().Set(normals);
            const TfToken interp =
                mesh.normals.size() == mesh.faceVertexIndices.size() ? UsdGeomTokens->faceVarying : UsdGeomTokens->vertex;
            geom.SetNormalsInterpolation(interp);
        }

        if (!mesh.uvs.empty()) {
            VtVec2fArray uvs;
            uvs.reserve(mesh.uvs.size());
            for (const auto &uv : mesh.uvs) {
                uvs.emplace_back(uv.x, uv.y);
            }
            const TfToken interp = mesh.uvs.size() == mesh.faceVertexIndices.size() ? UsdGeomTokens->faceVarying : UsdGeomTokens->vertex;
            const auto    primvar = UsdGeomPrimvarsAPI(geom.GetPrim()).CreatePrimvar(TfToken("st"), SdfValueTypeNames->TexCoord2fArray, interp);
            primvar.Set(uvs);
        }

        if (!mesh.displayColors.empty()) {
            VtVec3fArray colors;
            colors.reserve(mesh.displayColors.size());
            for (const auto &c : mesh.displayColors) {
                colors.emplace_back(c.x, c.y, c.z);
            }
            const TfToken interp =
                mesh.displayColors.size() == mesh.faceVertexIndices.size() ? UsdGeomTokens->faceVarying : UsdGeomTokens->vertex;
            geom.CreateDisplayColorPrimvar(interp).Set(colors);
        }

        if (!mesh.defaultMaterialPath.empty()) {
            UsdShadeMaterialBindingAPI::Apply(geom.GetPrim());
            geom.GetPrim().CreateRelationship(TfToken("material:binding"), false).SetTargets({SdfPath(mesh.defaultMaterialPath)});
        }

        for (size_t i = 0; i < mesh.subsets.size(); ++i) {
            const auto       &sub       = mesh.subsets[i];
            const std::string cleanName = SanitizePrimName(sub.name.empty() ? ("subset_" + std::to_string(i)) : sub.name);
            VtIntArray        faces(sub.faceIndices.begin(), sub.faceIndices.end());
            const auto        subset =
                UsdGeomSubset::CreateGeomSubset(geom, TfToken(cleanName), UsdGeomTokens->face, faces, TfToken("materialBind"));
            if (subset && !sub.materialPath.empty()) {
                UsdShadeMaterialBindingAPI::Apply(subset.GetPrim());
                subset.GetPrim().CreateRelationship(TfToken("material:binding"), false).SetTargets({SdfPath(sub.materialPath)});
            }
        }

        if (!mesh.jointIndices.empty() && mesh.jointIndices.size() == mesh.jointWeights.size() && !mesh.points.empty()) {
            const int elementSize = static_cast<int>(mesh.jointIndices.size() / mesh.points.size());
            if (elementSize > 0) {
                const auto skelBinding = UsdSkelBindingAPI::Apply(geom.GetPrim());
                const auto idxPrimvar  = skelBinding.CreateJointIndicesPrimvar(false, elementSize);
                const auto wgtPrimvar  = skelBinding.CreateJointWeightsPrimvar(false, elementSize);
                idxPrimvar.Set(VtIntArray(mesh.jointIndices.begin(), mesh.jointIndices.end()));
                wgtPrimvar.Set(VtFloatArray(mesh.jointWeights.begin(), mesh.jointWeights.end()));
                if (!mesh.skeletonPath.empty()) {
                    skelBinding.CreateSkeletonRel().SetTargets({SdfPath(mesh.skeletonPath)});
                }
            }
        }

        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::WritePreviewMaterial(const std::string &materialPath, const UsdPreviewMaterialData &material)
    {
        const SdfPath matPath(materialPath);
        if (matPath.IsEmpty() || !matPath.IsPrimPath())
            return {Error::INVALID_INPUT, materialPath, "Invalid USD material path"};

        TfErrorMark mark;
        const auto  usdMat = UsdShadeMaterial::Define(impl->stage, matPath);
        if (!usdMat) {
            const auto diag = impl->CheckErrorMark(mark, materialPath);
            return diag ? Status{Error::COMPOSITION_FAILED, materialPath, "Could not define UsdShadeMaterial"} : diag;
        }

        auto surface = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken("PreviewSurface")));
        surface.CreateIdAttr(VtValue(TfToken("UsdPreviewSurface")));
        usdMat.CreateSurfaceOutput().ConnectToSource(surface.ConnectableAPI(), TfToken("surface"));

        surface.CreateInput(TfToken("diffuseColor"), SdfValueTypeNames->Color3f)
            .Set(GfVec3f(material.diffuseColor.x, material.diffuseColor.y, material.diffuseColor.z));
        surface.CreateInput(TfToken("opacity"), SdfValueTypeNames->Float).Set(material.opacity);
        surface.CreateInput(TfToken("roughness"), SdfValueTypeNames->Float).Set(material.roughness);
        surface.CreateInput(TfToken("metallic"), SdfValueTypeNames->Float).Set(material.metallic);
        if (material.emissiveColor.x != 0.0F || material.emissiveColor.y != 0.0F || material.emissiveColor.z != 0.0F) {
            surface.CreateInput(TfToken("emissiveColor"), SdfValueTypeNames->Color3f)
                .Set(GfVec3f(material.emissiveColor.x, material.emissiveColor.y, material.emissiveColor.z));
        }

        const bool anyTexture = !material.diffuseTexturePath.empty() || !material.normalTexturePath.empty() ||
                                !material.roughnessTexturePath.empty() || !material.metallicTexturePath.empty() ||
                                !material.emissiveTexturePath.empty();
        if (anyTexture) {
            auto stReader = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken("STReader")));
            stReader.CreateIdAttr(VtValue(TfToken("UsdPrimvarReader_float2")));
            stReader.CreateInput(TfToken("varname"), SdfValueTypeNames->Token).Set(TfToken("st"));
            const auto stOut = stReader.CreateOutput(TfToken("result"), SdfValueTypeNames->Float2);

            const auto bindTex = [&](const char *nodeName,
                                     const std::string &filePath,
                                     const char *surfaceInput,
                                     const SdfValueTypeName &inputType,
                                     const char *channelName,
                                     const SdfValueTypeName &outputType,
                                     const char *colorSpace) {
                if (filePath.empty())
                    return;
                auto tex = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken(nodeName)));
                tex.CreateIdAttr(VtValue(TfToken("UsdUVTexture")));
                tex.CreateInput(TfToken("file"), SdfValueTypeNames->Asset).Set(SdfAssetPath(filePath));
                tex.CreateInput(TfToken("sourceColorSpace"), SdfValueTypeNames->Token).Set(TfToken(colorSpace));
                tex.CreateInput(TfToken("st"), SdfValueTypeNames->Float2).ConnectToSource(stOut);
                const auto texOut = tex.CreateOutput(TfToken(channelName), outputType);
                surface.CreateInput(TfToken(surfaceInput), inputType).ConnectToSource(texOut);
            };

            bindTex("DiffuseTexture", material.diffuseTexturePath, "diffuseColor", SdfValueTypeNames->Color3f, "rgb",
                    SdfValueTypeNames->Float3, "sRGB");
            bindTex("NormalTexture", material.normalTexturePath, "normal", SdfValueTypeNames->Normal3f, "rgb",
                    SdfValueTypeNames->Float3, "raw");
            bindTex("RoughnessTexture", material.roughnessTexturePath, "roughness", SdfValueTypeNames->Float, "r",
                    SdfValueTypeNames->Float, "raw");
            bindTex("MetallicTexture", material.metallicTexturePath, "metallic", SdfValueTypeNames->Float, "r",
                    SdfValueTypeNames->Float, "raw");
            bindTex("EmissiveTexture", material.emissiveTexturePath, "emissiveColor", SdfValueTypeNames->Color3f, "rgb",
                    SdfValueTypeNames->Float3, "sRGB");
        }

        return impl->CheckErrorMark(mark, materialPath);
    }

    Status UsdSceneStage::BindMaterial(const std::string &primPath, const std::string &materialPath)
    {
        if (materialPath.empty())
            return {Error::INVALID_INPUT, primPath, "Material path is empty"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        const SdfPath matPath(materialPath);
        if (matPath.IsEmpty() || !matPath.IsPrimPath())
            return {Error::INVALID_INPUT, materialPath, "Invalid USD material path"};

        TfErrorMark mark;
        UsdShadeMaterialBindingAPI::Apply(prim);
        prim.CreateRelationship(TfToken("material:binding"), false).SetTargets({matPath});
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::WriteSkeleton(const std::string              &skeletonPath,
                                        const std::vector<std::string> &jointNames,
                                        const std::vector<Transform>   &bindTransforms,
                                        const std::vector<Transform>   &restTransforms)
    {
        const SdfPath path(skeletonPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, skeletonPath, "Invalid USD skeleton path"};
        if (jointNames.empty() || bindTransforms.size() != jointNames.size() || restTransforms.size() != jointNames.size())
            return {Error::INVALID_INPUT, skeletonPath, "Skeleton joint and transform array sizes must match and be non-empty"};

        TfErrorMark mark;
        const auto  skel = UsdSkelSkeleton::Define(impl->stage, path);
        if (!skel) {
            const auto diag = impl->CheckErrorMark(mark, skeletonPath);
            return diag ? Status{Error::COMPOSITION_FAILED, skeletonPath, "Could not define UsdSkelSkeleton"} : diag;
        }

        VtTokenArray joints;
        joints.reserve(jointNames.size());
        for (const auto &j : jointNames) {
            joints.emplace_back(j);
        }
        VtMatrix4dArray binds;
        binds.reserve(bindTransforms.size());
        for (const auto &t : bindTransforms) {
            binds.push_back(ComposeTransformMatrix(t));
        }
        VtMatrix4dArray rests;
        rests.reserve(restTransforms.size());
        for (const auto &t : restTransforms) {
            rests.push_back(ComposeTransformMatrix(t));
        }
        skel.CreateJointsAttr().Set(joints);
        skel.CreateBindTransformsAttr().Set(binds);
        skel.CreateRestTransformsAttr().Set(rests);
        return impl->CheckErrorMark(mark, skeletonPath);
    }

    Status UsdSceneStage::SetAttribute(const std::string &primPath, const std::string &attrName, const UsdValue &value)
    {
        if (attrName.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim path or attribute name"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        const VtValue vtVal = detail::ToVtValue(value);
        if (vtVal.IsEmpty())
            return {Error::UNSUPPORTED, primPath + "." + attrName, "Unsupported USD attribute value"};

        TfErrorMark   mark;
        const TfToken token(attrName);
        const auto    existing = prim.GetAttribute(token);
        const bool    custom   = !existing && attrName.rfind("sky:", 0) == 0;
        const auto    typeName = existing ? existing.GetTypeName() : detail::ValueTypeNameFor(value);
        const auto    attr     = prim.CreateAttribute(token, typeName, custom);
        if (!attr || !attr.Set(vtVal)) {
            const auto diag = impl->CheckErrorMark(mark, primPath + "." + attrName);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath + "." + attrName, "Could not set USD attribute"} : diag;
        }
        return impl->CheckErrorMark(mark, primPath + "." + attrName);
    }

    std::vector<UsdPrimInfo> UsdSceneStage::CollectPrims() const
    {
        std::vector<UsdPrimInfo> result;
        const UsdPrim            root = impl->stage->GetPrimAtPath(SdfPath(WORLD_ROOT_PATH));
        const UsdPrimRange       range = root ? UsdPrimRange(root) : impl->stage->Traverse();
        for (const auto &prim : range) {
            if (!prim || !prim.IsValid() || prim.IsPseudoRoot())
                continue;
            const SdfPath p = prim.GetPath();
            if (p == SdfPath(WORLD_ROOT_PATH) || IsInternalScopePath(p))
                continue;
            const std::string pathStr = p.GetString();
            if (pathStr.find("/_Materials") != std::string::npos || pathStr.find("/_Assets") != std::string::npos)
                continue;

            UsdPrimInfo info;
            info.path       = pathStr;
            const SdfPath par = p.GetParentPath();
            info.parentPath = (par.IsEmpty() || par == SdfPath::AbsoluteRootPath() || par == SdfPath(WORLD_ROOT_PATH))
                                  ? std::string{}
                                  : par.GetString();
            info.name       = prim.GetName().GetString();
            info.typeName   = prim.GetTypeName().GetString();

            std::string display;
            if (const auto dispAttr = prim.GetAttribute(TfToken(ATTR_DISPLAY_NAME)); dispAttr && dispAttr.Get(&display) && !display.empty()) {
                info.name = display;
            }
            std::string uuidText;
            if (const auto uuidAttr = prim.GetAttribute(TfToken(ATTR_UUID)); uuidAttr && uuidAttr.Get(&uuidText)) {
                info.uuid = Uuid::CreateFromString(uuidText);
            }
            if (!info.uuid) {
                info.uuid = DeriveDeterministicPrimUuid(info.path);
            }

            if (const UsdGeomXformable xformable(prim); xformable) {
                GfMatrix4d mat(1.0);
                bool       resets = false;
                if (xformable.GetLocalTransformation(&mat, &resets)) {
                    info.local = DecomposeMatrix(mat);
                }
            }

            if (prim.IsA<UsdGeomCamera>()) {
                info.hasCamera = true;
                const UsdGeomCamera cam(prim);
                float               focal = 0.0F;
                float               hAper = 0.0F;
                float               vAper = DEFAULT_APERTURE_MM;
                GfVec2f             clip(0.1F, 1000.0F);
                cam.GetFocalLengthAttr().Get(&focal);
                cam.GetHorizontalApertureAttr().Get(&hAper);
                cam.GetVerticalApertureAttr().Get(&vAper);
                cam.GetClippingRangeAttr().Get(&clip);
                if (focal > 0.0F && vAper > 0.0F) {
                    info.camera.fovY = 2.0F * std::atan(vAper / (2.0F * focal)) * RAD_TO_DEG;
                }
                if (hAper > 0.0F && vAper > 0.0F) {
                    info.camera.aspect = hAper / vAper;
                }
                info.camera.nearPlane = clip[0];
                info.camera.farPlane  = clip[1];
            } else if (prim.IsA<UsdLuxDistantLight>()) {
                info.hasDistantLight = true;
                const UsdLuxDistantLight light(prim);
                GfVec3f                  c(1.0F, 1.0F, 1.0F);
                float                    intensity = 1.0F;
                light.GetColorAttr().Get(&c);
                light.GetIntensityAttr().Get(&intensity);
                info.distantLight.color     = Vector3(c[0], c[1], c[2]);
                info.distantLight.intensity = intensity;
            } else if (prim.IsA<UsdLuxSphereLight>()) {
                info.hasSphereLight = true;
                const UsdLuxSphereLight light(prim);
                GfVec3f                 c(1.0F, 1.0F, 1.0F);
                float                   intensity = 1.0F;
                float                   radius    = 0.1F;
                light.GetColorAttr().Get(&c);
                light.GetIntensityAttr().Get(&intensity);
                light.GetRadiusAttr().Get(&radius);
                info.sphereLight.color     = Vector3(c[0], c[1], c[2]);
                info.sphereLight.intensity = intensity;
                info.sphereLight.radius    = radius;
                if (prim.HasAPI<UsdLuxShapingAPI>()) {
                    info.sphereLight.hasShaping = true;
                    const UsdLuxShapingAPI shaping(prim);
                    shaping.GetShapingConeAngleAttr().Get(&info.sphereLight.coneAngleDeg);
                    shaping.GetShapingConeSoftnessAttr().Get(&info.sphereLight.coneSoftness);
                }
            }

            result.push_back(std::move(info));
        }
        return result;
    }

} // namespace sky::usd
