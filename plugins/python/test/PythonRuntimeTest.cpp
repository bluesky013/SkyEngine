//
// Created by blues on 2024/6/2.
//

#include <gtest/gtest.h>

#include <core/environment/Environment.h>
#include <framework/serialization/SerializationContext.h>
#include <framework/world/Actor.h>
#include <framework/world/TransformComponent.h>
#include <framework/world/World.h>
#include <framework/world/WorldSubSystemRegistry.h>
#include <python/PythonApi.h>
#include <python/PythonEngine.h>
#include <script/ScriptBackendRegistry.h>
#include <script/ScriptComponent.h>
#include <script/ScriptValue.h>
#include <script/ScriptWorldSubSystem.h>

#include <array>
#include <cstdint>
#include <cstdio>
#include <fstream>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

using namespace sky;
using namespace sky::py;
using namespace sky::script;

enum class BindColor : uint32_t { Red = 1, Green = 2, Blue = 3 };
enum class BindSignedOffset : int8_t { Neg = -5, Zero = 0, Pos = 3 };

struct BindNested {
    int8_t  tinySigned = -1;
    int16_t shortVal   = -320;
    float   weight     = 1.0f;
};

struct BindObject {
    float                          x      = 0.f;
    BindColor                      color  = BindColor::Red;
    BindSignedOffset               offset = BindSignedOffset::Neg;
    BindNested                     nested;
    std::vector<int32_t>           items;
    std::vector<std::string>       labels;
    std::array<float, 3>           triple{1.0f, 2.0f, 3.0f};
    std::optional<int32_t>         maybeValue;
    std::map<std::string, int32_t> scores;
    std::set<std::string>          uniqueTags;

    int32_t Add(int32_t value) const
    {
        return static_cast<int32_t>(x) + value;
    }

    void Scale(float factor)
    {
        x *= factor;
    }
};

static void RegisterBindTestTypes()
{
    auto *context = SerializationContext::Get();
    context->Register<BindColor>("BindColor")
        .Enum(BindColor::Red, "Red")
        .Enum(BindColor::Green, "Green")
        .Enum(BindColor::Blue, "Blue");
    context->Register<BindSignedOffset>("BindSignedOffset")
        .Enum(BindSignedOffset::Neg, "Neg")
        .Enum(BindSignedOffset::Zero, "Zero")
        .Enum(BindSignedOffset::Pos, "Pos");
    context->Register<BindNested>("BindNested")
        .Member<&BindNested::tinySigned>("tinySigned")
        .Member<&BindNested::shortVal>("shortVal")
        .Member<&BindNested::weight>("weight");
    context->Register<BindObject>("BindObject")
        .Member<&BindObject::x>("x")
        .Member<&BindObject::color>("color")
        .Member<&BindObject::offset>("offset")
        .Member<&BindObject::nested>("nested")
        .Member<&BindObject::items>("items")
        .Member<&BindObject::labels>("labels")
        .Member<&BindObject::triple>("triple")
        .Member<&BindObject::maybeValue>("maybeValue")
        .Member<&BindObject::scores>("scores")
        .Member<&BindObject::uniqueTags>("uniqueTags")
        .MemberFunction<&BindObject::Add>("Add")
        .MemberFunction<&BindObject::Scale>("Scale");
    ScriptComponent::Reflect(context);
    ScriptWorldSubSystem::RegisterWorldSubSystem();
}

int main(int argc, char *argv[])
{
    testing::InitGoogleTest(&argc, argv);
    PythonAttachEnvironment(Environment::Get());
    RegisterBindTestTypes();
    return RUN_ALL_TESTS();
}

TEST(PythonRuntimeTest, InitRequiresEnvironment)
{
    auto *savedEnv = Environment::Get();
    PythonDetachEnvironment();
    EXPECT_FALSE(PythonInit());
    PythonAttachEnvironment(savedEnv);
    EXPECT_TRUE(PythonInit());
    PythonShutdown();
}

TEST(PythonRuntimeTest, InitRunShutdownAndDiagnostics)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    auto *engine = PythonEngine::Get();
    EXPECT_TRUE(engine->EvalString("value = 40 + 2", "inline_ok.py").Ok());

    const auto syntaxDiag = engine->EvalString("def broken(:", "broken.py");
    EXPECT_EQ(syntaxDiag.code, ScriptErrorCode::COMPILE_ERROR);
    EXPECT_EQ(syntaxDiag.sourceName, "broken.py");
    EXPECT_GT(syntaxDiag.line, 0u);

    const auto runtimeDiag = engine->EvalString("def boom():\n    return 1 / 0\nboom()\n", "boom.py");
    EXPECT_EQ(runtimeDiag.code, ScriptErrorCode::RUNTIME_ERROR);
    EXPECT_EQ(runtimeDiag.sourceName, "boom.py");
    EXPECT_EQ(runtimeDiag.line, 2u);
    EXPECT_FALSE(runtimeDiag.traceback.empty());

    // Directory path is rejected cleanly with IO_ERROR.
    EXPECT_EQ(engine->RunFile(".").code, ScriptErrorCode::IO_ERROR);

    PythonShutdown();
}

