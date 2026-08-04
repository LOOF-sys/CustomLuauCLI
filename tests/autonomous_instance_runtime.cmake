if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

file(REMOVE_RECURSE "${WORK_DIR}")
file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox game.Workspace --symbolize [true,true,true,2] -O0 -g2 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE stdout
    ERROR_VARIABLE stderr
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "autonomous Instance reconstruction failed (${result})\nstdout:\n${stdout}\nstderr:\n${stderr}")
endif()

set(disassembly "${WORK_DIR}/symbolization-pure.luauasm")
set(slice "${WORK_DIR}/autonomous-reconstruction.luauasm")
set(decompiled "${WORK_DIR}/decompiled.lua")
foreach(path IN ITEMS "${disassembly}" "${slice}" "${decompiled}")
    if(NOT EXISTS "${path}")
        message(FATAL_ERROR "expected autonomous Instance artifact is missing: ${path}")
    endif()
endforeach()

file(READ "${disassembly}" assembly)
string(REGEX MATCHALL "[\t ]CALL " call_records "${assembly}")
list(LENGTH call_records call_count)
if(call_count LESS 3)
    message(FATAL_ERROR "pure trace omitted an executed fused NAMECALL/CALL\n${assembly}")
endif()

file(READ "${slice}" source)
foreach(fragment IN ITEMS
    "Instance.new("
    "\"Part\""
    ".Name ="
    ":GetService("
    ".Parent ="
    "print("
)
    string(FIND "${source}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "autonomous Instance slice is missing: ${fragment}\n${source}")
    endif()
endforeach()
foreach(fragment IN ITEMS "instance-noise" "nil:GetService" "__frames" "__pc" "--")
    string(FIND "${source}" "${fragment}" found)
    if(NOT found EQUAL -1)
        message(FATAL_ERROR "autonomous Instance slice retained noise: ${fragment}\n${source}")
    endif()
endforeach()

set(replay "${WORK_DIR}/autonomous-instance-replay.lua")
file(COPY_FILE "${decompiled}" "${replay}")
execute_process(
    COMMAND "${EXECUTABLE}" --roblox game.Workspace --symbolize [false,false,false,0] "${replay}"
    WORKING_DIRECTORY "${WORK_DIR}"
    RESULT_VARIABLE replay_result
    OUTPUT_VARIABLE replay_stdout
    ERROR_VARIABLE replay_stderr
)
if(NOT replay_result EQUAL 0)
    message(FATAL_ERROR "autonomous Instance output did not replay (${replay_result})\nstdout:\n${replay_stdout}\nstderr:\n${replay_stderr}")
endif()
foreach(fragment IN ITEMS "AutonomousPart" "Workspace")
    string(FIND "${replay_stdout}" "${fragment}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR "autonomous Instance replay changed output: ${fragment}\n${replay_stdout}")
    endif()
endforeach()

message(STATUS "autonomous Instance reconstruction regression passed")
