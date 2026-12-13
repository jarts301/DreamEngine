# Merges modules' property list fragments into a Mac or iPhone package: their Info.plist keys and
# their entitlements (ADR 0106), and their privacy manifests (ADR 0109, at the end). Included by
# DreamMacPackage.cmake and DreamIosPackage.cmake, which run with cmake -P.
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

# The JSON array `base` with the items of the JSON array `addition` it lacks, in order.
function(_dream_json_union base addition out_var)
    string(JSON items LENGTH "${addition}")
    if(items GREATER 0)
        math(EXPR last_item "${items} - 1")
        foreach(item RANGE ${last_item})
            _dream_json_literal("${addition}" element ${item})
            string(JSON base_items LENGTH "${base}")
            set(found FALSE)
            if(base_items GREATER 0)
                math(EXPR last_base "${base_items} - 1")
                foreach(base_item RANGE ${last_base})
                    _dream_json_literal("${base}" other ${base_item})
                    string(JSON same EQUAL "${element}" "${other}")
                    if(same)
                        set(found TRUE)
                        break()
                    endif()
                endforeach()
            endif()
            if(NOT found)
                string(JSON base SET "${base}" ${base_items} "${element}")
            endif()
        endforeach()
    endif()
    set(${out_var} "${base}" PARENT_SCOPE)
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
                _dream_json_union("${existing}" "${value}" existing)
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

# Privacy manifests (ADR 0109): what an app collects and why it calls the APIs Apple asks a reason
# for, in PrivacyInfo.xcprivacy. Each module that collects data or calls such an API declares it in
# a fragment, a privacy manifest of its own, and the package carries their merge:
#
#   NSPrivacyTracking             true if any fragment says so
#   NSPrivacyTrackingDomains      the union of the fragments'
#   NSPrivacyCollectedDataTypes   one entry per NSPrivacyCollectedDataType: the union of the
#                                 purposes, and Linked or Tracking true if any fragment's is
#   NSPrivacyAccessedAPITypes     one entry per NSPrivacyAccessedAPIType, with the union of the
#                                 reasons
#
# Any other key stops the build, as a misspelt one would otherwise be left for App Review to find.

# Merges `item` into the JSON array `list`, in the entry whose `type_key` is the same: arrays as
# their union, true where either is.
function(_dream_privacy_add list item type_key what out_var)
    string(JSON type_name ERROR_VARIABLE missing GET "${item}" "${type_key}")
    if(missing)
        message(FATAL_ERROR "${what} has an entry without ${type_key}")
    endif()
    string(JSON count LENGTH "${list}")
    set(found -1)
    if(count GREATER 0)
        math(EXPR last "${count} - 1")
        foreach(index RANGE ${last})
            string(JSON other GET "${list}" ${index} "${type_key}")
            if(other STREQUAL type_name)
                set(found ${index})
                break()
            endif()
        endforeach()
    endif()
    if(found EQUAL -1)
        string(JSON list SET "${list}" ${count} "${item}")
        set(${out_var} "${list}" PARENT_SCOPE)
        return()
    endif()
    string(JSON entry GET "${list}" ${found})
    string(JSON members LENGTH "${item}")
    math(EXPR last_member "${members} - 1")
    foreach(index RANGE ${last_member})
        string(JSON key MEMBER "${item}" ${index})
        string(JSON type TYPE "${item}" "${key}")
        _dream_json_literal("${item}" value "${key}")
        string(JSON existing ERROR_VARIABLE absent GET "${entry}" "${key}")
        if(absent)
            string(JSON entry SET "${entry}" "${key}" "${value}")
        elseif(type STREQUAL "ARRAY")
            _dream_json_literal("${entry}" existing "${key}")
            _dream_json_union("${existing}" "${value}" united)
            string(JSON entry SET "${entry}" "${key}" "${united}")
        elseif(type STREQUAL "BOOLEAN")
            if(value STREQUAL "true")
                string(JSON entry SET "${entry}" "${key}" true)
            endif()
        else()
            _dream_json_literal("${entry}" existing "${key}")
            string(JSON same EQUAL "${existing}" "${value}")
            if(NOT same)
                message(FATAL_ERROR "${what} sets ${key} of ${type_name} to ${value}, but another "
                                    "module already set it to ${existing}")
            endif()
        endif()
    endforeach()
    string(JSON list SET "${list}" ${found} "${entry}")
    set(${out_var} "${list}" PARENT_SCOPE)
endfunction()

# Usage: dream_apple_privacy_manifest(<target-file> [FRAGMENTS <files...>])
#
# Writes <target-file>, the app's PrivacyInfo.xcprivacy, from the fragments, as the header above
# describes. With none it says the app tracks nothing, collects nothing and calls none of the APIs.
function(dream_apple_privacy_manifest target)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "" "" "FRAGMENTS")
    set(manifest [=[{"NSPrivacyTracking":false,"NSPrivacyTrackingDomains":[],"NSPrivacyCollectedDataTypes":[],"NSPrivacyAccessedAPITypes":[]}]=])
    foreach(fragment IN LISTS ARG_FRAGMENTS)
        _dream_plist_read("${fragment}" json)
        string(JSON count LENGTH "${json}")
        if(count EQUAL 0)
            continue()
        endif()
        math(EXPR last "${count} - 1")
        foreach(index RANGE ${last})
            string(JSON key MEMBER "${json}" ${index})
            string(JSON type TYPE "${json}" "${key}")
            _dream_json_literal("${json}" value "${key}")
            if(key STREQUAL "NSPrivacyTracking" AND type STREQUAL "BOOLEAN")
                if(value STREQUAL "true")
                    string(JSON manifest SET "${manifest}" "${key}" true)
                endif()
            elseif(key STREQUAL "NSPrivacyTrackingDomains" AND type STREQUAL "ARRAY")
                _dream_json_literal("${manifest}" current "${key}")
                _dream_json_union("${current}" "${value}" united)
                string(JSON manifest SET "${manifest}" "${key}" "${united}")
            elseif(key MATCHES "^NSPrivacy(CollectedDataTypes|AccessedAPITypes)$"
                   AND type STREQUAL "ARRAY")
                if(key STREQUAL "NSPrivacyCollectedDataTypes")
                    set(type_key NSPrivacyCollectedDataType)
                else()
                    set(type_key NSPrivacyAccessedAPIType)
                endif()
                _dream_json_literal("${manifest}" list "${key}")
                string(JSON items LENGTH "${value}")
                if(items GREATER 0)
                    math(EXPR last_item "${items} - 1")
                    foreach(item RANGE ${last_item})
                        string(JSON entry GET "${value}" ${item})
                        _dream_privacy_add("${list}" "${entry}" ${type_key} "${fragment}" list)
                    endforeach()
                endif()
                string(JSON manifest SET "${manifest}" "${key}" "${list}")
            else()
                message(FATAL_ERROR "${fragment} has ${key}, as ${type}, which a privacy manifest "
                                    "doesn't: it has NSPrivacyTracking, NSPrivacyTrackingDomains, "
                                    "NSPrivacyCollectedDataTypes and NSPrivacyAccessedAPITypes")
            endif()
        endforeach()
    endforeach()
    _dream_plist_write("${manifest}" "${target}")
endfunction()
