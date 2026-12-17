//
// Device-free metadata tests for Buffer, RenderGeometry, Texture, and TextureLinearAllocator.
//

#include <aurora/resource/Buffer.h>
#include <aurora/resource/RenderGeometry.h>
#include <aurora/resource/Texture.h>
#include <aurora/resource/TextureAtlas.h>
#include <gtest/gtest.h>

#include <memory>

using namespace sky::aurora;

TEST(BufferResourceTest, ConcreteTypeUsage)
{
    VertexBuffer vb;
    vb.Init(nullptr, 256);
    EXPECT_TRUE(vb.GetUsage().TestBit(BufferUsageFlagBit::VERTEX));

    IndexBuffer ib;
    ib.Init(nullptr, 256);
    EXPECT_TRUE(ib.GetUsage().TestBit(BufferUsageFlagBit::INDEX));

    UniformBuffer ub;
    ub.Init(nullptr, 256);
    EXPECT_TRUE(ub.GetUsage().TestBit(BufferUsageFlagBit::UNIFORM));

    StorageBuffer sb;
    sb.Init(nullptr, 256);
    EXPECT_TRUE(sb.GetUsage().TestBit(BufferUsageFlagBit::STORAGE));
    EXPECT_TRUE(sb.GetUsage().TestBit(BufferUsageFlagBit::VERTEX));
    EXPECT_TRUE(sb.GetUsage().TestBit(BufferUsageFlagBit::INDEX));
    EXPECT_TRUE(sb.GetUsage().TestBit(BufferUsageFlagBit::INDIRECT));
}

TEST(BufferResourceTest, ConcreteTypes)
{
    VertexBuffer  vb;
    IndexBuffer   ib;
    UniformBuffer ub;
    StorageBuffer sb;

    VertexLayout layout;
    layout.stride = 32;
    layout.semantics.Set(VertexSemantic::POSITION);
    vb.SetLayout(layout);
    EXPECT_EQ(vb.GetLayout().stride, 32u);

    ib.SetIndexType(IndexType::U32);
    EXPECT_EQ(ib.GetIndexType(), IndexType::U32);

    EXPECT_FALSE(vb.IsCreated());
    EXPECT_EQ(vb.GetBuffer(), nullptr);
    EXPECT_EQ(sb.AsVertex(0), nullptr);
}

TEST(RenderGeometryTest, CompositeMetadata)
{
    auto         vb = std::make_unique<VertexBuffer>();
    VertexLayout layout;
    layout.stride = 32;
    layout.semantics.Set(VertexSemantic::POSITION);
    layout.semantics.Set(VertexSemantic::NORMAL);
    vb->SetLayout(layout);

    auto ib = std::make_unique<IndexBuffer>();
    ib->SetIndexType(IndexType::U32);

    RenderGeometry geo(sky::Name("geo"));
    geo.AddVertexStream(std::move(vb));
    geo.SetIndexBuffer(std::move(ib));
    geo.SetLocalBounds(sky::BoundingBoxSphere::FromMinMax(sky::VEC3_ZERO, sky::VEC3_ONE));

    ASSERT_EQ(geo.GetVertexStreams().size(), 1u);
    EXPECT_EQ(geo.GetVertexStreams()[0]->GetLayout().stride, 32u);
    EXPECT_TRUE(geo.GetVertexStreams()[0]->GetLayout().semantics.Test(VertexSemantic::POSITION));
    EXPECT_NE(geo.GetIndexBuffer(), nullptr);
    EXPECT_EQ(geo.GetIndexBuffer()->GetIndexType(), IndexType::U32);
    EXPECT_EQ(geo.GetLocalBounds().Max().x, 1.0f);
    EXPECT_EQ(geo.GetName(), sky::Name("geo"));
}

TEST(TextureResourceTest, DimensionDefaults)
{
    Texture2D tex2d;
    tex2d.Init(nullptr, PixelFormat::RGBA8_UNORM, {64, 32});
    EXPECT_EQ(tex2d.GetDescriptor().imageType, ImageType::IMAGE_2D);
    EXPECT_EQ(tex2d.GetArrayLayers(), 1u);
    EXPECT_EQ(tex2d.GetExtent().width, 64u);
    EXPECT_EQ(tex2d.GetExtent().height, 32u);
    EXPECT_EQ(tex2d.GetFormat(), PixelFormat::RGBA8_UNORM);

    TextureCube cube;
    cube.Init(nullptr, PixelFormat::RGBA8_UNORM, {64, 64});
    EXPECT_EQ(cube.GetArrayLayers(), 6u);
    EXPECT_TRUE(cube.GetDescriptor().viewUsage.TestBit(ImageViewUsageFlagBit::CUBE_MAP_COMPATIBLE));

    Texture2DArray array;
    array.Init(nullptr, PixelFormat::RGBA8_UNORM, {64, 64}, 8);
    EXPECT_EQ(array.GetArrayLayers(), 8u);

    Texture3D tex3d;
    tex3d.Init(nullptr, PixelFormat::RGBA8_UNORM, {16, 16, 4});
    EXPECT_EQ(tex3d.GetDescriptor().imageType, ImageType::IMAGE_3D);
    EXPECT_EQ(tex3d.GetExtent().depth, 4u);
    EXPECT_EQ(tex3d.GetArrayLayers(), 1u);
}

TEST(TextureResourceTest, TextureLinearAllocatorPack)
{
    TextureLinearAllocator allocator(64, 64);

    auto p1 = allocator.Allocate(32, 32);
    ASSERT_TRUE(p1.first);
    EXPECT_EQ(p1.second.x, 0u);
    EXPECT_EQ(p1.second.y, 0u);

    auto p2 = allocator.Allocate(32, 32);
    ASSERT_TRUE(p2.first);
    EXPECT_EQ(p2.second.x, 32u);
    EXPECT_EQ(p2.second.y, 0u);

    auto p3 = allocator.Allocate(32, 32);
    ASSERT_TRUE(p3.first);
    EXPECT_EQ(p3.second.x, 0u);
    EXPECT_EQ(p3.second.y, 32u);

    auto p4 = allocator.Allocate(32, 32);
    ASSERT_TRUE(p4.first);

    auto p5 = allocator.Allocate(32, 32);
    EXPECT_FALSE(p5.first);
}
