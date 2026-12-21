# The `dream` command (ADR 0045, ADR 0113), which makes game projects from templates/game and keeps
# them in step with the SDK. It runs on the build machine, so it is only built when the build is for
# that machine, and `cmake --install` puts it in the SDK's bin folder.
# yyjson reads and writes vcpkg.json for `new` and `update` (ADR 0113).
find_package(yyjson CONFIG REQUIRED GLOBAL)
add_executable(dream dream.cpp)
target_link_libraries(dream PRIVATE dream::core yyjson::yyjson)
dream_configure_target(dream)
# A build in the engine's checkout finds the template there, before it is installed.
target_compile_definitions(dream PRIVATE "DREAM_ENGINE_SOURCE_DIR=\"${DreamEngine_SOURCE_DIR}\"")
if(DREAM_INSTALL_SDK)
    install(TARGETS dream RUNTIME DESTINATION bin)
endif()

if(DREAM_BUILD_TESTS)
    add_test(NAME dream_new
        COMMAND ${CMAKE_COMMAND} "-DDREAM=$<TARGET_FILE:dream>"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/dream_new_test"
            -P "${DreamEngine_SOURCE_DIR}/cmake/tests/dream_new_test.cmake")
    add_test(NAME dream_update
        COMMAND ${CMAKE_COMMAND} "-DDREAM=$<TARGET_FILE:dream>"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/dream_update_test"
            "-DLINE=${DREAM_VERSION_MAJOR}.${DREAM_VERSION_MINOR}"
            "-DSDK_MANIFEST=${DreamEngine_SOURCE_DIR}/vcpkg.json"
            -P "${DreamEngine_SOURCE_DIR}/cmake/tests/dream_update_test.cmake")
    add_test(NAME dream_upload_key
        COMMAND ${CMAKE_COMMAND} "-DDREAM=$<TARGET_FILE:dream>"
            "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/dream_upload_key_test"
            -P "${DreamEngine_SOURCE_DIR}/cmake/tests/dream_upload_key_test.cmake")
endif()
