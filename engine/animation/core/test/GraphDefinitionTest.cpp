#include <animation/graph/GraphDefinition.h>

#include <gtest/gtest.h>

#include <algorithm>
#include <limits>

using namespace sky;
using namespace sky::animation;

namespace {

    GraphDefinition PoseGraph()
    {
        GraphDefinition graph;
        graph.document = Uuid::Create();
        graph.skeleton = Uuid::Create();
        GraphNode clip;
        clip.id   = Uuid::Create();
        clip.kind = GraphNodeKind::Clip;
        clip.clip = Uuid::Create();
        GraphNode output;
        output.id    = Uuid::Create();
        output.kind  = GraphNodeKind::Output;
        graph.nodes  = {clip, output};
        graph.output = output.id;
        graph.links  = {{Uuid::Create(), clip.id, GraphPin::Result, output.id, GraphPin::Pose}};
        return graph;
    }

    GraphDefinition StateGraph()
    {
        GraphDefinition graph;
        graph.document = Uuid::Create();
        graph.skeleton = Uuid::Create();
        GraphNode clipA;
        clipA.id   = Uuid::Create();
        clipA.kind = GraphNodeKind::Clip;
        clipA.clip = Uuid::Create();
        GraphNode clipB;
        clipB.id   = Uuid::Create();
        clipB.kind = GraphNodeKind::Clip;
        clipB.clip = Uuid::Create();
        GraphNode sm;
        sm.id   = Uuid::Create();
        sm.kind = GraphNodeKind::StateMachine;
        GraphNode out;
        out.id   = Uuid::Create();
        out.kind = GraphNodeKind::Output;

        const Uuid stateIdle = Uuid::Create();
        const Uuid stateWalk = Uuid::Create();
        sm.entryState        = stateIdle;

        graph.nodes  = {clipA, clipB, sm, out};
        graph.output = out.id;
        graph.links  = {{Uuid::Create(), sm.id, GraphPin::Result, out.id, GraphPin::Pose}};
        graph.states = {
            {stateIdle, "Idle", sm.id, clipA.id},
            {stateWalk, "Walk", sm.id, clipB.id},
        };
        GraphTransition transition;
        transition.id           = Uuid::Create();
        transition.ownerMachine = sm.id;
        transition.from         = stateIdle;
        transition.to           = stateWalk;
        graph.transitions.push_back(transition);
        transition.id = Uuid::Create();
        std::swap(transition.from, transition.to);
        graph.transitions.push_back(transition);
        return graph;
    }

    bool HasMessage(const GraphValidation &result, const char *text)
    {
        return std::any_of(result.diagnostics.begin(), result.diagnostics.end(),
                           [&](const auto &item) { return item.message.find(text) != std::string::npos; });
    }

} // namespace

TEST(GraphDefinitionV3, DraftsMayBeIncompleteButExecutableNeedsValidOutput)
{
    GraphSource source;
    source.definition.document = Uuid::Create();
    EXPECT_TRUE(ValidateGraphSource(source));
    EXPECT_FALSE(ValidateGraph(source.definition));

    auto graph = PoseGraph();
    EXPECT_TRUE(ValidateGraph(graph));

    graph.output = graph.nodes[0].id;
    EXPECT_TRUE(ValidateGraph(graph, GraphValidationMode::Draft));
    EXPECT_FALSE(ValidateGraph(graph));

    graph = PoseGraph();
    GraphNode extraOut;
    extraOut.id   = Uuid::Create();
    extraOut.kind = GraphNodeKind::Output;
    graph.nodes.push_back(extraOut);
    EXPECT_FALSE(ValidateGraph(graph));
}

TEST(GraphDefinitionV3, RejectsDuplicatesInvalidEnumsNonfiniteAndUnknownLinks)
{
    auto graph        = PoseGraph();
    graph.nodes[1].id = graph.nodes[0].id;
    EXPECT_FALSE(ValidateGraph(graph));

    graph               = PoseGraph();
    graph.nodes[0].kind = GraphNodeKind::END;
    EXPECT_FALSE(ValidateGraph(graph, GraphValidationMode::Draft));

    graph                    = PoseGraph();
    graph.links[0].toPin     = GraphPin::END;
    EXPECT_FALSE(ValidateGraph(graph, GraphValidationMode::Draft));

    graph                   = PoseGraph();
    graph.nodes[0].playRate = std::numeric_limits<float>::infinity();
    EXPECT_FALSE(ValidateGraph(graph, GraphValidationMode::Draft));

    graph                  = PoseGraph();
    graph.links[0].fromNode = Uuid::Create();
    EXPECT_FALSE(ValidateGraph(graph));
}

