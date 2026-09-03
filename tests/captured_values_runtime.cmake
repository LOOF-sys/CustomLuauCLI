# *** 1479 CAPTURED DEFAULTS, 202 CLASSES -- THE VALUES, NOT JUST THE NAMES. ***
#
# Read off a live client on 2026-08-31 (probes CAPT1-CAPT5) and asserted here
# by TYPE and by exact tostring.
#
# *** THE REVERSE AUDIT DOES NOT COVER THIS. *** It proves a member is present
# and that nothing is present which should not be. It never looks at the
# VALUE, so every one of these could have drifted -- a later class block
# overwriting one, or the seeding generator re-run against a different
# capture -- and the whole suite would still have passed.
#
# EVERY VALUE IS MEASURED. None is derived from a member name, and the ones
# that would have been wrong if guessed look entirely ordinary:
#
#     HumanoidDescription.BodyTypeScale  0.30000001192092896, a float32 0.3
#     HumanoidDescription.HeadColor      black, not a skin tone
#     Sky.StarCount                      3000
#     LinearVelocity.MaxAxesForce        1000 per axis, not inf
#     BodyColors.TorsoColor              Dark green, with Cool yellow arms
#
# Rows carrying a raw pointer in their text are EXCLUDED: those are per-run
# identities rather than defaults, and asserting one would pin a single
# session. Members a client itself refuses are excluded too -- VideoFrame's
# InternalVideoUsage and MaximumResolution want the InternalTest capability,
# and VoiceChatInternal fails its own security check.
if(NOT DEFINED EXECUTABLE OR NOT DEFINED WORK_DIR)
    message(FATAL_ERROR "EXECUTABLE and WORK_DIR are required")
endif()

file(MAKE_DIRECTORY "${WORK_DIR}")

