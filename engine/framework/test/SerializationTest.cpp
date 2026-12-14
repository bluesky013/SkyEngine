//
// Created by Zach Lee on 2021/12/9.
//

#include <array>
#include <core/logger/Logger.h>
#include <cstring>
#include <core/math/Color.h>
#include <core/math/Matrix4.h>
#include <core/name/Name.h>
#include <core/type/Container.h>
#include <framework/serialization/BinaryArchive.h>
#include <framework/serialization/JsonArchive.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/serialization/SerializationUtil.h>
#include <gtest/gtest.h>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <thread>
#include <unordered_map>

using namespace sky;

static const char *TAG = "SerializationTest";

struct TestMember {
    float a;
    float b;
};

struct TestReflect {
    uint32_t        a;
    float           b;
    uint32_t       *c;
    const uint32_t *d;
    const double    e;
    static uint32_t f;
    TestMember      t;
};

uint32_t TestReflect::f = 0;

TEST(SerializationTest, TypeTest)
{
    auto context = SerializationContext::Get();
    auto testReflect = context->FindType("TestReflect");
    ASSERT_NE(testReflect, nullptr);
    ASSERT_EQ(testReflect->members.size(), 7);
    const auto &direct = testReflect->members.at("a");
    EXPECT_FALSE(direct.isStatic);
    EXPECT_FALSE(testReflect->members.at("e").isStatic);
    EXPECT_TRUE(testReflect->members.at("e").isConst);
    EXPECT_EQ(testReflect->members.at("e").addressFn, nullptr);
    EXPECT_TRUE(testReflect->members.at("f").isStatic);
    EXPECT_EQ(testReflect->members.at("f").addressFn, nullptr);
    ASSERT_NE(direct.addressFn, nullptr);
    TestReflect addressed{};
    EXPECT_EQ(direct.addressFn(&addressed), &addressed.a);
    *static_cast<uint32_t *>(direct.addressFn(&addressed)) = 19;
    EXPECT_EQ(addressed.a, 19U);

    auto testMember = context->FindType("TestMember");
    ASSERT_NE(testMember, nullptr);
    ASSERT_EQ(testMember->members.size(), 2);

    TestReflect v = {};
    auto typeId = TypeInfo<TestReflect>::RegisteredId();
    uint32_t *ptr = nullptr;
    ASSERT_EQ(SetValue(v, "a", 5u), true);
    ASSERT_EQ(SetValue(v, "b", 6.f), true);
    ASSERT_EQ(SetValue(v, "c", ptr), true);
    ASSERT_EQ(SetValue(v, "d", ptr), true);
    ASSERT_EQ(SetValue(v, "e", 7.0), false);

    ASSERT_EQ(v.a, 5u);
    ASSERT_EQ(v.b, 6.f);
    ASSERT_EQ(v.c, nullptr);

   ASSERT_EQ(*GetValueRaw(reinterpret_cast<void*>(&v), typeId, "a").GetAs<uint32_t>(), 5U);
   ASSERT_EQ(*GetValueRaw(reinterpret_cast<void*>(&v), typeId, "b").GetAs<float>(), 6.f);

    // Any stores the value by copy; keep it alive while dereferencing GetAs.
    Any        cValue = GetValueRaw(reinterpret_cast<void *>(&v), typeId, "c");
    uint32_t **vc     = cValue.GetAs<uint32_t *>();
    ASSERT_NE(vc, nullptr);
    ASSERT_EQ(*vc, nullptr);
}

namespace {
    struct DuplicateMemberBase {};
    enum class DuplicateMemberEnum : uint32_t { VALUE, END };

    struct DuplicateMemberData : DuplicateMemberBase {
        DuplicateMemberData() = default;
        explicit DuplicateMemberData(int value) : first(static_cast<uint32_t>(value))
        {
        }

        uint32_t             first     = 7;
        double               second    = 8.0;
        const uint32_t       immutable = 9;
        static uint32_t      shared;
        std::vector<int32_t> sequence;

        void SetSecond(const double &value)
        {
            second = value;
        }
        const double &GetSecond() const
        {
            return second;
        }
        double &GetMutableSecond()
        {
            return second;
        }
        void Changed()
        {
        }
        uint32_t GetFirst() const
        {
            return first;
        }
        void LoadJson(JsonInputArchive &)
        {
        }
        void SaveJson(JsonOutputArchive &) const
        {
        }
        void LoadBinary(BinaryInputArchive &)
        {
        }
        void SaveBinary(BinaryOutputArchive &) const
        {
        }
    };
    uint32_t DuplicateMemberData::shared = 0;

    void ExpectOriginalMember(const serialize::TypeMemberNode &before, const serialize::TypeMemberNode &after)
    {
        EXPECT_EQ(after.info, before.info);
        EXPECT_EQ(after.isConst, before.isConst);
        EXPECT_EQ(after.isStatic, before.isStatic);
        EXPECT_EQ(after.setterFn, before.setterFn);
        EXPECT_EQ(after.getterFn, before.getterFn);
        EXPECT_EQ(after.getterConstFn, before.getterConstFn);
        EXPECT_EQ(after.valueChangedFn, before.valueChangedFn);
        EXPECT_EQ(after.addressFn, before.addressFn);
        ASSERT_EQ(after.properties.size(), before.properties.size());
        for (const auto &[key, value] : before.properties) {
            const auto found = after.properties.find(key);
            ASSERT_NE(found, after.properties.end());
            ASSERT_NE(value.GetAsConst<uint32_t>(), nullptr);
            ASSERT_NE(found->second.GetAsConst<uint32_t>(), nullptr);
            EXPECT_EQ(*found->second.GetAsConst<uint32_t>(), *value.GetAsConst<uint32_t>());
        }
    }
} // namespace

TEST(SerializationTest, DuplicateMemberRejectsAddressOverwriteAndStopsTheDefinitionChain)
{
    TypeNode                         node;
    TypeFactory<DuplicateMemberData> owner(node);
    TypeFactory<DuplicateMemberData> sibling(node);
    auto                             first = owner.Member<&DuplicateMemberData::first>("value").Property(1U, Any(uint32_t{11}));
    ASSERT_TRUE(first.GetStatus());
    const auto  before       = node.members.at("value");
    std::string duplicateKey = "value";
    auto        rejected     = owner.Member<&DuplicateMemberData::second>(duplicateKey)
                        .Property(2U, Any(uint32_t{22}))
                        .Member<&DuplicateMemberData::sequence>("later")
                        .Property(3U, Any(uint32_t{33}));
    duplicateKey = "discarded caller storage";
    EXPECT_FALSE(rejected.GetStatus());
    EXPECT_EQ(rejected.GetStatus().code, serialize::RegistrationError::DUPLICATE_MEMBER);
    EXPECT_EQ(rejected.GetStatus().memberKey, "value");
    EXPECT_EQ(&rejected.GetStatus(), &sibling.GetStatus());
    EXPECT_FALSE(first.GetStatus());
    EXPECT_FALSE(node.registrationStatus);
    EXPECT_EQ(node.members.size(), 1U);
    ExpectOriginalMember(before, node.members.at("value"));

    first.Property(4U, Any(uint32_t{44}));
    sibling().Property(5U, Any(uint32_t{55}));
    sibling.Constructor<int>();
    EXPECT_FALSE(sibling.Base<DuplicateMemberBase>().GetStatus());
    sibling.Enum(DuplicateMemberEnum::VALUE, "rejected enum");
    EXPECT_FALSE(sibling.MemberFunction<&DuplicateMemberData::GetFirst>("rejected function").GetStatus());
    sibling.JsonLoad<&DuplicateMemberData::LoadJson>()
        .JsonSave<&DuplicateMemberData::SaveJson>()
        .BinLoad<&DuplicateMemberData::LoadBinary>()
        .BinSave<&DuplicateMemberData::SaveBinary>();
    sibling.MemberNoSetter<&DuplicateMemberData::GetMutableSecond, &DuplicateMemberData::Changed>("rejected callback")
        .Property(6U, Any(uint32_t{66}));
    sibling.Member<&DuplicateMemberData::SetSecond, &DuplicateMemberData::GetSecond>("rejected accessor");
    sibling.Member<&DuplicateMemberData::shared>("rejected static");
    EXPECT_EQ(node.members.size(), 1U);
    EXPECT_TRUE(node.properties.empty());
    EXPECT_TRUE(node.constructList.empty());
    EXPECT_EQ(node.base, nullptr);
    EXPECT_TRUE(node.enums.empty());
    EXPECT_TRUE(node.functions.empty());
    EXPECT_EQ(node.serialization.jsonLoad, nullptr);
    EXPECT_EQ(node.serialization.jsonSave, nullptr);
    EXPECT_EQ(node.serialization.binaryLoad, nullptr);
    EXPECT_EQ(node.serialization.binarySave, nullptr);
    EXPECT_EQ(sibling.GetStatus().memberKey, "value");
    ExpectOriginalMember(before, node.members.at("value"));

    DuplicateMemberData object;
    const auto         &member = node.members.at("value");
    ASSERT_NE(member.addressFn, nullptr);
    EXPECT_EQ(member.addressFn(&object), &object.first);
    *static_cast<uint32_t *>(member.addressFn(&object)) = 19;
    const uint32_t assigned                             = 23;
    ASSERT_TRUE(member.setterFn(&object, &assigned));
    EXPECT_EQ(object.first, 23U);
    EXPECT_EQ(object.second, 8.0);
}

TEST(SerializationTest, DuplicateSequenceMemberDoesNotChangeScalarMetadata)
{
    TypeNode                         node;
    TypeFactory<DuplicateMemberData> owner(node);
    owner.Member<&DuplicateMemberData::first>("value");
    const auto before   = node.members.at("value");
    const auto rejected = owner.Member<&DuplicateMemberData::sequence>("value");
    EXPECT_EQ(rejected.GetStatus().code, serialize::RegistrationError::DUPLICATE_MEMBER);
    ExpectOriginalMember(before, node.members.at("value"));
}

TEST(SerializationTest, DuplicateAccessorAndCallbackMembersPreserveEveryExistingField)
{
    TypeNode                         accessorNode;
    TypeFactory<DuplicateMemberData> accessorOwner(accessorNode);
    accessorOwner.Member<&DuplicateMemberData::SetSecond, &DuplicateMemberData::GetSecond>("value").Property(1U, Any(uint32_t{1}));
    const auto accessorBefore = accessorNode.members.at("value");
    ASSERT_EQ(accessorBefore.addressFn, nullptr);
    const auto accessorRejected = accessorOwner.Member<&DuplicateMemberData::first>("value").Property(2U, Any(uint32_t{2}));
    EXPECT_FALSE(accessorRejected.GetStatus());
    ExpectOriginalMember(accessorBefore, accessorNode.members.at("value"));

    TypeNode                         callbackNode;
    TypeFactory<DuplicateMemberData> callbackOwner(callbackNode);
    callbackOwner.MemberNoSetter<&DuplicateMemberData::GetMutableSecond, &DuplicateMemberData::Changed>("value").Property(1U, Any(uint32_t{1}));
    const auto callbackBefore = callbackNode.members.at("value");
    ASSERT_NE(callbackBefore.valueChangedFn, nullptr);
    EXPECT_FALSE(callbackBefore.isStatic);
    const auto callbackRejected =
        callbackOwner.Member<&DuplicateMemberData::SetSecond, &DuplicateMemberData::GetSecond>("value").Property(2U, Any(uint32_t{2}));
    EXPECT_FALSE(callbackRejected.GetStatus());
    ExpectOriginalMember(callbackBefore, callbackNode.members.at("value"));

    TypeNode                         directNode;
    TypeFactory<DuplicateMemberData> directOwner(directNode);
    directOwner.Member<&DuplicateMemberData::first>("value");
    const auto directBefore      = directNode.members.at("value");
    const auto callbackDuplicate = directOwner.MemberNoSetter<&DuplicateMemberData::GetMutableSecond, &DuplicateMemberData::Changed>("value");
    EXPECT_FALSE(callbackDuplicate.GetStatus());
    ExpectOriginalMember(directBefore, directNode.members.at("value"));
}

