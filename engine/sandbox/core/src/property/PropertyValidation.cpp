//
// Created on 2026/10/04.
//

#include <editor/core/property/PropertyValidation.h>

#include <core/type/TypeInfo.h>
#include <framework/serialization/SerializationContext.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>
#include <string>

namespace sky::editor {

    namespace {

        bool ParseDoubleFull(const std::string &text, double &out)
        {
            if (text.empty()) {
                return false;
            }
            const char  *begin = text.c_str();
            char        *end   = nullptr;
            const double value = std::strtod(begin, &end);
            if (end == begin) {
                return false;
            }
            while (*end != '\0' && std::isspace(static_cast<unsigned char>(*end)) != 0) {
                ++end;
            }
            if (*end != '\0' || !std::isfinite(value)) {
                return false;
            }
            out = value;
            return true;
        }

        bool ContainsFraction(const std::string &text)
        {
            return text.find('.') != std::string::npos || text.find('e') != std::string::npos || text.find('E') != std::string::npos;
        }

        bool ClampAndStep(const EditorControl &control, double &value)
        {
            if (!std::isfinite(value) || (control.hasRangeMin && !std::isfinite(control.rangeMin)) ||
                (control.hasRangeMax && !std::isfinite(control.rangeMax)) ||
                (control.hasRangeMin && control.hasRangeMax && control.rangeMin > control.rangeMax) || !std::isfinite(control.rangeStep) ||
                control.rangeStep < 0.0) {
                return false;
            }
            const auto clamp = [&control](double number) {
                if (control.hasRangeMin) {
                    number = std::max(number, control.rangeMin);
                }
                if (control.hasRangeMax) {
                    number = std::min(number, control.rangeMax);
                }
                return number;
            };
            value = clamp(value);
            if (control.rangeStep > 0.0) {
                const double anchor = control.hasRangeMin ? control.rangeMin : 0.0;
                const double steps  = (value - anchor) / control.rangeStep;
                if (!std::isfinite(steps)) {
                    return false;
                }
                value = anchor + std::round(steps) * control.rangeStep;
                if (!std::isfinite(value)) {
                    return false;
                }
                value = clamp(value);
            }
            return true;
        }

        Any MakeEnumRaw(const TypeInfoRT *info, int64_t raw)
        {
            return Any::CreateEnum(info, raw);
        }

        template <typename T>
        bool FitsInteger(double value)
        {
            // Integer maxima can round up in double (notably uint64_t); use the exact exclusive upper bound.
            const double upper = std::ldexp(1.0, std::numeric_limits<T>::digits);
            return value >= static_cast<double>(std::numeric_limits<T>::lowest()) && value < upper;
        }

        template <typename T>
        Any MakeInteger(double value)
        {
            return FitsInteger<T>(value) ? Any(static_cast<T>(value)) : Any{};
        }

        Any MakeNumber(const TypeInfoRT *info, double value)
        {
            if (info == nullptr || info->staticInfo == nullptr || !std::isfinite(value)) {
                return {};
            }
            switch (info->staticInfo->primitiveKind) {
            case PrimitiveKind::FLOAT:
                if (value < -std::numeric_limits<float>::max() || value > std::numeric_limits<float>::max()) {
                    return {};
                }
                return Any(static_cast<float>(value));
            case PrimitiveKind::DOUBLE: return Any(value);
            case PrimitiveKind::INT8: return MakeInteger<int8_t>(value);
            case PrimitiveKind::UINT8: return MakeInteger<uint8_t>(value);
            case PrimitiveKind::INT16: return MakeInteger<int16_t>(value);
            case PrimitiveKind::UINT16: return MakeInteger<uint16_t>(value);
            case PrimitiveKind::INT32: return MakeInteger<int32_t>(value);
            case PrimitiveKind::UINT32: return MakeInteger<uint32_t>(value);
            case PrimitiveKind::INT64: return MakeInteger<int64_t>(value);
            case PrimitiveKind::UINT64: return MakeInteger<uint64_t>(value);
            case PrimitiveKind::NONE:
            case PrimitiveKind::BOOL:
            case PrimitiveKind::CHAR:
            case PrimitiveKind::END:
            default: return {};
            }
        }

    } // namespace

