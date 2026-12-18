#pragma once

#include <animation/IAnimationClipSource.h>

#include <memory>

namespace sky::animation {

    std::unique_ptr<IAnimationClipSource> CreateAnimationClipSource();

} // namespace sky::animation
