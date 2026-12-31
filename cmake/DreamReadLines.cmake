# Reads a text file's lines into a variable each. A CMake list, which file(STRINGS) makes, would
# mangle the brackets and semicolons that TOML text can contain: after one opening bracket without
# its closing one, even in a comment, every line that follows is part of the same item.
#
# Usage: dream_read_lines(<file> <prefix>)
#
# Sets in the caller's scope:
#   <prefix>_COUNT               how many lines there are, at least 1
#   <prefix>_1, <prefix>_2, ...  each line, without spaces around it
include_guard()

function(dream_read_lines file prefix)
    file(READ "${file}" text)
    string(REPLACE "\r" "" text "${text}")
    set(count 0)
    set(more TRUE)
    while(more)
        string(FIND "${text}" "\n" line_end)
        if(line_end EQUAL -1)
            set(line "${text}")
            set(more FALSE)
        else()
            string(SUBSTRING "${text}" 0 ${line_end} line)
            math(EXPR next_line "${line_end} + 1")
            string(SUBSTRING "${text}" ${next_line} -1 text)
        endif()
        math(EXPR count "${count} + 1")
        string(STRIP "${line}" line)
        set(${prefix}_${count} "${line}" PARENT_SCOPE)
    endwhile()
    set(${prefix}_COUNT ${count} PARENT_SCOPE)
endfunction()
