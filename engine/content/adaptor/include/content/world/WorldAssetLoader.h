#pragma once

#include <framework/world/IWorldAssetLoader.h>

#include <memory>

namespace sky::content {
    std::unique_ptr<IWorldAssetLoader> CreateWorldAssetLoader();
} // namespace sky::content
