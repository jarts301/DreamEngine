# GLOBAL because the game's final link needs this target, and it happens in another directory.
find_package(recastnavigation CONFIG REQUIRED GLOBAL)

dream_add_module(navigation recast
    SOURCES
        src/build_tile.cpp
        src/recast_navigation.cpp
    LIBRARIES
        RecastNavigation::Recast
        RecastNavigation::Detour
        RecastNavigation::DetourCrowd
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_navigation_recast_tests
        SOURCES
            tests/recast_navigation_test.cpp
        LIBRARIES
            dream::module_navigation_recast
    )
endif()
