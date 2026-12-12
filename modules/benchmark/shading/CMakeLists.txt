# Times the GPU over pixels shaded much as the renderer shades them (ADR 0105).
dream_add_module(benchmark shading
    SOURCES src/shading_benchmark.cpp
    SHADERS shaders/benchmark_shading.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_benchmark_shading_tests
        SOURCES
            tests/test_main.cpp
            tests/shading_benchmark_test.cpp
        LIBRARIES
            dream::module_benchmark_shading
    )
endif()
