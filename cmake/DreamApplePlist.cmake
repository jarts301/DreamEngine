# Merges game modules' property list fragments into a Mac or iPhone package (ADR 0106): their
# Info.plist keys, and their entitlements. Included by DreamMacPackage.cmake and
# DreamIosPackage.cmake, which run with cmake -P.
#
# A fragment is a whole property list whose root is a dictionary, such as a module's
# ios/info.plist:
#
#   <?xml version="1.0" encoding="UTF-8"?>
#   <!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
#   <plist version="1.0">
#   <dict>
#       <key>NSUserTrackingUsageDescription</key>
#       <string>Ads chosen for you.</string>
#   </dict>
#   </plist>
#
# Fragments are merged with each other first: dictionaries key by key, arrays as the union of their
# items, and anything else only where both say the same, otherwise the build stops and names both.
# Property lists go through JSON, which CMake reads, so fragments can't hold <data> or <date>.

# The JSON of a property list file.
function(_dream_plist_read file out_var)
    execute_process(COMMAND plutil -convert json -o - "${file}"
        OUTPUT_VARIABLE json ERROR_VARIABLE error RESULT_VARIABLE result)
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not read the property list ${file}: ${error}${json}")
    endif()
    string(JSON type ERROR_VARIABLE problem TYPE "${json}")
    if(NOT type STREQUAL "OBJECT")
        message(FATAL_ERROR "The property list ${file} must hold a dictionary, not ${type}")
    endif()
    set(${out_var} "${json}" PARENT_SCOPE)
endfunction()

# Writes JSON into `file` as an XML property list.
function(_dream_plist_write json file)
    set(temporary "${file}.json")
    file(WRITE "${temporary}" "${json}")
    execute_process(COMMAND plutil -convert xml1 -o "${file}" "${temporary}"
        ERROR_VARIABLE error RESULT_VARIABLE result)
    file(REMOVE "${temporary}")
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "Could not write the property list ${file}: ${error}")
    endif()
endfunction()

# The JSON text of the value at `key` in the JSON object `json`, ready to set elsewhere.
function(_dream_json_literal json out_var)
    string(JSON type TYPE "${json}" ${ARGN})
    string(JSON value GET "${json}" ${ARGN})
    if(type STREQUAL "STRING")
        string(REPLACE "\\" "\\\\" value "${value}")
        string(REPLACE "\"" "\\\"" value "${value}")
        string(REPLACE "\n" "\\n" value "${value}")
        string(REPLACE "\t" "\\t" value "${value}")
        set(value "\"${value}\"")
    elseif(type STREQUAL "BOOLEAN")
        if(value)
            set(value true)
        else()
            set(value false)
        endif()
    elseif(type STREQUAL "NULL")
        set(value null)
    endif()
    set(${out_var} "${value}" PARENT_SCOPE)
endfunction()

# Merges the JSON object `addition` into `base`, as the header describes. `what` names where the
# addition comes from, and `path` the keys above, for the messages.
function(_dream_json_merge base addition what path out_var)
    string(JSON count LENGTH "${addition}")
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(index RANGE ${last})
            string(JSON key MEMBER "${addition}" ${index})
            _dream_json_literal("${addition}" value "${key}")
            string(JSON type TYPE "${addition}" "${key}")
            string(JSON existing ERROR_VARIABLE missing GET "${base}" "${key}")
            if(missing)
                string(JSON base SET "${base}" "${key}" "${value}")
                continue()
            endif()
            _dream_json_literal("${base}" existing "${key}")
            string(JSON base_type TYPE "${base}" "${key}")
            if(type STREQUAL "OBJECT" AND base_type STREQUAL "OBJECT")
                _dream_json_merge("${existing}" "${value}" "${what}" "${path}${key}:" merged)
                string(JSON base SET "${base}" "${key}" "${merged}")
            elseif(type STREQUAL "ARRAY" AND base_type STREQUAL "ARRAY")
                string(JSON items LENGTH "${value}")
                if(items GREATER 0)
                    math(EXPR last_item "${items} - 1")
                    foreach(item RANGE ${last_item})
                        _dream_json_literal("${value}" element ${item})
                        string(JSON base_items LENGTH "${existing}")
                        set(found FALSE)
                        if(base_items GREATER 0)
                            math(EXPR last_base "${base_items} - 1")
                            foreach(base_item RANGE ${last_base})
                                _dream_json_literal("${existing}" other ${base_item})
                                string(JSON same EQUAL "${element}" "${other}")
                                if(same)
                                    set(found TRUE)
                                    break()
                                endif()
                            endforeach()
                        endif()
                        if(NOT found)
                            string(JSON existing SET "${existing}" ${base_items} "${element}")
                        endif()
                    endforeach()
                endif()
                string(JSON base SET "${base}" "${key}" "${existing}")
            else()
                string(JSON same EQUAL "${existing}" "${value}")
                if(NOT same)
                    message(FATAL_ERROR "${what} sets ${path}${key} to ${value}, but another module "
                                        "already set it to ${existing}")
                endif()
            endif()
        endforeach()
    endif()
    set(${out_var} "${base}" PARENT_SCOPE)