TEST(SerializationTest, DuplicateStaticAndConstMembersKeepTheirOriginalOwnership)
{
    TypeNode                         staticNode;
    TypeFactory<DuplicateMemberData> staticOwner(staticNode);
    staticOwner.Member<&DuplicateMemberData::shared>("value");
    const auto staticBefore = staticNode.members.at("value");
    ASSERT_TRUE(staticBefore.isStatic);
    const auto staticRejected = staticOwner.Member<&DuplicateMemberData::first>("value");
    EXPECT_FALSE(staticRejected.GetStatus());
    ExpectOriginalMember(staticBefore, staticNode.members.at("value"));

    TypeNode                         constNode;
    TypeFactory<DuplicateMemberData> constOwner(constNode);
    constOwner.Member<&DuplicateMemberData::immutable>("value");
    const auto constBefore = constNode.members.at("value");
    ASSERT_TRUE(constBefore.isConst);
    ASSERT_EQ(constBefore.addressFn, nullptr);
    const auto constRejected = constOwner.Member<&DuplicateMemberData::shared>("value").Property(1U, Any(uint32_t{1}));
    EXPECT_FALSE(constRejected.GetStatus());
    ExpectOriginalMember(constBefore, constNode.members.at("value"));
}

struct Ctor1 {
public:
    Ctor1(int va, float vb, double vc, bool vd) : a(va), b(vb), c(vc), d(vd)
    {
    }
    int    a;
    float  b;
    double c;
    bool   d;
};

struct Ctor2 {
    Ctor2(double va, uint64_t vb, int64_t vc, Ctor1 vd) : a(va), b(vb), c(vc), d(vd)
    {
    }
    double   a;
    uint64_t b;
    int64_t  c;
    Ctor1    d;
};

TEST(SerializationTest, ConstructorTest)
{
    {
        Any    any1 = MakeAny<Ctor1>(1, 2.f, 3.0, true);
        Ctor1 *ptr  = any1.GetAs<Ctor1>();
        ASSERT_NE(ptr, nullptr);
        ASSERT_EQ(ptr->a, 1);
        ASSERT_EQ(ptr->b, 2.f);
        ASSERT_EQ(ptr->c, 3.0);
        ASSERT_EQ(ptr->d, true);
    }

    {
        Any    any1 = MakeAny(TypeInfo<Ctor1>::RegisteredId(), 1, 2.f, 3.0, true);
        Ctor1 *ptr  = any1.GetAs<Ctor1>();
        ASSERT_NE(ptr, nullptr);
        ASSERT_EQ(ptr->a, 1);
        ASSERT_EQ(ptr->b, 2.f);
        ASSERT_EQ(ptr->c, 3.0);
        ASSERT_EQ(ptr->d, true);
    }

    {
        Any    any1 = MakeAny(TypeInfo<Ctor1>::RegisteredId(), 1, 2.f, 3.0, 4.0);
        ASSERT_EQ(!any1, true);
    }

    std::string output;
    {
        Any    any2 = MakeAny<Ctor2>(1.0, uint64_t{3}, int64_t{-1}, Ctor1{1, 2.0f, 3.0, true});
        Ctor2 *ptr  = any2.GetAs<Ctor2>();
        ASSERT_NE(ptr, nullptr);
        ASSERT_EQ(ptr->a, 1);
        ASSERT_EQ(ptr->b, 3llu);
        ASSERT_EQ(ptr->c, -1ll);
        ASSERT_EQ(ptr->d.a, 1);
        ASSERT_EQ(ptr->d.b, 2.0f);
        ASSERT_EQ(ptr->d.c, 3.0);
        ASSERT_EQ(ptr->d.d, true);
    }
}

struct GetterSetterTestData {
    int a;
    float b;
    std::string c;
    double d;
};

class GetterSetterTestController {
public:
    explicit GetterSetterTestController(GetterSetterTestData &dt) : data(dt) {}
    ~GetterSetterTestController() = default;

    using MY_CLASS = GetterSetterTestController;
    static void Reflect(SerializationContext* context)
    {
        REGISTER_BEGIN(GetterSetterTestController, context)
            REGISTER_MEMBER(a, SetA, GetA)
            REGISTER_MEMBER(b, SetB, GetB)
            REGISTER_MEMBER(c, SetC, GetC)
            REGISTER_MEMBER(d, SetD, GetD);
    }

    void SetA(const int &v) { data.a = v; }
    const int &GetA() const { return data.a; }

    void SetB(const float &v) { data.b = v; }
    const float &GetB() const { return data.b; }

    void SetC(const std::string &name) { data.c = name; }
    const std::string &GetC() const { return data.c; }

    void SetD(const double &v) { data.d = v; }
    double GetD() const { return data.d; }

private:
    GetterSetterTestData &data;
};

TEST(SerializationTest, GetterSetterTest)
{
    auto *context = SerializationContext::Get();
    const auto *controllerType = context->FindType("GetterSetterTestController");
    ASSERT_NE(controllerType, nullptr);
    for (const auto &[name, member] : controllerType->members) {
        EXPECT_FALSE(member.isStatic) << name;
        EXPECT_EQ(member.addressFn, nullptr) << name;
    }

    {
        GetterSetterTestData data { 1, 2.f };
        GetterSetterTestController controller(data);

        SetValue(controller, "a", 2);
        SetValue(controller, "b", 3.f);
        SetValue(controller, "c", std::string("test"));
        SetValue(controller, "d", 4.0);
        ASSERT_EQ(data.a, 2);
        ASSERT_EQ(data.b, 3.f);
        ASSERT_EQ(data.c, "test");
        ASSERT_EQ(data.d, 4.0);

        int a = *GetValueConst(controller, "a").GetAsConst<int>();
        float b = *GetValueConst(controller, "b").GetAsConst<float>();

        ASSERT_EQ(a, 2);
        ASSERT_EQ(b, 3.f);

        std::stringstream jsonStream;
        {
            OStreamArchive streamArchive(jsonStream);
            JsonOutputArchive archive(streamArchive);

            archive.SaveValueObject(controller);
        }

        {
            IStreamArchive streamArchive(jsonStream);
            JsonInputArchive archive(streamArchive);

            GetterSetterTestData data2 {};
            GetterSetterTestController controller2(data2);

            archive.LoadValueObject(controller2);
            ASSERT_TRUE(archive.GetError().empty()) << archive.GetError();

            ASSERT_EQ(data2.a, 2);
            ASSERT_EQ(data2.b, 3.f);
            ASSERT_EQ(data2.c, "test");
            ASSERT_EQ(data2.d, 4.0);
        }

        // Binary round-trip covering const T& getter/setter members.
        std::stringstream binStream(std::ios::in | std::ios::out | std::ios::binary);
        {
            OStreamArchive      streamArchive(binStream);
            BinaryOutputArchive archive(streamArchive);
            archive.SaveObject(&controller, TypeInfo<GetterSetterTestController>::RegisteredId());
            ASSERT_TRUE(archive.IsValid());
        }
        {
            IStreamArchive             streamArchive(binStream);
            BinaryInputArchive         archive(streamArchive);
            GetterSetterTestData       data3{};
            GetterSetterTestController controller3(data3);
            archive.LoadObject(&controller3, TypeInfo<GetterSetterTestController>::RegisteredId());
            ASSERT_TRUE(archive.IsValid());
            EXPECT_EQ(data3.a, 2);
            EXPECT_FLOAT_EQ(data3.b, 3.f);
            EXPECT_EQ(data3.c, "test");
            EXPECT_DOUBLE_EQ(data3.d, 4.0);
        }
    }
}

struct TestContainerVec {
    std::vector<TestMember> vec;
};

struct TestContainerLst {
    std::list<TestMember> lst;
};

TEST(SerializationTest, ContainerVecTest)
{
    TestContainerVec value;
    value.vec.emplace_back(TestMember{1.f, 2.f});
    value.vec.emplace_back(TestMember{3.f, 4.f});

    const auto *info = TypeInfoObj<TestContainerVec>::Get()->RtInfo();
    const auto *typeNode = GetTypeNode(info);

    const auto &member = typeNode->members.at("data");
    auto *view = member.info->containerInfo->sequenceView;

    size_t dataSize = view->Count(&value.vec);
    ASSERT_EQ(dataSize, value.vec.size());

    {
        auto *ptr = view->Emplace(&value.vec);
        SetValue(ptr, TypeInfoObj<TestMember>::Get()->RtInfo()->registeredId, "a", 5.f);
        SetValue(ptr, TypeInfoObj<TestMember>::Get()->RtInfo()->registeredId, "b", 6.f);

        dataSize = view->Count(&value.vec);
        ASSERT_EQ(dataSize, value.vec.size());
        ASSERT_EQ(value.vec[2].a, 5.f);
        ASSERT_EQ(value.vec[2].b, 6.f);
    }

    {
        view->EraseByIndex(&value.vec, 1);
        dataSize = view->Count(&value.vec);
        ASSERT_EQ(dataSize, value.vec.size());
        ASSERT_EQ(value.vec[1].a, 5.f);
        ASSERT_EQ(value.vec[1].b, 6.f);
    }
}

TEST(SerializationTest, ContainerListTest)
{
    TestContainerLst value;
    value.lst.emplace_back(TestMember{1.f, 2.f});
    value.lst.emplace_back(TestMember{3.f, 4.f});

    const auto *info = TypeInfoObj<TestContainerLst>::Get()->RtInfo();
    const auto *typeNode = GetTypeNode(info);

    const auto &member = typeNode->members.at("data");
    auto *view = member.info->containerInfo->sequenceView;

    size_t dataSize = view->Count(&value.lst);
    ASSERT_EQ(dataSize, value.lst.size());

    {
        auto *ptr = view->Emplace(&value.lst);
        SetValue(ptr, TypeInfoObj<TestMember>::Get()->RtInfo()->registeredId, "a", 5.f);
        SetValue(ptr, TypeInfoObj<TestMember>::Get()->RtInfo()->registeredId, "b", 6.f);

        dataSize = view->Count(&value.lst);
        ASSERT_EQ(dataSize, value.lst.size());
        ASSERT_EQ(value.lst.back().a, 5.f);
        ASSERT_EQ(value.lst.back().b, 6.f);
    }

    {
        view->EraseByIndex(&value.lst, 1);
        dataSize = view->Count(&value.lst);
        ASSERT_EQ(dataSize, value.lst.size());

        auto iter = value.lst.begin();
        ASSERT_EQ((*iter).a, 1.f);
        ASSERT_EQ((*iter).b, 2.f);

        ++iter;
        ASSERT_EQ((*iter).a, 5.f);
        ASSERT_EQ((*iter).b, 6.f);
    }
}

class TestMemberFunction {
public:
    TestMemberFunction() = default;
    ~TestMemberFunction() = default;

    uint32_t Foo(uint32_t a) const { return a + 1; } // NOLINT
};

TEST(SerializationTest, MemberFunctionTest)
{
    {
        auto *type = SerializationContext::Get()->FindType("TestMemberFunction");
        ASSERT_NE(type, nullptr);

        auto fun = type->functions.find("Foo");
        ASSERT_NE(fun, type->functions.end());

        TestMemberFunction tf;

        {
            auto res = InvokeMemberFunctionResult(tf, "Foo", 1u);
            auto *val = res.GetAs<uint32_t>();
            ASSERT_NE(val, nullptr);
            ASSERT_EQ(*val, 2);
        }

        {
            auto res = InvokeMemberFunctionResult(tf, "Foo", 2u);
            auto *val = res.GetAs<uint32_t>();
            ASSERT_NE(val, nullptr);
            ASSERT_EQ(*val, 3);
        }
    }


}

struct TestObject {
    uint64_t uv1 = 1;
    uint32_t uv2 = 2;
    uint16_t uv3 = 3;
    uint8_t  uv4 = 4;
    int64_t  iv1 = 5;
    int32_t  iv2 = 6;
    int16_t  iv3 = 7;
    int8_t   iv4 = 9;
    float    fv1 = 10;
    double   dv1 = 11;
    bool     bv1 = true;
    bool     bv2 = false;
};

struct TestStruct {
    TestObject t1;
    std::string t2 = "123";
};