TEST(GraphDefinitionV3, RejectsPoseCyclesAndAllowsCachedPoseFanout)
{
    auto      graph = PoseGraph();
    GraphNode blend;
    blend.id   = Uuid::Create();
    blend.kind = GraphNodeKind::Blend2;
    graph.nodes.push_back(blend);
    graph.links = {
        {Uuid::Create(), graph.nodes[0].id, GraphPin::Result, blend.id, GraphPin::PoseA},
        {Uuid::Create(), blend.id, GraphPin::Result, blend.id, GraphPin::PoseB},
        {Uuid::Create(), blend.id, GraphPin::Result, graph.output, GraphPin::Pose},
    };
    EXPECT_TRUE(HasMessage(ValidateGraph(graph), "cycle"));

    // SaveCachedPose + two UseCachedPose nodes reading the same cache is legal.
    auto      cached = PoseGraph();
    GraphNode save;
    save.id        = Uuid::Create();
    save.kind      = GraphNodeKind::SaveCachedPose;
    save.cacheName = "BaseLocomotion";
    GraphNode useA;
    useA.id        = Uuid::Create();
    useA.kind      = GraphNodeKind::UseCachedPose;
    useA.cacheName = "BaseLocomotion";
    GraphNode useB;
    useB.id        = Uuid::Create();
    useB.kind      = GraphNodeKind::UseCachedPose;
    useB.cacheName = "BaseLocomotion";
    GraphNode blend2;
    blend2.id   = Uuid::Create();
    blend2.kind = GraphNodeKind::Blend2;
    cached.nodes.push_back(save);
    cached.nodes.push_back(useA);
    cached.nodes.push_back(useB);
    cached.nodes.push_back(blend2);
    cached.links = {
        {Uuid::Create(), cached.nodes[0].id, GraphPin::Result, save.id, GraphPin::Pose},
        {Uuid::Create(), useA.id, GraphPin::Result, blend2.id, GraphPin::PoseA},
        {Uuid::Create(), useB.id, GraphPin::Result, blend2.id, GraphPin::PoseB},
        {Uuid::Create(), blend2.id, GraphPin::Result, cached.output, GraphPin::Pose},
    };
    const auto validation = ValidateGraph(cached);
    EXPECT_TRUE(validation) << (validation.diagnostics.empty() ? "" : validation.diagnostics[0].message);
}

TEST(GraphDefinitionV3, SupportsNestedStateMachinesAnyStateInertializationAndTriggers)
{
    GraphDefinition graph;
    graph.document = Uuid::Create();
    graph.skeleton = Uuid::Create();

    const Uuid jumpTrigger = Uuid::Create();
    graph.parameters       = {{jumpTrigger, "Jump", GraphParameterType::Trigger, false}};

    GraphNode clipA;
    clipA.id   = Uuid::Create();
    clipA.kind = GraphNodeKind::Clip;
    clipA.clip = Uuid::Create();
    GraphNode clipB;
    clipB.id   = Uuid::Create();
    clipB.kind = GraphNodeKind::Clip;
    clipB.clip = Uuid::Create();

    GraphNode sm;
    sm.id   = Uuid::Create();
    sm.kind = GraphNodeKind::StateMachine;

    GraphNode out;
    out.id   = Uuid::Create();
    out.kind = GraphNodeKind::Output;

    const Uuid stateIdle = Uuid::Create();
    const Uuid stateJump = Uuid::Create();
    sm.entryState        = stateIdle;

    graph.nodes  = {clipA, clipB, sm, out};
    graph.output = out.id;
    graph.links  = {{Uuid::Create(), sm.id, GraphPin::Result, out.id, GraphPin::Pose}};
    graph.states = {
        {stateIdle, "Idle", sm.id, clipA.id},
        {stateJump, "Jump", sm.id, clipB.id},
    };

    GraphTransition anyToJump;
    anyToJump.id           = Uuid::Create();
    anyToJump.ownerMachine = sm.id;
    anyToJump.fromAnyState = true;
    anyToJump.to           = stateJump;
    anyToJump.blendMode    = GraphTransitionBlendMode::Inertialization;
    anyToJump.duration     = 0.15f;
    anyToJump.conditions   = {{jumpTrigger, GraphComparison::Equal, true}};
    graph.transitions.push_back(anyToJump);

    CookedGraph cooked;
    const auto  res = CompileGraphDefinition(graph, cooked);
    ASSERT_TRUE(res) << (res.diagnostics.empty() ? "" : res.diagnostics[0].message);
    EXPECT_EQ(cooked.dependencies.size(), 3u); // skeleton + 2 clips
}

TEST(GraphDefinitionV3, StateCyclesLegalSelfTransitionsRejectedAndCanonicalCompilationDeterministic)
{
    auto graph = StateGraph();
    ASSERT_TRUE(ValidateGraph(graph));

    auto self = graph;
    self.transitions[0].to = self.transitions[0].from;
    EXPECT_FALSE(ValidateGraph(self));

    graph.nodes[1].clip           = graph.nodes[0].clip;
    graph.transitions[0].priority = 1;
    graph.transitions[1].priority = 3;

    CookedGraph first;
    ASSERT_TRUE(CompileGraphDefinition(graph, first));
    EXPECT_EQ(first.dependencies.size(), 2u);
    EXPECT_EQ(first.definition.transitions[0].priority, 3);

    std::reverse(graph.nodes.begin(), graph.nodes.end());
    std::reverse(graph.links.begin(), graph.links.end());
    std::reverse(graph.states.begin(), graph.states.end());
    std::reverse(graph.transitions.begin(), graph.transitions.end());

    CookedGraph second;
    ASSERT_TRUE(CompileGraphDefinition(graph, second));
    EXPECT_EQ(first.topologicalNodes, second.topologicalNodes);
    EXPECT_EQ(first.dependencies, second.dependencies);

    // Failed compilation must preserve prior cooked output.
    const auto prior = second.definition.document;
    for (auto &n : graph.nodes) {
        if (n.kind == GraphNodeKind::StateMachine) { n.entryState = {}; }
    }
    EXPECT_FALSE(CompileGraphDefinition(graph, second));
    EXPECT_EQ(second.definition.document, prior);
}
