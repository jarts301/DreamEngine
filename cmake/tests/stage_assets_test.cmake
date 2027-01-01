# Checks DreamStageAssets.cmake, which merges a game's asset folders into the one it reads: run with
# -DOUTPUT=<an empty folder to use>.

cmake_minimum_required(VERSION 3.25)

if(NOT OUTPUT)
    message(FATAL_ERROR "Pass -DOUTPUT=<folder>")
endif()
set(script "${CMAKE_CURRENT_LIST_DIR}/../DreamStageAssets.cmake")
file(REMOVE_RECURSE "${OUTPUT}")
# Under a folder called "textures", whose name says nothing of what is in the project, and with
# characters that mean something else in an expression.
set(project "${OUTPUT}/textures/my (game) [v1.0]+")
set(staged "${OUTPUT}/staged")

# Stages the project's folders, and checks that exactly the files `ARGN` are there.
function(stage what options)
    execute_process(COMMAND "${CMAKE_COMMAND}"
            "-DSOURCES=${project}/engine|${project}/missing|${project}/game|${project}/made"
            "-DDESTINATION=${staged}" ${options} -P "${script}"
        RESULT_VARIABLE result ERROR_VARIABLE errors)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${what}: staging failed:\n${errors}")
    endif()
    file(GLOB_RECURSE files LIST_DIRECTORIES false RELATIVE "${staged}" "${staged}/*")
    list(SORT files)
    set(expected ${ARGN})
    list(SORT expected)
    if(NOT files STREQUAL expected)
        message(FATAL_ERROR "${what}: expected '${expected}', got '${files}'")
    endif()
endfunction()

function(expect_text file text)
    file(READ "${staged}/${file}" got)
    if(NOT got STREQUAL text)
        message(FATAL_ERROR "${file}: expected '${text}', got '${got}'")
    endif()
endfunction()

file(WRITE "${project}/engine/ui/style.rcss" "engine")
file(WRITE "${project}/engine/fonts/plain.ttf" "font")
file(WRITE "${project}/game/ui/style.rcss" "game")
file(WRITE "${project}/game/ui/logo.png" "logo")
file(WRITE "${project}/game/dialogue/house.ink" "source")
file(WRITE "${project}/game/textures/crate.png" "source")
file(WRITE "${project}/game/models/textures/old/wall.PNG" "source")
file(WRITE "${project}/game/models/crate.glb" "source")
file(WRITE "${project}/game/sprites/things/coin.png" "coin")
file(WRITE "${project}/game/ui/sprites/things/arrow.png" "arrow")
file(WRITE "${project}/made/textures/crate.ktx2" "cooked")
file(WRITE "${project}/made/dialogue/house.inkb" "compiled")
file(WRITE "${project}/made/models/textures/old/wall.ktx2" "cooked")
file(WRITE "${project}/made/models/crate.glb" "cooked")
file(WRITE "${project}/made/atlases/things.png" "atlas")

# As they are: everything, and of two with the same name, the later folder's.
stage("plain" ""
    atlases/things.png dialogue/house.ink dialogue/house.inkb fonts/plain.ttf models/crate.glb
    models/textures/old/wall.PNG
    models/textures/old/wall.ktx2 sprites/things/coin.png textures/crate.ktx2 textures/crate.png
    ui/logo.png ui/sprites/things/arrow.png ui/style.rcss)
expect_text(ui/style.rcss "game")
expect_text(models/crate.glb "cooked")

# Without the sources of what the build cooked and packed. What was staged before goes, and so do
# the folders that leaves empty, but not the asset database.
file(WRITE "${staged}/asset_database.toml" "database")
set(cooked -DCOOKED=ON -DCOOKED_MODELS=ON -DLEAVE_OUT=sprites/things
    -DCOMPILED_STORIES=ON)
set(others
    asset_database.toml atlases/things.png dialogue/house.inkb models/crate.glb models/textures/old/wall.ktx2
    textures/crate.ktx2 ui/logo.png ui/sprites/things/arrow.png ui/style.rcss)
stage("cooked" "${cooked}" fonts/plain.ttf ${others})
if(EXISTS "${staged}/sprites")
    message(FATAL_ERROR "An empty folder stayed")
endif()

# A model comes from the last folder alone, even when it isn't there yet.
file(REMOVE "${project}/made/models/crate.glb")
list(REMOVE_ITEM others models/crate.glb)
stage("a model that isn't cooked" "${cooked}" fonts/plain.ttf ${others})

# A deleted file goes, and one that changed only the case of its name takes the new one.
file(REMOVE "${project}/engine/fonts/plain.ttf")
file(RENAME "${project}/game/ui/logo.png" "${project}/game/ui/other.png")
file(RENAME "${project}/game/ui/other.png" "${project}/game/ui/Logo.png")
list(REMOVE_ITEM others ui/logo.png)
stage("deleted and renamed" "${cooked}" ui/Logo.png ${others})
expect_text(ui/Logo.png "logo")

message(STATUS "Assets are staged from every folder, and nothing else stays")
