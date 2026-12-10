# Saves kept in the user folder, two copies of each with checksums, so a write cut short never
# loses the last good one (ADR 0097).
dream_add_module(save_storage local_files SOURCES src/local_files_storage.cpp)

if(DREAM_BUILD_TESTS)
    dream_add_test(dream_save_storage_local_files_tests
        SOURCES
            tests/test_main.cpp
            tests/local_files_storage_test.cpp
        LIBRARIES
            dream::module_save_storage_local_files
    )
endif()
