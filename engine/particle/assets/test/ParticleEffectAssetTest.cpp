#include <core/archive/MemoryStreamArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <gtest/gtest.h>
#include <particle/ParticleCompiler.h>
#include <particle/ParticleState.h>
#include <particle/assets/ParticleEffectAsset.h>
#include <particle/assets/ParticleReflectJson.h>
#include <particle/assets/ParticleReflection.h>

using namespace sky;
using namespace sky::particle;

namespace {
    class ParticleAssetsTestEnvironment final : public testing::Environment {
    public:
        void SetUp() override
        {
            ASSERT_TRUE(RegisterParticleAssets(SerializationContext::Get()));
        }
    };
    const auto *gParticleAssetsEnv = testing::AddGlobalTestEnvironment(new ParticleAssetsTestEnvironment());

    ParticleSystemDesc MakeMultiEmitterSystem()
    {
        ParticleSystemDesc system;
        system.settings.fixedBounds = {{-4.f, -2.f, -4.f}, {4.f, 8.f, 4.f}};
        system.userParameters.push_back(
            ParticleUserParamDesc{Name("wind"), ParticleUserParamType::VEC3, 0.f, {2.f, 0.f, -1.f}, Color{1.f, 1.f, 1.f, 1.f}, false});
        system.userParameters.push_back(
            ParticleUserParamDesc{Name("intensity"), ParticleUserParamType::FLOAT, 1.5f, Vector3{0.f, 0.f, 0.f}, Color{1.f, 1.f, 1.f, 1.f}, false});

        auto sparks      = MakeParticleEmitterPreset(ParticlePresetKind::SPARKS, Name("sparks"));
        sparks.simTarget = ParticleSimTarget::GPU;
        sparks.simSpace  = ParticleSimSpace::LOCAL;
        sparks.capacity  = 256u;

        WindForceOp wind;
        wind.velocity.mode       = ParticleParamMode::USER_PARAM;
        wind.velocity.userParam  = Name("wind");
        sparks.solverUpdate.push_back(ParticleStageOpNode{Name("wind"), true, wind});

        if (!sparks.renderers.empty()) {
            auto &sprite           = std::get<SpriteRendererConfig>(sparks.renderers.front().payload);
            sprite.texture         = Uuid::CreateFromString("00000000-0000-0000-0000-000000000002");
            sprite.velocityStretch = 0.2f;
        }
        system.emitters.push_back(std::move(sparks));

        auto smoke    = MakeParticleEmitterPreset(ParticlePresetKind::SOFT_SMOKE, Name("smoke"));
        smoke.enabled = false;
        MeshRendererConfig meshR;
        meshR.primitive = ParticleMeshPrimitive::PYRAMID;
        meshR.mesh      = Uuid::CreateFromString("00000000-0000-0000-0000-000000000003");
        smoke.renderers.push_back(ParticleRendererNode{Name("shard"), true, meshR});
        system.emitters.front().subEmitters.push_back(ParticleSubEmitterRule{Name("smoke"), ParticleEventTrigger::ON_DEATH, 2u, 0.75f, 0.5f, true, 0.f});
        system.emitters.push_back(std::move(smoke));
        return system;
    }

    ParticleEffectAssetData MakeAssetData()
    {
        const auto              compiled = CompileParticleSystem(MakeMultiEmitterSystem());
        ParticleEffectAssetData data;
        data.sourceHash = 0x1122334455667788ull;
        data.system     = compiled.system;
        data.valid      = compiled.succeeded;
        return data;
    }
} // namespace

