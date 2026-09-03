# *** CONSTRUCTOR AND tostring SEMANTICS, ALL MEASURED. ***
#
# Captured 2026-08-31 from a live client (probes INFFMT, NANFMT, RECTNORM,
# CTORSEM, RECTHSV, HSVPRED). Each row is what a REAL CLIENT answers.
#
# *** THE NON-FINITE SPELLING IS SPLIT THREE WAYS, AND ONE OF THE THREE IS
# A TRAP. ***
#
#     Vector2, UDim, UDim2, Rect, CFrame   INF  -INF  NAN
#     Vector3, plain numbers               inf  -inf  nan
#     Color3, NumberRange                  inf  -inf  -nan(ind)
#
# That third row looks exactly like an MSVC artifact leaking out of this
# host, and it was nearly "fixed". A real client prints -nan(ind) too --
# Roblox is built with MSVC as well -- so the host already matched, and the
# fix would have MANUFACTURED a divergence. Only the five uppercase types
# were wrong.
#
# *** THERE IS NO GENERAL RULE ABOUT NORMALISING. *** Each constructor was
# measured on its own, and they disagree with each other:
#
#     Rect.new         SORTS its corners, per component
#     NumberRange.new  RAISES "NumberRange: invalid range"
#     Color3.new       neither -- keeps 2, -1, 0.5 exactly
#     BrickColor.new   falls back to Medium stone grey
#
# Rect sorting is componentwise, not a whole-point swap: Rect.new(-3,4,-9,1)
# answers -9, 1, -3, 4, whose corners are NEITHER of the points passed in.
#
# *** fromHSV NEITHER WRAPS NOR CLAMPS, AND ITS TWO EDGES ARE ASYMMETRIC. ***
# The sector index is CLAMPED ABOVE at 5 (not taken modulo 6), while a
# NEGATIVE index matches no case and the result stays black. The model was
# fitted to nine measured points and then checked against five it was not
# fitted to -- all five predicted exactly, including fromHSV(3,1,1) ->
# 1, 0, -12. A model tested only on the data that produced it proves nothing.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/ctorfmt.lua"
[==[
local bad = 0
local function ERR(f)
  local ok, e = pcall(f)
  if ok then return "<did not raise>" end
  return (tostring(e):gsub("^.-:%d+: ", ""))
end
local function SET(o, k, v) o[k] = v return tostring(o[k]) end
local function want(label, got, expected)
  if got ~= expected then
    bad = bad + 1
    print(string.format("CF| WRONG %-20s got [%s] want [%s]",
      label, got, expected))
  end
end
want("number inf", tostring(math.huge), "inf")
want("number -inf", tostring(-math.huge), "-inf")
want("number nan", tostring(0/0), "nan")
want("Vector2 inf", tostring(Vector2.new(math.huge,-math.huge)), "INF, -INF")
want("Vector2 nan", tostring(Vector2.new(0/0,0)), "NAN, 0")
want("Vector3 inf", tostring(Vector3.new(math.huge,-math.huge,math.huge)), "inf, -inf, inf")
want("Vector3 nan", tostring(Vector3.new(0/0,0,0)), "nan, 0, 0")
want("UDim inf", tostring(UDim.new(math.huge,0)), "INF, 0")
want("UDim2 inf", tostring(UDim2.new(math.huge,0,-math.huge,0)), "{INF, 0}, {-INF, 0}")
want("CFrame inf", tostring(CFrame.new(math.huge,0,0)), "INF, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
want("Rect inf", tostring(Rect.new(0,0,math.huge,0)), "0, 0, INF, 0")
want("Color3 nan", tostring(Color3.new(0/0,0,0)), "-nan(ind), 0, 0")
want("NumberRange nan", tostring(NumberRange.new(0/0,0/0)), "-nan(ind) -nan(ind) ")
want("Color3 inf", tostring(Color3.new(math.huge,0,0)), "inf, 0, 0")
want("Rect sorts", tostring(Rect.new(5,2,1,6)), "1, 2, 5, 6")
want("Rect sorts neg", tostring(Rect.new(-3,4,-9,1)), "-9, 1, -3, 4")
want("Rect V2 sorts", tostring(Rect.new(Vector2.new(5,2),Vector2.new(1,6))), "1, 2, 5, 6")
want("Rect width", tostring(Rect.new(5,2,1,6).Width), "4")
want("Rect()", tostring(Rect.new()), "0, 0, 0, 0")
want("Rect(1)", ERR(function() return Rect.new(1) end), "Invalid number of arguments: 1")
want("Rect(1,2)", ERR(function() return Rect.new(1,2) end), "invalid argument #1 to 'new' (Vector2 expected, got number)")
want("Rect(1,2,3)", ERR(function() return Rect.new(1,2,3) end), "Invalid number of arguments: 3")
want("Rect(1,2,3,4,5)", ERR(function() return Rect.new(1,2,3,4,5) end), "Invalid number of arguments: 5")
want("Vector2 zero Unit", tostring(Vector2.new(0,0).Unit), "NAN, NAN")
want("Vector3 zero Unit", tostring(Vector3.new(0,0,0).Unit), "nan, nan, nan")
want("HSV in range", tostring(Color3.fromHSV(0.25,0.5,0.75)), "0.5625, 0.75, 0.375")
want("HSV s>1 v small", tostring(Color3.fromHSV(0.1,3,0.2)), "0.2, -0.04, -0.4")
want("HSV h>1 v<0", tostring(Color3.fromHSV(1.5,2,-1)), "-1, 1, 7")
want("HSV h negative", tostring(Color3.fromHSV(-0.25,0.5,0.5)), "0, 0, 0")
want("HSV s<0 v>1", tostring(Color3.fromHSV(2.5,-1,2)), "2, 4, 22")
want("HSV sector clamp", tostring(Color3.fromHSV(3,1,1)), "1, 0, -12")
want("HSV unseen 1", tostring(Color3.fromHSV(0.75,0.5,0.5)), "0.375, 0.25, 0.5")
want("HSV unseen 2", tostring(Color3.fromHSV(0.9,0.25,0.8)), "0.8, 0.6, 0.72")
want("NumberRange bad", ERR(function() return NumberRange.new(5,1) end), "NumberRange: invalid range")
want("NumberRange one", tostring(NumberRange.new(5)), "5 5 ")
want("Color3 unclamped", tostring(Color3.new(2,-1,0.5)), "2, -1, 0.5")
want("UDim2 unclamped", tostring(UDim2.new(-1,-5,-2,-9)), "{-1, -5}, {-2, -9}")
want("BrickColor low", tostring(BrickColor.new(-1)), "Medium stone grey")
want("BrickColor high", tostring(BrickColor.new(99999)), "Medium stone grey")
want("info(-1)", ERR(function() return debug.info(-1,'f') end), "invalid argument #1 to 'info' (level can't be negative)")
want("info(inf)", ERR(function() return debug.info(math.huge,'f') end), "invalid argument #1 to 'info' (level can't be negative)")
want("info(nan)", ERR(function() return debug.info(0/0,'f') end), "invalid argument #1 to 'info' (level can't be negative)")
want("info(1e9)", tostring((debug.info(1e9,'f'))), "nil")
want("info bad opt", ERR(function() return debug.info(1,'zz') end), "invalid argument #2 to 'info' (invalid option)")
want("info no opt", ERR(function() return debug.info(1) end), "missing argument #2 to 'info' (string expected)")
want("info bad level", ERR(function() return debug.info('x','f') end), "invalid argument #1 to 'info' (function or level expected)")
want("FOV low", SET(Instance.new('Camera'),'FieldOfView',0.1), "1")
want("FOV high", SET(Instance.new('Camera'),'FieldOfView',1000), "120")
want("FOV inf", SET(Instance.new('Camera'),'FieldOfView',math.huge), "120")
want("FOV -inf", SET(Instance.new('Camera'),'FieldOfView',-math.huge), "1")
want("FOV nan", SET(Instance.new('Camera'),'FieldOfView',0/0), "70")
want("FOV mid", SET(Instance.new('Camera'),'FieldOfView',70), "70")
want("PPS low", SET(Instance.new('SurfaceGui'),'PixelsPerStud',0.1), "1")
want("PPS high", SET(Instance.new('SurfaceGui'),'PixelsPerStud',1e9), "10000")
want("PPS nan", SET(Instance.new('SurfaceGui'),'PixelsPerStud',0/0), "nan")
want("Atmos nan", SET(Instance.new('Atmosphere'),'Density',0/0), "nan")
want("Align nan", SET(Instance.new('AlignOrientation'),'MaxAngularVelocity',0/0), "0")
want("AudioFader", SET(Instance.new('AudioFader'),'Volume',1e9), "3")
want("f32 Frame", SET(Instance.new("Frame"),"BackgroundTransparency",0.1), "0.10000000149011612")
want("f32 Part", SET(Instance.new("Part"),"Transparency",0.1), "0.10000000149011612")
want("f32 Bubble", SET(Instance.new("BubbleChatMessageProperties"),"BackgroundTransparency",0.1), "0.1")
print("CF| wrong = " .. tostring(bad))

]==])

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/ctorfmt.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

if(NOT all MATCHES "CF\\| wrong = 0")
    message(FATAL_ERROR
        "constructor/format semantics no longer match the client:\n${all}")
endif()
