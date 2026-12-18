//
// CPU reflection validation against shared RgBlockDesc declarations.
//

#include "GlobalBlock.h"

#include <aurora/pipeline/ReflectionValidation.h>
#include <aurora/shader/ShaderCompilerSlang.h>
#include <aurora/shader/ShaderFileSystem.h>
#include <gtest/gtest.h>

using namespace sky;
using namespace sky::aurora;

TEST(ReflectionValidation, Match)
{
    RgBlockDesc desc{};
    desc.set       = 0;
    desc.binding   = 0;
    desc.blockName = Name("Global");
    desc.kind      = RgBlockKind::CBUFFER;
    desc.fields    = {{RgFieldType::MAT4, Name("ViewProj")}};

    ShaderReflection refl{};
    ShaderResource   res{};
    res.name    = "Global";
    res.set     = 0;
    res.binding = 0;
    res.type    = ShaderResourceType::UNIFORM_BUFFER;
    refl.resources.push_back(res);

    EXPECT_TRUE(ValidateBlockAgainstReflection(desc, refl).empty());
}

TEST(ReflectionValidation, Mismatch)
{
    RgBlockDesc desc{};
    desc.set       = 0;
    desc.binding   = 0;
    desc.blockName = Name("Global");
    desc.kind      = RgBlockKind::CBUFFER;

    ShaderReflection refl{};
    ShaderResource   res{};
    res.name    = "Global";
    res.set     = 0;
    res.binding = 0;
    res.type    = ShaderResourceType::SAMPLED_IMAGE; // wrong type
    refl.resources.push_back(res);

    EXPECT_FALSE(ValidateBlockAgainstReflection(desc, refl).empty());

    // not present at all
    ShaderReflection empty{};
    EXPECT_FALSE(ValidateBlockAgainstReflection(desc, empty).empty());
}

TEST(ReflectionValidation, SharedBlockDescMatchesReflection)
{
    const char *shader = R"(
#include <aurora/pipeline/GlobalBlock.slangh>
[shader("fragment")]
float4 mainFS() : SV_Target { return gGlobal.frameTime; }
)";

    ShaderFileSystem files;
    files.AddSearchPath(AURORA_SHADER_ASSET_DIR);
    ShaderCompilerSlang compiler;
    ShaderCompileDesc   d{};
    d.source     = shader;
    d.entry      = "mainFS";
    d.stage      = ShaderStageFlagBit::FS;
    d.target     = ShaderTarget::SPIRV;
    d.fileSystem = &files;

    ShaderCompileResult r{};
    ASSERT_TRUE(compiler.Compile(d, r)) << r.errorInfo;

    EXPECT_TRUE(ValidateBlockAgainstReflection(shared::GetGlobalParamsBlockDesc(), r.reflection).empty());
}
