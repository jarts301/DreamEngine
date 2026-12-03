# Moves particles with compute shaders (ADR 0066), for effects of tens of thousands.
dream_add_module(particles gpu
    SOURCES src/gpu_particle_system.cpp
    SHADERS shaders/particles_simulate_compute.slang
)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_particles_gpu_tests
        SOURCES
            tests/test_main.cpp
            tests/gpu_particle_system_test.cpp
        LIBRARIES
            dream::module_particles_gpu
            dream::module_rhi_null
    )
endif()