TEST(ArchiveTest, JsonArchiveTest)
{
    std::stringstream stream;
    {
        OStreamArchive streamArchive(stream);
        JsonOutputArchive archive(streamArchive);

        TestStruct obj;
        obj.t1.uv1 += 10;
        obj.t1.uv2 += 10;
        obj.t1.uv3 += 10;
        obj.t1.uv4 += 10;
        obj.t1.iv1 += 10;
        obj.t1.iv2 += 10;
        obj.t1.iv3 += 10;
        obj.t1.iv4 += 10;
        obj.t1.fv1 += 10;
        obj.t1.dv1 += 10;
        obj.t1.bv1 = false;
        obj.t1.bv2 = true;
        obj.t2 = "test2";

        archive.SaveValueObject(obj);
    }

    {
        IStreamArchive streamArchive(stream);
        JsonInputArchive archive(streamArchive);

        TestStruct obj;
        archive.LoadValueObject(obj);
        ASSERT_TRUE(archive.GetError().empty()) << archive.GetError();

        TestStruct dft{};

        ASSERT_EQ(obj.t1.uv1, dft.t1.uv1 += 10);
        ASSERT_EQ(obj.t1.uv2, dft.t1.uv2 += 10);
        ASSERT_EQ(obj.t1.uv3, dft.t1.uv3 += 10);
        ASSERT_EQ(obj.t1.uv4, dft.t1.uv4 += 10);
        ASSERT_EQ(obj.t1.iv1, dft.t1.iv1 += 10);
        ASSERT_EQ(obj.t1.iv2, dft.t1.iv2 += 10);
        ASSERT_EQ(obj.t1.iv3, dft.t1.iv3 += 10);
        ASSERT_EQ(obj.t1.iv4, dft.t1.iv4 += 10);
        ASSERT_EQ(obj.t1.fv1, dft.t1.fv1 += 10);
        ASSERT_EQ(obj.t1.dv1, dft.t1.dv1 += 10);
        ASSERT_EQ(obj.t1.bv1, false);
        ASSERT_EQ(obj.t1.bv2, true);
        ASSERT_EQ(obj.t2, "test2");
    }
}

struct TestSerAE {
    int v1 = 0;
    int v2 = 0;
    int v3 = 0;
};

struct TestSerFunc {
    virtual ~TestSerFunc() = default;

    virtual void Load(JsonInputArchive &archive) = 0;

    virtual void Save(JsonOutputArchive &archive) const = 0;
};

struct TestSerFuncDerv : public TestSerFunc {
    void Load(JsonInputArchive &archive) override {
        archive.Start("a");
        a = archive.LoadInt();
        archive.End();

        archive.Start("b");
        b = static_cast<float>(archive.LoadDouble());
        archive.End();

        const uint32_t count = archive.StartArray("c");
        c.resize(count);
        for (uint32_t i = 0; i < count; ++i) {
            archive.LoadArrayElement(c[i]);
        }
        archive.End();
    }

    void Save(JsonOutputArchive &archive) const override {
        archive.StartObject();
        archive.Key("a");
        archive.SaveValue(a);
        archive.Key("b");
        archive.SaveValue(b);
        archive.Key("c");
        archive.StartArray();
        for (auto &v : c) {
            archive.SaveValueObject(v);
        }
        archive.EndArray();
        archive.EndObject();
    }

    int a;
    float b;
    std::vector<TestSerAE> c;
};


TEST(ArchiveTest, JsonArchiveRegisterTest)
{
    std::stringstream stream;
    {
        TestSerFuncDerv test;
        test.a = 1;
        test.b = 2.f;
        test.c.resize(5, {});
        for (uint32_t i = 0; i < 5; ++i) {
            test.c[i].v1 = i * 3;
            test.c[i].v2 = i * 3 + 1;
            test.c[i].v3 = i * 3 + 2;
        }
        OStreamArchive streamArchive(stream);
        JsonOutputArchive archive(streamArchive);

        TestSerFunc &f = test;
        archive.SaveValueObject(&f, TypeInfo<TestSerFunc>::RegisteredId());
    }

    {
        TestSerFuncDerv test{};
        IStreamArchive streamArchive(stream);
        JsonInputArchive archive(streamArchive);

        TestSerFunc &f = test;
        archive.LoadValueById(&f, TypeInfo<TestSerFunc>::RegisteredId());
        ASSERT_TRUE(archive.GetError().empty()) << archive.GetError();
        EXPECT_EQ(test.a, 1);
        EXPECT_FLOAT_EQ(test.b, 2.f);
        ASSERT_EQ(test.c.size(), 5u);
        for (uint32_t i = 0; i < 5; ++i) {
            EXPECT_EQ(test.c[i].v1, static_cast<int>(i * 3));
            EXPECT_EQ(test.c[i].v2, static_cast<int>(i * 3 + 1));
            EXPECT_EQ(test.c[i].v3, static_cast<int>(i * 3 + 2));
        }
    }
}

TEST(ArchiveTest, BinaryArchiveRegister_FundamentalTest)
{
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive file(stream);
        BinaryOutputArchive archive(file);
        archive.SaveValue(-1);
        archive.SaveValue(2U);
        archive.SaveValue(3.F);
        archive.SaveValue(std::string("abcd"));
        archive.SaveValue(5LLU);
        archive.SaveValue(true);
        ASSERT_TRUE(archive.IsValid());
    }

    {
        IStreamArchive file(stream);
        BinaryInputArchive archive(file);
        {
            int value = 0;
            archive.LoadValue(value);
            ASSERT_EQ(value, -1);
        }
        {
            uint32_t value = 0;
            archive.LoadValue(value);
            ASSERT_EQ(value, 2U);
        }
        {
            float value = 0;
            archive.LoadValue(value);
            ASSERT_EQ(value, 3.F);
        }
        {
            std::string value;
            archive.LoadValue(value);
            ASSERT_EQ(value, std::string("abcd"));
        }
        {
            uint64_t value = 0;
            archive.LoadValue(value);
            ASSERT_EQ(value, 5LLU);
        }
        {
            bool value = 0;
            archive.LoadValue(value);
            ASSERT_EQ(value, true);
        }
        ASSERT_TRUE(archive.IsValid());
    }
}

struct TestBinArchive_B1 {
    int a = 0;
    float b = 0.f;
};

struct TestBinArchive_B2 {
    uint32_t c = 0;
    double d = 0.0;
};

struct TestBinArchive {
    TestBinArchive_B1 b1;
    TestBinArchive_B2 b2;
};

TEST(ArchiveTest, BinaryArchiveRegister_ClassTest)
{
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        TestBinArchive test = {{1, 2.f}, {3, 4.0}};
        OStreamArchive file(stream);
        BinaryOutputArchive archive(file);
        archive.SaveObject(&test, TypeInfo<TestBinArchive>::RegisteredId());
        ASSERT_TRUE(archive.IsValid());
    }

    {
        IStreamArchive file(stream);
        BinaryInputArchive archive(file);

        TestBinArchive test = {};
        archive.LoadObject(&test, TypeInfo<TestBinArchive>::RegisteredId());
        ASSERT_TRUE(archive.IsValid());

        ASSERT_EQ(test.b1.a, 1);
        ASSERT_EQ(test.b1.b, 2.f);
        ASSERT_EQ(test.b2.c, 3);
        ASSERT_EQ(test.b2.d, 4.0);
    }
}

TEST(SerializationTest, ColorAlphaReflectionTest)
{
    const auto *node = GetTypeNode(TypeInfo<Color>::RegisteredId());
    ASSERT_NE(node, nullptr);
    ASSERT_EQ(node->members.count("a"), 1);

    const auto *member = GetTypeMember("a", TypeInfo<Color>::RegisteredId());
    ASSERT_NE(member, nullptr);
    ASSERT_NE(member->setterFn, nullptr);
    ASSERT_NE(member->getterConstFn, nullptr);

    Color color(0.f, 0.f, 0.f, 0.f);
    float alpha = 0.5f;
    ASSERT_TRUE(member->setterFn(&color, &alpha));
    ASSERT_FLOAT_EQ(color.a, 0.5f);
    ASSERT_FLOAT_EQ(color.b, 0.f);

    const auto any = member->getterConstFn(&color);
    const auto *read = any.GetAsConst<float>();
    ASSERT_NE(read, nullptr);
    ASSERT_FLOAT_EQ(*read, 0.5f);
}

struct AnyLargeValue {
    double v[8] = {0, 0, 0, 0, 0, 0, 0, 0};
};

struct AnySmallMoveOnly {
    int32_t v = 0;

    AnySmallMoveOnly() = default;
    explicit AnySmallMoveOnly(int32_t x) : v(x) {}
    AnySmallMoveOnly(const AnySmallMoveOnly &) = delete;
    AnySmallMoveOnly &operator=(const AnySmallMoveOnly &) = delete;
    AnySmallMoveOnly(AnySmallMoveOnly &&) noexcept = default;
    AnySmallMoveOnly &operator=(AnySmallMoveOnly &&) noexcept = default;
};

TEST(SerializationTest, AnyValueSemanticsTest)
{
    AnyLargeValue large{};
    for (int i = 0; i < 8; ++i) {
        large.v[i] = static_cast<double>(i) + 0.5;
    }

    Any a(std::in_place_type<AnyLargeValue>, large);

    Any b;
    b = a;
    ASSERT_NE(b.GetAs<AnyLargeValue>(), nullptr);
    ASSERT_DOUBLE_EQ(b.GetAs<AnyLargeValue>()->v[3], 3.5);

    Any c(std::in_place_type<AnyLargeValue>, large);
    c = a;
    ASSERT_DOUBLE_EQ(c.GetAs<AnyLargeValue>()->v[7], 7.5);

    a = a;
    ASSERT_DOUBLE_EQ(a.GetAs<AnyLargeValue>()->v[1], 1.5);

    Any d = std::move(c);
    ASSERT_NE(d.GetAs<AnyLargeValue>(), nullptr);
    ASSERT_DOUBLE_EQ(d.GetAs<AnyLargeValue>()->v[0], 0.5);

    Any e(std::in_place_type<AnyLargeValue>, large);
    e = std::move(d);
    ASSERT_DOUBLE_EQ(e.GetAs<AnyLargeValue>()->v[6], 6.5);

    Any s(std::in_place_type<AnySmallMoveOnly>, 7);
    Any t = std::move(s);
    ASSERT_NE(t.GetAs<AnySmallMoveOnly>(), nullptr);
    ASSERT_EQ(t.GetAs<AnySmallMoveOnly>()->v, 7);
}

enum class BinTestEnum : uint32_t { A = 1, B = 2, C = 5 };

struct BinTestEnumHolder {
    BinTestEnum e = BinTestEnum::A;
};

struct BinSeqElem {
    uint32_t a = 0;
    float    b = 0.f;
};

struct BinSeqVec {
    std::vector<BinSeqElem> items;
};

struct BinSeqLst {
    std::list<BinSeqElem> items;
};

TEST(ArchiveTest, BinaryArchiveReflection_EnumTest)
{
    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        BinTestEnumHolder holder;
        holder.e = BinTestEnum::C;
        OStreamArchive file(stream);
        BinaryOutputArchive archive(file);
        archive.SaveObject(&holder, TypeInfo<BinTestEnumHolder>::RegisteredId());
        ASSERT_TRUE(archive.IsValid());
    }
    {
        IStreamArchive file(stream);
        BinaryInputArchive archive(file);
        BinTestEnumHolder holder;
        archive.LoadObject(&holder, TypeInfo<BinTestEnumHolder>::RegisteredId());
        ASSERT_TRUE(archive.IsValid());
        ASSERT_EQ(holder.e, BinTestEnum::C);
    }
}

