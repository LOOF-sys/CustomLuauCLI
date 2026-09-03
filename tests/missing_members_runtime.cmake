# Camera:WorldToViewportPoint and TextChatService.ChatVersion.
#
# Both were reported as the blocker for a real sample once its decryption was
# correct, and both are Security "None" in the API dump, so a client answers
# them. These assertions check the members WORK rather than merely exist: a
# present-but-dead member is worse than an absent one, because the caller stops
# getting an error and starts getting a wrong answer.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED SOURCE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE, SOURCE, and WORK_DIR are required")
endif()

foreach(_required SOURCE)
    if(DEFINED ${_required} AND NOT EXISTS "${${_required}}")
        message(FATAL_ERROR
            "${_required} does not exist:
  ${${_required}}
"
            "This test's fixture is missing. If this is a fresh checkout, the file "
            "is referenced by CMakeLists.txt but may not be tracked by git.")
    endif()
endforeach()

file(MAKE_DIRECTORY "${WORK_DIR}")

execute_process(
    COMMAND "${EXECUTABLE}" --executor -O0 "${SOURCE}"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
    RESULT_VARIABLE run_result)

if(NOT run_result EQUAL 0)
    message(FATAL_ERROR "custom-luau failed (${run_result}):\n${run_output}\n${run_error}")
endif()

set(combined "${run_output}${run_error}")

foreach(expected
        "centre-x true"
        "centre-y true"
        "centre-depth true"
        "centre-onscreen true"
        "behind-depth true"
        "behind-onscreen false"
        "right-larger-x true"
        "up-smaller-y true"
        "top-edge true"
        "far-offscreen true"
        "chatversion-enum true"
        "chatversion-name TextChatService"
        "chatversion-value 1"
        "sf-barcolor true"
        "sf-bartransparency true"
        "sf-scrollingenabled true"
        "sf-canvasposition true"
        "sf-autocanvas true"
        "sf-hinset true"
        "sf-vbarpos true"
        "sf-topimage true"
        "sf-writable true"
        "sf-window true"
        "sf-canvas-default true"
        "sf-canvas-tracks true"
        "sf-window-tracks true"
        "coerce-inset true"
        "coerce-readback true"
        "coerce-bordermode true"
        "coerce-enumitem true"
        "coerce-rejects-bogus true"
        "gui-isfocused true"
        "gui-applylayout true"
        "gui-sortfn true"
        "gui-mb2 true"
        "gui-secondary true"
        "gui-style true"
        "gui-tilesize true"
        "gui-flex true"
        "gui-strokecolor true"
        "gui-graphemes true"
        "gui-scrollvel true"
        "gui-fontsize true"
        "gui-fontsize-matches-textsize true"
        "enum-num true"
        "enum-num-typeof true"
        "enum-truncates true"
        "enum-trunc-negative true"
        "enum-name-string true"
        "enum-digit-string true"
        "enum-gap-rejected true"
        "enum-bad-number true"
        "enum-bad-name true"
        "enum-bad-digit-string true"
        "enum-bad-type true"
        "enum-bad-table true"
        "datatype-msg true"
        "sbox-color3 true"
        "sbox-surfcolor3 true"
        "sbox-colors-differ true"
        "sbox-linethickness true"
        "sbox-surftransp true"
        "sbox-visible true"
        "sbox-adornee true"
        "hl-depthmode true"
        "hl-fill true"
        "hl-outline true"
        # Color/SurfaceColor are PRESENT now, as captured computed views
        "sbox-color true"
        "ws-gravity true"
        "ws-fallheight true"
        "ws-airdensity true"
        "ws-globalwind true"
        "ws-terrain true"
        "tamper-robloxlocked-answers true"
        "tamper-isinsandbox-absent true"
        "tamper-uniqueid-capability true"
        "tamper-sandboxed-answers true"
        "tamper-streamingmin-absent true"
        "tw-isinsandbox true"
        "tw-predictionmode true"
        "tw-uniqueid true"
        "tw-robloxlocked true"
        "tw-sandboxed true"
        "tw-classname-type true"
        "tw-classname-readonly true"
        "pl-maxzoom true"
        "pl-minzoom true"
        "pl-cameramode true"
        "pl-agechecked true"
        "pl-devcomputercam true"
        "pl-frustum true"
        "pl-healthdist true"
        "pl-neutral true"
        "pl-localeid true"
        "pl-team-nil true"
        "pl-appearanceid true"
        # TeamColor is PRESENT now, as a computed BrickColor view -- see the probe
        "pl-teamcolor true"
        "pl-user-absent true"
        "fmt-vector3 true"
        "fmt-vector3-big true"
        "fmt-vector3-nan true"
        "fmt-vector2 true"
        "fmt-color3 true"
        "fmt-numberrange true"
        "fmt-rect true"
        "fmt-udim2 true"
        "store-rect true"
        "store-numberrange true"
        "utf8-invalid-raises true"
        "utf8-nfc-composes true"
        "eq-prints-same true"
        "eq-still-unequal true"
        "eq-selectionbox true"
        "eq-narrows-equal true"
        "eq-narrows-unequal true"
        "iter-hash-abc true"
        "iter-insertion true"
        "iter-mixed true"
        "iter-array-then-hash true")
    if(NOT combined MATCHES "${expected}")
        message(FATAL_ERROR "missing '${expected}' in:\n${combined}")
    endif()
endforeach()
