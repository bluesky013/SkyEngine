#include <usd/UsdSceneStage.h>

#include "UsdValueCodec.h"

#include <core/hash/Sha256.h>
#include <core/file/FileSystem.h>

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
#include <pxr/base/tf/notice.h>
#include <pxr/base/tf/weakBase.h>
#include <pxr/base/vt/array.h>
#include <pxr/base/vt/dictionary.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/attributeSpec.h>
#include <pxr/usd/sdf/changeBlock.h>
#include <pxr/usd/sdf/copyUtils.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/namespaceEdit.h>
#include <pxr/usd/sdf/primSpec.h>
#include <pxr/usd/sdf/reference.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/editContext.h>
#include <pxr/usd/usd/notice.h>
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

        std::string NormalizePathKey(const std::string &path)
        {
            std::error_code ec;
            const auto      canonical = fs::weakly_canonical(path, ec);
            return ec ? fs::path(path).lexically_normal().generic_string() : canonical.generic_string();
        }

        std::string LayerDisplayPath(const SdfLayerHandle &layer)
        {
            if (!layer)
                return {};
            return layer->GetRealPath().empty() ? layer->GetIdentifier() : layer->GetRealPath();
        }

        bool IsInternalScopePath(const SdfPath &path)
        {
            const std::string text = path.GetString();
            return text.rfind("/__", 0) == 0;
        }

        std::string UniqueChildName(const UsdStageRefPtr &stage, const SdfPath &parent, const std::string &desired)
        {
            const std::string base = UsdSceneStage::SanitizePrimName(desired);
            if (!stage->GetPrimAtPath(parent.AppendChild(TfToken(base)))) {
                return base;
            }
            for (uint32_t suffix = 1; suffix < 100000; ++suffix) {
                const std::string candidate = base + "_" + std::to_string(suffix);
                if (!stage->GetPrimAtPath(parent.AppendChild(TfToken(candidate)))) {
                    return candidate;
                }
            }
            return base + "_" + Uuid::Create().ToString().substr(0, 8);
        }

        Transform DecomposeMatrix(const GfMatrix4d &matrix)
        {
            Transform         out;
            const GfTransform decomposed(matrix);
            const auto       &pos = decomposed.GetTranslation();
            const auto       &scl = decomposed.GetScale();
            const auto        rot = decomposed.GetRotation().GetQuat();
            const auto       &img = rot.GetImaginary();
            out.translation       = {static_cast<float>(pos[0]), static_cast<float>(pos[1]), static_cast<float>(pos[2])};
            out.scale             = {static_cast<float>(scl[0]), static_cast<float>(scl[1]), static_cast<float>(scl[2])};
            out.rotation          = Quaternion(static_cast<float>(rot.GetReal()), static_cast<float>(img[0]), static_cast<float>(img[1]),
                                               static_cast<float>(img[2]));
            return out;
        }

        void ReadTransformFromPrim(const UsdPrim &prim, UsdTransformData &out)
        {
            out = {};
            const UsdGeomXformable xform(prim);
            if (!xform) {
                return;
            }
            VtTokenArray order;
            xform.GetXformOpOrderAttr().Get(&order);
            bool canonicalTrs = !order.empty();
            int  lastRank     = -1;
            for (const auto &tok : order) {
                const std::string name = tok.GetString();
                int               rank = -1;
                if (name == "xformOp:translate") {
                    out.hasTranslate = true;
                    rank             = 0;
                } else if (name == "xformOp:orient") {
                    out.hasOrient = true;
                    rank          = 1;
                } else if (name == "xformOp:scale") {
                    out.hasScale = true;
                    rank         = 2;
                }
                if (rank <= lastRank) {
                    canonicalTrs = false;
                } else {
                    lastRank = rank;
                }
            }

            GfMatrix4d matrix(1.0);
            bool       reset = false;
            if (!xform.GetLocalTransformation(&matrix, &reset)) {
                return;
            }
            out.local = DecomposeMatrix(matrix);

            // Preserve exact authored TRS values only when xformOpOrder is strictly the canonical translate->orient->scale stack.
            if (!canonicalTrs) {
                return;
            }
            if (out.hasTranslate) {
                GfVec3d tVal(0.0);
                if (const auto attr = prim.GetAttribute(TfToken("xformOp:translate")); attr && attr.Get(&tVal)) {
                    out.local.translation = {static_cast<float>(tVal[0]), static_cast<float>(tVal[1]), static_cast<float>(tVal[2])};
                }
            }
            if (out.hasOrient) {
                GfQuatd qVal(1.0);
                GfQuatf qfVal(1.0F);
                if (const auto attr = prim.GetAttribute(TfToken("xformOp:orient")); attr) {
                    if (attr.Get(&qVal)) {
                        const auto &axis   = qVal.GetImaginary();
                        out.local.rotation = Quaternion(static_cast<float>(qVal.GetReal()), static_cast<float>(axis[0]),
                                                        static_cast<float>(axis[1]), static_cast<float>(axis[2]));
                    } else if (attr.Get(&qfVal)) {
                        const auto &axis   = qfVal.GetImaginary();
                        out.local.rotation = Quaternion(qfVal.GetReal(), axis[0], axis[1], axis[2]);
                    }
                }
            }
            if (out.hasScale) {
                GfVec3f sVal(1.0F);
                if (const auto attr = prim.GetAttribute(TfToken("xformOp:scale")); attr && attr.Get(&sVal)) {
                    out.local.scale = {sVal[0], sVal[1], sVal[2]};
                }
            }
        }

        void ReadPrimInfoInternal(const UsdPrim &prim, UsdPrimInfo &out)
        {
            out          = {};
            out.path     = prim.GetPath().GetString();
            const auto p = prim.GetParent();
            if (p && p.GetPath() != SdfPath::AbsoluteRootPath() && p.GetPath().GetString() != UsdSceneStage::WORLD_ROOT_PATH) {
                out.parentPath = p.GetPath().GetString();
            }
            out.typeName = prim.GetTypeName().GetString();
            out.name     = prim.GetName().GetString();
            if (const auto nameAttr = prim.GetAttribute(TfToken(ATTR_DISPLAY_NAME)); nameAttr) {
                std::string display;
                if (nameAttr.Get(&display) && !display.empty())
                    out.name = std::move(display);
            }
            if (const auto uuidAttr = prim.GetAttribute(TfToken(ATTR_UUID)); uuidAttr) {
                std::string uuidText;
                if (uuidAttr.Get(&uuidText)) {
                    out.uuid = Uuid::CreateFromString(uuidText);
                }
            }
            if (!out.uuid) {
                out.uuid = DeriveDeterministicPrimUuid(out.path);
            }
            UsdTransformData transformData;
            ReadTransformFromPrim(prim, transformData);
            out.local = transformData.local;

            if (const UsdGeomCamera cam(prim); cam) {
                out.hasCamera   = true;
                float   focal   = 20.7846F;
                float   hAper   = DEFAULT_APERTURE_MM * (16.0F / 9.0F);
                float   vAper   = DEFAULT_APERTURE_MM;
                GfVec2f clip(0.1F, 1000.0F);
                cam.GetFocalLengthAttr().Get(&focal);
                cam.GetHorizontalApertureAttr().Get(&hAper);
                cam.GetVerticalApertureAttr().Get(&vAper);
                cam.GetClippingRangeAttr().Get(&clip);
                if (focal > 0.0F && vAper > 0.0F) {
                    out.camera.fovY = 2.0F * std::atan(vAper / (2.0F * focal)) * RAD_TO_DEG;
                }
                if (vAper > 0.0F && hAper > 0.0F) {
                    out.camera.aspect = hAper / vAper;
                }
                out.camera.nearPlane = clip[0];
                out.camera.farPlane  = clip[1];
            }

            if (const UsdLuxDistantLight light(prim); light) {
                out.hasDistantLight = true;
                GfVec3f color(1.0F, 1.0F, 1.0F);
                float   intensity = 1.0F;
                light.GetColorAttr().Get(&color);
                light.GetIntensityAttr().Get(&intensity);
                out.distantLight.color     = {color[0], color[1], color[2]};
                out.distantLight.intensity = intensity;
            }

            if (const UsdLuxSphereLight light(prim); light) {
                out.hasSphereLight = true;
                GfVec3f color(1.0F, 1.0F, 1.0F);
                float   intensity = 1.0F;
                float   radius    = 0.1F;
                light.GetColorAttr().Get(&color);
                light.GetIntensityAttr().Get(&intensity);
                light.GetRadiusAttr().Get(&radius);
                out.sphereLight.color     = {color[0], color[1], color[2]};
                out.sphereLight.intensity = intensity;
                out.sphereLight.radius    = radius;

                if (const UsdLuxShapingAPI shaping(prim); shaping) {
                    const auto coneAttr = shaping.GetShapingConeAngleAttr();
                    if (coneAttr && coneAttr.HasAuthoredValue()) {
                        float coneAngle = 45.0F;
                        float softness  = 0.0F;
                        coneAttr.Get(&coneAngle);
                        shaping.GetShapingConeSoftnessAttr().Get(&softness);
                        out.sphereLight.hasShaping   = true;
                        out.sphereLight.coneAngleDeg = coneAngle;
                        out.sphereLight.coneSoftness = softness;
                    }
                }
            }

            SdfReferenceListOp refsOp;
            if (prim.GetMetadata(SdfFieldKeys->References, &refsOp)) {
                SdfReferenceVector refs;
                refsOp.ApplyOperations(&refs);
                for (const auto &ref : refs) {
                    if (!ref.GetAssetPath().empty() || !ref.GetPrimPath().IsEmpty()) {
                        out.references.push_back({ref.GetAssetPath(), ref.GetPrimPath().GetString()});
                    }
                }
            }
        }

        void EnsureOrderHasOp(const UsdPrim &prim, const TfToken &opToken)
        {
            const UsdGeomXformable xform(prim);
            if (!xform)
                return;
            VtTokenArray order;
            xform.GetXformOpOrderAttr().Get(&order);
            if (std::find(order.begin(), order.end(), opToken) != order.end())
                return;

            VtTokenArray canonical;
            const auto   want = [&](const TfToken &tok) {
                return tok == opToken || std::find(order.begin(), order.end(), tok) != order.end();
            };
            const TfToken t("xformOp:translate");
            const TfToken r("xformOp:orient");
            const TfToken s("xformOp:scale");
            if (want(t))
                canonical.push_back(t);
            if (want(r))
                canonical.push_back(r);
            if (want(s))
                canonical.push_back(s);
            for (const auto &tok : order) {
                if (tok != t && tok != r && tok != s)
                    canonical.push_back(tok);
            }
            xform.CreateXformOpOrderAttr().Set(canonical);
        }

        void PruneEmptyOverAncestors(const SdfLayerHandle &layer, SdfPath path)
        {
            if (!layer)
                return;
            while (!path.IsEmpty() && path != SdfPath::AbsoluteRootPath()) {
                const auto spec = layer->GetPrimAtPath(path);
                if (!spec || spec->GetSpecifier() != SdfSpecifierOver)
                    break;
                if (!spec->GetNameChildren().empty() || !spec->GetProperties().empty() || spec->HasActive() ||
                    !spec->GetTypeName().IsEmpty() || spec->HasVariantSetNames()) {
                    break;
                }
                const SdfPath parentPath = path.GetParentPath();
                const auto    parentSpec = layer->GetPrimAtPath(parentPath);
                if (!parentSpec)
                    break;
                parentSpec->RemoveNameChild(spec);
                path = parentPath;
            }
        }

        void StampSubLayerMetadata(const SdfLayerHandle &layer)
        {
            if (!layer)
                return;
            VtDictionary custom = layer->GetCustomLayerData();
            custom[LAYER_ROLE_KEY] = VtValue(std::string(LAYER_ROLE_SUBLAYER));
            layer->SetCustomLayerData(custom);
        }

        bool NormalizeRelativeSubLayerPath(const std::string &rawPath, std::string &outNormalized)
        {
            if (rawPath.empty() || rawPath.find('\0') != std::string::npos)
                return false;
            std::string slashes = rawPath;
            std::replace(slashes.begin(), slashes.end(), '\\', '/');
            const fs::path parsed(slashes);
            if (parsed.is_absolute() || parsed.has_root_name() || parsed.has_root_directory())
                return false;
            const fs::path norm = parsed.lexically_normal();
            if (norm.empty() || norm == ".")
                return false;
            for (const auto &part : norm) {
                if (part == "..")
                    return false;
            }
            outNormalized = norm.generic_string();
            return true;
        }

        Status AtomicSaveLayer(const SdfLayerHandle &layer, bool &suppressNotices)
        {
            if (!layer || layer->IsAnonymous())
                return {Error::INVALID_INPUT, {}, "Cannot save anonymous USD layer"};
            const std::string realPath = layer->GetRealPath();
            if (realPath.empty())
                return {Error::IO_ERROR, layer->GetIdentifier(), "USD layer has no file path"};

            std::string serialized;
            if (!layer->ExportToString(&serialized))
                return {Error::IO_ERROR, realPath, "Failed to serialize USD layer"};

            const fs::path target(realPath);
            const fs::path parentDir = target.parent_path().empty() ? fs::current_path() : target.parent_path();
            std::error_code ec;
            fs::create_directories(parentDir, ec);
            if (ec)
                return {Error::IO_ERROR, realPath, ec.message()};

            const NativeFileSystem parentFs(FilePath(parentDir.string()));
            const FilePath         fileName(target.filename().string());
            const FilePath         tempName(target.filename().string() + ".sky-tmp-" + Uuid::Create().ToString());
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

            // Reload clears SdfLayer dirty bit and synchronizes in-memory layer with disk without emitting redundant notices.
            suppressNotices   = true;
            const bool synced = layer->Reload(true);
            suppressNotices   = false;
            if (!synced)
                return {Error::IO_ERROR, realPath, "Saved USD layer could not be synchronized"};
            return {};
        }

        bool CopyComposedSubtree(const UsdStageRefPtr &stage,
                                 const UsdPrim        &srcRoot,
                                 const SdfPath        &dstRootPath,
                                 const Uuid           &rootUuid)
        {
            struct WorkItem {
                UsdPrim src;
                SdfPath dst;
                Uuid    uuid;
            };
            std::vector<WorkItem> stack;
            stack.push_back({srcRoot, dstRootPath, rootUuid});
            while (!stack.empty()) {
                const WorkItem item = std::move(stack.back());
                stack.pop_back();
                const auto dstPrim = stage->DefinePrim(item.dst, item.src.GetTypeName());
                if (!dstPrim)
                    return false;
                for (const auto &attr : item.src.GetAuthoredAttributes()) {
                    const TfToken name = attr.GetName();
                    if (name == TfToken(ATTR_UUID))
                        continue;
                    VtValue val;
                    if (!attr.Get(&val))
                        continue;
                    if (const auto dstAttr = dstPrim.CreateAttribute(name, attr.GetTypeName(), attr.IsCustom()))
                        dstAttr.Set(val);
                }
                const Uuid id = item.uuid ? item.uuid : Uuid::Create();
                dstPrim.CreateAttribute(TfToken(ATTR_UUID), SdfValueTypeNames->String, true).Set(id.ToString());

                std::vector<WorkItem> children;
                for (const auto &child : item.src.GetChildren()) {
                    if (!child.IsActive() || !child.IsDefined())
                        continue;
                    children.push_back({child, item.dst.AppendChild(child.GetName()), {}});
                }
                for (auto it = children.rbegin(); it != children.rend(); ++it)
                    stack.push_back(std::move(*it));
            }
            return true;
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

        GfMatrix4d ComposeTransformMatrix(const Transform &t)
        {
            GfTransform gf;
            gf.SetTranslation(GfVec3d(t.translation.x, t.translation.y, t.translation.z));
            gf.SetRotation(GfRotation(GfQuatd(t.rotation.w, t.rotation.x, t.rotation.y, t.rotation.z)));
            gf.SetScale(GfVec3d(t.scale.x, t.scale.y, t.scale.z));
            return gf.GetMatrix();
        }

        // Creates or truncates a file-backed USD stage even if the SdfLayer registry already caches that path.
        Status CreateFreshStageFile(const std::string &filePath, UsdStageRefPtr &outStage)
        {
            if (filePath.empty())
                return {Error::INVALID_INPUT, {}, "USD file path is empty"};
            std::error_code ec;
            const fs::path  path(filePath);
            if (!path.parent_path().empty()) {
                fs::create_directories(path.parent_path(), ec);
                if (ec)
                    return {Error::IO_ERROR, filePath, ec.message()};
            }

            TfErrorMark mark;
            if (const auto existing = SdfLayer::Find(filePath)) {
                existing->Clear();
                outStage = UsdStage::Open(existing);
            } else {
                if (fs::exists(path, ec)) {
                    fs::remove(path, ec);
                    if (ec)
                        return {Error::IO_ERROR, filePath, ec.message()};
                }
                outStage = UsdStage::CreateNew(filePath);
            }
            if (!outStage || !mark.IsClean()) {
                mark.Clear();
                return {Error::IO_ERROR, filePath, "Could not create USD stage"};
            }
            UsdGeomSetStageUpAxis(outStage, UsdGeomTokens->y);
            UsdGeomSetStageMetersPerUnit(outStage, 1.0);
            return {};
        }
    } // namespace

    Uuid DeriveDeterministicPrimUuid(std::string_view primPath)
    {
        std::string material = "sky:usd:prim:";
        material.append(primPath);
        const auto digest = Sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(material.data()), material.size()));
        Uuid       out;
        std::memcpy(out.data, digest.data(), sizeof(out.data));
        out.data[6] = static_cast<uint8_t>((out.data[6] & 0x0FU) | 0x50U);
        out.data[8] = static_cast<uint8_t>((out.data[8] & 0x3FU) | 0x80U);
        return out;
    }

    struct UsdSceneStage::Impl final : public TfWeakBase {
        UsdStageRefPtr stage;
        SdfLayerHandle editLayer;
        ChangeCallback changeCallback;
        TfNotice::Key  noticeKey;
        bool           suppressNotices = false;

        ~Impl()
        {
            if (noticeKey.IsValid()) {
                TfNotice::Revoke(noticeKey);
            }
        }

        void AttachNotices()
        {
            if (stage) {
                noticeKey = TfNotice::Register(TfCreateWeakPtr(this), &Impl::OnObjectsChanged, UsdStageWeakPtr(stage));
            }
        }

        void OnObjectsChanged(const UsdNotice::ObjectsChanged &notice)
        {
            if (suppressNotices || !changeCallback)
                return;
            UsdChangeNotice event;
            for (const auto &p : notice.GetResyncedPaths()) {
                event.resyncedPaths.push_back(p.GetString());
            }
            for (const auto &p : notice.GetChangedInfoOnlyPaths()) {
                event.changedPropertyPaths.push_back(p.GetString());
            }
            if (!event.resyncedPaths.empty() || !event.changedPropertyPaths.empty()) {
                changeCallback(event);
            }
        }

        SdfLayerHandle ResolveLayer(const std::string &layerPath) const
        {
            if (!stage || layerPath.empty())
                return {};
            const auto root = stage->GetRootLayer();
            if (layerPath == root->GetIdentifier() || layerPath == root->GetRealPath() ||
                (!root->GetRealPath().empty() && NormalizePathKey(layerPath) == NormalizePathKey(root->GetRealPath()))) {
                return root;
            }
            const fs::path baseDir = fs::path(root->GetRealPath()).parent_path();
            const auto     target  = fs::path(layerPath).is_absolute() ? fs::path(layerPath) : (baseDir / layerPath);
            const auto     key     = NormalizePathKey(target.string());
            for (const auto &layer : stage->GetLayerStack(false)) {
                if (!layer)
                    continue;
                if (layer->GetIdentifier() == layerPath || layer->GetRealPath() == layerPath ||
                    (!layer->GetRealPath().empty() && NormalizePathKey(layer->GetRealPath()) == key)) {
                    return layer;
                }
            }
            return {};
        }

        SdfLayerHandle SelectDefaultEditLayer() const
        {
            const auto root = stage->GetRootLayer();
            const auto subs = root->GetSubLayerPaths();
            // Assembly roots carry sublayers and no root-authored prims; target strongest sublayer to prevent root LIVRPS shadowing.
            if (!subs.empty() && root->GetPseudoRoot()->GetNameChildren().empty()) {
                if (const auto strongest = ResolveLayer(subs[0])) {
                    return strongest;
                }
            }
            return root;
        }

        bool IsLayerInStack(const SdfLayerHandle &candidate) const
        {
            if (!stage || !candidate)
                return false;
            for (const auto &layer : stage->GetLayerStack(false)) {
                if (layer == candidate)
                    return true;
            }
            return false;
        }

        Status CheckErrorMark(TfErrorMark &mark, const std::string &path, Error code = Error::COMPOSITION_FAILED) const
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
            return {code, path, message.empty() ? "OpenUSD operation failed" : message};
        }
    };

    UsdSceneStage::UsdSceneStage(std::unique_ptr<Impl> value) : impl(std::move(value))
    {
    }

    UsdSceneStage::~UsdSceneStage() = default;

    std::string UsdSceneStage::SanitizePrimName(const std::string &name)
    {
        std::string result;
        result.reserve(name.size() + 1);
        for (const unsigned char c : name) {
            result.push_back((std::isalnum(c) || c == '_') ? static_cast<char>(c) : '_');
        }
        if (result.empty() || std::isdigit(static_cast<unsigned char>(result.front()))) {
            result.insert(result.begin(), '_');
        }
        return result;
    }

    bool UsdSceneStage::IsSubLayerHeader(std::string_view headerText)
    {
        // Only inspect the USD layer metadata block before any prim declarations.
        const auto openParen = headerText.find('(');
        if (openParen == std::string_view::npos)
            return false;
        size_t     depth      = 0;
        bool       inQuote    = false;
        bool       escaped    = false;
        size_t     closeParen = std::string_view::npos;
        for (size_t i = openParen; i < headerText.size(); ++i) {
            const char c = headerText[i];
            if (inQuote) {
                if (escaped) {
                    escaped = false;
                } else if (c == '\\') {
                    escaped = true;
                } else if (c == '"') {
                    inQuote = false;
                }
                continue;
            }
            if (c == '"') {
                inQuote = true;
            } else if (c == '(') {
                ++depth;
            } else if (c == ')') {
                if (--depth == 0) {
                    closeParen = i;
                    break;
                }
            }
        }
        const std::string_view metaBlock =
            closeParen != std::string_view::npos ? headerText.substr(openParen, closeParen - openParen + 1) : headerText.substr(openParen);
        const auto customPos = metaBlock.find("customLayerData");
        if (customPos == std::string_view::npos)
            return false;
        const auto keyPos = metaBlock.find(LAYER_ROLE_KEY, customPos);
        if (keyPos == std::string_view::npos)
            return false;
        const auto valPos = metaBlock.find("\"sublayer\"", keyPos);
        return valPos != std::string_view::npos && (valPos - keyPos) < 48;
    }

    Status UsdSceneStage::Create(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out, bool createBaseLayer)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        if (filePath.empty())
            return {Error::INVALID_INPUT, {}, "USD file path is empty"};

        std::error_code ec;
        const fs::path  path(filePath);
        if (!path.parent_path().empty()) {
            fs::create_directories(path.parent_path(), ec);
            if (ec)
                return {Error::IO_ERROR, filePath, ec.message()};
        }

        TfErrorMark mark;
        const auto  stage = UsdStage::CreateNew(filePath);
        if (!stage || !mark.IsClean()) {
            mark.Clear();
            return {Error::IO_ERROR, filePath, "Could not create USD stage"};
        }
        UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
        UsdGeomSetStageMetersPerUnit(stage, 1.0);

        auto state       = std::make_unique<Impl>();
        state->stage     = stage;
        state->editLayer = stage->GetRootLayer();

        if (createBaseLayer) {
            const std::string stem        = SanitizePrimName(path.stem().string());
            const std::string baseRelPath = "layers/" + stem + "/base.usda";
            const fs::path    baseFull    = path.parent_path() / baseRelPath;
            fs::create_directories(baseFull.parent_path(), ec);
            if (ec)
                return {Error::IO_ERROR, baseFull.string(), ec.message()};

            const auto baseLayer = SdfLayer::CreateNew(baseFull.string());
            if (!baseLayer) {
                mark.Clear();
                fs::remove(path, ec);
                return {Error::IO_ERROR, baseFull.string(), "Could not create base sublayer"};
            }
            StampSubLayerMetadata(baseLayer);
            stage->GetRootLayer()->InsertSubLayerPath(baseRelPath, 0);
            state->editLayer = baseLayer;

            UsdEditContext editContext(stage, baseLayer);
            const auto     worldPrim = UsdGeomXform::Define(stage, SdfPath(WORLD_ROOT_PATH));
            if (worldPrim) {
                UsdEditContext rootContext(stage, stage->GetRootLayer());
                stage->SetDefaultPrim(worldPrim.GetPrim());
            }
            if (const auto s = AtomicSaveLayer(baseLayer, state->suppressNotices); !s)
                return s;
            if (const auto s = AtomicSaveLayer(stage->GetRootLayer(), state->suppressNotices); !s)
                return s;
        } else {
            const auto worldPrim = UsdGeomXform::Define(stage, SdfPath(WORLD_ROOT_PATH));
            if (worldPrim)
                stage->SetDefaultPrim(worldPrim.GetPrim());
            if (const auto s = AtomicSaveLayer(stage->GetRootLayer(), state->suppressNotices); !s)
                return s;
        }

        state->AttachNotices();
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::CreateAssemblyRoot(const std::string              &filePath,
                                             const std::string              &defaultPrimPath,
                                             const std::vector<std::string> &subLayerRelPaths,
                                             std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        UsdStageRefPtr stage;
        if (const auto s = CreateFreshStageFile(filePath, stage); !s)
            return s;

        auto state       = std::make_unique<Impl>();
        state->stage     = stage;
        state->editLayer = stage->GetRootLayer();

        const auto root = stage->GetRootLayer();
        for (const auto &relPath : subLayerRelPaths) {
            if (!relPath.empty()) {
                root->InsertSubLayerPath(relPath, -1);
            }
        }
        if (!defaultPrimPath.empty()) {
            const SdfPath dp(defaultPrimPath);
            if (!dp.IsEmpty()) {
                root->SetDefaultPrim(dp.GetNameToken());
            }
        }
        if (const auto s = AtomicSaveLayer(root, state->suppressNotices); !s)
            return s;
        state->AttachNotices();
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::CreateSubLayerFile(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        UsdStageRefPtr stage;
        if (const auto s = CreateFreshStageFile(filePath, stage); !s)
            return s;

        auto state       = std::make_unique<Impl>();
        state->stage     = stage;
        state->editLayer = stage->GetRootLayer();
        StampSubLayerMetadata(stage->GetRootLayer());
        if (const auto s = AtomicSaveLayer(stage->GetRootLayer(), state->suppressNotices); !s)
            return s;
        state->AttachNotices();
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::Open(const std::string &filePath, std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        if (filePath.empty())
            return {Error::INVALID_INPUT, {}, "USD file path is empty"};
        std::error_code ec;
        if (!fs::is_regular_file(filePath, ec) || ec)
            return {Error::NOT_FOUND, filePath, "USD file does not exist"};

        TfErrorMark mark;
        if (const auto existing = SdfLayer::Find(filePath); existing && !existing->IsDirty()) {
            existing->Reload();
        }
        const auto stage = UsdStage::Open(filePath, UsdStage::LoadAll);
        if (!stage) {
            mark.Clear();
            return {Error::COMPOSITION_FAILED, filePath, "Could not open USD stage"};
        }
        // Refresh any cached non-dirty sublayers so external disk edits are observed on reopen.
        for (const auto &layer : stage->GetLayerStack(false)) {
            if (layer && !layer->IsAnonymous() && !layer->IsDirty()) {
                layer->Reload();
            }
        }
        if (!mark.IsClean()) {
            std::string message;
            for (const auto &err : mark) {
                if (!message.empty())
                    message += "; ";
                message += err.GetCommentary();
            }
            mark.Clear();
            return {Error::COMPOSITION_FAILED, filePath, message};
        }

        auto state       = std::make_unique<Impl>();
        state->stage     = stage;
        state->editLayer = state->SelectDefaultEditLayer();
        state->AttachNotices();
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::CreateInMemory(const std::string &identifier, std::unique_ptr<UsdSceneStage> &out)
    {
        if (const auto ready = CheckSdkReady(); !ready)
            return ready;
        TfErrorMark mark;
        const auto  stage = UsdStage::CreateInMemory(identifier.empty() ? "memory.usda" : identifier);
        if (!stage || !mark.IsClean()) {
            mark.Clear();
            return {Error::COMPOSITION_FAILED, identifier, "Could not create in-memory USD stage"};
        }
        UsdGeomSetStageUpAxis(stage, UsdGeomTokens->y);
        UsdGeomSetStageMetersPerUnit(stage, 1.0);
        const auto worldPrim = UsdGeomXform::Define(stage, SdfPath(WORLD_ROOT_PATH));
        if (worldPrim)
            stage->SetDefaultPrim(worldPrim.GetPrim());

        auto state       = std::make_unique<Impl>();
        state->stage     = stage;
        state->editLayer = stage->GetRootLayer();
        state->AttachNotices();
        out = std::unique_ptr<UsdSceneStage>(new UsdSceneStage(std::move(state)));
        return {};
    }

    Status UsdSceneStage::Save()
    {
        TfErrorMark mark;
        for (const auto &layer : impl->stage->GetLayerStack(false)) {
            if (layer && !layer->IsAnonymous() && layer->IsDirty()) {
                if (const auto s = AtomicSaveLayer(layer, impl->suppressNotices); !s) {
                    return s;
                }
            }
        }
        return impl->CheckErrorMark(mark, GetRootLayerPath(), Error::IO_ERROR);
    }

    Status UsdSceneStage::SaveEditLayer()
    {
        const auto layer = impl->editLayer ? impl->editLayer : impl->stage->GetRootLayer();
        if (!layer || layer->IsAnonymous())
            return {Error::UNSUPPORTED, {}, "Active edit layer is anonymous"};
        if (!layer->IsDirty())
            return {};
        return AtomicSaveLayer(layer, impl->suppressNotices);
    }

    Status UsdSceneStage::SaveLayer(const std::string &layerPath)
    {
        const auto layer = impl->ResolveLayer(layerPath);
        if (!layer || layer->IsAnonymous())
            return {Error::NOT_FOUND, layerPath, "USD layer not found in local layer stack"};
        return AtomicSaveLayer(layer, impl->suppressNotices);
    }

    Status UsdSceneStage::ExportToString(std::string &out) const
    {
        if (!impl->stage || !impl->stage->GetRootLayer()->ExportToString(&out))
            return {Error::IO_ERROR, GetRootLayerPath(), "Failed to export USD layer text"};
        return {};
    }

    bool UsdSceneStage::IsDirty() const
    {
        for (const auto &layer : impl->stage->GetLayerStack(false)) {
            if (layer && layer->IsDirty())
                return true;
        }
        return false;
    }

    bool UsdSceneStage::IsLayerDirty(const std::string &layerPath) const
    {
        const auto layer = impl->ResolveLayer(layerPath);
        return layer && layer->IsDirty();
    }

    std::string UsdSceneStage::GetRootLayerPath() const
    {
        return LayerDisplayPath(impl->stage->GetRootLayer());
    }

    std::vector<std::string> UsdSceneStage::GetSubLayers() const
    {
        std::vector<std::string> result;
        for (const auto &path : impl->stage->GetRootLayer()->GetSubLayerPaths()) {
            result.push_back(path);
        }
        return result;
    }

    std::vector<std::string> UsdSceneStage::GetLocalLayerPaths() const
    {
        std::vector<std::string> result;
        for (const auto &layer : impl->stage->GetLayerStack(false)) {
            if (layer)
                result.push_back(LayerDisplayPath(layer));
        }
        return result;
    }

    bool UsdSceneStage::HasLocalLayer(const std::string &layerPath) const
    {
        return static_cast<bool>(impl->ResolveLayer(layerPath));
    }

    Status UsdSceneStage::AddSubLayer(const std::string &relativePath, bool createIfMissing)
    {
        std::string normalized;
        if (!NormalizeRelativeSubLayerPath(relativePath, normalized))
            return {Error::INVALID_INPUT, relativePath, "Sublayer path must be a relative path inside the scene directory"};
        const auto root = impl->stage->GetRootLayer();
        if (root->IsAnonymous())
            return {Error::UNSUPPORTED, normalized, "Sublayers require a file-backed root layer"};

        const fs::path  fullPath = fs::path(root->GetRealPath()).parent_path() / normalized;
        std::error_code ec;
        if (!fs::exists(fullPath, ec)) {
            if (!createIfMissing)
                return {Error::NOT_FOUND, fullPath.string(), "Sublayer file does not exist"};
            if (!fullPath.parent_path().empty()) {
                fs::create_directories(fullPath.parent_path(), ec);
                if (ec)
                    return {Error::IO_ERROR, fullPath.string(), ec.message()};
            }
            const auto created = SdfLayer::CreateNew(fullPath.string());
            if (!created)
                return {Error::IO_ERROR, fullPath.string(), "Could not create sublayer file"};
            StampSubLayerMetadata(created);
            if (const auto s = AtomicSaveLayer(created, impl->suppressNotices); !s)
                return s;
        }

        const auto existing = GetSubLayers();
        if (std::find(existing.begin(), existing.end(), normalized) == existing.end()) {
            // Insert at front (strongest sublayer position in LIVRPS).
            root->InsertSubLayerPath(normalized, 0);
        }
        return {};
    }

    Status UsdSceneStage::RemoveSubLayer(const std::string &relativePath)
    {
        std::string normalized;
        if (!NormalizeRelativeSubLayerPath(relativePath, normalized))
            return {Error::INVALID_INPUT, relativePath, "Sublayer path must be a relative path"};
        const auto root  = impl->stage->GetRootLayer();
        const auto paths = root->GetSubLayerPaths();
        size_t     index = paths.Find(normalized);
        if (index == static_cast<size_t>(-1)) {
            index = paths.Find(relativePath);
        }
        if (index == static_cast<size_t>(-1))
            return {Error::NOT_FOUND, relativePath, "Sublayer is not listed on the root layer"};
        const auto target = impl->ResolveLayer(paths[index]);
        root->RemoveSubLayerPath(static_cast<int>(index));
        if (impl->editLayer == target) {
            impl->editLayer = impl->SelectDefaultEditLayer();
        }
        return {};
    }

    std::string UsdSceneStage::GetEditTargetLayerPath() const
    {
        const auto layer = impl->editLayer ? impl->editLayer : impl->stage->GetRootLayer();
        return LayerDisplayPath(layer);
    }

    Status UsdSceneStage::SetEditTargetLayer(const std::string &layerPath)
    {
        const auto layer = impl->ResolveLayer(layerPath);
        if (!layer)
            return {Error::NOT_FOUND, layerPath, "Target layer is not in the stage local layer stack"};
        impl->editLayer = layer;
        return {};
    }

    Status UsdSceneStage::ReloadExternalChanges(UsdReloadResult &out)
    {
        out = {};
        TfErrorMark mark;
        for (const auto &layer : impl->stage->GetLayerStack(false)) {
            if (!layer || layer->IsAnonymous())
                continue;
            const std::string path = LayerDisplayPath(layer);
            if (layer->IsDirty()) {
                out.skippedDirtyLayers.push_back(path);
                continue;
            }
            if (layer->Reload()) {
                out.changed = true;
                out.reloadedLayers.push_back(path);
            }
        }
        if (const auto status = impl->CheckErrorMark(mark, GetRootLayerPath(), Error::IO_ERROR); !status)
            return status;
        if (!impl->IsLayerInStack(impl->editLayer)) {
            impl->editLayer    = impl->SelectDefaultEditLayer();
            out.editLayerReset = true;
        }
        if (out.changed && impl->changeCallback) {
            UsdChangeNotice notice;
            notice.reloaded = true;
            impl->changeCallback(notice);
        }
        return {};
    }

    void UsdSceneStage::SetChangeCallback(ChangeCallback callback)
    {
        impl->changeCallback = std::move(callback);
    }

    std::vector<UsdPrimInfo> UsdSceneStage::CollectPrims() const
    {
        std::vector<UsdPrimInfo> result;
        const auto               worldRoot = impl->stage->GetPrimAtPath(SdfPath(WORLD_ROOT_PATH));
        const UsdPrim            root      = worldRoot && worldRoot.IsValid() ? worldRoot : impl->stage->GetPseudoRoot();
        for (const auto &prim : UsdPrimRange(root)) {
            if (!prim || !prim.IsActive() || !prim.IsDefined() || prim.IsPseudoRoot())
                continue;
            if (prim.GetPath().GetString() == WORLD_ROOT_PATH || IsInternalScopePath(prim.GetPath()))
                continue;
            const auto type = prim.GetTypeName().GetString();
            if (type == "Material" || type == "Shader")
                continue;
            UsdPrimInfo info;
            ReadPrimInfoInternal(prim, info);
            result.push_back(std::move(info));
        }
        return result;
    }

    Status UsdSceneStage::ReadPrim(const std::string &primPath, UsdPrimInfo &out) const
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        ReadPrimInfoInternal(prim, out);
        return {};
    }

    std::string UsdSceneStage::FindPrimPathByUuid(const Uuid &uuid) const
    {
        if (!uuid)
            return {};
        for (const auto &prim : CollectPrims()) {
            if (prim.uuid == uuid)
                return prim.path;
        }
        return {};
    }

    bool UsdSceneStage::HasPrimInWeakerLayers(const std::string &primPath) const
    {
        const SdfPath path(primPath);
        if (path.IsEmpty())
            return false;
        bool passedEditLayer = false;
        for (const auto &layer : impl->stage->GetLayerStack(false)) {
            if (!layer)
                continue;
            if (layer == impl->editLayer) {
                passedEditLayer = true;
                continue;
            }
            if (!passedEditLayer)
                continue;
            if (const auto spec = layer->GetPrimAtPath(path); spec && spec->GetSpecifier() == SdfSpecifierDef) {
                return true;
            }
        }
        return false;
    }

    Status UsdSceneStage::CreatePrim(const std::string &parentPath,
                                     const std::string &name,
                                     const std::string &typeName,
                                     const Uuid        &uuid,
                                     std::string       &outPath)
    {
        const SdfPath parent = parentPath.empty() ? SdfPath(WORLD_ROOT_PATH) : SdfPath(parentPath);
        if (parent.IsEmpty() || !parent.IsPrimPath())
            return {Error::INVALID_INPUT, parentPath, "Invalid parent prim path"};
        const std::string childName = UniqueChildName(impl->stage, parent, name.empty() ? "Actor" : name);
        const SdfPath     primPath  = parent.AppendChild(TfToken(childName));

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const auto     prim = impl->stage->DefinePrim(primPath, TfToken(typeName.empty() ? "Xform" : typeName));
        if (!prim) {
            const auto diag = impl->CheckErrorMark(mark, primPath.GetString());
            return diag ? Status{Error::COMPOSITION_FAILED, primPath.GetString(), "Could not define USD prim"} : diag;
        }
        const Uuid assigned = uuid ? uuid : Uuid::Create();
        prim.CreateAttribute(TfToken(ATTR_UUID), SdfValueTypeNames->String, true).Set(assigned.ToString());
        if (!name.empty() && name != childName) {
            prim.CreateAttribute(TfToken(ATTR_DISPLAY_NAME), SdfValueTypeNames->String, true).Set(name);
        }
        if (const auto status = impl->CheckErrorMark(mark, primPath.GetString()); !status)
            return status;
        outPath = primPath.GetString();
        return {};
    }

    Status UsdSceneStage::SetPrimType(const std::string &primPath, const std::string &typeName)
    {
        if (typeName.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim path or type name"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        if (!prim.SetTypeName(TfToken(typeName))) {
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Could not set USD prim type"} : diag;
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::RemovePrim(const std::string &primPath)
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        const SdfPath path = prim.GetPath();

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const bool     definedWeaker = HasPrimInWeakerLayers(primPath);
        const auto     editSpec      = impl->editLayer->GetPrimAtPath(path);
        if (!definedWeaker && editSpec && editSpec->GetSpecifier() == SdfSpecifierDef) {
            impl->stage->RemovePrim(path);
            PruneEmptyOverAncestors(impl->editLayer, path.GetParentPath());
        } else {
            // Prim also exists in a weaker layer (or was defined outside editLayer): deactivate so weaker layer does not resurrect it.
            if (editSpec && editSpec->GetSpecifier() == SdfSpecifierDef) {
                editSpec->SetSpecifier(SdfSpecifierOver);
            }
            prim.SetActive(false);
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetPrimActive(const std::string &primPath, bool active)
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        prim.SetActive(active);
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::ClearPrimActive(const std::string &primPath)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
        if (const auto spec = impl->editLayer->GetPrimAtPath(path)) {
            spec->ClearActive();
            PruneEmptyOverAncestors(impl->editLayer, path);
        }
        return {};
    }

    Status UsdSceneStage::RenamePrim(const std::string &primPath, const std::string &newName, std::string &outPath)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath() || newName.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim path or name"};
        const auto prim = impl->stage->GetPrimAtPath(path);
        if (!prim)
            return {Error::NOT_FOUND, primPath, "USD prim not found"};

        // Keep Sdf prim paths immutable across renames so collaborator and agent sublayer `over` specs never break.
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        if (newName == path.GetName()) {
            const auto attrPath = path.AppendProperty(TfToken(ATTR_DISPLAY_NAME));
            if (const auto spec = impl->editLayer->GetAttributeAtPath(attrPath)) {
                if (const auto owner = impl->editLayer->GetPrimAtPath(path))
                    owner->RemoveProperty(spec);
                PruneEmptyOverAncestors(impl->editLayer, path);
            }
            // If a weaker layer still overrides sky:displayName, explicitly author the target name.
            std::string composed;
            if (const auto attr = prim.GetAttribute(TfToken(ATTR_DISPLAY_NAME)); attr && attr.Get(&composed) && composed != newName) {
                prim.CreateAttribute(TfToken(ATTR_DISPLAY_NAME), SdfValueTypeNames->String, true).Set(newName);
            }
        } else {
            prim.CreateAttribute(TfToken(ATTR_DISPLAY_NAME), SdfValueTypeNames->String, true).Set(newName);
        }
        outPath = primPath;
        return impl->CheckErrorMark(mark, outPath);
    }

    Status UsdSceneStage::ReparentPrim(const std::string &primPath, const std::string &newParentPath, std::string &outPath)
    {
        const SdfPath path(primPath);
        const SdfPath parent = newParentPath.empty() ? SdfPath(WORLD_ROOT_PATH) : SdfPath(newParentPath);
        if (path.IsEmpty() || !path.IsPrimPath() || parent.IsEmpty() || !parent.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid prim or parent path"};
        if (parent == path || parent.HasPrefix(path))
            return {Error::INVALID_INPUT, primPath, "Cannot reparent a prim under itself"};
        const auto targetParentPrim = impl->stage->GetPrimAtPath(parent);
        if (!targetParentPrim || !targetParentPrim.IsValid() || !targetParentPrim.IsDefined())
            return {Error::NOT_FOUND, parent.GetString(), "Target parent prim does not exist"};
        const auto spec = impl->editLayer->GetPrimAtPath(path);
        if (!spec || spec->GetSpecifier() != SdfSpecifierDef || HasPrimInWeakerLayers(primPath))
            return {Error::UNSUPPORTED, primPath, "Reparent requires the prim to be uniquely defined in the active edit layer"};

        const SdfPath oldParentPath = path.GetParentPath();
        // Ensure target parent spec exists in editLayer so SdfBatchNamespaceEdit can move the child under it.
        const bool createdParentOver = !impl->editLayer->GetPrimAtPath(parent);
        if (createdParentOver) {
            SdfCreatePrimInLayer(impl->editLayer, parent);
            if (const auto parentSpec = impl->editLayer->GetPrimAtPath(parent))
                parentSpec->SetSpecifier(SdfSpecifierOver);
        }

        const std::string     childName = UniqueChildName(impl->stage, parent, path.GetName());
        const SdfPath         newPath   = parent.AppendChild(TfToken(childName));
        TfErrorMark           mark;
        SdfBatchNamespaceEdit edits;
        edits.Add(SdfNamespaceEdit::ReparentAndRename(path, parent, TfToken(childName), SdfNamespaceEdit::AtEnd));
        if (!impl->editLayer->Apply(edits)) {
            if (createdParentOver)
                PruneEmptyOverAncestors(impl->editLayer, parent);
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Could not reparent prim in active edit layer"} : diag;
        }
        PruneEmptyOverAncestors(impl->editLayer, oldParentPath);
        outPath = newPath.GetString();
        return impl->CheckErrorMark(mark, outPath);
    }

    Status UsdSceneStage::DuplicatePrim(const std::string &primPath,
                                        const std::string &newParentPath,
                                        const std::string &newName,
                                        const Uuid        &rootUuid,
                                        std::string       &outPath)
    {
        const SdfPath srcPath(primPath);
        const SdfPath parent = newParentPath.empty() ? srcPath.GetParentPath() : SdfPath(newParentPath);
        if (srcPath.IsEmpty() || !srcPath.IsPrimPath() || parent.IsEmpty() || !parent.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid prim or parent path"};
        if (parent == srcPath || parent.HasPrefix(srcPath))
            return {Error::INVALID_INPUT, primPath, "Cannot duplicate a prim into its own subtree"};
        const auto srcPrim = impl->stage->GetPrimAtPath(srcPath);
        if (!srcPrim || !srcPrim.IsValid())
            return {Error::NOT_FOUND, primPath, "Source prim not found"};
        if (parent != SdfPath::AbsoluteRootPath()) {
            const auto parentPrim = impl->stage->GetPrimAtPath(parent);
            if (!parentPrim || !parentPrim.IsValid() || !parentPrim.IsDefined())
                return {Error::NOT_FOUND, parent.GetString(), "Destination parent prim not found"};
        }

        const std::string childName = UniqueChildName(impl->stage, parent, newName.empty() ? srcPath.GetName() : newName);
        const SdfPath     dstPath   = parent.AppendChild(TfToken(childName));
        TfErrorMark       mark;
        UsdEditContext    editContext(impl->stage, impl->editLayer);
        // Materialize the composed subtree across all sublayers so overrides from weaker/stronger layers are preserved.
        if (!CopyComposedSubtree(impl->stage, srcPrim, dstPath, rootUuid)) {
            const auto diag = impl->CheckErrorMark(mark, dstPath.GetString());
            return diag ? Status{Error::COMPOSITION_FAILED, dstPath.GetString(), "Could not duplicate composed USD prim subtree"} : diag;
        }
        if (const auto status = impl->CheckErrorMark(mark, dstPath.GetString()); !status)
            return status;
        outPath = dstPath.GetString();
        return {};
    }

    Status UsdSceneStage::ExportEditLayerPrimSpec(const std::string &primPath, std::string &outLayerText, bool &hadSpec) const
    {
        outLayerText.clear();
        hadSpec = false;
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
        if (!impl->editLayer->GetPrimAtPath(path))
            return {};

        const auto scratch = SdfLayer::CreateAnonymous("snapshot.usda");
        if (!scratch || !SdfCreatePrimInLayer(scratch, path) || !SdfCopySpec(impl->editLayer, path, scratch, path))
            return {Error::COMPOSITION_FAILED, primPath, "Could not snapshot edit layer prim spec"};
        if (!scratch->ExportToString(&outLayerText))
            return {Error::IO_ERROR, primPath, "Could not serialize prim spec snapshot"};
        hadSpec = true;
        return {};
    }

    Status UsdSceneStage::RestoreEditLayerPrimSpec(const std::string &primPath, std::string_view layerText)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath() || layerText.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim snapshot restore input"};

        const auto scratch = SdfLayer::CreateAnonymous("restore.usda");
        if (!scratch || !scratch->ImportFromString(std::string(layerText)) || !scratch->GetPrimAtPath(path))
            return {Error::COMPOSITION_FAILED, primPath, "Could not parse prim spec snapshot"};

        TfErrorMark mark;
        {
            SdfChangeBlock block;
            if (!SdfCreatePrimInLayer(impl->editLayer, path) || !SdfCopySpec(scratch, path, impl->editLayer, path)) {
                const auto diag = impl->CheckErrorMark(mark, primPath);
                return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Could not restore edit layer prim spec"} : diag;
            }
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::ClearEditLayerPrimOverrides(const std::string &primPath)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
        const auto spec = impl->editLayer->GetPrimAtPath(path);
        if (!spec)
            return {};
        TfErrorMark mark;
        {
            SdfChangeBlock block;
            const auto props = spec->GetProperties();
            for (const auto &prop : props) {
                spec->RemoveProperty(prop);
            }
            spec->ClearField(SdfFieldKeys->TypeName);
            spec->ClearActive();
            PruneEmptyOverAncestors(impl->editLayer, path);
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::ExportEditLayerText(std::string &outLayerText) const
    {
        outLayerText.clear();
        const auto layer = impl->editLayer ? impl->editLayer : impl->stage->GetRootLayer();
        if (!layer || !layer->ExportToString(&outLayerText))
            return {Error::IO_ERROR, GetEditTargetLayerPath(), "Could not snapshot active USD edit layer"};
        return {};
    }

    Status UsdSceneStage::RestoreEditLayerText(std::string_view layerText)
    {
        const auto layer = impl->editLayer ? impl->editLayer : impl->stage->GetRootLayer();
        if (!layer)
            return {Error::INVALID_INPUT, {}, "Active USD edit layer is unavailable"};
        TfErrorMark mark;
        if (!layer->ImportFromString(std::string(layerText))) {
            const auto diag = impl->CheckErrorMark(mark, GetEditTargetLayerPath());
            return diag ? Status{Error::COMPOSITION_FAILED, GetEditTargetLayerPath(), "Could not restore active USD edit layer"} : diag;
        }
        return impl->CheckErrorMark(mark, GetEditTargetLayerPath());
    }

    Status UsdSceneStage::MarkAsSubLayer()
    {
        const auto root = impl->stage->GetRootLayer();
        if (!root)
            return {Error::INVALID_INPUT, {}, "USD root layer is unavailable"};
        StampSubLayerMetadata(root);
        return {};
    }

    Status UsdSceneStage::ReadTransform(const std::string &primPath, UsdTransformData &out) const
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        ReadTransformFromPrim(prim, out);
        return {};
    }

    Status UsdSceneStage::ReadWorldTransform(const std::string &primPath, Transform &out) const
    {
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        const UsdGeomXformable xform(prim);
        if (!xform) {
            out = Transform::GetIdentity();
            return {};
        }
        out = DecomposeMatrix(xform.ComputeLocalToWorldTransform(UsdTimeCode::Default()));
        return {};
    }

    Status UsdSceneStage::SetTransform(const std::string &primPath, const Transform &local)
    {
        if (!IsFiniteTransform(local))
            return {Error::INVALID_INPUT, primPath, "Transform contains non-finite or zero scale values"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const auto     tAttr = prim.CreateAttribute(TfToken("xformOp:translate"), SdfValueTypeNames->Double3, false);
        const auto     rAttr = prim.CreateAttribute(TfToken("xformOp:orient"), SdfValueTypeNames->Quatd, false);
        const auto     sAttr = prim.CreateAttribute(TfToken("xformOp:scale"), SdfValueTypeNames->Float3, false);
        tAttr.Set(GfVec3d(local.translation.x, local.translation.y, local.translation.z));
        rAttr.Set(GfQuatd(local.rotation.w, local.rotation.x, local.rotation.y, local.rotation.z));
        sAttr.Set(GfVec3f(local.scale.x, local.scale.y, local.scale.z));
        if (const UsdGeomXformable xform(prim); xform) {
            xform.CreateXformOpOrderAttr().Set(
                VtTokenArray{TfToken("xformOp:translate"), TfToken("xformOp:orient"), TfToken("xformOp:scale")});
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetTranslate(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
            return {Error::INVALID_INPUT, primPath, "Non-finite translation"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        prim.CreateAttribute(TfToken("xformOp:translate"), SdfValueTypeNames->Double3, false)
            .Set(GfVec3d(value.x, value.y, value.z));
        EnsureOrderHasOp(prim, TfToken("xformOp:translate"));
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetOrient(const std::string &primPath, const Quaternion &value)
    {
        if (!std::isfinite(value.w) || !std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z))
            return {Error::INVALID_INPUT, primPath, "Non-finite rotation"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        prim.CreateAttribute(TfToken("xformOp:orient"), SdfValueTypeNames->Quatd, false)
            .Set(GfQuatd(value.w, value.x, value.y, value.z));
        EnsureOrderHasOp(prim, TfToken("xformOp:orient"));
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::SetScale(const std::string &primPath, const Vector3 &value)
    {
        if (!std::isfinite(value.x) || !std::isfinite(value.y) || !std::isfinite(value.z) || value.x == 0.0F || value.y == 0.0F ||
            value.z == 0.0F)
            return {Error::INVALID_INPUT, primPath, "Non-finite or zero scale"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        prim.CreateAttribute(TfToken("xformOp:scale"), SdfValueTypeNames->Float3, false)
            .Set(GfVec3f(value.x, value.y, value.z));
        EnsureOrderHasOp(prim, TfToken("xformOp:scale"));
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::ClearTransformOp(const std::string &primPath, const std::string &opName)
    {
        const auto status = ClearAttribute(primPath, opName);
        if (!status)
            return status;
        const SdfPath path(primPath);
        if (const auto orderSpec = impl->editLayer->GetAttributeAtPath(path.AppendProperty(TfToken("xformOpOrder")))) {
            VtTokenArray order;
            if (orderSpec->HasDefaultValue() && orderSpec->GetDefaultValue().IsHolding<VtTokenArray>()) {
                order = orderSpec->GetDefaultValue().UncheckedGet<VtTokenArray>();
                const TfToken tok(opName);
                order.erase(std::remove(order.begin(), order.end(), tok), order.end());
                bool anyEditLayerXformOp = false;
                if (const auto owner = impl->editLayer->GetPrimAtPath(path)) {
                    for (const auto &prop : owner->GetProperties()) {
                        if (prop && prop->GetName().rfind("xformOp:", 0) == 0) {
                            anyEditLayerXformOp = true;
                            break;
                        }
                    }
                }
                if (order.empty() || !anyEditLayerXformOp) {
                    ClearAttribute(primPath, "xformOpOrder");
                } else {
                    orderSpec->SetDefaultValue(VtValue(order));
                }
            }
        }
        return {};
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
        UsdEditContext      editContext(impl->stage, impl->editLayer);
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
        UsdEditContext           editContext(impl->stage, impl->editLayer);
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
        UsdEditContext          editContext(impl->stage, impl->editLayer);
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

    Status UsdSceneStage::DefinePrimAtPath(const std::string &primPath, const std::string &typeName, bool isOver)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, primPath, "Invalid USD prim path"};
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        UsdPrim        prim;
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
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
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
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        prim.CreateAttribute(TfToken(ATTR_UUID), SdfValueTypeNames->String, true).Set(uuid.ToString());
        return impl->CheckErrorMark(mark, primPath);
    }

    Status UsdSceneStage::AddReference(const std::string &primPath, const std::string &assetPath, const std::string &targetPrimPath)
    {
        if (assetPath.empty() && targetPrimPath.empty())
            return {Error::INVALID_INPUT, primPath, "Reference requires an asset path or target prim path"};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const SdfPath  targetPath = targetPrimPath.empty() ? SdfPath() : SdfPath(targetPrimPath);
        if (!prim.GetReferences().AddReference(assetPath, targetPath)) {
            const auto diag = impl->CheckErrorMark(mark, primPath);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath, "Failed to add USD reference"} : diag;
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

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const auto     geom = UsdGeomMesh::Define(impl->stage, path);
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

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const auto     usdMat = UsdShadeMaterial::Define(impl->stage, matPath);
        if (!usdMat) {
            const auto diag = impl->CheckErrorMark(mark, materialPath);
            return diag ? Status{Error::COMPOSITION_FAILED, materialPath, "Could not define UsdShadeMaterial"} : diag;
        }

        const auto surface = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken("PreviewSurface")));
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
            const auto stReader = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken("STReader")));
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
                const auto tex = UsdShadeShader::Define(impl->stage, matPath.AppendChild(TfToken(nodeName)));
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

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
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

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const auto     skel = UsdSkelSkeleton::Define(impl->stage, path);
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

    Status UsdSceneStage::EnsureScope(const std::string &scopePath)
    {
        const SdfPath path(scopePath);
        if (path.IsEmpty() || !path.IsPrimPath())
            return {Error::INVALID_INPUT, scopePath, "Invalid USD scope path"};
        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        if (!impl->stage->GetPrimAtPath(path)) {
            impl->stage->DefinePrim(path, TfToken("Scope"));
        }
        return impl->CheckErrorMark(mark, scopePath);
    }

    Status UsdSceneStage::ReadAttribute(const std::string &primPath, const std::string &attrName, UsdAttributeInfo &out) const
    {
        out = {};
        UsdPrim prim;
        if (const auto status = ResolveExistingPrim(impl->stage, primPath, prim); !status)
            return status;
        const auto attr = prim.GetAttribute(TfToken(attrName));
        if (!attr || !attr.HasValue())
            return {};
        VtValue raw;
        if (!attr.Get(&raw) || !detail::FromVtValue(raw, out.value))
            return {Error::UNSUPPORTED, primPath + "." + attrName, "Unsupported USD attribute value type"};
        out.exists = true;
        if (const auto spec = impl->editLayer->GetAttributeAtPath(attr.GetPath()); spec && spec->HasDefaultValue()) {
            out.authoredInEditLayer = true;
        }
        for (const auto &spec : attr.GetPropertyStack()) {
            if (spec && spec->HasDefaultValue() && spec->GetLayer()) {
                out.resolvedLayerPath = LayerDisplayPath(spec->GetLayer());
                break;
            }
        }
        return {};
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

        TfErrorMark    mark;
        UsdEditContext editContext(impl->stage, impl->editLayer);
        const TfToken  token(attrName);
        const auto     existing = prim.GetAttribute(token);
        const bool     custom   = !existing && attrName.rfind("sky:", 0) == 0;
        const auto     typeName = existing ? existing.GetTypeName() : detail::ValueTypeNameFor(value);
        const auto     attr     = prim.CreateAttribute(token, typeName, custom);
        if (!attr || !attr.Set(vtVal)) {
            const auto diag = impl->CheckErrorMark(mark, primPath + "." + attrName);
            return diag ? Status{Error::COMPOSITION_FAILED, primPath + "." + attrName, "Could not set USD attribute"} : diag;
        }
        return impl->CheckErrorMark(mark, primPath + "." + attrName);
    }

    Status UsdSceneStage::ClearAttribute(const std::string &primPath, const std::string &attrName)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || attrName.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim path or attribute name"};
        const SdfPath attrPath = path.AppendProperty(TfToken(attrName));
        if (const auto spec = impl->editLayer->GetAttributeAtPath(attrPath); spec) {
            if (const auto owner = impl->editLayer->GetPrimAtPath(path)) {
                owner->RemoveProperty(spec);
                PruneEmptyOverAncestors(impl->editLayer, path);
            } else {
                spec->ClearDefaultValue();
            }
        }
        return {};
    }

    Status UsdSceneStage::ClearAttributesWithPrefix(const std::string &primPath, const std::string &prefix)
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath() || prefix.empty())
            return {Error::INVALID_INPUT, primPath, "Invalid prim path or attribute prefix"};
        const auto owner = impl->editLayer->GetPrimAtPath(path);
        if (!owner)
            return {};
        TfErrorMark mark;
        {
            SdfChangeBlock                  block;
            std::vector<SdfPropertySpecHandle> toRemove;
            for (const auto &prop : owner->GetProperties()) {
                if (prop && prop->GetName().rfind(prefix, 0) == 0) {
                    toRemove.push_back(prop);
                }
            }
            for (const auto &prop : toRemove) {
                owner->RemoveProperty(prop);
            }
            PruneEmptyOverAncestors(impl->editLayer, path);
        }
        return impl->CheckErrorMark(mark, primPath);
    }

    bool UsdSceneStage::HasAttributeAuthoredWithPrefix(const std::string &primPath, const std::string &prefix) const
    {
        const SdfPath path(primPath);
        if (path.IsEmpty() || !path.IsPrimPath() || prefix.empty())
            return false;
        const auto owner = impl->editLayer->GetPrimAtPath(path);
        if (!owner)
            return false;
        for (const auto &prop : owner->GetProperties()) {
            if (!prop || prop->GetName().rfind(prefix, 0) != 0)
                continue;
            const auto attrSpec = impl->editLayer->GetAttributeAtPath(prop->GetPath());
            if (attrSpec && attrSpec->HasDefaultValue())
                return true;
        }
        return false;
    }

    std::vector<std::string> UsdSceneStage::ListAttributes(const std::string &primPath, const std::string &prefix) const
    {
        std::vector<std::string> result;
        const auto               prim = impl->stage->GetPrimAtPath(SdfPath(primPath));
        if (!prim || !prim.IsValid())
            return result;
        for (const auto &attr : prim.GetAuthoredAttributes()) {
            const std::string name = attr.GetName().GetString();
            if (prefix.empty() || name.rfind(prefix, 0) == 0) {
                result.push_back(name);
            }
        }
        std::sort(result.begin(), result.end());
        return result;
    }

} // namespace sky::usd