TEST(ArchiveTest, BinaryArchiveReflection_SequenceTest)
{
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        BinSeqVec value;
        value.items.push_back(BinSeqElem{1, 1.5f});
        value.items.push_back(BinSeqElem{2, 2.5f});
        OStreamArchive outFile(stream);
        BinaryOutputArchive outArchive(outFile);
        outArchive.SaveObject(&value, TypeInfo<BinSeqVec>::RegisteredId());
        ASSERT_TRUE(outArchive.IsValid());

        IStreamArchive inFile(stream);
        BinaryInputArchive inArchive(inFile);
        BinSeqVec loaded;
        inArchive.LoadObject(&loaded, TypeInfo<BinSeqVec>::RegisteredId());
        ASSERT_TRUE(inArchive.IsValid());
        ASSERT_EQ(loaded.items.size(), 2u);
        ASSERT_EQ(loaded.items[0].a, 1u);
        ASSERT_FLOAT_EQ(loaded.items[0].b, 1.5f);
        ASSERT_EQ(loaded.items[1].a, 2u);
        ASSERT_FLOAT_EQ(loaded.items[1].b, 2.5f);
    }
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        BinSeqLst value;
        value.items.push_back(BinSeqElem{3, 3.5f});
        value.items.push_back(BinSeqElem{4, 4.5f});
        OStreamArchive outFile(stream);
        BinaryOutputArchive outArchive(outFile);
        outArchive.SaveObject(&value, TypeInfo<BinSeqLst>::RegisteredId());
        ASSERT_TRUE(outArchive.IsValid());

        IStreamArchive inFile(stream);
        BinaryInputArchive inArchive(inFile);
        BinSeqLst loaded;
        inArchive.LoadObject(&loaded, TypeInfo<BinSeqLst>::RegisteredId());
        ASSERT_TRUE(inArchive.IsValid());
        ASSERT_EQ(loaded.items.size(), 2u);
        auto iter = loaded.items.begin();
        ASSERT_EQ(iter->a, 3u);
        ASSERT_FLOAT_EQ(iter->b, 3.5f);
        ++iter;
        ASSERT_EQ(iter->a, 4u);
        ASSERT_FLOAT_EQ(iter->b, 4.5f);
    }
}

class TestMemberFunctionArgs {
public:
    uint32_t Foo(uint32_t a) const { return a + 1; } // NOLINT
};

TEST(ArchiveTest, MemberFunctionArgMismatchTest)
{
    TestMemberFunctionArgs obj;

    {
        auto res = InvokeMemberFunctionResult(obj, "Foo", 41u);
        auto *val = res.GetAs<uint32_t>();
        ASSERT_NE(val, nullptr);
        ASSERT_EQ(*val, 42u);
    }
    {
        auto res = InvokeMemberFunctionResult(obj, "Foo", std::string("bad"));
        ASSERT_FALSE(static_cast<bool>(res));
    }
    {
        auto res = InvokeMemberFunctionResult(obj, "Foo");
        ASSERT_FALSE(static_cast<bool>(res));
    }
}

namespace {
    struct LateSeqElem {
        int32_t     id   = 0;
        std::string tag;
    };

    struct OuterRegisteredFirst {
        std::vector<LateSeqElem> items;
        std::vector<char>        bytes;
    };

    struct RegistrationOrderStruct {
        int32_t zeta  = 1;
        int32_t alpha = 2;
        int32_t mid   = 3;
    };

    struct StaticAndOnChangedStruct {
        static inline uint32_t sharedValue = 10;
        int32_t                direct      = 0;
        int32_t                changedHits = 0;

        void NotifyChanged()
        {
            ++changedHits;
        }
    };

    struct RefAndVoidMethodStruct {
        std::string label;
        int32_t     count = 0;

        void SetLabelAndAdd(const std::string &text, int32_t delta)
        {
            label = text;
            count += delta;
        }

        std::string ReadLabel() const
        {
            return label;
        }
    };

    struct MultiCtorMoveStruct {
        std::string text;
        double      number = 0.0;

        MultiCtorMoveStruct(std::string s, int32_t i) : text(std::move(s)), number(static_cast<double>(i)) {}
        MultiCtorMoveStruct(std::string s, double d) : text(std::move(s)), number(d) {}
    };

    enum class BoundedTestEnum : uint32_t {
        FIRST = 0,
        MID   = 1,
        LAST  = 2,
        END
    };

    struct BoundedTestEnumHolder {
        BoundedTestEnum mode = BoundedTestEnum::FIRST;
    };

    enum class LateTouchedEnum : uint16_t {
        ZERO = 0,
        ONE  = 1,
        END
    };

    struct LateTouchedEnumHolder {
        LateTouchedEnum value = LateTouchedEnum::ZERO;
    };

    struct PaddedNoOpEqStruct {
        uint8_t              flag = 1;
        int32_t              num  = 42;
        std::string          name = "abc";
        std::vector<int32_t> list{1, 2, 3};
    };

    struct VerifiedAggregate {
        int32_t           a             = 0;
        float             b             = 0.f;
        std::string       c;
        static inline int ignoredStatic = 1;
    };

    struct CompositeContainersHolder {
        std::array<int32_t, 3>                   coords{0, 0, 0};
        std::optional<int32_t>                   optInt;
        std::optional<LateSeqElem>               optElem;
        std::map<std::string, LateSeqElem>       namedElems;
        std::unordered_map<int32_t, std::string> idLabels;
        std::set<std::string>                    tags;
    };

    struct NestedCompositeHolder {
        std::map<std::string, std::vector<int32_t>> groupedIds;
        std::optional<std::vector<int32_t>>         optNumbers;
        std::optional<Vector3>                      optVec;
        std::vector<std::optional<int32_t>>         sparseInts;
        std::vector<std::array<int32_t, 2>>         pairs;
    };

    enum class Bounded64Enum : uint64_t {
        LOW  = 0,
        HIGH = (1ULL << 40) + 7ULL,
        END  = (1ULL << 40) + 8ULL
    };

    struct Bounded64EnumHolder {
        Bounded64Enum value = Bounded64Enum::LOW;
    };

    struct JsonSkipVisitorHolder {
        SequenceVisitor visitor;
        int32_t         kept = 0;
    };

    class AccessorContainersHolder {
    public:
        const std::vector<int32_t> &GetVec() const { return vec; }
        void                        SetVec(const std::vector<int32_t> &v) { vec = v; }

        const std::array<int32_t, 2> &GetArr() const { return arr; }
        void                          SetArr(const std::array<int32_t, 2> &v) { arr = v; }

        const std::optional<int32_t> &GetOpt() const { return opt; }
        void                          SetOpt(const std::optional<int32_t> &v) { opt = v; }

        const std::map<std::string, int32_t> &GetMap() const { return map; }
        void                                  SetMap(const std::map<std::string, int32_t> &v) { map = v; }

    private:
        std::vector<int32_t>         vec;
        std::array<int32_t, 2>       arr{0, 0};
        std::optional<int32_t>       opt;
        std::map<std::string, int32_t> map;
    };

    struct NonEqContainerEqualsHolder {
        std::vector<PaddedNoOpEqStruct>         vec;
        std::array<PaddedNoOpEqStruct, 2>       arr;
        std::optional<PaddedNoOpEqStruct>       opt;
        std::map<std::string, PaddedNoOpEqStruct> map;
    };

    class GetterOnlyEqualsStruct {
    public:
        explicit GetterOnlyEqualsStruct(int32_t v = 0, std::string t = {}) : value(v), tag(std::move(t)) {}
        const int32_t     &GetValue() const { return value; }
        const std::string &GetTag() const { return tag; }
        void               OnChanged() {}

    private:
        int32_t     value = 0;
        std::string tag;
    };

    class NonAggregateFluentClass {
    public:
        NonAggregateFluentClass() = default;
        virtual ~NonAggregateFluentClass() = default;

        int32_t     replicatedId = 0;
        Uuid        assetRef;
        float       weight       = 1.f;
        int32_t     notifyCount  = 0;

        int32_t &GetWeightTrigger() { return replicatedId; }
        void     OnWeightTrigger() { ++notifyCount; }
    };

    bool g_lateTouchedHadEmptyUnderlying = false;

