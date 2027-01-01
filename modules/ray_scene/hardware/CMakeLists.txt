# Ray scenes for graphics cards that trace rays themselves (ADR 0200).
dream_add_module(ray_scene hardware SOURCES src/hardware_ray_scene.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_ray_scene_hardware_tests
        SOURCES
            tests/test_main.cpp
            tests/hardware_ray_scene_test.cpp
        LIBRARIES
            dream::module_ray_scene_hardware
    )
    # The device that writes down what is drawn.
    target_include_directories(dream_ray_scene_hardware_tests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/../../renderer/forward/tests)
endif()
