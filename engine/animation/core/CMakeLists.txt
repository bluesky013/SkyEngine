file(GLOB_RECURSE RUNTIME_SRC_FILES
    src/core/*.cpp
    src/acl/*.cpp
    src/rig/*.cpp
    src/graph/*.cpp
)
file(GLOB_RECURSE RUNTIME_INC_FILES include/*)

set(ANIM_CORE_LIBS Core)
if (SKY_ANIMATION_ACL)
    list(APPEND ANIM_CORE_LIBS 3rdParty::acl)
endif ()

sky_add_library(TARGET Animation STATIC
    PRIVATE_INC src
    PUBLIC_INC include
    SOURCES ${RUNTIME_SRC_FILES} ${RUNTIME_INC_FILES}
    LINK_LIBS ${ANIM_CORE_LIBS}
    INSTALL_DIR include
)
set_target_properties(Animation PROPERTIES POSITION_INDEPENDENT_CODE ON)

file(GLOB_RECURSE AUTHORING_SRC_FILES authoring/src/*.cpp)
file(GLOB_RECURSE AUTHORING_INC_FILES authoring/include/*)

sky_add_library(TARGET Animation.Authoring.Static STATIC
    PRIVATE_INC authoring/src
    PUBLIC_INC authoring/include
    SOURCES ${AUTHORING_SRC_FILES} ${AUTHORING_INC_FILES}
    LINK_LIBS Animation ${ANIM_CORE_LIBS}
)
set_target_properties(Animation.Authoring.Static PROPERTIES POSITION_INDEPENDENT_CODE ON)

if (SKY_BUILD_TEST)
    file(GLOB_RECURSE TEST_FILES test/*.cpp)
    set(ANIM_TEST_LIBS Animation Animation.Authoring.Static 3rdParty::googletest)
    if (SKY_ANIMATION_ACL)
        list(APPEND ANIM_TEST_LIBS 3rdParty::acl)
    endif ()
    sky_add_test(TARGET AnimationTest
        SOURCES ${TEST_FILES}
        LIBS ${ANIM_TEST_LIBS}
    )
endif ()