TEST(ParticleReflection, RegistersParticleStateAllOpsRenderersAndEnums)
{
    auto *ctx = SerializationContext::Get();
    ASSERT_NE(ctx, nullptr);

    const auto *stateNode = ctx->FindTypeById(TypeInfo<ParticleState>::RegisteredId());
    ASSERT_NE(stateNode, nullptr);
    EXPECT_TRUE(stateNode->registrationStatus);
    EXPECT_TRUE(stateNode->members.contains("position"));
    EXPECT_TRUE(stateNode->members.contains("velocity"));
    EXPECT_TRUE(stateNode->members.contains("age"));
    EXPECT_TRUE(stateNode->members.contains("lifetime"));
    EXPECT_TRUE(stateNode->members.contains("initialColorPacked"));

    const auto *catalog = ParticleOpCatalog::Get();
    ASSERT_NE(catalog, nullptr);
    EXPECT_EQ(catalog->AllOps().size(), static_cast<size_t>(ParticleOpCode::END));
    EXPECT_EQ(catalog->AllRenderers().size(), static_cast<size_t>(ParticleRendererType::END));

    for (uint32_t i = 0u; i < static_cast<uint32_t>(ParticleOpCode::END); ++i) {
        const auto  code  = static_cast<ParticleOpCode>(i);
        const auto *entry = catalog->FindOpByCode(code);
        ASSERT_NE(entry, nullptr) << "Missing op catalog entry for code " << i;
        EXPECT_FALSE(ParticleEnumToString(code).empty()) << "Missing ParticleOpCode enum label for code " << i;
        const auto *node = ctx->FindTypeById(entry->typeId);
        ASSERT_NE(node, nullptr);
        EXPECT_TRUE(node->registrationStatus);
        EXPECT_TRUE(node->properties.contains(static_cast<uint32_t>(ParticleMetaKey::STAGE)));
        EXPECT_TRUE(node->properties.contains(static_cast<uint32_t>(ParticleMetaKey::OP_CODE)));
        EXPECT_TRUE(node->properties.contains(static_cast<uint32_t>(ParticleMetaKey::GPU_SUPPORTED)));
    }
    EXPECT_TRUE(ParticleEnumToString(ParticleOpCode::END).empty());
    EXPECT_EQ(ParticleEnumToString(ParticleOpCode::FORCE_GRAVITY), "FORCE_GRAVITY");
    ParticleOpCode parsedOp = ParticleOpCode::EMITTER_LIFECYCLE;
    EXPECT_TRUE(ParticleStringToEnum("CONSTRAINT_PLANAR_COLLISION", parsedOp));
    EXPECT_EQ(parsedOp, ParticleOpCode::CONSTRAINT_PLANAR_COLLISION);
    EXPECT_FALSE(ParticleStringToEnum("END", parsedOp));

    for (uint32_t i = 0u; i < static_cast<uint32_t>(ParticleRendererType::END); ++i) {
        const auto  type  = static_cast<ParticleRendererType>(i);
        const auto *entry = catalog->FindRendererByType(type);
        ASSERT_NE(entry, nullptr);
        const auto *node = ctx->FindTypeById(entry->typeId);
        ASSERT_NE(node, nullptr);
        EXPECT_TRUE(node->registrationStatus);
    }

    EXPECT_EQ(ParticleEnumToString(ParticleSimTarget::GPU), "GPU");
    EXPECT_TRUE(ParticleEnumToString(ParticleSimTarget::END).empty());
    ParticleSimTarget parsed = ParticleSimTarget::CPU;
    EXPECT_TRUE(ParticleStringToEnum("GPU", parsed));
    EXPECT_EQ(parsed, ParticleSimTarget::GPU);
    EXPECT_FALSE(ParticleStringToEnum("END", parsed));
    EXPECT_FALSE(ParticleStringToEnum("INVALID", parsed));
}