TEST(PythonRuntimeTest, RunFileBomAndInvokeGlobal)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_FALSE(PythonRunFile("no_such_script_does_not_exist.py"));

    const std::string path = "python_runfile_test.py";
    {
        std::ofstream file(path, std::ios::binary);
        ASSERT_TRUE(file.is_open());
        file << "\xEF\xBB\xBF";
        file << "runfile_value = 6 * 7\n";
        file << "def mul_add(a, b):\n";
        file << "    return a * b + 1\n";
        file << "assert runfile_value == 42\n";
    }

    EXPECT_TRUE(PythonRunFile(path.c_str()));
    EXPECT_TRUE(PythonRunString("assert runfile_value == 42"));
    std::remove(path.c_str());

    const std::array<Any, 2> args{Any(static_cast<int32_t>(6)), Any(static_cast<int32_t>(7))};
    Any                      result;
    const auto               diag = PythonEngine::Get()->InvokeGlobal("mul_add", args, &result);
    ASSERT_TRUE(diag.Ok());
    ASSERT_NE(result.GetAsConst<int64_t>(), nullptr);
    EXPECT_EQ(*result.GetAsConst<int64_t>(), 43);

    PythonShutdown();
}

TEST(PythonRuntimeTest, HostGlobalsBorrowedInPlaceAndConstSafety)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    auto      *engine = PythonEngine::Get();
    BindObject hostObj;
    hostObj.x = 4.0f;

    ASSERT_TRUE(engine->SetGlobal("host_obj", ScriptObject::Borrow(hostObj)).Ok());
    ASSERT_TRUE(engine->SetGlobal("const_obj", ScriptObject::Borrow(std::as_const(hostObj))).Ok());

    EXPECT_TRUE(engine->EvalString(
        "host_obj.nested.weight = 11.5\n"
        "host_obj.items = [7, 8, 9]\n"
        "host_obj.scores = {'boss': 500}\n"
        "host_obj.Scale(2.5)\n"
        "assert const_obj.Add(3) == 13\n"
        "py_number = 123\n"
        "py_text = 'ready'\n").Ok());

    EXPECT_FLOAT_EQ(hostObj.x, 10.0f);
    EXPECT_FLOAT_EQ(hostObj.nested.weight, 11.5f);
    ASSERT_EQ(hostObj.items.size(), 3u);
    EXPECT_EQ(hostObj.items[2], 9);
    EXPECT_EQ(hostObj.scores["boss"], 500);

    // Const borrowed object rejects mutations and non-const methods.
    EXPECT_FALSE(engine->EvalString("const_obj.x = 1.0").Ok());
    EXPECT_FALSE(engine->EvalString("const_obj.Scale(2.0)").Ok());

    Any readNum;
    ASSERT_TRUE(engine->GetGlobal("py_number", readNum).Ok());
    ASSERT_NE(readNum.GetAsConst<int64_t>(), nullptr);
    EXPECT_EQ(*readNum.GetAsConst<int64_t>(), 123);

    Any readStr;
    ASSERT_TRUE(engine->GetGlobal("py_text", readStr).Ok());
    ASSERT_NE(readStr.GetAsConst<std::string>(), nullptr);
    EXPECT_EQ(*readStr.GetAsConst<std::string>(), "ready");

    Any readObj;
    ASSERT_TRUE(engine->GetGlobal("host_obj", readObj).Ok());
    ASSERT_NE(readObj.GetAsConst<BindObject>(), nullptr);
    EXPECT_FLOAT_EQ(readObj.GetAsConst<BindObject>()->x, 10.0f);

    PythonShutdown();
}

