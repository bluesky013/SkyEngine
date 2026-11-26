#pragma once

#include <animation/IAnimationSkeletonSource.h>

#include <memory>

namespace sky::aurora {
    std::unique_ptr<IAnimationSkeletonSource> CreateAnimationSkeletonSource();
}
