# The fuzzers (ADR 0142): programs that feed broken files and messages to the engine's readers, to
# find what crashes them. docs/guides/fuzzing.md says how to run them and what to do with a crash.
# tools/run_fuzzers.py runs all of them.

find_package(Ktx CONFIG REQUIRED)
find_path(DREAM_DRLIBS_INCLUDE_DIR dr_wav.h REQUIRED)

# Usage: dream_add_fuzzer(<name> LIBRARIES <targets...> [SEEDS <files...>] [WORDS <dictionary>])
#
# Builds <name>_fuzzer.cpp. SEEDS are good files to start from, relative to the repository, and
# WORDS a file in dictionaries/ with the format's own words. CTest runs each fuzzer over its seeds.
function(dream_add_fuzzer name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "WORDS" "LIBRARIES;SEEDS")
    set(target dream_fuzz_${name})
    add_executable(${target} ${name}_fuzzer.cpp)
    target_link_libraries(${target} PRIVATE dream::core dream::interface_net_transport
        ${ARG_LIBRARIES})
    target_include_directories(${target} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
    dream_configure_target(${target})
    if(MSVC)
        target_compile_options(${target} PRIVATE /fsanitize=fuzzer)
    else()
        target_link_options(${target} PRIVATE -fsanitize=fuzzer)
    endif()

    # Made again at each configure, so a seed taken away goes.
    set(seeds "${CMAKE_CURRENT_BINARY_DIR}/seeds/${name}")
    file(REMOVE_RECURSE "${seeds}")
    file(MAKE_DIRECTORY "${seeds}")
    foreach(seed IN LISTS ARG_SEEDS)
        string(REPLACE "/" "_" seed_name "${seed}")
        configure_file("${DreamEngine_SOURCE_DIR}/${seed}" "${seeds}/${seed_name}" COPYONLY)
    endforeach()
    if(ARG_WORDS)
        configure_file("dictionaries/${ARG_WORDS}" "${CMAKE_CURRENT_BINARY_DIR}/${name}.dict"
            COPYONLY)
    endif()
    add_test(NAME ${target} COMMAND ${target} -runs=0 "${seeds}")
endfunction()

dream_add_fuzzer(model LIBRARIES dream::runtime WORDS gltf.dict SEEDS
    samples/assets/models/crate.glb
    samples/assets/models/fence.glb
    samples/assets/models/glass_pane.glb
    samples/forest/assets/models/trunk.glb)
dream_add_fuzzer(image LIBRARIES dream::runtime SEEDS
    samples/assets/models/textures/block.png
    samples/assets/models/textures/fence.png
    samples/platformer/assets/sprites/tiles.png)
dream_add_fuzzer(environment LIBRARIES dream::runtime SEEDS fuzz/seeds/small.hdr)
dream_add_fuzzer(ktx2 LIBRARIES dream::module_texture_decoder_ktx)
# The runtime's fake graphics device.
target_include_directories(dream_fuzz_ktx2 PRIVATE "${DreamEngine_SOURCE_DIR}/runtime/tests")
dream_add_fuzzer(sound LIBRARIES dream::module_audio_miniaudio SEEDS samples/assets/sounds/click.wav)
dream_add_fuzzer(tile_map LIBRARIES dream::module_tile_map_format_tiled WORDS tiled.dict SEEDS
    samples/top_down/assets/maps/garden.tmj
    samples/top_down/assets/maps/props.tsj)
dream_add_fuzzer(translation LIBRARIES dream::module_localization_po SEEDS
    samples/localization/assets/localization/pl.po
    samples/localization/assets/localization/es.po)
dream_add_fuzzer(save LIBRARIES dream::module_save_storage_local_files SEEDS fuzz/seeds/save.txt)
dream_add_fuzzer(settings LIBRARIES dream::runtime SEEDS
    samples/scene_demo/assets/scenes/orbit.toml
    samples/lights/assets/scenes/lights.toml)
dream_add_fuzzer(markup LIBRARIES dream::library_markup WORDS markup.dict SEEDS
    samples/ui/assets/ui/controls.rml
    samples/ui/assets/ui/hud.rml
    samples/ui/assets/ui/style.rcss)
target_compile_definitions(dream_fuzz_markup PRIVATE
    DREAM_FUZZ_FONT="${DreamEngine_SOURCE_DIR}/samples/assets/fonts/LatoLatin-Regular.ttf")
dream_add_fuzzer(websocket LIBRARIES dream::library_system_http)
dream_add_fuzzer(network LIBRARIES dream::runtime)
dream_add_fuzzer(relay LIBRARIES dream::runtime)
dream_add_fuzzer(replication LIBRARIES dream::runtime dream::module_net_replication_snapshot)
dream_add_fuzzer(rollback LIBRARIES dream::module_net_rollback_inputs)

# The portaudio module's reader, without PortAudio, which needs the system's sound library.
target_sources(dream_fuzz_sound PRIVATE
    "${DreamEngine_SOURCE_DIR}/modules/audio/portaudio/src/decoder.cpp")
target_include_directories(dream_fuzz_sound PRIVATE
    "${DreamEngine_SOURCE_DIR}/modules/audio/portaudio/src")
target_include_directories(dream_fuzz_sound SYSTEM PRIVATE ${DREAM_DRLIBS_INCLUDE_DIR})
set_source_files_properties("${DreamEngine_SOURCE_DIR}/modules/audio/portaudio/src/decoder.cpp"
    PROPERTIES COMPILE_OPTIONS "$<IF:$<CXX_COMPILER_ID:MSVC>,/W0,-w>")

add_executable(dream_fuzz_ktx2_seeds ktx2_seeds.cpp)
target_link_libraries(dream_fuzz_ktx2_seeds PRIVATE KTX::ktx)
dream_configure_target(dream_fuzz_ktx2_seeds)
add_custom_command(TARGET dream_fuzz_ktx2_seeds POST_BUILD
    COMMAND dream_fuzz_ktx2_seeds "${CMAKE_CURRENT_BINARY_DIR}/seeds/ktx2")
add_dependencies(dream_fuzz_ktx2 dream_fuzz_ktx2_seeds)