    bool IsInputCharAllowed(PropertyEditorKind kind, char c)
    {
        const unsigned char uc = static_cast<unsigned char>(c);
        switch (kind) {
        case PropertyEditorKind::Integer: return std::isdigit(uc) != 0 || c == '+' || c == '-';
        case PropertyEditorKind::Float: return std::isdigit(uc) != 0 || c == '+' || c == '-' || c == '.' || c == 'e' || c == 'E';
        case PropertyEditorKind::Bool:
        case PropertyEditorKind::Enum: return std::isalnum(uc) != 0 || c == '_' || c == ' ';
        case PropertyEditorKind::String: return std::isprint(uc) != 0;
        default: return false;
        }
    }

    int DecimalsForControl(const EditorControl &control)
    {
        if (std::isfinite(control.rangeStep) && control.rangeStep > 0.0) {
            int    decimals = 0;
            double step     = control.rangeStep;
            while (step < 1.0 && decimals < 4) {
                step *= 10.0;
                ++decimals;
            }
            return decimals;
        }
        return 3;
    }

    Any ParseValueText(const TypeInfoRT *type, const EditorControl &control, const std::string &text, bool &ok)
    {
        ok = false;
        if (type == nullptr || type->staticInfo == nullptr) {
            return {};
        }

        if (type->staticInfo->isEnum) {
            for (size_t i = 0; i < control.enumNames.size() && i < control.enumValues.size(); ++i) {
                if (control.enumNames[i] == text) {
                    ok = true;
                    return MakeEnumRaw(type, control.enumValues[i]);
                }
            }
            double numeric = 0.0;
            if (ParseDoubleFull(text, numeric) && FitsInteger<int64_t>(numeric)) {
                ok = true;
                return MakeEnumRaw(type, static_cast<int64_t>(numeric));
            }
            return {};
        }
        if (type->registeredId == TypeInfo<bool>::RegisteredId()) {
            if (text == "true" || text == "True" || text == "1") {
                ok = true;
                return Any(true);
            }
            if (text == "false" || text == "False" || text == "0") {
                ok = true;
                return Any(false);
            }
            return {};
        }
        if (type->registeredId == TypeInfo<std::string>::RegisteredId()) {
            ok = true;
            return Any(text);
        }

        double numeric = 0.0;
        if (!ParseDoubleFull(text, numeric)) {
            return {};
        }
        if (control.kind == PropertyEditorKind::Integer && ContainsFraction(text)) {
            return {};
        }
        if (!ClampAndStep(control, numeric)) {
            return {};
        }
        Any value = MakeNumber(type, numeric);
        ok        = static_cast<bool>(value);
        return value;
    }

    Any ConstrainValue(const TypeInfoRT *type, const EditorControl &control, const Any &value)
    {
        if (type == nullptr || !value) {
            return {};
        }
        double numeric = 0.0;
        if (const float *f = value.GetAsConst<float>()) {
            numeric = *f;
        } else if (const double *d = value.GetAsConst<double>()) {
            numeric = *d;
        } else if (const int8_t *i = value.GetAsConst<int8_t>()) {
            numeric = *i;
        } else if (const uint8_t *u = value.GetAsConst<uint8_t>()) {
            numeric = *u;
        } else if (const int16_t *i = value.GetAsConst<int16_t>()) {
            numeric = *i;
        } else if (const uint16_t *u = value.GetAsConst<uint16_t>()) {
            numeric = *u;
        } else if (const int32_t *i = value.GetAsConst<int32_t>()) {
            numeric = *i;
        } else if (const uint32_t *u = value.GetAsConst<uint32_t>()) {
            numeric = *u;
        } else if (const int64_t *i = value.GetAsConst<int64_t>()) {
            numeric = static_cast<double>(*i);
        } else if (const uint64_t *u = value.GetAsConst<uint64_t>()) {
            numeric = static_cast<double>(*u);
        } else {
            return value;
        }
        const double original = numeric;
        if (!ClampAndStep(control, numeric)) {
            return {};
        }
        if (numeric == original && value.Info()->registeredId == type->registeredId) {
            return value;
        }
        return MakeNumber(type, numeric);
    }

