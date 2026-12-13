//
// SlangFileSystemAdapter: bridges an aurora::ShaderFileSystem to Slang's
// ISlangFileSystem so that #include resolves against virtual files (top
// priority) then mounted search paths.
//

#pragma once

#include <string>
#include <vector>

struct ISlangFileSystem;

namespace sky::aurora {

    class ShaderFileSystem;

    // Create a Slang ISlangFileSystem over the given ShaderFileSystem.
    // Caller owns the returned interface and must release() it.
    // When recordedPaths is non-null, every successfully loaded logical path is appended.
    ISlangFileSystem *CreateSlangFileSystem(ShaderFileSystem *fs, std::vector<std::string> *recordedPaths = nullptr);

} // namespace sky::aurora
