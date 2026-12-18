#include <content/scene/SceneTypes.h>

#include <core/hash/Sha256.h>

#include <cctype>
#include <cstring>
#include <span>

namespace sky::scene {

    Uuid DeriveDeterministicPrimUuid(std::string_view canonicalPrimPath)
    {
        std::string material = "sky:scene:prim:";
        material.append(canonicalPrimPath);
        const auto digest = Sha256(std::span<const uint8_t>(reinterpret_cast<const uint8_t *>(material.data()), material.size()));
        Uuid       out;
        std::memcpy(out.data, digest.data(), sizeof(out.data));
        out.data[6] = static_cast<uint8_t>((out.data[6] & 0x0FU) | 0x50U);
        out.data[8] = static_cast<uint8_t>((out.data[8] & 0x3FU) | 0x80U);
        return out;
    }

    std::string SanitizePrimName(std::string_view name)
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

    bool IsValidPrimPath(std::string_view path)
    {
        if (path.size() < 2 || path.front() != '/' || path.back() == '/') {
            return false;
        }
        size_t pos = 1;
        while (pos < path.size()) {
            const size_t slash = path.find('/', pos);
            const size_t end   = (slash == std::string_view::npos) ? path.size() : slash;
            if (end <= pos) {
                return false;
            }
            const std::string_view seg = path.substr(pos, end - pos);
            const unsigned char    first = static_cast<unsigned char>(seg.front());
            if (!(std::isalpha(first) || first == '_')) {
                return false;
            }
            for (const unsigned char c : seg) {
                if (!(std::isalnum(c) || c == '_')) {
                    return false;
                }
            }
            if (slash == std::string_view::npos) {
                break;
            }
            pos = slash + 1;
        }
        return true;
    }

    std::string ParentPrimPath(std::string_view path)
    {
        const size_t slash = path.rfind('/');
        if (slash == std::string_view::npos || slash == 0) {
            return {};
        }
        return std::string(path.substr(0, slash));
    }

    std::string PrimLeafName(std::string_view path)
    {
        const size_t slash = path.rfind('/');
        if (slash == std::string_view::npos || slash + 1 >= path.size()) {
            return {};
        }
        return std::string(path.substr(slash + 1));
    }

    std::string JoinPrimPath(std::string_view parent, std::string_view childName)
    {
        if (childName.empty()) {
            return {};
        }
        if (parent.empty() || parent == "/") {
            return "/" + std::string(childName);
        }
        return std::string(parent) + "/" + std::string(childName);
    }

    bool IsPrimPathDescendantOf(std::string_view path, std::string_view ancestor)
    {
        if (ancestor.empty() || path.size() <= ancestor.size()) {
            return false;
        }
        return path.compare(0, ancestor.size(), ancestor) == 0 && path[ancestor.size()] == '/';
    }

    const char *LayerRoleName(LayerRole role)
    {
        switch (role) {
        case LayerRole::ASSEMBLY: return "assembly";
        case LayerRole::SUBLAYER: return "sublayer";
        case LayerRole::PREFAB: return "prefab";
        default: return "";
        }
    }

    bool ParseLayerRole(std::string_view text, LayerRole &out)
    {
        if (text == "assembly") {
            out = LayerRole::ASSEMBLY;
            return true;
        }
        if (text == "sublayer") {
            out = LayerRole::SUBLAYER;
            return true;
        }
        if (text == "prefab") {
            out = LayerRole::PREFAB;
            return true;
        }
        return false;
    }

    const char *PrimSpecifierName(PrimSpecifier spec)
    {
        switch (spec) {
        case PrimSpecifier::DEF: return "def";
        case PrimSpecifier::OVER: return "over";
        default: return "";
        }
    }

    bool ParsePrimSpecifier(std::string_view text, PrimSpecifier &out)
    {
        if (text == "def") {
            out = PrimSpecifier::DEF;
            return true;
        }
        if (text == "over") {
            out = PrimSpecifier::OVER;
            return true;
        }
        return false;
    }

    const char *SceneCellInitialTargetName(SceneCellInitialTarget target)
    {
        switch (target) {
        case SceneCellInitialTarget::UNLOADED: return "unloaded";
        case SceneCellInitialTarget::READY: return "ready";
        case SceneCellInitialTarget::ACTIVE: return "active";
        default: return "";
        }
    }

    bool ParseSceneCellInitialTarget(std::string_view text, SceneCellInitialTarget &out)
    {
        if (text == "unloaded") {
            out = SceneCellInitialTarget::UNLOADED;
            return true;
        }
        if (text == "ready") {
            out = SceneCellInitialTarget::READY;
            return true;
        }
        if (text == "active") {
            out = SceneCellInitialTarget::ACTIVE;
            return true;
        }
        return false;
    }

} // namespace sky::scene