    std::string FormatPropertyValue(const PropertyDescriptor &descriptor, const EditorControl &control)
    {
        const Any         value = descriptor.GetValue();
        const TypeInfoRT *info  = value.Info();
        if (info == nullptr || info->staticInfo == nullptr || value.Data() == nullptr) {
            return {};
        }
        if (info->staticInfo->isEnum) {
            int64_t  rawSigned   = 0;
            uint64_t rawUnsigned = 0;
            if (value.TryReadEnumInt64(rawSigned) && value.TryReadEnumUint64(rawUnsigned)) {
                if (const TypeNode *node = GetTypeNode(info)) {
                    if (const auto iter = node->enums.find(rawUnsigned); iter != node->enums.end()) {
                        return std::string(iter->second);
                    }
                    if (const auto iter = node->enums.find(static_cast<uint64_t>(rawSigned)); iter != node->enums.end()) {
                        return std::string(iter->second);
                    }
                }
                return std::to_string(rawSigned);
            }
            return {};
        }
        if (info->staticInfo->primitiveKind == PrimitiveKind::BOOL) {
            const bool *b = value.GetAsConst<bool>();
            return (b != nullptr && *b) ? "true" : "false";
        }
        if (detail::SameTypeInfo(info, TypeInfo<std::string>::RtInfo())) {
            const std::string *s = value.GetAsConst<std::string>();
            return s != nullptr ? *s : std::string();
        }
        char       buffer[64] = {0};
        const int  decimals   = DecimalsForControl(control);
        const bool scientific = control.editorHint == "scientific";
        switch (info->staticInfo->primitiveKind) {
        case PrimitiveKind::FLOAT:
            std::snprintf(buffer, sizeof(buffer), scientific ? "%.*e" : "%.*f", scientific ? std::numeric_limits<float>::max_digits10 - 1 : decimals,
                          static_cast<double>(*static_cast<const float *>(value.Data())));
            break;
        case PrimitiveKind::DOUBLE:
            std::snprintf(buffer, sizeof(buffer), scientific ? "%.*e" : "%.*f", scientific ? std::numeric_limits<double>::max_digits10 - 1 : decimals,
                          *static_cast<const double *>(value.Data()));
            break;
        case PrimitiveKind::INT8:
            std::snprintf(buffer, sizeof(buffer), "%d", static_cast<int>(*static_cast<const int8_t *>(value.Data())));
            break;
        case PrimitiveKind::UINT8:
            std::snprintf(buffer, sizeof(buffer), "%u", static_cast<unsigned>(*static_cast<const uint8_t *>(value.Data())));
            break;
        case PrimitiveKind::INT16:
            std::snprintf(buffer, sizeof(buffer), "%d", static_cast<int>(*static_cast<const int16_t *>(value.Data())));
            break;
        case PrimitiveKind::UINT16:
            std::snprintf(buffer, sizeof(buffer), "%u", static_cast<unsigned>(*static_cast<const uint16_t *>(value.Data())));
            break;
        case PrimitiveKind::INT32:
            std::snprintf(buffer, sizeof(buffer), "%d", *static_cast<const int32_t *>(value.Data()));
            break;
        case PrimitiveKind::UINT32:
            std::snprintf(buffer, sizeof(buffer), "%u", *static_cast<const uint32_t *>(value.Data()));
            break;
        case PrimitiveKind::INT64:
            std::snprintf(buffer, sizeof(buffer), "%lld", static_cast<long long>(*static_cast<const int64_t *>(value.Data())));
            break;
        case PrimitiveKind::UINT64:
            std::snprintf(buffer, sizeof(buffer), "%llu", static_cast<unsigned long long>(*static_cast<const uint64_t *>(value.Data())));
            break;
        case PrimitiveKind::NONE:
        case PrimitiveKind::BOOL:
        case PrimitiveKind::CHAR:
        case PrimitiveKind::END:
        default:
            return info->name.empty() ? std::string("<value>") : std::string(info->name);
        }
        return buffer;
    }

} // namespace sky::editor