TEST(PythonRuntimeTest, ReflectionErgonomicsReprEqDirDescribeAndLogs)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "assert 'Color' in sky.types()\n"
        "c1 = sky.make('Color')\n"
        "c2 = sky.make('Color')\n"
        "assert c1 == c2\n"
        "c1.r = 0.25\n"
        "assert c1 != c2\n"
        "assert 'sky.Color' in repr(c1) and 'r=' in repr(c1)\n"
        "o = sky.make('BindObject')\n"
        "assert 'nested' in dir(o) and 'Add' in dir(o) and 'Scale' in dir(o)\n"
        "info = sky.describe('BindObject')\n"
        "assert info['name'] == 'BindObject'\n"
        "assert 'nested' in info['members'] and 'Add' in info['functions']\n"
        "enum_info = sky.describe('BindSignedOffset')\n"
        "assert enum_info['enums']['Neg'] == -5\n"
        "sky.log_info('python info test')\n"
        "sky.log_warn('python warn test')\n"
        "sky.log_error('python error test')\n"));

    // Unbound subclass skipping super().__init__() fails safely without crashing.
    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "class BadSub(sky.type('BindObject')):\n"
        "    def __init__(self):\n"
        "        pass\n"
        "b = BadSub()\n"
        "assert 'unbound' in repr(b)\n"
        "for stmt in ('b.x', 'b.x = 1.0', 'b.Add(1)'):\n"
        "    raised = False\n"
        "    try:\n"
        "        exec(stmt, {'b': b})\n"
        "    except (RuntimeError, AttributeError):\n"
        "        raised = True\n"
        "    assert raised\n"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, ReflectionAndNestedInPlaceBindings)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "assert o.nested.tinySigned == -1\n"
        "assert o.nested.shortVal == -320\n"
        "o.nested.tinySigned = -42\n"
        "o.nested.weight = 9.5\n"
        "assert o.nested.tinySigned == -42\n"
        "assert abs(o.nested.weight - 9.5) < 1e-6\n"));

    EXPECT_FALSE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "o.nested.tinySigned = 500\n"));

    EXPECT_FALSE(PythonRunString("import sky\nsky.make('NoSuchType')"));
    EXPECT_FALSE(PythonRunString("import sky\nc = sky.make('Color')\nc.no_such_member"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, EnumBindings)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "assert o.color == 1\n"
        "o.color = 2\n"
        "assert o.color == 2\n"
        "assert o.offset == -5\n"
        "o.offset = 3\n"
        "assert o.offset == 3\n"
        "signed_enum = sky.type('BindSignedOffset')\n"
        "assert signed_enum.Neg == -5\n"
        "o.offset = signed_enum.Neg\n"
        "assert o.offset == -5\n"
        "enum_type = sky.type('BindColor')\n"
        "assert enum_type.Blue == 3\n"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, MemberFunctionBindings)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "o.x = 3.0\n"
        "r = o.Add(4)\n"
        "assert r == 7\n"));

    EXPECT_FALSE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "o.Add('bad')\n"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, ContainersInPlaceAndPythonicProtocols)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "o = sky.make('BindObject')\n"
        "s1 = o.items\n"
        "s2 = o.items\n"
        "s1.append(10)\n"
        "s2.append(20)\n"
        "assert len(o.items) == 2 and 10 in o.items and 99 not in o.items\n"
        "o.items[0] = 99\n"
        "assert s2[0] == 99\n"
        "o.items.extend([30, 40])\n"
        "assert o.items.pop() == 40\n"
        "assert o.items.pop(0) == 99\n"
        "del o.items[0]\n"
        "assert list(o.items) == [30]\n"
        "o.items = [1, 2, 3]\n"
        "assert list(o.items) == [1, 2, 3]\n"
        "try:\n"
        "    o.items = [1, 'bad']\n"
        "    assert False\n"
        "except TypeError:\n"
        "    pass\n"
        "assert list(o.items) == [1, 2, 3]\n"
        "assert 'sky.sequence' in repr(o.items)\n"
        "o.labels = ['alpha', 'beta']\n"
        "assert list(o.labels) == ['alpha', 'beta']\n"
        "o.triple = [4.0, 5.0, 6.0]\n"
        "assert 5.0 in o.triple and len(o.triple) == 3\n"
        "try:\n"
        "    o.triple = [1.0, 2.0]\n"
        "    assert False\n"
        "except TypeError:\n"
        "    pass\n"
        "assert abs(o.triple[0] - 4.0) < 1e-6\n"
        "assert o.maybeValue is None\n"
        "o.maybeValue = 77\n"
        "assert o.maybeValue == 77\n"
        "o.maybeValue = None\n"
        "assert o.maybeValue is None\n"
        "o.scores = {'a': 1, 'b': 2}\n"
        "o.scores.update({'c': 3})\n"
        "assert sorted(list(o.scores)) == ['a', 'b', 'c']\n"
        "assert o.scores.get('b') == 2 and o.scores.get('z', 99) == 99\n"
        "assert dict(o.scores.items()) == {'a': 1, 'b': 2, 'c': 3}\n"
        "assert sorted(o.scores.values()) == [1, 2, 3]\n"
        "del o.scores['a']\n"
        "assert 'a' not in o.scores and len(o.scores) == 2\n"
        "o.uniqueTags.add('x')\n"
        "o.uniqueTags.add('y')\n"
        "assert 'x' in o.uniqueTags and len(o.uniqueTags) == 2\n"
        "o.uniqueTags.discard('missing')\n"
        "o.uniqueTags.remove('x')\n"
        "assert list(o.uniqueTags) == ['y']\n"
        "o.uniqueTags = ['p', 'q']\n"
        "assert sorted(list(o.uniqueTags)) == ['p', 'q']\n"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, WorkerThreadGilSafety)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    bool        workerOk = false;
    std::thread worker([&workerOk]() {
        workerOk = PythonEngine::Get()->EvalString("worker_sum = sum(range(10))").Ok();
    });
    worker.join();

    EXPECT_TRUE(workerOk);
    EXPECT_TRUE(PythonRunString("assert worker_sum == 45"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, EmbeddedTextScript)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    const std::string script =
        "import json, math, re, zlib, collections\n"
        "data = {'items': [1, 2, 3, 4], 'name': 'sky'}\n"
        "assert sum(data['items']) == 10\n"
        "assert json.loads(json.dumps(data)) == data\n"
        "assert abs(math.sqrt(16.0) - 4.0) < 1e-9\n"
        "assert re.match(r'^sk', data['name']) is not None\n"
        "assert collections.Counter(data['items'])[2] == 1\n"
        "assert len(zlib.compress(b'skyengine')) > 0\n"
        "assert [x * x for x in range(5)] == [0, 1, 4, 9, 16]\n";

    EXPECT_TRUE(PythonRunString(script.data()));

    PythonShutdown();
}