endfunction()

# Usage: dream_apple_merge_plist(<target-file> <mode> <keys-out-var> [FRAGMENTS <files...>]
#                                [SUBSTITUTE <name>=<value>...])
#
# Merges the fragments with each other, then into <target-file>. With mode `add`, as for
# Info.plist, a fragment may not change a key the target already has; with `replace`, as for an
# iPhone's entitlements over its provisioning profile's, fragments' keys take the place of the
# target's. Before reading each fragment, $(<name>) in it becomes <value>. Sets <keys-out-var> to
# the top-level keys the fragments set.
function(dream_apple_merge_plist target mode keys_var)
    cmake_parse_arguments(PARSE_ARGV 3 ARG "" "" "FRAGMENTS;SUBSTITUTE")
    set(combined "{}")
    foreach(fragment IN LISTS ARG_FRAGMENTS)
        _dream_plist_read("${fragment}" json)
        foreach(substitution IN LISTS ARG_SUBSTITUTE)
            string(FIND "${substitution}" "=" equals)
            string(SUBSTRING "${substitution}" 0 ${equals} name)
            math(EXPR start "${equals} + 1")
            string(SUBSTRING "${substitution}" ${start} -1 value)
            string(REPLACE "$(${name})" "${value}" json "${json}")
        endforeach()
        if(json MATCHES "\\$\\(([A-Za-z_]+)\\)")
            message(FATAL_ERROR "${fragment} uses $(${CMAKE_MATCH_1}), which this build doesn't "
                                "know: it knows ${ARG_SUBSTITUTE}")
        endif()
        _dream_json_merge("${combined}" "${json}" "${fragment}" "" combined)
    endforeach()

    set(keys "")
    if(EXISTS "${target}")
        _dream_plist_read("${target}" base)
    else()
        set(base "{}")
    endif()
    string(JSON count LENGTH "${combined}")
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(index RANGE ${last})
            string(JSON key MEMBER "${combined}" ${index})
            list(APPEND keys "${key}")
            _dream_json_literal("${combined}" value "${key}")
            string(JSON existing ERROR_VARIABLE missing GET "${base}" "${key}")
            if(NOT missing AND mode STREQUAL "add")
                _dream_json_literal("${base}" existing "${key}")
                string(JSON same EQUAL "${existing}" "${value}")
                if(NOT same)
                    get_filename_component(target_name "${target}" NAME)
                    message(FATAL_ERROR "A module sets ${key} in ${target_name} to ${value}, which "
                                        "the engine's packaging sets to ${existing}")
                endif()
            endif()
            string(JSON base SET "${base}" "${key}" "${value}")
        endforeach()
    endif()
    if(ARG_FRAGMENTS)
        _dream_plist_write("${base}" "${target}")
    endif()
    set(${keys_var} "${keys}" PARENT_SCOPE)
endfunction()
