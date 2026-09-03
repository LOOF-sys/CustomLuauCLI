# *** --spoof-source WAS INERT ON ITS OWN. ***
#
# Parsed, listed in --help, present in VmCaptureConfig::enabled() so a capture
# object was built -- and then VmCapture::applyLineSpoof returned immediately on
# `if (config_.spoofLine <= 0)`, before ever reaching the source flattening. The
# flag only ever did anything as a side effect of --spoof-lines, which sets both.
#
# Second flag of the 25 never-passed ones found broken this way, after
# --stop-on-chunk. Same shape: real, documented, and unreachable alone.
#
# *** THE PROBE THAT HID IT. *** short_src is truncated by Lua at the first
# newline regardless, so it reads [string "local a = 1..."] with the flag on or
# off. Only getinfo(f).source -- the full text -- shows the difference, and a
# short_src probe therefore "passes" against the broken build.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED FIXTURE)
    message(FATAL_ERROR "EXECUTABLE and FIXTURE are required")
endif()

function(run_it out_var)
    execute_process(COMMAND "${EXECUTABLE}" --executor ${ARGN} "${FIXTURE}"
        OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res TIMEOUT 60)
    if(NOT res EQUAL 0)
        message(FATAL_ERROR "spoof-source run failed (${res}):\n${out}${err}")
    endif()
    if(NOT "${out}${err}" MATCHES "SPOOF-SOURCE-DONE")
        message(FATAL_ERROR "the fixture did not finish:\n${out}${err}")
    endif()
    set(${out_var} "${out}${err}" PARENT_SCOPE)
endfunction()

run_it(plain)
run_it(source_only --spoof-source)
run_it(lines_too --spoof-lines)

# Baseline: unspoofed, the runtime-loaded chunk's source really does carry the
# formatting. Without this the two assertions below could pass vacuously against
# a build where getinfo.source stopped reporting anything at all.
if(NOT plain MATCHES "HAS_NEWLINE true" OR NOT plain MATCHES "HAS_TAB true")
    message(FATAL_ERROR
        "unspoofed, getinfo.source no longer carries newlines/tabs, so there is "
        "nothing for --spoof-source to hide and this test proves nothing:\n${plain}")
endif()

# The fix.
if(NOT source_only MATCHES "HAS_NEWLINE false" OR NOT source_only MATCHES "HAS_TAB false")
    message(FATAL_ERROR
        "--spoof-source ALONE did not flatten the chunk source. It is only "
        "effective if applyLineSpoof runs, which it must for spoofSource and not "
        "just for spoofLine:\n${source_only}")
endif()

# *** AND IT MUST NOT TOUCH LINES. *** The flattening lives inside the line-spoof
# walk, which rewrites every line unconditionally; letting --spoof-source into
# that walk without guarding the rewrite reports every function on line 0.
if(NOT plain MATCHES "LINE ([0-9]+)")
    message(FATAL_ERROR "the fixture reported no line:\n${plain}")
endif()
set(true_line "${CMAKE_MATCH_1}")
if(NOT source_only MATCHES "LINE ${true_line}")
    message(FATAL_ERROR
        "--spoof-source changed the reported line. It flattens the SOURCE only; "
        "spoofing lines as a side effect would be a louder tell than the "
        "formatting it hides. Expected LINE ${true_line}:\n${source_only}")
endif()

# --spoof-lines keeps doing BOTH -- it implies source flattening, and the guard
# added for --spoof-source must not have cost it either half.
if(NOT lines_too MATCHES "HAS_NEWLINE false" OR NOT lines_too MATCHES "HAS_TAB false")
    message(FATAL_ERROR "--spoof-lines no longer implies source flattening:\n${lines_too}")
endif()
if(NOT lines_too MATCHES "LINE 1")
    message(FATAL_ERROR "--spoof-lines no longer reports line 1:\n${lines_too}")
endif()

message(STATUS "--spoof-source flattens alone, and leaves lines truthful")
