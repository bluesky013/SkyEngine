#include <framework/asset/AssetProductBundle.h>

namespace sky {
    FilePtr AssetProductBundle::OpenFile(const Uuid &uuid) const
    {
        return (uuid && fs) ? fs->OpenFile(ProductFilePath(uuid)) : FilePtr{};
    }
} // namespace sky
