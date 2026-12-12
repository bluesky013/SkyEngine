#pragma once

#include <usd/UsdTypes.h>

#include <pxr/base/vt/value.h>
#include <pxr/usd/sdf/valueTypeName.h>

namespace sky::usd::detail {

    pxr::SdfValueTypeName ValueTypeNameFor(const UsdValue &value);
    pxr::VtValue          ToVtValue(const UsdValue &value);
    bool                  FromVtValue(const pxr::VtValue &value, UsdValue &out);

} // namespace sky::usd::detail
