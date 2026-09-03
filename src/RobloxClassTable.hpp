// Generated from the Roblox API dump by tools/gen_class_table.py.
// Do not edit by hand.
//
// *** THIS FILE HAS HAND-ADDED NOTES THAT THE GENERATOR DOES NOT REPRODUCE. ***
// Running `python tools/gen_class_table.py --offline tools/API-Dump.cached.json`
// rewrites this file from the dump and DELETES them. Before regenerating, copy
// the comment blocks out and put them back afterwards. custom-luau-generated-notes-runtime
// fails if one goes missing, so a silent loss is caught -- but it cannot restore
// the text. The Hopper note records a MEASURED disagreement between the dump and
// a live client (probe DEPSVC2) and the two fixes that were tried and reverted;
// that knowledge exists nowhere else.
//
// 359 classes Instance.new accepts (everything the dump does not tag
// NotCreatable) and 329 classes tagged Service, which are the names
// game:GetService resolves. Services are absent from the creatable set by
// construction, which is what makes Instance.new("Workspace") fail on
// Roblox while game:GetService("Workspace") succeeds.
#pragma once

#include <string_view>
#include <unordered_set>

namespace customluau::robloxclasses {

inline const std::unordered_set<std::string_view>& creatable()
{
    static const std::unordered_set<std::string_view> names = {
        "Accessory", "AccessoryDescription", "Accoutrement", "Actor", "AdGui", "AdPortal",
        "AdvancedDragger", "AirController", "AlignOrientation", "AlignPosition",
        "AngularVelocity", "Animation", "AnimationConstraint", "AnimationController",
        "AnimationGraphDefinition", "AnimationNodeDefinition", "AnimationRigData", "Animator",
        "Annotation", "ArcHandles", "Atmosphere", "AtmosphereSensor", "Attachment",
        "AudioAnalyzer", "AudioChannelMixer", "AudioChannelSplitter", "AudioChorus",
        "AudioCompressor", "AudioDeviceInput", "AudioDeviceOutput", "AudioDistortion",
        "AudioEcho", "AudioEmitter", "AudioEqualizer", "AudioFader", "AudioFilter",
        "AudioFlanger", "AudioGate", "AudioLimiter", "AudioListener", "AudioPitchShifter",
        "AudioPlayer", "AudioRecorder", "AudioReverb", "AudioSearchParams", "AudioSpeechToText",
        "AudioTextToSpeech", "AudioTremolo", "AudioWindSynthesizer", "AvatarAbilityRules",
        "AvatarAccessoryRules", "AvatarAnimationRules", "AvatarBodyRules",
        "AvatarClothingRules", "AvatarCollisionRules", "AvatarRules", "Backpack",
        "BallSocketConstraint", "Beam", "BillboardGui", "BinaryStringValue", "BindableEvent",
        "BindableFunction", "BlockMesh", "BloomEffect", "BlurEffect", "BodyAngularVelocity",
        "BodyColors", "BodyForce", "BodyGyro", "BodyPartDescription", "BodyPosition",
        "BodyThrust", "BodyVelocity", "Bone", "BoolValue", "BoxHandleAdornment", "Breakpoint",
        "BrickColorValue", "BubbleChatMessageProperties", "BuoyancySensor", "CFrameValue",
        "CSGDictionaryService", "Camera", "CanvasGroup", "CharacterMesh", "ChorusSoundEffect",
        "ClickDetector", "ClimbController", "Clouds", "Color3Value", "ColorCorrectionEffect",
        "ColorGradingEffect", "CompositeValueCurve", "CompressorSoundEffect",
        "ConeHandleAdornment", "Configuration", "ControllerManager", "ControllerPartSensor",
        "CornerWedgePart", "CurveAnimation", "CustomEvent", "CustomEventReceiver", "CustomLog",
        "CylinderHandleAdornment", "CylinderMesh", "CylindricalConstraint",
        "DataStoreGetOptions", "DataStoreIncrementOptions", "DataStoreOptions",
        "DataStoreSetOptions", "DebuggerWatch", "Decal", "DepthOfFieldEffect", "Dialog",
        "DialogChoice", "DigitsRigDescription", "DistortionSoundEffect",
        "DoubleConstrainedValue", "DragDetector", "Dragger", "EchoSoundEffect",
        "EqualizerSoundEffect", "EulerRotationCurve", "ExperienceInviteOptions",
        "ExplorerFilter", "Explosion", "FaceControls", "FileMesh", "Fire", "Flag", "FlagStand",
        "FlangeSoundEffect", "FloatCurve", "FloorWire", "FluidForceSensor", "FlyweightService",
        "Folder", "ForceField", "Frame", "FunctionalTest", "GeneratedFolder",
        "GetTextBoundsParams", "Glue", "GroundController", "GuiMain", "Handles", "HapticEffect",
        "Hat", "HeightmapImporterService", "HiddenSurfaceRemovalAsset", "Highlight",
        "HingeConstraint", "Hint", "Hole", "HopperBin", "Humanoid", "HumanoidController",
        "HumanoidDescription", "HumanoidRigDescription", "IKControl", "ImageButton",
        "ImageHandleAdornment", "ImageLabel", "InputAction", "InputActionLabel", "InputBinding",
        "InputContext", "IntConstrainedValue", "IntValue", "IntersectOperation", "Keyframe",
        "KeyframeMarker", "KeyframeSequence", "LineForce", "LineHandleAdornment",
        "LinearVelocity", "LocalScript", "LocalizationTable", "MakeupDescription", "ManualGlue",
        "ManualWeld", "MarkerCurve", "MaterialVariant", "MemoryStoreService", "MeshPart",
        "Message", "Model", "ModuleScript", "Motor", "Motor6D", "MotorFeature",
        "NegateOperation", "NoCollisionConstraint", "Noise",
        "NonReplicatedCSGDictionaryService", "NumberPose", "NumberValue", "ObjectValue",
        "OperationGraph", "Pants", "ParabolaAdornment", "Part", "PartOperation",
        "PartOperationAsset", "ParticleEmitter", "Path2D", "Path3D", "PathfindingLink",
        "PathfindingModifier", "PitchShiftSoundEffect", "Plane", "PlaneConstraint", "Player",
        "PlayerControlState", "PluginAction", "PluginCapabilities", "PointLight", "Pose",
        "PrismaticConstraint", "ProceduralModel", "ProximityPrompt", "ProximityPromptService",
        "PyramidHandleAdornment", "RTAnimationTracker", "RayValue", "RealtimeMedia",
        "ReflectionMetadata", "ReflectionMetadataCallbacks", "ReflectionMetadataClass",
        "ReflectionMetadataClasses", "ReflectionMetadataEnum", "ReflectionMetadataEnumItem",
        "ReflectionMetadataEnums", "ReflectionMetadataEvents", "ReflectionMetadataFunctions",
        "ReflectionMetadataMember", "ReflectionMetadataProperties",
        "ReflectionMetadataYieldFunctions", "RelativeGui", "RemoteEvent", "RemoteFunction",
        "RenderingTest", "ReverbSoundEffect", "RigidConstraint", "RocketPropulsion",
        "RodConstraint", "RopeConstraint", "Rotate", "RotateP", "RotateV", "RotationCurve",
        "ScreenGui", "Script", "ScrollingFrame", "Seat", "SelectionBox", "SelectionPartLasso",
        "SelectionPointLasso", "SelectionSphere", "Shirt", "ShirtGraphic",
        "SkateboardController", "SkateboardPlatform", "Skin", "Sky", "Smoke", "Snap", "Sound",
        "SoundGroup", "Sparkles", "SpawnLocation", "SpecialMesh", "SphereHandleAdornment",
        "SpotLight", "SpringConstraint", "StandalonePluginScripts", "StarterGear",
        "StringValue", "StudioAttachment", "StudioCallout", "StyleDerive", "StyleLink",
        "StyleQuery", "StyleRule", "StyleSheet", "SunRaysEffect", "SurfaceAppearance",
        "SurfaceGui", "SurfaceLight", "SurfaceSelection", "SwimController", "Team",
        "TeleportOptions", "TerrainDetail", "TerrainRegion", "TestService", "TextBox",
        "TextButton", "TextChannel", "TextChannelWindow", "TextChatCommand",
        "TextChatMessageProperties", "TextGenerator", "TextLabel", "Texture", "Tool", "Torque",
        "TorsionSpringConstraint", "TrackerStreamAnimation", "Trail", "TremoloSoundEffect",
        "TrussPart", "Tween", "UIAspectRatioConstraint", "UICorner", "UIDragDetector",
        "UIFlexItem", "UIGradient", "UIGridLayout", "UIListLayout", "UIPadding", "UIPageLayout",
        "UIScale", "UIShadow", "UISizeConstraint", "UIStroke", "UITableLayout",
        "UITextSizeConstraint", "UnionOperation", "UniversalConstraint",
        "UnreliableRemoteEvent", "ValueCurve", "Vector3Curve", "Vector3Value", "VectorForce",
        "VehicleController", "VehicleSeat", "VelocityMotor", "VideoDeviceInput", "VideoDisplay",
        "VideoFrame", "VideoPlayer", "ViewportCamera", "ViewportFrame", "VirtualInputManager",
        "VisualizationMode", "VisualizationModeCategory", "WedgePart", "Weld", "WeldConstraint",
        "Wire", "WireframeHandleAdornment", "WorkspaceAnnotation", "WorldModel", "WrapDeformer",
        "WrapLayer", "WrapTarget", "WrapTextureTransfer",
    };
    return names;
}

// Whether Instance.new(name) succeeds on Roblox.
inline bool isCreatable(std::string_view name)
{
    return creatable().count(name) != 0;
}

inline const std::unordered_set<std::string_view>& services()
{
    static const std::unordered_set<std::string_view> names = {
        "AccountService", "AchievementService", "ActivityHistoryEventService", "AdService",
        "AnalyticsService", "AnimationClipProvider", "AnimationFromVideoCreatorService",
        "AnimationFromVideoCreatorStudioService", "AnnotationsService", "AppAgeSignalsService",
        "AppLifecycleObserverService", "AppRatingPromptService", "AppStorageService",
        "AppUpdateService", "AssetCounterService", "AssetDeliveryProxy", "AssetImportService",
        "AssetManagerService", "AssetQualityService", "AssetService", "AudioFocusService",
        "AvatarChatService", "AvatarCreationService", "AvatarEditorService",
        "AvatarImportService", "AvatarSettings", "BadgeService", "BranchService",
        "BrowserService", "BugReporterService", "BulkImportService", "CSGDictionaryService",
        "CacheableContentProvider", "CalloutService", "CaptureService", "ChangeHistoryService",
        "ChangeHistoryStreamingService", "Chat", "ClientStorageService", "CloudCRUDService",
        "CloudExecutionService", "ClusterPacketCache", "CollaboratorsService",
        "CollectionService", "CommerceService", "ConfigService", "ConfigureServerService",
        "ConnectivityService", "ContentProvider", "ContextActionService", "ControllerService",
        "CookiesService", "CoreGui", "CoreGuiConfiguration", "CorePackages",
        "CoreScriptDebuggingManagerHelper", "CoreScriptSyncService", "CreationDBService",
        "CreatorStoreService", "CrossDMScriptChangeListener", "DataModelPatchService",
        "DataStoreService", "Debris", "DebugSettings", "DebuggablePluginWatcher",
        "DebuggerConnectionManager", "DebuggerManager", "DebuggerUIService",
        "DeferredAssetManagerService", "DesignFoundationsService", "DeviceDisplayService",
        "DeviceIdService", "DraftsService", "DraggerService", "EditableService",
        "EditorSourceService", "EncodingService", "EventIngestService", "ExampleV2Service",
        "ExperienceAuthService", "ExperienceNotificationService", "ExperienceService",
        "ExperienceStateCaptureService", "ExperienceStateRecordingService",
        "ExplorerServiceVisibilityService", "FaceAnimatorService", "FacialAgeEstimationService",
        "FacialAnimationRecordingService", "FacialAnimationStreamingServiceV2",
        "FeatureRestrictionManager", "FileManagerService", "FileSyncReplicationService",
        "FlagStandService", "FlyweightService", "FriendService", "GamePassService",
        "GameSettings", "GamepadService", "GenerationService", "GenericChallengeService",
        "Geometry", "GeometryService", "GongService", "GroupService", "GuiService",
        "GuidRegistryService", "HSRDataContentProvider", "HapticService", "HarmonyService",
        "HeapProfilerService", "HeatmapQueryService", "HeatmapService",
        "HeightmapImporterService", "Hopper", "HttpRbxApiService", "HttpService",
        // Hopper: the DUMP and a live CLIENT disagree, so it stays as the dump
        // has it. The dump tags Hopper Service (plus NotCreatable, Deprecated)
        // and the generated surface probe asserts it is fetchable; a live client
        // answers game:GetService("Hopper") with NIL -- neither resolving it nor
        // raising "not a valid Service name". Measured 2026-08-30 (DEPSVC2).
        //
        // Deprecation is NOT the discriminator: JointsService, OpenCloudService
        // and PointsService are all tagged Deprecated and all RESOLVE. Hopper is
        // alone, and "returns nil" is a third outcome this host does not model
        // anywhere. Left as-is deliberately -- making it raise (tried, reverted)
        // is a THIRD wrong answer, and modelling nil for one legacy class would
        // put the host at odds with the dump-derived canary for no sample that
        // has ever reached it.
        "ILegacyStudioBridge", "IXPService", "ImageScreenCaptureService",
        "IncrementalPatchBuilder", "InsertService", "InstanceExtensionsService",
        "InstanceFileSyncService", "IntentService", "InternalMessagingService",
        "InternalMessagingServiceVerifier", "JointsService", "KeyboardService",
        "KeyframeSequenceProvider", "LanguageService", "LegacyStudioBridge", "Lighting",
        "LinkingService", "LiveScriptingService", "LiveSyncService", "LocalStorageService",
        "LocalizationService", "LodDataService", "LogReporterService", "LogService",
        "LoginService", "LuaSettings", "LuaWebService", "LuauExpressionService",
        "LuauScriptAnalyzerService", "MLModelDeliveryService", "MLService",
        "MarketplaceService", "MatchmakingService", "MaterialGenerationService",
        "MaterialService", "MemStorageService", "MemoryStoreService", "MeshContentProvider",
        "MessageBusService", "MessagingService", "MetaBreakpointManager",
        "MicroProfilerService", "ModerationService", "MouseService", "NetworkClient",
        "NetworkServer", "NetworkSettings", "NonReplicatedCSGDictionaryService",
        "NotificationService", "OmniRecommendationsService", "OpenCloudService",
        "PackageService", "PackageUIService", "Packages", "PartyEmulatorService",
        "PatchBundlerFileWatch", "PathfindingService", "PerformanceControlService",
        "PermissionsService", "PhysicsService", "PhysicsSettings", "PinShortcutService",
        "PlaceAssetIdsService", "PlaceStatsService", "PlacesService",
        "PlatformCloudStorageService", "PlatformFriendsService", "PlatformLibraries",
        "PlayerDataService", "PlayerEmulatorService", "PlayerHydrationService",
        "PlayerViewService", "Players", "PluginConnectionService", "PluginDebugService",
        "PluginGuiService", "PluginManagementService", "PluginPolicyService", "PointsService",
        "PolicyService", "PopLatencyService", "Preloaded", "ProceduralBehaviorSchedulerService",
        "ProcessInstancePhysicsService", "ProximityPromptService", "PublishService",
        "RbxAnalyticsService", "RecommendationService", "ReflectionService",
        "RemoteCommandService", "RemoteCursorService", "RemoteDebuggerServer", "RenderSettings",
        "ReplicatedFirst", "ReplicatedStorage", "RequestOrchestratorService",
        "RibbonNotificationService", "RobloxPluginGuiService", "RobloxReplicatedStorage",
        "RobloxServerStorage", "RolloutValidationService", "RomarkRbxAnalyticsService",
        "RomarkService", "RtMessagingService", "RunService", "RuntimeContentService",
        "RuntimeScriptService", "SafetyService", "SceneAnalysisService", "ScriptChangeService",
        "ScriptCloneWatcher", "ScriptCloneWatcherHelper", "ScriptCommitService",
        "ScriptContext", "ScriptDebuggerService", "ScriptEditorService",
        "ScriptProfilerService", "ScriptRegistrationService", "ScriptScannerService",
        "ScriptService", "Selection", "SelectionHighlightManager", "SerializationService",
        "ServerScriptService", "ServerStorage", "ServiceVisibilityService",
        "SessionCheckService", "SessionService", "SharedTableRegistry",
        "SlimAnimationReplicationService", "SlimContentProvider", "SlimDebugSettings",
        "SlimReplicationService", "SlimService", "SmoothVoxelsUpgraderService",
        "SnippetService", "SocialService", "SolidModelContentProvider", "SoundService",
        "SoundShimService", "SpawnerService", "StartPageService", "StarterGui", "StarterPack",
        "StarterPlayer", "StartupMessageService", "Stats", "StopWatchReporter", "Studio",
        "StudioAssetService", "StudioCameraService", "StudioCaptureService", "StudioData",
        "StudioDeviceEmulatorService", "StudioDeviceSimulatorService", "StudioPublishService",
        "StudioScriptDebugEventListener", "StudioSdkService", "StudioService",
        "StudioTestService", "StudioUserService", "StudioWidgetsService", "StylingService",
        "SystemThemeService", "TaskScheduler", "TeamCreateData", "TeamCreatePublishService",
        "TeamCreateService", "Teams", "TelemetryService", "TeleportService",
        "TemporaryCageMeshProvider", "TemporaryScriptService", "TestService", "TextBoxService",
        "TextChatService", "TextService", "TextureGenerationService", "ThirdPartyUserService",
        "TimerService", "ToastNotificationService", "TouchInputService", "TraceRouteService",
        "TracerService", "TutorialService", "TweenService", "UGCAvatarService",
        "UGCValidationService", "UIDragDetectorService", "UniqueIdLookupService",
        "UnvalidatedAssetService", "UserGameSettings", "UserInputService", "UserService",
        "UserStorageService", "VRService", "VRStatusService", "VersionControlService",
        "VideoCaptureService", "VideoScreenCaptureService", "VideoService",
        "VirtualInputManager", "VirtualUser", "VisibilityCheckDispatcher", "Visit",
        "VisualizationModeService", "VoiceChatInternal", "VoiceChatService", "WebSocketService",
        "WebViewService", "WindowProtocolService", "Workspace", "WrapDeformMeshProvider",
    };
    return names;
}

// Whether game:GetService(name) resolves on Roblox.
inline bool isService(std::string_view name)
{
    return services().count(name) != 0;
}

}  // namespace customluau::robloxclasses