TEST(ParticleReflectJson, RoundTripsMultiEmitterSystemAndPatchesNodes)
{
    const auto  original = MakeMultiEmitterSystem();
    std::string json;
    std::string error;
    ASSERT_TRUE(WriteParticleSystemJson(original, json, error)) << error;
    EXPECT_FALSE(json.empty());

    ParticleSystemDesc decoded;
    ASSERT_TRUE(ParseParticleSystemJson(json, decoded, error)) << error;
    ASSERT_EQ(decoded.emitters.size(), 2u);
    EXPECT_EQ(decoded.emitters[0].name.GetStr(), "sparks");
    EXPECT_EQ(decoded.emitters[0].simTarget, ParticleSimTarget::GPU);
    EXPECT_EQ(decoded.emitters[0].simSpace, ParticleSimSpace::LOCAL);
    EXPECT_EQ(decoded.emitters[1].name.GetStr(), "smoke");
    EXPECT_FALSE(decoded.emitters[1].enabled);
    ASSERT_EQ(decoded.userParameters.size(), 2u);
    EXPECT_EQ(decoded.userParameters[0].name.GetStr(), "wind");

    const auto c1 = CompileParticleSystem(original);
    const auto c2 = CompileParticleSystem(decoded);
    ASSERT_TRUE(c1.succeeded);
    ASSERT_TRUE(c2.succeeded);
    EXPECT_EQ(c1.system.hash, c2.system.hash);

    // Patch op node outer fields & payload params, plus renderer node via reflection.
    auto &node = decoded.emitters[0].solverUpdate.front();
    ASSERT_TRUE(PatchReflectedJson(node, R"({"enabled": false})", error)) << error;
    EXPECT_FALSE(node.enabled);
    ASSERT_TRUE(PatchParticleOpNodeJson(node, R"({"acceleration": [0.0, -20.0, 0.0]})", error)) << error;
    EXPECT_FLOAT_EQ(std::get<GravityForceOp>(node.payload).acceleration.constant.y, -20.f);

    auto &rNode = decoded.emitters[0].renderers.front();
    ASSERT_TRUE(PatchParticleRendererNodeJson(rNode, R"({"velocityStretch": 0.45, "blend": "ALPHA"})", error)) << error;
    const auto &sprite = std::get<SpriteRendererConfig>(rNode.payload);
    EXPECT_FLOAT_EQ(sprite.velocityStretch, 0.45f);
    EXPECT_EQ(sprite.blend, ParticleBlendMode::ALPHA);

    // Reject out-of-range, invalid enum, and renderer type mutation in patch mode without corrupting target.
    EXPECT_FALSE(PatchParticleRendererNodeJson(rNode, R"({"velocityStretch": -5.0})", error));
    EXPECT_FLOAT_EQ(std::get<SpriteRendererConfig>(rNode.payload).velocityStretch, 0.45f);
    EXPECT_FALSE(PatchParticleRendererNodeJson(rNode, R"({"blend": "NOT_A_BLEND"})", error));
    EXPECT_EQ(std::get<SpriteRendererConfig>(rNode.payload).blend, ParticleBlendMode::ALPHA);
    EXPECT_FALSE(PatchReflectedJson(rNode, R"({"type": "RibbonRendererConfig"})", error));

    // Vec3Param compact CURVE JSON round-trip.
    Vec3Param vecCurve;
    vecCurve.mode       = ParticleParamMode::CURVE;
    vecCurve.curve.keys = {{0.f, {1.f, 2.f, 3.f}}, {1.f, {4.f, 5.f, 6.f}}};
    std::string vecJson;
    ASSERT_TRUE(WriteReflectedJson(vecCurve, vecJson, error)) << error;
    Vec3Param vecDecoded;
    ASSERT_TRUE(ReadReflectedJson(vecJson, vecDecoded, error)) << error;
    EXPECT_EQ(vecDecoded.mode, ParticleParamMode::CURVE);
    ASSERT_EQ(vecDecoded.curve.keys.size(), 2u);
    EXPECT_FLOAT_EQ(vecDecoded.curve.keys[1].value.z, 6.f);
}

TEST(ParticleEffectAsset, BinaryRoundTripPreservesCompiledSystemAndParamBlocks)
{
    const auto source = MakeAssetData();
    ASSERT_TRUE(source.IsLoadValid());

    OMemoryArchive      output;
    BinaryOutputArchive writer(output);
    source.Save(writer);
    ASSERT_TRUE(writer.IsValid());

    IMemoryArchive          input(output.Data(), output.Size());
    BinaryInputArchive      reader(input);
    ParticleEffectAssetData decoded;
    decoded.Load(reader);
    ASSERT_TRUE(decoded.IsLoadValid());
    EXPECT_EQ(decoded.sourceHash, source.sourceHash);
    EXPECT_EQ(decoded.system.hash, source.system.hash);
    ASSERT_EQ(decoded.system.emitters.size(), 2u);

    const auto &srcE = source.system.emitters[0];
    const auto &dstE = decoded.system.emitters[0];
    EXPECT_EQ(dstE.hash, srcE.hash);
    EXPECT_EQ(dstE.name.GetStr(), "sparks");
    EXPECT_EQ(dstE.simTarget, ParticleSimTarget::GPU);
    EXPECT_EQ(dstE.simSpace, ParticleSimSpace::LOCAL);
    EXPECT_EQ(dstE.opStream.size(), srcE.opStream.size());
    EXPECT_EQ(dstE.paramArena.size(), srcE.paramArena.size());
    EXPECT_EQ(dstE.dynamicBindings.size(), srcE.dynamicBindings.size());
    EXPECT_EQ(dstE.lutAtlas.texels.size(), srcE.lutAtlas.texels.size());
    ASSERT_EQ(dstE.renderers.size(), 1u);
    EXPECT_EQ(dstE.renderers[0].texture.ToString(), "00000000-0000-0000-0000-000000000002");
    EXPECT_EQ(dstE.renderers[0].paramBlock.size(), srcE.renderers[0].paramBlock.size());
    ASSERT_EQ(dstE.subEmitters.size(), 1u);
    EXPECT_EQ(dstE.subEmitters[0].trigger, ParticleEventTrigger::ON_DEATH);
    EXPECT_EQ(dstE.subEmitters[0].targetEmitterIndex, 1u);
    EXPECT_EQ(dstE.subEmitters[0].spawnCount, 2u);
    ASSERT_EQ(decoded.system.emitters[1].renderers.size(), 2u);
    EXPECT_EQ(decoded.system.emitters[1].renderers[1].type, ParticleRendererType::MESH);
    EXPECT_EQ(decoded.system.emitters[1].renderers[1].mesh.ToString(), "00000000-0000-0000-0000-000000000003");
}

