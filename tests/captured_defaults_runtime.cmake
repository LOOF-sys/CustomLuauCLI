# *** 697 CAPTURED DEFAULTS ACROSS 89 CLASSES, ALL ASSERTED. ***
#
# These are members a real client has that this host did not. They came from the
# forward canary -- which reported 1,971 absent members across 90 classes -- and
# were read off a live client in ONE probe (BULKPROP1 and BULKPROP3, 2026-08-31) rather than
# class by class. Four capture passes took the canary from 2,079 to 952, and the PROPERTY
# half of that gap from 706 absent to 6.
#
# Properties are the tractable half of that gap precisely because a property IS
# a default: it can be read once and written down. The 875 absent FUNCTIONS
# cannot be treated this way -- they need behaviour, not a value.
#
# EVERY VALUE HERE IS MEASURED. None is a documented default, and none was
# written from what the member's name suggests. The ones that would have been
# wrong if guessed look entirely ordinary:
#
#     ParticleEmitter.EmissionDirection     Enum.NormalId.TOP, not Front
#     ParticleEmitter.FlipbookIncompatible  a full English sentence, not ""
#     AlignPosition.MaxVelocity             inf -- a real infinity, not a big
#                                           number standing in for one
#     AlignPosition.MaxForce                10000, while SpringConstraint.MaxForce
#                                           is inf: the SAME NAME with different
#                                           values on different classes
#
# A client's NumberRange tostring also ends in a TRAILING SPACE ("1 1 "), which
# the expectations below preserve -- an earlier version of this test stripped it
# and failed against a host that was correct.
#
# *** 17 CAPTURED VALUES ARE DELIBERATELY NOT HERE. *** Their types need a
# record this seeding path cannot build -- Content (7), BrickColor (6),
# NumberSequence (3), ColorSequence (1). They stay ABSENT rather than being
# approximated with a wrong type, because a member of the wrong type is a louder
# tell than a missing one.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/bulkprops.lua"
"local bad, checked = 0, 0
local function tos(v) local ok,s = pcall(tostring,v) return ok and s or \"<raised>\" end
local function want(obj, name, ty, text)
  checked = checked + 1
  local ok, v = pcall(function() return obj[name] end)
  if not ok or typeof(v) ~= ty or tos(v) ~= text then
    bad = bad + 1
    print(string.format(\"BK| WRONG %-22s %-26s got %s [%s] want %s [%s]\",
      obj.ClassName, name, ok and typeof(v) or \"RAISED\", tos(v), ty, text))
  end
end
do local ok, o = pcall(function() return Instance.new(\"AlignOrientation\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"AlignType\", \"EnumItem\", \"Enum.AlignType.AllAxes\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"CFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"Color\", \"BrickColor\", \"Bright blue\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LookAtPosition\", \"Vector3\", \"0, 0, 0\")
     want(o, \"MaxAngularVelocity\", \"number\", \"inf\")
     want(o, \"MaxTorque\", \"number\", \"10000\")
     want(o, \"Mode\", \"EnumItem\", \"Enum.OrientationAlignmentMode.TwoAttachment\")
     want(o, \"PrimaryAxis\", \"Vector3\", \"1, 0, 0\")
     want(o, \"PrimaryAxisOnly\", \"boolean\", \"false\")
     want(o, \"ReactionTorqueEnabled\", \"boolean\", \"false\")
     want(o, \"Responsiveness\", \"number\", \"10\")
     want(o, \"RigidityEnabled\", \"boolean\", \"false\")
     want(o, \"SecondaryAxis\", \"Vector3\", \"0, 1, 0\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE AlignOrientation\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"AlignPosition\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"ApplyAtCenterOfMass\", \"boolean\", \"false\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Color\", \"BrickColor\", \"Medium stone grey\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"ForceLimitMode\", \"EnumItem\", \"Enum.ForceLimitMode.Magnitude\")
     want(o, \"ForceRelativeTo\", \"EnumItem\", \"Enum.ActuatorRelativeTo.World\")
     want(o, \"MaxAxesForce\", \"Vector3\", \"10000, 10000, 10000\")
     want(o, \"MaxForce\", \"number\", \"10000\")
     want(o, \"MaxVelocity\", \"number\", \"inf\")
     want(o, \"Mode\", \"EnumItem\", \"Enum.PositionAlignmentMode.TwoAttachment\")
     want(o, \"Position\", \"Vector3\", \"0, 0, 0\")
     want(o, \"ReactionForceEnabled\", \"boolean\", \"false\")
     want(o, \"Responsiveness\", \"number\", \"10\")
     want(o, \"RigidityEnabled\", \"boolean\", \"false\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE AlignPosition\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Animation\") end)
   if ok and o then
     want(o, \"AnimationContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"AnimationId\", \"string\", \"\")
   else print(\"BK| UNREACHABLE Animation\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Animator\") end)
   if ok and o then
     want(o, \"EvaluationThrottled\", \"boolean\", \"false\")
     want(o, \"PreferLodEnabled\", \"boolean\", \"true\")
     want(o, \"RootMotion\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"RootMotionWeight\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE Animator\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"AssetDeliveryProxy\") end)
   if ok and o then
     want(o, \"Interface\", \"string\", \"\")
     want(o, \"Port\", \"number\", \"0\")
     want(o, \"StartServer\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE AssetDeliveryProxy\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Attachment\") end)
   if ok and o then
     want(o, \"CFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"Rotation\", \"Vector3\", \"-0, 0, -0\")
     want(o, \"WorldAxis\", \"Vector3\", \"1, 0, 0\")
     want(o, \"WorldCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"WorldOrientation\", \"Vector3\", \"-0, 0, 0\")
     want(o, \"WorldPosition\", \"Vector3\", \"0, 0, 0\")
     want(o, \"WorldRotation\", \"Vector3\", \"-0, 0, -0\")
     want(o, \"WorldSecondaryAxis\", \"Vector3\", \"0, 1, 0\")
   else print(\"BK| UNREACHABLE Attachment\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"BallSocketConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Color\", \"BrickColor\", \"New Yeller\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LimitsEnabled\", \"boolean\", \"false\")
     want(o, \"MaxFrictionTorque\", \"number\", \"0\")
     want(o, \"Radius\", \"number\", \"0.15000000596046448\")
     want(o, \"Restitution\", \"number\", \"0\")
     want(o, \"TwistLimitsEnabled\", \"boolean\", \"false\")
     want(o, \"TwistLowerAngle\", \"number\", \"-45\")
     want(o, \"TwistUpperAngle\", \"number\", \"45\")
     want(o, \"UpperAngle\", \"number\", \"45\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE BallSocketConstraint\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Beam\") end)
   if ok and o then
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Brightness\", \"number\", \"1\")
     want(o, \"Color\", \"ColorSequence\", \"0 1 1 1 0 1 1 1 1 0 \")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LightEmission\", \"number\", \"0\")
     want(o, \"LightInfluence\", \"number\", \"0\")
     want(o, \"LocalTransparencyModifier\", \"number\", \"0\")
     want(o, \"Texture\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureMode\", \"EnumItem\", \"Enum.TextureMode.Stretch\")
     want(o, \"TextureSpeed\", \"number\", \"1\")
     want(o, \"Transparency\", \"NumberSequence\", \"0 0.5 0 1 0.5 0 \")
     want(o, \"ZOffset\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE Beam\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"BillboardGui\") end)
   if ok and o then
     want(o, \"AbsolutePosition\", \"Vector2\", \"0, 0\")
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Adornee\", \"nil\", \"nil\")
     want(o, \"AutoLocalize\", \"boolean\", \"true\")
     want(o, \"Brightness\", \"number\", \"1\")
     want(o, \"ClipsDescendants\", \"boolean\", \"false\")
     want(o, \"CurrentDistance\", \"number\", \"0\")
     want(o, \"DistanceLowerLimit\", \"number\", \"0\")
     want(o, \"DistanceStep\", \"number\", \"0\")
     want(o, \"DistanceUpperLimit\", \"number\", \"-1\")
     want(o, \"ExtentsOffset\", \"Vector3\", \"0, 0, 0\")
     want(o, \"ExtentsOffsetWorldSpace\", \"Vector3\", \"0, 0, 0\")
     want(o, \"Localize\", \"boolean\", \"true\")
     want(o, \"PlayerToHideFrom\", \"nil\", \"nil\")
     want(o, \"RootLocalizationTable\", \"nil\", \"nil\")
     want(o, \"SelectionBehaviorDown\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorLeft\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorRight\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorUp\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionGroup\", \"boolean\", \"false\")
     want(o, \"StudsOffset\", \"Vector3\", \"0, 0, 0\")
     want(o, \"StudsOffsetWorldSpace\", \"Vector3\", \"0, 0, 0\")
     want(o, \"ZIndexBehavior\", \"EnumItem\", \"Enum.ZIndexBehavior.Global\")
   else print(\"BK| UNREACHABLE BillboardGui\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Bone\") end)
   if ok and o then
     want(o, \"Axis\", \"Vector3\", \"1, 0, 0\")
     want(o, \"CFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"Orientation\", \"Vector3\", \"-0, 0, 0\")
     want(o, \"Position\", \"Vector3\", \"0, 0, 0\")
     want(o, \"Rotation\", \"Vector3\", \"-0, 0, -0\")
     want(o, \"SecondaryAxis\", \"Vector3\", \"0, 1, 0\")
     want(o, \"Transform\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"TransformedCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"TransformedWorldCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"Visible\", \"boolean\", \"false\")
     want(o, \"WorldAxis\", \"Vector3\", \"1, 0, 0\")
     want(o, \"WorldCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"WorldOrientation\", \"Vector3\", \"-0, 0, 0\")
     want(o, \"WorldPosition\", \"Vector3\", \"0, 0, 0\")
     want(o, \"WorldRotation\", \"Vector3\", \"-0, 0, -0\")
     want(o, \"WorldSecondaryAxis\", \"Vector3\", \"0, 1, 0\")
   else print(\"BK| UNREACHABLE Bone\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"BrickColorValue\") end)
   if ok and o then
     want(o, \"Value\", \"BrickColor\", \"Medium stone grey\")
   else print(\"BK| UNREACHABLE BrickColorValue\") bad = bad + 1 end end
do local ok, o = pcall(function() return workspace.CurrentCamera end)
   if ok and o then
     want(o, \"CameraSubject\", \"nil\", \"nil\")
     want(o, \"DiagonalFieldOfView\", \"number\", \"88.87653350830078\")
     want(o, \"FieldOfViewMode\", \"EnumItem\", \"Enum.FieldOfViewMode.Vertical\")
     want(o, \"HeadLocked\", \"boolean\", \"true\")
     want(o, \"MaxAxisFieldOfView\", \"number\", \"70\")
     want(o, \"NearPlaneZ\", \"number\", \"-0.5\")
     want(o, \"VRTiltAndRollEnabled\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE Camera\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Chat\") end)
   if ok and o then
     want(o, \"BubbleChatEnabled\", \"boolean\", \"true\")
   else print(\"BK| UNREACHABLE Chat\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ClickDetector\") end)
   if ok and o then
     want(o, \"CursorIconContent\", \"Content\", \"Content{SourceType=None}\")
   else print(\"BK| UNREACHABLE ClickDetector\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"ContentProvider\") end)
   if ok and o then
     want(o, \"BaseUrl\", \"string\", \"https://www.roblox.com/\")
     want(o, \"RequestQueueSize\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE ContentProvider\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"CoreGuiConfiguration\") end)
   if ok and o then
     want(o, \"CapturesViewConfiguration\", \"nil\", \"nil\")
     want(o, \"PlayerListConfiguration\", \"nil\", \"nil\")
     want(o, \"SelfViewConfiguration\", \"nil\", \"nil\")
   else print(\"BK| UNREACHABLE CoreGuiConfiguration\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Debris\") end)
   if ok and o then
     want(o, \"MaxItems\", \"number\", \"1000\")
   else print(\"BK| UNREACHABLE Debris\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Decal\") end)
   if ok and o then
     want(o, \"AutoLocalize\", \"boolean\", \"true\")
     want(o, \"Color3\", \"Color3\", \"1, 1, 1\")
     want(o, \"ColorMap\", \"string\", \"\")
     want(o, \"ColorMapContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"EmissiveStrength\", \"number\", \"1\")
     want(o, \"EmissiveTint\", \"Color3\", \"1, 1, 1\")
     want(o, \"Face\", \"EnumItem\", \"Enum.NormalId.Front\")
     want(o, \"LocalTransparencyModifier\", \"number\", \"0\")
     want(o, \"Rotation\", \"number\", \"0\")
     want(o, \"Shiny\", \"number\", \"20\")
     want(o, \"Specular\", \"number\", \"0\")
     want(o, \"Texture\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"Transparency\", \"number\", \"0\")
     want(o, \"UVOffset\", \"Vector2\", \"0, 0\")
     want(o, \"UVScale\", \"Vector2\", \"1, 1\")
     want(o, \"ZIndex\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE Decal\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"DraggerService\") end)
   if ok and o then
     want(o, \"AlignDraggedObjects\", \"boolean\", \"true\")
     want(o, \"AngleSnapEnabled\", \"boolean\", \"true\")
     want(o, \"AngleSnapIncrement\", \"number\", \"45\")
     want(o, \"AnimateHover\", \"boolean\", \"false\")
     want(o, \"CollisionsEnabled\", \"boolean\", \"false\")
     want(o, \"DraggerCoordinateSpace\", \"EnumItem\", \"Enum.DraggerCoordinateSpace.Object\")
     want(o, \"DraggerMovementMode\", \"EnumItem\", \"Enum.DraggerMovementMode.Geometric\")
     want(o, \"GeometrySnapColor\", \"Color3\", \"1, 0, 1\")
     want(o, \"HoverAnimateFrequency\", \"number\", \"1\")
     want(o, \"HoverThickness\", \"number\", \"4\")
     want(o, \"JointsEnabled\", \"boolean\", \"false\")
     want(o, \"LinearSnapEnabled\", \"boolean\", \"true\")
     want(o, \"LinearSnapIncrement\", \"number\", \"1\")
     want(o, \"ShowHover\", \"boolean\", \"true\")
     want(o, \"ShowPivotIndicator\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE DraggerService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"FileMesh\") end)
   if ok and o then
     want(o, \"MeshContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"MeshId\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureId\", \"string\", \"\")
   else print(\"BK| UNREACHABLE FileMesh\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"GuiService\") end)
   if ok and o then
     want(o, \"AutoSelectGuiEnabled\", \"boolean\", \"true\")
     want(o, \"CoreGuiNavigationEnabled\", \"boolean\", \"true\")
     want(o, \"GuiNavigationEnabled\", \"boolean\", \"true\")
     want(o, \"IsModalDialog\", \"boolean\", \"false\")
     want(o, \"IsWindows\", \"boolean\", \"true\")
     want(o, \"MenuIsOpen\", \"boolean\", \"false\")
     want(o, \"PreferredTextSize\", \"EnumItem\", \"Enum.PreferredTextSize.Medium\")
     want(o, \"PreferredTransparency\", \"number\", \"1\")
     want(o, \"ReducedMotionEnabled\", \"boolean\", \"false\")
     want(o, \"SelectedObject\", \"nil\", \"nil\")
     want(o, \"TopbarInset\", \"Rect\", \"0, 0, 0, 0\")
     want(o, \"TouchControlsEnabled\", \"boolean\", \"true\")
     want(o, \"ViewportDisplaySize\", \"EnumItem\", \"Enum.DisplaySize.Medium\")
   else print(\"BK| UNREACHABLE GuiService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"HingeConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"ActuatorType\", \"EnumItem\", \"Enum.ActuatorType.None\")
     want(o, \"AngularResponsiveness\", \"number\", \"45\")
     want(o, \"AngularSpeed\", \"number\", \"0\")
     want(o, \"AngularVelocity\", \"number\", \"0\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Color\", \"BrickColor\", \"New Yeller\")
     want(o, \"CurrentAngle\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LimitsEnabled\", \"boolean\", \"false\")
     want(o, \"LowerAngle\", \"number\", \"-45\")
     want(o, \"MotorMaxAcceleration\", \"number\", \"500000\")
     want(o, \"MotorMaxTorque\", \"number\", \"0\")
     want(o, \"Radius\", \"number\", \"0.15000000596046448\")
     want(o, \"Restitution\", \"number\", \"0\")
     want(o, \"ServoMaxTorque\", \"number\", \"0\")
     want(o, \"SoftlockServoUponReachingTarget\", \"boolean\", \"false\")
     want(o, \"TargetAngle\", \"number\", \"0\")
     want(o, \"UpperAngle\", \"number\", \"45\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE HingeConstraint\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ImageButton\") end)
   if ok and o then
     want(o, \"HoverHapticEffect\", \"nil\", \"nil\")
     want(o, \"HoverImageContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"ImageContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"IsLoaded\", \"boolean\", \"false\")
     want(o, \"PressHapticEffect\", \"nil\", \"nil\")
     want(o, \"PressedImageContent\", \"Content\", \"Content{SourceType=None}\")
   else print(\"BK| UNREACHABLE ImageButton\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ImageLabel\") end)
   if ok and o then
     want(o, \"ImageContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"IsLoaded\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE ImageLabel\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"IncrementalPatchBuilder\") end)
   if ok and o then
     want(o, \"AddPathsToBundle\", \"boolean\", \"false\")
     want(o, \"BuildDebouncePeriod\", \"number\", \"0.1\")
     want(o, \"HighCompression\", \"boolean\", \"false\")
     want(o, \"SerializePatch\", \"boolean\", \"true\")
     want(o, \"UseFileLevelCompressionInsteadOfChunk\", \"boolean\", \"false\")
     want(o, \"ZstdCompression\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE IncrementalPatchBuilder\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"InsertService\") end)
   if ok and o then
     want(o, \"AllowInsertFreeModels\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE InsertService\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Lighting\") end)
   if ok and o then
     want(o, \"ColorShift_Bottom\", \"Color3\", \"0, 0, 0\")
     want(o, \"ColorShift_Top\", \"Color3\", \"0, 0, 0\")
     want(o, \"Outlines\", \"boolean\", \"false\")
     want(o, \"ShadowColor\", \"Color3\", \"0.7, 0.7, 0.72\")
     want(o, \"ShadowSoftness\", \"number\", \"0.20000000298023224\")
   else print(\"BK| UNREACHABLE Lighting\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"LocalScript\") end)
   if ok and o then
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LinkedSource\", \"string\", \"\")
   else print(\"BK| UNREACHABLE LocalScript\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"LocalizationService\") end)
   if ok and o then
     want(o, \"RobloxLocaleId\", \"string\", \"en-us\")
     want(o, \"SystemLocaleId\", \"string\", \"en-us\")
   else print(\"BK| UNREACHABLE LocalizationService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"MeshPart\") end)
   if ok and o then
     want(o, \"MeshSize\", \"Vector3\", \"0, 0, 0\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureID\", \"string\", \"\")
   else print(\"BK| UNREACHABLE MeshPart\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ModuleScript\") end)
   if ok and o then
     want(o, \"LinkedSource\", \"string\", \"\")
   else print(\"BK| UNREACHABLE ModuleScript\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Motor\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"C0\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"C1\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"CurrentAngle\", \"number\", \"0\")
     want(o, \"DesiredAngle\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"MaxVelocity\", \"number\", \"0\")
     want(o, \"Part0\", \"nil\", \"nil\")
     want(o, \"Part1\", \"nil\", \"nil\")
     want(o, \"part1\", \"nil\", \"nil\")
   else print(\"BK| UNREACHABLE Motor\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Motor6D\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"C0\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"C1\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"CurrentAngle\", \"number\", \"0\")
     want(o, \"DesiredAngle\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"MaxVelocity\", \"number\", \"0\")
     want(o, \"Part0\", \"nil\", \"nil\")
     want(o, \"Part1\", \"nil\", \"nil\")
     want(o, \"Transform\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"part1\", \"nil\", \"nil\")
   else print(\"BK| UNREACHABLE Motor6D\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"NegateOperation\") end)
   if ok and o then
     want(o, \"MeshSize\", \"Vector3\", \"1, 1, 1\")
     want(o, \"UsePartColor\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE NegateOperation\") bad = bad + 1 end end
do local ok, o = pcall(function() return settings():GetService(\"NetworkSettings\") end)
   if ok and o then
     want(o, \"IncomingReplicationLag\", \"number\", \"0\")
     want(o, \"PrintJoinSizeBreakdown\", \"boolean\", \"false\")
     want(o, \"PrintPhysicsErrors\", \"boolean\", \"false\")
     want(o, \"PrintStreamInstanceQuota\", \"boolean\", \"false\")
     want(o, \"RandomizeJoinInstanceOrder\", \"boolean\", \"true\")
     want(o, \"RenderStreamedRegions\", \"boolean\", \"false\")
     want(o, \"ShowActiveAnimationAsset\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE NetworkSettings\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Part\") end)
   if ok and o then
     want(o, \"FormFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
     want(o, \"formFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
   else print(\"BK| UNREACHABLE Part\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"PartOperation\") end)
   if ok and o then
     want(o, \"MeshSize\", \"Vector3\", \"1, 1, 1\")
     want(o, \"UsePartColor\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE PartOperation\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ParticleEmitter\") end)
   if ok and o then
     want(o, \"Acceleration\", \"Vector3\", \"0, 0, 0\")
     want(o, \"Brightness\", \"number\", \"1\")
     want(o, \"Color\", \"ColorSequence\", \"0 1 1 1 0 1 1 1 1 0 \")
     want(o, \"EmissionDirection\", \"EnumItem\", \"Enum.NormalId.Top\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"FlipbookBlendFrames\", \"boolean\", \"true\")
     want(o, \"FlipbookFramerate\", \"NumberRange\", \"1 1 \")
     want(o, \"FlipbookIncompatible\", \"string\", \"Particle texture must be 1024 by 1024 to use flipbooks.\")
     want(o, \"FlipbookLayout\", \"EnumItem\", \"Enum.ParticleFlipbookLayout.None\")
     want(o, \"FlipbookMode\", \"EnumItem\", \"Enum.ParticleFlipbookMode.Loop\")
     want(o, \"FlipbookSizeX\", \"number\", \"1\")
     want(o, \"FlipbookSizeY\", \"number\", \"1\")
     want(o, \"FlipbookStartRandom\", \"boolean\", \"false\")
     want(o, \"LightInfluence\", \"number\", \"0\")
     want(o, \"LocalTransparencyModifier\", \"number\", \"0\")
     want(o, \"LockedToPart\", \"boolean\", \"false\")
     want(o, \"RotSpeed\", \"NumberRange\", \"0 0 \")
     want(o, \"Rotation\", \"NumberRange\", \"0 0 \")
     want(o, \"ShapeInOut\", \"EnumItem\", \"Enum.ParticleEmitterShapeInOut.Outward\")
     want(o, \"ShapePartial\", \"number\", \"1\")
     want(o, \"ShapeStyle\", \"EnumItem\", \"Enum.ParticleEmitterShapeStyle.Volume\")
     want(o, \"Size\", \"NumberSequence\", \"0 1 0 1 1 0 \")
     want(o, \"Squash\", \"NumberSequence\", \"0 0 0 1 0 0 \")
     want(o, \"Texture\", \"string\", \"rbxasset://textures/particles/sparkles_main.dds\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=Uri, Uri=rbxasset://textures/particles/sparkles_main.dds}\")
     want(o, \"TimeScale\", \"number\", \"1\")
     want(o, \"Transparency\", \"NumberSequence\", \"0 0 0 1 0 0 \")
     want(o, \"VelocityInheritance\", \"number\", \"0\")
     want(o, \"VelocitySpread\", \"number\", \"0\")
     want(o, \"WindAffectsDrag\", \"boolean\", \"false\")
     want(o, \"ZOffset\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE ParticleEmitter\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"PathfindingService\") end)
   if ok and o then
     want(o, \"EmptyCutoff\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE PathfindingService\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"PlayerDataService\") end)
   if ok and o then
     want(o, \"LoadFailureBehavior\", \"EnumItem\", \"Enum.PlayerDataLoadFailureBehavior.Failure\")
   else print(\"BK| UNREACHABLE PlayerDataService\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Players\") end)
   if ok and o then
     want(o, \"BubbleChat\", \"boolean\", \"false\")
     want(o, \"CharacterAutoLoads\", \"boolean\", \"true\")
     want(o, \"ClassicChat\", \"boolean\", \"true\")
     want(o, \"PreferredPlayers\", \"number\", \"60\")
     want(o, \"RespawnTime\", \"number\", \"3\")
     want(o, \"numPlayers\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE Players\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ProximityPrompt\") end)
   if ok and o then
     want(o, \"ActionText\", \"string\", \"Interact\")
     want(o, \"AutoLocalize\", \"boolean\", \"true\")
     want(o, \"ClickablePrompt\", \"boolean\", \"true\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Exclusivity\", \"EnumItem\", \"Enum.ProximityPromptExclusivity.OnePerButton\")
     want(o, \"GamepadKeyCode\", \"EnumItem\", \"Enum.KeyCode.ButtonX\")
     want(o, \"HoldDuration\", \"number\", \"0\")
     want(o, \"KeyboardKeyCode\", \"EnumItem\", \"Enum.KeyCode.E\")
     want(o, \"MaxActivationDistance\", \"number\", \"10\")
     want(o, \"MaxIndicatorDistance\", \"number\", \"0\")
     want(o, \"ObjectText\", \"string\", \"\")
     want(o, \"RequiresLineOfSight\", \"boolean\", \"true\")
     want(o, \"RootLocalizationTable\", \"nil\", \"nil\")
     want(o, \"Style\", \"EnumItem\", \"Enum.ProximityPromptStyle.Default\")
     want(o, \"UIOffset\", \"Vector2\", \"0, 0\")
   else print(\"BK| UNREACHABLE ProximityPrompt\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"ProximityPromptService\") end)
   if ok and o then
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"MaxIndicatorsVisible\", \"number\", \"16\")
     want(o, \"MaxPromptsVisible\", \"number\", \"16\")
   else print(\"BK| UNREACHABLE ProximityPromptService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"RodConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Color\", \"BrickColor\", \"Black\")
     want(o, \"CurrentDistance\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Length\", \"number\", \"5\")
     want(o, \"LimitAngle0\", \"number\", \"90\")
     want(o, \"LimitAngle1\", \"number\", \"90\")
     want(o, \"LimitsEnabled\", \"boolean\", \"false\")
     want(o, \"Thickness\", \"number\", \"0.10000000149011612\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE RodConstraint\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"RopeConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Color\", \"BrickColor\", \"Earth orange\")
     want(o, \"CurrentDistance\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Length\", \"number\", \"5\")
     want(o, \"Restitution\", \"number\", \"0\")
     want(o, \"Thickness\", \"number\", \"0.10000000149011612\")
     want(o, \"Visible\", \"boolean\", \"false\")
     want(o, \"WinchEnabled\", \"boolean\", \"false\")
     want(o, \"WinchForce\", \"number\", \"10000\")
     want(o, \"WinchResponsiveness\", \"number\", \"45\")
     want(o, \"WinchSpeed\", \"number\", \"2\")
     want(o, \"WinchTarget\", \"number\", \"5\")
   else print(\"BK| UNREACHABLE RopeConstraint\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Script\") end)
   if ok and o then
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"LinkedSource\", \"string\", \"\")
   else print(\"BK| UNREACHABLE Script\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ScrollingFrame\") end)
   if ok and o then
     want(o, \"BottomImageContent\", \"Content\", \"Content{SourceType=Uri, Uri=rbxasset://textures/ui/Scroll/scroll-bottom.png}\")
     want(o, \"MidImageContent\", \"Content\", \"Content{SourceType=Uri, Uri=rbxasset://textures/ui/Scroll/scroll-middle.png}\")
     want(o, \"TopImageContent\", \"Content\", \"Content{SourceType=Uri, Uri=rbxasset://textures/ui/Scroll/scroll-top.png}\")
   else print(\"BK| UNREACHABLE ScrollingFrame\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Seat\") end)
   if ok and o then
     want(o, \"Disabled\", \"boolean\", \"false\")
     want(o, \"FormFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
     want(o, \"Occupant\", \"nil\", \"nil\")
     want(o, \"Shape\", \"EnumItem\", \"Enum.PartType.Block\")
     want(o, \"formFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
   else print(\"BK| UNREACHABLE Seat\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Selection\") end)
   if ok and o then
     want(o, \"SelectionThickness\", \"number\", \"0.019999999552965164\")
   else print(\"BK| UNREACHABLE Selection\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SelectionBox\") end)
   if ok and o then
     want(o, \"Color\", \"BrickColor\", \"Bright blue\")
     want(o, \"SurfaceColor\", \"BrickColor\", \"Bright blue\")
   else print(\"BK| UNREACHABLE SelectionBox\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SelectionSphere\") end)
   if ok and o then
     want(o, \"Color\", \"BrickColor\", \"Bright blue\")
     want(o, \"SurfaceColor\", \"BrickColor\", \"Bright blue\")
   else print(\"BK| UNREACHABLE SelectionSphere\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Sound\") end)
   if ok and o then
     want(o, \"AcousticSimulationEnabled\", \"boolean\", \"true\")
     want(o, \"AudioContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"EmitterSize\", \"number\", \"10\")
     want(o, \"IsLoaded\", \"boolean\", \"false\")
     want(o, \"IsPaused\", \"boolean\", \"true\")
     want(o, \"IsPlaying\", \"boolean\", \"false\")
     want(o, \"LoopRegion\", \"NumberRange\", \"0 60000 \")
     want(o, \"MaxDistance\", \"number\", \"10000\")
     want(o, \"MinDistance\", \"number\", \"10\")
     want(o, \"Pitch\", \"number\", \"1\")
     want(o, \"PlayOnRemove\", \"boolean\", \"false\")
     want(o, \"PlaybackLoudness\", \"number\", \"0\")
     want(o, \"PlaybackRegion\", \"NumberRange\", \"0 60000 \")
     want(o, \"PlaybackRegionsEnabled\", \"boolean\", \"false\")
     want(o, \"SoundGroup\", \"nil\", \"nil\")
     want(o, \"TimeLength\", \"number\", \"0\")
     want(o, \"TimePosition\", \"number\", \"0\")
     want(o, \"isPlaying\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE Sound\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"SoundService\") end)
   if ok and o then
     want(o, \"AcousticSimulationEnabled\", \"boolean\", \"false\")
     want(o, \"DiffractionEnabled\", \"boolean\", \"true\")
     want(o, \"ListenerCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"ListenerObject\", \"nil\", \"nil\")
     want(o, \"ListenerType\", \"EnumItem\", \"Enum.ListenerType.Camera\")
     want(o, \"OcclusionEnabled\", \"boolean\", \"true\")
     want(o, \"ReverbEnabled\", \"boolean\", \"true\")
   else print(\"BK| UNREACHABLE SoundService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SpawnLocation\") end)
   if ok and o then
     want(o, \"AllowTeamChangeOnTouch\", \"boolean\", \"false\")
     want(o, \"Duration\", \"number\", \"10\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"FormFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
     want(o, \"Neutral\", \"boolean\", \"true\")
     want(o, \"Shape\", \"EnumItem\", \"Enum.PartType.Block\")
     want(o, \"TeamColor\", \"BrickColor\", \"Medium stone grey\")
     want(o, \"formFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
   else print(\"BK| UNREACHABLE SpawnLocation\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SpecialMesh\") end)
   if ok and o then
     want(o, \"MeshContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"MeshId\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureId\", \"string\", \"\")
   else print(\"BK| UNREACHABLE SpecialMesh\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SpringConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Coils\", \"number\", \"3\")
     want(o, \"Color\", \"BrickColor\", \"Lemon metalic\")
     want(o, \"CurrentLength\", \"number\", \"0\")
     want(o, \"Damping\", \"number\", \"0\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"FreeLength\", \"number\", \"1\")
     want(o, \"LimitsEnabled\", \"boolean\", \"false\")
     want(o, \"MaxForce\", \"number\", \"inf\")
     want(o, \"MaxLength\", \"number\", \"5\")
     want(o, \"MinLength\", \"number\", \"0\")
     want(o, \"Radius\", \"number\", \"0.4000000059604645\")
     want(o, \"Stiffness\", \"number\", \"0\")
     want(o, \"Thickness\", \"number\", \"0.10000000149011612\")
     want(o, \"Visible\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE SpringConstraint\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"StarterGui\") end)
   if ok and o then
     want(o, \"ResetPlayerGuiOnSpawn\", \"boolean\", \"true\")
     want(o, \"ScreenOrientation\", \"EnumItem\", \"Enum.ScreenOrientation.Sensor\")
     want(o, \"ShowDevelopmentGui\", \"boolean\", \"true\")
   else print(\"BK| UNREACHABLE StarterGui\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"StarterPlayer\") end)
   if ok and o then
     want(o, \"AutoJumpEnabled\", \"boolean\", \"true\")
     want(o, \"CameraMaxZoomDistance\", \"number\", \"128\")
     want(o, \"CameraMinZoomDistance\", \"number\", \"0.5\")
     want(o, \"CameraMode\", \"EnumItem\", \"Enum.CameraMode.Classic\")
     want(o, \"CharacterBreakJointsOnDeath\", \"boolean\", \"false\")
     want(o, \"CharacterJumpHeight\", \"number\", \"7.199999809265137\")
     want(o, \"CharacterJumpPower\", \"number\", \"50\")
     want(o, \"CharacterMaxSlopeAngle\", \"number\", \"89\")
     want(o, \"CharacterUseJumpPower\", \"boolean\", \"false\")
     want(o, \"CharacterWalkSpeed\", \"number\", \"16\")
     want(o, \"ClassicDeath\", \"boolean\", \"true\")
     want(o, \"DevCameraOcclusionMode\", \"EnumItem\", \"Enum.DevCameraOcclusionMode.Zoom\")
     want(o, \"DevComputerCameraMovementMode\", \"EnumItem\", \"Enum.DevComputerCameraMovementMode.UserChoice\")
     want(o, \"DevComputerMovementMode\", \"EnumItem\", \"Enum.DevComputerMovementMode.UserChoice\")
     want(o, \"DevTouchCameraMovementMode\", \"EnumItem\", \"Enum.DevTouchCameraMovementMode.UserChoice\")
     want(o, \"DevTouchMovementMode\", \"EnumItem\", \"Enum.DevTouchMovementMode.UserChoice\")
     want(o, \"EnableMouseLockOption\", \"boolean\", \"true\")
     want(o, \"HealthDisplayDistance\", \"number\", \"100\")
     want(o, \"LoadCharacterAppearance\", \"boolean\", \"true\")
     want(o, \"LuaCharacterController\", \"EnumItem\", \"Enum.CharacterControlMode.Default\")
     want(o, \"NameDisplayDistance\", \"number\", \"100\")
     want(o, \"UserEmotesEnabled\", \"boolean\", \"true\")
   else print(\"BK| UNREACHABLE StarterPlayer\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"Stats\") end)
   if ok and o then
     want(o, \"ContactsCount\", \"number\", \"0\")
     want(o, \"DataReceiveKbps\", \"number\", \"0.3860374093055725\")
     want(o, \"DataSendKbps\", \"number\", \"0.4075583219528198\")
     want(o, \"FrameTime\", \"number\", \"0.06012890115380287\")
     want(o, \"HeartbeatTime\", \"number\", \"0.0008391743758693337\")
     want(o, \"HeartbeatTimeMs\", \"number\", \"0.8391743898391724\")
     want(o, \"InstanceCount\", \"number\", \"3843\")
     want(o, \"MemoryTrackingEnabled\", \"boolean\", \"true\")
     want(o, \"MovingPrimitivesCount\", \"number\", \"0\")
     want(o, \"PhysicsReceiveKbps\", \"number\", \"0\")
     want(o, \"PhysicsSendKbps\", \"number\", \"0\")
     want(o, \"PhysicsStepTime\", \"number\", \"0\")
     want(o, \"PhysicsStepTimeMs\", \"number\", \"0\")
     want(o, \"PrimitivesCount\", \"number\", \"18\")
     want(o, \"RenderCPUFrameTime\", \"number\", \"0.0024683999363332987\")
     want(o, \"RenderGPUFrameTime\", \"number\", \"5.208333320183556e-08\")
     want(o, \"SceneDrawcallCount\", \"number\", \"3\")
     want(o, \"SceneTriangleCount\", \"number\", \"28\")
     want(o, \"ShadowsDrawcallCount\", \"number\", \"0\")
     want(o, \"ShadowsTriangleCount\", \"number\", \"0\")
     want(o, \"UI2DDrawcallCount\", \"number\", \"1\")
     want(o, \"UI2DTriangleCount\", \"number\", \"42\")
     want(o, \"UI3DDrawcallCount\", \"number\", \"0\")
     want(o, \"UI3DTriangleCount\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE Stats\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"StudioService\") end)
   if ok and o then
     want(o, \"ActiveScript\", \"nil\", \"nil\")
     want(o, \"DraggerSolveConstraints\", \"boolean\", \"false\")
     want(o, \"DrawConstraintsOnTop\", \"boolean\", \"true\")
     want(o, \"GridSize\", \"number\", \"1\")
     want(o, \"RotateIncrement\", \"number\", \"45\")
     want(o, \"ShowConstraintDetails\", \"boolean\", \"false\")
     want(o, \"StudioLocaleId\", \"string\", \"en_US\")
     want(o, \"UseLocalSpace\", \"boolean\", \"true\")
   else print(\"BK| UNREACHABLE StudioService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"SurfaceGui\") end)
   if ok and o then
     want(o, \"AbsolutePosition\", \"Vector2\", \"0, 0\")
     want(o, \"Active\", \"boolean\", \"true\")
     want(o, \"Adornee\", \"nil\", \"nil\")
     want(o, \"AutoLocalize\", \"boolean\", \"true\")
     want(o, \"CanvasSize\", \"Vector2\", \"800, 600\")
     want(o, \"ClipsDescendants\", \"boolean\", \"false\")
     want(o, \"LightInfluence\", \"number\", \"0\")
     want(o, \"Localize\", \"boolean\", \"true\")
     want(o, \"MaxDistance\", \"number\", \"0\")
     want(o, \"RootLocalizationTable\", \"nil\", \"nil\")
     want(o, \"SelectionBehaviorDown\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorLeft\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorRight\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionBehaviorUp\", \"EnumItem\", \"Enum.SelectionBehavior.Escape\")
     want(o, \"SelectionGroup\", \"boolean\", \"false\")
     want(o, \"SizingMode\", \"EnumItem\", \"Enum.SurfaceGuiSizingMode.FixedSize\")
     want(o, \"ToolPunchThroughDistance\", \"number\", \"0\")
     want(o, \"ZIndexBehavior\", \"EnumItem\", \"Enum.ZIndexBehavior.Global\")
     want(o, \"ZOffset\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE SurfaceGui\") bad = bad + 1 end end
do local ok, o = pcall(function() return settings():GetService(\"TaskScheduler\") end)
   if ok and o then
     want(o, \"SchedulerDutyCycle\", \"number\", \"0\")
     want(o, \"SchedulerRate\", \"number\", \"0\")
     want(o, \"ThreadPoolConfig\", \"EnumItem\", \"Enum.ThreadPoolConfig.Auto\")
     want(o, \"ThreadPoolSize\", \"number\", \"12\")
   else print(\"BK| UNREACHABLE TaskScheduler\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Team\") end)
   if ok and o then
     want(o, \"AutoAssignable\", \"boolean\", \"true\")
     want(o, \"AutoColorCharacters\", \"boolean\", \"true\")
     want(o, \"Score\", \"number\", \"0\")
     want(o, \"TeamColor\", \"BrickColor\", \"White\")
   else print(\"BK| UNREACHABLE Team\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"TeleportService\") end)
   if ok and o then
     want(o, \"CustomizedTeleportUI\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE TeleportService\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"TestService\") end)
   if ok and o then
     want(o, \"AutoRuns\", \"boolean\", \"true\")
     want(o, \"Description\", \"string\", \"\")
     want(o, \"ErrorCount\", \"number\", \"0\")
     want(o, \"ExecuteWithStudioRun\", \"boolean\", \"false\")
     want(o, \"Is30FpsThrottleEnabled\", \"boolean\", \"true\")
     want(o, \"IsPhysicsEnvironmentalThrottled\", \"boolean\", \"true\")
     want(o, \"IsSleepAllowed\", \"boolean\", \"true\")
     want(o, \"NumberOfPlayers\", \"number\", \"0\")
     want(o, \"SimulateSecondsLag\", \"number\", \"0\")
     want(o, \"TestCount\", \"number\", \"0\")
     want(o, \"ThrottlePhysicsToRealtime\", \"boolean\", \"true\")
     want(o, \"Timeout\", \"number\", \"10\")
     want(o, \"WarnCount\", \"number\", \"0\")
   else print(\"BK| UNREACHABLE TestService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"TextBox\") end)
   if ok and o then
     want(o, \"ContentText\", \"string\", \"TextBox\")
     want(o, \"FontFace\", \"Font\", \"Font { Family = rbxasset://fonts/families/LegacyArial.json, Weight = Regular, Style = Normal }\")
     want(o, \"TextColor\", \"BrickColor\", \"Black\")
     want(o, \"TextFits\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE TextBox\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"TextButton\") end)
   if ok and o then
     want(o, \"ContentText\", \"string\", \"Button\")
     want(o, \"FontFace\", \"Font\", \"Font { Family = rbxasset://fonts/families/LegacyArial.json, Weight = Regular, Style = Normal }\")
     want(o, \"HoverHapticEffect\", \"nil\", \"nil\")
     want(o, \"LocalizedText\", \"string\", \"\")
     want(o, \"PressHapticEffect\", \"nil\", \"nil\")
     want(o, \"TextColor\", \"BrickColor\", \"Black\")
     want(o, \"TextFits\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE TextButton\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"TextLabel\") end)
   if ok and o then
     want(o, \"ContentText\", \"string\", \"Label\")
     want(o, \"FontFace\", \"Font\", \"Font { Family = rbxasset://fonts/families/LegacyArial.json, Weight = Regular, Style = Normal }\")
     want(o, \"LocalizedText\", \"string\", \"\")
     want(o, \"TextColor\", \"BrickColor\", \"Black\")
     want(o, \"TextFits\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE TextLabel\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Texture\") end)
   if ok and o then
     want(o, \"AutoLocalize\", \"boolean\", \"true\")
     want(o, \"Color3\", \"Color3\", \"1, 1, 1\")
     want(o, \"ColorMap\", \"string\", \"\")
     want(o, \"ColorMapContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"EmissiveStrength\", \"number\", \"1\")
     want(o, \"EmissiveTint\", \"Color3\", \"1, 1, 1\")
     want(o, \"Face\", \"EnumItem\", \"Enum.NormalId.Front\")
     want(o, \"LocalTransparencyModifier\", \"number\", \"0\")
     want(o, \"OffsetStudsU\", \"number\", \"0\")
     want(o, \"OffsetStudsV\", \"number\", \"0\")
     want(o, \"Rotation\", \"number\", \"0\")
     want(o, \"Shiny\", \"number\", \"20\")
     want(o, \"Specular\", \"number\", \"0\")
     want(o, \"StudsPerTileU\", \"number\", \"2\")
     want(o, \"StudsPerTileV\", \"number\", \"2\")
     want(o, \"Texture\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"Transparency\", \"number\", \"0\")
     want(o, \"UVOffset\", \"Vector2\", \"0, 0\")
     want(o, \"UVScale\", \"Vector2\", \"1, 1\")
     want(o, \"ZIndex\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE Texture\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Tool\") end)
   if ok and o then
     want(o, \"CanBeDropped\", \"boolean\", \"true\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Grip\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"GripForward\", \"Vector3\", \"-0, -0, -1\")
     want(o, \"GripPos\", \"Vector3\", \"0, 0, 0\")
     want(o, \"GripRight\", \"Vector3\", \"1, 0, 0\")
     want(o, \"GripUp\", \"Vector3\", \"0, 1, 0\")
     want(o, \"ManualActivationOnly\", \"boolean\", \"false\")
     want(o, \"RequiresHandle\", \"boolean\", \"true\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureId\", \"string\", \"\")
     want(o, \"ToolTip\", \"string\", \"\")
   else print(\"BK| UNREACHABLE Tool\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Trail\") end)
   if ok and o then
     want(o, \"Attachment0\", \"nil\", \"nil\")
     want(o, \"Attachment1\", \"nil\", \"nil\")
     want(o, \"Brightness\", \"number\", \"1\")
     want(o, \"Color\", \"ColorSequence\", \"0 1 1 1 0 1 1 1 1 0 \")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"FaceCamera\", \"boolean\", \"false\")
     want(o, \"LightInfluence\", \"number\", \"0\")
     want(o, \"LocalTransparencyModifier\", \"number\", \"0\")
     want(o, \"MaxLength\", \"number\", \"0\")
     want(o, \"Texture\", \"string\", \"\")
     want(o, \"TextureContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"TextureLength\", \"number\", \"1\")
     want(o, \"TextureMode\", \"EnumItem\", \"Enum.TextureMode.Stretch\")
     want(o, \"Transparency\", \"NumberSequence\", \"0 0.5 0 1 0.5 0 \")
   else print(\"BK| UNREACHABLE Trail\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"TrussPart\") end)
   if ok and o then
     want(o, \"Style\", \"EnumItem\", \"Enum.Style.AlternatingSupports\")
   else print(\"BK| UNREACHABLE TrussPart\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Tween\") end)
   if ok and o then
     want(o, \"Instance\", \"nil\", \"nil\")
     want(o, \"PlaybackState\", \"EnumItem\", \"Enum.PlaybackState.Begin\")
     want(o, \"TweenInfo\", \"TweenInfo\", \"Time:1 DelayTime:0 RepeatCount:0 Reverses:False EasingDirection:Out EasingStyle:Quad\")
   else print(\"BK| UNREACHABLE Tween\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UICorner\") end)
   if ok and o then
     want(o, \"BottomLeftRadius\", \"UDim\", \"0, 8\")
     want(o, \"BottomRightRadius\", \"UDim\", \"0, 8\")
     want(o, \"TopLeftRadius\", \"UDim\", \"0, 8\")
     want(o, \"TopRightRadius\", \"UDim\", \"0, 8\")
   else print(\"BK| UNREACHABLE UICorner\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UIGradient\") end)
   if ok and o then
     want(o, \"Color\", \"ColorSequence\", \"0 1 1 1 0 1 1 1 1 0 \")
     want(o, \"Scale\", \"number\", \"1\")
     want(o, \"TileMode\", \"EnumItem\", \"Enum.GradientTileMode.Clamp\")
     want(o, \"Transparency\", \"NumberSequence\", \"0 0 0 1 0 0 \")
     want(o, \"Type\", \"EnumItem\", \"Enum.GradientType.Linear\")
   else print(\"BK| UNREACHABLE UIGradient\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UIGridLayout\") end)
   if ok and o then
     want(o, \"AbsoluteCellCount\", \"Vector2\", \"0, 0\")
     want(o, \"AbsoluteCellSize\", \"Vector2\", \"100, 100\")
     want(o, \"CellPadding\", \"UDim2\", \"{0, 5}, {0, 5}\")
     want(o, \"CellSize\", \"UDim2\", \"{0, 100}, {0, 100}\")
     want(o, \"FillDirectionMaxCells\", \"number\", \"0\")
     want(o, \"StartCorner\", \"EnumItem\", \"Enum.StartCorner.TopLeft\")
   else print(\"BK| UNREACHABLE UIGridLayout\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UIPageLayout\") end)
   if ok and o then
     want(o, \"Animated\", \"boolean\", \"true\")
     want(o, \"Circular\", \"boolean\", \"false\")
     want(o, \"CurrentPage\", \"nil\", \"nil\")
     want(o, \"EasingDirection\", \"EnumItem\", \"Enum.EasingDirection.Out\")
     want(o, \"GamepadInputEnabled\", \"boolean\", \"true\")
     want(o, \"ScrollWheelInputEnabled\", \"boolean\", \"true\")
     want(o, \"TouchInputEnabled\", \"boolean\", \"true\")
     want(o, \"TweenTime\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE UIPageLayout\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UIStroke\") end)
   if ok and o then
     want(o, \"BorderOffset\", \"UDim\", \"0, 0\")
     want(o, \"BorderStrokePosition\", \"EnumItem\", \"Enum.BorderStrokePosition.Outer\")
     want(o, \"LineJoinMode\", \"EnumItem\", \"Enum.LineJoinMode.Round\")
     want(o, \"StrokeSizingMode\", \"EnumItem\", \"Enum.StrokeSizingMode.FixedSize\")
     want(o, \"ZIndex\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE UIStroke\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UITableLayout\") end)
   if ok and o then
     want(o, \"FillEmptySpaceColumns\", \"boolean\", \"false\")
     want(o, \"FillEmptySpaceRows\", \"boolean\", \"false\")
     want(o, \"MajorAxis\", \"EnumItem\", \"Enum.TableMajorAxis.RowMajor\")
   else print(\"BK| UNREACHABLE UITableLayout\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"UnionOperation\") end)
   if ok and o then
     want(o, \"MeshSize\", \"Vector3\", \"1, 1, 1\")
     want(o, \"UsePartColor\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE UnionOperation\") bad = bad + 1 end end
do local ok, o = pcall(function() return UserSettings():GetService(\"UserGameSettings\") end)
   if ok and o then
     want(o, \"ComputerCameraMovementMode\", \"EnumItem\", \"Enum.ComputerCameraMovementMode.Default\")
     want(o, \"ComputerMovementMode\", \"EnumItem\", \"Enum.ComputerMovementMode.Default\")
     want(o, \"ControlMode\", \"EnumItem\", \"Enum.ControlMode.Classic\")
     want(o, \"GamepadCameraSensitivity\", \"number\", \"1\")
     want(o, \"MouseSensitivity\", \"number\", \"1\")
     want(o, \"RCCProfilerRecordFrameRate\", \"number\", \"1\")
     want(o, \"RCCProfilerRecordTimeFrame\", \"number\", \"1\")
     want(o, \"RotationType\", \"EnumItem\", \"Enum.RotationType.MovementRelative\")
     want(o, \"SavedQualityLevel\", \"EnumItem\", \"Enum.SavedQualitySetting.Automatic\")
     want(o, \"TouchCameraMovementMode\", \"EnumItem\", \"Enum.TouchCameraMovementMode.Default\")
     want(o, \"TouchMovementMode\", \"EnumItem\", \"Enum.TouchMovementMode.Default\")
   else print(\"BK| UNREACHABLE UserGameSettings\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"UserInputService\") end)
   if ok and o then
     want(o, \"AccelerometerEnabled\", \"boolean\", \"false\")
     want(o, \"GamepadEnabled\", \"boolean\", \"false\")
     want(o, \"GyroscopeEnabled\", \"boolean\", \"false\")
     want(o, \"KeyboardEnabled\", \"boolean\", \"true\")
     want(o, \"ModalEnabled\", \"boolean\", \"false\")
     want(o, \"MouseBehavior\", \"EnumItem\", \"Enum.MouseBehavior.Default\")
     want(o, \"MouseDeltaSensitivity\", \"number\", \"1\")
     want(o, \"MouseEnabled\", \"boolean\", \"true\")
     want(o, \"MouseIcon\", \"string\", \"\")
     want(o, \"MouseIconContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"MouseIconEnabled\", \"boolean\", \"true\")
     want(o, \"OnScreenKeyboardPosition\", \"Vector2\", \"0, 0\")
     want(o, \"OnScreenKeyboardSize\", \"Vector2\", \"0, 0\")
     want(o, \"OnScreenKeyboardVisible\", \"boolean\", \"false\")
     want(o, \"PreferredInput\", \"EnumItem\", \"Enum.PreferredInput.KeyboardAndMouse\")
     want(o, \"TouchEnabled\", \"boolean\", \"false\")
     want(o, \"UserHeadCFrame\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"VREnabled\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE UserInputService\") bad = bad + 1 end end
do local ok, o = pcall(function() return game:GetService(\"VRService\") end)
   if ok and o then
     want(o, \"AutomaticScaling\", \"EnumItem\", \"Enum.VRScaling.World\")
     want(o, \"AvatarGestures\", \"boolean\", \"false\")
     want(o, \"ControllerModels\", \"EnumItem\", \"Enum.VRControllerModelMode.Transparent\")
     want(o, \"FadeOutViewOnCollision\", \"boolean\", \"true\")
     want(o, \"GuiInputUserCFrame\", \"EnumItem\", \"Enum.UserCFrame.Head\")
     want(o, \"LaserPointer\", \"EnumItem\", \"Enum.VRLaserPointerMode.Pointer\")
     want(o, \"ThirdPersonFollowCamEnabled\", \"boolean\", \"true\")
     want(o, \"VREnabled\", \"boolean\", \"false\")
   else print(\"BK| UNREACHABLE VRService\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"VehicleSeat\") end)
   if ok and o then
     want(o, \"AreHingesDetected\", \"number\", \"0\")
     want(o, \"Disabled\", \"boolean\", \"false\")
     want(o, \"HeadsUpDisplay\", \"boolean\", \"true\")
     want(o, \"MaxSpeed\", \"number\", \"25\")
     want(o, \"Occupant\", \"nil\", \"nil\")
     want(o, \"Steer\", \"number\", \"0\")
     want(o, \"SteerFloat\", \"number\", \"0\")
     want(o, \"Throttle\", \"number\", \"0\")
     want(o, \"ThrottleFloat\", \"number\", \"0\")
     want(o, \"Torque\", \"number\", \"10\")
     want(o, \"TurnSpeed\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE VehicleSeat\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"VideoFrame\") end)
   if ok and o then
     want(o, \"IsLoaded\", \"boolean\", \"false\")
     want(o, \"Looped\", \"boolean\", \"false\")
     want(o, \"Playing\", \"boolean\", \"false\")
     want(o, \"Resolution\", \"Vector2\", \"0, 0\")
     want(o, \"RollOffMaxDistance\", \"number\", \"10000\")
     want(o, \"RollOffMinDistance\", \"number\", \"1\")
     want(o, \"RollOffMode\", \"EnumItem\", \"Enum.RollOffMode.Inverse\")
     want(o, \"TimeLength\", \"number\", \"0\")
     want(o, \"TimePosition\", \"number\", \"0\")
     want(o, \"Video\", \"string\", \"\")
     want(o, \"VideoContent\", \"Content\", \"Content{SourceType=None}\")
     want(o, \"Volume\", \"number\", \"1\")
   else print(\"BK| UNREACHABLE VideoFrame\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"ViewportFrame\") end)
   if ok and o then
     want(o, \"Ambient\", \"Color3\", \"0.784314, 0.784314, 0.784314\")
     want(o, \"CurrentCamera\", \"nil\", \"nil\")
     want(o, \"ImageColor3\", \"Color3\", \"1, 1, 1\")
     want(o, \"ImageTransparency\", \"number\", \"0\")
     want(o, \"LightColor\", \"Color3\", \"0.54902, 0.54902, 0.54902\")
     want(o, \"LightDirection\", \"Vector3\", \"-1, -1, -1\")
   else print(\"BK| UNREACHABLE ViewportFrame\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"WedgePart\") end)
   if ok and o then
     want(o, \"FormFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
     want(o, \"formFactor\", \"EnumItem\", \"Enum.FormFactor.Brick\")
   else print(\"BK| UNREACHABLE WedgePart\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"Weld\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"C0\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"C1\", \"CFrame\", \"0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Part0\", \"nil\", \"nil\")
     want(o, \"Part1\", \"nil\", \"nil\")
     want(o, \"part1\", \"nil\", \"nil\")
   else print(\"BK| UNREACHABLE Weld\") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new(\"WeldConstraint\") end)
   if ok and o then
     want(o, \"Active\", \"boolean\", \"false\")
     want(o, \"Enabled\", \"boolean\", \"true\")
     want(o, \"Part0\", \"nil\", \"nil\")
     want(o, \"Part1\", \"nil\", \"nil\")
   else print(\"BK| UNREACHABLE WeldConstraint\") bad = bad + 1 end end
print(\"BK| checked = \" .. tostring(checked))
print(\"BK| wrong = \" .. tostring(bad))
")

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/bulkprops.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "BK| checked = 697"
        "BK| wrong = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "captured defaults no longer match the client:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