    class ReflectionUpgradeTestEnvironment : public ::testing::Environment {
    public:
        void SetUp() override
        {
            auto *context = SerializationContext::Get();

            // Legacy SerializationTest types registered once for shuffle/repeat independence.
            context->Register<TestReflect>("TestReflect")
                .Member<&TestReflect::a>("a")
                .Member<&TestReflect::b>("b")
                .Member<&TestReflect::c>("c")
                .Member<&TestReflect::d>("d")
                .Member<&TestReflect::e>("e")
                .Member<&TestReflect::f>("f")
                .Member<&TestReflect::t>("t");
            context->Register<TestMember>("TestMember")
                .Member<&TestMember::a>("a")
                .Member<&TestMember::b>("b");

            context->Register<Ctor1>("Ctor1")
                .Member<&Ctor1::a>("a")
                .Member<&Ctor1::b>("b")
                .Member<&Ctor1::c>("c")
                .Member<&Ctor1::d>("d")
                .Constructor<int, float, double, bool>();
            context->Register<Ctor2>("Ctor2")
                .Member<&Ctor2::a>("a")
                .Member<&Ctor2::b>("b")
                .Member<&Ctor2::c>("c")
                .Member<&Ctor2::d>("d")
                .Constructor<double, uint64_t, int64_t, Ctor1>();

            GetterSetterTestController::Reflect(context);

            context->Register<TestContainerVec>("TestContainerVec")
                .Member<&TestContainerVec::vec>("data");
            context->Register<TestContainerLst>("TestContainerLst")
                .Member<&TestContainerLst::lst>("data");
            context->Register<TestMemberFunction>("TestMemberFunction")
                .MemberFunction<&TestMemberFunction::Foo>("Foo");

            context->Register<TestObject>("TestObject")
                .Member<&TestObject::uv1>("uv1")
                .Member<&TestObject::uv2>("uv2")
                .Member<&TestObject::uv3>("uv3")
                .Member<&TestObject::uv4>("uv4")
                .Member<&TestObject::iv1>("iv1")
                .Member<&TestObject::iv2>("iv2")
                .Member<&TestObject::iv3>("iv3")
                .Member<&TestObject::iv4>("iv4")
                .Member<&TestObject::fv1>("fv1")
                .Member<&TestObject::dv1>("dv1")
                .Member<&TestObject::bv1>("bv1")
                .Member<&TestObject::bv2>("bv2");
            context->Register<TestStruct>("Test")
                .Member<&TestStruct::t1>("t1")
                .Member<&TestStruct::t2>("t2");

            context->Register<TestSerAE>("TestSerAE")
                .Member<&TestSerAE::v1>("v1")
                .Member<&TestSerAE::v2>("v2")
                .Member<&TestSerAE::v3>("v3");
            context->Register<TestSerFunc>("TestSerFunc")
                .JsonLoad<&TestSerFunc::Load>()
                .JsonSave<&TestSerFunc::Save>();
            context->Register<TestSerFuncDerv>("TestSerFuncDerv")
                .Member<&TestSerFuncDerv::a>("a")
                .Member<&TestSerFuncDerv::b>("b")
                .Member<&TestSerFuncDerv::c>("c")
                .JsonLoad<&TestSerFunc::Load>()
                .JsonSave<&TestSerFunc::Save>();

            context->Register<TestBinArchive_B1>("TestBinArchive_B1")
                .Member<&TestBinArchive_B1::a>("a")
                .Member<&TestBinArchive_B1::b>("b");
            context->Register<TestBinArchive_B2>("TestBinArchive_B2")
                .Member<&TestBinArchive_B2::c>("c")
                .Member<&TestBinArchive_B2::d>("d");
            context->Register<TestBinArchive>("TestBinArchive")
                .Member<&TestBinArchive::b1>("b1")
                .Member<&TestBinArchive::b2>("b2");

            context->Register<BinTestEnum>("BinTestEnum")
                .Enum(BinTestEnum::A, "A")
                .Enum(BinTestEnum::B, "B")
                .Enum(BinTestEnum::C, "C");
            context->Register<BinTestEnumHolder>("BinTestEnumHolder")
                .Member<&BinTestEnumHolder::e>("e");

            context->Register<BinSeqElem>("BinSeqElem")
                .Member<&BinSeqElem::a>("a")
                .Member<&BinSeqElem::b>("b");
            context->Register<BinSeqVec>("BinSeqVec")
                .Member<&BinSeqVec::items>("items");
            context->Register<BinSeqLst>("BinSeqLst")
                .Member<&BinSeqLst::items>("items");

            context->Register<TestMemberFunctionArgs>("TestMemberFunctionArgs")
                .MemberFunction<&TestMemberFunctionArgs::Foo>("Foo");

            // Register container owner BEFORE its element type to cover dynamic valueType resolution.
            context->Register<OuterRegisteredFirst>("OuterRegisteredFirst")
                .Member<&OuterRegisteredFirst::items>("items")
                .Member<&OuterRegisteredFirst::bytes>("bytes");
            context->Register<LateSeqElem>("LateSeqElem")
                .Member<&LateSeqElem::id>("id")
                .Member<&LateSeqElem::tag>("tag");

            {
                std::string typeName = "RegistrationOrderStruct";
                std::string k1       = "zeta";
                std::string k2       = "alpha";
                std::string k3       = "mid";
                context->Register<RegistrationOrderStruct>(typeName)
                    .Member<&RegistrationOrderStruct::zeta>(k1)
                    .Member<&RegistrationOrderStruct::alpha>(k2)
                    .Member<&RegistrationOrderStruct::mid>(k3);
                typeName = "corrupted";
                k1       = "bad1";
                k2       = "bad2";
                k3       = "bad3";
            }

            context->Register<StaticAndOnChangedStruct>("StaticAndOnChangedStruct")
                .Member<&StaticAndOnChangedStruct::sharedValue>("sharedValue")
                .Member<&StaticAndOnChangedStruct::direct>("direct")
                .OnChanged<&StaticAndOnChangedStruct::NotifyChanged>();

            context->Register<RefAndVoidMethodStruct>("RefAndVoidMethodStruct")
                .MemberFunction<&RefAndVoidMethodStruct::SetLabelAndAdd>("SetLabelAndAdd")
                .MemberFunction<&RefAndVoidMethodStruct::ReadLabel>("ReadLabel");

            context->Register<MultiCtorMoveStruct>("MultiCtorMoveStruct")
                .Constructor<std::string, int32_t>()
                .Constructor<std::string, double>();

            const auto *touchedBefore       = TypeInfo<LateTouchedEnum>::RtInfo();
            g_lateTouchedHadEmptyUnderlying = touchedBefore != nullptr && !static_cast<bool>(touchedBefore->underlyingTypeId);
            context->Register<LateTouchedEnum>("LateTouchedEnum")
                .EnumRange(LateTouchedEnum::ZERO, LateTouchedEnum::END)
                .Enum(LateTouchedEnum::ZERO, "Zero")
                .Enum(LateTouchedEnum::ONE, "One");
            context->Register<LateTouchedEnumHolder>("LateTouchedEnumHolder")
                .Member<&LateTouchedEnumHolder::value>("value");

            context->Register<BoundedTestEnum>("BoundedTestEnum")
                .EnumRange(BoundedTestEnum::FIRST, BoundedTestEnum::END)
                .Enum(BoundedTestEnum::FIRST, "First")
                .Enum(BoundedTestEnum::MID, "Mid")
                .Enum(BoundedTestEnum::LAST, "Last");
            context->Register<BoundedTestEnumHolder>("BoundedTestEnumHolder")
                .Member<&BoundedTestEnumHolder::mode>("mode");

            context->Register<PaddedNoOpEqStruct>("PaddedNoOpEqStruct")
                .Member<&PaddedNoOpEqStruct::flag>("flag")
                .Member<&PaddedNoOpEqStruct::num>("num")
                .Member<&PaddedNoOpEqStruct::name>("name")
                .Member<&PaddedNoOpEqStruct::list>("list");

            context->Register<CompositeContainersHolder>("CompositeContainersHolder")
                .Member<&CompositeContainersHolder::coords>("coords")
                .Member<&CompositeContainersHolder::optInt>("optInt")
                .Member<&CompositeContainersHolder::optElem>("optElem")
                .Member<&CompositeContainersHolder::namedElems>("namedElems")
                .Member<&CompositeContainersHolder::idLabels>("idLabels")
                .Member<&CompositeContainersHolder::tags>("tags");

            context->Register<NestedCompositeHolder>("NestedCompositeHolder")
                .Member<&NestedCompositeHolder::groupedIds>("groupedIds")
                .Member<&NestedCompositeHolder::optNumbers>("optNumbers")
                .Member<&NestedCompositeHolder::optVec>("optVec")
                .Member<&NestedCompositeHolder::sparseInts>("sparseInts")
                .Member<&NestedCompositeHolder::pairs>("pairs");

            context->Register<Bounded64Enum>("Bounded64Enum")
                .EnumRange(Bounded64Enum::LOW, Bounded64Enum::END)
                .Enum(Bounded64Enum::LOW, "Low")
                .Enum(Bounded64Enum::HIGH, "High");
            context->Register<Bounded64EnumHolder>("Bounded64EnumHolder")
                .Member<&Bounded64EnumHolder::value>("value");

            context->Register<JsonSkipVisitorHolder>("JsonSkipVisitorHolder")
                .Member<&JsonSkipVisitorHolder::visitor>("visitor")
                .Member<&JsonSkipVisitorHolder::kept>("kept");

            context->Register<AccessorContainersHolder>("AccessorContainersHolder")
                .Member<&AccessorContainersHolder::SetVec, &AccessorContainersHolder::GetVec>("vec")
                .Member<&AccessorContainersHolder::SetArr, &AccessorContainersHolder::GetArr>("arr")
                .Member<&AccessorContainersHolder::SetOpt, &AccessorContainersHolder::GetOpt>("opt")
                .Member<&AccessorContainersHolder::SetMap, &AccessorContainersHolder::GetMap>("map");

            context->Register<NonEqContainerEqualsHolder>("NonEqContainerEqualsHolder")
                .Member<&NonEqContainerEqualsHolder::vec>("vec")
                .Member<&NonEqContainerEqualsHolder::arr>("arr")
                .Member<&NonEqContainerEqualsHolder::opt>("opt")
                .Member<&NonEqContainerEqualsHolder::map>("map");

            context->Register<GetterOnlyEqualsStruct>("GetterOnlyEqualsStruct")
                .MemberNoSetter<&GetterOnlyEqualsStruct::GetValue, &GetterOnlyEqualsStruct::OnChanged>("value")
                .MemberNoSetter<&GetterOnlyEqualsStruct::GetTag, &GetterOnlyEqualsStruct::OnChanged>("tag");

            context->Register<NonAggregateFluentClass>("NonAggregateFluentClass")
                .Member<&NonAggregateFluentClass::replicatedId>("replicatedId")
                .Replicated()
                .Member<&NonAggregateFluentClass::assetRef>("assetRef")
                .AssetType("Texture")
                .Member<&NonAggregateFluentClass::weight>("weight")
                .PersistenceDefault(2.5f)
                .MemberNoSetter<&NonAggregateFluentClass::GetWeightTrigger, &NonAggregateFluentClass::OnWeightTrigger>("trigger")
                .ExpectMemberCount(4);
        }
    };

    const auto *g_reflectionUpgradeEnv = ::testing::AddGlobalTestEnvironment(new ReflectionUpgradeTestEnvironment());
} // namespace

