dream_add_module(spring_bones damped SOURCES src/damped_spring_bones.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_spring_bones_damped_tests
        SOURCES
            tests/damped_spring_bones_test.cpp
        LIBRARIES
            dream::module_spring_bones_damped
    )
endif()
