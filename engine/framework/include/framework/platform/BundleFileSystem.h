//
// Bundle filesystem selection: native directory (loose) or .pkg volumes.
//

#pragma once

#include <core/file/FileSystem.h>

namespace sky {

    // Returns `base` when no pkg manifest exists; mounts all volumes or returns nullptr on error.
    FileSystemPtr CreateBundleFileSystem(const FileSystemPtr &base);

} // namespace sky