TEST(ParticleEffectAsset, RejectsTruncatedLegacyAndCorruptedProducts)
{
    const auto          source = MakeAssetData();
    OMemoryArchive      output;
    BinaryOutputArchive writer(output);
    source.Save(writer);

    IMemoryArchive          shortInput(output.Data(), output.Size() - 4u);
    BinaryInputArchive      shortReader(shortInput);
    ParticleEffectAssetData decoded;
    decoded.Load(shortReader);
    EXPECT_FALSE(decoded.IsLoadValid());
    EXPECT_TRUE(decoded.system.emitters.empty());

    // Legacy v2/v4 header must be rejected.
    OMemoryArchive      legacyOut;
    BinaryOutputArchive legacyWriter(legacyOut);
    legacyWriter.SaveValue(uint32_t{0x50454350u});
    legacyWriter.SaveValue(uint32_t{4u});
    legacyWriter.SaveValue(uint32_t{1u});
    IMemoryArchive     legacyIn(legacyOut.Data(), legacyOut.Size());
    BinaryInputArchive legacyReader(legacyIn);
    decoded.Load(legacyReader);
    EXPECT_FALSE(decoded.IsLoadValid());

    // Corrupted hash must be rejected, invalidate archive, and preserve an already-valid destination object.
    ParticleEffectAssetData preserved;
    {
        IMemoryArchive     goodIn(output.Data(), output.Size());
        BinaryInputArchive goodReader(goodIn);
        preserved.Load(goodReader);
        ASSERT_TRUE(preserved.IsLoadValid());
        ASSERT_TRUE(goodReader.IsValid());
    }
    const uint64_t validHash = preserved.system.hash;

    auto badHash                     = source;
    badHash.system.emitters[0].hash ^= 0x1234ull;
    OMemoryArchive      badOut;
    BinaryOutputArchive badWriter(badOut);
    badHash.Save(badWriter);
    IMemoryArchive     badIn(badOut.Data(), badOut.Size());
    BinaryInputArchive badReader(badIn);
    preserved.Load(badReader);
    EXPECT_FALSE(badReader.IsValid());
    EXPECT_TRUE(preserved.IsLoadValid());
    EXPECT_EQ(preserved.system.hash, validHash);

    // Invalid userParam enum (END, END+1, UINT32_MAX) must be rejected before narrowing without clobbering output.
    for (const uint32_t badEnum : {static_cast<uint32_t>(ParticleUserParamType::END), static_cast<uint32_t>(ParticleUserParamType::END) + 1u,
                                   0x100u, UINT32_MAX}) {
        OMemoryArchive      enumOut;
        BinaryOutputArchive ew(enumOut);
        ew.SaveValue(uint32_t{0x50454350u});
        ew.SaveValue(uint32_t{7u});
        ew.SaveValue(uint32_t{1u});
        ew.SaveValue(uint64_t{0u});
        ew.SaveValue(uint32_t{1u});
        ew.SaveValue(uint64_t{1u});
        for (int i = 0; i < 10; ++i)
            ew.SaveValue(0.f);
        ew.SaveValue(uint32_t{1u});
        ew.SaveValue(std::string("badParam"));
        ew.SaveValue(badEnum);
        ew.SaveValue(0.f);
        for (int i = 0; i < 7; ++i)
            ew.SaveValue(0.f);
        ew.SaveValue(false);
        ew.SaveValue(uint32_t{0u});
        IMemoryArchive     enumIn(enumOut.Data(), enumOut.Size());
        BinaryInputArchive enumReader(enumIn);
        preserved.Load(enumReader);
        EXPECT_FALSE(enumReader.IsValid());
        EXPECT_TRUE(preserved.IsLoadValid());
        EXPECT_EQ(preserved.system.hash, validHash);
    }
}