TEST(PythonRuntimeTest, Tier1Builtins)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    const std::string script =
        "import unicodedata, _decimal, _uuid, _zoneinfo, _elementtree, pyexpat, _bz2, _lzma\n"
#if defined(_WIN32)
        "import _socket, select, _overlapped, _queue\n"
#else
        "import _socket, select, _queue\n"
#endif
        "import socket, decimal, zlib, json, re, bz2, lzma, xml.etree.ElementTree\n"
        "print('tier1 builtins ok')\n";
    EXPECT_TRUE(PythonRunString(script.c_str()));

    PythonShutdown();
}

TEST(PythonRuntimeTest, SubclassSuperInitAndCustomMappingValidation)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    auto *engine = PythonEngine::Get();
    ASSERT_TRUE(engine->EvalString(
        "import sky\n"
        "class DerivedObj(sky.type('BindObject')):\n"
        "    def __init__(self):\n"
        "        super().__init__()\n"
        "        self.x = 12.0\n"
        "d = DerivedObj()\n"
        "b = sky.make('BindObject')\n"
        "b.x = 12.0\n"
        "assert d == b\n"
        "assert d.Add(3) == 15\n"
        "class BadMapping:\n"
        "    def items(self):\n"
        "        return [('only_key',)]\n"
        "raised = False\n"
        "try:\n"
        "    b.scores = BadMapping()\n"
        "except TypeError:\n"
        "    raised = True\n"
        "assert raised\n").Ok());

    Any extracted;
    ASSERT_TRUE(engine->GetGlobal("d", extracted).Ok());
    ASSERT_NE(extracted.GetAsConst<BindObject>(), nullptr);
    EXPECT_FLOAT_EQ(extracted.GetAsConst<BindObject>()->x, 12.0f);

    PythonShutdown();
}

TEST(PythonRuntimeTest, UnregisteredTypeAccessFailsSafely)
{
    struct TempUnreg {
        int32_t value = 7;
    };

    auto *ctx = SerializationContext::Get();
    ctx->Register<TempUnreg>("TempUnreg").Member<&TempUnreg::value>("value");

    if (!PythonInit()) {
        ctx->Unregister(TypeInfo<TempUnreg>::RegisteredId());
        GTEST_SKIP() << "python interpreter unavailable";
    }

    ASSERT_TRUE(PythonRunString(
        "import sky\n"
        "tmp_type = sky.type('TempUnreg')\n"
        "tmp_obj = tmp_type()\n"
        "assert tmp_obj.value == 7\n"));

    ASSERT_TRUE(ctx->Unregister(TypeInfo<TempUnreg>::RegisteredId()));

    EXPECT_FALSE(PythonRunString("tmp_obj.value"));
    EXPECT_FALSE(PythonRunString("tmp_obj.value = 9"));
    EXPECT_FALSE(PythonRunString("tmp_type()"));

    PythonShutdown();
}

