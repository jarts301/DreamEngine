# Build settings shared by every engine target. See docs/adr/0002-cpp-subset.md.

# Release builds keep their debug information apart from what ships (ADR 0048). Off builds release
# builds a little faster, without the symbols that read their crash reports.
option(DREAM_RELEASE_SYMBOLS "Keep debug information in release builds, apart from what ships" ON)

function(dream_configure_target target)
    target_compile_features(${target} PUBLIC cxx_std_20)
    set_target_properties(${target} PROPERTIES CXX_EXTENSIONS OFF)

    if(MSVC)
        target_compile_options(${target} PRIVATE
            /W4 /permissive- /utf-8 /Zc:__cplusplus /Zc:preprocessor /EHs-c- /GR-)
        target_compile_definitions(${target} PRIVATE
            _HAS_EXCEPTIONS=0 NOMINMAX WIN32_LEAN_AND_MEAN)
        if(DREAM_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE /WX)
        endif()
        # Release builds keep their debug information apart from what ships, in a .pdb beside the
        # program, so a release's crashes can be read (ADR 0048). /Z7 puts it in each object file,
        # which builds in parallel without a shared .pdb; the linker gathers it. /OPT keeps the
        # program as small as without it.
        # Other builds use a shared .pdb unless told otherwise, as CI does for its compiler cache,
        # which can't keep one (ADR 0154).
        if(DREAM_RELEASE_SYMBOLS)
            set(format ProgramDatabase)
            if(CMAKE_MSVC_DEBUG_INFORMATION_FORMAT)
                set(format "${CMAKE_MSVC_DEBUG_INFORMATION_FORMAT}")
            endif()
            set_property(TARGET ${target} PROPERTY MSVC_DEBUG_INFORMATION_FORMAT
                "$<IF:$<CONFIG:Release>,Embedded,${format}>")
        endif()
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "EXECUTABLE")
            target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/utf8.manifest")
        endif()
        if(DREAM_RELEASE_SYMBOLS AND
           (type STREQUAL "EXECUTABLE" OR type STREQUAL "SHARED_LIBRARY"))
            target_link_options(${target} PRIVATE
                $<$<CONFIG:Release>:/DEBUG:FULL> $<$<CONFIG:Release>:/OPT:REF>
                $<$<CONFIG:Release>:/OPT:ICF>)
        endif()
    else()
        # Engine structs give every field a default, so designated initializers name only the
        # fields that differ, which Clang would otherwise warn about. The options are for C and
        # C++ alone: Swift, which modules on Apple platforms may use, takes none of them (ADR 0106).
        # Before version 19, Clang has no option for these alone.
        if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang" AND CMAKE_CXX_COMPILER_VERSION VERSION_LESS 19)
            set(designated -Wno-missing-field-initializers)
        else()
            set(designated -Wno-missing-designated-field-initializers)
        endif()
        set(options -Wall -Wextra -Wpedantic -Wconversion -Wshadow -fno-exceptions -fno-rtti
            ${designated})
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:${options}>")
        if(DREAM_WARNINGS_AS_ERRORS)
            target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:-Werror>")
        endif()
        # Release builds keep debug information too (ADR 0048): the release's symbols are kept from
        # the library before packaging strips it. Swift's -g means the same.
        if(DREAM_RELEASE_SYMBOLS)
            target_compile_options(${target} PRIVATE $<$<CONFIG:Release>:-g>)
        endif()
    endif()
endfunction()

# Usage: dream_add_library(<name> SOURCES <files...> [LIBRARIES <third-party...>])
#
# An in-house library in libraries/<name>, which backends build on like any third-party library.
# It uses nothing from the engine, only the C++ standard library and its own LIBRARIES, but it is
# built with the engine's settings. Its public headers are in include/<name>/.
function(dream_add_library name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;LIBRARIES")

    set(target dream_library_${name})
    add_library(${target} STATIC ${ARG_SOURCES})
    add_library(dream::library_${name} ALIAS ${target})
    target_include_directories(${target} PUBLIC include)
    target_link_libraries(${target} PRIVATE ${ARG_LIBRARIES})
    dream_configure_target(${target})
endfunction()

# Usage: dream_add_test(<name> SOURCES <files...> [LIBRARIES <targets...>])
#
# Tests are always compiled. They are registered with CTest only when the build machine can run
# them, so cross-compiled Android tests are built but not executed.
function(dream_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "SOURCES;LIBRARIES")

    add_executable(${name} ${ARG_SOURCES})
    target_link_libraries(${name} PRIVATE ${ARG_LIBRARIES} doctest::doctest)
    # Tests build without exceptions, like the engine. In this mode a failed REQUIRE ends the run.
    target_compile_definitions(${name} PRIVATE DOCTEST_CONFIG_NO_EXCEPTIONS_BUT_WITH_ALL_ASSERTS)
    dream_configure_target(${name})

    if(NOT CMAKE_CROSSCOMPILING)
        add_test(NAME ${name} COMMAND ${name})
        if(DREAM_SANITIZE)
            # An allocation too large fails, as it does without the sanitizer, which would otherwise
            # end the program: some tests check what the engine then does.
            set_tests_properties(${name} PROPERTIES
                ENVIRONMENT "ASAN_OPTIONS=allocator_may_return_null=1")
        endif()
    endif()
endfunction()
