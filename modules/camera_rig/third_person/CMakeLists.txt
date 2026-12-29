dream_add_module(camera_rig third_person SOURCES src/third_person_rig.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_camera_rig_third_person_tests
        SOURCES
            tests/third_person_rig_test.cpp
        LIBRARIES
            dream::module_camera_rig_third_person
    )
endif()