TEST(SerializationTest, ContainerRegisteredBeforeElementAndVectorOfCharRoundTrip)
{
    auto       *context   = SerializationContext::Get();
    const auto *outerNode = context->FindType("OuterRegisteredFirst");
    ASSERT_NE(outerNode, nullptr);
    EXPECT_EQ(outerNode->members.at("items").info->containerInfo->GetValueTypeId(), TypeInfo<LateSeqElem>::RegisteredId());
    EXPECT_EQ(outerNode->members.at("bytes").info->containerInfo->GetValueTypeId(), TypeInfo<char>::RegisteredId());

    OuterRegisteredFirst src;
    src.items = {{1, "one"}, {2, "two"}};
    src.bytes = {'A', 'B', 'C'};

    // JSON round-trip (also verifies pre-populated destination is cleared, not appended).
    std::stringstream jsonStream;
    {
        OStreamArchive    outArc(jsonStream);
        JsonOutputArchive outJson(outArc);
        outJson.SaveValueObject(src);
    }
    {
        OuterRegisteredFirst dst;
        dst.items = {{99, "stale"}, {100, "stale2"}, {101, "stale3"}};
        dst.bytes = {'Z', 'Z', 'Z', 'Z'};
        IStreamArchive   inArc(jsonStream);
        JsonInputArchive inJson(inArc);
        inJson.LoadValueObject(dst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
        ASSERT_EQ(dst.items.size(), 2u);
        EXPECT_EQ(dst.items[0].id, 1);
        EXPECT_EQ(dst.items[0].tag, "one");
        EXPECT_EQ(dst.items[1].id, 2);
        EXPECT_EQ(dst.items[1].tag, "two");
        EXPECT_EQ(dst.bytes, (std::vector<char>{'A', 'B', 'C'}));
    }

    // Binary round-trip (also verifies pre-populated destination is cleared, not appended).
    std::stringstream binStream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive      outArc(binStream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveObject(&src, TypeInfo<OuterRegisteredFirst>::RegisteredId());
        ASSERT_TRUE(outBin.IsValid());
    }
    {
        OuterRegisteredFirst dst;
        dst.items = {{77, "old"}};
        dst.bytes = {'X', 'Y'};
        IStreamArchive     inArc(binStream);
        BinaryInputArchive inBin(inArc);
        inBin.LoadObject(&dst, TypeInfo<OuterRegisteredFirst>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
        ASSERT_EQ(dst.items.size(), 2u);
        EXPECT_EQ(dst.items[0].id, 1);
        EXPECT_EQ(dst.items[0].tag, "one");
        EXPECT_EQ(dst.items[1].id, 2);
        EXPECT_EQ(dst.items[1].tag, "two");
        EXPECT_EQ(dst.bytes, (std::vector<char>{'A', 'B', 'C'}));
    }
}

TEST(SerializationTest, MemberRegistrationOrderAndOwnedTemporaryKeys)
{
    const auto *node = SerializationContext::Get()->FindType("RegistrationOrderStruct");
    ASSERT_NE(node, nullptr);
    EXPECT_EQ(node->info->name, "RegistrationOrderStruct");

    std::vector<std::string> names;
    for (const auto &[name, member] : node->members) {
        (void)member;
        names.emplace_back(name);
    }
    EXPECT_EQ(names, (std::vector<std::string>{"zeta", "alpha", "mid"}));
}

TEST(SerializationTest, StaticMemberOnChangedAndTypeCheckedSetValue)
{
    StaticAndOnChangedStruct obj;
    StaticAndOnChangedStruct::sharedValue = 10;

    EXPECT_TRUE(SetValue(obj, "sharedValue", uint32_t{42}));
    EXPECT_EQ(StaticAndOnChangedStruct::sharedValue, 42u);
    EXPECT_EQ(*GetValueConst(obj, "sharedValue").GetAsConst<uint32_t>(), 42u);

    // Mismatched type must be rejected without corrupting memory.
    EXPECT_FALSE(SetValue(obj, "direct", 3.14));
    EXPECT_EQ(obj.direct, 0);
    EXPECT_TRUE(SetValue(obj, "direct", int32_t{99}));
    EXPECT_EQ(obj.direct, 99);

    const auto ref = GetMemberRef(obj, "direct");
    ASSERT_TRUE(static_cast<bool>(ref));
    EXPECT_EQ(ref.GetAs<int32_t>(), &obj.direct);

    const auto *member = GetTypeMember("direct", TypeInfo<StaticAndOnChangedStruct>::RegisteredId());
    ASSERT_NE(member, nullptr);
    ASSERT_NE(member->valueChangedFn, nullptr);
    member->valueChangedFn(&obj);
    EXPECT_EQ(obj.changedHits, 1);
}

TEST(SerializationTest, MemberFunctionConstRefArgsVoidReturnAndConstCheck)
{
    RefAndVoidMethodStruct obj;
    Any                    voidResult;
    EXPECT_TRUE(InvokeMemberFunction(obj, "SetLabelAndAdd", &voidResult, std::string("hello"), int32_t{5}));
    EXPECT_FALSE(static_cast<bool>(voidResult));
    EXPECT_EQ(obj.label, "hello");
    EXPECT_EQ(obj.count, 5);

    const RefAndVoidMethodStruct &constObj = obj;
    EXPECT_FALSE(InvokeMemberFunction(constObj, "SetLabelAndAdd", nullptr, std::string("blocked"), int32_t{1}));
    Any readResult;
    EXPECT_TRUE(InvokeMemberFunction(constObj, "ReadLabel", &readResult));
    ASSERT_NE(readResult.GetAsConst<std::string>(), nullptr);
    EXPECT_EQ(*readResult.GetAsConst<std::string>(), "hello");
}

TEST(SerializationTest, MakeAnyMultipleConstructorsPreservesRvalueArguments)
{
    Any matchedSecond = MakeAny<MultiCtorMoveStruct>(std::string("payload"), 2.5);
    ASSERT_NE(matchedSecond.GetAsConst<MultiCtorMoveStruct>(), nullptr);
    EXPECT_EQ(matchedSecond.GetAsConst<MultiCtorMoveStruct>()->text, "payload");
    EXPECT_DOUBLE_EQ(matchedSecond.GetAsConst<MultiCtorMoveStruct>()->number, 2.5);
}

TEST(SerializationTest, NameAndMatrix4BinaryRoundTrip)
{
    const Name srcName("SkyEngine.Reflection.Name");
    Matrix4    srcMat = Matrix4::Identity();
    srcMat[0][3]      = 1.5f;
    srcMat[2][1]      = -4.25f;
    srcMat[3][3]      = 7.0f;

    std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive      outArc(stream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveObject(&srcName, TypeInfo<Name>::RegisteredId());
        outBin.SaveObject(&srcMat, TypeInfo<Matrix4>::RegisteredId());
        ASSERT_TRUE(outBin.IsValid());
    }
    {
        Name               dstName;
        Matrix4            dstMat{};
        IStreamArchive     inArc(stream);
        BinaryInputArchive inBin(inArc);
        inBin.LoadObject(&dstName, TypeInfo<Name>::RegisteredId());
        inBin.LoadObject(&dstMat, TypeInfo<Matrix4>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
        EXPECT_EQ(dstName, srcName);
        for (uint32_t i = 0; i < 16; ++i) {
            EXPECT_FLOAT_EQ(dstMat.v[i], srcMat.v[i]);
        }
    }
}

TEST(SerializationTest, EnumRangeValidationAndLateTouchedEnumUnderlyingId)
{
    EXPECT_TRUE(g_lateTouchedHadEmptyUnderlying);
    EXPECT_EQ(TypeInfo<LateTouchedEnum>::RtInfo()->underlyingTypeId, TypeInfo<uint16_t>::RegisteredId());

    {
        LateTouchedEnumHolder src{LateTouchedEnum::ONE};
        std::stringstream     stream(std::ios::in | std::ios::out | std::ios::binary);
        {
            OStreamArchive      outArc(stream);
            BinaryOutputArchive outBin(outArc);
            outBin.SaveObject(&src, TypeInfo<LateTouchedEnumHolder>::RegisteredId());
            ASSERT_TRUE(outBin.IsValid());
        }
        LateTouchedEnumHolder dst{LateTouchedEnum::ZERO};
        IStreamArchive        inArc(stream);
        BinaryInputArchive    inBin(inArc);
        inBin.LoadObject(&dst, TypeInfo<LateTouchedEnumHolder>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
        EXPECT_EQ(dst.value, LateTouchedEnum::ONE);
    }

    // Binary: END value must fail and not overwrite existing valid output.
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        {
            OStreamArchive      outArc(stream);
            BinaryOutputArchive outBin(outArc);
            const uint32_t      badRaw = static_cast<uint32_t>(BoundedTestEnum::END);
            outBin.SaveValue(badRaw);
        }
        BoundedTestEnumHolder dst{BoundedTestEnum::MID};
        IStreamArchive        inArc(stream);
        BinaryInputArchive    inBin(inArc);
        inBin.LoadObject(&dst, TypeInfo<BoundedTestEnumHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_EQ(dst.mode, BoundedTestEnum::MID);
    }

    // JSON: LAST succeeds, END fails without overwriting destination.
    {
        const std::string validJson =
            std::string(R"({"classId":")") + TypeInfo<BoundedTestEnumHolder>::RegisteredId().ToString() + R"(","elements":{"mode":2}})";
        std::istringstream    inStream(validJson);
        IStreamArchive        inArc(inStream);
        JsonInputArchive      inJson(inArc);
        BoundedTestEnumHolder dst{BoundedTestEnum::FIRST};
        inJson.LoadValueObject(dst);
        EXPECT_TRUE(inJson.GetError().empty()) << inJson.GetError();
        EXPECT_EQ(dst.mode, BoundedTestEnum::LAST);
    }
    {
        const std::string invalidJson =
            std::string(R"({"classId":")") + TypeInfo<BoundedTestEnumHolder>::RegisteredId().ToString() + R"(","elements":{"mode":3}})";
        std::istringstream    inStream(invalidJson);
        IStreamArchive        inArc(inStream);
        JsonInputArchive      inJson(inArc);
        BoundedTestEnumHolder dst{BoundedTestEnum::MID};
        inJson.LoadValueObject(dst);
        EXPECT_FALSE(inJson.GetError().empty());
        EXPECT_EQ(dst.mode, BoundedTestEnum::MID);
    }
}

TEST(SerializationTest, AnyEqualsOnReflectedStructWithPaddingAndContainers)
{
    // Fill backing storage with different padding bytes before placement constructing identical values.
    alignas(PaddedNoOpEqStruct) uint8_t bufA[sizeof(PaddedNoOpEqStruct)];
    alignas(PaddedNoOpEqStruct) uint8_t bufB[sizeof(PaddedNoOpEqStruct)];
    std::memset(bufA, 0xAA, sizeof(bufA));
    std::memset(bufB, 0x55, sizeof(bufB));
    auto *a = new (bufA) PaddedNoOpEqStruct{};
    auto *b = new (bufB) PaddedNoOpEqStruct{};

    Any anyA = Any::Create(TypeInfo<PaddedNoOpEqStruct>::RtInfo(), a);
    Any anyB = Any::Create(TypeInfo<PaddedNoOpEqStruct>::RtInfo(), b);
    EXPECT_TRUE(anyA.Equals(anyB));

    b->list.push_back(4);
    Any anyC = Any::Create(TypeInfo<PaddedNoOpEqStruct>::RtInfo(), b);
    EXPECT_FALSE(anyA.Equals(anyC));

    a->~PaddedNoOpEqStruct();
    b->~PaddedNoOpEqStruct();
}

TEST(SerializationTest, UnregisterAndDuplicateEnumFunctionErrors)
{
    struct TempUnregType {
        int v = 0;
    };
    auto *context = SerializationContext::Get();
    context->Register<TempUnregType>("TempUnregType").Member<&TempUnregType::v>("v");
    const Uuid id = TypeInfo<TempUnregType>::RegisteredId();
    ASSERT_NE(context->FindTypeById(id), nullptr);
    ASSERT_NE(context->FindType("TempUnregType"), nullptr);

    EXPECT_TRUE(context->Unregister(id));
    EXPECT_EQ(context->FindTypeById(id), nullptr);
    EXPECT_EQ(context->FindType("TempUnregType"), nullptr);
    EXPECT_FALSE(context->Unregister(id));

    TypeNode                     enumNode;
    TypeFactory<BoundedTestEnum> enumFactory(enumNode);
    enumFactory.Enum(BoundedTestEnum::FIRST, "First");
    EXPECT_TRUE(enumFactory.GetStatus());
    enumFactory.Enum(BoundedTestEnum::FIRST, "FirstDup");
    EXPECT_EQ(enumFactory.GetStatus().code, serialize::RegistrationError::DUPLICATE_ENUM);

    TypeNode                            fnNode;
    TypeFactory<RefAndVoidMethodStruct> fnFactory(fnNode);
    fnFactory.MemberFunction<&RefAndVoidMethodStruct::ReadLabel>("Read");
    EXPECT_TRUE(fnFactory.GetStatus());
    fnFactory.MemberFunction<&RefAndVoidMethodStruct::ReadLabel>("Read");
    EXPECT_EQ(fnFactory.GetStatus().code, serialize::RegistrationError::DUPLICATE_FUNCTION);
}

TEST(SerializationTest, VerifyAllMembersRegisteredDetectsMissingFields)
{
    TypeNode                       completeNode;
    TypeFactory<VerifiedAggregate> complete(completeNode);
    complete.Member<&VerifiedAggregate::a>("a")
        .Member<&VerifiedAggregate::b>("b")
        .Member<&VerifiedAggregate::c>("c")
        .Member<&VerifiedAggregate::ignoredStatic>("ignoredStatic")
        .VerifyAllMembersRegistered();
    EXPECT_TRUE(complete.GetStatus());

    TypeNode                       incompleteNode;
    TypeFactory<VerifiedAggregate> incomplete(incompleteNode);
    incomplete.Member<&VerifiedAggregate::a>("a")
        .Member<&VerifiedAggregate::b>("b")
        .VerifyAllMembersRegistered();
    EXPECT_FALSE(incomplete.GetStatus());
    EXPECT_EQ(incomplete.GetStatus().code, serialize::RegistrationError::INCOMPLETE_MEMBERS);

    EXPECT_EQ(MakeTypeId("LateSeqElem"), TypeInfo<LateSeqElem>::RegisteredId());
}

TEST(SerializationTest, FixedArrayOptionalAndAssociativeRoundTripAndEquals)
{
    CompositeContainersHolder src;
    src.coords     = {10, 20, 30};
    src.optInt     = 77;
    src.optElem    = std::nullopt;
    src.namedElems = {{"first", LateSeqElem{1, "alpha"}}, {"second", LateSeqElem{2, "beta"}}};
    src.idLabels   = {{7, "seven"}, {9, "nine"}};
    src.tags       = {"render", "weather"};

    // JSON round-trip
    std::stringstream jsonStream;
    {
        OStreamArchive    outArc(jsonStream);
        JsonOutputArchive outJson(outArc);
        outJson.SaveValueObject(src);
    }
    const std::string jsonText = jsonStream.str();
    EXPECT_NE(jsonText.find("\"optElem\": null"), std::string::npos);
    EXPECT_NE(jsonText.find("\"first\""), std::string::npos);

    CompositeContainersHolder jsonDst;
    jsonDst.optElem    = LateSeqElem{999, "stale"};
    jsonDst.namedElems = {{"stale", LateSeqElem{0, "x"}}};
    jsonDst.tags       = {"stale"};
    {
        std::istringstream inStream(jsonText);
        IStreamArchive     inArc(inStream);
        JsonInputArchive   inJson(inArc);
        inJson.LoadValueObject(jsonDst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
    }
    EXPECT_EQ(jsonDst.coords, src.coords);
    EXPECT_EQ(jsonDst.optInt, src.optInt);
    EXPECT_FALSE(jsonDst.optElem.has_value());
    ASSERT_EQ(jsonDst.namedElems.size(), 2u);
    EXPECT_EQ(jsonDst.namedElems.at("first").tag, "alpha");
    EXPECT_EQ(jsonDst.namedElems.at("second").id, 2);
    EXPECT_EQ(jsonDst.idLabels, src.idLabels);
    EXPECT_EQ(jsonDst.tags, src.tags);

    // Binary round-trip with engaged optElem and disengaged optInt
    CompositeContainersHolder src2 = src;
    src2.optInt                    = std::nullopt;
    src2.optElem                   = LateSeqElem{55, "engaged"};
    std::stringstream binStream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive      outArc(binStream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveObject(&src2, TypeInfo<CompositeContainersHolder>::RegisteredId());
        ASSERT_TRUE(outBin.IsValid());
    }
    CompositeContainersHolder binDst;
    binDst.optInt = 123;
    {
        IStreamArchive     inArc(binStream);
        BinaryInputArchive inBin(inArc);
        inBin.LoadObject(&binDst, TypeInfo<CompositeContainersHolder>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
    }
    EXPECT_EQ(binDst.coords, src2.coords);
    EXPECT_FALSE(binDst.optInt.has_value());
    ASSERT_TRUE(binDst.optElem.has_value());
    EXPECT_EQ(binDst.optElem->id, 55);
    EXPECT_EQ(binDst.optElem->tag, "engaged");
    EXPECT_EQ(binDst.namedElems.size(), 2u);
    EXPECT_EQ(binDst.idLabels, src2.idLabels);
    EXPECT_EQ(binDst.tags, src2.tags);

    // Any::Equals across composite containers
    const Any anyA(src2);
    const Any anyB(binDst);
    EXPECT_TRUE(anyA.Equals(anyB));

    binDst.tags.insert("extra");
    EXPECT_FALSE(anyA.Equals(Any(binDst)));

    // Fixed array length mismatch in JSON must fail
    const std::string badArrayJson = std::string(R"({"classId":")") +
                                     TypeInfo<CompositeContainersHolder>::RegisteredId().ToString() +
                                     R"(","elements":{"coords":[1,2]}})";
    {
        std::istringstream        inStream(badArrayJson);
        IStreamArchive            inArc(inStream);
        JsonInputArchive          inJson(inArc);
        CompositeContainersHolder badDst;
        inJson.LoadValueObject(badDst);
        EXPECT_FALSE(inJson.GetError().empty());
    }
}

TEST(SerializationTest, NestedCompositeContainersAndOptionalEdgeCases)
{
    NestedCompositeHolder src;
    src.groupedIds = {{"a", {1, 2, 3}}, {"empty", {}}};
    src.optNumbers = std::vector<int32_t>{};
    src.optVec     = Vector3{1.f, 2.f, 3.f};
    src.sparseInts = {std::nullopt, 42, std::nullopt, -7};
    src.pairs      = {{{10, 20}, {30, 40}}};

    // JSON round-trip
    std::stringstream jsonStream;
    {
        OStreamArchive    outArc(jsonStream);
        JsonOutputArchive outJson(outArc);
        outJson.SaveValueObject(src);
    }
    NestedCompositeHolder jsonDst;
    {
        std::istringstream inStream(jsonStream.str());
        IStreamArchive     inArc(inStream);
        JsonInputArchive   inJson(inArc);
        inJson.LoadValueObject(jsonDst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
    }
    EXPECT_EQ(jsonDst.groupedIds, src.groupedIds);
    ASSERT_TRUE(jsonDst.optNumbers.has_value());
    EXPECT_TRUE(jsonDst.optNumbers->empty());
    ASSERT_TRUE(jsonDst.optVec.has_value());
    EXPECT_FLOAT_EQ(jsonDst.optVec->x, 1.f);
    EXPECT_FLOAT_EQ(jsonDst.optVec->y, 2.f);
    EXPECT_FLOAT_EQ(jsonDst.optVec->z, 3.f);
    EXPECT_EQ(jsonDst.sparseInts, src.sparseInts);
    EXPECT_EQ(jsonDst.pairs, src.pairs);

    // Binary round-trip
    std::stringstream binStream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive      outArc(binStream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveObject(&src, TypeInfo<NestedCompositeHolder>::RegisteredId());
        ASSERT_TRUE(outBin.IsValid());
    }
    NestedCompositeHolder binDst;
    {
        IStreamArchive     inArc(binStream);
        BinaryInputArchive inBin(inArc);
        inBin.LoadObject(&binDst, TypeInfo<NestedCompositeHolder>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
    }
    EXPECT_TRUE(Any(src).Equals(Any(binDst)));

    // Empty JSON array for std::optional<Vector3> must error AND preserve prior value.
    const std::string badOptVecJson = std::string(R"({"classId":")") + TypeInfo<NestedCompositeHolder>::RegisteredId().ToString() +
                                      R"(","elements":{"optVec":[]}})";
    {
        std::istringstream    inStream(badOptVecJson);
        IStreamArchive        inArc(inStream);
        JsonInputArchive      inJson(inArc);
        NestedCompositeHolder badDst;
        badDst.optVec = Vector3{9.f, 9.f, 9.f};
        inJson.LoadValueObject(badDst);
        EXPECT_FALSE(inJson.GetError().empty());
        ASSERT_TRUE(badDst.optVec.has_value());
        EXPECT_FLOAT_EQ(badDst.optVec->x, 9.f);
        EXPECT_FLOAT_EQ(badDst.optVec->y, 9.f);
        EXPECT_FLOAT_EQ(badDst.optVec->z, 9.f);
    }
}

TEST(SerializationTest, BinaryRejectsOversizedCountAndValidates64BitEnumAndJsonSkipsVisitor)
{
    // Corrupt binary stream with huge sequence count must fail without allocating.
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        {
            OStreamArchive      outArc(stream);
            BinaryOutputArchive outBin(outArc);
            const uint32_t      hugeCount = 0xFFFFFFFFu;
            outBin.SaveValue(hugeCount);
        }
        OuterRegisteredFirst dst;
        IStreamArchive       inArc(stream);
        BinaryInputArchive   inBin(inArc);
        inBin.LoadObject(&dst, TypeInfo<OuterRegisteredFirst>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_TRUE(dst.items.empty());
    }

    // 64-bit enum (>32-bit value) range validation in both Binary and JSON.
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        {
            OStreamArchive      outArc(stream);
            BinaryOutputArchive outBin(outArc);
            outBin.SaveValue(static_cast<uint64_t>(Bounded64Enum::HIGH));
            outBin.SaveValue(static_cast<uint64_t>(Bounded64Enum::END));
        }
        IStreamArchive      inArc(stream);
        BinaryInputArchive  inBin(inArc);
        Bounded64EnumHolder dst{Bounded64Enum::LOW};
        inBin.LoadObject(&dst, TypeInfo<Bounded64EnumHolder>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
        EXPECT_EQ(dst.value, Bounded64Enum::HIGH);
        inBin.LoadObject(&dst, TypeInfo<Bounded64EnumHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_EQ(dst.value, Bounded64Enum::HIGH);
    }
    {
        const std::string validJson = std::string(R"({"classId":")") + TypeInfo<Bounded64EnumHolder>::RegisteredId().ToString() +
                                      R"(","elements":{"value":)" + std::to_string(static_cast<uint64_t>(Bounded64Enum::HIGH)) + R"(}})";
        std::istringstream  inStream(validJson);
        IStreamArchive      inArc(inStream);
        JsonInputArchive    inJson(inArc);
        Bounded64EnumHolder dst{Bounded64Enum::LOW};
        inJson.LoadValueObject(dst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
        EXPECT_EQ(dst.value, Bounded64Enum::HIGH);

        const std::string badJson = std::string(R"({"classId":")") + TypeInfo<Bounded64EnumHolder>::RegisteredId().ToString() +
                                    R"(","elements":{"value":)" + std::to_string(static_cast<uint64_t>(Bounded64Enum::END)) + R"(}})";
        std::istringstream inBadStream(badJson);
        IStreamArchive     inBadArc(inBadStream);
        JsonInputArchive   inBadJson(inBadArc);
        inBadJson.LoadValueObject(dst);
        EXPECT_FALSE(inBadJson.GetError().empty());
        EXPECT_EQ(dst.value, Bounded64Enum::HIGH);
    }

    // JsonOutputArchive skips non-serializable SequenceVisitor without emitting an orphan key.
    {
        JsonSkipVisitorHolder src;
        src.kept = 321;
        std::stringstream jsonStream;
        {
            OStreamArchive    outArc(jsonStream);
            JsonOutputArchive outJson(outArc);
            outJson.SaveValueObject(src);
        }
        EXPECT_EQ(jsonStream.str().find("\"visitor\""), std::string::npos);
        JsonSkipVisitorHolder dst;
        std::istringstream    inStream(jsonStream.str());
        IStreamArchive        inArc(inStream);
        JsonInputArchive      inJson(inArc);
        inJson.LoadValueObject(dst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
        EXPECT_EQ(dst.kept, 321);
    }
}

TEST(SerializationTest, GetterSetterCompositeContainersJsonAndBinaryRoundTrip)
{
    AccessorContainersHolder src;
    src.SetVec({10, 20, 30});
    src.SetArr({4, 5});
    src.SetOpt(99);
    src.SetMap({{"alpha", 1}, {"beta", 2}});

    std::stringstream jsonStream;
    {
        OStreamArchive    outArc(jsonStream);
        JsonOutputArchive outJson(outArc);
        outJson.SaveValueObject(src);
    }
    AccessorContainersHolder jsonDst;
    {
        IStreamArchive   inArc(jsonStream);
        JsonInputArchive inJson(inArc);
        inJson.LoadValueObject(jsonDst);
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
    }
    EXPECT_EQ(jsonDst.GetVec(), src.GetVec());
    EXPECT_EQ(jsonDst.GetArr(), src.GetArr());
    EXPECT_EQ(jsonDst.GetOpt(), src.GetOpt());
    EXPECT_EQ(jsonDst.GetMap(), src.GetMap());

    std::stringstream binStream(std::ios::in | std::ios::out | std::ios::binary);
    {
        OStreamArchive      outArc(binStream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveObject(&src, TypeInfo<AccessorContainersHolder>::RegisteredId());
        ASSERT_TRUE(outBin.IsValid());
    }
    AccessorContainersHolder binDst;
    {
        IStreamArchive     inArc(binStream);
        BinaryInputArchive inBin(inArc);
        inBin.LoadObject(&binDst, TypeInfo<AccessorContainersHolder>::RegisteredId());
        ASSERT_TRUE(inBin.IsValid());
    }
    EXPECT_EQ(binDst.GetVec(), src.GetVec());
    EXPECT_EQ(binDst.GetArr(), src.GetArr());
    EXPECT_EQ(binDst.GetOpt(), src.GetOpt());
    EXPECT_EQ(binDst.GetMap(), src.GetMap());
}

TEST(SerializationTest, ArchiveMalformedCompositeContainersAndScopeBalance)
{
    // Binary: fixed array count mismatch, invalid optional tag, truncated optional payload, oversized map count.
    {
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        OStreamArchive      outArc(stream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveValue(uint32_t{2}); // coords expects 3
        IStreamArchive            inArc(stream);
        BinaryInputArchive        inBin(inArc);
        CompositeContainersHolder dst;
        inBin.LoadObject(&dst, TypeInfo<CompositeContainersHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
    }
    {
        // Valid coords (3 ints) followed by invalid optional hasValue=2 -> optInt must stay intact.
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        OStreamArchive      outArc(stream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveValue(uint32_t{3});
        outBin.SaveValue(int32_t{1});
        outBin.SaveValue(int32_t{2});
        outBin.SaveValue(int32_t{3});
        outBin.SaveValue(uint8_t{2});
        IStreamArchive            inArc(stream);
        BinaryInputArchive        inBin(inArc);
        CompositeContainersHolder dst;
        dst.optInt = 55;
        inBin.LoadObject(&dst, TypeInfo<CompositeContainersHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_EQ(dst.optInt, 55);
    }
    {
        // Valid coords + hasValue=1 but truncated int32 payload -> optInt must stay intact.
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        OStreamArchive      outArc(stream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveValue(uint32_t{3});
        outBin.SaveValue(int32_t{1});
        outBin.SaveValue(int32_t{2});
        outBin.SaveValue(int32_t{3});
        outBin.SaveValue(uint8_t{1});
        outBin.SaveValue(uint8_t{0xAB}); // truncated 1 byte instead of 4
        IStreamArchive            inArc(stream);
        BinaryInputArchive        inBin(inArc);
        CompositeContainersHolder dst;
        dst.optInt = 88;
        inBin.LoadObject(&dst, TypeInfo<CompositeContainersHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_EQ(dst.optInt, 88);
    }
    {
        // Oversized associative map count in binary stream must invalidate without OOM.
        std::stringstream stream(std::ios::in | std::ios::out | std::ios::binary);
        OStreamArchive      outArc(stream);
        BinaryOutputArchive outBin(outArc);
        outBin.SaveValue(uint32_t{3});
        outBin.SaveValue(int32_t{0});
        outBin.SaveValue(int32_t{0});
        outBin.SaveValue(int32_t{0});
        outBin.SaveValue(uint8_t{0}); // optInt nullopt
        outBin.SaveValue(uint8_t{0}); // optElem nullopt
        outBin.SaveValue(uint32_t{0xFFFFFFFFu}); // namedElems huge count
        IStreamArchive            inArc(stream);
        BinaryInputArchive        inBin(inArc);
        CompositeContainersHolder dst;
        inBin.LoadObject(&dst, TypeInfo<CompositeContainersHolder>::RegisteredId());
        EXPECT_FALSE(inBin.IsValid());
        EXPECT_TRUE(dst.namedElems.empty());
    }

    // JSON malformed containers must set error AND keep parent scope balanced.
    const std::string holderId = TypeInfo<CompositeContainersHolder>::RegisteredId().ToString();
    const std::string seqId    = TypeInfo<OuterRegisteredFirst>::RegisteredId().ToString();
    const std::vector<std::pair<std::string, bool>> malformedCases = {
        {R"({"classId":")" + seqId + R"(","elements":{"items":123}})", true},
        {R"({"classId":")" + holderId + R"(","elements":{"coords":"bad"}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"namedElems":[1,2]}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"idLabels":123}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"idLabels":[123]}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"idLabels":[{"value":"x"}]}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"idLabels":[{"key":1}]}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"tags":123}})", false},
        {R"({"classId":")" + holderId + R"(","elements":{"tags":[123]}})", false},
    };
    for (const auto &[payload, isSeqHolder] : malformedCases) {
        SCOPED_TRACE(payload);
        std::istringstream inStream(std::string(R"({"value":)") + payload + R"(,"tail":7})");
        IStreamArchive     inArc(inStream);
        JsonInputArchive   inJson(inArc);
        ASSERT_TRUE(inJson.Start("value"));
        if (isSeqHolder) {
            OuterRegisteredFirst dst;
            inJson.LoadValueObject(dst);
        } else {
            CompositeContainersHolder dst;
            inJson.LoadValueObject(dst);
        }
        EXPECT_FALSE(inJson.GetError().empty());
        inJson.End();
        EXPECT_TRUE(inJson.HasMember("tail"));
    }

    // JsonInputArchive::LoadValueById(const Uuid&) returning Any.
    {
        LateSeqElem src{42, "loaded-any"};
        std::stringstream stream;
        {
            OStreamArchive    outArc(stream);
            JsonOutputArchive outJson(outArc);
            outJson.SaveValueObject(src);
        }
        IStreamArchive   inArc(stream);
        JsonInputArchive inJson(inArc);
        const Any        loaded = inJson.LoadValueById(TypeInfo<LateSeqElem>::RegisteredId());
        ASSERT_TRUE(inJson.GetError().empty()) << inJson.GetError();
        ASSERT_NE(loaded.GetAsConst<LateSeqElem>(), nullptr);
        EXPECT_EQ(loaded.GetAsConst<LateSeqElem>()->id, 42);
        EXPECT_EQ(loaded.GetAsConst<LateSeqElem>()->tag, "loaded-any");
    }
}

TEST(SerializationTest, AnyEqualsCompositeContainerViewsAndGetterOnlyMembers)
{
    // PaddedNoOpEqStruct has no operator==, so container EqualsRawImpl view branches execute directly.
    NonEqContainerEqualsHolder a;
    a.vec        = {PaddedNoOpEqStruct{1, 10, "a", {1}}, PaddedNoOpEqStruct{2, 20, "b", {2}}};
    a.arr        = {PaddedNoOpEqStruct{3, 30, "c", {3}}, PaddedNoOpEqStruct{4, 40, "d", {4}}};
    a.opt        = PaddedNoOpEqStruct{5, 50, "e", {5}};
    a.map["k1"]  = PaddedNoOpEqStruct{6, 60, "f", {6}};
    NonEqContainerEqualsHolder b = a;

    EXPECT_TRUE(Any(a).Equals(Any(b)));

    b.vec[1].num = 99;
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b.vec.pop_back();
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b = a;

    b.arr[0].name = "changed";
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b = a;

    b.opt.reset();
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    a.opt.reset();
    EXPECT_TRUE(Any(a).Equals(Any(b)));
    a.opt = PaddedNoOpEqStruct{5, 50, "e", {5}};
    b.opt = PaddedNoOpEqStruct{5, 51, "e", {5}};
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b = a;

    b.map["k1"].flag = 9;
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b = a;
    b.map.erase("k1");
    b.map["k2"] = PaddedNoOpEqStruct{6, 60, "f", {6}};
    EXPECT_FALSE(Any(a).Equals(Any(b)));
    b.map["k1"] = PaddedNoOpEqStruct{6, 60, "f", {6}};
    EXPECT_FALSE(Any(a).Equals(Any(b)));

    // Getter-only reflected struct (addressFn == nullptr) uses getterConstFn path in EqualsRawImpl.
    EXPECT_TRUE(Any(GetterOnlyEqualsStruct{7, "ok"}).Equals(Any(GetterOnlyEqualsStruct{7, "ok"})));
    EXPECT_FALSE(Any(GetterOnlyEqualsStruct{7, "ok"}).Equals(Any(GetterOnlyEqualsStruct{8, "ok"})));
    EXPECT_FALSE(Any(GetterOnlyEqualsStruct{7, "ok"}).Equals(Any(GetterOnlyEqualsStruct{7, "diff"})));
}

TEST(SerializationTest, OrderedMapsCopyMovePointerStabilityAndFluentMetadataHelpers)
{
    // OrderedMemberMap / OrderedEnumMap / OrderedFunctionMap copy & move (ctor + assign) keep owned SSO & heap keys valid.
    const std::string longKey = "member_key_exceeding_small_string_optimization_threshold_0123456789";
    const std::string longVal = "enum_label_exceeding_small_string_optimization_threshold_0123456789";
    const std::string longFn  = "func_name_exceeding_small_string_optimization_threshold_0123456789";

    serialize::OrderedMemberMap   copiedMembers;
    serialize::OrderedMemberMap   movedMembers;
    serialize::OrderedEnumMap     copiedEnums;
    serialize::OrderedFunctionMap copiedFuncs;
    std::optional<serialize::OrderedMemberMap> copyCtorMembers;
    std::optional<serialize::OrderedMemberMap> moveCtorMembers;
    {
        std::string                 tmpKey = longKey;
        std::string                 tmpVal = longVal;
        std::string                 tmpFn  = longFn;
        serialize::OrderedMemberMap srcMembers;
        srcMembers.emplace(tmpKey, serialize::TypeMemberNode{TypeInfo<int32_t>::RtInfo(), false, false});
        srcMembers.emplace("alpha", serialize::TypeMemberNode{TypeInfo<float>::RtInfo(), false, false});
        tmpKey.assign(tmpKey.size(), 'X');

        copyCtorMembers.emplace(srcMembers);
        copiedMembers = srcMembers;
        serialize::OrderedMemberMap moveSrc(srcMembers);
        moveCtorMembers.emplace(std::move(moveSrc));
        movedMembers = std::move(srcMembers);

        serialize::OrderedEnumMap srcEnums;
        srcEnums.emplace(2u, tmpVal);
        srcEnums.emplace(1u, "One");
        tmpVal.assign(tmpVal.size(), 'Y');
        copiedEnums = srcEnums;

        serialize::OrderedFunctionMap srcFuncs;
        srcFuncs.emplace(tmpFn, serialize::MemberFunctionNode{0});
        srcFuncs.emplace("First", serialize::MemberFunctionNode{1});
        tmpFn.assign(tmpFn.size(), 'Z');
        copiedFuncs = srcFuncs;
    }
    EXPECT_TRUE(copiedMembers.contains(longKey));
    EXPECT_TRUE(copiedMembers.contains("alpha"));
    EXPECT_EQ(copiedMembers.begin()->first, longKey);
    EXPECT_EQ(copyCtorMembers->begin()->first, longKey);
    EXPECT_EQ(moveCtorMembers->begin()->first, longKey);
    EXPECT_EQ(movedMembers.begin()->first, longKey);
    EXPECT_EQ(copiedEnums.at(2u), longVal);
    EXPECT_EQ(copiedEnums.begin()->second, longVal);
    EXPECT_TRUE(copiedFuncs.contains(longFn));
    EXPECT_EQ(copiedFuncs.begin()->first, longFn);

    // Fluent MemberFactory shortcuts + ExpectMemberCount + MemberNoSetter + SetValueAny + GetMemberConstRef.
    const auto *node = SerializationContext::Get()->FindType("NonAggregateFluentClass");
    ASSERT_NE(node, nullptr);
    EXPECT_TRUE(node->registrationStatus);
    EXPECT_TRUE(IsReplicated(node->members.at("replicatedId")));

    const auto &assetProps = node->members.at("assetRef").properties;
    const auto  assetIt    = assetProps.find(static_cast<uint32_t>(CommonPropertyKey::ASSET_TYPE));
    ASSERT_NE(assetIt, assetProps.end());
    ASSERT_NE(assetIt->second.GetAsConst<std::string>(), nullptr);
    EXPECT_EQ(*assetIt->second.GetAsConst<std::string>(), "Texture");

    const auto &weightProps = node->members.at("weight").properties;
    const auto  defIt       = weightProps.find(static_cast<uint32_t>(CommonPropertyKey::PERSISTENCE_DEFAULT));
    ASSERT_NE(defIt, weightProps.end());
    ASSERT_NE(defIt->second.GetAsConst<float>(), nullptr);
    EXPECT_FLOAT_EQ(*defIt->second.GetAsConst<float>(), 2.5f);

    NonAggregateFluentClass obj;
    const Uuid              typeId = TypeInfo<NonAggregateFluentClass>::RegisteredId();
    EXPECT_FALSE(SetValueAny(&obj, typeId, "weight", Any{}));
    EXPECT_FALSE(SetValueAny(&obj, typeId, "weight", Any(int32_t{3})));
    EXPECT_TRUE(SetValueAny(&obj, typeId, "weight", Any(4.25f)));
    EXPECT_FLOAT_EQ(obj.weight, 4.25f);

    const AnyConstRef cref = GetMemberConstRef(obj, "weight");
    ASSERT_TRUE(static_cast<bool>(cref));
    ASSERT_NE(cref.GetAsConst<float>(), nullptr);
    EXPECT_FLOAT_EQ(*cref.GetAsConst<float>(), 4.25f);

    const auto &triggerMember = node->members.at("trigger");
    ASSERT_NE(triggerMember.valueChangedFn, nullptr);
    triggerMember.valueChangedFn(&obj);
    EXPECT_EQ(obj.notifyCount, 1);

    // ExpectMemberCount detects mismatch on non-aggregate types.
    TypeNode                             badNode;
    TypeFactory<NonAggregateFluentClass> badFactory(badNode);
    badFactory.Member<&NonAggregateFluentClass::weight>("weight").ExpectMemberCount(2);
    EXPECT_EQ(badFactory.GetStatus().code, serialize::RegistrationError::INCOMPLETE_MEMBERS);
}

TEST(SerializationTest, SerializationContextConcurrentReads)
{
    auto      *context = SerializationContext::Get();
    const Uuid idA     = TypeInfo<CompositeContainersHolder>::RegisteredId();
    const Uuid idB     = TypeInfo<NestedCompositeHolder>::RegisteredId();

    std::vector<std::thread> threads;
    std::vector<bool>        ok(8, false);
    for (size_t i = 0; i < ok.size(); ++i) {
        threads.emplace_back([&, i]() {
            bool allGood = true;
            for (int iter = 0; iter < 500; ++iter) {
                const auto *byNameA = context->FindType("CompositeContainersHolder");
                const auto *byIdA   = context->FindTypeById(idA);
                const auto *byNameB = context->FindType("NestedCompositeHolder");
                const auto *byIdB   = context->FindTypeById(idB);
                if (byNameA == nullptr || byNameA != byIdA || byNameB == nullptr || byNameB != byIdB) {
                    allGood = false;
                    break;
                }
            }
            ok[i] = allGood;
        });
    }
    for (auto &t : threads) {
        t.join();
    }
    for (bool result : ok) {
        EXPECT_TRUE(result);
    }
}
