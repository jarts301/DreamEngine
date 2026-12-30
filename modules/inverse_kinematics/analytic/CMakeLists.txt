dream_add_module(inverse_kinematics analytic SOURCES src/analytic_inverse_kinematics.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_inverse_kinematics_analytic_tests
        SOURCES
            tests/analytic_inverse_kinematics_test.cpp
        LIBRARIES
            dream::module_inverse_kinematics_analytic
    )
endif()