TEST(PythonRuntimeTest, WorldActorScriptComponentLifecycleAndTransformMutation)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    auto         &registry = ScriptBackendRegistry::Get();
    PythonBackend backend;
    registry.Unregister("python");
    ASSERT_TRUE(registry.Register("python", &backend));

    ASSERT_TRUE(PythonRunString("destroyed_count = 0"));

    const std::string scriptPath = "python_actor_script_test.py";
    {
        std::ofstream file(scriptPath, std::ios::binary);
        ASSERT_TRUE(file.is_open());
        file << "class MoverScript:\n"
                "    def on_create(self):\n"
                "        self.speed = 3.0\n"
                "        self.ticks = 0\n"
                "        self.seen_name = self.actor_name\n"
                "    def on_start(self):\n"
                "        self.started = True\n"
                "    def on_tick(self, dt):\n"
                "        self.ticks += 1\n"
                "        pos = self.transform.translation\n"
                "        pos.x = pos.x + self.speed * dt\n"
                "        self.transform.translation = pos\n"
                "    def on_destroy(self):\n"
                "        import __main__\n"
                "        __main__.destroyed_count += 1\n";
    }

    WorldPtr world(World::CreateWorld());
    world->Init();
    auto sub = WorldSubSystemRegistry::Get().Create(Name(ScriptWorldSubSystem::SUBSYSTEM_NAME), *world, Any());
    ASSERT_NE(sub, nullptr);
    world->AddSubSystem(Name(ScriptWorldSubSystem::SUBSYSTEM_NAME), sub.release());

    auto *actor = world->CreateActor("Hero");
    ASSERT_NE(actor, nullptr);
    auto *comp = actor->AddComponent<ScriptComponent>();
    ASSERT_NE(comp, nullptr);
    // Leave languageId empty to verify automatic routing via .py extension.
    ASSERT_TRUE(comp->EditData([&scriptPath](ScriptComponentData &d) {
        d.scriptPath = scriptPath;
        d.className  = "MoverScript";
        d.enabled    = true;
    }));

    world->StartSimulation();
    for (int i = 0; i < 4; ++i) {
        world->Tick(0.25f);
    }

    ASSERT_TRUE(comp->GetLastDiagnostic().Ok()) << comp->GetLastDiagnostic().message;
    ASSERT_NE(comp->GetInstance(), nullptr);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 3.0f);

    Any seenName;
    ASSERT_TRUE(comp->GetInstance()->GetProperty("seen_name", seenName).Ok());
    ASSERT_NE(seenName.GetAsConst<std::string>(), nullptr);
    EXPECT_EQ(*seenName.GetAsConst<std::string>(), "Hero");

    ASSERT_TRUE(comp->GetInstance()->SetProperty("speed", Any(10.0f)).Ok());
    world->Tick(0.5f);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 8.0f);

    // Reload destroys old instance and recreates fresh state on next Tick.
    comp->RequestReload();
    world->Tick(0.5f);
    EXPECT_FLOAT_EQ(actor->GetComponent<TransformComponent>()->GetLocalTranslation().x, 9.5f);
    EXPECT_TRUE(PythonRunString("assert destroyed_count == 1"));

    world->StopSimulation();
    world->Reset();

    EXPECT_TRUE(PythonRunString("assert destroyed_count == 2"));
    std::remove(scriptPath.c_str());

    registry.Unregister("python");
    PythonShutdown();
}

TEST(PythonRuntimeTest, ReferenceStabilitySmoke)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import sky\n"
        "for _ in range(2000):\n"
        "    o = sky.make('BindObject')\n"
        "    o.x = 1.5\n"
        "    o.items.append(1)\n"
        "    o.items.erase(0)\n"
        "    assert o.Add(2) == 3\n"));

    PythonShutdown();
}

#if defined(SKY_PYTHON_SSL)
TEST(PythonRuntimeTest, TlsBuiltins)
{
    if (!PythonInit()) {
        GTEST_SKIP() << "python interpreter unavailable";
    }

    EXPECT_TRUE(PythonRunString(
        "import ssl, _hashlib\n"
        "assert ssl.OPENSSL_VERSION\n"
        "assert _hashlib.openssl_md5(b'skyengine')\n"));

    EXPECT_TRUE(PythonRunString(
        "import ssl\n"
        "ctx = ssl.create_default_context()\n"
        "assert ctx.verify_mode == ssl.CERT_REQUIRED\n"));

    PythonShutdown();
}
#endif
