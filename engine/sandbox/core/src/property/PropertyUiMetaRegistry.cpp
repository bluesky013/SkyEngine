#include <editor/core/property/PropertyUiMetaRegistry.h>

namespace sky::editor {

    void ApplyPropertyUiMeta(PropertyAttributes &attrs, const PropertyUiMeta &overlay)
    {
        if (overlay.visible.has_value()) {
            attrs.visible = *overlay.visible;
        }
        if (overlay.readOnly.has_value()) {
            attrs.readOnly = *overlay.readOnly;
        }
        if (overlay.multiline.has_value()) {
            attrs.multiline = *overlay.multiline;
        }
        if (overlay.enumFlags.has_value()) {
            attrs.enumFlags = *overlay.enumFlags;
        }
        if (overlay.label.has_value()) {
            attrs.label = *overlay.label;
        }
        if (overlay.tooltip.has_value()) {
            attrs.tooltip = *overlay.tooltip;
        }
        if (overlay.category.has_value()) {
            attrs.category = *overlay.category;
        }
        if (overlay.editorHint.has_value()) {
            attrs.editorHint = *overlay.editorHint;
        }
        if (overlay.assetType.has_value()) {
            attrs.assetType = *overlay.assetType;
        }
        if (overlay.colorSpace.has_value()) {
            attrs.colorSpace = *overlay.colorSpace;
        }
        if (overlay.order.has_value()) {
            attrs.order    = *overlay.order;
            attrs.hasOrder = true;
        }
        if (overlay.rangeMin.has_value()) {
            attrs.rangeMin    = *overlay.rangeMin;
            attrs.hasRangeMin = true;
        }
        if (overlay.rangeMax.has_value()) {
            attrs.rangeMax    = *overlay.rangeMax;
            attrs.hasRangeMax = true;
        }
        if (overlay.rangeStep.has_value()) {
            attrs.rangeStep = *overlay.rangeStep;
        }
        if (overlay.kindOverride.has_value()) {
            attrs.kindOverride    = *overlay.kindOverride;
            attrs.hasKindOverride = true;
        }
    }

    void PropertyUiMetaRegistry::Register(const Uuid &typeId, std::string memberName, PropertyUiMeta meta)
    {
        if (!typeId || memberName.empty()) {
            return;
        }
        entries[typeId][std::move(memberName)] = std::move(meta);
    }

    bool PropertyUiMetaRegistry::Unregister(const Uuid &typeId, std::string_view memberName)
    {
        const auto typeIt = entries.find(typeId);
        if (typeIt == entries.end()) {
            return false;
        }
        const auto memberIt = typeIt->second.find(std::string(memberName));
        if (memberIt == typeIt->second.end()) {
            return false;
        }
        typeIt->second.erase(memberIt);
        if (typeIt->second.empty()) {
            entries.erase(typeIt);
        }
        return true;
    }

    void PropertyUiMetaRegistry::UnregisterType(const Uuid &typeId)
    {
        entries.erase(typeId);
    }

    const PropertyUiMeta *PropertyUiMetaRegistry::Find(const Uuid &typeId, std::string_view memberName) const
    {
        if (!typeId || memberName.empty()) {
            return nullptr;
        }
        const auto typeIt = entries.find(typeId);
        if (typeIt == entries.end()) {
            return nullptr;
        }
        const auto memberIt = typeIt->second.find(std::string(memberName));
        return memberIt == typeIt->second.end() ? nullptr : &memberIt->second;
    }

} // namespace sky::editor