file(WRITE "${WORK_DIR}/captvalues.lua"
[==[
local bad, checked = 0, 0
local function tos(v) local ok,s = pcall(tostring,v) return ok and s or "<raised>" end
local function want(obj, cls, name, ty, text)
  checked = checked + 1
  local ok, v = pcall(function() return obj[name] end)
  if not ok or typeof(v) ~= ty or tos(v) ~= text then
    bad = bad + 1
    print(string.format("CD| WRONG %-26s %-24s got %s [%s] want %s [%s]",
      cls, name, ok and typeof(v) or "RAISED", tos(v), ty, text))
  end
end
do local ok, o = pcall(function() return Instance.new("Accessory") end)
   if ok and o then
     want(o, "Accessory", "AccessoryType", "EnumItem", "Enum.AccessoryType.Unknown")
     want(o, "Accessory", "AttachmentForward", "Vector3", "-0, -0, -1")
     want(o, "Accessory", "AttachmentPoint", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Accessory", "AttachmentPos", "Vector3", "0, 0, 0")
     want(o, "Accessory", "AttachmentRight", "Vector3", "1, 0, 0")
     want(o, "Accessory", "AttachmentUp", "Vector3", "0, 1, 0")
   else print("CD| UNREACHABLE Accessory") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AccessoryDescription") end)
   if ok and o then
     want(o, "AccessoryDescription", "AccessoryType", "EnumItem", "Enum.AccessoryType.Unknown")
     want(o, "AccessoryDescription", "AssetId", "number", "0")
     want(o, "AccessoryDescription", "Instance", "nil", "nil")
     want(o, "AccessoryDescription", "IsLayered", "boolean", "false")
     want(o, "AccessoryDescription", "Order", "number", "0")
     want(o, "AccessoryDescription", "Position", "Vector3", "0, 0, 0")
     want(o, "AccessoryDescription", "Puffiness", "number", "1")
     want(o, "AccessoryDescription", "Rotation", "Vector3", "0, 0, 0")
     want(o, "AccessoryDescription", "Scale", "Vector3", "1, 1, 1")
   else print("CD| UNREACHABLE AccessoryDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Accoutrement") end)
   if ok and o then
     want(o, "Accoutrement", "AttachmentForward", "Vector3", "-0, -0, -1")
     want(o, "Accoutrement", "AttachmentPoint", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Accoutrement", "AttachmentPos", "Vector3", "0, 0, 0")
     want(o, "Accoutrement", "AttachmentRight", "Vector3", "1, 0, 0")
     want(o, "Accoutrement", "AttachmentUp", "Vector3", "0, 1, 0")
   else print("CD| UNREACHABLE Accoutrement") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AdGui") end)
   if ok and o then
     want(o, "AdGui", "AbsolutePosition", "Vector2", "0, 0")
     want(o, "AdGui", "Active", "boolean", "true")
     want(o, "AdGui", "AdShape", "EnumItem", "Enum.AdShape.HorizontalRectangle")
     want(o, "AdGui", "Adornee", "nil", "nil")
     want(o, "AdGui", "AutoLocalize", "boolean", "true")
     want(o, "AdGui", "EnableVideoAds", "boolean", "true")
     want(o, "AdGui", "Face", "EnumItem", "Enum.NormalId.Front")
     want(o, "AdGui", "FallbackImage", "string", "")
     want(o, "AdGui", "FallbackImageContent", "Content", "Content{SourceType=None}")
     want(o, "AdGui", "Localize", "boolean", "true")
     want(o, "AdGui", "RootLocalizationTable", "nil", "nil")
     want(o, "AdGui", "SelectionBehaviorDown", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "AdGui", "SelectionBehaviorLeft", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "AdGui", "SelectionBehaviorRight", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "AdGui", "SelectionBehaviorUp", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "AdGui", "SelectionGroup", "boolean", "false")
     want(o, "AdGui", "Status", "EnumItem", "Enum.AdUnitStatus.Inactive")
     want(o, "AdGui", "ZIndexBehavior", "EnumItem", "Enum.ZIndexBehavior.Global")
   else print("CD| UNREACHABLE AdGui") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AdPortal") end)
   if ok and o then
     want(o, "AdPortal", "Status", "EnumItem", "Enum.AdUnitStatus.Inactive")
   else print("CD| UNREACHABLE AdPortal") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AirController") end)
   if ok and o then
     want(o, "AirController", "Active", "boolean", "false")
     want(o, "AirController", "BalanceMaxTorque", "number", "10000")
     want(o, "AirController", "BalanceRigidityEnabled", "boolean", "false")
     want(o, "AirController", "BalanceSpeed", "number", "100")
     want(o, "AirController", "LinearImpulse", "Vector3", "0, 0, 0")
     want(o, "AirController", "MaintainAngularMomentum", "boolean", "true")
     want(o, "AirController", "MaintainLinearMomentum", "boolean", "true")
     want(o, "AirController", "MoveMaxForce", "number", "1000")
     want(o, "AirController", "MoveSpeedFactor", "number", "1")
     want(o, "AirController", "TurnMaxTorque", "number", "10000")
     want(o, "AirController", "TurnSpeedFactor", "number", "1")
   else print("CD| UNREACHABLE AirController") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AngularVelocity") end)
   if ok and o then
     want(o, "AngularVelocity", "Active", "boolean", "false")
     want(o, "AngularVelocity", "AngularVelocity", "Vector3", "0, 0, 0")
     want(o, "AngularVelocity", "Attachment0", "nil", "nil")
     want(o, "AngularVelocity", "Attachment1", "nil", "nil")
     want(o, "AngularVelocity", "Color", "BrickColor", "Bright blue")
     want(o, "AngularVelocity", "Enabled", "boolean", "true")
     want(o, "AngularVelocity", "MaxTorque", "number", "0")
     want(o, "AngularVelocity", "ReactionTorqueEnabled", "boolean", "false")
     want(o, "AngularVelocity", "RelativeTo", "EnumItem", "Enum.ActuatorRelativeTo.World")
     want(o, "AngularVelocity", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE AngularVelocity") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AnimationConstraint") end)
   if ok and o then
     want(o, "AnimationConstraint", "Active", "boolean", "false")
     want(o, "AnimationConstraint", "AngularDamping", "number", "1")
     want(o, "AnimationConstraint", "AngularStrength", "number", "1")
     want(o, "AnimationConstraint", "Attachment0", "nil", "nil")
     want(o, "AnimationConstraint", "Attachment1", "nil", "nil")
     want(o, "AnimationConstraint", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "AnimationConstraint", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "AnimationConstraint", "Color", "BrickColor", "Bright blue")
     want(o, "AnimationConstraint", "Enabled", "boolean", "true")
     want(o, "AnimationConstraint", "IsKinematic", "boolean", "false")
     want(o, "AnimationConstraint", "LinearDamping", "number", "1")
     want(o, "AnimationConstraint", "LinearStrength", "number", "1")
     want(o, "AnimationConstraint", "MaxForce", "number", "10000")
     want(o, "AnimationConstraint", "MaxTorque", "number", "10000")
     want(o, "AnimationConstraint", "Part0", "nil", "nil")
     want(o, "AnimationConstraint", "Part1", "nil", "nil")
     want(o, "AnimationConstraint", "Transform", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "AnimationConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE AnimationConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AnimationGraphDefinition") end)
   if ok and o then
     want(o, "AnimationGraphDefinition", "Length", "number", "0")
     want(o, "AnimationGraphDefinition", "Loop", "boolean", "true")
     want(o, "AnimationGraphDefinition", "Priority", "EnumItem", "Enum.AnimationPriority.Action")
   else print("CD| UNREACHABLE AnimationGraphDefinition") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AnimationNodeDefinition") end)
   if ok and o then
     want(o, "AnimationNodeDefinition", "NodeType", "EnumItem", "Enum.AnimationNodeType.InvalidNode")
   else print("CD| UNREACHABLE AnimationNodeDefinition") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ArcHandles") end)
   if ok and o then
     want(o, "ArcHandles", "Adornee", "nil", "nil")
     want(o, "ArcHandles", "Axes", "Axes", "X, Y, Z")
     want(o, "ArcHandles", "Color", "BrickColor", "Bright blue")
     want(o, "ArcHandles", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "ArcHandles", "Transparency", "number", "0")
     want(o, "ArcHandles", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE ArcHandles") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Atmosphere") end)
   if ok and o then
     want(o, "Atmosphere", "Color", "Color3", "0.7843, 0.6667, 0.4235")
     want(o, "Atmosphere", "Decay", "Color3", "0.3608, 0.2353, 0.0549")
     want(o, "Atmosphere", "Density", "number", "0.39500001072883606")
     want(o, "Atmosphere", "Glare", "number", "0")
     want(o, "Atmosphere", "Haze", "number", "0")
     want(o, "Atmosphere", "Offset", "number", "0")
   else print("CD| UNREACHABLE Atmosphere") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AtmosphereSensor") end)
   if ok and o then
     want(o, "AtmosphereSensor", "AirDensity", "number", "0")
     want(o, "AtmosphereSensor", "RelativeWindVelocity", "Vector3", "0, 0, 0")
     want(o, "AtmosphereSensor", "UpdateType", "EnumItem", "Enum.SensorUpdateType.OnRead")
   else print("CD| UNREACHABLE AtmosphereSensor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioAnalyzer") end)
   if ok and o then
     want(o, "AudioAnalyzer", "PeakLevel", "number", "0")
     want(o, "AudioAnalyzer", "RmsLevel", "number", "0")
     want(o, "AudioAnalyzer", "SpectrumEnabled", "boolean", "true")
     want(o, "AudioAnalyzer", "WindowSize", "EnumItem", "Enum.AudioWindowSize.Medium")
   else print("CD| UNREACHABLE AudioAnalyzer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioChannelMixer") end)
   if ok and o then
     want(o, "AudioChannelMixer", "Layout", "EnumItem", "Enum.AudioChannelLayout.Stereo")
   else print("CD| UNREACHABLE AudioChannelMixer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioChannelSplitter") end)
   if ok and o then
     want(o, "AudioChannelSplitter", "Layout", "EnumItem", "Enum.AudioChannelLayout.Stereo")
   else print("CD| UNREACHABLE AudioChannelSplitter") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioChorus") end)
   if ok and o then
     want(o, "AudioChorus", "Bypass", "boolean", "false")
     want(o, "AudioChorus", "Depth", "number", "0.44999998807907104")
     want(o, "AudioChorus", "Mix", "number", "0.8500000238418579")
     want(o, "AudioChorus", "Rate", "number", "5")
   else print("CD| UNREACHABLE AudioChorus") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioCompressor") end)
   if ok and o then
     want(o, "AudioCompressor", "Attack", "number", "0.10000000149011612")
     want(o, "AudioCompressor", "Bypass", "boolean", "false")
     want(o, "AudioCompressor", "MakeupGain", "number", "0")
     want(o, "AudioCompressor", "Ratio", "number", "40")
     want(o, "AudioCompressor", "Release", "number", "0.10000000149011612")
     want(o, "AudioCompressor", "Threshold", "number", "-40")
   else print("CD| UNREACHABLE AudioCompressor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioDeviceInput") end)
   if ok and o then
     want(o, "AudioDeviceInput", "AccessType", "EnumItem", "Enum.AccessModifierType.Deny")
     want(o, "AudioDeviceInput", "Muted", "boolean", "false")
     want(o, "AudioDeviceInput", "Player", "nil", "nil")
     want(o, "AudioDeviceInput", "Volume", "number", "1")
   else print("CD| UNREACHABLE AudioDeviceInput") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioDeviceOutput") end)
   if ok and o then
     want(o, "AudioDeviceOutput", "Player", "nil", "nil")
   else print("CD| UNREACHABLE AudioDeviceOutput") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioDistortion") end)
   if ok and o then
     want(o, "AudioDistortion", "Bypass", "boolean", "false")
     want(o, "AudioDistortion", "Level", "number", "0.5")
   else print("CD| UNREACHABLE AudioDistortion") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioEcho") end)
   if ok and o then
     want(o, "AudioEcho", "Bypass", "boolean", "false")
     want(o, "AudioEcho", "DelayTime", "number", "1")
     want(o, "AudioEcho", "DryLevel", "number", "0")
     want(o, "AudioEcho", "Feedback", "number", "0.5")
     want(o, "AudioEcho", "RampTime", "number", "0")
     want(o, "AudioEcho", "WetLevel", "number", "0")
   else print("CD| UNREACHABLE AudioEcho") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioEmitter") end)
   if ok and o then
     want(o, "AudioEmitter", "AcousticSimulationEnabled", "boolean", "true")
     want(o, "AudioEmitter", "AudioInteractionGroup", "string", "")
     want(o, "AudioEmitter", "DiffractionEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioEmitter", "DistanceAttenuationBounds", "NumberRange", "4 10000 ")
     want(o, "AudioEmitter", "DistanceAttenuationMode", "EnumItem", "Enum.DistanceAttenuationMode.Custom")
     want(o, "AudioEmitter", "OcclusionEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioEmitter", "PositionInstance", "nil", "nil")
     want(o, "AudioEmitter", "PositionType", "EnumItem", "Enum.EmitterPositionType.Parent")
     want(o, "AudioEmitter", "ReverbEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioEmitter", "SimulationFidelity", "EnumItem", "Enum.AudioSimulationFidelity.Automatic")
   else print("CD| UNREACHABLE AudioEmitter") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioEqualizer") end)
   if ok and o then
     want(o, "AudioEqualizer", "Bypass", "boolean", "false")
     want(o, "AudioEqualizer", "HighGain", "number", "0")
     want(o, "AudioEqualizer", "LowGain", "number", "0")
     want(o, "AudioEqualizer", "MidGain", "number", "0")
     want(o, "AudioEqualizer", "MidRange", "NumberRange", "400 4000 ")
   else print("CD| UNREACHABLE AudioEqualizer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioFader") end)
   if ok and o then
     want(o, "AudioFader", "Bypass", "boolean", "false")
     want(o, "AudioFader", "Volume", "number", "1")
   else print("CD| UNREACHABLE AudioFader") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioFilter") end)
   if ok and o then
     want(o, "AudioFilter", "Bypass", "boolean", "false")
     want(o, "AudioFilter", "FilterType", "EnumItem", "Enum.AudioFilterType.Peak")
     want(o, "AudioFilter", "Frequency", "number", "2000")
     want(o, "AudioFilter", "Gain", "number", "0")
     want(o, "AudioFilter", "Q", "number", "0.7070000171661377")
   else print("CD| UNREACHABLE AudioFilter") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioFlanger") end)
   if ok and o then
     want(o, "AudioFlanger", "Bypass", "boolean", "false")
     want(o, "AudioFlanger", "Depth", "number", "0.44999998807907104")
     want(o, "AudioFlanger", "Mix", "number", "0.8500000238418579")
     want(o, "AudioFlanger", "Rate", "number", "5")
   else print("CD| UNREACHABLE AudioFlanger") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioGate") end)
   if ok and o then
     want(o, "AudioGate", "Attack", "number", "0.009999999776482582")
     want(o, "AudioGate", "Bypass", "boolean", "false")
     want(o, "AudioGate", "Release", "number", "0.10000000149011612")
     want(o, "AudioGate", "Threshold", "NumberRange", "-36 -24 ")
   else print("CD| UNREACHABLE AudioGate") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioLimiter") end)
   if ok and o then
     want(o, "AudioLimiter", "Bypass", "boolean", "false")
     want(o, "AudioLimiter", "MaxLevel", "number", "0")
     want(o, "AudioLimiter", "Release", "number", "0.009999999776482582")
   else print("CD| UNREACHABLE AudioLimiter") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioListener") end)
   if ok and o then
     want(o, "AudioListener", "AcousticSimulationEnabled", "boolean", "true")
     want(o, "AudioListener", "AudioInteractionGroup", "string", "")
     want(o, "AudioListener", "DiffractionEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioListener", "OcclusionEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioListener", "PositionInstance", "nil", "nil")
     want(o, "AudioListener", "PositionType", "EnumItem", "Enum.ListenerPositionType.Parent")
     want(o, "AudioListener", "ReverbEnabled", "EnumItem", "Enum.SimulationMode.Default")
     want(o, "AudioListener", "SimulationFidelity", "EnumItem", "Enum.AudioSimulationFidelity.Automatic")
   else print("CD| UNREACHABLE AudioListener") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioPitchShifter") end)
   if ok and o then
     want(o, "AudioPitchShifter", "Bypass", "boolean", "false")
     want(o, "AudioPitchShifter", "Pitch", "number", "1.25")
     want(o, "AudioPitchShifter", "WindowSize", "EnumItem", "Enum.AudioWindowSize.Medium")
   else print("CD| UNREACHABLE AudioPitchShifter") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioPlayer") end)
   if ok and o then
     want(o, "AudioPlayer", "Asset", "string", "")
     want(o, "AudioPlayer", "AssetId", "string", "")
     want(o, "AudioPlayer", "AudioContent", "Content", "Content{SourceType=None}")
     want(o, "AudioPlayer", "AutoLoad", "boolean", "true")
     want(o, "AudioPlayer", "AutoPlay", "boolean", "false")
     want(o, "AudioPlayer", "IsReady", "boolean", "false")
     want(o, "AudioPlayer", "LoopRegion", "NumberRange", "0 60000 ")
     want(o, "AudioPlayer", "Looping", "boolean", "false")
     want(o, "AudioPlayer", "PlaybackRegion", "NumberRange", "0 60000 ")
     want(o, "AudioPlayer", "PlaybackSpeed", "number", "1")
     want(o, "AudioPlayer", "TimeLength", "number", "0")
     want(o, "AudioPlayer", "TimePosition", "number", "0")
     want(o, "AudioPlayer", "Volume", "number", "1")
   else print("CD| UNREACHABLE AudioPlayer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioRecorder") end)
   if ok and o then
     want(o, "AudioRecorder", "TimeLength", "number", "0")
   else print("CD| UNREACHABLE AudioRecorder") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioReverb") end)
   if ok and o then
     want(o, "AudioReverb", "Bypass", "boolean", "false")
     want(o, "AudioReverb", "DecayRatio", "number", "0.5")
     want(o, "AudioReverb", "DecayTime", "number", "1.5")
     want(o, "AudioReverb", "Density", "number", "1")
     want(o, "AudioReverb", "Diffusion", "number", "1")
     want(o, "AudioReverb", "DryLevel", "number", "0")
     want(o, "AudioReverb", "EarlyDelayTime", "number", "0.019999999552965164")
     want(o, "AudioReverb", "HighCutFrequency", "number", "20000")
     want(o, "AudioReverb", "LateDelayTime", "number", "0.03999999910593033")
     want(o, "AudioReverb", "LowShelfFrequency", "number", "250")
     want(o, "AudioReverb", "LowShelfGain", "number", "0")
     want(o, "AudioReverb", "ReferenceFrequency", "number", "5000")
     want(o, "AudioReverb", "WetLevel", "number", "-6")
   else print("CD| UNREACHABLE AudioReverb") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioSearchParams") end)
   if ok and o then
     want(o, "AudioSearchParams", "Album", "string", "")
     want(o, "AudioSearchParams", "Artist", "string", "")
     want(o, "AudioSearchParams", "AudioSubType", "EnumItem", "Enum.AudioSubType.Music")
     want(o, "AudioSearchParams", "AudioSubtype", "EnumItem", "Enum.AudioSubType.Music")
     want(o, "AudioSearchParams", "MaxDuration", "number", "2147483647")
     want(o, "AudioSearchParams", "MinDuration", "number", "0")
     want(o, "AudioSearchParams", "SearchKeyword", "string", "")
     want(o, "AudioSearchParams", "Tag", "string", "")
     want(o, "AudioSearchParams", "Title", "string", "")
   else print("CD| UNREACHABLE AudioSearchParams") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioSpeechToText") end)
   if ok and o then
     want(o, "AudioSpeechToText", "Enabled", "boolean", "false")
     want(o, "AudioSpeechToText", "Text", "string", "")
     want(o, "AudioSpeechToText", "VoiceDetected", "boolean", "false")
   else print("CD| UNREACHABLE AudioSpeechToText") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioTextToSpeech") end)
   if ok and o then
     want(o, "AudioTextToSpeech", "IsLoaded", "boolean", "false")
     want(o, "AudioTextToSpeech", "Looping", "boolean", "false")
     want(o, "AudioTextToSpeech", "Pitch", "number", "0")
     want(o, "AudioTextToSpeech", "PlaybackSpeed", "number", "1")
     want(o, "AudioTextToSpeech", "Speed", "number", "1")
     want(o, "AudioTextToSpeech", "Text", "string", "")
     want(o, "AudioTextToSpeech", "TimeLength", "number", "0")
     want(o, "AudioTextToSpeech", "TimePosition", "number", "0")
     want(o, "AudioTextToSpeech", "VoiceId", "string", "")
     want(o, "AudioTextToSpeech", "Volume", "number", "1")
   else print("CD| UNREACHABLE AudioTextToSpeech") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioTremolo") end)
   if ok and o then
     want(o, "AudioTremolo", "Bypass", "boolean", "false")
     want(o, "AudioTremolo", "Depth", "number", "1")
     want(o, "AudioTremolo", "Duty", "number", "0.5")
     want(o, "AudioTremolo", "Frequency", "number", "5")
     want(o, "AudioTremolo", "Shape", "number", "0")
     want(o, "AudioTremolo", "Skew", "number", "0")
     want(o, "AudioTremolo", "Square", "number", "0")
   else print("CD| UNREACHABLE AudioTremolo") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("AudioWindSynthesizer") end)
   if ok and o then
     want(o, "AudioWindSynthesizer", "Enabled", "boolean", "true")
     want(o, "AudioWindSynthesizer", "PositionInstance", "nil", "nil")
     want(o, "AudioWindSynthesizer", "PositionType", "EnumItem", "Enum.AudioPositionType.Parent")
     want(o, "AudioWindSynthesizer", "Profile", "EnumItem", "Enum.WindSoundProfile.Turbulence")
     want(o, "AudioWindSynthesizer", "Volume", "number", "1")
   else print("CD| UNREACHABLE AudioWindSynthesizer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BloomEffect") end)
   if ok and o then
     want(o, "BloomEffect", "Enabled", "boolean", "true")
     want(o, "BloomEffect", "Intensity", "number", "0.4000000059604645")
     want(o, "BloomEffect", "Size", "number", "24")
     want(o, "BloomEffect", "Threshold", "number", "0.949999988079071")
   else print("CD| UNREACHABLE BloomEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BlurEffect") end)
   if ok and o then
     want(o, "BlurEffect", "Enabled", "boolean", "true")
     want(o, "BlurEffect", "Size", "number", "24")
   else print("CD| UNREACHABLE BlurEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyAngularVelocity") end)
   if ok and o then
     want(o, "BodyAngularVelocity", "AngularVelocity", "Vector3", "0, 2, 0")
     want(o, "BodyAngularVelocity", "MaxTorque", "Vector3", "4000, 4000, 4000")
     want(o, "BodyAngularVelocity", "P", "number", "1250")
     want(o, "BodyAngularVelocity", "angularvelocity", "Vector3", "0, 2, 0")
     want(o, "BodyAngularVelocity", "maxTorque", "Vector3", "4000, 4000, 4000")
   else print("CD| UNREACHABLE BodyAngularVelocity") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyColors") end)
   if ok and o then
     want(o, "BodyColors", "HeadColor", "BrickColor", "Cool yellow")
     want(o, "BodyColors", "HeadColor3", "Color3", "0.992157, 0.917647, 0.552941")
     want(o, "BodyColors", "LeftArmColor", "BrickColor", "Cool yellow")
     want(o, "BodyColors", "LeftArmColor3", "Color3", "0.992157, 0.917647, 0.552941")
     want(o, "BodyColors", "LeftLegColor", "BrickColor", "Bright blue")
     want(o, "BodyColors", "LeftLegColor3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "BodyColors", "RightArmColor", "BrickColor", "Cool yellow")
     want(o, "BodyColors", "RightArmColor3", "Color3", "0.992157, 0.917647, 0.552941")
     want(o, "BodyColors", "RightLegColor", "BrickColor", "Bright blue")
     want(o, "BodyColors", "RightLegColor3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "BodyColors", "TorsoColor", "BrickColor", "Dark green")
     want(o, "BodyColors", "TorsoColor3", "Color3", "0.156863, 0.498039, 0.278431")
   else print("CD| UNREACHABLE BodyColors") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyForce") end)
   if ok and o then
     want(o, "BodyForce", "Force", "Vector3", "0, 1, 0")
     want(o, "BodyForce", "force", "Vector3", "0, 1, 0")
   else print("CD| UNREACHABLE BodyForce") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyGyro") end)
   if ok and o then
     want(o, "BodyGyro", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "BodyGyro", "D", "number", "500")
     want(o, "BodyGyro", "MaxTorque", "Vector3", "400000, 0, 400000")
     want(o, "BodyGyro", "P", "number", "3000")
     want(o, "BodyGyro", "cframe", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "BodyGyro", "maxTorque", "Vector3", "400000, 0, 400000")
   else print("CD| UNREACHABLE BodyGyro") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyPartDescription") end)
   if ok and o then
     want(o, "BodyPartDescription", "AssetId", "number", "0")
     want(o, "BodyPartDescription", "BodyPart", "EnumItem", "Enum.BodyPart.Head")
     want(o, "BodyPartDescription", "Color", "Color3", "0, 0, 0")
     want(o, "BodyPartDescription", "HeadShape", "string", "")
     want(o, "BodyPartDescription", "Instance", "nil", "nil")
   else print("CD| UNREACHABLE BodyPartDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyPosition") end)
   if ok and o then
     want(o, "BodyPosition", "D", "number", "1250")
     want(o, "BodyPosition", "MaxForce", "Vector3", "4000, 4000, 4000")
     want(o, "BodyPosition", "P", "number", "10000")
     want(o, "BodyPosition", "Position", "Vector3", "0, 50, 0")
     want(o, "BodyPosition", "maxForce", "Vector3", "4000, 4000, 4000")
     want(o, "BodyPosition", "position", "Vector3", "0, 50, 0")
   else print("CD| UNREACHABLE BodyPosition") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyThrust") end)
   if ok and o then
     want(o, "BodyThrust", "Force", "Vector3", "0, 1, 0")
     want(o, "BodyThrust", "Location", "Vector3", "0, 0, 0")
     want(o, "BodyThrust", "force", "Vector3", "0, 1, 0")
     want(o, "BodyThrust", "location", "Vector3", "0, 0, 0")
   else print("CD| UNREACHABLE BodyThrust") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BodyVelocity") end)
   if ok and o then
     want(o, "BodyVelocity", "MaxForce", "Vector3", "4000, 4000, 4000")
     want(o, "BodyVelocity", "P", "number", "1250")
     want(o, "BodyVelocity", "Velocity", "Vector3", "0, 2, 0")
     want(o, "BodyVelocity", "maxForce", "Vector3", "4000, 4000, 4000")
     want(o, "BodyVelocity", "velocity", "Vector3", "0, 2, 0")
   else print("CD| UNREACHABLE BodyVelocity") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BoxHandleAdornment") end)
   if ok and o then
     want(o, "BoxHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "BoxHandleAdornment", "Adornee", "nil", "nil")
     want(o, "BoxHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "BoxHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "BoxHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "BoxHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "BoxHandleAdornment", "Shading", "EnumItem", "Enum.AdornShading.Default")
     want(o, "BoxHandleAdornment", "Size", "Vector3", "1, 1, 1")
     want(o, "BoxHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "BoxHandleAdornment", "Transparency", "number", "0")
     want(o, "BoxHandleAdornment", "Visible", "boolean", "true")
     want(o, "BoxHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE BoxHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BubbleChatMessageProperties") end)
   if ok and o then
     want(o, "BubbleChatMessageProperties", "BackgroundColor3", "Color3", "0.980392, 0.980392, 0.980392")
     want(o, "BubbleChatMessageProperties", "BackgroundTransparency", "number", "0.1")
     want(o, "BubbleChatMessageProperties", "FontFace", "Font", "Font { Family = rbxasset://fonts/families/GothamSSm.json, Weight = Medium, Style = Normal }")
     want(o, "BubbleChatMessageProperties", "PrefixText", "string", "")
     want(o, "BubbleChatMessageProperties", "TailVisible", "boolean", "true")
     want(o, "BubbleChatMessageProperties", "Text", "string", "")
     want(o, "BubbleChatMessageProperties", "TextColor3", "Color3", "0.223529, 0.231373, 0.239216")
     want(o, "BubbleChatMessageProperties", "TextSize", "number", "16")
     want(o, "BubbleChatMessageProperties", "Translation", "string", "")
   else print("CD| UNREACHABLE BubbleChatMessageProperties") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("BuoyancySensor") end)
   if ok and o then
     want(o, "BuoyancySensor", "FullySubmerged", "boolean", "false")
     want(o, "BuoyancySensor", "TouchingSurface", "boolean", "false")
     want(o, "BuoyancySensor", "UpdateType", "EnumItem", "Enum.SensorUpdateType.OnRead")
   else print("CD| UNREACHABLE BuoyancySensor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CharacterMesh") end)
   if ok and o then
     want(o, "CharacterMesh", "BaseTextureContent", "Content", "Content{SourceType=None}")
     want(o, "CharacterMesh", "BaseTextureId", "number", "0")
     want(o, "CharacterMesh", "BodyPart", "EnumItem", "Enum.BodyPart.Head")
     want(o, "CharacterMesh", "MeshContent", "Content", "Content{SourceType=None}")
     want(o, "CharacterMesh", "MeshId", "number", "0")
     want(o, "CharacterMesh", "OverlayTextureContent", "Content", "Content{SourceType=None}")
     want(o, "CharacterMesh", "OverlayTextureId", "number", "0")
   else print("CD| UNREACHABLE CharacterMesh") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ChorusSoundEffect") end)
   if ok and o then
     want(o, "ChorusSoundEffect", "Depth", "number", "0.15000000596046448")
     want(o, "ChorusSoundEffect", "Enabled", "boolean", "true")
     want(o, "ChorusSoundEffect", "Mix", "number", "0.5")
     want(o, "ChorusSoundEffect", "Priority", "number", "0")
     want(o, "ChorusSoundEffect", "Rate", "number", "0.5")
   else print("CD| UNREACHABLE ChorusSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ClimbController") end)
   if ok and o then
     want(o, "ClimbController", "AccelerationTime", "number", "0")
     want(o, "ClimbController", "Active", "boolean", "false")
     want(o, "ClimbController", "BalanceMaxTorque", "number", "10000")
     want(o, "ClimbController", "BalanceRigidityEnabled", "boolean", "false")
     want(o, "ClimbController", "BalanceSpeed", "number", "100")
     want(o, "ClimbController", "MoveMaxForce", "number", "10000")
     want(o, "ClimbController", "MoveSpeedFactor", "number", "1")
   else print("CD| UNREACHABLE ClimbController") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Clouds") end)
   if ok and o then
     want(o, "Clouds", "Color", "Color3", "1, 1, 1")
     want(o, "Clouds", "Cover", "number", "0.5")
     want(o, "Clouds", "Density", "number", "0.699999988079071")
     want(o, "Clouds", "Enabled", "boolean", "true")
   else print("CD| UNREACHABLE Clouds") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ColorCorrectionEffect") end)
   if ok and o then
     want(o, "ColorCorrectionEffect", "Brightness", "number", "0")
     want(o, "ColorCorrectionEffect", "Contrast", "number", "0")
     want(o, "ColorCorrectionEffect", "Enabled", "boolean", "true")
     want(o, "ColorCorrectionEffect", "Saturation", "number", "0")
     want(o, "ColorCorrectionEffect", "TintColor", "Color3", "1, 1, 1")
   else print("CD| UNREACHABLE ColorCorrectionEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ColorGradingEffect") end)
   if ok and o then
     want(o, "ColorGradingEffect", "Enabled", "boolean", "true")
     want(o, "ColorGradingEffect", "TonemapperPreset", "EnumItem", "Enum.TonemapperPreset.Default")
   else print("CD| UNREACHABLE ColorGradingEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CompositeValueCurve") end)
   if ok and o then
     want(o, "CompositeValueCurve", "CurveType", "EnumItem", "Enum.CompositeValueCurveType.NumberRange")
   else print("CD| UNREACHABLE CompositeValueCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CompressorSoundEffect") end)
   if ok and o then
     want(o, "CompressorSoundEffect", "Attack", "number", "0.10000000149011612")
     want(o, "CompressorSoundEffect", "Enabled", "boolean", "true")
     want(o, "CompressorSoundEffect", "GainMakeup", "number", "0")
     want(o, "CompressorSoundEffect", "Priority", "number", "0")
     want(o, "CompressorSoundEffect", "Ratio", "number", "40")
     want(o, "CompressorSoundEffect", "Release", "number", "0.10000000149011612")
     want(o, "CompressorSoundEffect", "SideChain", "nil", "nil")
     want(o, "CompressorSoundEffect", "Threshold", "number", "-40")
   else print("CD| UNREACHABLE CompressorSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ConeHandleAdornment") end)
   if ok and o then
     want(o, "ConeHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "ConeHandleAdornment", "Adornee", "nil", "nil")
     want(o, "ConeHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "ConeHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ConeHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "ConeHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "ConeHandleAdornment", "Height", "number", "2")
     want(o, "ConeHandleAdornment", "Hollow", "boolean", "false")
     want(o, "ConeHandleAdornment", "Radius", "number", "0.5")
     want(o, "ConeHandleAdornment", "Shading", "EnumItem", "Enum.AdornShading.Default")
     want(o, "ConeHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "ConeHandleAdornment", "Transparency", "number", "0")
     want(o, "ConeHandleAdornment", "Visible", "boolean", "true")
     want(o, "ConeHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE ConeHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ControllerManager") end)
   if ok and o then
     want(o, "ControllerManager", "ActiveController", "nil", "nil")
     want(o, "ControllerManager", "BaseMoveSpeed", "number", "16")
     want(o, "ControllerManager", "BaseTurnSpeed", "number", "8")
     want(o, "ControllerManager", "ClimbSensor", "nil", "nil")
     want(o, "ControllerManager", "FacingDirection", "Vector3", "0, 0, 1")
     want(o, "ControllerManager", "GroundSensor", "nil", "nil")
     want(o, "ControllerManager", "MovingDirection", "Vector3", "0, 0, 0")
     want(o, "ControllerManager", "RootPart", "nil", "nil")
     want(o, "ControllerManager", "UpDirection", "Vector3", "0, 1, 0")
   else print("CD| UNREACHABLE ControllerManager") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ControllerPartSensor") end)
   if ok and o then
     want(o, "ControllerPartSensor", "HitFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ControllerPartSensor", "HitNormal", "Vector3", "0, 1, 0")
     want(o, "ControllerPartSensor", "LadderSearchHeight", "number", "6")
     want(o, "ControllerPartSensor", "LadderSearchOffset", "number", "5")
     want(o, "ControllerPartSensor", "SearchDistance", "number", "0")
     want(o, "ControllerPartSensor", "SensedMaterial", "EnumItem", "Enum.Material.Air")
     want(o, "ControllerPartSensor", "SensedPart", "nil", "nil")
     want(o, "ControllerPartSensor", "SensorMode", "EnumItem", "Enum.SensorMode.Floor")
     want(o, "ControllerPartSensor", "UpdateType", "EnumItem", "Enum.SensorUpdateType.OnRead")
   else print("CD| UNREACHABLE ControllerPartSensor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CurveAnimation") end)
   if ok and o then
     want(o, "CurveAnimation", "Length", "number", "0")
     want(o, "CurveAnimation", "Loop", "boolean", "true")
     want(o, "CurveAnimation", "Priority", "EnumItem", "Enum.AnimationPriority.Action")
   else print("CD| UNREACHABLE CurveAnimation") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CustomEventReceiver") end)
   if ok and o then
     want(o, "CustomEventReceiver", "Source", "nil", "nil")
   else print("CD| UNREACHABLE CustomEventReceiver") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CylinderHandleAdornment") end)
   if ok and o then
     want(o, "CylinderHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "CylinderHandleAdornment", "Adornee", "nil", "nil")
     want(o, "CylinderHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "CylinderHandleAdornment", "Angle", "number", "360")
     want(o, "CylinderHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "CylinderHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "CylinderHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "CylinderHandleAdornment", "Height", "number", "1")
     want(o, "CylinderHandleAdornment", "InnerRadius", "number", "0")
     want(o, "CylinderHandleAdornment", "Radius", "number", "1")
     want(o, "CylinderHandleAdornment", "Shading", "EnumItem", "Enum.AdornShading.Default")
     want(o, "CylinderHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "CylinderHandleAdornment", "Transparency", "number", "0")
     want(o, "CylinderHandleAdornment", "Visible", "boolean", "true")
     want(o, "CylinderHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE CylinderHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("CylindricalConstraint") end)
   if ok and o then
     want(o, "CylindricalConstraint", "Active", "boolean", "false")
     want(o, "CylindricalConstraint", "ActuatorType", "EnumItem", "Enum.ActuatorType.None")
     want(o, "CylindricalConstraint", "AngularActuatorType", "EnumItem", "Enum.ActuatorType.None")
     want(o, "CylindricalConstraint", "AngularLimitsEnabled", "boolean", "false")
     want(o, "CylindricalConstraint", "AngularResponsiveness", "number", "45")
     want(o, "CylindricalConstraint", "AngularRestitution", "number", "0")
     want(o, "CylindricalConstraint", "AngularSpeed", "number", "0")
     want(o, "CylindricalConstraint", "AngularVelocity", "number", "0")
     want(o, "CylindricalConstraint", "Attachment0", "nil", "nil")
     want(o, "CylindricalConstraint", "Attachment1", "nil", "nil")
     want(o, "CylindricalConstraint", "Color", "BrickColor", "New Yeller")
     want(o, "CylindricalConstraint", "CurrentAngle", "number", "0")
     want(o, "CylindricalConstraint", "CurrentPosition", "number", "0")
     want(o, "CylindricalConstraint", "Enabled", "boolean", "true")
     want(o, "CylindricalConstraint", "InclinationAngle", "number", "0")
     want(o, "CylindricalConstraint", "LimitsEnabled", "boolean", "false")
     want(o, "CylindricalConstraint", "LinearResponsiveness", "number", "45")
     want(o, "CylindricalConstraint", "LowerAngle", "number", "-45")
     want(o, "CylindricalConstraint", "LowerLimit", "number", "0")
     want(o, "CylindricalConstraint", "MotorMaxAcceleration", "number", "inf")
     want(o, "CylindricalConstraint", "MotorMaxAngularAcceleration", "number", "500000")
     want(o, "CylindricalConstraint", "MotorMaxForce", "number", "0")
     want(o, "CylindricalConstraint", "MotorMaxTorque", "number", "0")
     want(o, "CylindricalConstraint", "Restitution", "number", "0")
     want(o, "CylindricalConstraint", "RotationAxisVisible", "boolean", "false")
     want(o, "CylindricalConstraint", "ServoMaxForce", "number", "0")
     want(o, "CylindricalConstraint", "ServoMaxTorque", "number", "0")
     want(o, "CylindricalConstraint", "Size", "number", "0.15000000596046448")
     want(o, "CylindricalConstraint", "SoftlockAngularServoUponReachingTarget", "boolean", "false")
     want(o, "CylindricalConstraint", "SoftlockServoUponReachingTarget", "boolean", "false")
     want(o, "CylindricalConstraint", "Speed", "number", "0")
     want(o, "CylindricalConstraint", "TargetAngle", "number", "0")
     want(o, "CylindricalConstraint", "TargetPosition", "number", "0")
     want(o, "CylindricalConstraint", "UpperAngle", "number", "45")
     want(o, "CylindricalConstraint", "UpperLimit", "number", "5")
     want(o, "CylindricalConstraint", "Velocity", "number", "0")
     want(o, "CylindricalConstraint", "Visible", "boolean", "false")
     want(o, "CylindricalConstraint", "WorldRotationAxis", "Vector3", "1, 0, 0")
   else print("CD| UNREACHABLE CylindricalConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return game end)
   if ok and o then
     want(o, "DataModel", "GearGenreSetting", "EnumItem", "Enum.GearGenreSetting.AllGenres")
     want(o, "DataModel", "Genre", "EnumItem", "Enum.Genre.All")
     want(o, "DataModel", "MatchmakingType", "EnumItem", "Enum.MatchmakingType.Default")
     want(o, "DataModel", "RunService", "Instance", "Run Service")
     want(o, "DataModel", "VIPServerId", "string", "")
     want(o, "DataModel", "VIPServerOwnerId", "number", "0")
     want(o, "DataModel", "lighting", "Instance", "Lighting")
     want(o, "DataModel", "workspace", "Instance", "Workspace")
   else print("CD| UNREACHABLE DataModel") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DataStoreGetOptions") end)
   if ok and o then
     want(o, "DataStoreGetOptions", "UseCache", "boolean", "true")
   else print("CD| UNREACHABLE DataStoreGetOptions") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DataStoreOptions") end)
   if ok and o then
     want(o, "DataStoreOptions", "AllScopes", "boolean", "false")
   else print("CD| UNREACHABLE DataStoreOptions") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DepthOfFieldEffect") end)
   if ok and o then
     want(o, "DepthOfFieldEffect", "Enabled", "boolean", "true")
     want(o, "DepthOfFieldEffect", "FarIntensity", "number", "0.75")
     want(o, "DepthOfFieldEffect", "FocusDistance", "number", "0.05000000074505806")
     want(o, "DepthOfFieldEffect", "InFocusRadius", "number", "10")
     want(o, "DepthOfFieldEffect", "NearIntensity", "number", "0.75")
   else print("CD| UNREACHABLE DepthOfFieldEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Dialog") end)
   if ok and o then
     want(o, "Dialog", "BehaviorType", "EnumItem", "Enum.DialogBehaviorType.SinglePlayer")
     want(o, "Dialog", "ConversationDistance", "number", "25")
     want(o, "Dialog", "GoodbyeChoiceActive", "boolean", "true")
     want(o, "Dialog", "GoodbyeDialog", "string", "")
     want(o, "Dialog", "InUse", "boolean", "false")
     want(o, "Dialog", "InitialPrompt", "string", "")
     want(o, "Dialog", "Purpose", "EnumItem", "Enum.DialogPurpose.Help")
     want(o, "Dialog", "Tone", "EnumItem", "Enum.DialogTone.Neutral")
     want(o, "Dialog", "TriggerDistance", "number", "0")
     want(o, "Dialog", "TriggerOffset", "Vector3", "0, 0, 0")
   else print("CD| UNREACHABLE Dialog") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DialogChoice") end)
   if ok and o then
     want(o, "DialogChoice", "GoodbyeChoiceActive", "boolean", "true")
     want(o, "DialogChoice", "GoodbyeDialog", "string", "")
     want(o, "DialogChoice", "ResponseDialog", "string", "")
     want(o, "DialogChoice", "UserDialog", "string", "")
   else print("CD| UNREACHABLE DialogChoice") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DigitsRigDescription") end)
   if ok and o then
     want(o, "DigitsRigDescription", "Index1", "nil", "nil")
     want(o, "DigitsRigDescription", "Index1TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Index2", "nil", "nil")
     want(o, "DigitsRigDescription", "Index2TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Index3", "nil", "nil")
     want(o, "DigitsRigDescription", "Index3TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "IndexRange", "Vector3", "0, 0, 0")
     want(o, "DigitsRigDescription", "IndexSize", "number", "0")
     want(o, "DigitsRigDescription", "Middle1", "nil", "nil")
     want(o, "DigitsRigDescription", "Middle1TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Middle2", "nil", "nil")
     want(o, "DigitsRigDescription", "Middle2TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Middle3", "nil", "nil")
     want(o, "DigitsRigDescription", "Middle3TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "MiddleRange", "Vector3", "0, 0, 0")
     want(o, "DigitsRigDescription", "MiddleSize", "number", "0")
     want(o, "DigitsRigDescription", "Pinky1", "nil", "nil")
     want(o, "DigitsRigDescription", "Pinky1TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Pinky2", "nil", "nil")
     want(o, "DigitsRigDescription", "Pinky2TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Pinky3", "nil", "nil")
     want(o, "DigitsRigDescription", "Pinky3TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "PinkyRange", "Vector3", "0, 0, 0")
     want(o, "DigitsRigDescription", "PinkySize", "number", "0")
     want(o, "DigitsRigDescription", "Ring1", "nil", "nil")
     want(o, "DigitsRigDescription", "Ring1TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Ring2", "nil", "nil")
     want(o, "DigitsRigDescription", "Ring2TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Ring3", "nil", "nil")
     want(o, "DigitsRigDescription", "Ring3TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "RingRange", "Vector3", "0, 0, 0")
     want(o, "DigitsRigDescription", "RingSize", "number", "0")
     want(o, "DigitsRigDescription", "Side", "EnumItem", "Enum.DigitsRigDescriptionSide.None")
     want(o, "DigitsRigDescription", "Thumb1", "nil", "nil")
     want(o, "DigitsRigDescription", "Thumb1TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Thumb2", "nil", "nil")
     want(o, "DigitsRigDescription", "Thumb2TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "Thumb3", "nil", "nil")
     want(o, "DigitsRigDescription", "Thumb3TposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DigitsRigDescription", "ThumbRange", "Vector3", "0, 0, 0")
     want(o, "DigitsRigDescription", "ThumbSize", "number", "0")
   else print("CD| UNREACHABLE DigitsRigDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DistortionSoundEffect") end)
   if ok and o then
     want(o, "DistortionSoundEffect", "Enabled", "boolean", "true")
     want(o, "DistortionSoundEffect", "Level", "number", "0.75")
     want(o, "DistortionSoundEffect", "Priority", "number", "0")
   else print("CD| UNREACHABLE DistortionSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DoubleConstrainedValue") end)
   if ok and o then
     want(o, "DoubleConstrainedValue", "ConstrainedValue", "number", "0")
     want(o, "DoubleConstrainedValue", "MaxValue", "number", "1")
     want(o, "DoubleConstrainedValue", "MinValue", "number", "0")
     want(o, "DoubleConstrainedValue", "Value", "number", "0")
   else print("CD| UNREACHABLE DoubleConstrainedValue") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("DragDetector") end)
   if ok and o then
     want(o, "DragDetector", "ActivatedCursorIcon", "string", "")
     want(o, "DragDetector", "ActivatedCursorIconContent", "Content", "Content{SourceType=None}")
     want(o, "DragDetector", "ApplyAtCenterOfMass", "boolean", "false")
     want(o, "DragDetector", "Axis", "Vector3", "0, 1, 0")
     want(o, "DragDetector", "CursorIcon", "string", "")
     want(o, "DragDetector", "DragFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "DragDetector", "DragStyle", "EnumItem", "Enum.DragDetectorDragStyle.TranslatePlane")
     want(o, "DragDetector", "Enabled", "boolean", "true")
     want(o, "DragDetector", "GamepadModeSwitchKeyCode", "EnumItem", "Enum.KeyCode.ButtonR1")
     want(o, "DragDetector", "KeyboardModeSwitchKeyCode", "EnumItem", "Enum.KeyCode.LeftControl")
     want(o, "DragDetector", "MaxActivationDistance", "number", "32")
     want(o, "DragDetector", "MaxDragAngle", "number", "0")
     want(o, "DragDetector", "MaxDragTranslation", "Vector3", "0, 0, 0")
     want(o, "DragDetector", "MaxForce", "number", "10000000")
     want(o, "DragDetector", "MaxTorque", "number", "10000")
     want(o, "DragDetector", "MinDragAngle", "number", "0")
     want(o, "DragDetector", "MinDragTranslation", "Vector3", "0, 0, 0")
     want(o, "DragDetector", "Orientation", "Vector3", "-0, 180, 90")
     want(o, "DragDetector", "PermissionPolicy", "EnumItem", "Enum.DragDetectorPermissionPolicy.Everybody")
     want(o, "DragDetector", "ReferenceInstance", "nil", "nil")
     want(o, "DragDetector", "ResponseStyle", "EnumItem", "Enum.DragDetectorResponseStyle.Physical")
     want(o, "DragDetector", "Responsiveness", "number", "10")
     want(o, "DragDetector", "RunLocally", "boolean", "false")
     want(o, "DragDetector", "SecondaryAxis", "Vector3", "1, 0, 0")
     want(o, "DragDetector", "TrackballRadialPullFactor", "number", "1")
     want(o, "DragDetector", "TrackballRollFactor", "number", "1")
     want(o, "DragDetector", "VRSwitchKeyCode", "EnumItem", "Enum.KeyCode.ButtonL2")
     want(o, "DragDetector", "WorldAxis", "Vector3", "0, 1, 0")
     want(o, "DragDetector", "WorldSecondaryAxis", "Vector3", "1, 0, 0")
   else print("CD| UNREACHABLE DragDetector") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("EchoSoundEffect") end)
   if ok and o then
     want(o, "EchoSoundEffect", "Delay", "number", "1")
     want(o, "EchoSoundEffect", "DryLevel", "number", "0")
     want(o, "EchoSoundEffect", "Enabled", "boolean", "true")
     want(o, "EchoSoundEffect", "Feedback", "number", "0.5")
     want(o, "EchoSoundEffect", "Priority", "number", "0")
     want(o, "EchoSoundEffect", "WetLevel", "number", "0")
   else print("CD| UNREACHABLE EchoSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("EqualizerSoundEffect") end)
   if ok and o then
     want(o, "EqualizerSoundEffect", "Enabled", "boolean", "true")
     want(o, "EqualizerSoundEffect", "HighGain", "number", "0")
     want(o, "EqualizerSoundEffect", "LowGain", "number", "-20")
     want(o, "EqualizerSoundEffect", "MidGain", "number", "-10")
     want(o, "EqualizerSoundEffect", "Priority", "number", "0")
   else print("CD| UNREACHABLE EqualizerSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("EulerRotationCurve") end)
   if ok and o then
     want(o, "EulerRotationCurve", "RotationOrder", "EnumItem", "Enum.RotationOrder.XYZ")
   else print("CD| UNREACHABLE EulerRotationCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ExperienceInviteOptions") end)
   if ok and o then
     want(o, "ExperienceInviteOptions", "InviteMessageId", "string", "")
     want(o, "ExperienceInviteOptions", "InviteUser", "number", "0")
     want(o, "ExperienceInviteOptions", "LaunchData", "string", "")
     want(o, "ExperienceInviteOptions", "PromptMessage", "string", "")
   else print("CD| UNREACHABLE ExperienceInviteOptions") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Explosion") end)
   if ok and o then
     want(o, "Explosion", "BlastPressure", "number", "500000")
     want(o, "Explosion", "BlastRadius", "number", "4")
     want(o, "Explosion", "DestroyJointRadiusPercent", "number", "1")
     want(o, "Explosion", "ExplosionType", "EnumItem", "Enum.ExplosionType.Craters")
     want(o, "Explosion", "LocalTransparencyModifier", "number", "0")
     want(o, "Explosion", "Position", "Vector3", "0, 0, 0")
     want(o, "Explosion", "TimeScale", "number", "1")
     want(o, "Explosion", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE Explosion") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Fire") end)
   if ok and o then
     want(o, "Fire", "Color", "Color3", "0.92549, 0.545098, 0.27451")
     want(o, "Fire", "LocalTransparencyModifier", "number", "0")
     want(o, "Fire", "TimeScale", "number", "1")
     want(o, "Fire", "size", "number", "5")
   else print("CD| UNREACHABLE Fire") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Flag") end)
   if ok and o then
     want(o, "Flag", "CanBeDropped", "boolean", "true")
     want(o, "Flag", "Enabled", "boolean", "true")
     want(o, "Flag", "Grip", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Flag", "GripForward", "Vector3", "-0, -0, -1")
     want(o, "Flag", "GripPos", "Vector3", "0, 0, 0")
     want(o, "Flag", "GripRight", "Vector3", "1, 0, 0")
     want(o, "Flag", "GripUp", "Vector3", "0, 1, 0")
     want(o, "Flag", "ManualActivationOnly", "boolean", "false")
     want(o, "Flag", "RequiresHandle", "boolean", "true")
     want(o, "Flag", "TeamColor", "BrickColor", "Medium stone grey")
     want(o, "Flag", "TextureId", "string", "")
     want(o, "Flag", "ToolTip", "string", "")
   else print("CD| UNREACHABLE Flag") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FlagStand") end)
   if ok and o then
     want(o, "FlagStand", "FormFactor", "EnumItem", "Enum.FormFactor.Brick")
     want(o, "FlagStand", "Shape", "EnumItem", "Enum.PartType.Block")
     want(o, "FlagStand", "TeamColor", "BrickColor", "Medium stone grey")
     want(o, "FlagStand", "formFactor", "EnumItem", "Enum.FormFactor.Brick")
   else print("CD| UNREACHABLE FlagStand") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FlangeSoundEffect") end)
   if ok and o then
     want(o, "FlangeSoundEffect", "Depth", "number", "0.44999998807907104")
     want(o, "FlangeSoundEffect", "Enabled", "boolean", "true")
     want(o, "FlangeSoundEffect", "Mix", "number", "0.8500000238418579")
     want(o, "FlangeSoundEffect", "Priority", "number", "0")
     want(o, "FlangeSoundEffect", "Rate", "number", "5")
   else print("CD| UNREACHABLE FlangeSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FloatCurve") end)
   if ok and o then
     want(o, "FloatCurve", "Length", "number", "0")
   else print("CD| UNREACHABLE FloatCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FloorWire") end)
   if ok and o then
     want(o, "FloorWire", "Color", "BrickColor", "Bright blue")
     want(o, "FloorWire", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "FloorWire", "CycleOffset", "number", "0")
     want(o, "FloorWire", "From", "nil", "nil")
     want(o, "FloorWire", "StudsBetweenTextures", "number", "4")
     want(o, "FloorWire", "Texture", "string", "")
     want(o, "FloorWire", "TextureSize", "Vector2", "1, 1")
     want(o, "FloorWire", "To", "nil", "nil")
     want(o, "FloorWire", "Transparency", "number", "0")
     want(o, "FloorWire", "Velocity", "number", "2")
     want(o, "FloorWire", "Visible", "boolean", "true")
     want(o, "FloorWire", "WireRadius", "number", "0.0625")
   else print("CD| UNREACHABLE FloorWire") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FluidForceSensor") end)
   if ok and o then
     want(o, "FluidForceSensor", "CenterOfPressure", "Vector3", "0, 0, 0")
     want(o, "FluidForceSensor", "Force", "Vector3", "0, 0, 0")
     want(o, "FluidForceSensor", "Torque", "Vector3", "0, 0, 0")
     want(o, "FluidForceSensor", "UpdateType", "EnumItem", "Enum.SensorUpdateType.OnRead")
   else print("CD| UNREACHABLE FluidForceSensor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ForceField") end)
   if ok and o then
     want(o, "ForceField", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE ForceField") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("FunctionalTest") end)
   if ok and o then
     want(o, "FunctionalTest", "Description", "string", "?")
   else print("CD| UNREACHABLE FunctionalTest") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("GetTextBoundsParams") end)
   if ok and o then
     want(o, "GetTextBoundsParams", "Font", "Font", "Font { Family = rbxasset://fonts/families/SourceSansPro.json, Weight = Regular, Style = Normal }")
     want(o, "GetTextBoundsParams", "RichText", "boolean", "false")
     want(o, "GetTextBoundsParams", "Size", "number", "20")
     want(o, "GetTextBoundsParams", "Text", "string", "")
     want(o, "GetTextBoundsParams", "Width", "number", "0")
   else print("CD| UNREACHABLE GetTextBoundsParams") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Glue") end)
   if ok and o then
     want(o, "Glue", "Active", "boolean", "false")
     want(o, "Glue", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Glue", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Glue", "Enabled", "boolean", "true")
     want(o, "Glue", "F0", "Vector3", "0, 0, 0")
     want(o, "Glue", "F1", "Vector3", "0, 0, 0")
     want(o, "Glue", "F2", "Vector3", "0, 0, 0")
     want(o, "Glue", "F3", "Vector3", "0, 0, 0")
     want(o, "Glue", "Part0", "nil", "nil")
     want(o, "Glue", "Part1", "nil", "nil")
     want(o, "Glue", "part1", "nil", "nil")
   else print("CD| UNREACHABLE Glue") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("GroundController") end)
   if ok and o then
     want(o, "GroundController", "AccelerationLean", "number", "1")
     want(o, "GroundController", "AccelerationTime", "number", "0")
     want(o, "GroundController", "Active", "boolean", "false")
     want(o, "GroundController", "BalanceMaxTorque", "number", "10000")
     want(o, "GroundController", "BalanceRigidityEnabled", "boolean", "false")
     want(o, "GroundController", "BalanceSpeed", "number", "100")
     want(o, "GroundController", "DecelerationTime", "number", "0")
     want(o, "GroundController", "Friction", "number", "2")
     want(o, "GroundController", "FrictionWeight", "number", "1")
     want(o, "GroundController", "GroundOffset", "number", "1")
     want(o, "GroundController", "MoveSpeedFactor", "number", "1")
     want(o, "GroundController", "StandForce", "number", "10000")
     want(o, "GroundController", "StandSpeed", "number", "100")
     want(o, "GroundController", "TurnSpeedFactor", "number", "1")
   else print("CD| UNREACHABLE GroundController") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("GuiMain") end)
   if ok and o then
     want(o, "GuiMain", "AbsolutePosition", "Vector2", "0, 0")
     want(o, "GuiMain", "AutoLocalize", "boolean", "true")
     want(o, "GuiMain", "ClipToDeviceSafeArea", "boolean", "true")
     want(o, "GuiMain", "DisplayOrder", "number", "0")
     want(o, "GuiMain", "IgnoreGuiInset", "boolean", "false")
     want(o, "GuiMain", "Localize", "boolean", "true")
     want(o, "GuiMain", "RootLocalizationTable", "nil", "nil")
     want(o, "GuiMain", "SafeAreaCompatibility", "EnumItem", "Enum.SafeAreaCompatibility.FullscreenExtension")
     want(o, "GuiMain", "ScreenInsets", "EnumItem", "Enum.ScreenInsets.CoreUISafeInsets")
     want(o, "GuiMain", "SelectionBehaviorDown", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "GuiMain", "SelectionBehaviorLeft", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "GuiMain", "SelectionBehaviorRight", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "GuiMain", "SelectionBehaviorUp", "EnumItem", "Enum.SelectionBehavior.Escape")
     want(o, "GuiMain", "SelectionGroup", "boolean", "false")
     want(o, "GuiMain", "ZIndexBehavior", "EnumItem", "Enum.ZIndexBehavior.Global")
   else print("CD| UNREACHABLE GuiMain") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Handles") end)
   if ok and o then
     want(o, "Handles", "Adornee", "nil", "nil")
     want(o, "Handles", "Color", "BrickColor", "Bright blue")
     want(o, "Handles", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "Handles", "Faces", "Faces", "Right, Top, Back, Left, Bottom, Front")
     want(o, "Handles", "Style", "EnumItem", "Enum.HandlesStyle.Resize")
     want(o, "Handles", "Transparency", "number", "0")
     want(o, "Handles", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE Handles") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("HapticEffect") end)
   if ok and o then
     want(o, "HapticEffect", "Looped", "boolean", "false")
     want(o, "HapticEffect", "Position", "Vector3", "0, 0, 0")
     want(o, "HapticEffect", "Radius", "number", "3")
     want(o, "HapticEffect", "Type", "EnumItem", "Enum.HapticEffectType.UIClick")
   else print("CD| UNREACHABLE HapticEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Hat") end)
   if ok and o then
     want(o, "Hat", "AttachmentForward", "Vector3", "-0, -0, -1")
     want(o, "Hat", "AttachmentPoint", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Hat", "AttachmentPos", "Vector3", "0, 0, 0")
     want(o, "Hat", "AttachmentRight", "Vector3", "1, 0, 0")
     want(o, "Hat", "AttachmentUp", "Vector3", "0, 1, 0")
   else print("CD| UNREACHABLE Hat") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Hint") end)
   if ok and o then
     want(o, "Hint", "Text", "string", "")
   else print("CD| UNREACHABLE Hint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Hole") end)
   if ok and o then
     want(o, "Hole", "FaceId", "EnumItem", "Enum.NormalId.Right")
     want(o, "Hole", "InOut", "EnumItem", "Enum.InOut.Center")
     want(o, "Hole", "LeftRight", "EnumItem", "Enum.LeftRight.Center")
     want(o, "Hole", "TopBottom", "EnumItem", "Enum.TopBottom.Center")
   else print("CD| UNREACHABLE Hole") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("HopperBin") end)
   if ok and o then
     want(o, "HopperBin", "Active", "boolean", "false")
     want(o, "HopperBin", "BinType", "EnumItem", "Enum.BinType.Script")
     want(o, "HopperBin", "TextureContent", "Content", "Content{SourceType=None}")
     want(o, "HopperBin", "TextureId", "string", "")
   else print("CD| UNREACHABLE HopperBin") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("HumanoidDescription") end)
   if ok and o then
     want(o, "HumanoidDescription", "BackAccessory", "string", "")
     want(o, "HumanoidDescription", "BodyTypeScale", "number", "0.30000001192092896")
     want(o, "HumanoidDescription", "ClimbAnimation", "number", "0")
     want(o, "HumanoidDescription", "DepthScale", "number", "1")
     want(o, "HumanoidDescription", "Face", "number", "0")
     want(o, "HumanoidDescription", "FaceAccessory", "string", "")
     want(o, "HumanoidDescription", "FallAnimation", "number", "0")
     want(o, "HumanoidDescription", "FrontAccessory", "string", "")
     want(o, "HumanoidDescription", "GraphicTShirt", "number", "0")
     want(o, "HumanoidDescription", "HairAccessory", "string", "")
     want(o, "HumanoidDescription", "HatAccessory", "string", "")
     want(o, "HumanoidDescription", "Head", "number", "0")
     want(o, "HumanoidDescription", "HeadColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "HeadScale", "number", "1")
     want(o, "HumanoidDescription", "HeightScale", "number", "1")
     want(o, "HumanoidDescription", "IdleAnimation", "number", "0")
     want(o, "HumanoidDescription", "JumpAnimation", "number", "0")
     want(o, "HumanoidDescription", "LeftArm", "number", "0")
     want(o, "HumanoidDescription", "LeftArmColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "LeftLeg", "number", "0")
     want(o, "HumanoidDescription", "LeftLegColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "MoodAnimation", "number", "0")
     want(o, "HumanoidDescription", "NeckAccessory", "string", "")
     want(o, "HumanoidDescription", "Pants", "number", "0")
     want(o, "HumanoidDescription", "ProportionScale", "number", "1")
     want(o, "HumanoidDescription", "RightArm", "number", "0")
     want(o, "HumanoidDescription", "RightArmColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "RightLeg", "number", "0")
     want(o, "HumanoidDescription", "RightLegColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "RunAnimation", "number", "0")
     want(o, "HumanoidDescription", "Shirt", "number", "0")
     want(o, "HumanoidDescription", "ShouldersAccessory", "string", "")
     want(o, "HumanoidDescription", "StaticFacialAnimation", "boolean", "false")
     want(o, "HumanoidDescription", "SwimAnimation", "number", "0")
     want(o, "HumanoidDescription", "Torso", "number", "0")
     want(o, "HumanoidDescription", "TorsoColor", "Color3", "0, 0, 0")
     want(o, "HumanoidDescription", "UseAvatarSettings", "boolean", "false")
     want(o, "HumanoidDescription", "WaistAccessory", "string", "")
     want(o, "HumanoidDescription", "WalkAnimation", "number", "0")
     want(o, "HumanoidDescription", "WidthScale", "number", "1")
   else print("CD| UNREACHABLE HumanoidDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("HumanoidRigDescription") end)
   if ok and o then
     want(o, "HumanoidRigDescription", "Chest", "nil", "nil")
     want(o, "HumanoidRigDescription", "ChestRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "ChestRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "ChestSize", "number", "0")
     want(o, "HumanoidRigDescription", "ChestTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "HeadBase", "nil", "nil")
     want(o, "HumanoidRigDescription", "HeadBaseRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "HeadBaseRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "HeadBaseSize", "number", "0")
     want(o, "HumanoidRigDescription", "HeadBaseTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftAnkle", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftAnkleRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftAnkleRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftAnkleSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftAnkleTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftClavicle", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftClavicleRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftClavicleRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftClavicleSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftClavicleTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftElbow", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftElbowRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftElbowRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftElbowSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftElbowTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftHip", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftHipRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftHipRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftHipSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftHipTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftKnee", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftKneeRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftKneeRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftKneeSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftKneeTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftShoulder", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftShoulderRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftShoulderRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftShoulderSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftShoulderTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftToeBase", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftToeBaseRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftToeBaseRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftToeBaseSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftToeBaseTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "LeftWrist", "nil", "nil")
     want(o, "HumanoidRigDescription", "LeftWristRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftWristRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "LeftWristSize", "number", "0")
     want(o, "HumanoidRigDescription", "LeftWristTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "Neck", "nil", "nil")
     want(o, "HumanoidRigDescription", "NeckRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "NeckRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "NeckSize", "number", "0")
     want(o, "HumanoidRigDescription", "NeckTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightAnkle", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightAnkleRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightAnkleRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightAnkleSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightAnkleTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightClavicle", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightClavicleRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightClavicleRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightClavicleSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightClavicleTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightElbow", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightElbowRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightElbowRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightElbowSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightElbowTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightHip", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightHipRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightHipRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightHipSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightHipTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightKnee", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightKneeRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightKneeRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightKneeSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightKneeTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightShoulder", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightShoulderRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightShoulderRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightShoulderSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightShoulderTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightToeBase", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightToeBaseRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightToeBaseRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightToeBaseSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightToeBaseTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "RightWrist", "nil", "nil")
     want(o, "HumanoidRigDescription", "RightWristRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightWristRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RightWristSize", "number", "0")
     want(o, "HumanoidRigDescription", "RightWristTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "Root", "nil", "nil")
     want(o, "HumanoidRigDescription", "RootRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RootRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "RootSize", "number", "0")
     want(o, "HumanoidRigDescription", "RootTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "Spine", "nil", "nil")
     want(o, "HumanoidRigDescription", "SpineRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "SpineRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "SpineSize", "number", "0")
     want(o, "HumanoidRigDescription", "SpineTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "HumanoidRigDescription", "Waist", "nil", "nil")
     want(o, "HumanoidRigDescription", "WaistRangeMax", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "WaistRangeMin", "Vector3", "0, 0, 0")
     want(o, "HumanoidRigDescription", "WaistSize", "number", "0")
     want(o, "HumanoidRigDescription", "WaistTposeAdjustment", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
   else print("CD| UNREACHABLE HumanoidRigDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("IKControl") end)
   if ok and o then
     want(o, "IKControl", "ChainRoot", "nil", "nil")
     want(o, "IKControl", "Enabled", "boolean", "true")
     want(o, "IKControl", "EndEffector", "nil", "nil")
     want(o, "IKControl", "EndEffectorOffset", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "IKControl", "Offset", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "IKControl", "Pole", "nil", "nil")
     want(o, "IKControl", "Priority", "number", "0")
     want(o, "IKControl", "SmoothTime", "number", "0.05000000074505806")
     want(o, "IKControl", "Target", "nil", "nil")
     want(o, "IKControl", "Type", "EnumItem", "Enum.IKControlType.Transform")
     want(o, "IKControl", "Weight", "number", "1")
   else print("CD| UNREACHABLE IKControl") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ImageHandleAdornment") end)
   if ok and o then
     want(o, "ImageHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "ImageHandleAdornment", "Adornee", "nil", "nil")
     want(o, "ImageHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "ImageHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ImageHandleAdornment", "Color", "BrickColor", "White")
     want(o, "ImageHandleAdornment", "Color3", "Color3", "0.94902, 0.952941, 0.952941")
     want(o, "ImageHandleAdornment", "Image", "string", "rbxasset://textures/SurfacesDefault.png")
     want(o, "ImageHandleAdornment", "ImageContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/SurfacesDefault.png}")
     want(o, "ImageHandleAdornment", "Size", "Vector2", "1, 1")
     want(o, "ImageHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "ImageHandleAdornment", "Transparency", "number", "0")
     want(o, "ImageHandleAdornment", "Visible", "boolean", "true")
     want(o, "ImageHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE ImageHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("InputAction") end)
   if ok and o then
     want(o, "InputAction", "Enabled", "boolean", "true")
     want(o, "InputAction", "PreferredBinding", "nil", "nil")
     want(o, "InputAction", "Type", "EnumItem", "Enum.InputActionType.Bool")
   else print("CD| UNREACHABLE InputAction") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("InputActionLabel") end)
   if ok and o then
     want(o, "InputActionLabel", "FontFace", "Font", "Font { Family = rbxasset://fonts/families/LegacyArial.json, Weight = Regular, Style = Normal }")
     want(o, "InputActionLabel", "ImageColor3", "Color3", "1, 1, 1")
     want(o, "InputActionLabel", "ImageTransparency", "number", "0")
     want(o, "InputActionLabel", "InputAction", "nil", "nil")
     want(o, "InputActionLabel", "ResolvedImageContent", "Content", "Content{SourceType=None}")
     want(o, "InputActionLabel", "ResolvedText", "string", "")
     want(o, "InputActionLabel", "TextColor3", "Color3", "0.105882, 0.164706, 0.207843")
     want(o, "InputActionLabel", "TextSize", "number", "8")
     want(o, "InputActionLabel", "TextTransparency", "number", "0")
     want(o, "InputActionLabel", "TextWrapped", "boolean", "false")
     want(o, "InputActionLabel", "TextXAlignment", "EnumItem", "Enum.TextXAlignment.Center")
     want(o, "InputActionLabel", "TextYAlignment", "EnumItem", "Enum.TextYAlignment.Center")
   else print("CD| UNREACHABLE InputActionLabel") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("InputBinding") end)
   if ok and o then
     want(o, "InputBinding", "Backward", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "ClampMagnitudeToOne", "boolean", "true")
     want(o, "InputBinding", "DisplayImage", "Content", "Content{SourceType=None}")
     want(o, "InputBinding", "DisplayName", "string", "")
     want(o, "InputBinding", "Down", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "Forward", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "KeyCode", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "Left", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "PointerIndex", "number", "0")
     want(o, "InputBinding", "PressedThreshold", "number", "0.5")
     want(o, "InputBinding", "PrimaryModifier", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "ReleasedThreshold", "number", "0.20000000298023224")
     want(o, "InputBinding", "ResponseCurve", "number", "1")
     want(o, "InputBinding", "Right", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "Scale", "number", "1")
     want(o, "InputBinding", "SecondaryModifier", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "Type", "EnumItem", "Enum.InputBindingType.Automatic")
     want(o, "InputBinding", "UIButton", "nil", "nil")
     want(o, "InputBinding", "UIModifier", "nil", "nil")
     want(o, "InputBinding", "Up", "EnumItem", "Enum.KeyCode.None")
     want(o, "InputBinding", "Vector2Scale", "Vector2", "1, 1")
     want(o, "InputBinding", "Vector3Scale", "Vector3", "1, 1, 1")
   else print("CD| UNREACHABLE InputBinding") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("InputContext") end)
   if ok and o then
     want(o, "InputContext", "Enabled", "boolean", "true")
     want(o, "InputContext", "Priority", "number", "1000")
     want(o, "InputContext", "Sink", "boolean", "false")
   else print("CD| UNREACHABLE InputContext") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("IntConstrainedValue") end)
   if ok and o then
     want(o, "IntConstrainedValue", "ConstrainedValue", "number", "0")
     want(o, "IntConstrainedValue", "MaxValue", "number", "10")
     want(o, "IntConstrainedValue", "MinValue", "number", "0")
     want(o, "IntConstrainedValue", "Value", "number", "0")
   else print("CD| UNREACHABLE IntConstrainedValue") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("IntersectOperation") end)
   if ok and o then
     want(o, "IntersectOperation", "MeshSize", "Vector3", "1, 1, 1")
     want(o, "IntersectOperation", "UsePartColor", "boolean", "false")
   else print("CD| UNREACHABLE IntersectOperation") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Keyframe") end)
   if ok and o then
     want(o, "Keyframe", "Time", "number", "0")
   else print("CD| UNREACHABLE Keyframe") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("KeyframeMarker") end)
   if ok and o then
     want(o, "KeyframeMarker", "Value", "string", "")
   else print("CD| UNREACHABLE KeyframeMarker") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("KeyframeSequence") end)
   if ok and o then
     want(o, "KeyframeSequence", "Length", "number", "0")
     want(o, "KeyframeSequence", "Loop", "boolean", "true")
     want(o, "KeyframeSequence", "Priority", "EnumItem", "Enum.AnimationPriority.Action")
   else print("CD| UNREACHABLE KeyframeSequence") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("LineForce") end)
   if ok and o then
     want(o, "LineForce", "Active", "boolean", "false")
     want(o, "LineForce", "ApplyAtCenterOfMass", "boolean", "false")
     want(o, "LineForce", "Attachment0", "nil", "nil")
     want(o, "LineForce", "Attachment1", "nil", "nil")
     want(o, "LineForce", "Color", "BrickColor", "Bright blue")
     want(o, "LineForce", "Enabled", "boolean", "true")
     want(o, "LineForce", "InverseSquareLaw", "boolean", "false")
     want(o, "LineForce", "Magnitude", "number", "1000")
     want(o, "LineForce", "MaxForce", "number", "inf")
     want(o, "LineForce", "ReactionForceEnabled", "boolean", "false")
     want(o, "LineForce", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE LineForce") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("LineHandleAdornment") end)
   if ok and o then
     want(o, "LineHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "LineHandleAdornment", "Adornee", "nil", "nil")
     want(o, "LineHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "LineHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "LineHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "LineHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "LineHandleAdornment", "Length", "number", "5")
     want(o, "LineHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "LineHandleAdornment", "Thickness", "number", "1")
     want(o, "LineHandleAdornment", "Transparency", "number", "0")
     want(o, "LineHandleAdornment", "Visible", "boolean", "true")
     want(o, "LineHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE LineHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("LinearVelocity") end)
   if ok and o then
     want(o, "LinearVelocity", "Active", "boolean", "false")
     want(o, "LinearVelocity", "Attachment0", "nil", "nil")
     want(o, "LinearVelocity", "Attachment1", "nil", "nil")
     want(o, "LinearVelocity", "Color", "BrickColor", "Black")
     want(o, "LinearVelocity", "Enabled", "boolean", "true")
     want(o, "LinearVelocity", "ForceLimitMode", "EnumItem", "Enum.ForceLimitMode.Magnitude")
     want(o, "LinearVelocity", "ForceLimitsEnabled", "boolean", "true")
     want(o, "LinearVelocity", "LineDirection", "Vector3", "1, 0, 0")
     want(o, "LinearVelocity", "LineVelocity", "number", "-0")
     want(o, "LinearVelocity", "MaxAxesForce", "Vector3", "1000, 1000, 1000")
     want(o, "LinearVelocity", "MaxForce", "number", "1000")
     want(o, "LinearVelocity", "MaxPlanarAxesForce", "Vector2", "1000, 1000")
     want(o, "LinearVelocity", "PlaneVelocity", "Vector2", "0, 0")
     want(o, "LinearVelocity", "PrimaryTangentAxis", "Vector3", "1, 0, 0")
     want(o, "LinearVelocity", "ReactionForceEnabled", "boolean", "true")
     want(o, "LinearVelocity", "RelativeTo", "EnumItem", "Enum.ActuatorRelativeTo.World")
     want(o, "LinearVelocity", "SecondaryTangentAxis", "Vector3", "0, 1, 0")
     want(o, "LinearVelocity", "VectorVelocity", "Vector3", "0, 0, 0")
     want(o, "LinearVelocity", "VelocityConstraintMode", "EnumItem", "Enum.VelocityConstraintMode.Vector")
     want(o, "LinearVelocity", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE LinearVelocity") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("LocalizationTable") end)
   if ok and o then
     want(o, "LocalizationTable", "DevelopmentLanguage", "string", "en-us")
     want(o, "LocalizationTable", "Root", "nil", "nil")
     want(o, "LocalizationTable", "SourceLocaleId", "string", "en-us")
   else print("CD| UNREACHABLE LocalizationTable") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("MakeupDescription") end)
   if ok and o then
     want(o, "MakeupDescription", "AssetId", "number", "0")
     want(o, "MakeupDescription", "Instance", "nil", "nil")
     want(o, "MakeupDescription", "MakeupType", "EnumItem", "Enum.MakeupType.Face")
     want(o, "MakeupDescription", "Order", "number", "0")
   else print("CD| UNREACHABLE MakeupDescription") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ManualGlue") end)
   if ok and o then
     want(o, "ManualGlue", "Active", "boolean", "false")
     want(o, "ManualGlue", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ManualGlue", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ManualGlue", "Enabled", "boolean", "true")
     want(o, "ManualGlue", "Part0", "nil", "nil")
     want(o, "ManualGlue", "Part1", "nil", "nil")
     want(o, "ManualGlue", "part1", "nil", "nil")
   else print("CD| UNREACHABLE ManualGlue") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ManualWeld") end)
   if ok and o then
     want(o, "ManualWeld", "Active", "boolean", "false")
     want(o, "ManualWeld", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ManualWeld", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ManualWeld", "Enabled", "boolean", "true")
     want(o, "ManualWeld", "Part0", "nil", "nil")
     want(o, "ManualWeld", "Part1", "nil", "nil")
     want(o, "ManualWeld", "part1", "nil", "nil")
   else print("CD| UNREACHABLE ManualWeld") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("MarkerCurve") end)
   if ok and o then
     want(o, "MarkerCurve", "Length", "number", "0")
   else print("CD| UNREACHABLE MarkerCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("MaterialVariant") end)
   if ok and o then
     want(o, "MaterialVariant", "AlphaMode", "EnumItem", "Enum.AlphaMode.Opaque")
     want(o, "MaterialVariant", "CustomPhysicalProperties", "nil", "nil")
     want(o, "MaterialVariant", "EmissiveStrength", "number", "1")
     want(o, "MaterialVariant", "EmissiveTint", "Color3", "1, 1, 1")
     want(o, "MaterialVariant", "MaterialPattern", "EnumItem", "Enum.MaterialPattern.Regular")
     want(o, "MaterialVariant", "StudsPerTile", "number", "10")
   else print("CD| UNREACHABLE MaterialVariant") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Message") end)
   if ok and o then
     want(o, "Message", "Text", "string", "")
   else print("CD| UNREACHABLE Message") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("MotorFeature") end)
   if ok and o then
     want(o, "MotorFeature", "FaceId", "EnumItem", "Enum.NormalId.Right")
     want(o, "MotorFeature", "InOut", "EnumItem", "Enum.InOut.Center")
     want(o, "MotorFeature", "LeftRight", "EnumItem", "Enum.LeftRight.Center")
     want(o, "MotorFeature", "TopBottom", "EnumItem", "Enum.TopBottom.Center")
   else print("CD| UNREACHABLE MotorFeature") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("NoCollisionConstraint") end)
   if ok and o then
     want(o, "NoCollisionConstraint", "Enabled", "boolean", "true")
     want(o, "NoCollisionConstraint", "Part0", "nil", "nil")
     want(o, "NoCollisionConstraint", "Part1", "nil", "nil")
   else print("CD| UNREACHABLE NoCollisionConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("NumberPose") end)
   if ok and o then
     want(o, "NumberPose", "EasingDirection", "EnumItem", "Enum.PoseEasingDirection.In")
     want(o, "NumberPose", "EasingStyle", "EnumItem", "Enum.PoseEasingStyle.Linear")
     want(o, "NumberPose", "Value", "number", "0")
     want(o, "NumberPose", "Weight", "number", "1")
   else print("CD| UNREACHABLE NumberPose") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Pants") end)
   if ok and o then
     want(o, "Pants", "Color3", "Color3", "1, 1, 1")
     want(o, "Pants", "PantsTemplate", "string", "")
     want(o, "Pants", "PantsTemplateContent", "Content", "Content{SourceType=None}")
   else print("CD| UNREACHABLE Pants") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PathfindingLink") end)
   if ok and o then
     want(o, "PathfindingLink", "Attachment0", "nil", "nil")
     want(o, "PathfindingLink", "Attachment1", "nil", "nil")
     want(o, "PathfindingLink", "IsBidirectional", "boolean", "true")
     want(o, "PathfindingLink", "Label", "string", "")
   else print("CD| UNREACHABLE PathfindingLink") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PathfindingModifier") end)
   if ok and o then
     want(o, "PathfindingModifier", "Label", "string", "")
     want(o, "PathfindingModifier", "PassThrough", "boolean", "false")
   else print("CD| UNREACHABLE PathfindingModifier") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PitchShiftSoundEffect") end)
   if ok and o then
     want(o, "PitchShiftSoundEffect", "Enabled", "boolean", "true")
     want(o, "PitchShiftSoundEffect", "Octave", "number", "1.25")
     want(o, "PitchShiftSoundEffect", "Priority", "number", "0")
   else print("CD| UNREACHABLE PitchShiftSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Plane") end)
   if ok and o then
     want(o, "Plane", "Active", "boolean", "false")
     want(o, "Plane", "Attachment0", "nil", "nil")
     want(o, "Plane", "Attachment1", "nil", "nil")
     want(o, "Plane", "Color", "BrickColor", "Medium stone grey")
     want(o, "Plane", "Enabled", "boolean", "true")
     want(o, "Plane", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE Plane") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PlaneConstraint") end)
   if ok and o then
     want(o, "PlaneConstraint", "Active", "boolean", "false")
     want(o, "PlaneConstraint", "Attachment0", "nil", "nil")
     want(o, "PlaneConstraint", "Attachment1", "nil", "nil")
     want(o, "PlaneConstraint", "Color", "BrickColor", "Medium stone grey")
     want(o, "PlaneConstraint", "Enabled", "boolean", "true")
     want(o, "PlaneConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE PlaneConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Player") end)
   if ok and o then
     want(o, "Player", "Character", "nil", "nil")
   else print("CD| UNREACHABLE Player") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PlayerControlState") end)
   if ok and o then
     want(o, "PlayerControlState", "Owner", "nil", "nil")
   else print("CD| UNREACHABLE PlayerControlState") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PluginAction") end)
   if ok and o then
     want(o, "PluginAction", "ActionId", "string", "")
     want(o, "PluginAction", "AllowBinding", "boolean", "true")
     want(o, "PluginAction", "StatusTip", "string", "")
   else print("CD| UNREACHABLE PluginAction") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Pose") end)
   if ok and o then
     want(o, "Pose", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Pose", "EasingDirection", "EnumItem", "Enum.PoseEasingDirection.In")
     want(o, "Pose", "EasingStyle", "EnumItem", "Enum.PoseEasingStyle.Linear")
     want(o, "Pose", "MaskWeight", "number", "0")
     want(o, "Pose", "Weight", "number", "1")
   else print("CD| UNREACHABLE Pose") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PrismaticConstraint") end)
   if ok and o then
     want(o, "PrismaticConstraint", "Active", "boolean", "false")
     want(o, "PrismaticConstraint", "ActuatorType", "EnumItem", "Enum.ActuatorType.None")
     want(o, "PrismaticConstraint", "Attachment0", "nil", "nil")
     want(o, "PrismaticConstraint", "Attachment1", "nil", "nil")
     want(o, "PrismaticConstraint", "Color", "BrickColor", "New Yeller")
     want(o, "PrismaticConstraint", "CurrentPosition", "number", "0")
     want(o, "PrismaticConstraint", "Enabled", "boolean", "true")
     want(o, "PrismaticConstraint", "LimitsEnabled", "boolean", "false")
     want(o, "PrismaticConstraint", "LinearResponsiveness", "number", "45")
     want(o, "PrismaticConstraint", "LowerLimit", "number", "0")
     want(o, "PrismaticConstraint", "MotorMaxAcceleration", "number", "inf")
     want(o, "PrismaticConstraint", "MotorMaxForce", "number", "0")
     want(o, "PrismaticConstraint", "Restitution", "number", "0")
     want(o, "PrismaticConstraint", "ServoMaxForce", "number", "0")
     want(o, "PrismaticConstraint", "Size", "number", "0.15000000596046448")
     want(o, "PrismaticConstraint", "SoftlockServoUponReachingTarget", "boolean", "false")
     want(o, "PrismaticConstraint", "Speed", "number", "0")
     want(o, "PrismaticConstraint", "TargetPosition", "number", "0")
     want(o, "PrismaticConstraint", "UpperLimit", "number", "5")
     want(o, "PrismaticConstraint", "Velocity", "number", "0")
     want(o, "PrismaticConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE PrismaticConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ProceduralModel") end)
   if ok and o then
     want(o, "ProceduralModel", "GenerationError", "string", "")
     want(o, "ProceduralModel", "Generator", "nil", "nil")
     want(o, "ProceduralModel", "Size", "Vector3", "12, 12, 12")
   else print("CD| UNREACHABLE ProceduralModel") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("PyramidHandleAdornment") end)
   if ok and o then
     want(o, "PyramidHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "PyramidHandleAdornment", "Adornee", "nil", "nil")
     want(o, "PyramidHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "PyramidHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "PyramidHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "PyramidHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "PyramidHandleAdornment", "Height", "number", "2")
     want(o, "PyramidHandleAdornment", "Shading", "EnumItem", "Enum.AdornShading.Default")
     want(o, "PyramidHandleAdornment", "Sides", "number", "4")
     want(o, "PyramidHandleAdornment", "Size", "number", "1")
     want(o, "PyramidHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "PyramidHandleAdornment", "Transparency", "number", "0")
     want(o, "PyramidHandleAdornment", "Visible", "boolean", "true")
     want(o, "PyramidHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE PyramidHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RayValue") end)
   if ok and o then
     want(o, "RayValue", "Value", "Ray", "{0, 0, 0}, {0, 0, 0}")
   else print("CD| UNREACHABLE RayValue") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ReflectionMetadataClass") end)
   if ok and o then
     want(o, "ReflectionMetadataClass", "Browsable", "boolean", "true")
     want(o, "ReflectionMetadataClass", "ClassCategory", "string", "")
     want(o, "ReflectionMetadataClass", "ClientOnly", "boolean", "false")
     want(o, "ReflectionMetadataClass", "Constraint", "string", "")
     want(o, "ReflectionMetadataClass", "Deprecated", "boolean", "false")
     want(o, "ReflectionMetadataClass", "EditingDisabled", "boolean", "false")
     want(o, "ReflectionMetadataClass", "EditorType", "string", "")
     want(o, "ReflectionMetadataClass", "ExplorerImageIndex", "number", "0")
     want(o, "ReflectionMetadataClass", "ExplorerOrder", "number", "2147483647")
     want(o, "ReflectionMetadataClass", "FFlag", "string", "")
     want(o, "ReflectionMetadataClass", "Insertable", "boolean", "true")
     want(o, "ReflectionMetadataClass", "IsBackend", "boolean", "false")
     want(o, "ReflectionMetadataClass", "PreferredParent", "string", "")
     want(o, "ReflectionMetadataClass", "PropertyOrder", "number", "5000")
     want(o, "ReflectionMetadataClass", "ScriptContext", "string", "")
     want(o, "ReflectionMetadataClass", "ServerOnly", "boolean", "false")
     want(o, "ReflectionMetadataClass", "SliderScaling", "string", "")
     want(o, "ReflectionMetadataClass", "UIMaximum", "number", "0")
     want(o, "ReflectionMetadataClass", "UIMinimum", "number", "0")
     want(o, "ReflectionMetadataClass", "UINumTicks", "number", "0")
   else print("CD| UNREACHABLE ReflectionMetadataClass") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ReflectionMetadataEnum") end)
   if ok and o then
     want(o, "ReflectionMetadataEnum", "Browsable", "boolean", "true")
     want(o, "ReflectionMetadataEnum", "ClassCategory", "string", "")
     want(o, "ReflectionMetadataEnum", "ClientOnly", "boolean", "false")
     want(o, "ReflectionMetadataEnum", "Constraint", "string", "")
     want(o, "ReflectionMetadataEnum", "Deprecated", "boolean", "false")
     want(o, "ReflectionMetadataEnum", "EditingDisabled", "boolean", "false")
     want(o, "ReflectionMetadataEnum", "EditorType", "string", "")
     want(o, "ReflectionMetadataEnum", "FFlag", "string", "")
     want(o, "ReflectionMetadataEnum", "IsBackend", "boolean", "false")
     want(o, "ReflectionMetadataEnum", "PropertyOrder", "number", "5000")
     want(o, "ReflectionMetadataEnum", "ScriptContext", "string", "")
     want(o, "ReflectionMetadataEnum", "ServerOnly", "boolean", "false")
     want(o, "ReflectionMetadataEnum", "SliderScaling", "string", "")
     want(o, "ReflectionMetadataEnum", "UIMaximum", "number", "0")
     want(o, "ReflectionMetadataEnum", "UIMinimum", "number", "0")
     want(o, "ReflectionMetadataEnum", "UINumTicks", "number", "0")
   else print("CD| UNREACHABLE ReflectionMetadataEnum") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ReflectionMetadataEnumItem") end)
   if ok and o then
     want(o, "ReflectionMetadataEnumItem", "Browsable", "boolean", "true")
     want(o, "ReflectionMetadataEnumItem", "ClassCategory", "string", "")
     want(o, "ReflectionMetadataEnumItem", "ClientOnly", "boolean", "false")
     want(o, "ReflectionMetadataEnumItem", "Constraint", "string", "")
     want(o, "ReflectionMetadataEnumItem", "Deprecated", "boolean", "false")
     want(o, "ReflectionMetadataEnumItem", "EditingDisabled", "boolean", "false")
     want(o, "ReflectionMetadataEnumItem", "EditorType", "string", "")
     want(o, "ReflectionMetadataEnumItem", "FFlag", "string", "")
     want(o, "ReflectionMetadataEnumItem", "IsBackend", "boolean", "false")
     want(o, "ReflectionMetadataEnumItem", "PropertyOrder", "number", "5000")
     want(o, "ReflectionMetadataEnumItem", "ScriptContext", "string", "")
     want(o, "ReflectionMetadataEnumItem", "ServerOnly", "boolean", "false")
     want(o, "ReflectionMetadataEnumItem", "SliderScaling", "string", "")
     want(o, "ReflectionMetadataEnumItem", "UIMaximum", "number", "0")
     want(o, "ReflectionMetadataEnumItem", "UIMinimum", "number", "0")
     want(o, "ReflectionMetadataEnumItem", "UINumTicks", "number", "0")
   else print("CD| UNREACHABLE ReflectionMetadataEnumItem") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ReflectionMetadataMember") end)
   if ok and o then
     want(o, "ReflectionMetadataMember", "Browsable", "boolean", "true")
     want(o, "ReflectionMetadataMember", "ClassCategory", "string", "")
     want(o, "ReflectionMetadataMember", "ClientOnly", "boolean", "false")
     want(o, "ReflectionMetadataMember", "Constraint", "string", "")
     want(o, "ReflectionMetadataMember", "Deprecated", "boolean", "false")
     want(o, "ReflectionMetadataMember", "EditingDisabled", "boolean", "false")
     want(o, "ReflectionMetadataMember", "EditorType", "string", "")
     want(o, "ReflectionMetadataMember", "FFlag", "string", "")
     want(o, "ReflectionMetadataMember", "IsBackend", "boolean", "false")
     want(o, "ReflectionMetadataMember", "PropertyOrder", "number", "5000")
     want(o, "ReflectionMetadataMember", "ScriptContext", "string", "")
     want(o, "ReflectionMetadataMember", "ServerOnly", "boolean", "false")
     want(o, "ReflectionMetadataMember", "SliderScaling", "string", "")
     want(o, "ReflectionMetadataMember", "UIMaximum", "number", "0")
     want(o, "ReflectionMetadataMember", "UIMinimum", "number", "0")
     want(o, "ReflectionMetadataMember", "UINumTicks", "number", "0")
   else print("CD| UNREACHABLE ReflectionMetadataMember") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RenderingTest") end)
   if ok and o then
     want(o, "RenderingTest", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "RenderingTest", "ComparisonDiffThreshold", "number", "10")
     want(o, "RenderingTest", "ComparisonMethod", "EnumItem", "Enum.RenderingTestComparisonMethod.psnr")
     want(o, "RenderingTest", "ComparisonPsnrThreshold", "number", "50")
     want(o, "RenderingTest", "Description", "string", "")
     want(o, "RenderingTest", "FieldOfView", "number", "70")
     want(o, "RenderingTest", "Orientation", "Vector3", "-0, 0, 0")
     want(o, "RenderingTest", "PerfTest", "boolean", "false")
     want(o, "RenderingTest", "Position", "Vector3", "0, 0, 0")
     want(o, "RenderingTest", "QualityAuto", "boolean", "false")
     want(o, "RenderingTest", "QualityLevel", "number", "21")
     want(o, "RenderingTest", "RenderingTestFrameCount", "number", "20")
     want(o, "RenderingTest", "ShouldSkip", "boolean", "false")
     want(o, "RenderingTest", "Ticket", "string", "")
     want(o, "RenderingTest", "Timeout", "number", "30")
   else print("CD| UNREACHABLE RenderingTest") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ReverbSoundEffect") end)
   if ok and o then
     want(o, "ReverbSoundEffect", "DecayTime", "number", "1.5")
     want(o, "ReverbSoundEffect", "Density", "number", "1")
     want(o, "ReverbSoundEffect", "Diffusion", "number", "1")
     want(o, "ReverbSoundEffect", "DryLevel", "number", "-6")
     want(o, "ReverbSoundEffect", "Enabled", "boolean", "true")
     want(o, "ReverbSoundEffect", "Priority", "number", "0")
     want(o, "ReverbSoundEffect", "WetLevel", "number", "0")
   else print("CD| UNREACHABLE ReverbSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RigidConstraint") end)
   if ok and o then
     want(o, "RigidConstraint", "Active", "boolean", "false")
     want(o, "RigidConstraint", "Attachment0", "nil", "nil")
     want(o, "RigidConstraint", "Attachment1", "nil", "nil")
     want(o, "RigidConstraint", "Color", "BrickColor", "Medium stone grey")
     want(o, "RigidConstraint", "Enabled", "boolean", "true")
     want(o, "RigidConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE RigidConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RocketPropulsion") end)
   if ok and o then
     want(o, "RocketPropulsion", "CartoonFactor", "number", "0.699999988079071")
     want(o, "RocketPropulsion", "MaxSpeed", "number", "30")
     want(o, "RocketPropulsion", "MaxThrust", "number", "4000")
     want(o, "RocketPropulsion", "MaxTorque", "Vector3", "400000, 400000, 0")
     want(o, "RocketPropulsion", "Target", "nil", "nil")
     want(o, "RocketPropulsion", "TargetOffset", "Vector3", "0, 0, 0")
     want(o, "RocketPropulsion", "TargetRadius", "number", "4")
     want(o, "RocketPropulsion", "ThrustD", "number", "0.0010000000474974513")
     want(o, "RocketPropulsion", "ThrustP", "number", "5")
     want(o, "RocketPropulsion", "TurnD", "number", "500")
     want(o, "RocketPropulsion", "TurnP", "number", "3000")
   else print("CD| UNREACHABLE RocketPropulsion") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Rotate") end)
   if ok and o then
     want(o, "Rotate", "Active", "boolean", "false")
     want(o, "Rotate", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Rotate", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Rotate", "Enabled", "boolean", "true")
     want(o, "Rotate", "Part0", "nil", "nil")
     want(o, "Rotate", "Part1", "nil", "nil")
     want(o, "Rotate", "part1", "nil", "nil")
   else print("CD| UNREACHABLE Rotate") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RotateP") end)
   if ok and o then
     want(o, "RotateP", "Active", "boolean", "false")
     want(o, "RotateP", "BaseAngle", "number", "0")
     want(o, "RotateP", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "RotateP", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "RotateP", "Enabled", "boolean", "true")
     want(o, "RotateP", "Part0", "nil", "nil")
     want(o, "RotateP", "Part1", "nil", "nil")
     want(o, "RotateP", "part1", "nil", "nil")
   else print("CD| UNREACHABLE RotateP") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RotateV") end)
   if ok and o then
     want(o, "RotateV", "Active", "boolean", "false")
     want(o, "RotateV", "BaseAngle", "number", "0")
     want(o, "RotateV", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "RotateV", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "RotateV", "Enabled", "boolean", "true")
     want(o, "RotateV", "Part0", "nil", "nil")
     want(o, "RotateV", "Part1", "nil", "nil")
     want(o, "RotateV", "part1", "nil", "nil")
   else print("CD| UNREACHABLE RotateV") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("RotationCurve") end)
   if ok and o then
     want(o, "RotationCurve", "Length", "number", "0")
   else print("CD| UNREACHABLE RotationCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SelectionPartLasso") end)
   if ok and o then
     want(o, "SelectionPartLasso", "Color", "BrickColor", "Bright blue")
     want(o, "SelectionPartLasso", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "SelectionPartLasso", "Humanoid", "nil", "nil")
     want(o, "SelectionPartLasso", "Part", "nil", "nil")
     want(o, "SelectionPartLasso", "Transparency", "number", "0")
     want(o, "SelectionPartLasso", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE SelectionPartLasso") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SelectionPointLasso") end)
   if ok and o then
     want(o, "SelectionPointLasso", "Color", "BrickColor", "Bright blue")
     want(o, "SelectionPointLasso", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "SelectionPointLasso", "Humanoid", "nil", "nil")
     want(o, "SelectionPointLasso", "Point", "Vector3", "0, 0, 0")
     want(o, "SelectionPointLasso", "Transparency", "number", "0")
     want(o, "SelectionPointLasso", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE SelectionPointLasso") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Shirt") end)
   if ok and o then
     want(o, "Shirt", "Color3", "Color3", "1, 1, 1")
     want(o, "Shirt", "ShirtTemplate", "string", "")
     want(o, "Shirt", "ShirtTemplateContent", "Content", "Content{SourceType=None}")
   else print("CD| UNREACHABLE Shirt") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ShirtGraphic") end)
   if ok and o then
     want(o, "ShirtGraphic", "Color3", "Color3", "1, 1, 1")
     want(o, "ShirtGraphic", "Graphic", "string", "")
     want(o, "ShirtGraphic", "TextureContent", "Content", "Content{SourceType=None}")
   else print("CD| UNREACHABLE ShirtGraphic") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SkateboardController") end)
   if ok and o then
     want(o, "SkateboardController", "Steer", "number", "0")
     want(o, "SkateboardController", "Throttle", "number", "0")
   else print("CD| UNREACHABLE SkateboardController") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SkateboardPlatform") end)
   if ok and o then
     want(o, "SkateboardPlatform", "Controller", "nil", "nil")
     want(o, "SkateboardPlatform", "ControllingHumanoid", "nil", "nil")
     want(o, "SkateboardPlatform", "FormFactor", "EnumItem", "Enum.FormFactor.Brick")
     want(o, "SkateboardPlatform", "Shape", "EnumItem", "Enum.PartType.Block")
     want(o, "SkateboardPlatform", "Steer", "number", "0")
     want(o, "SkateboardPlatform", "StickyWheels", "boolean", "true")
     want(o, "SkateboardPlatform", "Throttle", "number", "0")
     want(o, "SkateboardPlatform", "formFactor", "EnumItem", "Enum.FormFactor.Brick")
   else print("CD| UNREACHABLE SkateboardPlatform") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Skin") end)
   if ok and o then
     want(o, "Skin", "SkinColor", "BrickColor", "Cool yellow")
   else print("CD| UNREACHABLE Skin") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Sky") end)
   if ok and o then
     want(o, "Sky", "CelestialBodiesShown", "boolean", "true")
     want(o, "Sky", "MoonAngularSize", "number", "11")
     want(o, "Sky", "MoonTextureContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://sky/moon.jpg}")
     want(o, "Sky", "MoonTextureId", "string", "rbxasset://sky/moon.jpg")
     want(o, "Sky", "SkyboxBackContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_bk.tex}")
     want(o, "Sky", "SkyboxBk", "string", "rbxasset://textures/sky/sky512_bk.tex")
     want(o, "Sky", "SkyboxDn", "string", "rbxasset://textures/sky/sky512_dn.tex")
     want(o, "Sky", "SkyboxDownContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_dn.tex}")
     want(o, "Sky", "SkyboxFrontContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_ft.tex}")
     want(o, "Sky", "SkyboxFt", "string", "rbxasset://textures/sky/sky512_ft.tex")
     want(o, "Sky", "SkyboxLeftContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_lf.tex}")
     want(o, "Sky", "SkyboxLf", "string", "rbxasset://textures/sky/sky512_lf.tex")
     want(o, "Sky", "SkyboxOrientation", "Vector3", "0, 0, 0")
     want(o, "Sky", "SkyboxRightContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_rt.tex}")
     want(o, "Sky", "SkyboxRt", "string", "rbxasset://textures/sky/sky512_rt.tex")
     want(o, "Sky", "SkyboxUp", "string", "rbxasset://textures/sky/sky512_up.tex")
     want(o, "Sky", "SkyboxUpContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://textures/sky/sky512_up.tex}")
     want(o, "Sky", "StarCount", "number", "3000")
     want(o, "Sky", "SunAngularSize", "number", "21")
     want(o, "Sky", "SunTextureContent", "Content", "Content{SourceType=Uri, Uri=rbxasset://sky/sun.jpg}")
     want(o, "Sky", "SunTextureId", "string", "rbxasset://sky/sun.jpg")
   else print("CD| UNREACHABLE Sky") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Smoke") end)
   if ok and o then
     want(o, "Smoke", "Color", "Color3", "1, 1, 1")
     want(o, "Smoke", "LocalTransparencyModifier", "number", "0")
     want(o, "Smoke", "TimeScale", "number", "1")
   else print("CD| UNREACHABLE Smoke") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Snap") end)
   if ok and o then
     want(o, "Snap", "Active", "boolean", "false")
     want(o, "Snap", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Snap", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "Snap", "Enabled", "boolean", "true")
     want(o, "Snap", "Part0", "nil", "nil")
     want(o, "Snap", "Part1", "nil", "nil")
     want(o, "Snap", "part1", "nil", "nil")
   else print("CD| UNREACHABLE Snap") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SoundGroup") end)
   if ok and o then
     want(o, "SoundGroup", "Volume", "number", "0.5")
   else print("CD| UNREACHABLE SoundGroup") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Sparkles") end)
   if ok and o then
     want(o, "Sparkles", "Color", "Color3", "1, 1, 1")
     want(o, "Sparkles", "Enabled", "boolean", "true")
     want(o, "Sparkles", "LocalTransparencyModifier", "number", "0")
     want(o, "Sparkles", "SparkleColor", "Color3", "0.564706, 0.0980392, 1")
     want(o, "Sparkles", "TimeScale", "number", "1")
   else print("CD| UNREACHABLE Sparkles") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SphereHandleAdornment") end)
   if ok and o then
     want(o, "SphereHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "SphereHandleAdornment", "Adornee", "nil", "nil")
     want(o, "SphereHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "SphereHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "SphereHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "SphereHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "SphereHandleAdornment", "Radius", "number", "1")
     want(o, "SphereHandleAdornment", "Shading", "EnumItem", "Enum.AdornShading.Default")
     want(o, "SphereHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "SphereHandleAdornment", "Transparency", "number", "0")
     want(o, "SphereHandleAdornment", "Visible", "boolean", "true")
     want(o, "SphereHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE SphereHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("StyleDerive") end)
   if ok and o then
     want(o, "StyleDerive", "Priority", "number", "0")
     want(o, "StyleDerive", "StyleSheet", "nil", "nil")
   else print("CD| UNREACHABLE StyleDerive") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("StyleLink") end)
   if ok and o then
     want(o, "StyleLink", "StyleSheet", "nil", "nil")
   else print("CD| UNREACHABLE StyleLink") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("StyleQuery") end)
   if ok and o then
     want(o, "StyleQuery", "IsActive", "boolean", "false")
   else print("CD| UNREACHABLE StyleQuery") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("StyleRule") end)
   if ok and o then
     want(o, "StyleRule", "Priority", "number", "0")
     want(o, "StyleRule", "Selector", "string", "")
     want(o, "StyleRule", "SelectorError", "string", "")
   else print("CD| UNREACHABLE StyleRule") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SunRaysEffect") end)
   if ok and o then
     want(o, "SunRaysEffect", "Enabled", "boolean", "true")
     want(o, "SunRaysEffect", "Intensity", "number", "0.25")
     want(o, "SunRaysEffect", "Spread", "number", "1")
   else print("CD| UNREACHABLE SunRaysEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SurfaceAppearance") end)
   if ok and o then
     want(o, "SurfaceAppearance", "AlphaMode", "EnumItem", "Enum.AlphaMode.Overlay")
     want(o, "SurfaceAppearance", "Color", "Color3", "1, 1, 1")
     want(o, "SurfaceAppearance", "EmissiveStrength", "number", "1")
     want(o, "SurfaceAppearance", "EmissiveTint", "Color3", "1, 1, 1")
     want(o, "SurfaceAppearance", "ResampleMode", "EnumItem", "Enum.ResamplerMode.Default")
   else print("CD| UNREACHABLE SurfaceAppearance") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SurfaceSelection") end)
   if ok and o then
     want(o, "SurfaceSelection", "Adornee", "nil", "nil")
     want(o, "SurfaceSelection", "Color", "BrickColor", "Bright blue")
     want(o, "SurfaceSelection", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "SurfaceSelection", "TargetSurface", "EnumItem", "Enum.NormalId.Right")
     want(o, "SurfaceSelection", "Transparency", "number", "0")
     want(o, "SurfaceSelection", "Visible", "boolean", "true")
   else print("CD| UNREACHABLE SurfaceSelection") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("SwimController") end)
   if ok and o then
     want(o, "SwimController", "AccelerationTime", "number", "0")
     want(o, "SwimController", "Active", "boolean", "false")
     want(o, "SwimController", "BalanceRigidityEnabled", "boolean", "false")
     want(o, "SwimController", "MoveSpeedFactor", "number", "1")
     want(o, "SwimController", "PitchMaxTorque", "number", "10000")
     want(o, "SwimController", "PitchSpeedFactor", "number", "1")
     want(o, "SwimController", "RollMaxTorque", "number", "10000")
     want(o, "SwimController", "RollSpeedFactor", "number", "1")
   else print("CD| UNREACHABLE SwimController") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TeleportOptions") end)
   if ok and o then
     want(o, "TeleportOptions", "ReservedServerAccessCode", "string", "")
     want(o, "TeleportOptions", "ServerInstanceId", "string", "")
     want(o, "TeleportOptions", "ShouldReserveServer", "boolean", "false")
   else print("CD| UNREACHABLE TeleportOptions") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TerrainDetail") end)
   if ok and o then
     want(o, "TerrainDetail", "EmissiveStrength", "number", "1")
     want(o, "TerrainDetail", "EmissiveTint", "Color3", "1, 1, 1")
     want(o, "TerrainDetail", "Face", "EnumItem", "Enum.TerrainFace.Side")
     want(o, "TerrainDetail", "MaterialPattern", "EnumItem", "Enum.MaterialPattern.Regular")
     want(o, "TerrainDetail", "StudsPerTile", "number", "10")
   else print("CD| UNREACHABLE TerrainDetail") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TerrainRegion") end)
   if ok and o then
     want(o, "TerrainRegion", "IsSmooth", "boolean", "true")
     want(o, "TerrainRegion", "SizeInCells", "Vector3", "1, 1, 1")
   else print("CD| UNREACHABLE TerrainRegion") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TextChannel") end)
   if ok and o then
     want(o, "TextChannel", "DirectChatRequester", "nil", "nil")
   else print("CD| UNREACHABLE TextChannel") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TextChannelWindow") end)
   if ok and o then
     want(o, "TextChannelWindow", "Target", "nil", "nil")
   else print("CD| UNREACHABLE TextChannelWindow") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TextChatCommand") end)
   if ok and o then
     want(o, "TextChatCommand", "AutocompleteVisible", "boolean", "true")
     want(o, "TextChatCommand", "Enabled", "boolean", "true")
     want(o, "TextChatCommand", "PrimaryAlias", "string", "")
     want(o, "TextChatCommand", "SecondaryAlias", "string", "")
   else print("CD| UNREACHABLE TextChatCommand") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TextChatMessageProperties") end)
   if ok and o then
     want(o, "TextChatMessageProperties", "PrefixText", "string", "")
     want(o, "TextChatMessageProperties", "Text", "string", "")
     want(o, "TextChatMessageProperties", "Translation", "string", "")
   else print("CD| UNREACHABLE TextChatMessageProperties") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TextGenerator") end)
   if ok and o then
     want(o, "TextGenerator", "Seed", "number", "0")
     want(o, "TextGenerator", "SystemPrompt", "string", "")
     want(o, "TextGenerator", "Temperature", "number", "0.699999988079071")
     want(o, "TextGenerator", "TopP", "number", "0.8999999761581421")
   else print("CD| UNREACHABLE TextGenerator") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Torque") end)
   if ok and o then
     want(o, "Torque", "Active", "boolean", "false")
     want(o, "Torque", "Attachment0", "nil", "nil")
     want(o, "Torque", "Attachment1", "nil", "nil")
     want(o, "Torque", "Color", "BrickColor", "Bright blue")
     want(o, "Torque", "Enabled", "boolean", "true")
     want(o, "Torque", "RelativeTo", "EnumItem", "Enum.ActuatorRelativeTo.Attachment0")
     want(o, "Torque", "Torque", "Vector3", "0, 0, 0")
     want(o, "Torque", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE Torque") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TorsionSpringConstraint") end)
   if ok and o then
     want(o, "TorsionSpringConstraint", "Active", "boolean", "false")
     want(o, "TorsionSpringConstraint", "Attachment0", "nil", "nil")
     want(o, "TorsionSpringConstraint", "Attachment1", "nil", "nil")
     want(o, "TorsionSpringConstraint", "Coils", "number", "8")
     want(o, "TorsionSpringConstraint", "Color", "BrickColor", "Lemon metalic")
     want(o, "TorsionSpringConstraint", "CurrentAngle", "number", "0")
     want(o, "TorsionSpringConstraint", "Damping", "number", "0.009999999776482582")
     want(o, "TorsionSpringConstraint", "Enabled", "boolean", "true")
     want(o, "TorsionSpringConstraint", "LimitEnabled", "boolean", "false")
     want(o, "TorsionSpringConstraint", "LimitsEnabled", "boolean", "false")
     want(o, "TorsionSpringConstraint", "MaxAngle", "number", "45")
     want(o, "TorsionSpringConstraint", "MaxTorque", "number", "inf")
     want(o, "TorsionSpringConstraint", "Radius", "number", "0.4000000059604645")
     want(o, "TorsionSpringConstraint", "Restitution", "number", "0")
     want(o, "TorsionSpringConstraint", "Stiffness", "number", "100")
     want(o, "TorsionSpringConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE TorsionSpringConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("TremoloSoundEffect") end)
   if ok and o then
     want(o, "TremoloSoundEffect", "Depth", "number", "1")
     want(o, "TremoloSoundEffect", "Duty", "number", "0.5")
     want(o, "TremoloSoundEffect", "Enabled", "boolean", "true")
     want(o, "TremoloSoundEffect", "Frequency", "number", "5")
     want(o, "TremoloSoundEffect", "Priority", "number", "0")
   else print("CD| UNREACHABLE TremoloSoundEffect") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("UIDragDetector") end)
   if ok and o then
     want(o, "UIDragDetector", "ActivatedCursorIcon", "string", "")
     want(o, "UIDragDetector", "ActivatedCursorIconContent", "Content", "Content{SourceType=None}")
     want(o, "UIDragDetector", "BoundingBehavior", "EnumItem", "Enum.UIDragDetectorBoundingBehavior.Automatic")
     want(o, "UIDragDetector", "BoundingUI", "nil", "nil")
     want(o, "UIDragDetector", "CursorIcon", "string", "")
     want(o, "UIDragDetector", "CursorIconContent", "Content", "Content{SourceType=None}")
     want(o, "UIDragDetector", "DragAxis", "Vector2", "1, 0")
     want(o, "UIDragDetector", "DragRelativity", "EnumItem", "Enum.UIDragDetectorDragRelativity.Absolute")
     want(o, "UIDragDetector", "DragRotation", "number", "0")
     want(o, "UIDragDetector", "DragSpace", "EnumItem", "Enum.UIDragDetectorDragSpace.Parent")
     want(o, "UIDragDetector", "DragStyle", "EnumItem", "Enum.UIDragDetectorDragStyle.TranslatePlane")
     want(o, "UIDragDetector", "DragUDim2", "UDim2", "{0, 0}, {0, 0}")
     want(o, "UIDragDetector", "Enabled", "boolean", "true")
     want(o, "UIDragDetector", "MaxDragAngle", "number", "0")
     want(o, "UIDragDetector", "MaxDragTranslation", "UDim2", "{0, 0}, {0, 0}")
     want(o, "UIDragDetector", "MinDragAngle", "number", "0")
     want(o, "UIDragDetector", "MinDragTranslation", "UDim2", "{0, 0}, {0, 0}")
     want(o, "UIDragDetector", "ReferenceUIInstance", "nil", "nil")
     want(o, "UIDragDetector", "ResponseStyle", "EnumItem", "Enum.UIDragDetectorResponseStyle.Offset")
     want(o, "UIDragDetector", "SelectionModeDragSpeed", "UDim2", "{0, 300}, {0, 300}")
     want(o, "UIDragDetector", "SelectionModeRotateSpeed", "number", "90")
     want(o, "UIDragDetector", "UIDragSpeedAxisMapping", "EnumItem", "Enum.UIDragSpeedAxisMapping.XY")
   else print("CD| UNREACHABLE UIDragDetector") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("UIFlexItem") end)
   if ok and o then
     want(o, "UIFlexItem", "FlexMode", "EnumItem", "Enum.UIFlexMode.None")
     want(o, "UIFlexItem", "GrowRatio", "number", "0")
     want(o, "UIFlexItem", "ShrinkRatio", "number", "0")
   else print("CD| UNREACHABLE UIFlexItem") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("UIShadow") end)
   if ok and o then
     want(o, "UIShadow", "BlurRadius", "UDim", "0, 0")
     want(o, "UIShadow", "Color", "Color3", "0, 0, 0")
     want(o, "UIShadow", "Enabled", "boolean", "true")
     want(o, "UIShadow", "Inset", "boolean", "false")
     want(o, "UIShadow", "Mode", "EnumItem", "Enum.ApplyShadowMode.Shape")
     want(o, "UIShadow", "Offset", "UDim2", "{0, 0}, {0, 0}")
     want(o, "UIShadow", "ShowBehindParent", "boolean", "true")
     want(o, "UIShadow", "Spread", "UDim2", "{0, 0}, {0, 0}")
     want(o, "UIShadow", "Transparency", "number", "0")
     want(o, "UIShadow", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE UIShadow") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("UniversalConstraint") end)
   if ok and o then
     want(o, "UniversalConstraint", "Active", "boolean", "false")
     want(o, "UniversalConstraint", "Attachment0", "nil", "nil")
     want(o, "UniversalConstraint", "Attachment1", "nil", "nil")
     want(o, "UniversalConstraint", "Color", "BrickColor", "New Yeller")
     want(o, "UniversalConstraint", "Enabled", "boolean", "true")
     want(o, "UniversalConstraint", "LimitsEnabled", "boolean", "false")
     want(o, "UniversalConstraint", "MaxAngle", "number", "45")
     want(o, "UniversalConstraint", "Radius", "number", "0.20000000298023224")
     want(o, "UniversalConstraint", "Restitution", "number", "0")
     want(o, "UniversalConstraint", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE UniversalConstraint") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ValueCurve") end)
   if ok and o then
     want(o, "ValueCurve", "Length", "number", "0")
     want(o, "ValueCurve", "ValueType", "string", "nil")
   else print("CD| UNREACHABLE ValueCurve") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("VectorForce") end)
   if ok and o then
     want(o, "VectorForce", "Active", "boolean", "false")
     want(o, "VectorForce", "ApplyAtCenterOfMass", "boolean", "false")
     want(o, "VectorForce", "Attachment0", "nil", "nil")
     want(o, "VectorForce", "Attachment1", "nil", "nil")
     want(o, "VectorForce", "Color", "BrickColor", "Bright blue")
     want(o, "VectorForce", "Enabled", "boolean", "true")
     want(o, "VectorForce", "Force", "Vector3", "1000, 0, 0")
     want(o, "VectorForce", "RelativeTo", "EnumItem", "Enum.ActuatorRelativeTo.Attachment0")
     want(o, "VectorForce", "Visible", "boolean", "false")
   else print("CD| UNREACHABLE VectorForce") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("VelocityMotor") end)
   if ok and o then
     want(o, "VelocityMotor", "Active", "boolean", "false")
     want(o, "VelocityMotor", "C0", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "VelocityMotor", "C1", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "VelocityMotor", "CurrentAngle", "number", "0")
     want(o, "VelocityMotor", "DesiredAngle", "number", "0")
     want(o, "VelocityMotor", "Enabled", "boolean", "true")
     want(o, "VelocityMotor", "Hole", "nil", "nil")
     want(o, "VelocityMotor", "MaxVelocity", "number", "0")
     want(o, "VelocityMotor", "Part0", "nil", "nil")
     want(o, "VelocityMotor", "Part1", "nil", "nil")
     want(o, "VelocityMotor", "part1", "nil", "nil")
   else print("CD| UNREACHABLE VelocityMotor") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("VideoDisplay") end)
   if ok and o then
     want(o, "VideoDisplay", "ResampleMode", "EnumItem", "Enum.ResamplerMode.Default")
     want(o, "VideoDisplay", "ScaleType", "EnumItem", "Enum.ScaleType.Stretch")
     want(o, "VideoDisplay", "TileSize", "UDim2", "{1, 0}, {1, 0}")
     want(o, "VideoDisplay", "VideoColor3", "Color3", "1, 1, 1")
     want(o, "VideoDisplay", "VideoRectOffset", "Vector2", "0, 0")
     want(o, "VideoDisplay", "VideoRectSize", "Vector2", "0, 0")
     want(o, "VideoDisplay", "VideoTransparency", "number", "0")
   else print("CD| UNREACHABLE VideoDisplay") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("VideoPlayer") end)
   if ok and o then
     want(o, "VideoPlayer", "IsLoaded", "boolean", "false")
     want(o, "VideoPlayer", "IsPlaying", "boolean", "false")
     want(o, "VideoPlayer", "Looping", "boolean", "false")
     want(o, "VideoPlayer", "PlaybackSpeed", "number", "1")
     want(o, "VideoPlayer", "Resolution", "Vector2", "0, 0")
     want(o, "VideoPlayer", "TimeLength", "number", "0")
     want(o, "VideoPlayer", "TimePosition", "number", "0")
     want(o, "VideoPlayer", "VideoContent", "Content", "Content{SourceType=None}")
     want(o, "VideoPlayer", "Volume", "number", "1")
   else print("CD| UNREACHABLE VideoPlayer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("ViewportCamera") end)
   if ok and o then
     want(o, "ViewportCamera", "CFrame", "CFrame", "0, 20, 20, 1, 0, -0, -0, 0.707106829, 0.707106829, 0, -0.707106829, 0.707106829")
     want(o, "ViewportCamera", "CameraSubject", "nil", "nil")
     want(o, "ViewportCamera", "CameraType", "EnumItem", "Enum.CameraType.Fixed")
     want(o, "ViewportCamera", "CoordinateFrame", "CFrame", "0, 20, 20, 1, 0, -0, -0, 0.707106829, 0.707106829, 0, -0.707106829, 0.707106829")
     want(o, "ViewportCamera", "DiagonalFieldOfView", "number", "88.87653350830078")
     want(o, "ViewportCamera", "FieldOfView", "number", "70")
     want(o, "ViewportCamera", "FieldOfViewMode", "EnumItem", "Enum.FieldOfViewMode.Vertical")
     want(o, "ViewportCamera", "Focus", "CFrame", "0, 0, -5, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "ViewportCamera", "HeadLocked", "boolean", "true")
     want(o, "ViewportCamera", "HeadScale", "number", "1")
     want(o, "ViewportCamera", "MaxAxisFieldOfView", "number", "70")
     want(o, "ViewportCamera", "NearPlaneZ", "number", "-0.5")
     want(o, "ViewportCamera", "VRTiltAndRollEnabled", "boolean", "false")
     want(o, "ViewportCamera", "ViewportSize", "Vector2", "1, 1")
     want(o, "ViewportCamera", "focus", "CFrame", "0, 0, -5, 1, 0, 0, 0, 1, 0, 0, 0, 1")
   else print("CD| UNREACHABLE ViewportCamera") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("Wire") end)
   if ok and o then
     want(o, "Wire", "Connected", "boolean", "false")
     want(o, "Wire", "SourceInstance", "nil", "nil")
     want(o, "Wire", "SourceName", "string", "Output")
     want(o, "Wire", "TargetInstance", "nil", "nil")
     want(o, "Wire", "TargetName", "string", "Input")
   else print("CD| UNREACHABLE Wire") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WireframeHandleAdornment") end)
   if ok and o then
     want(o, "WireframeHandleAdornment", "AdornCullingMode", "EnumItem", "Enum.AdornCullingMode.Automatic")
     want(o, "WireframeHandleAdornment", "Adornee", "nil", "nil")
     want(o, "WireframeHandleAdornment", "AlwaysOnTop", "boolean", "false")
     want(o, "WireframeHandleAdornment", "CFrame", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "WireframeHandleAdornment", "Color", "BrickColor", "Bright blue")
     want(o, "WireframeHandleAdornment", "Color3", "Color3", "0.0509804, 0.411765, 0.67451")
     want(o, "WireframeHandleAdornment", "Scale", "Vector3", "1, 1, 1")
     want(o, "WireframeHandleAdornment", "SizeRelativeOffset", "Vector3", "0, 0, 0")
     want(o, "WireframeHandleAdornment", "Thickness", "number", "1")
     want(o, "WireframeHandleAdornment", "Transparency", "number", "0")
     want(o, "WireframeHandleAdornment", "Visible", "boolean", "true")
     want(o, "WireframeHandleAdornment", "ZIndex", "number", "-1")
   else print("CD| UNREACHABLE WireframeHandleAdornment") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WorldModel") end)
   if ok and o then
     want(o, "WorldModel", "UseWorkspaceCollisionGroups", "boolean", "false")
   else print("CD| UNREACHABLE WorldModel") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WrapDeformer") end)
   if ok and o then
     want(o, "WrapDeformer", "CageOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "WrapDeformer", "ImportOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
   else print("CD| UNREACHABLE WrapDeformer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WrapLayer") end)
   if ok and o then
     want(o, "WrapLayer", "AutoSkin", "EnumItem", "Enum.WrapLayerAutoSkin.Disabled")
     want(o, "WrapLayer", "CageOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "WrapLayer", "Enabled", "boolean", "true")
     want(o, "WrapLayer", "ImportOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "WrapLayer", "Order", "number", "1")
     want(o, "WrapLayer", "Puffiness", "number", "1")
     want(o, "WrapLayer", "ReferenceOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
   else print("CD| UNREACHABLE WrapLayer") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WrapTarget") end)
   if ok and o then
     want(o, "WrapTarget", "CageOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
     want(o, "WrapTarget", "ImportOriginWorld", "CFrame", "0, 0, 0, 1, 0, 0, 0, 1, 0, 0, 0, 1")
   else print("CD| UNREACHABLE WrapTarget") bad = bad + 1 end end
do local ok, o = pcall(function() return Instance.new("WrapTextureTransfer") end)
   if ok and o then
     want(o, "WrapTextureTransfer", "ReferenceCageMeshContent", "Content", "Content{SourceType=None}")
     want(o, "WrapTextureTransfer", "UVMaxBound", "Vector2", "-INF, -INF")
     want(o, "WrapTextureTransfer", "UVMinBound", "Vector2", "INF, INF")
   else print("CD| UNREACHABLE WrapTextureTransfer") bad = bad + 1 end end
print("CD| checked = " .. tostring(checked))
print("CD| wrong = " .. tostring(bad))

]==])

execute_process(
    COMMAND "${EXECUTABLE}" --roblox server ServerScriptService "${WORK_DIR}/captvalues.lua"
    WORKING_DIRECTORY "${WORK_DIR}"
    OUTPUT_VARIABLE out ERROR_VARIABLE err RESULT_VARIABLE res)
if(NOT res EQUAL 0)
    message(FATAL_ERROR "run failed (${res}):\n${out}${err}")
endif()
set(all "${out}${err}")

foreach(expected
        "CD| checked = 1479"
        "CD| wrong = 0")
    string(FIND "${all}" "${expected}" found)
    if(found EQUAL -1)
        message(FATAL_ERROR
            "captured defaults no longer match the client:\n  expected: ${expected}"
            "\n--- output ---\n${all}")
    endif()
endforeach()
