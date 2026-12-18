set(CURRENT_FOLDER Sandbox/Test)

sky_add_test(TARGET EditorCoreTest
    SOURCES
        CommandServiceTest.cpp
        PropertyModelTest.cpp
        DocumentServiceTest.cpp
        SourceDocumentStorageTest.cpp
        SelectionServiceTest.cpp
        LayoutModelTest.cpp
        LayoutPersistenceTest.cpp
        DockInteractionTest.cpp
        ShellModelsTest.cpp
        InputRouterTest.cpp
        LogServiceTest.cpp
        CommandControllerTest.cpp
        DefaultPanelsTest.cpp
        EditorExtensionTest.cpp
        ViewportTest.cpp
        ViewportControlsTest.cpp
        FrameProfilerModelTest.cpp
        FileBrowserModelTest.cpp
        TextEditStateTest.cpp
        EditorSettingsTest.cpp
        BuiltinPreferencePagesTest.cpp
        FilePreferenceStorageTest.cpp
        PreferencesPersistenceTest.cpp
        PreferencesApplyResultTest.cpp
        PreferencesCopyLifetimeTest.cpp
        PlaySessionTest.cpp
        ReflectedFormTest.cpp
        EditorAssetCatalogTest.cpp
        AssetSettingsHistoryTest.cpp
        AssetGeneratorRegistryTest.cpp
        ComponentEditorRegistryTest.cpp
        main.cpp
    WORKING_DIR
        ${CMAKE_SOURCE_DIR}
    LIBS
        EditorCore
        Content.Editor.Documents
        Framework
        Core
        3rdParty::googletest
)

# Headless shell-level test: view registry and gesture hit-testing math.
if (SKY_BUILD_SANDBOX)
sky_add_test(TARGET EditorRenderTest
    SOURCES
        EditorWindowEventBindingTest.cpp
        EditorPreviewSessionTest.cpp
        CpuViewportPickerTest.cpp
        UiSnapshotProducerTest.cpp
        main.cpp
    INCS
        ${CMAKE_CURRENT_SOURCE_DIR}/../render/src
        ${CMAKE_SOURCE_DIR}/engine/aurora/core/test
    WORKING_DIR
        ${CMAKE_SOURCE_DIR}
    LIBS
        Framework
        Core
        Aurora.RHI.Static
        Aurora.Renderer.Interface
        EditorRender
        3rdParty::googletest
)
add_dependencies(EditorRenderTest Aurora.Metadata Aurora.Render)

sky_add_test(TARGET EditorShellTest
    SOURCES
        EditorShellTest.cpp
        EditorTooltipIntegrationTest.cpp
        SceneViewportTest.cpp
        EditorLayoutDependencyTest.cpp
        EditorHistoryRoutingTest.cpp
        PreferencesSessionTest.cpp
        PreferencesLayoutTest.cpp
        PreferencesPersistenceShellTest.cpp
        EditorActionStateTest.cpp
        EditorPortableIntegrationTest.cpp
        EditorPreferenceIntegrationTest.cpp
        EditorSmallPanelLayoutTest.cpp
        FileBrowserLayoutTest.cpp
        ProjectManagerLayoutTest.cpp
        MeshGeneratorDocumentTest.cpp
        main.cpp
    WORKING_DIR
        ${CMAKE_SOURCE_DIR}
    LIBS
        EditorShell
        Content.Editor.Static
        Aurora.Render.Editor
        UI
        EditorCore
        Core
        3rdParty::googletest
)
target_compile_definitions(EditorShellTest PRIVATE SKY_TEST_CONTENT_EDITOR=1)
add_dependencies(EditorShellTest Animation.GraphAssets Aurora.Metadata Aurora.Render Aurora.Cook)
if (TARGET Weather.RenderAdaptor.Static)
    target_sources(EditorShellTest PRIVATE WeatherAuthoringTest.cpp)
    target_link_libraries(EditorShellTest Weather.RenderAdaptor.Static Weather.Adaptor.Static Weather.Assets.Static)
endif ()
if (TARGET Particle.Editor.Static AND TARGET Particle.Builder.Static AND TARGET Particle.Adaptor.Static AND SKY_DEVELOP AND SKY_BUILD_SANDBOX)
    target_sources(EditorShellTest PRIVATE ParticleAuthoringTest.cpp)
    target_link_libraries(EditorShellTest Particle.Editor.Static Particle.Builder.Static Particle.Adaptor.Static)
endif ()
endif ()

if (SKY_BUILD_SANDBOX AND SKY_BUILD_TEST)
    # Two separately linked modules exercise process-shared editor services
    # across a real DLL boundary, independently of the editor shell.
    foreach (probe EditorWidgetsProbeA EditorWidgetsProbeB)
        sky_add_library(TARGET ${probe} SHARED
            SOURCES
                EditorWidgetsProbe.cpp
            LINK_LIBS
                EditorWidgets
                Core
        )
    endforeach ()

    sky_add_test(TARGET EditorWidgetsTest
        SOURCES
            EditorWidgetsTest.cpp
            GraphCanvasTest.cpp
            EditorScrollbarTest.cpp
            ReflectedFormSlotTest.cpp
            ReflectedFormWidgetsTest.cpp
            TooltipHostTest.cpp
            main.cpp
        WORKING_DIR
            ${CMAKE_SOURCE_DIR}
        LIBS
            EditorWidgets
            3rdParty::googletest
    )
    target_compile_definitions(EditorWidgetsTest PRIVATE
        "EDITOR_WIDGETS_PROBE_A_PATH=\"$<TARGET_FILE:EditorWidgetsProbeA>\""
        "EDITOR_WIDGETS_PROBE_B_PATH=\"$<TARGET_FILE:EditorWidgetsProbeB>\""
    )
    add_dependencies(EditorWidgetsTest EditorWidgetsProbeA EditorWidgetsProbeB)
endif ()

if (SKY_BUILD_SANDBOX AND SKY_BUILD_TEST)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    sky_add_test(TARGET SandboxProjectTest
        SOURCES
            SandboxProjectTest.cpp
            WorldEditorStateTest.cpp
            main.cpp
        WORKING_DIR ${CMAKE_SOURCE_DIR}
        LIBS SandboxModule.Static Aurora.Render.Editor Animation.Assets.Static 3rdParty::googletest
    )
    target_compile_definitions(SandboxProjectTest PRIVATE SKY_TEST_CONTENT_EDITOR=1)
    target_include_directories(SandboxProjectTest PRIVATE ../module/src)
    target_compile_definitions(SandboxProjectTest PRIVATE
        SKY_TEST_ENGINE_ROOT="${CMAKE_SOURCE_DIR}"
        SKY_TEST_PYTHON="${Python3_EXECUTABLE}"
    )

    sky_add_test(TARGET SandboxProject.LocaleTest
        SOURCES
            SandboxProjectLocaleTest.cpp
            main.cpp
        WORKING_DIR ${CMAKE_SOURCE_DIR}
        LIBS SandboxModule.Static Aurora.Render.Editor Animation.Assets.Static 3rdParty::googletest
        LABELS locale
    )
    target_compile_definitions(SandboxProject.LocaleTest PRIVATE SKY_TEST_CONTENT_EDITOR=1)
    target_include_directories(SandboxProject.LocaleTest PRIVATE ../module/src)
    target_compile_definitions(SandboxProject.LocaleTest PRIVATE
        SKY_TEST_ENGINE_ROOT="${CMAKE_SOURCE_DIR}"
        SKY_TEST_PYTHON="${Python3_EXECUTABLE}"
    )
endif ()
