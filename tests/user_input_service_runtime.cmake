# UserInputService's fourteen input queries.
#
# Every one was ABSENT and answered "X is not a valid member of
# UserInputService", which no client does -- the API dump lists them all with
# Security None. A corpus sample (luraph-variant.lua) stopped on GetKeysPressed
# and only reached it once --no-sandbox let it past an earlier writefile.
#
# Captured 2026-09-03 through the Studio harness (probes UIS1, KEYSTR1, KEYSTR2,
# INPUTOBJ1). *** THESE ARE NOT STUBS. *** There is no keyboard, mouse, gamepad
# or accelerometer here, so each answer is what a client answers when the user
# is touching nothing -- which is what the harness recorded on a real machine.
#
# Three details would have been wrong if guessed, and each is asserted below:
#
#   * GetDeviceGravity reports UserInputType **Accelerometer**, not Gravity.
#     Only GetDeviceRotation differs, reporting Gyro.
#   * GetDeviceRotation returns TWO values -- the InputObject and an identity
#     CFrame. The other two return one.
#   * GetStringForKeyCode answers the legend on the UNSHIFTED US key, not the
#     ASCII character of the KeyCode's value: Hash (35) is "3", At (64) is "2",
#     Plus (43) is "=". Letters answer UPPERCASE though their values are the
#     lowercase codes, gamepad codes answer their enum NAME, and 194 of the 283
#     KeyCodes answer the EMPTY string.
#
# GetMouseLocation is the one deliberate divergence: a client answers the
# pointer's real position (the harness saw 886, 431 -- one machine's cursor),
# and there is no pointer here, so it answers (0, 0). That is a position a
# client can genuinely return; a plausible centre-of-screen value would be a
# worse lie.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/uis.lua"
"local out = {}
local function say(s) out[#out + 1] = \"UI| \" .. s end
local uis = game:GetService(\"UserInputService\")
say(\"keys \" .. #uis:GetKeysPressed() .. \" buttons \" .. #uis:GetMouseButtonsPressed()
    .. \" pads \" .. #uis:GetConnectedGamepads()
    .. \" supported \" .. #uis:GetSupportedGamepadKeyCodes(Enum.UserInputType.Gamepad1))
say(\"connected \" .. tostring(uis:GetGamepadConnected(Enum.UserInputType.Gamepad1))
    .. \" down \" .. tostring(uis:IsGamepadButtonDown(Enum.UserInputType.Gamepad1, Enum.KeyCode.ButtonA))
    .. \" supports \" .. tostring(uis:GamepadSupports(Enum.UserInputType.Gamepad1, Enum.KeyCode.ButtonA)))
say(\"focused \" .. tostring(uis:GetFocusedTextBox()))
say(\"location \" .. tostring(uis:GetMouseLocation()) .. \" delta \" .. tostring(uis:GetMouseDelta()))
-- the key legends, including the ones an ASCII rule would get wrong
local ks = {}
for _, n in ipairs({\"A\", \"Z\", \"One\", \"Space\", \"Hash\", \"At\", \"Plus\", \"Caret\",
                    \"Question\", \"Underscore\", \"KeypadPlus\", \"ButtonA\", \"DPadUp\"}) do
    ks[#ks + 1] = n .. \"=[\" .. uis:GetStringForKeyCode(Enum.KeyCode[n]) .. \"]\"
end
say(\"legends \" .. table.concat(ks, \" \"))
-- and the ones that answer nothing
local empty = {}
for _, n in ipairs({\"Return\", \"F1\", \"LeftShift\", \"Up\", \"KeypadOne\",
                    \"MouseLeftButton\", \"None\"}) do
    empty[#empty + 1] = n .. \"=[\" .. uis:GetStringForKeyCode(Enum.KeyCode[n]) .. \"]\"
end
say(\"empty \" .. table.concat(empty, \" \"))
-- the device objects
local accel = uis:GetDeviceAcceleration()
local grav = uis:GetDeviceGravity()
local rot, cf = uis:GetDeviceRotation()
say(\"accel \" .. accel.ClassName .. \" \" .. tostring(accel.UserInputType)
    .. \" \" .. tostring(accel.UserInputState) .. \" \" .. tostring(accel.Position))
say(\"gravity type \" .. tostring(grav.UserInputType))
say(\"rotation type \" .. tostring(rot.UserInputType) .. \" cframe \" .. tostring(cf))
say(\"cached \" .. tostring(uis:GetDeviceAcceleration() == accel))
say(\"parent \" .. tostring(accel.Parent))
print(table.concat(out, string.char(10)))
")

execute_process(
    COMMAND "${EXECUTABLE}" --executor "${WORK_DIR}/uis.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()

set(all "${out}${err}")

string(REGEX MATCHALL "UI\\| " rows "${all}")
list(LENGTH rows row_count)
if(NOT row_count EQUAL 11)
    message(FATAL_ERROR
        "expected exactly 11 probe rows, got ${row_count} -- the script died "
        "early and the assertions below prove nothing:\n${all}")
endif()

foreach(expected
        # nothing is connected or pressed
        "UI| keys 0 buttons 0 pads 0 supported 0"
        "UI| connected false down false supports false"
        "UI| focused nil"
        "UI| location 0, 0 delta 0, 0"
        # *** the legends an ASCII-value rule would get WRONG ***
        # Hash is 35 ('#') yet answers "3"; At is 64 ('@') yet answers "2";
        # Plus is 43 ('+') yet answers "="; letters uppercase their lowercase code.
        "UI| legends A=[A] Z=[Z] One=[1] Space=[ ] Hash=[3] At=[2] Plus=[=] Caret=[6] Question=[/] Underscore=[-] KeypadPlus=[+] ButtonA=[ButtonA] DPadUp=[DPadUp]"
        # most KeyCodes answer nothing, including all but three keypad keys
        "UI| empty Return=[] F1=[] LeftShift=[] Up=[] KeypadOne=[] MouseLeftButton=[] None=[]"
        # the device objects, with the two details guessing gets wrong
        "UI| accel InputObject Enum.UserInputType.Accelerometer Enum.UserInputState.Change 0, 0, 0"
        "UI| gravity type Enum.UserInputType.Accelerometer"
        "UI| rotation type Enum.UserInputType.Gyro cframe 0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1"
        # the same object every call, and parented nowhere
        "UI| cached true"
        "UI| parent nil")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "UserInputService no longer matches the captured client:\n"
            "  expected: ${expected}\n--- output ---\n${all}")
    endif()
endforeach()
