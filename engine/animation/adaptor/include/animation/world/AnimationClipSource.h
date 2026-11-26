#pragma once
#include <animation/IAnimationClipSource.h>
#include <memory>
namespace sky::content {
    std::unique_ptr<IAnimationClipSource> CreateAnimationClipSource();
}
