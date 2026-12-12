#include "UsdValueCodec.h"

#include <pxr/base/gf/quatd.h>
#include <pxr/base/gf/quatf.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/vt/array.h>
#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/sdf/types.h>

#include <type_traits>

namespace sky::usd::detail {
    using namespace pxr;

    namespace {
        template <typename T>
        struct IsStdVector : std::false_type {};
        template <typename E>
        struct IsStdVector<std::vector<E>> : std::true_type {
            using Elem = E;
        };

        template <typename T>
        struct ScalarTraits;

        template <typename T, typename VtT>
        struct DirectScalarTraits {
            using VtType = VtT;
            static VtT ToVt(const T &v) { return v; }
            static T   FromVt(const VtT &v) { return v; }
        };

        template <>
        struct ScalarTraits<bool> : DirectScalarTraits<bool, bool> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Bool; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->BoolArray; }
        };
        template <>
        struct ScalarTraits<int32_t> : DirectScalarTraits<int32_t, int32_t> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Int; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->IntArray; }
        };
        template <>
        struct ScalarTraits<uint32_t> : DirectScalarTraits<uint32_t, uint32_t> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->UInt; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->UIntArray; }
        };
        template <>
        struct ScalarTraits<int64_t> : DirectScalarTraits<int64_t, int64_t> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Int64; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->Int64Array; }
        };
        template <>
        struct ScalarTraits<uint64_t> : DirectScalarTraits<uint64_t, uint64_t> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->UInt64; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->UInt64Array; }
        };
        template <>
        struct ScalarTraits<float> : DirectScalarTraits<float, float> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Float; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->FloatArray; }
        };
        template <>
        struct ScalarTraits<double> : DirectScalarTraits<double, double> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Double; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->DoubleArray; }
        };
        template <>
        struct ScalarTraits<std::string> : DirectScalarTraits<std::string, std::string> {
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->String; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->StringArray; }
        };
        template <>
        struct ScalarTraits<Vector2> {
            using VtType = GfVec2f;
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Float2; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->Float2Array; }
            static GfVec2f          ToVt(const Vector2 &v) { return GfVec2f(v.x, v.y); }
            static Vector2          FromVt(const GfVec2f &v) { return Vector2(v[0], v[1]); }
        };
        template <>
        struct ScalarTraits<Vector3> {
            using VtType = GfVec3f;
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Float3; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->Float3Array; }
            static GfVec3f          ToVt(const Vector3 &v) { return GfVec3f(v.x, v.y, v.z); }
            static Vector3          FromVt(const GfVec3f &v) { return Vector3(v[0], v[1], v[2]); }
        };
        template <>
        struct ScalarTraits<Vector4> {
            using VtType = GfVec4f;
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Float4; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->Float4Array; }
            static GfVec4f          ToVt(const Vector4 &v) { return GfVec4f(v.x, v.y, v.z, v.w); }
            static Vector4          FromVt(const GfVec4f &v) { return Vector4(v[0], v[1], v[2], v[3]); }
        };
        template <>
        struct ScalarTraits<Quaternion> {
            using VtType = GfQuatf;
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Quatf; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->QuatfArray; }
            static GfQuatf          ToVt(const Quaternion &q) { return GfQuatf(q.w, q.x, q.y, q.z); }
            static Quaternion       FromVt(const GfQuatf &q)
            {
                const auto &i = q.GetImaginary();
                return Quaternion(q.GetReal(), i[0], i[1], i[2]);
            }
        };
        template <>
        struct ScalarTraits<UsdAssetPath> {
            using VtType = SdfAssetPath;
            static SdfValueTypeName ScalarType() { return SdfValueTypeNames->Asset; }
            static SdfValueTypeName ArrayType() { return SdfValueTypeNames->AssetArray; }
            static SdfAssetPath     ToVt(const UsdAssetPath &p) { return SdfAssetPath(p.path); }
            static UsdAssetPath     FromVt(const SdfAssetPath &p) { return UsdAssetPath{p.GetAssetPath()}; }
        };

        template <typename VtArr, typename Fn>
        bool TryReadMappedArray(const VtValue &value, UsdValue &out, Fn &&convert)
        {
            if (!value.IsHolding<VtArr>())
                return false;
            const auto                                                 &arr = value.UncheckedGet<VtArr>();
            std::vector<std::decay_t<decltype(convert(*arr.begin()))>> res;
            res.reserve(arr.size());
            for (const auto &e : arr)
                res.push_back(convert(e));
            out = std::move(res);
            return true;
        }

        template <typename... Ts>
        bool TryReadStandardVt(const VtValue &value, UsdValue &out)
        {
            const auto tryOne = [&](auto tag) -> bool {
                using T      = decltype(tag);
                using Traits = ScalarTraits<T>;
                using VtT    = typename Traits::VtType;
                if (value.IsHolding<VtT>()) {
                    out = Traits::FromVt(value.UncheckedGet<VtT>());
                    return true;
                }
                return TryReadMappedArray<VtArray<VtT>>(value, out, [](const VtT &e) { return Traits::FromVt(e); });
            };
            return (tryOne(Ts{}) || ...);
        }

        Quaternion QuatFromDouble(const GfQuatd &q)
        {
            const auto &i = q.GetImaginary();
            return Quaternion(static_cast<float>(q.GetReal()), static_cast<float>(i[0]), static_cast<float>(i[1]), static_cast<float>(i[2]));
        }
    } // namespace

    SdfValueTypeName ValueTypeNameFor(const UsdValue &value)
    {
        return std::visit(
            [](const auto &v) -> SdfValueTypeName {
                using T = std::decay_t<decltype(v)>;
                if constexpr (IsStdVector<T>::value)
                    return ScalarTraits<typename IsStdVector<T>::Elem>::ArrayType();
                else
                    return ScalarTraits<T>::ScalarType();
            },
            value);
    }

    VtValue ToVtValue(const UsdValue &value)
    {
        return std::visit(
            [](const auto &v) -> VtValue {
                using T = std::decay_t<decltype(v)>;
                if constexpr (IsStdVector<T>::value) {
                    using Traits = ScalarTraits<typename IsStdVector<T>::Elem>;
                    VtArray<typename Traits::VtType> arr;
                    arr.reserve(v.size());
                    for (const auto &e : v)
                        arr.push_back(Traits::ToVt(e));
                    return VtValue(arr);
                } else {
                    return VtValue(ScalarTraits<T>::ToVt(v));
                }
            },
            value);
    }

    bool FromVtValue(const VtValue &value, UsdValue &out)
    {
        if (TryReadStandardVt<bool, int32_t, uint32_t, int64_t, uint64_t, float, double, std::string, Vector2, Vector3, Vector4, Quaternion,
                              UsdAssetPath>(value, out)) {
            return true;
        }
        if (value.IsHolding<TfToken>()) {
            out = value.UncheckedGet<TfToken>().GetString();
            return true;
        }
        if (value.IsHolding<GfVec3d>()) {
            const auto &v = value.UncheckedGet<GfVec3d>();
            out           = Vector3(static_cast<float>(v[0]), static_cast<float>(v[1]), static_cast<float>(v[2]));
            return true;
        }
        if (value.IsHolding<GfQuatd>()) {
            out = QuatFromDouble(value.UncheckedGet<GfQuatd>());
            return true;
        }
        return TryReadMappedArray<VtTokenArray>(value, out, [](const TfToken &t) { return t.GetString(); }) ||
               TryReadMappedArray<VtQuatdArray>(value, out, QuatFromDouble);
    }

} // namespace sky::usd::detail
