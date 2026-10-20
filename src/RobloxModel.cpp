#include "RobloxModel.hpp"

#include "RobloxClassTable.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <limits>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <type_traits>
#include <unordered_set>

namespace roblox
{
namespace
{
std::string lower(std::string_view text)
{
    std::string result(text);
    std::transform(result.begin(), result.end(), result.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return result;
}

bool equalsIgnoreCase(std::string_view left, std::string_view right)
{
    return lower(left) == lower(right);
}

const std::unordered_map<std::string, std::string>& inheritance()
{
    static const std::unordered_map<std::string, std::string> values = {
        {"DataModel", "ServiceProvider"},
        {"ServiceProvider", "Instance"},
        {"Workspace", "WorldRoot"},
        {"WorldRoot", "Model"},
        {"Model", "PVInstance"},
        {"PVInstance", "Instance"},
        {"Folder", "Instance"},
        {"Actor", "Model"},

        // The Light branch was absent, so PointLight:IsA("Light") answered FALSE
        // where a client answers true -- a guest-visible difference, not just an
        // internal one, and these samples fingerprint their environment by
        // exactly this kind of query.
        {"Light", "Instance"},
        {"PointLight", "Light"},
        {"SpotLight", "Light"},
        {"SurfaceLight", "Light"},

        // *** Object IS THE ROOT, AND EVERY CLASS REACHES IT. *** The dump
        // marks Object's own superclass "<<<ROOT>>>" and puts Instance under
        // it, so a client answers IsA("Object") true for everything. This host
        // stopped at Instance and answered false 351 times -- uniform across
        // every class, which is what a single missing root edge looks like.
        //
        // The host already serves Object's OWN members (isA, className,
        // Changed, GetPropertyChangedSignal), so denying the class they are
        // declared on was incoherent rather than conservative.
        //
        // Signal and method scoping are unaffected: `Changed` is scoped to
        // Instance, which is strictly narrower than Object, and every
        // scriptable object is an Instance.
        //
        // DUMP-DERIVED, NOT CAPTURED -- no probe has read IsA("Object") off a
        // real client. A capture answering false would overturn it.
        {"Instance", "Object"},

        {"BasePart", "PVInstance"},
        {"Part", "FormFactorPart"},
        {"MeshPart", "TriangleMeshPart"},
        {"UnionOperation", "PartOperation"},
        {"NegateOperation", "PartOperation"},
        {"PartOperation", "TriangleMeshPart"},
        {"SpawnLocation", "Part"},
        {"Seat", "Part"},
        {"VehicleSeat", "BasePart"},
        {"TrussPart", "BasePart"},
        {"WedgePart", "FormFactorPart"},
        // The dump puts CornerWedgePart directly under BasePart, NOT under
        // Part: it never passes through FormFactorPart. Claiming Part gave it
        // that whole surface, and `CornerWedgePart:IsA("Part")` answered true
        // where a client answers false. Found by the NEGATIVE half of the IsA
        // audit, which did not exist until 2026-08-31 -- the old audit only
        // checked that true relationships hold, never that false ones fail.
        {"CornerWedgePart", "BasePart"},
        {"FormFactorPart", "BasePart"},
        {"Terrain", "BasePart"},

        {"Attachment", "Instance"},
        {"Bone", "Attachment"},
        {"Constraint", "Instance"},
        // WeldConstraint is NOT a Constraint in the dump -- it descends
        // straight from Instance, and carries its own Part0/Part1/Enabled
        // rather than Constraint's Attachment0/Attachment1. Same negative-half
        // find as CornerWedgePart above.
        {"WeldConstraint", "Instance"},
        {"HingeConstraint", "Constraint"},
        {"BallSocketConstraint", "Constraint"},
        {"RopeConstraint", "Constraint"},
        {"RodConstraint", "Constraint"},
        {"SpringConstraint", "Constraint"},
        {"AlignPosition", "Constraint"},
        {"AlignOrientation", "Constraint"},
        {"JointInstance", "Instance"},
        {"Weld", "JointInstance"},
        {"Motor", "JointInstance"},
        {"Motor6D", "Motor"},
        {"Snap", "JointInstance"},

        {"LuaSourceContainer", "Instance"},
        {"BaseScript", "LuaSourceContainer"},
        {"Script", "BaseScript"},
        {"LocalScript", "Script"},
        {"ModuleScript", "LuaSourceContainer"},

        {"LayerCollector", "GuiBase2d"},
        {"ScreenGui", "LayerCollector"},
        {"SurfaceGui", "SurfaceGuiBase"},
        {"BillboardGui", "LayerCollector"},
        {"GuiBase2d", "GuiBase"},
        // *** PATH2D IS A GuiBase, NOT A GuiBase2d. *** GuiBase2d is its
        // SIBLING -- both descend from GuiBase -- so claiming it handed Path2D
        // the entire GuiBase2d surface: AbsolutePosition/Rotation/Size,
        // AutoLocalize, Localize, RootLocalizationTable, the four
        // SelectionBehaviour properties, SelectionGroup and SelectionChanged.
        // A real client refuses every one of them on a Path2D.
        //
        // The comment that stood here justified the edge with "it carries the
        // Absolute members". The dump says otherwise: Path2D declares 23
        // members of its own and not one of them is an Absolute -- those belong
        // to GuiBase2d. The claim was never sourced to a capture, and the
        // reasoning it gave is contradicted by the dump it should have come
        // from. Its actual point -- that Path2D is not a GuiObject and has no
        // Size/Position/BackgroundColor3 -- is satisfied by GuiBase, and more
        // exactly, since GuiBase declares nothing at all.
        //
        // Caught by Path2D.SelectionChanged answering in the widened event
        // audit (99,612 reads across 372 classes; the previous one covered 18
        // classes and could not see it).
        {"Path2D", "GuiBase"},
        {"GuiObject", "GuiBase2d"},
        {"Frame", "GuiObject"},
        {"ScrollingFrame", "GuiObject"},
        {"CanvasGroup", "GuiObject"},
        {"GuiButton", "GuiObject"},
        {"TextButton", "GuiButton"},
        {"ImageButton", "GuiButton"},
        {"TextLabel", "GuiLabel"},
        {"TextBox", "GuiObject"},
        {"ImageLabel", "GuiLabel"},
        {"ViewportFrame", "GuiObject"},
        {"VideoFrame", "GuiObject"},
        {"UIComponent", "UIBase"},
        {"UIListLayout", "UIGridStyleLayout"},
        {"UIGridLayout", "UIGridStyleLayout"},
        {"UIPageLayout", "UIGridStyleLayout"},
        {"UITableLayout", "UIGridStyleLayout"},
        {"UIGridStyleLayout", "UILayout"},
        {"UIPadding", "UIComponent"},
        {"UICorner", "UIComponent"},
        {"UIStroke", "UIComponent"},
        {"UIScale", "UIComponent"},
        {"UIAspectRatioConstraint", "UIConstraint"},
        {"UISizeConstraint", "UIConstraint"},
        {"UITextSizeConstraint", "UIConstraint"},
        {"UIGradient", "UIComponent"},

        {"ValueBase", "Instance"},
        {"BoolValue", "ValueBase"},
        {"IntValue", "ValueBase"},
        {"NumberValue", "ValueBase"},
        {"StringValue", "ValueBase"},
        {"ObjectValue", "ValueBase"},
        {"Vector3Value", "ValueBase"},
        {"CFrameValue", "ValueBase"},
        {"Color3Value", "ValueBase"},
        {"BrickColorValue", "ValueBase"},

        {"Camera", "PVInstance"},
        {"Humanoid", "Instance"},
        {"Animator", "Instance"},
        {"Animation", "Instance"},
        {"AnimationTrack", "Instance"},
        {"Sound", "Instance"},
        {"Decal", "FaceInstance"},
        {"Texture", "Decal"},
        {"FaceInstance", "Instance"},
        {"SpecialMesh", "FileMesh"},
        {"FileMesh", "DataModelMesh"},
        {"DataModelMesh", "Instance"},
        {"ClickDetector", "Instance"},
        {"ProximityPrompt", "Instance"},
        {"TouchTransmitter", "Instance"},
        {"ParticleEmitter", "Instance"},
        {"Beam", "Instance"},
        {"Trail", "Instance"},
        {"Highlight", "Instance"},
        {"SelectionBox", "InstanceAdornment"},
        {"SelectionSphere", "PVAdornment"},

        {"Backpack", "Instance"},
        {"PlayerScripts", "Instance"},
        {"Tool", "BackpackItem"},
        {"HopperBin", "BackpackItem"},
        {"BackpackItem", "Model"},
        {"Player", "Instance"},
        {"Team", "Instance"},

        {"Tween", "TweenBase"},
        {"RBXScriptConnection", "Instance"},

        {"Service", "Instance"},
        {"Players", "Service"},
        {"ReplicatedStorage", "Service"},
        {"ReplicatedFirst", "Service"},
        {"ServerStorage", "Service"},
        {"ServerScriptService", "Service"},
        // StarterGui is a BasePlayerGui, exactly as PlayerGui and CoreGui below
        // are -- the dump puts all three under it. It was given the synthetic
        // "Service" base instead and answered false to IsA("BasePlayerGui")
        // while its two siblings answered true.
        //
        // The trade is real and worth stating: this map has ONE parent per
        // class, so pointing StarterGui at its true parent gives up the
        // synthetic "Service" base, and StarterGui:IsA("Service") now answers
        // false. That matches CoreGui and Workspace, which already did, and it
        // matches a real CLIENT, which answers false for every one of them --
        // the dump has no "Service" class at all. The `true` answers elsewhere
        // are a deliberate host deviation, not the reference behaviour.
        {"StarterGui", "BasePlayerGui"},
        {"StarterPlayer", "Service"},
        {"Lighting", "Service"},
        {"SoundService", "Service"},
        {"TweenService", "Service"},
        {"RunService", "Service"},
        {"UserInputService", "Service"},
        {"ContextActionService", "Service"},
        {"HttpService", "Service"},
        {"EncodingService", "Service"},
        {"CollectionService", "Service"},
        {"Debris", "Service"},
        {"MarketplaceService", "Service"},
        {"Teams", "Service"},
        {"TextService", "Service"},
        {"GuiService", "Service"},
        {"BasePlayerGui", "Instance"},
        {"PlayerGui", "BasePlayerGui"},
        {"CoreGui", "BasePlayerGui"},
        {"Stats", "Service"},
        {"PluginManager", "Instance"},
        {"GlobalSettings", "GenericSettings"},
        {"UserSettings", "GenericSettings"},
        {"Plugin", "Instance"},
        {"TestService", "Service"},
        {"InsertService", "Service"},
        {"LocalizationService", "Service"},
        {"TeleportService", "Service"},
        {"PathfindingService", "Service"},
        {"PhysicsService", "Service"},
        {"BadgeService", "Service"},
        {"Chat", "Service"},
        {"MaterialService", "Service"},
        {"MemoryStoreService", "Service"},
        {"MessagingService", "Service"},
        {"PolicyService", "Service"},
        {"ProximityPromptService", "Service"},
        {"VRService", "Service"},
        {"VoiceChatService", "Service"},

        // Every service in the Roblox API dump, with its real base class, plus
        // the classes they inherit through. getService already creates any name on
        // demand; without these an unknown service had no ancestry, so IsA answered
        // false for everything including Instance.

        {"AccountService", "Instance"},
        {"AchievementService", "Instance"},
        {"ActivityHistoryEventService", "Instance"},
        {"AdService", "Instance"},
        {"AnalyticsService", "Instance"},
        {"AnimationClipProvider", "Instance"},
        {"AnimationFromVideoCreatorService", "Instance"},
        {"AnimationFromVideoCreatorStudioService", "Instance"},
        {"AnnotationsService", "Instance"},
        {"AppAgeSignalsService", "Instance"},
        {"AppLifecycleObserverService", "Instance"},
        {"AppRatingPromptService", "Instance"},
        {"AppStorageService", "LocalStorageService"},
        {"AppUpdateService", "Instance"},
        {"AssetCounterService", "Instance"},
        {"AssetDeliveryProxy", "Instance"},
        {"AssetImportService", "Instance"},
        {"AssetManagerService", "Instance"},
        {"AssetQualityService", "Instance"},
        {"AssetService", "Instance"},
        {"AudioFocusService", "Instance"},
        {"AvatarChatService", "Instance"},
        {"AvatarCreationService", "Instance"},
        {"AvatarEditorService", "Instance"},
        {"AvatarImportService", "Instance"},
        {"AvatarSettings", "Instance"},
        {"BranchService", "Instance"},
        {"BrowserService", "Instance"},
        {"BugReporterService", "Instance"},
        {"BulkImportService", "Instance"},
        {"CSGDictionaryService", "FlyweightService"},
        {"CacheableContentProvider", "Instance"},
        {"CalloutService", "Instance"},
        {"CaptureService", "Instance"},
        {"ChangeHistoryService", "Instance"},
        {"ChangeHistoryStreamingService", "Instance"},
        {"ClientStorageService", "Instance"},
        {"CloudCRUDService", "Instance"},
        {"CloudExecutionService", "Instance"},
        {"ClusterPacketCache", "Instance"},
        {"CollaboratorsService", "Instance"},
        {"CommerceService", "Instance"},
        {"ConfigService", "Instance"},
        {"ConfigureServerService", "Instance"},
        {"ConnectivityService", "Instance"},
        {"ContentProvider", "Instance"},
        {"ControllerService", "Instance"},
        {"CookiesService", "Instance"},
        {"CoreGuiConfiguration", "Instance"},
        {"CorePackages", "Instance"},
        {"CoreScriptDebuggingManagerHelper", "Instance"},
        {"CoreScriptSyncService", "Instance"},
        {"CreationDBService", "Instance"},
        {"CreatorStoreService", "Instance"},
        {"CrossDMScriptChangeListener", "Instance"},
        {"DataModelPatchService", "Instance"},
        {"DataStoreService", "Instance"},
        {"DebugSettings", "Instance"},
        {"DebuggablePluginWatcher", "Instance"},
        {"DebuggerConnectionManager", "Instance"},
        {"DebuggerManager", "Instance"},
        {"DebuggerUIService", "Instance"},
        {"DeferredAssetManagerService", "Instance"},
        {"DesignFoundationsService", "Instance"},
        {"DeviceDisplayService", "Instance"},
        {"DeviceIdService", "Instance"},
        {"DraftsService", "Instance"},
        {"DraggerService", "Instance"},
        {"EditableService", "Instance"},
        {"EditorSourceService", "Instance"},
        {"EventIngestService", "Instance"},
        {"ExampleV2Service", "Instance"},
        {"ExperienceAuthService", "Instance"},
        {"ExperienceNotificationService", "Instance"},
        {"ExperienceService", "Instance"},
        {"ExperienceStateCaptureService", "Instance"},
        {"ExperienceStateRecordingService", "Instance"},
        {"ExplorerServiceVisibilityService", "Instance"},
        {"FaceAnimatorService", "Instance"},
        {"FacialAgeEstimationService", "Instance"},
        {"FacialAnimationRecordingService", "Instance"},
        {"FacialAnimationStreamingServiceV2", "Instance"},
        {"FeatureRestrictionManager", "Instance"},
        {"FileManagerService", "Instance"},
        {"FileSyncReplicationService", "Instance"},
        {"FlagStandService", "Instance"},
        {"FlyweightService", "Instance"},
        {"FriendService", "Instance"},
        {"GamePassService", "Instance"},
        {"GameSettings", "Instance"},
        {"GamepadService", "Instance"},
        {"GenerationService", "Instance"},
        {"GenericChallengeService", "Instance"},
        {"Geometry", "Instance"},
        {"GeometryService", "Instance"},
        {"GongService", "Instance"},
        {"GroupService", "Instance"},
        {"GuidRegistryService", "Instance"},
        {"HSRDataContentProvider", "CacheableContentProvider"},
        {"HapticService", "Instance"},
        {"HarmonyService", "Instance"},
        {"HeapProfilerService", "Instance"},
        {"HeatmapQueryService", "Instance"},
        {"HeatmapService", "Instance"},
        {"HeightmapImporterService", "Instance"},
        {"Hopper", "Instance"},
        {"HttpRbxApiService", "Instance"},
        {"ILegacyStudioBridge", "Instance"},
        {"IXPService", "Instance"},
        {"ImageScreenCaptureService", "Instance"},
        {"IncrementalPatchBuilder", "Instance"},
        {"InstanceExtensionsService", "Instance"},
        {"InstanceFileSyncService", "Instance"},
        {"IntentService", "Instance"},
        {"InternalMessagingService", "Instance"},
        {"InternalMessagingServiceVerifier", "Instance"},
        {"JointsService", "Instance"},
        {"KeyboardService", "Instance"},
        {"KeyframeSequenceProvider", "Instance"},
        {"LanguageService", "Instance"},
        {"LegacyStudioBridge", "ILegacyStudioBridge"},
        {"LinkingService", "Instance"},
        {"LiveScriptingService", "Instance"},
        {"LiveSyncService", "Instance"},
        {"LocalStorageService", "Instance"},
        {"LodDataService", "Instance"},
        {"LogReporterService", "Instance"},
        {"LogService", "Instance"},
        {"LoginService", "Instance"},
        {"LuaSettings", "Instance"},
        {"LuaWebService", "Instance"},
        {"LuauExpressionService", "Instance"},
        {"LuauScriptAnalyzerService", "Instance"},
        {"MLModelDeliveryService", "Instance"},
        {"MLService", "Instance"},
        {"MatchmakingService", "Instance"},
        {"MaterialGenerationService", "Instance"},
        {"MemStorageService", "Instance"},
        {"MeshContentProvider", "CacheableContentProvider"},
        {"MessageBusService", "Instance"},
        {"MetaBreakpointManager", "Instance"},
        {"MicroProfilerService", "Instance"},
        {"ModerationService", "Instance"},
        {"MouseService", "Instance"},
        {"NetworkClient", "NetworkPeer"},
        {"NetworkPeer", "Instance"},
        {"NetworkServer", "NetworkPeer"},
        {"NetworkSettings", "Instance"},
        {"NonReplicatedCSGDictionaryService", "FlyweightService"},
        {"NotificationService", "Instance"},
        {"OmniRecommendationsService", "Instance"},
        {"OpenCloudService", "Instance"},
        {"PackageService", "Instance"},
        {"PackageUIService", "Instance"},
        {"Packages", "Instance"},
        {"PartyEmulatorService", "Instance"},
        {"PatchBundlerFileWatch", "Instance"},
        {"PerformanceControlService", "Instance"},
        {"PermissionsService", "Instance"},
        {"PhysicsSettings", "Instance"},
        {"PinShortcutService", "Instance"},
        {"PlaceAssetIdsService", "Instance"},
        {"PlaceStatsService", "Instance"},
        {"PlacesService", "Instance"},
        {"PlatformCloudStorageService", "Instance"},
        {"PlatformFriendsService", "Instance"},
        {"PlatformLibraries", "Instance"},
        {"PlayerDataService", "Instance"},
        {"PlayerEmulatorService", "Instance"},
        {"PlayerHydrationService", "Instance"},
        {"PlayerViewService", "Instance"},
        {"PluginConnectionService", "Instance"},
        {"PluginDebugService", "Instance"},
        {"PluginGuiService", "Instance"},
        {"PluginManagementService", "Instance"},
        {"PluginPolicyService", "Instance"},
        {"PointsService", "Instance"},
        {"PopLatencyService", "Instance"},
        {"Preloaded", "Instance"},
        {"ProceduralBehaviorSchedulerService", "Instance"},
        {"ProcessInstancePhysicsService", "Instance"},
        {"PublishService", "Instance"},
        {"RbxAnalyticsService", "Instance"},
        {"RecommendationService", "Instance"},
        {"ReflectionService", "Instance"},
        {"RemoteCommandService", "Instance"},
        {"RemoteCursorService", "Instance"},
        {"RemoteDebuggerServer", "Instance"},
        {"RenderSettings", "Instance"},
        {"RequestOrchestratorService", "Instance"},
        {"RibbonNotificationService", "Instance"},
        {"RobloxPluginGuiService", "Instance"},
        {"RobloxReplicatedStorage", "Instance"},
        {"RobloxServerStorage", "Instance"},
        {"RolloutValidationService", "Instance"},
        {"RomarkRbxAnalyticsService", "Instance"},
        {"RomarkService", "Instance"},
        {"RtMessagingService", "Instance"},
        {"RuntimeContentService", "Instance"},
        {"RuntimeScriptService", "Instance"},
        {"SafetyService", "Instance"},
        {"SceneAnalysisService", "Instance"},
        {"ScriptChangeService", "Instance"},
        {"ScriptCloneWatcher", "Instance"},
        {"ScriptCloneWatcherHelper", "Instance"},
        {"ScriptCommitService", "Instance"},
        {"ScriptContext", "Instance"},
        {"ScriptDebuggerService", "Instance"},
        {"ScriptEditorService", "Instance"},
        {"ScriptProfilerService", "Instance"},
        {"ScriptRegistrationService", "Instance"},
        {"ScriptScannerService", "Instance"},
        {"ScriptService", "Instance"},
        {"Selection", "Instance"},
        {"SelectionHighlightManager", "Instance"},
        {"SerializationService", "Instance"},
        {"ServiceVisibilityService", "Instance"},
        {"SessionCheckService", "Instance"},
        {"SessionService", "Instance"},
        {"SharedTableRegistry", "Instance"},
        {"SlimAnimationReplicationService", "Instance"},
        {"SlimContentProvider", "CacheableContentProvider"},
        {"SlimDebugSettings", "Instance"},
        {"SlimReplicationService", "Instance"},
        {"SlimService", "Instance"},
        {"SmoothVoxelsUpgraderService", "Instance"},
        {"SnippetService", "Instance"},
        {"SocialService", "Instance"},
        {"SolidModelContentProvider", "CacheableContentProvider"},
        {"SoundShimService", "Instance"},
        {"SpawnerService", "Instance"},
        {"StartPageService", "Instance"},
        {"StarterPack", "Instance"},
        // StarterPlayer's two permanent children. Note the second edge:
        // StarterCharacterScripts derives from StarterPlayerScripts, NOT from
        // Instance -- measured with IsA on a real client (studio-harness
        // SPCLASS1), because it is exactly the inheritance edge that reads as
        // obvious and is wrong. Neither is in the creatable allow-list, so
        // Instance.new still refuses both, as a client does.
        {"StarterPlayerScripts", "Instance"},
        {"StarterCharacterScripts", "StarterPlayerScripts"},
        {"StartupMessageService", "Instance"},
        {"StopWatchReporter", "Instance"},
        {"Studio", "Instance"},
        {"StudioAssetService", "Instance"},
        {"StudioCameraService", "Instance"},
        {"StudioCaptureService", "Instance"},
        {"StudioData", "Instance"},
        {"StudioDeviceEmulatorService", "Instance"},
        {"StudioDeviceSimulatorService", "Instance"},
        {"StudioPublishService", "Instance"},
        {"StudioScriptDebugEventListener", "Instance"},
        {"StudioSdkService", "Instance"},
        {"StudioService", "Instance"},
        {"StudioTestService", "Instance"},
        {"StudioUserService", "Instance"},
        {"StudioWidgetsService", "Instance"},
        {"StylingService", "Instance"},
        {"SystemThemeService", "Instance"},
        {"TaskScheduler", "Instance"},
        {"TeamCreateData", "Instance"},
        {"TeamCreatePublishService", "Instance"},
        {"TeamCreateService", "Instance"},
        {"TelemetryService", "Instance"},
        {"TemporaryCageMeshProvider", "Instance"},
        {"TemporaryScriptService", "Instance"},
        {"TextBoxService", "Instance"},
        {"TextChatService", "Instance"},
        {"TextureGenerationService", "Instance"},
        {"ThirdPartyUserService", "Instance"},
        {"TimerService", "Instance"},
        {"ToastNotificationService", "Instance"},
        {"TouchInputService", "Instance"},
        {"TraceRouteService", "Instance"},
        {"TracerService", "Instance"},
        {"TutorialService", "Instance"},
        {"UGCAvatarService", "Instance"},
        {"UGCValidationService", "Instance"},
        {"UIDragDetectorService", "Instance"},
        {"UniqueIdLookupService", "Instance"},
        {"UnvalidatedAssetService", "Instance"},
        {"UserGameSettings", "Instance"},
        {"UserService", "Instance"},
        {"UserStorageService", "LocalStorageService"},
        {"VRStatusService", "Instance"},
        {"VersionControlService", "Instance"},
        {"VideoCaptureService", "Instance"},
        {"VideoScreenCaptureService", "Instance"},
        {"VideoService", "Instance"},
        {"VirtualInputManager", "Instance"},
        {"VirtualUser", "Instance"},
        {"VisibilityCheckDispatcher", "Instance"},
        {"Visit", "Instance"},
        {"VisualizationModeService", "Instance"},
        {"VoiceChatInternal", "Instance"},
        {"WebSocketService", "Instance"},
        {"WebViewService", "Instance"},
        {"WindowProtocolService", "Instance"},
        {"WrapDeformMeshProvider", "Instance"},
        // *** 18 SHORTCUT EDGES WERE ALSO REFINED. *** Several hand-written
        // edges skipped an intermediate class -- Part went straight to BasePart
        // where a client goes through FormFactorPart, ImageLabel straight to
        // GuiObject where a client goes through GuiLabel -- so IsA answered false
        // for the class in between. Each was replaced ONLY where the old parent is
        // still reachable through the new chain, so no IsA that answered true
        // before answers false now; it is a strict refinement.
        //
        // 40 conflicting edges were deliberately LEFT ALONE, because the old
        // parent is NOT reachable from the dump parent and swapping them would
        // remove a true answer. That set is mostly the synthetic "Service" base
        // this host inserts (Lighting, Players, Debris and the rest answer
        // IsA("Service"), which the dump has no concept of), plus Path2D, whose
        // edge is documented above as measured.
        // *** THE REST OF THE HIERARCHY, GENERATED from the API dump. ***
        // The 457 edges above are hand-written and several were MEASURED against a
        // real client; they are kept exactly as they are and are not overwritten
        // here, because at least one of them deliberately differs from the dump.
        //
        // These 431 were simply missing, and their absence was guest-visible: an
        // audit of every creatable class against its real ancestors found 259 of
        // 724 IsA relationships answering FALSE where a client answers true --
        // BodyVelocity:IsA("BodyMover"), BlurEffect:IsA("PostEffect"),
        // CharacterMesh:IsA("CharacterAppearance"), ChorusSoundEffect:IsA(
        // "SoundEffect") and so on. IsA is exactly what an anti-tamper sample
        // asks, so a false answer here is a direct tell.
        //
        // Regenerate with scratchpad/merge_inherit.py against a fresh dump; it
        // only ever ADDS, so a measured edge cannot be clobbered by a later run.
        {"Accessory", "Accoutrement"},
        {"AccessoryDescription", "Instance"},
        {"Accoutrement", "Instance"},
        {"AdGui", "SurfaceGuiBase"},
        {"AdPortal", "Instance"},
        {"AdvancedDragger", "Instance"},
        {"AirController", "ControllerBase"},
        {"AngularVelocity", "Constraint"},
        {"AnimationClip", "Instance"},
        {"AnimationConstraint", "Constraint"},
        {"AnimationController", "Instance"},
        {"AnimationGraphDefinition", "AnimationClip"},
        {"AnimationImportData", "BaseImportData"},
        {"AnimationNodeDefinition", "Instance"},
        {"AnimationRigData", "Instance"},
        {"AnimationStreamTrack", "Instance"},
        {"Annotation", "Instance"},
        {"ArcHandles", "HandlesBase"},
        {"AssetImportSession", "ImportSession"},
        {"AssetPatchSettings", "Instance"},
        {"AssetSoundEffect", "CustomSoundEffect"},
        {"Atmosphere", "Instance"},
        {"AtmosphereSensor", "SensorBase"},
        {"AudioAnalyzer", "Instance"},
        {"AudioChannelMixer", "Instance"},
        {"AudioChannelSplitter", "Instance"},
        {"AudioChorus", "Instance"},
        {"AudioCompressor", "Instance"},
        {"AudioDeviceInput", "Instance"},
        {"AudioDeviceOutput", "Instance"},
        {"AudioDistortion", "Instance"},
        {"AudioEcho", "Instance"},
        {"AudioEmitter", "Instance"},
        {"AudioEqualizer", "Instance"},
        {"AudioFader", "Instance"},
        {"AudioFilter", "Instance"},
        {"AudioFlanger", "Instance"},
        {"AudioGate", "Instance"},
        {"AudioLimiter", "Instance"},
        {"AudioListener", "Instance"},
        {"AudioPages", "Pages"},
        {"AudioPitchShifter", "Instance"},
        {"AudioPlayer", "Instance"},
        {"AudioRecorder", "Instance"},
        {"AudioReverb", "Instance"},
        {"AudioSearchParams", "Instance"},
        {"AudioSpeechToText", "Instance"},
        {"AudioTextToSpeech", "Instance"},
        {"AudioTremolo", "Instance"},
        {"AudioWindSynthesizer", "Instance"},
        {"AuroraScriptObject", "Instance"},
        {"AvatarAbilityRules", "Instance"},
        {"AvatarAccessoryRules", "Instance"},
        {"AvatarAnimationRules", "Instance"},
        {"AvatarBodyRules", "Instance"},
        {"AvatarClothingRules", "Instance"},
        {"AvatarCollisionRules", "Instance"},
        {"AvatarRules", "Instance"},
        {"BanHistoryPages", "Pages"},
        {"BaseCoreGuiConfiguration", "Instance"},
        {"BaseImportData", "Instance"},
        {"BaseRemoteEvent", "Instance"},
        {"BaseWrap", "Instance"},
        {"BevelMesh", "DataModelMesh"},
        {"BinaryStringValue", "ValueBase"},
        {"BindableEvent", "Instance"},
        {"BindableFunction", "Instance"},
        {"BlockMesh", "BevelMesh"},
        {"BloomEffect", "PostEffect"},
        {"BlurEffect", "PostEffect"},
        {"BodyAngularVelocity", "BodyMover"},
        {"BodyColors", "CharacterAppearance"},
        {"BodyForce", "BodyMover"},
        {"BodyGyro", "BodyMover"},
        {"BodyMover", "Instance"},
        {"BodyPartDescription", "Instance"},
        {"BodyPosition", "BodyMover"},
        {"BodyThrust", "BodyMover"},
        {"BodyVelocity", "BodyMover"},
        {"BoxHandleAdornment", "HandleAdornment"},
        {"Breakpoint", "Instance"},
        {"BubbleChatConfiguration", "TextChatConfigurations"},
        {"BubbleChatMessageProperties", "TextChatMessageProperties"},
        {"BuoyancySensor", "SensorBase"},
        {"CapturesPages", "Pages"},
        {"CapturesViewConfiguration", "BaseCoreGuiConfiguration"},
        {"CatalogPages", "Pages"},
        {"ChannelSelectorSoundEffect", "CustomSoundEffect"},
        {"ChannelTabsConfiguration", "TextChatConfigurations"},
        {"CharacterAppearance", "Instance"},
        {"CharacterMesh", "CharacterAppearance"},
        {"ChatInputBarConfiguration", "TextChatConfigurations"},
        {"ChatWindowConfiguration", "TextChatConfigurations"},
        {"ChatWindowMessageProperties", "TextChatMessageProperties"},
        {"ChorusSoundEffect", "SoundEffect"},
        {"ClientReplicator", "NetworkReplicator"},
        {"ClimbController", "ControllerBase"},
        {"Clothing", "CharacterAppearance"},
        {"CloudLocalizationTable", "LocalizationTable"},
        {"Clouds", "Instance"},
        {"Collaborator", "Instance"},
        {"ColorCorrectionEffect", "PostEffect"},
        {"ColorGradingEffect", "PostEffect"},
        {"CompositeValueCurve", "Instance"},
        {"CompressorSoundEffect", "SoundEffect"},
        {"ConeHandleAdornment", "HandleAdornment"},
        {"Configuration", "Instance"},
        {"Controller", "Instance"},
        {"ControllerBase", "Instance"},
        {"ControllerManager", "Instance"},
        {"ControllerPartSensor", "ControllerSensor"},
        {"ControllerSensor", "SensorBase"},
        {"CoreScript", "BaseScript"},
        {"CurveAnimation", "AnimationClip"},
        {"CustomEvent", "Instance"},
        {"CustomEventReceiver", "Instance"},
        {"CustomLog", "Instance"},
        {"CustomSoundEffect", "SoundEffect"},
        {"CylinderHandleAdornment", "HandleAdornment"},
        {"CylinderMesh", "BevelMesh"},
        {"CylindricalConstraint", "SlidingBallConstraint"},
        {"DataModelSession", "Instance"},
        {"DataStore", "GlobalDataStore"},
        {"DataStoreGetOptions", "Instance"},
        {"DataStoreIncrementOptions", "Instance"},
        {"DataStoreInfo", "Instance"},
        {"DataStoreKey", "Instance"},
        {"DataStoreKeyInfo", "Instance"},
        {"DataStoreKeyPages", "Pages"},
        {"DataStoreListingPages", "Pages"},
        {"DataStoreObjectVersionInfo", "Instance"},
        {"DataStoreOptions", "Instance"},
        {"DataStorePages", "Pages"},
        {"DataStoreSetOptions", "Instance"},
        {"DataStoreVersionPages", "Pages"},
        {"DebuggerBreakpoint", "Instance"},
        {"DebuggerConnection", "Instance"},
        {"DebuggerLuaResponse", "Instance"},
        {"DebuggerVariable", "Instance"},
        {"DebuggerWatch", "Instance"},
        {"DepthOfFieldEffect", "PostEffect"},
        {"Dialog", "Instance"},
        {"DialogChoice", "Instance"},
        {"DigitsRigDescription", "Instance"},
        {"DisplayWakeLock", "Instance"},
        {"DistortionSoundEffect", "SoundEffect"},
        {"DockWidgetPluginGui", "PluginGui"},
        {"DoubleConstrainedValue", "ValueBase"},
        {"DragDetector", "ClickDetector"},
        {"Dragger", "Instance"},
        {"DynamicRotate", "JointInstance"},
        {"EchoSoundEffect", "SoundEffect"},
        {"EqualizerSoundEffect", "SoundEffect"},
        {"EulerRotationCurve", "Instance"},
        {"ExperienceInviteOptions", "Instance"},
        {"ExplorerFilter", "Instance"},
        {"ExplorerFilterAutocompleter", "Instance"},
        {"Explosion", "Instance"},
        {"FaceControls", "Instance"},
        {"FacialAnimationStreamingServiceStats", "Instance"},
        {"FacialAnimationStreamingSubsessionStats", "Instance"},
        {"FacsImportData", "BaseImportData"},
        {"Feature", "Instance"},
        {"File", "Instance"},
        {"Fire", "Instance"},
        {"Flag", "Tool"},
        {"FlagStand", "Part"},
        {"FlangeSoundEffect", "SoundEffect"},
        {"FloatCurve", "Instance"},
        {"FloorWire", "GuiBase3d"},
        {"FluidForceSensor", "SensorBase"},
        {"ForceField", "Instance"},
        {"FriendPages", "Pages"},
        {"FunctionalTest", "Instance"},
        {"GeneratedFolder", "Folder"},
        {"GenericSettings", "ServiceProvider"},
        {"GetTextBoundsParams", "Instance"},
        {"GlobalDataStore", "Instance"},
        {"Glue", "JointInstance"},
        {"GroundController", "ControllerBase"},
        {"GroupImportData", "BaseImportData"},
        {"GuiBase", "Instance"},
        {"GuiBase3d", "GuiBase"},
        {"GuiLabel", "GuiObject"},
        {"GuiMain", "ScreenGui"},
        {"HandleAdornment", "PVAdornment"},
        {"Handles", "HandlesBase"},
        {"HandlesBase", "PartAdornment"},
        {"HapticEffect", "Instance"},
        {"Hat", "Accoutrement"},
        {"HiddenSurfaceRemovalAsset", "Instance"},
        {"Hint", "Message"},
        {"Hole", "Feature"},
        {"HttpRequest", "Instance"},
        {"HumanoidController", "Controller"},
        {"HumanoidDescription", "Instance"},
        {"HumanoidRigDescription", "Instance"},
        {"IKControl", "Instance"},
        {"ImageHandleAdornment", "HandleAdornment"},
        {"ImportSession", "Instance"},
        {"InputAction", "Instance"},
        {"InputActionLabel", "GuiObject"},
        {"InputBinding", "Instance"},
        {"InputContext", "Instance"},
        {"InputObject", "Instance"},
        {"InstanceAdornment", "GuiBase3d"},
        {"IntConstrainedValue", "ValueBase"},
        {"IntersectOperation", "PartOperation"},
        {"InventoryPages", "Pages"},
        {"JointImportData", "BaseImportData"},
        {"Keyframe", "Instance"},
        {"KeyframeMarker", "Instance"},
        {"KeyframeSequence", "AnimationClip"},
        {"LineForce", "Constraint"},
        {"LineHandleAdornment", "HandleAdornment"},
        {"LinearVelocity", "Constraint"},
        {"LocalDebuggerConnection", "DebuggerConnection"},
        {"LocalizationTable", "Instance"},
        {"LodDataEntity", "Instance"},
        {"MakeupDescription", "Instance"},
        {"ManualGlue", "ManualSurfaceJointInstance"},
        {"ManualSurfaceJointInstance", "JointInstance"},
        {"ManualWeld", "ManualSurfaceJointInstance"},
        {"MarkerCurve", "Instance"},
        {"MaterialImportData", "BaseImportData"},
        {"MaterialVariant", "Instance"},
        {"MemStorageConnection", "Instance"},
        {"MemoryStoreDistributedCounter", "Instance"},
        {"MemoryStoreHashMap", "Instance"},
        {"MemoryStoreHashMapPages", "Pages"},
        {"MemoryStoreQueue", "Instance"},
        {"MemoryStoreSortedMap", "Instance"},
        {"MeshImportData", "BaseImportData"},
        {"Message", "Instance"},
        {"MessageBusConnection", "Instance"},
        {"MetaBreakpoint", "Instance"},
        {"MetaBreakpointContext", "Instance"},
        {"MotorFeature", "Feature"},
        {"Mouse", "Instance"},
        {"MultipleDocumentInterfaceInstance", "Instance"},
        {"NetworkMarker", "Instance"},
        {"NetworkReplicator", "Instance"},
        {"NoCollisionConstraint", "Instance"},
        {"Noise", "Instance"},
        {"NumberPose", "PoseBase"},
        {"OpenCloudApiV1", "Instance"},
        {"OperationGraph", "Instance"},
        {"OrderedDataStore", "GlobalDataStore"},
        {"OutfitPages", "Pages"},
        {"PVAdornment", "GuiBase3d"},
        {"PackageLink", "Instance"},
        {"Pages", "Instance"},
        {"Pants", "Clothing"},
        {"ParabolaAdornment", "PVAdornment"},
        {"PartAdornment", "GuiBase3d"},
        {"PartOperationAsset", "Instance"},
        {"PatchMapping", "Instance"},
        {"Path", "Instance"},
        {"Path3D", "Instance"},
        {"PathfindingLink", "Instance"},
        {"PathfindingModifier", "Instance"},
        {"PausedState", "Instance"},
        {"PausedStateBreakpoint", "PausedState"},
        {"PausedStateException", "PausedState"},
        {"PitchShiftSoundEffect", "SoundEffect"},
        {"Plane", "PlaneConstraint"},
        {"PlaneConstraint", "Constraint"},
        {"Platform", "Part"},
        {"PlayerControlState", "Instance"},
        {"PlayerData", "Instance"},
        {"PlayerDataRecord", "Instance"},
        {"PlayerDataRecordConfig", "Instance"},
        {"PlayerListConfiguration", "BaseCoreGuiConfiguration"},
        {"PlayerMouse", "Mouse"},
        {"PluginAction", "Instance"},
        {"PluginCapabilities", "Instance"},
        {"PluginDragEvent", "Instance"},
        {"PluginGui", "LayerCollector"},
        {"PluginManagerInterface", "Instance"},
        {"PluginMenu", "Instance"},
        {"PluginMouse", "Mouse"},
        {"PluginToolbar", "Instance"},
        {"PluginToolbarButton", "Instance"},
        {"Pose", "PoseBase"},
        {"PoseBase", "Instance"},
        {"PostEffect", "Instance"},
        {"PrismaticConstraint", "SlidingBallConstraint"},
        {"ProceduralModel", "Model"},
        {"PyramidHandleAdornment", "HandleAdornment"},
        {"QWidgetPluginGui", "PluginGui"},
        {"RTAnimationTracker", "Instance"},
        {"RayValue", "ValueBase"},
        {"RealtimeMedia", "Instance"},
        {"RecommendationPages", "Pages"},
        {"ReflectionMetadata", "Instance"},
        {"ReflectionMetadataCallbacks", "Instance"},
        {"ReflectionMetadataClass", "ReflectionMetadataItem"},
        {"ReflectionMetadataClasses", "Instance"},
        {"ReflectionMetadataEnum", "ReflectionMetadataItem"},
        {"ReflectionMetadataEnumItem", "ReflectionMetadataItem"},
        {"ReflectionMetadataEnums", "Instance"},
        {"ReflectionMetadataEvents", "Instance"},
        {"ReflectionMetadataFunctions", "Instance"},
        {"ReflectionMetadataItem", "Instance"},
        {"ReflectionMetadataMember", "ReflectionMetadataItem"},
        {"ReflectionMetadataProperties", "Instance"},
        {"ReflectionMetadataYieldFunctions", "Instance"},
        {"RelativeGui", "GuiObject"},
        {"RemoteEvent", "BaseRemoteEvent"},
        {"RemoteFunction", "Instance"},
        {"RenderingTest", "Instance"},
        {"ReverbSoundEffect", "SoundEffect"},
        {"RigidConstraint", "Constraint"},
        {"RobloxSerializableInstance", "Instance"},
        {"RocketPropulsion", "BodyMover"},
        {"RolloutValidation", "Instance"},
        {"RootImportData", "BaseImportData"},
        {"Rotate", "JointInstance"},
        {"RotateP", "DynamicRotate"},
        {"RotateV", "DynamicRotate"},
        {"RotationCurve", "Instance"},
        {"RunningAverageItemDouble", "StatsItem"},
        {"RunningAverageItemInt", "StatsItem"},
        {"RunningAverageTimeIntervalItem", "StatsItem"},
        {"ScreenshotCapture", "Capture"},
        {"ScreenshotHud", "Instance"},
        {"ScriptBuilder", "Instance"},
        {"ScriptDebugger", "Instance"},
        {"ScriptDocument", "Instance"},
        {"ScriptRuntime", "Instance"},
        {"SelectionLasso", "GuiBase3d"},
        {"SelectionPartLasso", "SelectionLasso"},
        {"SelectionPointLasso", "SelectionLasso"},
        {"SelfViewConfiguration", "BaseCoreGuiConfiguration"},
        {"SensorBase", "Instance"},
        {"ServerReplicator", "NetworkReplicator"},
        {"Shirt", "Clothing"},
        {"ShirtGraphic", "CharacterAppearance"},
        {"SkateboardController", "Controller"},
        {"SkateboardPlatform", "Part"},
        {"Skin", "CharacterAppearance"},
        {"Sky", "Instance"},
        {"SlidingBallConstraint", "Constraint"},
        {"SlimAnimationDataEntity", "Instance"},
        {"Smoke", "Instance"},
        {"SoundEffect", "Instance"},
        {"SoundGroup", "Instance"},
        {"Sparkles", "Instance"},
        {"SphereHandleAdornment", "HandleAdornment"},
        {"StackFrame", "Instance"},
        {"StandalonePluginScripts", "Instance"},
        {"StandardPages", "Pages"},
        {"StarterGear", "Instance"},
        {"StateMachineDefinition", "Instance"},
        {"StateMachineTransitionDefinition", "Instance"},
        {"StatsItem", "Instance"},
        {"Status", "Model"},
        {"StudioAttachment", "Instance"},
        {"StudioCallout", "Instance"},
        {"StudioObjectBase", "Instance"},
        {"StudioScreenshotCapture", "Instance"},
        {"StudioTheme", "Instance"},
        {"StudioWidget", "StudioObjectBase"},
        {"StyleBase", "Instance"},
        {"StyleDerive", "Instance"},
        {"StyleLink", "Instance"},
        {"StyleQuery", "Instance"},
        {"StyleRule", "StyleBase"},
        {"StyleSheet", "StyleBase"},
        {"SunRaysEffect", "PostEffect"},
        {"SurfaceAppearance", "Instance"},
        {"SurfaceGuiBase", "LayerCollector"},
        {"SurfaceSelection", "PartAdornment"},
        {"SwimController", "ControllerBase"},
        {"SyncScriptBuilder", "ScriptBuilder"},
        {"TeleportAsyncResult", "Instance"},
        {"TeleportOptions", "Instance"},
        {"TerrainDetail", "Instance"},
        {"TerrainRegion", "Instance"},
        {"TestCase", "Instance"},
        {"TextChannel", "Instance"},
        {"TextChannelWindow", "GuiObject"},
        {"TextChatCommand", "Instance"},
        {"TextChatConfigurations", "Instance"},
        {"TextChatMessage", "Instance"},
        {"TextChatMessageProperties", "Instance"},
        {"TextFilterResult", "Instance"},
        {"TextFilterTranslatedResult", "Instance"},
        {"TextGenerator", "Instance"},
        {"TextSource", "Instance"},
        {"TextureGenerationPartGroup", "Instance"},
        {"TextureGenerationUnwrappingRequest", "Instance"},
        {"ThreadState", "Instance"},
        {"Torque", "Constraint"},
        {"TorsionSpringConstraint", "Constraint"},
        {"TotalCountTimeIntervalItem", "StatsItem"},
        {"TrackerLodController", "Instance"},
        {"TrackerStreamAnimation", "Instance"},
        {"Translator", "Instance"},
        {"TremoloSoundEffect", "SoundEffect"},
        {"TriangleMeshPart", "BasePart"},
        {"TweenBase", "Instance"},
        {"UIBase", "Instance"},
        {"UIConstraint", "UIComponent"},
        {"UIDragDetector", "UIComponent"},
        {"UIFlexItem", "UIComponent"},
        {"UILayout", "UIComponent"},
        {"UIShadow", "UIComponent"},
        {"UniversalConstraint", "Constraint"},
        {"UnreliableRemoteEvent", "BaseRemoteEvent"},
        {"ValueCurve", "Instance"},
        {"Vector3Curve", "Instance"},
        {"VectorForce", "Constraint"},
        {"VehicleController", "Controller"},
        {"VelocityMotor", "JointInstance"},
        {"VideoCapture", "Capture"},
        {"VideoDeviceInput", "Instance"},
        {"VideoDisplay", "GuiObject"},
        {"VideoPlayer", "Instance"},
        {"ViewportCamera", "Camera"},
        {"VisualizationMode", "Instance"},
        {"VisualizationModeCategory", "Instance"},
        {"WebSocketClient", "Instance"},
        {"Wire", "Instance"},
        {"WireframeHandleAdornment", "HandleAdornment"},
        {"WorkspaceAnnotation", "Annotation"},
        {"WorldModel", "WorldRoot"},
        {"WrapDeformer", "BaseWrap"},
        {"WrapLayer", "BaseWrap"},
        {"WrapTarget", "BaseWrap"},
        {"WrapTextureTransfer", "Instance"},
    };
    return values;
}

// Every name the inheritance table mentions, on either side of an edge. The
// values matter as much as the keys: Instance, BasePart, GuiObject and the rest
// are abstract and appear only as PARENTS, so a keys-only test would miss
// exactly the classes GetService has to answer nil for.
const std::unordered_set<std::string>& knownClassNames()
{
    static const std::unordered_set<std::string> names = [] {
        std::unordered_set<std::string> values;
        for (const auto& [child, parent] : inheritance())
        {
            values.insert(child);
            values.insert(parent);
        }
        return values;
    }();
    return names;
}

void appendDescendants(const std::shared_ptr<Instance>& instance, std::vector<std::shared_ptr<Instance>>& output)
{
    for (const std::shared_ptr<Instance>& child : instance->children())
    {
        output.push_back(child);
        appendDescendants(child, output);
    }
}

std::vector<std::shared_ptr<Instance>> ancestorChain(std::shared_ptr<Instance> instance)
{
    std::vector<std::shared_ptr<Instance>> output;
    while (instance)
    {
        output.push_back(instance);
        instance = instance->parent();
    }
    return output;
}

std::vector<std::string> splitPath(std::string_view path)
{
    std::string normalized(path);

    // Accept common command-line forms such as game:GetService("ReplicatedStorage").Folder.
    for (;;)
    {
        const std::size_t call = normalized.find(":GetService(");
        if (call == std::string::npos)
            break;
        const std::size_t quote = normalized.find_first_of("\"'", call + 12);
        if (quote == std::string::npos)
            break;
        const char quoteCharacter = normalized[quote];
        const std::size_t endQuote = normalized.find(quoteCharacter, quote + 1);
        const std::size_t close = endQuote == std::string::npos ? std::string::npos : normalized.find(')', endQuote + 1);
        if (endQuote == std::string::npos || close == std::string::npos)
            break;
        const std::string service = normalized.substr(quote + 1, endQuote - quote - 1);
        normalized.replace(call, close - call + 1, "." + service);
    }

    std::vector<std::string> parts;
    std::string current;
    bool quoted = false;
    char quoteCharacter = '\0';
    for (char character : normalized)
    {
        if ((character == '\'' || character == '\"'))
        {
            if (!quoted)
            {
                quoted = true;
                quoteCharacter = character;
                continue;
            }
            if (quoteCharacter == character)
            {
                quoted = false;
                continue;
            }
        }

        if (!quoted && (character == '.' || character == '/' || character == '\\'))
        {
            if (!current.empty())
            {
                parts.push_back(current);
                current.clear();
            }
        }
        else if (!std::isspace(static_cast<unsigned char>(character)) || quoted)
        {
            current.push_back(character);
        }
    }
    if (!current.empty())
        parts.push_back(current);
    return parts;
}
} // namespace

std::uint64_t Instance::id() const noexcept { return id_; }
const std::string& Instance::className() const noexcept { return className_; }
const std::string& Instance::name() const noexcept { return name_; }
bool Instance::destroyed() const noexcept { return destroyed_; }
bool Instance::archivable() const noexcept { return archivable_; }
std::shared_ptr<Instance> Instance::parent() const { return parent_.lock(); }
const std::vector<std::shared_ptr<Instance>>& Instance::children() const noexcept { return children_; }
const std::unordered_map<std::string, Value>& Instance::properties() const noexcept { return properties_; }
const std::unordered_map<std::string, Value>& Instance::attributes() const noexcept { return attributes_; }

namespace {
// *** NUMERIC PROPERTIES THAT CLAMP ON WRITE. *** 84 of them, every
// bound and every non-finite outcome READ OFF A LIVE CLIENT (probes
// CLAMPSWEEP / CLAMPEDGE2, 2026-08-31). This host stored whatever it was
// given, so 144 of 146 measured assignments came back wrong -- silently,
// since a stored-but-out-of-range number raises nothing.
//
// *** THE NON-FINITE CASES ARE NOT DERIVABLE FROM THE BOUNDS. *** They
// are stored per property because the client is not consistent about
// them, and assuming otherwise gets a third of them wrong:
//
//   AlignOrientation.MaxAngularVelocity  nan -> 0     (clamped to low)
//   Atmosphere.Density                   nan -> nan   (stored as-is)
//   AirController.MoveSpeedFactor        nan -> 1     (rejected; stays default)
//
// The third kind is the one that caught me out: the assignment is
// REJECTED and the property keeps its previous value, which reads as
// "clamped to the default" only because the probe used a fresh instance.
// An earlier probe reused one object per property and so could not tell
// a rejection from a clamp at all.
struct NumericClamp
{
    std::string_view className;
    std::string_view property;
    bool hasLow;
    double low;
    bool hasHigh;
    double high;
    double onNan;
    bool rejectsNan;      // true: the write is refused, value stands
    double onPosInf;
    bool rejectsPosInf;
    double onNegInf;
    bool rejectsNegInf;
};

inline constexpr double kInf = std::numeric_limits<double>::infinity();
inline const double kNan = std::numeric_limits<double>::quiet_NaN();

inline const NumericClamp kNumericClamps[] = {
    // *** SurfaceGui.PixelsPerStud, ADDED BY HAND. *** The generated sweep
    // above took only ONE property per class, so this one was never
    // measured by it -- and removing an earlier hand-written branch in
    // favour of the table therefore un-clamped it. Values from probe
    // CLAMPS: [1, 10000], inf -> 10000, -inf -> 1, and NaN is STORED.
    // The NaN reading is trustworthy even though that probe reused one
    // object, because a NaN result cannot be a leftover from any finite
    // assignment that preceded it.
    {"SurfaceGui", "PixelsPerStud", true, 1.0, true, 10000.0,
     kNan, false, 10000.0, false, 1.0, false},
    {"AirController", "BalanceMaxTorque", true, 0.0, false, 0.0, 10000.0, true, kInf, false, 0.0, false},
    {"AirController", "MoveSpeedFactor", true, 0.0, false, 0.0, 1.0, true, 1.0, true, 1.0, true},
    {"AlignOrientation", "MaxAngularVelocity", true, 0.0, false, 0.0, 0.0, false, kInf, true, 0.0, false},
    {"AlignPosition", "MaxForce", true, 0.0, false, 0.0, 0.0, false, kInf, false, 0.0, false},
    {"AngularVelocity", "MaxTorque", true, 0.0, false, 0.0, 0.0, true, kInf, false, 0.0, true},
    {"AnimationConstraint", "AngularDamping", true, 0.0, false, 0.0, 0.0, false, kInf, false, 0.0, false},
    {"Atmosphere", "Density", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, false},
    {"AudioChorus", "Depth", true, 0.0, true, 1.0, 0.44999998807907104, true, 1.0, false, 0.0, false},
    {"AudioCompressor", "Attack", true, 0.00009999999747378752, true, 0.5, 0.10000000149011612, true, 0.5, false, 0.00009999999747378752, false},
    {"AudioDeviceInput", "Volume", true, 0.0, true, 3.0, 1.0, true, 3.0, false, 0.0, false},
    {"AudioDistortion", "Level", true, 0.0, true, 1.0, 0.5, true, 1.0, false, 0.0, false},
    {"AudioEcho", "DelayTime", true, 0.0010000000474974513, true, 5.0, 1.0, true, 5.0, false, 0.0010000000474974513, false},
    {"AudioEqualizer", "HighGain", true, -80.0, true, 10.0, 0.0, true, 10.0, false, -80.0, false},
    {"AudioFader", "Volume", true, 0.0, true, 3.0, 1.0, true, 3.0, false, 0.0, false},
    {"AudioFilter", "Frequency", true, 20.0, true, 22000.0, 2000.0, true, 22000.0, false, 20.0, false},
    {"AudioFlanger", "Depth", true, 0.009999999776482582, true, 1.0, 0.44999998807907104, true, 1.0, false, 0.009999999776482582, false},
    {"AudioGate", "Attack", true, 0.0010000000474974513, true, 5.0, 0.009999999776482582, true, 5.0, false, 0.0010000000474974513, false},
    {"AudioLimiter", "MaxLevel", true, -12.0, true, 0.0, 0.0, true, 0.0, true, -12.0, false},
    {"AudioPitchShifter", "Pitch", true, 0.5, true, 2.0, 1.25, true, 2.0, false, 0.5, false},
    {"AudioPlayer", "PlaybackSpeed", true, 0.0, true, 20.0, 1.0, true, 20.0, false, 0.0, false},
    {"AudioReverb", "DecayRatio", true, 0.10000000149011612, true, 1.0, 0.5, true, 1.0, false, 0.10000000149011612, false},
    {"AudioTextToSpeech", "Pitch", true, -12.0, true, 12.0, 0.0, true, 12.0, false, -12.0, false},
    {"AudioTremolo", "Depth", true, 0.0, true, 1.0, 1.0, true, 1.0, true, 0.0, false},
    {"AudioWindSynthesizer", "Volume", true, 0.0, true, 3.0, 1.0, true, 3.0, false, 0.0, false},
    {"BallSocketConstraint", "Radius", true, 0.0, false, 0.0, 0.0, false, kInf, false, 0.0, false},
    {"Beam", "Brightness", true, 0.0, true, 10000.0, kNan, false, 10000.0, false, 0.0, false},
    {"BillboardGui", "Brightness", true, 0.0, true, 10000.0, kNan, false, 10000.0, false, 0.0, false},
    {"BoxHandleAdornment", "ZIndex", false, 0.0, true, -1000000000.0, -2147483648.0, false, -2147483648.0, false, -2147483648.0, false},
    {"Camera", "FieldOfView", true, 1.0, true, 120.0, 70.0, true, 120.0, false, 1.0, false},
    {"CanvasGroup", "GroupTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"ClimbController", "AccelerationTime", true, 0.0, false, 0.0, 0.0, true, 0.0, true, 0.0, true},
    {"Clouds", "Cover", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, false},
    {"ControllerManager", "BaseMoveSpeed", true, 0.0, false, 0.0, 16.0, true, 16.0, true, 16.0, true},
    {"ControllerPartSensor", "LadderSearchHeight", true, 0.0, false, 0.0, 0.0, false, kInf, false, 0.0, false},
    {"CylinderHandleAdornment", "Angle", true, 0.0, true, 360.0, kNan, false, 360.0, true, 0.0, false},
    {"CylindricalConstraint", "AngularResponsiveness", true, 5.0, true, 200.0, kNan, false, 200.0, false, 5.0, false},
    {"Decal", "EmissiveStrength", true, 0.0, false, 0.0, kNan, false, kInf, false, 0.0, false},
    {"DepthOfFieldEffect", "FarIntensity", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, false},
    {"DragDetector", "MaxDragAngle", true, -180.0, true, 180.0, kNan, false, 180.0, false, -180.0, false},
    {"Frame", "BorderSizePixel", true, 0.0, true, 100.0, 0.0, false, 0.0, false, 0.0, false},
    {"GetTextBoundsParams", "Size", true, 1.0, true, 100.0, -2147483648.0, false, 100.0, false, 1.0, false},
    {"GroundController", "AccelerationLean", true, 0.0, true, 1.0, 1.0, true, 1.0, true, 0.0, false},
    {"HapticEffect", "Radius", true, 0.10000000149011612, false, 0.0, 0.10000000149011612, false, kInf, false, 0.10000000149011612, false},
    {"HingeConstraint", "AngularResponsiveness", true, 5.0, true, 200.0, kNan, false, 200.0, false, 5.0, false},
    {"Humanoid", "HealthDisplayDistance", true, 0.0, false, 0.0, 0.0, false, kInf, false, 0.0, false},
    {"ImageButton", "ImageTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"ImageLabel", "ImageTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"InputActionLabel", "ImageTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"InputBinding", "PointerIndex", true, 0.0, true, 10.0, 0.0, true, 0.0, true, 0.0, true},
    {"MaterialVariant", "EmissiveStrength", true, 0.0, false, 0.0, kNan, false, kInf, false, 0.0, false},
    {"NegateOperation", "CollisionGroupId", true, -1.0, true, 31.0, -1.0, false, -1.0, false, -1.0, false},
    {"ParticleEmitter", "Brightness", true, 0.0, true, 10000.0, kNan, false, 10000.0, false, 0.0, false},
    {"Path2D", "Thickness", true, 0.0, true, 100.0, kNan, false, 100.0, false, 0.0, false},
    {"PointLight", "Brightness", true, 0.0, false, 0.0, kNan, false, kInf, false, 0.0, false},
    {"PointLight", "Range", true, 0.0, true, 120.0, kNan, false, 120.0, false, 0.0, false},
    {"ScrollingFrame", "ScrollBarImageTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"SkateboardPlatform", "Steer", true, -1.0, true, 1.0, -1.0, false, -1.0, false, -1.0, false},
    {"Sky", "MoonAngularSize", true, 0.0, true, 60.0, kNan, false, 60.0, false, 0.0, false},
    {"Sound", "PlaybackSpeed", true, 0.0, true, 20.0, 1.0, true, 20.0, false, 0.0, false},
    {"SoundGroup", "Volume", true, 0.0, true, 10.0, 0.5, true, 10.0, false, 0.0, false},
    {"SpotLight", "Angle", true, 0.0, true, 180.0, kNan, false, 180.0, false, 0.0, false},
    {"SpringConstraint", "Coils", true, 0.0, true, 8.0, kNan, false, 8.0, false, 0.0, false},
    {"SurfaceAppearance", "EmissiveStrength", true, 0.0, false, 0.0, kNan, false, kInf, false, 0.0, false},
    {"SurfaceGui", "Brightness", true, 0.0, true, 10000.0, kNan, false, 10000.0, false, 0.0, false},
    {"SurfaceLight", "Angle", true, 0.0, true, 180.0, kNan, false, 180.0, false, 0.0, false},
    {"SwimController", "AccelerationTime", true, 0.0, false, 0.0, 0.0, true, 0.0, true, 0.0, true},
    {"TerrainDetail", "EmissiveStrength", true, 0.0, false, 0.0, kNan, false, kInf, false, 0.0, false},
    {"TextBox", "LineHeight", true, 0.0, true, 3.0, kNan, false, 3.0, false, 0.0, false},
    {"TextButton", "LineHeight", true, 0.0, true, 3.0, kNan, false, 3.0, false, 0.0, false},
    {"TextLabel", "LineHeight", true, 0.0, true, 3.0, kNan, false, 3.0, false, 0.0, false},
    {"Texture", "Rotation", true, 0.0, true, 360.0, kNan, false, 360.0, false, 0.0, true},
    {"TorsionSpringConstraint", "Coils", true, 0.0, true, 8.0, kNan, false, 8.0, true, 0.0, false},
    {"Trail", "Brightness", true, 0.0, true, 10000.0, kNan, false, 10000.0, false, 0.0, false},
    {"UIPageLayout", "TweenTime", true, 0.009999999776482582, false, 0.0, 0.009999999776482582, false, kInf, false, 0.009999999776482582, false},
    {"UIScale", "Scale", true, 1.0000000116860974e-07, true, 1000.0, kNan, false, 1000.0, false, 1.0000000116860974e-07, false},
    {"UIShadow", "Transparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"UITextSizeConstraint", "MaxTextSize", true, 1.0, true, 100.0, 1.0, false, 1.0, false, 1.0, false},
    {"UniversalConstraint", "MaxAngle", true, -180.0, true, 180.0, kNan, false, 180.0, false, -180.0, false},
    {"VehicleSeat", "RootPriority", true, -127.0, true, 127.0, -127.0, false, -127.0, false, -127.0, false},
    {"VideoDisplay", "VideoTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"VideoFrame", "RollOffMaxDistance", true, 0.0, false, 0.0, 10000.0, true, 3.4028234663852886e+38, false, 0.0, false},
    {"VideoPlayer", "PlaybackSpeed", true, 0.0, true, 1.0, 1.0, true, 1.0, true, 0.0, false},
    {"ViewportFrame", "ImageTransparency", true, 0.0, true, 1.0, kNan, false, 1.0, false, 0.0, true},
    {"WireframeHandleAdornment", "Thickness", true, 0.0, false, 0.0, 1.0, true, 1.0, true, 1.0, true},
};
// Apply the measured clamp for one property. Returns false if the property has
// no clamp; sets `refused` when the client REFUSES the write outright, in which
// case the caller must leave the stored value alone.
[[nodiscard]] inline bool applyNumericClamp(
    const Instance& instance, std::string_view property, double& number,
    bool& refused)
{
    refused = false;
    for (const NumericClamp& row : kNumericClamps)
    {
        if (property != row.property || !instance.isA(std::string(row.className)))
            continue;
        if (std::isnan(number))
        {
            if (row.rejectsNan) { refused = true; return true; }
            number = row.onNan;
        }
        else if (std::isinf(number))
        {
            const bool positive = number > 0.0;
            if (positive ? row.rejectsPosInf : row.rejectsNegInf)
            {
                refused = true;
                return true;
            }
            number = positive ? row.onPosInf : row.onNegInf;
        }
        else
        {
            if (row.hasLow && number < row.low)
                number = row.low;
            if (row.hasHigh && number > row.high)
                number = row.high;
        }
        return true;
    }
    return false;
}

} // namespace

namespace { bool propertyIsFloat32(std::string_view name); }
// One class stores these as doubles rather than float32 -- see the definition.
namespace { bool classStoresDoubles(std::string_view className) noexcept; }

// *** THERE IS NO ARITHMETIC RULE FOR AN 8-BIT COLOUR DEFAULT. THE SAME k
// RESOLVES DIFFERENTLY ON DIFFERENT PROPERTIES. ***
//
// k/255 sits between two float32 neighbours for 126 of the 256 levels, and a
// client does not consistently pick either one. Measured, RBX_67:
//
//     k = 27   Frame.BorderColor3     0.105882354   the DIVIDED neighbour
//              TextButton.TextColor3  0.105882362   the RECIPROCAL neighbour
//     k = 53   splits the same way between the same two properties
//
// Identical input, different output, same client -- so no function of k can
// produce both. These are STORED CONSTANTS that happen to be near k/255, and
// different properties were authored through different paths.
//
// A rule was shipped here briefly (reciprocal-multiply, derived from three
// channels that happened to agree) and it REGRESSED Frame.BorderColor3 in the
// opposite direction -- the check that would have caught it is whether any k
// appears on both sides of the split, and it does.
//
// So the two helpers below do not encode a rule. They name WHICH representable
// neighbour a given property was MEASURED to have, keeping k visible instead of
// burying an opaque literal. *** Pick one per property from a capture, never by
// analogy with a nearby property. *** For a colour that has not been measured,
// divided is the safer default: it is what most of the surface agrees with.
namespace
{
double channel8Divided(double k)
{
    return static_cast<double>(static_cast<float>(k / 255.0));
}

double channel8Reciprocal(double k)
{
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    return r(r(k) * r(1.0 / 255.0));
}
} // namespace

Instance::Instance(DataModel* owner, std::uint64_t id, std::string className)
    : owner_(owner)
    , id_(id)
    , className_(std::move(className))
    , name_(className_)
{
    initializeDefaults();
}

void Instance::initializeDefaults()
{
    properties_["Name"] = name_;
    properties_["Archivable"] = true;

    // Path2D was a bare instance carrying only its ClassName: every documented
    // property was absent, so `path.Thickness` threw and the class was
    // indistinguishable from a Folder with a different name.
    if (className_ == "Path2D")
    {
        properties_["Closed"] = false;
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["Thickness"] = 1.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = std::int64_t{1};
        // *** FOUR Path2D MEMBERS ARE DELIBERATELY ABSENT, and the API dump
        // will tell you they exist. *** Check the SECURITY field, not the member
        // list: SelectedControlPoint, SelectedControlPointData, Transparency and
        // GetSegmentCount are all RobloxScriptSecurity, so a LocalScript -- which
        // is what this host is -- cannot reach them and a real client raises.
        //
        // Adding them because the dump lists them would answer where a client
        // raises, which is a tamper tell. Everything NOT security-tagged is
        // present: Closed, Color3, Thickness, Visible, ZIndex, all ten callable
        // methods, and ControlPointChanged.
        //
        // GetSegmentCount is the one loose end. Called, it raises the measured
        // capability error (RBX_17). INDEXED, this host says "not a valid member"
        // instead, and which of the two a client gives for a bare index is not
        // measured. A namecall does not index first, so the two paths genuinely
        // differ and reproducing one does not settle the other.
    }

    // SoundService carried no properties at all, so DistanceFactor -- which is
    // documented and which a sample read directly -- threw "not a valid member".
    // The neighbours are seeded at the same time for the same reason: they are
    // documented, they have known defaults, and adding them one report at a
    // time costs a round trip each.
    // Light sources and Lighting carried none of their own properties, so an
    // ordinary assignment -- light.Brightness = 1 -- raised "not a valid member"
    // where a client accepts it. Defaults from the API dump. Measured, RBX_64:
    // each reads back 1.1000000238418579 after being set to 1.1, i.e. float32.
    // Explicit names rather than classIsA(className_, "Light"): the generated
    // class table carries creatable and service names only, with no ancestry, so
    // the base-class form silently matched nothing.
    if (className_ == "PointLight" || className_ == "SpotLight"
        || className_ == "SurfaceLight")
    {
        properties_["Brightness"] = 1.0;
        properties_["Color"] = Color3{1.0, 1.0, 1.0};
        properties_["Enabled"] = true;
        properties_["Shadows"] = false;
        properties_["Range"] = (className_ == "SpotLight") ? 16.0 : 8.0;
        if (className_ == "SpotLight" || className_ == "SurfaceLight")
        {
            properties_["Angle"] = 90.0;
            properties_["Face"] = EnumValue{"NormalId", "Front", 5};
        }
    }
    if (className_ == "Lighting")
    {
        properties_["Brightness"] = 2.0;
        properties_["ClockTime"] = 14.0;
        properties_["Ambient"] = Color3{};
        properties_["OutdoorAmbient"] = Color3{0.5, 0.5, 0.5};
        properties_["GeographicLatitude"] = 45.0;
        properties_["TimeOfDay"] = std::string("14:00:00");
        properties_["GlobalShadows"] = true;
        properties_["FogEnd"] = 100000.0;
        properties_["FogStart"] = 0.0;
        properties_["FogColor"] = Color3{0.75294119119644, 0.75294119119644, 0.75294119119644};
        properties_["ExposureCompensation"] = 0.0;
        properties_["EnvironmentDiffuseScale"] = 0.0;
        properties_["EnvironmentSpecularScale"] = 0.0;
    }

    if (className_ == "SoundService")
    {
        properties_["DistanceFactor"] = 3.33;
        properties_["DopplerScale"] = 1.0;
        properties_["RolloffScale"] = 1.0;
        properties_["RespectFilteringEnabled"] = false;
        properties_["AmbientReverb"] = EnumValue{"ReverbType", "NoReverb", 0};
    }

    if (DataModel::classIsA(className_, "BasePart"))
    {
        properties_["Position"] = Vector3{};
        // 4 x 1.2 x 2, not 4 x 1 x 2. Measured, RBX_66: the Y is 1.2, which
        // is also the whole of the remaining Mass discrepancy -- volume 9.6
        // at density 0.7 gives 6.7200002670288086.
        properties_["Size"] = (className_ == "TrussPart") ? Vector3{2.0, 2.0, 2.0}
                                                          : Vector3{4.0, 1.2, 2.0};
        properties_["CFrame"] = CFrame{};
        // Medium stone grey as EXACT 8-BIT values, 163/162/165 over 255. The
        // rounded decimals 0.639/0.635/0.647 are close enough to look right
        // and wrong in every digit past the third. Measured, RBX_66.
        properties_["Color"] = Color3{channel8Divided(163.0), channel8Divided(162.0),
                                      channel8Divided(165.0)};
        properties_["Transparency"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Anchored"] = false;
        properties_["CanCollide"] = true;
        properties_["CanTouch"] = true;
        properties_["CanQuery"] = true;
        properties_["Material"] = EnumValue{"Material", "Plastic", 256};
        properties_["Reflectance"] = 0.0;
        // Legacy surface properties, still writable on a client.
        properties_["Friction"] = 0.3;
        properties_["Elasticity"] = 0.5;
        properties_["AssemblyLinearVelocity"] = Vector3{};
        properties_["AssemblyAngularVelocity"] = Vector3{};

        // Documented BasePart properties that were absent entirely. Reading one
        // used to answer nil; since unknown members now throw, absence became a
        // hard error on idioms as ordinary as `part.Orientation` and
        // `if part.Locked then`. Defaults follow the API dump.
        properties_["Orientation"] = Vector3{};
        properties_["Rotation"] = Vector3{};
        properties_["PivotOffset"] = CFrame{};
        properties_["ExtentsCFrame"] = CFrame{};
        properties_["ExtentsSize"] = Vector3{4.0, 1.2, 2.0};
        properties_["CenterOfMass"] = Vector3{};
        properties_["AssemblyCenterOfMass"] = Vector3{};
        // Recomputed by refreshMass() whenever Size or Material changes; this is
        // only the value for the default 4 x 1 x 2 Plastic part.
        properties_["Mass"] = 6.7200002670288086;
        properties_["AssemblyMass"] = 6.7200002670288086;
        properties_["Locked"] = false;
        properties_["Massless"] = false;
        // Reachable BasePart members that were absent. Velocity and RotVelocity
        // are zero on a part nothing has moved, which is what this host models --
        // no simulation runs here. CollisionGroupId 0 is the default group.
        // Documented values, UNVERIFIED, like the GuiObject block.
        properties_["Velocity"] = Vector3{};
        properties_["RotVelocity"] = Vector3{};
        properties_["CollisionGroupId"] = std::int64_t{0};
        // *** A WRITE that failed, which is why this ranks above the read-only
        // gaps: physics-touching code SETS this routinely, and the assignment
        // aborted the script. ***
        //
        // Stored as nil, which is what a client reports for a part that has no
        // custom properties -- but that default is DOCUMENTED, not measured;
        // the capture covers the value read back after a SET (Density
        // 1.1000000238418579), not the default. Labelled unverified in the
        // test for that reason, the same way HttpService.HttpEnabled is.
        //
        // Nil also leaves the property correctly OPTIONAL: the datatype check
        // on assignment only fires at or above the first datatype alternative,
        // so a PhysicalProperties or a nil are both accepted here.
        //
        // NOTE: this stores and reads back the value; it does NOT yet feed the
        // density into refreshMass(). Nothing measured covers the mass of a
        // part with custom properties, so that stays as it was rather than
        // being guessed at.
        properties_["CustomPhysicalProperties"] = std::monostate{};
        properties_["CastShadow"] = true;
        properties_["EnableFluidForces"] = true;
        properties_["AudioCanCollide"] = false;
        properties_["CollisionGroup"] = std::string("Default");
        properties_["MaterialVariant"] = std::string();
        properties_["ReceiveAge"] = 0.0;
        properties_["ResizeIncrement"] = 1.0;
        properties_["RootPriority"] = std::int64_t{0};
        // *** Shape IS Part-ONLY, NOT BasePart-WIDE. *** It was seeded for every
        // BasePart, so WedgePart.Shape and MeshPart.Shape answered Block where a
        // real client raises "Shape is not a valid member of WedgePart".
        // Measured 2026-08-31 (probe PROPLEAK2); the API dump agrees, declaring
        // Shape on Part, ParticleEmitter, SurfaceGui and AudioTremolo -- and
        // notably NOT on the BasePart the other properties in this block belong
        // to. ParticleEmitter's own Shape is seeded further down.
        if (className_ == "Part")
            properties_["Shape"] = EnumValue{"PartType", "Block", 1};

        // *** THE SURFACE PARAMETER FAMILY -- 19 MEMBERS ABSENT ON EVERY PART
        // CLASS. *** Captured 2026-08-31 (probe BASEPART1) on a default Part.
        // These are BasePart-level, so one block closes the same gap on Part,
        // WedgePart, MeshPart, Seat, VehicleSeat, SpawnLocation and the rest --
        // 40 members were absent on all three of Part/Seat/VehicleSeat alike,
        // which is what made this worth doing at this level rather than per
        // class.
        //
        // Every face has the same three: ParamA -0.5, ParamB 0.5, and a
        // SurfaceInput of NoInput. The legacy surface-input system is dead on
        // modern Roblox, which is why they are all identical -- but they are
        // still READ, and reading an absent one raises.
        for (const char* face : {"Top", "Bottom", "Left", "Right", "Back", "Front"})
        {
            properties_[std::string(face) + "ParamA"] = -0.5;
            properties_[std::string(face) + "ParamB"] = 0.5;
            properties_[std::string(face) + "SurfaceInput"] =
                EnumValue{"InputType", "NoInput", 0};
        }
        for (const char* face : {"TopSurface", "BottomSurface", "LeftSurface",
                                 "RightSurface", "FrontSurface", "BackSurface"})
            properties_[face] = EnumValue{"SurfaceType", "Smooth", 0};
        // TopSurface alone defaults to Studs, not Smooth like the other five.
        // Measured, RBX_68.
        properties_["TopSurface"] = EnumValue{"SurfaceType", "Studs", 3};
        // Present but nil, which is what Roblox reports for a lone part.
        properties_["AssemblyRootPart"] = std::monostate{};
    }

    if (DataModel::classIsA(className_, "Model"))
    {
        properties_["WorldPivot"] = CFrame{};
        properties_["PrimaryPart"] = std::monostate{};
        properties_["ModelStreamingMode"] = EnumValue{"ModelStreamingMode", "Default", 0};
    }

    if (DataModel::isLayerCollector(className_))
    {
        // Enabled and ResetOnSpawn ARE LayerCollector-wide -- the dump declares
        // both there, so a BillboardGui and a SurfaceGui have them too.
        properties_["Enabled"] = true;
        properties_["ResetOnSpawn"] = true;
        // *** DisplayOrder AND IgnoreGuiInset ARE ScreenGui-ONLY. *** Seeded for
        // every LayerCollector, they answered on BillboardGui and SurfaceGui,
        // where a real client raises "DisplayOrder is not a valid member of
        // BillboardGui". Measured 2026-08-31 (probe PROPLEAK2), and the dump
        // declares both on ScreenGui alone. The split matters: a fix that moved
        // all four would have taken Enabled away from every BillboardGui.
        if (className_ == "ScreenGui")
        {
            properties_["DisplayOrder"] = std::int64_t{0};
            properties_["IgnoreGuiInset"] = false;
        }
    }

    // Layout and constraint objects carry read-only measurements that scripts
    // read directly. Infinite Yield stops on `cmdListLayout.AbsoluteContentSize.Y`
    // without them, because a missing property reads as nil and is then indexed.
    // *** THESE WERE THE UNION, NOT THE PER-CLASS SETS. *** One block handed
    // ten layout properties to six classes, and the dump gives each of them a
    // different subset. UIFlexItem is not a layout at all -- it declares
    // FlexMode/GrowRatio/ShrinkRatio/ItemLineAlignment and nothing else -- yet
    // it answered FillDirection, Padding, SortOrder, both alignments, both
    // flexes, Wraps and AbsoluteContentSize, every one of which a client
    // refuses on it. 32 of the 42 leaks the widened property audit found were
    // here.
    //
    // The VALUES below are unchanged and still the measured ones; only the
    // class each is served on has been narrowed to what the dump declares.
    // Nothing is added, so no default is invented.
    const bool uiGridStyleLayout =
        DataModel::classIsA(className_, "UIGridStyleLayout");
    if (uiGridStyleLayout)
    {
        properties_["AbsoluteContentSize"] = Vector2{};
        // ENUM-TYPED, not strings. These were plain std::string, so typeof()
        // answered "string" where a client answers "EnumItem", tostring()
        // differed, and using one as a table key behaved differently -- the same
        // class of defect as the un-interned EnumItems, one level up. Values
        // taken from the host's own enum table rather than written from memory.
        // SortOrder's default was ALSO wrong: Name, not LayoutOrder. RBX_67.
        properties_["FillDirection"] = EnumValue{"FillDirection", "Vertical", 1};
        // UIGridLayout is the exception: it fills HORIZONTALLY where the other
        // layout classes fill vertically. UIPageLayout also carries an easing
        // pair the others do not. Measured, RBX_68.
        if (className_ == "UIGridLayout")
            properties_["FillDirection"] = EnumValue{"FillDirection", "Horizontal", 0};
        if (className_ == "UIPageLayout")
            properties_["EasingStyle"] = EnumValue{"EasingStyle", "Back", 2};
        properties_["SortOrder"] = EnumValue{"SortOrder", "Name", 0};
        properties_["HorizontalAlignment"] = EnumValue{"HorizontalAlignment", "Left", 1};
        properties_["VerticalAlignment"] = EnumValue{"VerticalAlignment", "Top", 1};
    }

    // Padding is on the three layouts that scroll or flow, NOT on
    // UIGridStyleLayout itself and NOT on UIGridLayout, which has CellPadding.
    if (className_ == "UIListLayout" || className_ == "UIPageLayout"
        || className_ == "UITableLayout")
        properties_["Padding"] = UDim{};

    // The flex trio belongs to UIListLayout alone.
    if (className_ == "UIListLayout")
    {
        properties_["HorizontalFlex"] = EnumValue{"UIFlexAlignment", "None", 0};
        properties_["VerticalFlex"] = EnumValue{"UIFlexAlignment", "None", 0};
        properties_["Wraps"] = false;
    }

    // ItemLineAlignment is shared by exactly two classes and by nothing else:
    // UIListLayout, and UIFlexItem -- which is otherwise not a layout.
    if (className_ == "UIListLayout" || className_ == "UIFlexItem")
        properties_["ItemLineAlignment"] =
            EnumValue{"ItemLineAlignment", "Automatic", 0};

    if (className_ == "UIScale")
    {
        properties_["Scale"] = 1.0;
    }

    if (className_ == "UIPadding")
    {
        properties_["PaddingTop"] = UDim{};
        properties_["PaddingBottom"] = UDim{};
        properties_["PaddingLeft"] = UDim{};
        properties_["PaddingRight"] = UDim{};
    }

    // The three UIConstraint subclasses share a BASE, not a property set: each
    // declares its own pair and inherits none of the others'. Serving all five
    // on all three let UIAspectRatioConstraint answer MinSize/MaxSize and both
    // text sizes, and UISizeConstraint answer AspectRatio.
    if (className_ == "UISizeConstraint")
    {
        properties_["MinSize"] = Vector2{};
        // INFINITY on a client, not 1e9. A script comparing against math.huge
        // or formatting it sees a different value entirely.
        properties_["MaxSize"] = Vector2{std::numeric_limits<double>::infinity(),
                                         std::numeric_limits<double>::infinity()};
    }
    if (className_ == "UITextSizeConstraint")
    {
        properties_["MinTextSize"] = std::int64_t{1};
        properties_["MaxTextSize"] = std::int64_t{100};
    }
    if (className_ == "UIAspectRatioConstraint")
        properties_["AspectRatio"] = 1.0;

    // UI modifiers carried no properties, so every assignment raised. Defaults
    // from the API dump; the numeric ones are on the float32 list. RBX_65.
    if (className_ == "UICorner")
        properties_["CornerRadius"] = UDim{0.0, 8};
    if (className_ == "UIGradient")
    {
        properties_["Rotation"] = 0.0;
        properties_["Offset"] = Vector2{};
        properties_["Enabled"] = true;
    }
    if (className_ == "UIStroke")
    {
        properties_["Thickness"] = 1.0;
        properties_["Transparency"] = 0.0;
        properties_["Color"] = Color3{};
        properties_["Enabled"] = true;
        properties_["ApplyStrokeMode"] = EnumValue{"ApplyStrokeMode", "Contextual", 0};
    }
    if (className_ == "UIScale")
        properties_["Scale"] = 1.0;
    if (className_ == "Camera")
    {
        properties_["ViewportSize"] = Vector2{1280.0, 720.0};
        // HeadScale is a real Camera property on a client and was missing here,
        // so writing it raised "HeadScale is not a valid member of Camera".
        // Default 1, and float32 like the rest of the surface. Measured, RBX_65.
        properties_["HeadScale"] = 1.0;
    }

    // Properties present on a client and absent here, so an ordinary read or
    // write raised instead of answering. Every default below is the value
    // MEASURED in Studio (RBX_67), not the API dump, and every enum-typed one
    // uses the numeric value from this host's own enum table rather than a
    // remembered constant. A v15 payload reads this surface to build its key, so
    // an absent property is a divergence even when nothing crashes.
    if (className_ == "Attachment")
    {
        properties_["Position"] = Vector3{};
        // *** X IS NEGATIVE ZERO, and not only as a default: a client normalises
        // it on WRITE too -- after explicitly assigning Vector3.new(0, 0, 0) it
        // still reads back -0, 0, 0, with 1/X = -inf. Measured, RBX_116.
        //
        // Reproducing only the default would pass a probe that reads the fresh
        // instance and still be wrong the moment anything assigns. The write
        // side is handled in setProperty.
        properties_["Orientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["Visible"] = false;
        // Both raised on READ, so an ordinary access aborted a script that runs
        // on a client -- the same failure as HeadScale, HttpEnabled and the five
        // in fu194. Position, Axis and SecondaryAxis all print POSITIVE zeros; it
        // is specific to Orientation X.
        properties_["Axis"] = Vector3{1.0, 0.0, 0.0};
        properties_["SecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "Beam")
    {
        properties_["Width0"] = 1.0;
        properties_["Width1"] = 1.0;
        properties_["CurveSize0"] = 0.0;
        properties_["CurveSize1"] = 0.0;
        properties_["Segments"] = std::int64_t{10};
        properties_["TextureLength"] = 1.0;
        properties_["FaceCamera"] = false;
    }
    // *** THIS `if` HAD NO BRACES, SO ONLY THE FIRST LINE WAS CONDITIONAL. ***
    // Everything after ZIndexBehavior ran for EVERY instance, which put twelve
    // ScreenGui properties on every Part, Folder and Humanoid in the DataModel:
    // part.ScreenInsets, part.SelectionBehaviorUp, part.ClipToDeviceSafeArea and
    // the rest all read a value where a client raises "not a valid member".
    //
    // Found by the REVERSE audit for properties -- reading every scriptable
    // property in the API dump that a Part should NOT have (1569 of them) off a
    // Part and seeing which answered. Twelve did, and all twelve were these.
    // The equivalent audit for METHODS found 128, so this was the same class of
    // defect in the other half of the member space.
    if (className_ == "ScreenGui")
    {
        properties_["ZIndexBehavior"] = EnumValue{"ZIndexBehavior", "Global", 0};
        // Reachable ScreenGui members that were absent. Types from the dump,
        // values documented and UNVERIFIED, as above.
        properties_["AbsolutePosition"] = Vector2{};
        properties_["ClipToDeviceSafeArea"] = true;
        properties_["AutoLocalize"] = true;
        properties_["Localize"] = true;
        properties_["RootLocalizationTable"] = std::monostate{};
        properties_["SelectionGroup"] = false;
        properties_["SafeAreaCompatibility"] =
            EnumValue{"SafeAreaCompatibility", "FullscreenExtension", 1};
        properties_["ScreenInsets"] = EnumValue{"ScreenInsets", "CoreUISafeInsets", 2};
        for (const char* side : {"SelectionBehaviorUp", "SelectionBehaviorDown",
                                 "SelectionBehaviorLeft", "SelectionBehaviorRight"})
            properties_[side] = EnumValue{"SelectionBehavior", "Escape", 0};
    }
    if (className_ == "BillboardGui")
    {
        properties_["SizeOffset"] = Vector2{};
        properties_["Size"] = UDim2{};
        properties_["AlwaysOnTop"] = false;
        properties_["LightInfluence"] = 0.0;
        properties_["MaxDistance"] = std::numeric_limits<double>::infinity();
    }
    if (className_ == "BlockMesh" || className_ == "SpecialMesh"
        || className_ == "CylinderMesh" || className_ == "FileMesh")
    {
        properties_["Scale"] = Vector3{1.0, 1.0, 1.0};
        properties_["Offset"] = Vector3{};
        properties_["VertexColor"] = Vector3{1.0, 1.0, 1.0};
        if (className_ == "SpecialMesh")
            properties_["MeshType"] = EnumValue{"MeshType", "Head", 0};
    }
    if (className_ == "Fire")
    {
        properties_["Size"] = 5.0;
        properties_["Heat"] = 9.0;
        properties_["SecondaryColor"] = Color3{channel8Reciprocal(139.0),
                                               channel8Reciprocal(80.0),
                                               channel8Reciprocal(55.0)};
        properties_["Enabled"] = true;
    }
    if (className_ == "Smoke")
    {
        properties_["Size"] = 1.0;
        properties_["Opacity"] = 0.5;
        properties_["RiseVelocity"] = 1.0;
        properties_["Enabled"] = true;
    }
    if (className_ == "Humanoid")
    {
        properties_["JumpHeight"] = 7.2;
        properties_["MaxSlopeAngle"] = 89.0;
        properties_["RigType"] = EnumValue{"HumanoidRigType", "R6", 0};
        properties_["DisplayDistanceType"] =
            EnumValue{"HumanoidDisplayDistanceType", "Viewer", 0};

        // *** 26 MEMBERS A CLIENT HAS THAT THIS HOST DID NOT. *** Humanoid was
        // the single largest gap in the forward audit (59 of 2,018 absent
        // members), and it is the class an ESP or anti-cheat sample reads first.
        // Every default below was CAPTURED from a real client 2026-08-31 (probe
        // HUM1) on a fresh Instance.new("Humanoid"), not written from the docs.
        //
        // Three of them would have been wrong if guessed:
        //   FloorMaterial      Air, not a solid material -- a Humanoid standing
        //                      on nothing is the default state, and "Plastic"
        //                      is the obvious wrong answer.
        //   HealthDisplayType  DisplayWhenDamaged, not AlwaysOn or AlwaysOff.
        //   NameOcclusion      OccludeAll, not None.
        properties_["AutoJumpEnabled"] = true;
        properties_["AutomaticScalingEnabled"] = true;
        properties_["BreakJointsOnDeath"] = true;
        properties_["CameraOffset"] = Vector3{};
        properties_["DisplayName"] = std::string();
        properties_["EvaluateStateMachine"] = true;
        properties_["FloorMaterial"] = EnumValue{"Material", "Air", 1792};
        properties_["HealthDisplayDistance"] = 100.0;
        properties_["HealthDisplayType"] =
            EnumValue{"HumanoidHealthDisplayType", "DisplayWhenDamaged", 0};
        properties_["Jump"] = false;
        properties_["MoveDirection"] = Vector3{};
        properties_["NameDisplayDistance"] = 100.0;
        properties_["NameOcclusion"] = EnumValue{"NameOcclusion", "OccludeAll", 2};
        properties_["PlatformStand"] = false;
        properties_["RequiresNeck"] = true;
        properties_["Sit"] = false;
        properties_["TargetPoint"] = Vector3{};
        properties_["UseJumpPower"] = true;
        properties_["WalkToPoint"] = Vector3{};
        // The legacy lowercase alias, alongside MaxHealth.
        properties_["maxHealth"] = 100.0;
        // The six instance-valued members are nil on a fresh Humanoid with no
        // character around it, which is exactly what this host has.
        for (const char* empty : {"LeftLeg", "RightLeg", "Torso", "RootPart",
                                  "SeatPart", "WalkToPart"})
            properties_[empty] = std::monostate{};
    }
    if (className_ == "ParticleEmitter")
    {
        properties_["Rate"] = 20.0;
        properties_["Drag"] = 0.0;
        properties_["LightEmission"] = 0.0;
        properties_["Shape"] = EnumValue{"ParticleEmitterShape", "Box", 0};
        properties_["Orientation"] =
            EnumValue{"ParticleOrientation", "FacingCamera", 0};
        // Measured on a client. These three raised on READ, so an ordinary
        // property access aborted a script that runs fine on a client -- the
        // same failure mode as the absent Camera.HeadScale and
        // HttpService.HttpEnabled, and it is the pre-population that fixes it:
        // a member absent from properties_ is rejected on both read and write.
        properties_["Lifetime"] = NumberRange{5.0, 10.0};
        properties_["Speed"] = NumberRange{5.0, 5.0};
        properties_["SpreadAngle"] = Vector2{0.0, 0.0};
    }
    if (className_ == "Trail")
    {
        properties_["Lifetime"] = 2.0;
        properties_["MinLength"] = 0.1;
        properties_["LightEmission"] = 0.0;
        // Measured on a client: keypoints (0, 1, 0) and (1, 1, 0) -- a constant
        // 1 with no envelope. A NumberSequence is a record, so this is the
        // property that needed the model to be able to STORE one at all.
        {
            auto width = std::make_shared<RecordValue>();
            width->typeName = "NumberSequence";
            width->childTypeName = "NumberSequenceKeypoint";
            width->children = {
                {{"Time", 0.0}, {"Value", 1.0}, {"Envelope", 0.0}},
                {{"Time", 1.0}, {"Value", 1.0}, {"Envelope", 0.0}},
            };
            properties_["WidthScale"] =
                std::shared_ptr<const RecordValue>(std::move(width));
        }
    }
    if (className_ == "Sound")
    {
        properties_["RollOffMinDistance"] = 10.0;
        properties_["RollOffMaxDistance"] = 10000.0;
        properties_["RollOffMode"] = EnumValue{"RollOffMode", "Inverse", 0};
    }
    if (className_ == "SurfaceGui")
    {
        properties_["PixelsPerStud"] = 50.0;
        properties_["AlwaysOnTop"] = false;
        properties_["Brightness"] = 1.0;
        properties_["Face"] = EnumValue{"NormalId", "Front", 5};
    }
    if (className_ == "ImageLabel" || className_ == "ImageButton")
    {
        properties_["ScaleType"] = EnumValue{"ScaleType", "Stretch", 0};
        properties_["ResampleMode"] = EnumValue{"ResamplerMode", "Default", 0};
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageTransparency"] = 0.0;
    }
    if (className_ == "ScrollingFrame")
    {
        properties_["ScrollBarThickness"] = std::int64_t{12};
        properties_["CanvasSize"] = UDim2{UDim{0.0, 0}, UDim{2.0, 0}};
        properties_["ScrollingDirection"] = EnumValue{"ScrollingDirection", "XY", 4};
        properties_["VerticalScrollBarInset"] = EnumValue{"ScrollBarInset", "None", 0};
        properties_["ElasticBehavior"] = EnumValue{"ElasticBehavior", "WhenScrollable", 0};
        // The rest of the scriptable ScrollingFrame surface. A sample stopped
        // on "ScrollBarImageColor3 is not a valid member of ScrollingFrame",
        // and probing the class showed 16 of its properties missing rather
        // than one -- an ESP GUI walks most of them, so adding only the
        // reported name would just move the same error one line down.
        // All are Security "None" in the API dump. The dump carries no
        // default values, so these are Roblox's documented defaults.
        properties_["ScrollBarImageColor3"] = Color3{0.0, 0.0, 0.0};
        properties_["ScrollBarImageTransparency"] = 0.0;
        properties_["ScrollingEnabled"] = true;
        properties_["CanvasPosition"] = Vector2{0.0, 0.0};
        properties_["AutomaticCanvasSize"] = EnumValue{"AutomaticSize", "None", 0};
        properties_["HorizontalScrollBarInset"] = EnumValue{"ScrollBarInset", "None", 0};
        properties_["VerticalScrollBarPosition"] =
            EnumValue{"VerticalScrollBarPosition", "Right", 0};
        properties_["TopImage"] = std::string{"rbxasset://textures/ui/Scroll/scroll-top.png"};
        properties_["MidImage"] = std::string{"rbxasset://textures/ui/Scroll/scroll-middle.png"};
        properties_["BottomImage"] = std::string{"rbxasset://textures/ui/Scroll/scroll-bottom.png"};
        // DELIBERATELY ABSENT, so the gap stays visible rather than answering
        // a wrong number: TopImageContent/MidImageContent/BottomImageContent
        // are the Content datatype, which this host does not model at all, and
        // a fake Content would be worse than the missing-member error. The
        // derived AbsoluteCanvasSize/AbsoluteWindowSize are handled where
        // AbsoluteSize is, not stored here, because a stored constant goes
        // stale the moment CanvasSize or the frame changes.
    }
    if (className_ == "TextBox")
    {
        properties_["ClearTextOnFocus"] = true;
        properties_["MultiLine"] = false;
    }
    if (className_ == "TextButton" || className_ == "ImageButton")
    {
        properties_["AutoButtonColor"] = true;
        properties_["Style"] = EnumValue{"ButtonStyle", "Custom", 0};
        properties_["Modal"] = false;
        properties_["Selected"] = false;
    }
    if (className_ == "MeshPart")
        properties_["DoubleSided"] = false;
    if (className_ == "UIAspectRatioConstraint")
        properties_["AspectType"] = EnumValue{"AspectType", "FitWithinMaxSize", 0};
    if (className_ == "UIAspectRatioConstraint")
        properties_["DominantAxis"] = EnumValue{"DominantAxis", "Width", 0};

    if (className_ == "RunService")
    {
        // Reachable and absent; documented default, UNVERIFIED value.
        properties_["FrameNumber"] = std::int64_t{0};
    }
    if (className_ == "HttpService")
    {
        // HttpEnabled RAISED on read here, so an ordinary property access that
        // works on a client aborted the script -- the same shape as the missing
        // Camera.HeadScale. It is a natural thing for a loader to read before
        // deciding whether to attempt a request. Measured, RBX_26.
        //
        // The capture records the TYPE (boolean) but not the value, so the
        // documented default is used. That much is unverified and is marked as
        // such rather than presented as measured.
        properties_["HttpEnabled"] = false;
    }
    if (className_ == "ClickDetector")
    {
        // Defaults from the ClickDetector reference; both read as nil without
        // them, and a script that compares MaxActivationDistance gets an error
        // rather than a number.
        properties_["MaxActivationDistance"] = 32.0;
        properties_["CursorIcon"] = std::string{};
    }

    if (DataModel::isGuiObject(className_))
    {
        properties_["Position"] = UDim2{};
        // A client's default Frame is ZERO-SIZED, not 100x100. Measured, RBX_66.
        properties_["Size"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["AnchorPoint"] = Vector2{};
        properties_["AbsolutePosition"] = Vector2{};
        properties_["AbsoluteSize"] = Vector2{100.0, 100.0};
        properties_["Visible"] = true;
        properties_["Active"] = false;
        properties_["Selectable"] = false;
        properties_["ClipsDescendants"] = false;
        // The same 163/162/165 grey as Part.Color, not white. Measured, RBX_66.
        properties_["BackgroundColor3"] = Color3{channel8Divided(163.0),
                                                 channel8Divided(162.0),
                                                 channel8Divided(165.0)};
        properties_["BackgroundTransparency"] = 0.0;
        // GuiObject.Transparency exists on a client and was absent here, so an
        // ordinary assignment raised. Measured, RBX_65.
        properties_["Transparency"] = 0.0;
        // 27/42/53 over 255, not black. The recurring n/255 pattern again.
        // Measured 0.105882354, 0.164705887, 0.207843140 -- the DIVIDED
        // neighbour on R and B, where TextButton.TextColor3 takes the other one
        // from the same k.
        properties_["BorderColor3"] = Color3{channel8Divided(27.0),
                                             channel8Divided(42.0),
                                             channel8Divided(53.0)};
        properties_["BorderSizePixel"] = std::int64_t{1};
        // *** FOURTEEN MORE GuiObject MEMBERS A CLIENT HAS AND THIS HOST DID
        // NOT. *** Found by enumerating GuiObject from the API dump and keeping
        // only what a LocalScript can reach -- Security=None and not
        // NotScriptable -- then probing each here. Reading any of them raised.
        //
        // *** THE VALUES ARE THE DOCUMENTED DEFAULTS AND ARE UNVERIFIED. *** The
        // dump gives the TYPE, which is what makes the type below right; nothing
        // has captured a client for the values. Present-with-a-plausible-default
        // beats raising, because raising aborts a script that runs on a client,
        // but a capture would settle them and they should not be treated as
        // measured. Same standing as HttpService.HttpEnabled.
        properties_["AutoLocalize"] = true;
        properties_["Localize"] = true;
        properties_["RootLocalizationTable"] = std::monostate{};
        properties_["SelectionGroup"] = false;
        properties_["Draggable"] = false;
        properties_["Interactable"] = true;
        properties_["SelectionOrder"] = std::int64_t{0};
        properties_["SelectionImageObject"] = std::monostate{};
        properties_["NextSelectionUp"] = std::monostate{};
        properties_["NextSelectionDown"] = std::monostate{};
        properties_["NextSelectionLeft"] = std::monostate{};
        properties_["NextSelectionRight"] = std::monostate{};
        properties_["GuiState"] = EnumValue{"GuiState", "Idle", 0};
        // InputSink has None/Activate/All -- there is no "Auto" -- so the
        // documented default is None.
        properties_["InputSink"] = EnumValue{"InputSink", "None", 0};
        properties_["Rotation"] = 0.0;
        properties_["ZIndex"] = std::int64_t{1};
        properties_["LayoutOrder"] = std::int64_t{0};
        // Enum-typed GuiObject defaults. All of these read as nil before this,
        // so a script comparing them got an error rather than an EnumItem.
        // Measured, RBX_68.
        properties_["AutomaticSize"] = EnumValue{"AutomaticSize", "None", 0};
        properties_["SizeConstraint"] = EnumValue{"SizeConstraint", "RelativeXY", 0};
        properties_["BorderMode"] = EnumValue{"BorderMode", "Outline", 0};
        for (const char* edge : {"SelectionBehaviorUp", "SelectionBehaviorDown",
                                 "SelectionBehaviorLeft", "SelectionBehaviorRight"})
            properties_[edge] = EnumValue{"SelectionBehavior", "Escape", 0};
    }
    if (className_ == "Workspace")
    {
        // Same reason as CanvasGroup below: Obscura v4.2.2 reads these while
        // probing, and a missing member raises. Documented Workspace members
        // with their documented defaults for a place with streaming off.
        properties_["StreamingEnabled"] = false;
        // StreamingTargetRadius and StreamingMinRadius were HERE and are gone
        // on purpose. Both are tagged NotScriptable in the API dump, and a real
        // client answers "StreamingMinRadius is not a valid member of Workspace"
        // (studio-harness/WORKSPACE1.txt). This host answered 1024 and 64, i.e.
        // it replied where a client REFUSES -- a tamper tell, and the exact
        // reverse of the defect this emulation exists to avoid.
        //
        // Caught by capturing the class rather than by reading the dump: the
        // Security field on both is "None", so a Security-only filter passes
        // them. NotScriptable is a separate tag and has to be checked too.
        properties_["FilteringEnabled"] = true;
    }

    if (className_ == "CanvasGroup")
    {
        // Obscura v4.2.2 reads this while walking GUI classes; a missing member
        // raises and it treats the raise as detection. Both are documented
        // CanvasGroup properties with these defaults.
        properties_["GroupTransparency"] = 0.0;
        properties_["GroupColor3"] = Color3{1.0, 1.0, 1.0};
    }

    if (className_ == "Frame")
    {
        // Frame-only, and the same standing as the GuiObject block: the type
        // is from the dump, the value is documented rather than measured.
        properties_["Style"] = EnumValue{"FrameStyle", "Custom", 0};
    }

    if (className_ == "TextBox")
    {
        // Obscura v4.2.2 walks GUI classes reading properties and treats a raise
        // as detection. Documented TextBox members with their documented
        // defaults.
        properties_["PlaceholderText"] = std::string{};
        properties_["PlaceholderColor3"] = Color3{channel8Reciprocal(178.0),
                                                  channel8Reciprocal(178.0),
                                                  channel8Reciprocal(178.0)};
        properties_["ClearTextOnFocus"] = true;
        properties_["MultiLine"] = false;
        properties_["TextEditable"] = true;
        properties_["CursorPosition"] = std::int64_t{-1};
        properties_["SelectionStart"] = std::int64_t{-1};
    }

    if (className_ == "TextLabel" || className_ == "TextButton" || className_ == "TextBox")
    {
        properties_["Text"] = std::string{};
        // *** ALL THREE DEFAULT TO 27/42/53, NOT JUST TextButton. *** This read
        // "TextButton's default text is 27/42/53, not black like TextLabel's"
        // and gave TextLabel and TextBox a plain black (0, 0, 0). Measured
        // 2026-08-31 (probe TEXTCOL2): TextLabel, TextButton and TextBox all
        // answer 0.105882, 0.164706, 0.207843 -- exactly 27/42/53, which is
        // BrickColor "Black".
        //
        // It surfaced through the LEGACY MIRROR rather than directly: TextColor
        // is the nearest BrickColor to TextColor3, so a (0, 0, 0) default made
        // TextColor answer "Really black" (17,17,17) where a client says
        // "Black" (27,42,53). The mirror was right; the default under it was
        // not. Setting TextColor3 to a real (0, 0, 0) DOES answer "Really
        // black" on a client, which is what confirms the mirror.
        properties_["TextColor3"] = Color3{channel8Reciprocal(27.0),
                                           channel8Reciprocal(42.0),
                                           channel8Reciprocal(53.0)};
        properties_["TextTransparency"] = 0.0;
        properties_["TextStrokeTransparency"] = 1.0;
        properties_["LineHeight"] = 1.0;
        // TextBounds is read-only on a client and reported nothing here.
        // Zero for an empty string, which is the default.
        properties_["TextBounds"] = Vector2{};
        properties_["TextSize"] = 8.0;   // 8 on a client, not 14. RBX_66.
        // Alignment defaults are CENTRE on both axes and truncation is None.
        // All three were absent. Measured, RBX_68.
        properties_["TextXAlignment"] = EnumValue{"TextXAlignment", "Center", 2};
        properties_["TextYAlignment"] = EnumValue{"TextYAlignment", "Center", 1};
        properties_["TextTruncate"] = EnumValue{"TextTruncate", "None", 0};
        properties_["TextScaled"] = false;
        properties_["TextWrapped"] = false;
        properties_["RichText"] = false;
        properties_["Font"] = EnumValue{"Font", "Legacy", 0};
        // Reported as the next crash-walk after ScrollingFrame: a GUI touches
        // most of the text surface and each absent member is a hard stop on
        // both read and write. All Security "None" in the dump.
        properties_["TextStrokeColor3"] = Color3{};
        properties_["TextWrap"] = false;          // deprecated alias of TextWrapped
        properties_["TextDirection"] = EnumValue{"TextDirection", "Auto", 0};
        properties_["MaxVisibleGraphemes"] = std::int64_t{-1};
        properties_["OpenTypeFeatures"] = std::string{};
        properties_["OpenTypeFeaturesError"] = std::string{};
        // FontSize is the deprecated ENUM mirror of TextSize, so its default is
        // pinned by this host's own measured TextSize of 8 (RBX_66, "8 on a
        // client, not 14") rather than guessed: TextSize 8 <=> FontSize.Size8,
        // which is item 0. Held back on the first pass as an uncertain default;
        // a sample then stopped on it, and TextSize settles it.
        properties_["FontSize"] = EnumValue{"FontSize", "Size8", 0};
        if (className_ == "TextBox")
            properties_["ShowNativeInput"] = true;
        // NOT added, deliberately: TextColor is a BrickColor and this model has
        // no BrickColor in its Value variant, so it cannot be stored honestly;
        // FontFace is the Font datatype; and ContentText/LocalizedText/TextFits
        // are DERIVED from live text, so a stored default would go stale the
        // moment Text is assigned -- the present-but-dead failure the surface
        // probe generator warns about. Left absent so the gap stays visible.
    }

    if (className_ == "ImageLabel" || className_ == "ImageButton")
    {
        properties_["Image"] = std::string{};
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageRectOffset"] = Vector2{};
        properties_["ImageRectSize"] = Vector2{};
        properties_["SliceCenter"] = Rect{Vector2{}, Vector2{}};
        properties_["SliceScale"] = 1.0;
        properties_["TileSize"] = UDim2{UDim{1.0, 0}, UDim{1.0, 0}};
        if (className_ == "ImageButton")
        {
            properties_["HoverImage"] = std::string{};
            properties_["PressedImage"] = std::string{};
        }
        // ImageContent/HoverImageContent/PressedImageContent are the Content
        // datatype, which this host does not model at all. A fake Content is
        // worse than the missing-member error, so they stay absent.
        properties_["ImageTransparency"] = 0.0;
    }

    if (className_ == "Camera")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 8.0, 18.0}};
        properties_["Focus"] = CFrame{};
        properties_["FieldOfView"] = 70.0;
        // A fresh Camera is FIXED. Custom is what a running client sets on the
        // CurrentCamera specifically, and that is applied where the DataModel
        // builds it, not here. Measured, RBX_68.
        properties_["CameraType"] = EnumValue{"CameraType", "Fixed", 0};
    }

    if (className_ == "Humanoid")
    {
        properties_["Health"] = 100.0;
        properties_["MaxHealth"] = 100.0;
        properties_["WalkSpeed"] = 16.0;
        properties_["JumpPower"] = 50.0;
        properties_["HipHeight"] = 0.0;
        properties_["AutoRotate"] = true;
    }

    if (className_ == "Player")
    {
        properties_["UserId"] = std::int64_t{0};
        // *** CAPTURED FROM A LIVE CLIENT PLAYER *** (studio-harness/PLAYER1.txt).
        // A sample stopped on CameraMaxZoomDistance; sweeping the class showed 28
        // reachable properties missing, so shipping the reported name alone would
        // have moved the same error one line down.
        //
        // ONLY THE CLASS DEFAULTS ARE TAKEN FROM THAT CAPTURE. It came from a real
        // signed-in account, so UserId, Name, DisplayName, CharacterAppearance and
        // the User token in it are that person's data and are deliberately NOT
        // copied here -- this host keeps its own LocalPlayer identity, and baking
        // in a real account would be both wrong as a default and a privacy leak.
        // CharacterAppearanceId therefore tracks whatever UserId this host uses.
        properties_["AgeChecked"] = EnumValue{"AgeCheckStatus", "Unchecked", 0};
        properties_["AutoJumpEnabled"] = true;
        properties_["CameraMaxZoomDistance"] = 400.0;
        properties_["CameraMinZoomDistance"] = 0.5;
        properties_["CameraMode"] = EnumValue{"CameraMode", "Classic", 0};
        properties_["CanLoadCharacterAppearance"] = true;
        properties_["CharacterAppearanceId"] = std::int64_t{0};
        properties_["DevCameraOcclusionMode"] =
            EnumValue{"DevCameraOcclusionMode", "Zoom", 0};
        properties_["DevComputerCameraMode"] =
            EnumValue{"DevComputerCameraMovementMode", "UserChoice", 0};
        properties_["DevComputerMovementMode"] =
            EnumValue{"DevComputerMovementMode", "UserChoice", 0};
        properties_["DevEnableMouseLock"] = true;
        properties_["DevTouchCameraMode"] =
            EnumValue{"DevTouchCameraMovementMode", "UserChoice", 0};
        properties_["DevTouchMovementMode"] =
            EnumValue{"DevTouchMovementMode", "UserChoice", 0};
        properties_["FollowUserId"] = std::int64_t{0};
        properties_["FrustumStreaming"] = EnumValue{"FrustumStreamingMode", "Default", 0};
        properties_["GameplayPaused"] = false;
        properties_["HasRobloxSubscription"] = false;
        properties_["HasVerifiedBadge"] = false;
        properties_["HealthDisplayDistance"] = 100.0;
        properties_["LocaleId"] = std::string{};
        properties_["NameDisplayDistance"] = 100.0;
        properties_["Neutral"] = true;
        properties_["PartyId"] = std::string{};
        properties_["ReplicationFocus"] = std::monostate{};
        properties_["RespawnLocation"] = std::monostate{};
        properties_["Team"] = std::monostate{};
        // TeamColor IS added now, as a COMPUTED view rather than a stored value.
        // The objection recorded here was that the model has no BrickColor type,
        // which is true -- but BasePart.BrickColor has the same problem and is
        // served by computing it from a Color3 in the environment layer. Player
        // does the same: measured White (probe PLAYER9), so it is pushed as the
        // nearest palette entry to (1, 1, 1). See lInstanceIndex.
        //
        // User STILL stays absent: it is the User datatype AND carries a
        // per-account token ("U1.AQAAAAKBO1yb..."), which is exactly the kind of
        // value that must not be invented.
        //
        // The rest measured on a real client's LocalPlayer (PLAYER9).
        properties_["DataComplexity"] = std::int64_t{0};
        properties_["DataReady"] = false;
        // A client answers the avatar-fetch URL for this account and place.
        // Filled in with the real ids where PlaceId is applied; this is the
        // class default for a Player that is not the LocalPlayer.
        properties_["CharacterAppearance"] = std::string();
        properties_["DisplayName"] = name_;
        properties_["AccountAge"] = std::int64_t{0};
        // Obscura reads LocalPlayer.MembershipType during its environment
        // check, and a missing property RAISES ("... is not a valid member of
        // Player"), which took every Obscura v4.0/v4.2.2 sample down before it
        // reached its own VM. None is the correct default for an account with
        // no Premium; the enum is already in RobloxEnumTable.
        properties_["MembershipType"] = EnumValue{"MembershipType", "None", 0};
    }

    if (className_ == "Sound")
    {
        properties_["SoundId"] = std::string{};
        properties_["Volume"] = 0.5;
        properties_["PlaybackSpeed"] = 1.0;
        properties_["Playing"] = false;
        properties_["Looped"] = false;
    }

    if (className_ == "BoolValue") properties_["Value"] = false;
    if (className_ == "IntValue") properties_["Value"] = std::int64_t{0};
    if (className_ == "NumberValue") properties_["Value"] = 0.0;
    if (className_ == "StringValue") properties_["Value"] = std::string{};
    if (className_ == "ObjectValue") properties_["Value"] = InstanceRef{};
    // 3D adornments. A selection/ESP tool stopped on "Color3 is not a valid
    // member of SelectionBox"; the whole GuiBase3d surface was absent. Color3
    // and SurfaceColor3 are genuine Color3 datatypes (GuiBase3d), NOT the
    // deprecated BrickColor mirrors -- Color and SurfaceColor are those, and
    // they stay absent because this model has no BrickColor in its Value
    // variant and a substitute would be fiction the caller cannot detect.
    //
    // *** DEFAULTS CAPTURED FROM A REAL CLIENT, NOT WRITTEN FROM MEMORY ***
    // (studio-harness/ADORN1.txt). Worth saying because I would have written
    // them wrong: the selection blue is BrickColor "Bright blue" converted,
    // 0.0509.., 0.4117.., 0.6745.., and LineThickness is 0.15, not 0.05.
    // Color3 and SurfaceColor3 also differ in their last bits -- a client
    // reaches them by different conversions -- so they are stored separately
    // rather than sharing one constant.
    if (className_ == "SelectionBox" || className_ == "SelectionSphere")
    {
        properties_["Adornee"] = std::monostate{};
        properties_["Color3"] = Color3{0.050980392843484879, 0.4117647111415863,
                                       0.67450982332229614};
        properties_["SurfaceColor3"] = Color3{0.050980396568775177, 0.41176474094390869,
                                              0.67450982332229614};
        properties_["SurfaceTransparency"] = 1.0;
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        if (className_ == "SelectionBox")
            properties_["LineThickness"] = 0.15000000596046448;
    }
    if (className_ == "Highlight")
    {
        properties_["Adornee"] = std::monostate{};
        properties_["DepthMode"] = EnumValue{"HighlightDepthMode", "AlwaysOnTop", 0};
        properties_["Enabled"] = true;
        properties_["FillColor"] = Color3{1.0, 0.0, 0.0};
        properties_["FillTransparency"] = 0.5;
        properties_["OutlineColor"] = Color3{1.0, 1.0, 1.0};
        properties_["OutlineTransparency"] = 0.0;
    }
    if (className_ == "Vector3Value") properties_["Value"] = Vector3{};
    if (className_ == "CFrameValue") properties_["Value"] = CFrame{};
    if (className_ == "Color3Value") properties_["Value"] = Color3{};

    // *** Source AND Disabled ARE DECLARED ON DIFFERENT CLASSES. *** Both were
    // handed to every LuaSourceContainer, which gave ModuleScript a `Disabled`
    // a client refuses -- ModuleScript descends from LuaSourceContainer WITHOUT
    // passing through BaseScript, so it is not a script that can be disabled.
    //
    // Per the dump: Disabled is declared on BaseScript; Source on Script and
    // ModuleScript individually, not on their shared base. Serving Source from
    // LuaSourceContainer is therefore slightly wide, but every concrete class
    // under it declares Source anyway, so nothing reachable gains a member.
    if (DataModel::classIsA(className_, "LuaSourceContainer"))
        properties_["Source"] = std::string{};
    if (DataModel::classIsA(className_, "BaseScript"))
        properties_["Disabled"] = false;

    // *** 1409 CAPTURED DEFAULTS ACROSS 200 CLASSES (probes CAPT1-CAPT5,
    // 2026-08-31). *** Read off a live client; not one value is derived from
    // a member name. The ones that would have been wrong if guessed look
    // entirely ordinary:
    //
    //   HumanoidDescription.BodyTypeScale  0.30000001192092896, a float32 0.3
    //   HumanoidDescription.HeadColor      black, not a skin tone
    //   Sky.StarCount                      3000
    //   LinearVelocity.MaxAxesForce        1000 on each axis, not inf
    //
    // Content-, BrickColor-, Font- and sequence-typed rows are NOT here:
    // those are computed views in the environment layer, the same as
    // BasePart.BrickColor.
    //
    // *** ONE CAPABILITY REALLY IS A GATE. *** VideoPlayer.InternalVideoUsage
    // and .MaximumResolution refuse a live client with "lacking capability
    // InternalTest". The ordinary capabilities -- UI, Physics,
    // AvatarAppearance -- are NOT gates and every one of them read fine.
    if (className_ == "Accessory")
    {
        properties_["AccessoryType"] = EnumValue{"AccessoryType", "Unknown", 0};
        properties_["AttachmentForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["AttachmentPoint"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["AttachmentPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["AttachmentRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["AttachmentUp"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "AccessoryDescription")
    {
        properties_["AccessoryType"] = EnumValue{"AccessoryType", "Unknown", 0};
        properties_["AssetId"] = 0.0;
        properties_["Instance"] = Value{std::monostate{}};
        properties_["IsLayered"] = false;
        properties_["Order"] = 0.0;
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["Puffiness"] = 1.0;
        properties_["Rotation"] = Vector3{0.0, 0.0, 0.0};
        properties_["Scale"] = Vector3{1.0, 1.0, 1.0};
    }
    if (className_ == "Accoutrement")
    {
        properties_["AttachmentForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["AttachmentPoint"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["AttachmentPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["AttachmentRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["AttachmentUp"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "AdGui")
    {
        properties_["AbsolutePosition"] = Vector2{0.0, 0.0};
        properties_["Active"] = true;
        properties_["AdShape"] = EnumValue{"AdShape", "HorizontalRectangle", 1};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AutoLocalize"] = true;
        properties_["EnableVideoAds"] = true;
        properties_["Face"] = EnumValue{"NormalId", "Front", 5};
        properties_["FallbackImage"] = std::string{""};
        properties_["Localize"] = true;
        properties_["RootLocalizationTable"] = Value{std::monostate{}};
        properties_["SelectionBehaviorDown"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorLeft"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorRight"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorUp"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionGroup"] = false;
        properties_["Status"] = EnumValue{"AdUnitStatus", "Inactive", 0};
        properties_["ZIndexBehavior"] = EnumValue{"ZIndexBehavior", "Global", 0};
    }
    if (className_ == "AdPortal")
    {
        properties_["Status"] = EnumValue{"AdUnitStatus", "Inactive", 0};
    }
    if (className_ == "AirController")
    {
        properties_["Active"] = false;
        properties_["BalanceMaxTorque"] = 10000.0;
        properties_["BalanceRigidityEnabled"] = false;
        properties_["BalanceSpeed"] = 100.0;
        properties_["LinearImpulse"] = Vector3{0.0, 0.0, 0.0};
        properties_["MaintainAngularMomentum"] = true;
        properties_["MaintainLinearMomentum"] = true;
        properties_["MoveMaxForce"] = 1000.0;
        properties_["MoveSpeedFactor"] = 1.0;
        properties_["TurnMaxTorque"] = 10000.0;
        properties_["TurnSpeedFactor"] = 1.0;
    }
    if (className_ == "AngularVelocity")
    {
        properties_["Active"] = false;
        properties_["AngularVelocity"] = Vector3{0.0, 0.0, 0.0};
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["MaxTorque"] = 0.0;
        properties_["ReactionTorqueEnabled"] = false;
        properties_["RelativeTo"] = EnumValue{"ActuatorRelativeTo", "World", 2};
        properties_["Visible"] = false;
    }
    if (className_ == "AnimationConstraint")
    {
        properties_["Active"] = false;
        properties_["AngularDamping"] = 1.0;
        properties_["AngularStrength"] = 1.0;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["IsKinematic"] = false;
        properties_["LinearDamping"] = 1.0;
        properties_["LinearStrength"] = 1.0;
        properties_["MaxForce"] = 10000.0;
        properties_["MaxTorque"] = 10000.0;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["Transform"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Visible"] = false;
    }
    if (className_ == "AnimationGraphDefinition")
    {
        properties_["Length"] = 0.0;
        properties_["Loop"] = true;
        properties_["Priority"] = EnumValue{"AnimationPriority", "Action", 2};
    }
    if (className_ == "AnimationNodeDefinition")
    {
        properties_["NodeType"] = EnumValue{"AnimationNodeType", "InvalidNode", 0};
    }
    if (className_ == "ArcHandles")
    {
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
    }
    if (className_ == "Atmosphere")
    {
        properties_["Color"] = Color3{0.7843, 0.6667, 0.4235};
        properties_["Decay"] = Color3{0.3608, 0.2353, 0.0549};
        properties_["Density"] = 0.39500001072883606;
        properties_["Glare"] = 0.0;
        properties_["Haze"] = 0.0;
        properties_["Offset"] = 0.0;
    }
    if (className_ == "AtmosphereSensor")
    {
        properties_["AirDensity"] = 0.0;
        properties_["RelativeWindVelocity"] = Vector3{0.0, 0.0, 0.0};
        properties_["UpdateType"] = EnumValue{"SensorUpdateType", "OnRead", 0};
    }
    if (className_ == "AudioAnalyzer")
    {
        properties_["PeakLevel"] = 0.0;
        properties_["RmsLevel"] = 0.0;
        properties_["SpectrumEnabled"] = true;
        properties_["WindowSize"] = EnumValue{"AudioWindowSize", "Medium", 1};
    }
    if (className_ == "AudioChannelMixer")
    {
        properties_["Layout"] = EnumValue{"AudioChannelLayout", "Stereo", 1};
    }
    if (className_ == "AudioChannelSplitter")
    {
        properties_["Layout"] = EnumValue{"AudioChannelLayout", "Stereo", 1};
    }
    if (className_ == "AudioChorus")
    {
        properties_["Bypass"] = false;
        properties_["Depth"] = 0.44999998807907104;
        properties_["Mix"] = 0.8500000238418579;
        properties_["Rate"] = 5.0;
    }
    if (className_ == "AudioCompressor")
    {
        properties_["Attack"] = 0.10000000149011612;
        properties_["Bypass"] = false;
        properties_["MakeupGain"] = 0.0;
        properties_["Ratio"] = 40.0;
        properties_["Release"] = 0.10000000149011612;
        properties_["Threshold"] = -40.0;
    }
    if (className_ == "AudioDeviceInput")
    {
        properties_["AccessType"] = EnumValue{"AccessModifierType", "Deny", 1};
        properties_["Muted"] = false;
        properties_["Player"] = Value{std::monostate{}};
        properties_["Volume"] = 1.0;
    }
    if (className_ == "AudioDeviceOutput")
    {
        properties_["Player"] = Value{std::monostate{}};
    }
    if (className_ == "AudioDistortion")
    {
        properties_["Bypass"] = false;
        properties_["Level"] = 0.5;
    }
    if (className_ == "AudioEcho")
    {
        properties_["Bypass"] = false;
        properties_["DelayTime"] = 1.0;
        properties_["DryLevel"] = 0.0;
        properties_["Feedback"] = 0.5;
        properties_["RampTime"] = 0.0;
        properties_["WetLevel"] = 0.0;
    }
    if (className_ == "AudioEmitter")
    {
        properties_["AcousticSimulationEnabled"] = true;
        properties_["AudioInteractionGroup"] = std::string{""};
        properties_["DiffractionEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["DistanceAttenuationBounds"] = NumberRange{4.0, 10000.0};
        properties_["DistanceAttenuationMode"] = EnumValue{"DistanceAttenuationMode", "Custom", 0};
        properties_["OcclusionEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["PositionInstance"] = Value{std::monostate{}};
        properties_["PositionType"] = EnumValue{"EmitterPositionType", "Parent", 0};
        properties_["ReverbEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["SimulationFidelity"] = EnumValue{"AudioSimulationFidelity", "Automatic", 1};
    }
    if (className_ == "AudioEqualizer")
    {
        properties_["Bypass"] = false;
        properties_["HighGain"] = 0.0;
        properties_["LowGain"] = 0.0;
        properties_["MidGain"] = 0.0;
        properties_["MidRange"] = NumberRange{400.0, 4000.0};
    }
    if (className_ == "AudioFader")
    {
        properties_["Bypass"] = false;
        properties_["Volume"] = 1.0;
    }
    if (className_ == "AudioFilter")
    {
        properties_["Bypass"] = false;
        properties_["FilterType"] = EnumValue{"AudioFilterType", "Peak", 0};
        properties_["Frequency"] = 2000.0;
        properties_["Gain"] = 0.0;
        properties_["Q"] = 0.7070000171661377;
    }
    if (className_ == "AudioFlanger")
    {
        properties_["Bypass"] = false;
        properties_["Depth"] = 0.44999998807907104;
        properties_["Mix"] = 0.8500000238418579;
        properties_["Rate"] = 5.0;
    }
    if (className_ == "AudioGate")
    {
        properties_["Attack"] = 0.009999999776482582;
        properties_["Bypass"] = false;
        properties_["Release"] = 0.10000000149011612;
        properties_["Threshold"] = NumberRange{-36.0, -24.0};
    }
    if (className_ == "AudioLimiter")
    {
        properties_["Bypass"] = false;
        properties_["MaxLevel"] = 0.0;
        properties_["Release"] = 0.009999999776482582;
    }
    if (className_ == "AudioListener")
    {
        properties_["AcousticSimulationEnabled"] = true;
        properties_["AudioInteractionGroup"] = std::string{""};
        properties_["DiffractionEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["OcclusionEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["PositionInstance"] = Value{std::monostate{}};
        properties_["PositionType"] = EnumValue{"ListenerPositionType", "Parent", 0};
        properties_["ReverbEnabled"] = EnumValue{"SimulationMode", "Default", 0};
        properties_["SimulationFidelity"] = EnumValue{"AudioSimulationFidelity", "Automatic", 1};
    }
    if (className_ == "AudioPitchShifter")
    {
        properties_["Bypass"] = false;
        properties_["Pitch"] = 1.25;
        properties_["WindowSize"] = EnumValue{"AudioWindowSize", "Medium", 1};
    }
    if (className_ == "AudioPlayer")
    {
        properties_["Asset"] = std::string{""};
        properties_["AssetId"] = std::string{""};
        properties_["AutoLoad"] = true;
        properties_["AutoPlay"] = false;
        properties_["IsReady"] = false;
        properties_["LoopRegion"] = NumberRange{0.0, 60000.0};
        properties_["Looping"] = false;
        properties_["PlaybackRegion"] = NumberRange{0.0, 60000.0};
        properties_["PlaybackSpeed"] = 1.0;
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["Volume"] = 1.0;
    }
    if (className_ == "AudioRecorder")
    {
        properties_["TimeLength"] = 0.0;
    }
    if (className_ == "AudioReverb")
    {
        properties_["Bypass"] = false;
        properties_["DecayRatio"] = 0.5;
        properties_["DecayTime"] = 1.5;
        properties_["Density"] = 1.0;
        properties_["Diffusion"] = 1.0;
        properties_["DryLevel"] = 0.0;
        properties_["EarlyDelayTime"] = 0.019999999552965164;
        properties_["HighCutFrequency"] = 20000.0;
        properties_["LateDelayTime"] = 0.03999999910593033;
        properties_["LowShelfFrequency"] = 250.0;
        properties_["LowShelfGain"] = 0.0;
        properties_["ReferenceFrequency"] = 5000.0;
        properties_["WetLevel"] = -6.0;
    }
    if (className_ == "AudioSearchParams")
    {
        properties_["Album"] = std::string{""};
        properties_["Artist"] = std::string{""};
        properties_["AudioSubType"] = EnumValue{"AudioSubType", "Music", 1};
        properties_["AudioSubtype"] = EnumValue{"AudioSubType", "Music", 1};
        properties_["MaxDuration"] = 2147483647.0;
        properties_["MinDuration"] = 0.0;
        properties_["SearchKeyword"] = std::string{""};
        properties_["Tag"] = std::string{""};
        properties_["Title"] = std::string{""};
    }
    if (className_ == "AudioSpeechToText")
    {
        properties_["Enabled"] = false;
        properties_["Text"] = std::string{""};
        properties_["VoiceDetected"] = false;
    }
    if (className_ == "AudioTextToSpeech")
    {
        properties_["IsLoaded"] = false;
        properties_["Looping"] = false;
        properties_["Pitch"] = 0.0;
        properties_["PlaybackSpeed"] = 1.0;
        properties_["Speed"] = 1.0;
        properties_["Text"] = std::string{""};
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["VoiceId"] = std::string{""};
        properties_["Volume"] = 1.0;
    }
    if (className_ == "AudioTremolo")
    {
        properties_["Bypass"] = false;
        properties_["Depth"] = 1.0;
        properties_["Duty"] = 0.5;
        properties_["Frequency"] = 5.0;
        properties_["Shape"] = 0.0;
        properties_["Skew"] = 0.0;
        properties_["Square"] = 0.0;
    }
    if (className_ == "AudioWindSynthesizer")
    {
        properties_["Enabled"] = true;
        properties_["PositionInstance"] = Value{std::monostate{}};
        properties_["PositionType"] = EnumValue{"AudioPositionType", "Parent", 0};
        properties_["Profile"] = EnumValue{"WindSoundProfile", "Turbulence", 0};
        properties_["Volume"] = 1.0;
    }
    if (className_ == "BloomEffect")
    {
        properties_["Enabled"] = true;
        properties_["Intensity"] = 0.4000000059604645;
        properties_["Size"] = 24.0;
        properties_["Threshold"] = 0.949999988079071;
    }
    if (className_ == "BlurEffect")
    {
        properties_["Enabled"] = true;
        properties_["Size"] = 24.0;
    }
    if (className_ == "BodyAngularVelocity")
    {
        properties_["AngularVelocity"] = Vector3{0.0, 2.0, 0.0};
        properties_["MaxTorque"] = Vector3{4000.0, 4000.0, 4000.0};
        properties_["P"] = 1250.0;
        properties_["angularvelocity"] = Vector3{0.0, 2.0, 0.0};
        properties_["maxTorque"] = Vector3{4000.0, 4000.0, 4000.0};
    }
    if (className_ == "BodyColors")
    {
        properties_["HeadColor3"] = Color3{0.992157, 0.917647, 0.552941};
        properties_["LeftArmColor3"] = Color3{0.992157, 0.917647, 0.552941};
        properties_["LeftLegColor3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["RightArmColor3"] = Color3{0.992157, 0.917647, 0.552941};
        properties_["RightLegColor3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["TorsoColor3"] = Color3{0.156863, 0.498039, 0.278431};
    }
    if (className_ == "BodyForce")
    {
        properties_["Force"] = Vector3{0.0, 1.0, 0.0};
        properties_["force"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "BodyGyro")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["D"] = 500.0;
        properties_["MaxTorque"] = Vector3{400000.0, 0.0, 400000.0};
        properties_["P"] = 3000.0;
        properties_["cframe"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["maxTorque"] = Vector3{400000.0, 0.0, 400000.0};
    }
    if (className_ == "BodyPartDescription")
    {
        properties_["AssetId"] = 0.0;
        properties_["BodyPart"] = EnumValue{"BodyPart", "Head", 0};
        properties_["Color"] = Color3{0.0, 0.0, 0.0};
        properties_["HeadShape"] = std::string{""};
        properties_["Instance"] = Value{std::monostate{}};
    }
    if (className_ == "BodyPosition")
    {
        properties_["D"] = 1250.0;
        properties_["MaxForce"] = Vector3{4000.0, 4000.0, 4000.0};
        properties_["P"] = 10000.0;
        properties_["Position"] = Vector3{0.0, 50.0, 0.0};
        properties_["maxForce"] = Vector3{4000.0, 4000.0, 4000.0};
        properties_["position"] = Vector3{0.0, 50.0, 0.0};
    }
    if (className_ == "BodyThrust")
    {
        properties_["Force"] = Vector3{0.0, 1.0, 0.0};
        properties_["Location"] = Vector3{0.0, 0.0, 0.0};
        properties_["force"] = Vector3{0.0, 1.0, 0.0};
        properties_["location"] = Vector3{0.0, 0.0, 0.0};
    }
    if (className_ == "BodyVelocity")
    {
        properties_["MaxForce"] = Vector3{4000.0, 4000.0, 4000.0};
        properties_["P"] = 1250.0;
        properties_["Velocity"] = Vector3{0.0, 2.0, 0.0};
        properties_["maxForce"] = Vector3{4000.0, 4000.0, 4000.0};
        properties_["velocity"] = Vector3{0.0, 2.0, 0.0};
    }
    if (className_ == "BoxHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Shading"] = EnumValue{"AdornShading", "Default", 0};
        properties_["Size"] = Vector3{1.0, 1.0, 1.0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "BubbleChatMessageProperties")
    {
        properties_["BackgroundColor3"] = Color3{0.980392, 0.980392, 0.980392};
        properties_["BackgroundTransparency"] = 0.1;
        properties_["PrefixText"] = std::string{""};
        properties_["TailVisible"] = true;
        properties_["Text"] = std::string{""};
        properties_["TextColor3"] = Color3{0.223529, 0.231373, 0.239216};
        properties_["TextSize"] = 16.0;
        properties_["Translation"] = std::string{""};
    }
    if (className_ == "BuoyancySensor")
    {
        properties_["FullySubmerged"] = false;
        properties_["TouchingSurface"] = false;
        properties_["UpdateType"] = EnumValue{"SensorUpdateType", "OnRead", 0};
    }
    if (className_ == "CharacterMesh")
    {
        properties_["BaseTextureId"] = 0.0;
        properties_["BodyPart"] = EnumValue{"BodyPart", "Head", 0};
        properties_["MeshId"] = 0.0;
        properties_["OverlayTextureId"] = 0.0;
    }
    if (className_ == "ChorusSoundEffect")
    {
        properties_["Depth"] = 0.15000000596046448;
        properties_["Enabled"] = true;
        properties_["Mix"] = 0.5;
        properties_["Priority"] = 0.0;
        properties_["Rate"] = 0.5;
    }
    if (className_ == "ClimbController")
    {
        properties_["AccelerationTime"] = 0.0;
        properties_["Active"] = false;
        properties_["BalanceMaxTorque"] = 10000.0;
        properties_["BalanceRigidityEnabled"] = false;
        properties_["BalanceSpeed"] = 100.0;
        properties_["MoveMaxForce"] = 10000.0;
        properties_["MoveSpeedFactor"] = 1.0;
    }
    if (className_ == "Clouds")
    {
        properties_["Color"] = Color3{1.0, 1.0, 1.0};
        properties_["Cover"] = 0.5;
        properties_["Density"] = 0.699999988079071;
        properties_["Enabled"] = true;
    }
    if (className_ == "ColorCorrectionEffect")
    {
        properties_["Brightness"] = 0.0;
        properties_["Contrast"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Saturation"] = 0.0;
        properties_["TintColor"] = Color3{1.0, 1.0, 1.0};
    }
    if (className_ == "ColorGradingEffect")
    {
        properties_["Enabled"] = true;
        properties_["TonemapperPreset"] = EnumValue{"TonemapperPreset", "Default", 0};
    }
    if (className_ == "CompositeValueCurve")
    {
        properties_["CurveType"] = EnumValue{"CompositeValueCurveType", "NumberRange", 2};
    }
    if (className_ == "CompressorSoundEffect")
    {
        properties_["Attack"] = 0.10000000149011612;
        properties_["Enabled"] = true;
        properties_["GainMakeup"] = 0.0;
        properties_["Priority"] = 0.0;
        properties_["Ratio"] = 40.0;
        properties_["Release"] = 0.10000000149011612;
        properties_["SideChain"] = Value{std::monostate{}};
        properties_["Threshold"] = -40.0;
    }
    if (className_ == "ConeHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Height"] = 2.0;
        properties_["Hollow"] = false;
        properties_["Radius"] = 0.5;
        properties_["Shading"] = EnumValue{"AdornShading", "Default", 0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "ControllerManager")
    {
        properties_["ActiveController"] = Value{std::monostate{}};
        properties_["BaseMoveSpeed"] = 16.0;
        properties_["BaseTurnSpeed"] = 8.0;
        properties_["ClimbSensor"] = Value{std::monostate{}};
        properties_["FacingDirection"] = Vector3{0.0, 0.0, 1.0};
        properties_["GroundSensor"] = Value{std::monostate{}};
        properties_["MovingDirection"] = Vector3{0.0, 0.0, 0.0};
        properties_["RootPart"] = Value{std::monostate{}};
        properties_["UpDirection"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "ControllerPartSensor")
    {
        properties_["HitFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["HitNormal"] = Vector3{0.0, 1.0, 0.0};
        properties_["LadderSearchHeight"] = 6.0;
        properties_["LadderSearchOffset"] = 5.0;
        properties_["SearchDistance"] = 0.0;
        properties_["SensedMaterial"] = EnumValue{"Material", "Air", 1792};
        properties_["SensedPart"] = Value{std::monostate{}};
        properties_["SensorMode"] = EnumValue{"SensorMode", "Floor", 0};
        properties_["UpdateType"] = EnumValue{"SensorUpdateType", "OnRead", 0};
    }
    if (className_ == "CurveAnimation")
    {
        properties_["Length"] = 0.0;
        properties_["Loop"] = true;
        properties_["Priority"] = EnumValue{"AnimationPriority", "Action", 2};
    }
    if (className_ == "CustomEventReceiver")
    {
        properties_["Source"] = Value{std::monostate{}};
    }
    if (className_ == "CylinderHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["Angle"] = 360.0;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Height"] = 1.0;
        properties_["InnerRadius"] = 0.0;
        properties_["Radius"] = 1.0;
        properties_["Shading"] = EnumValue{"AdornShading", "Default", 0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "CylindricalConstraint")
    {
        properties_["Active"] = false;
        properties_["ActuatorType"] = EnumValue{"ActuatorType", "None", 0};
        properties_["AngularActuatorType"] = EnumValue{"ActuatorType", "None", 0};
        properties_["AngularLimitsEnabled"] = false;
        properties_["AngularResponsiveness"] = 45.0;
        properties_["AngularRestitution"] = 0.0;
        properties_["AngularSpeed"] = 0.0;
        properties_["AngularVelocity"] = 0.0;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["CurrentAngle"] = 0.0;
        properties_["CurrentPosition"] = 0.0;
        properties_["Enabled"] = true;
        properties_["InclinationAngle"] = 0.0;
        properties_["LimitsEnabled"] = false;
        properties_["LinearResponsiveness"] = 45.0;
        properties_["LowerAngle"] = -45.0;
        properties_["LowerLimit"] = 0.0;
        properties_["MotorMaxAcceleration"] = std::numeric_limits<double>::infinity();
        properties_["MotorMaxAngularAcceleration"] = 500000.0;
        properties_["MotorMaxForce"] = 0.0;
        properties_["MotorMaxTorque"] = 0.0;
        properties_["Restitution"] = 0.0;
        properties_["RotationAxisVisible"] = false;
        properties_["ServoMaxForce"] = 0.0;
        properties_["ServoMaxTorque"] = 0.0;
        properties_["Size"] = 0.15000000596046448;
        properties_["SoftlockAngularServoUponReachingTarget"] = false;
        properties_["SoftlockServoUponReachingTarget"] = false;
        properties_["Speed"] = 0.0;
        properties_["TargetAngle"] = 0.0;
        properties_["TargetPosition"] = 0.0;
        properties_["UpperAngle"] = 45.0;
        properties_["UpperLimit"] = 5.0;
        properties_["Velocity"] = 0.0;
        properties_["Visible"] = false;
        properties_["WorldRotationAxis"] = Vector3{1.0, 0.0, 0.0};
    }
    if (className_ == "DataModel")
    {
        properties_["GearGenreSetting"] = EnumValue{"GearGenreSetting", "AllGenres", 0};
        properties_["Genre"] = EnumValue{"Genre", "All", 0};
        properties_["MatchmakingType"] = EnumValue{"MatchmakingType", "Default", 1};
        properties_["VIPServerId"] = std::string{""};
        properties_["VIPServerOwnerId"] = 0.0;
    }
    if (className_ == "DataStoreGetOptions")
    {
        properties_["UseCache"] = true;
    }
    if (className_ == "DataStoreOptions")
    {
        properties_["AllScopes"] = false;
    }
    if (className_ == "DepthOfFieldEffect")
    {
        properties_["Enabled"] = true;
        properties_["FarIntensity"] = 0.75;
        properties_["FocusDistance"] = 0.05000000074505806;
        properties_["InFocusRadius"] = 10.0;
        properties_["NearIntensity"] = 0.75;
    }
    if (className_ == "Dialog")
    {
        properties_["BehaviorType"] = EnumValue{"DialogBehaviorType", "SinglePlayer", 0};
        properties_["ConversationDistance"] = 25.0;
        properties_["GoodbyeChoiceActive"] = true;
        properties_["GoodbyeDialog"] = std::string{""};
        properties_["InUse"] = false;
        properties_["InitialPrompt"] = std::string{""};
        properties_["Purpose"] = EnumValue{"DialogPurpose", "Help", 1};
        properties_["Tone"] = EnumValue{"DialogTone", "Neutral", 0};
        properties_["TriggerDistance"] = 0.0;
        properties_["TriggerOffset"] = Vector3{0.0, 0.0, 0.0};
    }
    if (className_ == "DialogChoice")
    {
        properties_["GoodbyeChoiceActive"] = true;
        properties_["GoodbyeDialog"] = std::string{""};
        properties_["ResponseDialog"] = std::string{""};
        properties_["UserDialog"] = std::string{""};
    }
    if (className_ == "DigitsRigDescription")
    {
        properties_["Index1"] = Value{std::monostate{}};
        properties_["Index1TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Index2"] = Value{std::monostate{}};
        properties_["Index2TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Index3"] = Value{std::monostate{}};
        properties_["Index3TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["IndexRange"] = Vector3{0.0, 0.0, 0.0};
        properties_["IndexSize"] = 0.0;
        properties_["Middle1"] = Value{std::monostate{}};
        properties_["Middle1TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Middle2"] = Value{std::monostate{}};
        properties_["Middle2TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Middle3"] = Value{std::monostate{}};
        properties_["Middle3TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["MiddleRange"] = Vector3{0.0, 0.0, 0.0};
        properties_["MiddleSize"] = 0.0;
        properties_["Pinky1"] = Value{std::monostate{}};
        properties_["Pinky1TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Pinky2"] = Value{std::monostate{}};
        properties_["Pinky2TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Pinky3"] = Value{std::monostate{}};
        properties_["Pinky3TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["PinkyRange"] = Vector3{0.0, 0.0, 0.0};
        properties_["PinkySize"] = 0.0;
        properties_["Ring1"] = Value{std::monostate{}};
        properties_["Ring1TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Ring2"] = Value{std::monostate{}};
        properties_["Ring2TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Ring3"] = Value{std::monostate{}};
        properties_["Ring3TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RingRange"] = Vector3{0.0, 0.0, 0.0};
        properties_["RingSize"] = 0.0;
        properties_["Side"] = EnumValue{"DigitsRigDescriptionSide", "None", 0};
        properties_["Thumb1"] = Value{std::monostate{}};
        properties_["Thumb1TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Thumb2"] = Value{std::monostate{}};
        properties_["Thumb2TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Thumb3"] = Value{std::monostate{}};
        properties_["Thumb3TposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["ThumbRange"] = Vector3{0.0, 0.0, 0.0};
        properties_["ThumbSize"] = 0.0;
    }
    if (className_ == "DistortionSoundEffect")
    {
        properties_["Enabled"] = true;
        properties_["Level"] = 0.75;
        properties_["Priority"] = 0.0;
    }
    if (className_ == "DoubleConstrainedValue")
    {
        properties_["ConstrainedValue"] = 0.0;
        properties_["MaxValue"] = 1.0;
        properties_["MinValue"] = 0.0;
        properties_["Value"] = 0.0;
    }
    if (className_ == "DragDetector")
    {
        properties_["ActivatedCursorIcon"] = std::string{""};
        properties_["ApplyAtCenterOfMass"] = false;
        properties_["Axis"] = Vector3{0.0, 1.0, 0.0};
        properties_["CursorIcon"] = std::string{""};
        properties_["DragFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["DragStyle"] = EnumValue{"DragDetectorDragStyle", "TranslatePlane", 1};
        properties_["Enabled"] = true;
        properties_["GamepadModeSwitchKeyCode"] = EnumValue{"KeyCode", "ButtonR1", 1004};
        properties_["KeyboardModeSwitchKeyCode"] = EnumValue{"KeyCode", "LeftControl", 306};
        properties_["MaxActivationDistance"] = 32.0;
        properties_["MaxDragAngle"] = 0.0;
        properties_["MaxDragTranslation"] = Vector3{0.0, 0.0, 0.0};
        properties_["MaxForce"] = 10000000.0;
        properties_["MaxTorque"] = 10000.0;
        properties_["MinDragAngle"] = 0.0;
        properties_["MinDragTranslation"] = Vector3{0.0, 0.0, 0.0};
        properties_["Orientation"] = Vector3{-0.0, 180.0, 90.0};
        properties_["PermissionPolicy"] = EnumValue{"DragDetectorPermissionPolicy", "Everybody", 1};
        properties_["ReferenceInstance"] = Value{std::monostate{}};
        properties_["ResponseStyle"] = EnumValue{"DragDetectorResponseStyle", "Physical", 1};
        properties_["Responsiveness"] = 10.0;
        properties_["RunLocally"] = false;
        properties_["SecondaryAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["TrackballRadialPullFactor"] = 1.0;
        properties_["TrackballRollFactor"] = 1.0;
        properties_["VRSwitchKeyCode"] = EnumValue{"KeyCode", "ButtonL2", 1007};
        properties_["WorldAxis"] = Vector3{0.0, 1.0, 0.0};
        properties_["WorldSecondaryAxis"] = Vector3{1.0, 0.0, 0.0};
    }
    if (className_ == "EchoSoundEffect")
    {
        properties_["Delay"] = 1.0;
        properties_["DryLevel"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Feedback"] = 0.5;
        properties_["Priority"] = 0.0;
        properties_["WetLevel"] = 0.0;
    }
    if (className_ == "EqualizerSoundEffect")
    {
        properties_["Enabled"] = true;
        properties_["HighGain"] = 0.0;
        properties_["LowGain"] = -20.0;
        properties_["MidGain"] = -10.0;
        properties_["Priority"] = 0.0;
    }
    if (className_ == "EulerRotationCurve")
    {
        properties_["RotationOrder"] = EnumValue{"RotationOrder", "XYZ", 0};
    }
    if (className_ == "ExperienceInviteOptions")
    {
        properties_["InviteMessageId"] = std::string{""};
        properties_["InviteUser"] = 0.0;
        properties_["LaunchData"] = std::string{""};
        properties_["PromptMessage"] = std::string{""};
    }
    if (className_ == "Explosion")
    {
        properties_["BlastPressure"] = 500000.0;
        properties_["BlastRadius"] = 4.0;
        properties_["DestroyJointRadiusPercent"] = 1.0;
        properties_["ExplosionType"] = EnumValue{"ExplosionType", "Craters", 1};
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["TimeScale"] = 1.0;
        properties_["Visible"] = true;
    }
    if (className_ == "Fire")
    {
        properties_["Color"] = Color3{0.92549, 0.545098, 0.27451};
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["TimeScale"] = 1.0;
        properties_["size"] = 5.0;
    }
    if (className_ == "Flag")
    {
        properties_["CanBeDropped"] = true;
        properties_["Enabled"] = true;
        properties_["Grip"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["GripForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["GripPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["GripRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["GripUp"] = Vector3{0.0, 1.0, 0.0};
        properties_["ManualActivationOnly"] = false;
        properties_["RequiresHandle"] = true;
        properties_["TextureId"] = std::string{""};
        properties_["ToolTip"] = std::string{""};
    }
    if (className_ == "FlagStand")
    {
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "FlangeSoundEffect")
    {
        properties_["Depth"] = 0.44999998807907104;
        properties_["Enabled"] = true;
        properties_["Mix"] = 0.8500000238418579;
        properties_["Priority"] = 0.0;
        properties_["Rate"] = 5.0;
    }
    if (className_ == "FloatCurve")
    {
        properties_["Length"] = 0.0;
    }
    if (className_ == "FloorWire")
    {
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["CycleOffset"] = 0.0;
        properties_["From"] = Value{std::monostate{}};
        properties_["StudsBetweenTextures"] = 4.0;
        properties_["Texture"] = std::string{""};
        properties_["TextureSize"] = Vector2{1.0, 1.0};
        properties_["To"] = Value{std::monostate{}};
        properties_["Transparency"] = 0.0;
        properties_["Velocity"] = 2.0;
        properties_["Visible"] = true;
        properties_["WireRadius"] = 0.0625;
    }
    if (className_ == "FluidForceSensor")
    {
        properties_["CenterOfPressure"] = Vector3{0.0, 0.0, 0.0};
        properties_["Force"] = Vector3{0.0, 0.0, 0.0};
        properties_["Torque"] = Vector3{0.0, 0.0, 0.0};
        properties_["UpdateType"] = EnumValue{"SensorUpdateType", "OnRead", 0};
    }
    if (className_ == "ForceField")
    {
        properties_["Visible"] = true;
    }
    if (className_ == "FunctionalTest")
    {
        properties_["Description"] = std::string{"?"};
    }
    if (className_ == "GetTextBoundsParams")
    {
        properties_["RichText"] = false;
        properties_["Size"] = 20.0;
        properties_["Text"] = std::string{""};
        properties_["Width"] = 0.0;
    }
    if (className_ == "Glue")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["F0"] = Vector3{0.0, 0.0, 0.0};
        properties_["F1"] = Vector3{0.0, 0.0, 0.0};
        properties_["F2"] = Vector3{0.0, 0.0, 0.0};
        properties_["F3"] = Vector3{0.0, 0.0, 0.0};
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "GroundController")
    {
        properties_["AccelerationLean"] = 1.0;
        properties_["AccelerationTime"] = 0.0;
        properties_["Active"] = false;
        properties_["BalanceMaxTorque"] = 10000.0;
        properties_["BalanceRigidityEnabled"] = false;
        properties_["BalanceSpeed"] = 100.0;
        properties_["DecelerationTime"] = 0.0;
        properties_["Friction"] = 2.0;
        properties_["FrictionWeight"] = 1.0;
        properties_["GroundOffset"] = 1.0;
        properties_["MoveSpeedFactor"] = 1.0;
        properties_["StandForce"] = 10000.0;
        properties_["StandSpeed"] = 100.0;
        properties_["TurnSpeedFactor"] = 1.0;
    }
    if (className_ == "GuiMain")
    {
        properties_["AbsolutePosition"] = Vector2{0.0, 0.0};
        properties_["AutoLocalize"] = true;
        properties_["ClipToDeviceSafeArea"] = true;
        properties_["DisplayOrder"] = 0.0;
        properties_["IgnoreGuiInset"] = false;
        properties_["Localize"] = true;
        properties_["RootLocalizationTable"] = Value{std::monostate{}};
        properties_["SafeAreaCompatibility"] = EnumValue{"SafeAreaCompatibility", "FullscreenExtension", 1};
        properties_["ScreenInsets"] = EnumValue{"ScreenInsets", "CoreUISafeInsets", 2};
        properties_["SelectionBehaviorDown"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorLeft"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorRight"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorUp"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionGroup"] = false;
        properties_["ZIndexBehavior"] = EnumValue{"ZIndexBehavior", "Global", 0};
    }
    if (className_ == "Handles")
    {
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Style"] = EnumValue{"HandlesStyle", "Resize", 0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
    }
    if (className_ == "HapticEffect")
    {
        properties_["Looped"] = false;
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["Radius"] = 3.0;
        properties_["Type"] = EnumValue{"HapticEffectType", "UIClick", 2};
    }
    if (className_ == "Hat")
    {
        properties_["AttachmentForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["AttachmentPoint"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["AttachmentPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["AttachmentRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["AttachmentUp"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "Hint")
    {
        properties_["Text"] = std::string{""};
    }
    if (className_ == "Hole")
    {
        properties_["FaceId"] = EnumValue{"NormalId", "Right", 0};
        properties_["InOut"] = EnumValue{"InOut", "Center", 2};
        properties_["LeftRight"] = EnumValue{"LeftRight", "Center", 1};
        properties_["TopBottom"] = EnumValue{"TopBottom", "Center", 1};
    }
    if (className_ == "HopperBin")
    {
        properties_["Active"] = false;
        properties_["BinType"] = EnumValue{"BinType", "Script", 0};
        properties_["TextureId"] = std::string{""};
    }
    if (className_ == "HumanoidDescription")
    {
        properties_["BackAccessory"] = std::string{""};
        properties_["BodyTypeScale"] = 0.30000001192092896;
        properties_["ClimbAnimation"] = 0.0;
        properties_["DepthScale"] = 1.0;
        properties_["Face"] = 0.0;
        properties_["FaceAccessory"] = std::string{""};
        properties_["FallAnimation"] = 0.0;
        properties_["FrontAccessory"] = std::string{""};
        properties_["GraphicTShirt"] = 0.0;
        properties_["HairAccessory"] = std::string{""};
        properties_["HatAccessory"] = std::string{""};
        properties_["Head"] = 0.0;
        properties_["HeadColor"] = Color3{0.0, 0.0, 0.0};
        properties_["HeadScale"] = 1.0;
        properties_["HeightScale"] = 1.0;
        properties_["IdleAnimation"] = 0.0;
        properties_["JumpAnimation"] = 0.0;
        properties_["LeftArm"] = 0.0;
        properties_["LeftArmColor"] = Color3{0.0, 0.0, 0.0};
        properties_["LeftLeg"] = 0.0;
        properties_["LeftLegColor"] = Color3{0.0, 0.0, 0.0};
        properties_["MoodAnimation"] = 0.0;
        properties_["NeckAccessory"] = std::string{""};
        properties_["Pants"] = 0.0;
        properties_["ProportionScale"] = 1.0;
        properties_["RightArm"] = 0.0;
        properties_["RightArmColor"] = Color3{0.0, 0.0, 0.0};
        properties_["RightLeg"] = 0.0;
        properties_["RightLegColor"] = Color3{0.0, 0.0, 0.0};
        properties_["RunAnimation"] = 0.0;
        properties_["Shirt"] = 0.0;
        properties_["ShouldersAccessory"] = std::string{""};
        properties_["StaticFacialAnimation"] = false;
        properties_["SwimAnimation"] = 0.0;
        properties_["Torso"] = 0.0;
        properties_["TorsoColor"] = Color3{0.0, 0.0, 0.0};
        properties_["UseAvatarSettings"] = false;
        properties_["WaistAccessory"] = std::string{""};
        properties_["WalkAnimation"] = 0.0;
        properties_["WidthScale"] = 1.0;
    }
    if (className_ == "HumanoidRigDescription")
    {
        properties_["Chest"] = Value{std::monostate{}};
        properties_["ChestRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["ChestRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["ChestSize"] = 0.0;
        properties_["ChestTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["HeadBase"] = Value{std::monostate{}};
        properties_["HeadBaseRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["HeadBaseRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["HeadBaseSize"] = 0.0;
        properties_["HeadBaseTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftAnkle"] = Value{std::monostate{}};
        properties_["LeftAnkleRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftAnkleRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftAnkleSize"] = 0.0;
        properties_["LeftAnkleTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftClavicle"] = Value{std::monostate{}};
        properties_["LeftClavicleRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftClavicleRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftClavicleSize"] = 0.0;
        properties_["LeftClavicleTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftElbow"] = Value{std::monostate{}};
        properties_["LeftElbowRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftElbowRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftElbowSize"] = 0.0;
        properties_["LeftElbowTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftHip"] = Value{std::monostate{}};
        properties_["LeftHipRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftHipRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftHipSize"] = 0.0;
        properties_["LeftHipTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftKnee"] = Value{std::monostate{}};
        properties_["LeftKneeRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftKneeRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftKneeSize"] = 0.0;
        properties_["LeftKneeTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftShoulder"] = Value{std::monostate{}};
        properties_["LeftShoulderRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftShoulderRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftShoulderSize"] = 0.0;
        properties_["LeftShoulderTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftToeBase"] = Value{std::monostate{}};
        properties_["LeftToeBaseRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftToeBaseRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftToeBaseSize"] = 0.0;
        properties_["LeftToeBaseTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["LeftWrist"] = Value{std::monostate{}};
        properties_["LeftWristRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftWristRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["LeftWristSize"] = 0.0;
        properties_["LeftWristTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Neck"] = Value{std::monostate{}};
        properties_["NeckRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["NeckRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["NeckSize"] = 0.0;
        properties_["NeckTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightAnkle"] = Value{std::monostate{}};
        properties_["RightAnkleRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightAnkleRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightAnkleSize"] = 0.0;
        properties_["RightAnkleTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightClavicle"] = Value{std::monostate{}};
        properties_["RightClavicleRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightClavicleRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightClavicleSize"] = 0.0;
        properties_["RightClavicleTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightElbow"] = Value{std::monostate{}};
        properties_["RightElbowRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightElbowRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightElbowSize"] = 0.0;
        properties_["RightElbowTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightHip"] = Value{std::monostate{}};
        properties_["RightHipRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightHipRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightHipSize"] = 0.0;
        properties_["RightHipTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightKnee"] = Value{std::monostate{}};
        properties_["RightKneeRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightKneeRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightKneeSize"] = 0.0;
        properties_["RightKneeTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightShoulder"] = Value{std::monostate{}};
        properties_["RightShoulderRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightShoulderRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightShoulderSize"] = 0.0;
        properties_["RightShoulderTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightToeBase"] = Value{std::monostate{}};
        properties_["RightToeBaseRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightToeBaseRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightToeBaseSize"] = 0.0;
        properties_["RightToeBaseTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["RightWrist"] = Value{std::monostate{}};
        properties_["RightWristRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightWristRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RightWristSize"] = 0.0;
        properties_["RightWristTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Root"] = Value{std::monostate{}};
        properties_["RootRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["RootRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["RootSize"] = 0.0;
        properties_["RootTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Spine"] = Value{std::monostate{}};
        properties_["SpineRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["SpineRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["SpineSize"] = 0.0;
        properties_["SpineTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Waist"] = Value{std::monostate{}};
        properties_["WaistRangeMax"] = Vector3{0.0, 0.0, 0.0};
        properties_["WaistRangeMin"] = Vector3{0.0, 0.0, 0.0};
        properties_["WaistSize"] = 0.0;
        properties_["WaistTposeAdjustment"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
    }
    if (className_ == "IKControl")
    {
        properties_["ChainRoot"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["EndEffector"] = Value{std::monostate{}};
        properties_["EndEffectorOffset"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Offset"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Pole"] = Value{std::monostate{}};
        properties_["Priority"] = 0.0;
        properties_["SmoothTime"] = 0.05000000074505806;
        properties_["Target"] = Value{std::monostate{}};
        properties_["Type"] = EnumValue{"IKControlType", "Transform", 0};
        properties_["Weight"] = 1.0;
    }
    if (className_ == "ImageHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.94902, 0.952941, 0.952941};
        properties_["Image"] = std::string{"rbxasset://textures/SurfacesDefault.png"};
        properties_["Size"] = Vector2{1.0, 1.0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "InputAction")
    {
        properties_["Enabled"] = true;
        properties_["PreferredBinding"] = Value{std::monostate{}};
        properties_["Type"] = EnumValue{"InputActionType", "Bool", 0};
    }
    if (className_ == "InputActionLabel")
    {
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageTransparency"] = 0.0;
        properties_["InputAction"] = Value{std::monostate{}};
        properties_["ResolvedText"] = std::string{""};
        properties_["TextColor3"] = Color3{0.105882, 0.164706, 0.207843};
        properties_["TextSize"] = 8.0;
        properties_["TextTransparency"] = 0.0;
        properties_["TextWrapped"] = false;
        properties_["TextXAlignment"] = EnumValue{"TextXAlignment", "Center", 2};
        properties_["TextYAlignment"] = EnumValue{"TextYAlignment", "Center", 1};
    }
    if (className_ == "InputBinding")
    {
        properties_["Backward"] = EnumValue{"KeyCode", "None", 0};
        properties_["ClampMagnitudeToOne"] = true;
        properties_["DisplayName"] = std::string{""};
        properties_["Down"] = EnumValue{"KeyCode", "None", 0};
        properties_["Forward"] = EnumValue{"KeyCode", "None", 0};
        properties_["KeyCode"] = EnumValue{"KeyCode", "None", 0};
        properties_["Left"] = EnumValue{"KeyCode", "None", 0};
        properties_["PointerIndex"] = 0.0;
        properties_["PressedThreshold"] = 0.5;
        properties_["PrimaryModifier"] = EnumValue{"KeyCode", "None", 0};
        properties_["ReleasedThreshold"] = 0.20000000298023224;
        properties_["ResponseCurve"] = 1.0;
        properties_["Right"] = EnumValue{"KeyCode", "None", 0};
        properties_["Scale"] = 1.0;
        properties_["SecondaryModifier"] = EnumValue{"KeyCode", "None", 0};
        properties_["Type"] = EnumValue{"InputBindingType", "Automatic", 0};
        properties_["UIButton"] = Value{std::monostate{}};
        properties_["UIModifier"] = Value{std::monostate{}};
        properties_["Up"] = EnumValue{"KeyCode", "None", 0};
        properties_["Vector2Scale"] = Vector2{1.0, 1.0};
        properties_["Vector3Scale"] = Vector3{1.0, 1.0, 1.0};
    }
    if (className_ == "InputContext")
    {
        properties_["Enabled"] = true;
        properties_["Priority"] = 1000.0;
        properties_["Sink"] = false;
    }
    if (className_ == "IntConstrainedValue")
    {
        properties_["ConstrainedValue"] = 0.0;
        properties_["MaxValue"] = 10.0;
        properties_["MinValue"] = 0.0;
        properties_["Value"] = 0.0;
    }
    if (className_ == "IntersectOperation")
    {
        properties_["MeshSize"] = Vector3{1.0, 1.0, 1.0};
        properties_["UsePartColor"] = false;
    }
    if (className_ == "Keyframe")
    {
        properties_["Time"] = 0.0;
    }
    if (className_ == "KeyframeMarker")
    {
        properties_["Value"] = std::string{""};
    }
    if (className_ == "KeyframeSequence")
    {
        properties_["Length"] = 0.0;
        properties_["Loop"] = true;
        properties_["Priority"] = EnumValue{"AnimationPriority", "Action", 2};
    }
    if (className_ == "LineForce")
    {
        properties_["Active"] = false;
        properties_["ApplyAtCenterOfMass"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["InverseSquareLaw"] = false;
        properties_["Magnitude"] = 1000.0;
        properties_["MaxForce"] = std::numeric_limits<double>::infinity();
        properties_["ReactionForceEnabled"] = false;
        properties_["Visible"] = false;
    }
    if (className_ == "LineHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Length"] = 5.0;
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Thickness"] = 1.0;
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "LinearVelocity")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["ForceLimitMode"] = EnumValue{"ForceLimitMode", "Magnitude", 0};
        properties_["ForceLimitsEnabled"] = true;
        properties_["LineDirection"] = Vector3{1.0, 0.0, 0.0};
        properties_["LineVelocity"] = -0.0;
        properties_["MaxAxesForce"] = Vector3{1000.0, 1000.0, 1000.0};
        properties_["MaxForce"] = 1000.0;
        properties_["MaxPlanarAxesForce"] = Vector2{1000.0, 1000.0};
        properties_["PlaneVelocity"] = Vector2{0.0, 0.0};
        properties_["PrimaryTangentAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["ReactionForceEnabled"] = true;
        properties_["RelativeTo"] = EnumValue{"ActuatorRelativeTo", "World", 2};
        properties_["SecondaryTangentAxis"] = Vector3{0.0, 1.0, 0.0};
        properties_["VectorVelocity"] = Vector3{0.0, 0.0, 0.0};
        properties_["VelocityConstraintMode"] = EnumValue{"VelocityConstraintMode", "Vector", 2};
        properties_["Visible"] = false;
    }
    if (className_ == "LocalizationTable")
    {
        properties_["DevelopmentLanguage"] = std::string{"en-us"};
        properties_["Root"] = Value{std::monostate{}};
        properties_["SourceLocaleId"] = std::string{"en-us"};
    }
    if (className_ == "MakeupDescription")
    {
        properties_["AssetId"] = 0.0;
        properties_["Instance"] = Value{std::monostate{}};
        properties_["MakeupType"] = EnumValue{"MakeupType", "Face", 0};
        properties_["Order"] = 0.0;
    }
    if (className_ == "ManualGlue")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "ManualWeld")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "MarkerCurve")
    {
        properties_["Length"] = 0.0;
    }
    if (className_ == "MaterialVariant")
    {
        properties_["AlphaMode"] = EnumValue{"AlphaMode", "Opaque", 3};
        properties_["CustomPhysicalProperties"] = Value{std::monostate{}};
        properties_["EmissiveStrength"] = 1.0;
        properties_["EmissiveTint"] = Color3{1.0, 1.0, 1.0};
        properties_["MaterialPattern"] = EnumValue{"MaterialPattern", "Regular", 0};
        properties_["StudsPerTile"] = 10.0;
    }
    if (className_ == "Message")
    {
        properties_["Text"] = std::string{""};
    }
    if (className_ == "MotorFeature")
    {
        properties_["FaceId"] = EnumValue{"NormalId", "Right", 0};
        properties_["InOut"] = EnumValue{"InOut", "Center", 2};
        properties_["LeftRight"] = EnumValue{"LeftRight", "Center", 1};
        properties_["TopBottom"] = EnumValue{"TopBottom", "Center", 1};
    }
    if (className_ == "NoCollisionConstraint")
    {
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
    }
    if (className_ == "NumberPose")
    {
        properties_["EasingDirection"] = EnumValue{"PoseEasingDirection", "In", 0};
        properties_["EasingStyle"] = EnumValue{"PoseEasingStyle", "Linear", 0};
        properties_["Value"] = 0.0;
        properties_["Weight"] = 1.0;
    }
    if (className_ == "Pants")
    {
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["PantsTemplate"] = std::string{""};
    }
    if (className_ == "PathfindingLink")
    {
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["IsBidirectional"] = true;
        properties_["Label"] = std::string{""};
    }
    if (className_ == "PathfindingModifier")
    {
        properties_["Label"] = std::string{""};
        properties_["PassThrough"] = false;
    }
    if (className_ == "PitchShiftSoundEffect")
    {
        properties_["Enabled"] = true;
        properties_["Octave"] = 1.25;
        properties_["Priority"] = 0.0;
    }
    if (className_ == "Plane")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["Visible"] = false;
    }
    if (className_ == "PlaneConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["Visible"] = false;
    }
    if (className_ == "Player")
    {
        properties_["Character"] = Value{std::monostate{}};
    }
    if (className_ == "PlayerControlState")
    {
        properties_["Owner"] = Value{std::monostate{}};
    }
    if (className_ == "PluginAction")
    {
        properties_["ActionId"] = std::string{""};
        properties_["AllowBinding"] = true;
        properties_["StatusTip"] = std::string{""};
    }
    if (className_ == "Pose")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["EasingDirection"] = EnumValue{"PoseEasingDirection", "In", 0};
        properties_["EasingStyle"] = EnumValue{"PoseEasingStyle", "Linear", 0};
        properties_["MaskWeight"] = 0.0;
        properties_["Weight"] = 1.0;
    }
    if (className_ == "PrismaticConstraint")
    {
        properties_["Active"] = false;
        properties_["ActuatorType"] = EnumValue{"ActuatorType", "None", 0};
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["CurrentPosition"] = 0.0;
        properties_["Enabled"] = true;
        properties_["LimitsEnabled"] = false;
        properties_["LinearResponsiveness"] = 45.0;
        properties_["LowerLimit"] = 0.0;
        properties_["MotorMaxAcceleration"] = std::numeric_limits<double>::infinity();
        properties_["MotorMaxForce"] = 0.0;
        properties_["Restitution"] = 0.0;
        properties_["ServoMaxForce"] = 0.0;
        properties_["Size"] = 0.15000000596046448;
        properties_["SoftlockServoUponReachingTarget"] = false;
        properties_["Speed"] = 0.0;
        properties_["TargetPosition"] = 0.0;
        properties_["UpperLimit"] = 5.0;
        properties_["Velocity"] = 0.0;
        properties_["Visible"] = false;
    }
    if (className_ == "ProceduralModel")
    {
        properties_["GenerationError"] = std::string{""};
        properties_["Generator"] = Value{std::monostate{}};
        properties_["Size"] = Vector3{12.0, 12.0, 12.0};
    }
    if (className_ == "PyramidHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Height"] = 2.0;
        properties_["Shading"] = EnumValue{"AdornShading", "Default", 0};
        properties_["Sides"] = 4.0;
        properties_["Size"] = 1.0;
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "ReflectionMetadataClass")
    {
        properties_["Browsable"] = true;
        properties_["ClassCategory"] = std::string{""};
        properties_["ClientOnly"] = false;
        properties_["Constraint"] = std::string{""};
        properties_["Deprecated"] = false;
        properties_["EditingDisabled"] = false;
        properties_["EditorType"] = std::string{""};
        properties_["ExplorerImageIndex"] = 0.0;
        properties_["ExplorerOrder"] = 2147483647.0;
        properties_["FFlag"] = std::string{""};
        properties_["Insertable"] = true;
        properties_["IsBackend"] = false;
        properties_["PreferredParent"] = std::string{""};
        properties_["PropertyOrder"] = 5000.0;
        properties_["ScriptContext"] = std::string{""};
        properties_["ServerOnly"] = false;
        properties_["SliderScaling"] = std::string{""};
        properties_["UIMaximum"] = 0.0;
        properties_["UIMinimum"] = 0.0;
        properties_["UINumTicks"] = 0.0;
    }
    if (className_ == "ReflectionMetadataEnum")
    {
        properties_["Browsable"] = true;
        properties_["ClassCategory"] = std::string{""};
        properties_["ClientOnly"] = false;
        properties_["Constraint"] = std::string{""};
        properties_["Deprecated"] = false;
        properties_["EditingDisabled"] = false;
        properties_["EditorType"] = std::string{""};
        properties_["FFlag"] = std::string{""};
        properties_["IsBackend"] = false;
        properties_["PropertyOrder"] = 5000.0;
        properties_["ScriptContext"] = std::string{""};
        properties_["ServerOnly"] = false;
        properties_["SliderScaling"] = std::string{""};
        properties_["UIMaximum"] = 0.0;
        properties_["UIMinimum"] = 0.0;
        properties_["UINumTicks"] = 0.0;
    }
    if (className_ == "ReflectionMetadataEnumItem")
    {
        properties_["Browsable"] = true;
        properties_["ClassCategory"] = std::string{""};
        properties_["ClientOnly"] = false;
        properties_["Constraint"] = std::string{""};
        properties_["Deprecated"] = false;
        properties_["EditingDisabled"] = false;
        properties_["EditorType"] = std::string{""};
        properties_["FFlag"] = std::string{""};
        properties_["IsBackend"] = false;
        properties_["PropertyOrder"] = 5000.0;
        properties_["ScriptContext"] = std::string{""};
        properties_["ServerOnly"] = false;
        properties_["SliderScaling"] = std::string{""};
        properties_["UIMaximum"] = 0.0;
        properties_["UIMinimum"] = 0.0;
        properties_["UINumTicks"] = 0.0;
    }
    if (className_ == "ReflectionMetadataMember")
    {
        properties_["Browsable"] = true;
        properties_["ClassCategory"] = std::string{""};
        properties_["ClientOnly"] = false;
        properties_["Constraint"] = std::string{""};
        properties_["Deprecated"] = false;
        properties_["EditingDisabled"] = false;
        properties_["EditorType"] = std::string{""};
        properties_["FFlag"] = std::string{""};
        properties_["IsBackend"] = false;
        properties_["PropertyOrder"] = 5000.0;
        properties_["ScriptContext"] = std::string{""};
        properties_["ServerOnly"] = false;
        properties_["SliderScaling"] = std::string{""};
        properties_["UIMaximum"] = 0.0;
        properties_["UIMinimum"] = 0.0;
        properties_["UINumTicks"] = 0.0;
    }
    if (className_ == "RenderingTest")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["ComparisonDiffThreshold"] = 10.0;
        properties_["ComparisonMethod"] = EnumValue{"RenderingTestComparisonMethod", "psnr", 0};
        properties_["ComparisonPsnrThreshold"] = 50.0;
        properties_["Description"] = std::string{""};
        properties_["FieldOfView"] = 70.0;
        properties_["Orientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["PerfTest"] = false;
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["QualityAuto"] = false;
        properties_["QualityLevel"] = 21.0;
        properties_["RenderingTestFrameCount"] = 20.0;
        properties_["ShouldSkip"] = false;
        properties_["Ticket"] = std::string{""};
        properties_["Timeout"] = 30.0;
    }
    if (className_ == "ReverbSoundEffect")
    {
        properties_["DecayTime"] = 1.5;
        properties_["Density"] = 1.0;
        properties_["Diffusion"] = 1.0;
        properties_["DryLevel"] = -6.0;
        properties_["Enabled"] = true;
        properties_["Priority"] = 0.0;
        properties_["WetLevel"] = 0.0;
    }
    if (className_ == "RigidConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["Visible"] = false;
    }
    if (className_ == "RocketPropulsion")
    {
        properties_["CartoonFactor"] = 0.699999988079071;
        properties_["MaxSpeed"] = 30.0;
        properties_["MaxThrust"] = 4000.0;
        properties_["MaxTorque"] = Vector3{400000.0, 400000.0, 0.0};
        properties_["Target"] = Value{std::monostate{}};
        properties_["TargetOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["TargetRadius"] = 4.0;
        properties_["ThrustD"] = 0.0010000000474974513;
        properties_["ThrustP"] = 5.0;
        properties_["TurnD"] = 500.0;
        properties_["TurnP"] = 3000.0;
    }
    if (className_ == "Rotate")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "RotateP")
    {
        properties_["Active"] = false;
        properties_["BaseAngle"] = 0.0;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "RotateV")
    {
        properties_["Active"] = false;
        properties_["BaseAngle"] = 0.0;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "RotationCurve")
    {
        properties_["Length"] = 0.0;
    }
    if (className_ == "SelectionPartLasso")
    {
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Humanoid"] = Value{std::monostate{}};
        properties_["Part"] = Value{std::monostate{}};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
    }
    if (className_ == "SelectionPointLasso")
    {
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Humanoid"] = Value{std::monostate{}};
        properties_["Point"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
    }
    if (className_ == "Shirt")
    {
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["ShirtTemplate"] = std::string{""};
    }
    if (className_ == "ShirtGraphic")
    {
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["Graphic"] = std::string{""};
    }
    if (className_ == "SkateboardController")
    {
        properties_["Steer"] = 0.0;
        properties_["Throttle"] = 0.0;
    }
    if (className_ == "SkateboardPlatform")
    {
        properties_["Controller"] = Value{std::monostate{}};
        properties_["ControllingHumanoid"] = Value{std::monostate{}};
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["Steer"] = 0.0;
        properties_["StickyWheels"] = true;
        properties_["Throttle"] = 0.0;
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "Sky")
    {
        properties_["CelestialBodiesShown"] = true;
        properties_["MoonAngularSize"] = 11.0;
        properties_["MoonTextureId"] = std::string{"rbxasset://sky/moon.jpg"};
        properties_["SkyboxBk"] = std::string{"rbxasset://textures/sky/sky512_bk.tex"};
        properties_["SkyboxDn"] = std::string{"rbxasset://textures/sky/sky512_dn.tex"};
        properties_["SkyboxFt"] = std::string{"rbxasset://textures/sky/sky512_ft.tex"};
        properties_["SkyboxLf"] = std::string{"rbxasset://textures/sky/sky512_lf.tex"};
        properties_["SkyboxOrientation"] = Vector3{0.0, 0.0, 0.0};
        properties_["SkyboxRt"] = std::string{"rbxasset://textures/sky/sky512_rt.tex"};
        properties_["SkyboxUp"] = std::string{"rbxasset://textures/sky/sky512_up.tex"};
        properties_["StarCount"] = 3000.0;
        properties_["SunAngularSize"] = 21.0;
        properties_["SunTextureId"] = std::string{"rbxasset://sky/sun.jpg"};
    }
    if (className_ == "Smoke")
    {
        properties_["Color"] = Color3{1.0, 1.0, 1.0};
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["TimeScale"] = 1.0;
    }
    if (className_ == "Snap")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "SoundGroup")
    {
        properties_["Volume"] = 0.5;
    }
    if (className_ == "Sparkles")
    {
        properties_["Color"] = Color3{1.0, 1.0, 1.0};
        properties_["Enabled"] = true;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["SparkleColor"] = Color3{0.564706, 0.0980392, 1.0};
        properties_["TimeScale"] = 1.0;
    }
    if (className_ == "SphereHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Radius"] = 1.0;
        properties_["Shading"] = EnumValue{"AdornShading", "Default", 0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "StyleDerive")
    {
        properties_["Priority"] = 0.0;
        properties_["StyleSheet"] = Value{std::monostate{}};
    }
    if (className_ == "StyleLink")
    {
        properties_["StyleSheet"] = Value{std::monostate{}};
    }
    if (className_ == "StyleQuery")
    {
        properties_["IsActive"] = false;
    }
    if (className_ == "StyleRule")
    {
        properties_["Priority"] = 0.0;
        properties_["Selector"] = std::string{""};
        properties_["SelectorError"] = std::string{""};
    }
    if (className_ == "SunRaysEffect")
    {
        properties_["Enabled"] = true;
        properties_["Intensity"] = 0.25;
        properties_["Spread"] = 1.0;
    }
    if (className_ == "SurfaceAppearance")
    {
        properties_["AlphaMode"] = EnumValue{"AlphaMode", "Overlay", 0};
        properties_["Color"] = Color3{1.0, 1.0, 1.0};
        properties_["EmissiveStrength"] = 1.0;
        properties_["EmissiveTint"] = Color3{1.0, 1.0, 1.0};
        properties_["ResampleMode"] = EnumValue{"ResamplerMode", "Default", 0};
    }
    if (className_ == "SurfaceSelection")
    {
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["TargetSurface"] = EnumValue{"NormalId", "Right", 0};
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
    }
    if (className_ == "SwimController")
    {
        properties_["AccelerationTime"] = 0.0;
        properties_["Active"] = false;
        properties_["BalanceRigidityEnabled"] = false;
        properties_["MoveSpeedFactor"] = 1.0;
        properties_["PitchMaxTorque"] = 10000.0;
        properties_["PitchSpeedFactor"] = 1.0;
        properties_["RollMaxTorque"] = 10000.0;
        properties_["RollSpeedFactor"] = 1.0;
    }
    if (className_ == "TeleportOptions")
    {
        properties_["ReservedServerAccessCode"] = std::string{""};
        properties_["ServerInstanceId"] = std::string{""};
        properties_["ShouldReserveServer"] = false;
    }
    if (className_ == "TerrainDetail")
    {
        properties_["EmissiveStrength"] = 1.0;
        properties_["EmissiveTint"] = Color3{1.0, 1.0, 1.0};
        properties_["Face"] = EnumValue{"TerrainFace", "Side", 1};
        properties_["MaterialPattern"] = EnumValue{"MaterialPattern", "Regular", 0};
        properties_["StudsPerTile"] = 10.0;
    }
    if (className_ == "TerrainRegion")
    {
        properties_["IsSmooth"] = true;
        properties_["SizeInCells"] = Vector3{1.0, 1.0, 1.0};
    }
    if (className_ == "TextChannel")
    {
        properties_["DirectChatRequester"] = Value{std::monostate{}};
    }
    if (className_ == "TextChannelWindow")
    {
        properties_["Target"] = Value{std::monostate{}};
    }
    if (className_ == "TextChatCommand")
    {
        properties_["AutocompleteVisible"] = true;
        properties_["Enabled"] = true;
        properties_["PrimaryAlias"] = std::string{""};
        properties_["SecondaryAlias"] = std::string{""};
    }
    if (className_ == "TextChatMessageProperties")
    {
        properties_["PrefixText"] = std::string{""};
        properties_["Text"] = std::string{""};
        properties_["Translation"] = std::string{""};
    }
    if (className_ == "TextGenerator")
    {
        properties_["Seed"] = 0.0;
        properties_["SystemPrompt"] = std::string{""};
        properties_["Temperature"] = 0.699999988079071;
        properties_["TopP"] = 0.8999999761581421;
    }
    if (className_ == "Torque")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["RelativeTo"] = EnumValue{"ActuatorRelativeTo", "Attachment0", 0};
        properties_["Torque"] = Vector3{0.0, 0.0, 0.0};
        properties_["Visible"] = false;
    }
    if (className_ == "TorsionSpringConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Coils"] = 8.0;
        properties_["CurrentAngle"] = 0.0;
        properties_["Damping"] = 0.009999999776482582;
        properties_["Enabled"] = true;
        properties_["LimitEnabled"] = false;
        properties_["LimitsEnabled"] = false;
        properties_["MaxAngle"] = 45.0;
        properties_["MaxTorque"] = std::numeric_limits<double>::infinity();
        properties_["Radius"] = 0.4000000059604645;
        properties_["Restitution"] = 0.0;
        properties_["Stiffness"] = 100.0;
        properties_["Visible"] = false;
    }
    if (className_ == "TremoloSoundEffect")
    {
        properties_["Depth"] = 1.0;
        properties_["Duty"] = 0.5;
        properties_["Enabled"] = true;
        properties_["Frequency"] = 5.0;
        properties_["Priority"] = 0.0;
    }
    if (className_ == "UIDragDetector")
    {
        properties_["ActivatedCursorIcon"] = std::string{""};
        properties_["BoundingBehavior"] = EnumValue{"UIDragDetectorBoundingBehavior", "Automatic", 0};
        properties_["BoundingUI"] = Value{std::monostate{}};
        properties_["CursorIcon"] = std::string{""};
        properties_["DragAxis"] = Vector2{1.0, 0.0};
        properties_["DragRelativity"] = EnumValue{"UIDragDetectorDragRelativity", "Absolute", 0};
        properties_["DragRotation"] = 0.0;
        properties_["DragSpace"] = EnumValue{"UIDragDetectorDragSpace", "Parent", 0};
        properties_["DragStyle"] = EnumValue{"UIDragDetectorDragStyle", "TranslatePlane", 0};
        properties_["DragUDim2"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["Enabled"] = true;
        properties_["MaxDragAngle"] = 0.0;
        properties_["MaxDragTranslation"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["MinDragAngle"] = 0.0;
        properties_["MinDragTranslation"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["ReferenceUIInstance"] = Value{std::monostate{}};
        properties_["ResponseStyle"] = EnumValue{"UIDragDetectorResponseStyle", "Offset", 0};
        properties_["SelectionModeDragSpeed"] = UDim2{UDim{0.0, 300}, UDim{0.0, 300}};
        properties_["SelectionModeRotateSpeed"] = 90.0;
        properties_["UIDragSpeedAxisMapping"] = EnumValue{"UIDragSpeedAxisMapping", "XY", 0};
    }
    if (className_ == "UIFlexItem")
    {
        properties_["FlexMode"] = EnumValue{"UIFlexMode", "None", 0};
        properties_["GrowRatio"] = 0.0;
        properties_["ShrinkRatio"] = 0.0;
    }
    if (className_ == "UIShadow")
    {
        properties_["BlurRadius"] = UDim{0.0, 0};
        properties_["Color"] = Color3{0.0, 0.0, 0.0};
        properties_["Enabled"] = true;
        properties_["Inset"] = false;
        properties_["Mode"] = EnumValue{"ApplyShadowMode", "Shape", 0};
        properties_["Offset"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["ShowBehindParent"] = true;
        properties_["Spread"] = UDim2{UDim{0.0, 0}, UDim{0.0, 0}};
        properties_["Transparency"] = 0.0;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "UniversalConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["LimitsEnabled"] = false;
        properties_["MaxAngle"] = 45.0;
        properties_["Radius"] = 0.20000000298023224;
        properties_["Restitution"] = 0.0;
        properties_["Visible"] = false;
    }
    if (className_ == "ValueCurve")
    {
        properties_["Length"] = 0.0;
        properties_["ValueType"] = std::string{"nil"};
    }
    if (className_ == "VectorForce")
    {
        properties_["Active"] = false;
        properties_["ApplyAtCenterOfMass"] = false;
        properties_["Attachment0"] = Value{std::monostate{}};
        properties_["Attachment1"] = Value{std::monostate{}};
        properties_["Enabled"] = true;
        properties_["Force"] = Vector3{1000.0, 0.0, 0.0};
        properties_["RelativeTo"] = EnumValue{"ActuatorRelativeTo", "Attachment0", 0};
        properties_["Visible"] = false;
    }
    if (className_ == "VelocityMotor")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["C1"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["CurrentAngle"] = 0.0;
        properties_["DesiredAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Hole"] = Value{std::monostate{}};
        properties_["MaxVelocity"] = 0.0;
        properties_["Part0"] = Value{std::monostate{}};
        properties_["Part1"] = Value{std::monostate{}};
        properties_["part1"] = Value{std::monostate{}};
    }
    if (className_ == "VideoDisplay")
    {
        properties_["ResampleMode"] = EnumValue{"ResamplerMode", "Default", 0};
        properties_["ScaleType"] = EnumValue{"ScaleType", "Stretch", 0};
        properties_["TileSize"] = UDim2{UDim{1.0, 0}, UDim{1.0, 0}};
        properties_["VideoColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["VideoRectOffset"] = Vector2{0.0, 0.0};
        properties_["VideoRectSize"] = Vector2{0.0, 0.0};
        properties_["VideoTransparency"] = 0.0;
    }
    if (className_ == "VideoPlayer")
    {
        properties_["IsLoaded"] = false;
        properties_["IsPlaying"] = false;
        properties_["Looping"] = false;
        properties_["PlaybackSpeed"] = 1.0;
        properties_["Resolution"] = Vector2{0.0, 0.0};
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["Volume"] = 1.0;
    }
    if (className_ == "ViewportCamera")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 20.0, 20.0}, {1.0, 0.0, -0.0, -0.0, 0.707106829, 0.707106829, 0.0, -0.707106829, 0.707106829}};
        properties_["CameraSubject"] = Value{std::monostate{}};
        properties_["CameraType"] = EnumValue{"CameraType", "Fixed", 0};
        properties_["CoordinateFrame"] = CFrame{Vector3{0.0, 20.0, 20.0}, {1.0, 0.0, -0.0, -0.0, 0.707106829, 0.707106829, 0.0, -0.707106829, 0.707106829}};
        properties_["DiagonalFieldOfView"] = 88.87653350830078;
        properties_["FieldOfView"] = 70.0;
        properties_["FieldOfViewMode"] = EnumValue{"FieldOfViewMode", "Vertical", 0};
        properties_["Focus"] = CFrame{Vector3{0.0, 0.0, -5.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["HeadLocked"] = true;
        properties_["HeadScale"] = 1.0;
        properties_["MaxAxisFieldOfView"] = 70.0;
        properties_["NearPlaneZ"] = -0.5;
        properties_["VRTiltAndRollEnabled"] = false;
        properties_["ViewportSize"] = Vector2{1.0, 1.0};
        properties_["focus"] = CFrame{Vector3{0.0, 0.0, -5.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
    }
    if (className_ == "Wire")
    {
        properties_["Connected"] = false;
        properties_["SourceInstance"] = Value{std::monostate{}};
        properties_["SourceName"] = std::string{"Output"};
        properties_["TargetInstance"] = Value{std::monostate{}};
        properties_["TargetName"] = std::string{"Input"};
    }
    if (className_ == "WireframeHandleAdornment")
    {
        properties_["AdornCullingMode"] = EnumValue{"AdornCullingMode", "Automatic", 0};
        properties_["Adornee"] = Value{std::monostate{}};
        properties_["AlwaysOnTop"] = false;
        properties_["CFrame"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Color3"] = Color3{0.0509804, 0.411765, 0.67451};
        properties_["Scale"] = Vector3{1.0, 1.0, 1.0};
        properties_["SizeRelativeOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["Thickness"] = 1.0;
        properties_["Transparency"] = 0.0;
        properties_["Visible"] = true;
        properties_["ZIndex"] = -1.0;
    }
    if (className_ == "WorldModel")
    {
        properties_["UseWorkspaceCollisionGroups"] = false;
    }
    if (className_ == "WrapDeformer")
    {
        properties_["CageOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["ImportOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
    }
    if (className_ == "WrapLayer")
    {
        properties_["AutoSkin"] = EnumValue{"WrapLayerAutoSkin", "Disabled", 0};
        properties_["CageOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Enabled"] = true;
        properties_["ImportOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["Order"] = 1.0;
        properties_["Puffiness"] = 1.0;
        properties_["ReferenceOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
    }
    if (className_ == "WrapTarget")
    {
        properties_["CageOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
        properties_["ImportOriginWorld"] = CFrame{Vector3{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0}};
    }
    if (className_ == "WrapTextureTransfer")
    {
        properties_["UVMaxBound"] = Vector2{-std::numeric_limits<double>::infinity(), -std::numeric_limits<double>::infinity()};
        properties_["UVMinBound"] = Vector2{std::numeric_limits<double>::infinity(), std::numeric_limits<double>::infinity()};
    }

    // *** 324 CAPTURED DEFAULTS, 18 CLASSES, ONE PASS. *** These are members a
    // real client has that this host did not, taken from the forward canary and
    // read off a live client in a single probe (BULKPROP1, 2026-08-31). Every
    // value here is MEASURED -- none is a documented default or a guess.
    //
    // Properties are the tractable half of the forward gap precisely because a
    // property IS a default: it can be read once and written down. The 875
    // absent FUNCTIONS cannot be treated this way; they need behaviour.
    //
    // 17 captured values are NOT here, because their types need a record this
    // seeding path cannot build: Content (7), BrickColor (6), NumberSequence (3)
    // and ColorSequence (1). They are listed in the probe output and remain
    // absent rather than being approximated with a wrong type.
    if (className_ == "AlignOrientation")
    {
        properties_["Active"] = false;
        properties_["AlignType"] = EnumValue{"AlignType", "AllAxes", 5};
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["CFrame"] = CFrame{};
        properties_["Enabled"] = true;
        properties_["LookAtPosition"] = Vector3{0.0, 0.0, 0.0};
        properties_["MaxAngularVelocity"] = std::numeric_limits<double>::infinity();
        properties_["MaxTorque"] = 10000.0;
        properties_["Mode"] = EnumValue{"OrientationAlignmentMode", "TwoAttachment", 1};
        properties_["PrimaryAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["PrimaryAxisOnly"] = false;
        properties_["ReactionTorqueEnabled"] = false;
        properties_["Responsiveness"] = 10.0;
        properties_["RigidityEnabled"] = false;
        properties_["SecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
        properties_["Visible"] = false;
    }
    if (className_ == "AlignPosition")
    {
        properties_["Active"] = false;
        properties_["ApplyAtCenterOfMass"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Enabled"] = true;
        properties_["ForceLimitMode"] = EnumValue{"ForceLimitMode", "Magnitude", 0};
        properties_["ForceRelativeTo"] = EnumValue{"ActuatorRelativeTo", "World", 2};
        properties_["MaxAxesForce"] = Vector3{10000.0, 10000.0, 10000.0};
        properties_["MaxForce"] = 10000.0;
        properties_["MaxVelocity"] = std::numeric_limits<double>::infinity();
        properties_["Mode"] = EnumValue{"PositionAlignmentMode", "TwoAttachment", 1};
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["ReactionForceEnabled"] = false;
        properties_["Responsiveness"] = 10.0;
        properties_["RigidityEnabled"] = false;
        properties_["Visible"] = false;
    }
    if (className_ == "BallSocketConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Enabled"] = true;
        properties_["LimitsEnabled"] = false;
        properties_["MaxFrictionTorque"] = 0.0;
        properties_["Radius"] = 0.15000000596046448;
        properties_["Restitution"] = 0.0;
        properties_["TwistLimitsEnabled"] = false;
        properties_["TwistLowerAngle"] = -45.0;
        properties_["TwistUpperAngle"] = 45.0;
        properties_["UpperAngle"] = 45.0;
        properties_["Visible"] = false;
    }
    if (className_ == "BillboardGui")
    {
        properties_["AbsolutePosition"] = Vector2{0.0, 0.0};
        properties_["Active"] = false;
        properties_["Adornee"] = std::monostate{};
        properties_["AutoLocalize"] = true;
        properties_["Brightness"] = 1.0;
        properties_["ClipsDescendants"] = false;
        properties_["CurrentDistance"] = 0.0;
        properties_["DistanceLowerLimit"] = 0.0;
        properties_["DistanceStep"] = 0.0;
        properties_["DistanceUpperLimit"] = -1.0;
        properties_["ExtentsOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["ExtentsOffsetWorldSpace"] = Vector3{0.0, 0.0, 0.0};
        properties_["Localize"] = true;
        properties_["PlayerToHideFrom"] = std::monostate{};
        properties_["RootLocalizationTable"] = std::monostate{};
        properties_["SelectionBehaviorDown"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorLeft"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorRight"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorUp"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionGroup"] = false;
        properties_["StudsOffset"] = Vector3{0.0, 0.0, 0.0};
        properties_["StudsOffsetWorldSpace"] = Vector3{0.0, 0.0, 0.0};
        properties_["ZIndexBehavior"] = EnumValue{"ZIndexBehavior", "Global", 0};
    }
    if (className_ == "Bone")
    {
        properties_["Axis"] = Vector3{1.0, 0.0, 0.0};
        properties_["CFrame"] = CFrame{};
        properties_["Orientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["Position"] = Vector3{0.0, 0.0, 0.0};
        properties_["Rotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["SecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
        properties_["Transform"] = CFrame{};
        properties_["TransformedCFrame"] = CFrame{};
        properties_["TransformedWorldCFrame"] = CFrame{};
        properties_["Visible"] = false;
        properties_["WorldAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["WorldCFrame"] = CFrame{};
        properties_["WorldOrientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["WorldPosition"] = Vector3{0.0, 0.0, 0.0};
        properties_["WorldRotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["WorldSecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "Decal")
    {
        properties_["AutoLocalize"] = true;
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["ColorMap"] = std::string("");
        properties_["EmissiveStrength"] = 1.0;
        properties_["EmissiveTint"] = Color3{1.0, 1.0, 1.0};
        properties_["Face"] = EnumValue{"NormalId", "Front", 5};
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Rotation"] = 0.0;
        properties_["Shiny"] = 20.0;
        properties_["Specular"] = 0.0;
        properties_["Texture"] = std::string("");
        properties_["Transparency"] = 0.0;
        properties_["UVOffset"] = Vector2{0.0, 0.0};
        properties_["UVScale"] = Vector2{1.0, 1.0};
        properties_["ZIndex"] = 1.0;
    }
    if (className_ == "DraggerService")
    {
        properties_["AlignDraggedObjects"] = true;
        properties_["AngleSnapEnabled"] = true;
        properties_["AngleSnapIncrement"] = 45.0;
        properties_["AnimateHover"] = false;
        properties_["CollisionsEnabled"] = false;
        properties_["DraggerCoordinateSpace"] = EnumValue{"DraggerCoordinateSpace", "Object", 0};
        properties_["DraggerMovementMode"] = EnumValue{"DraggerMovementMode", "Geometric", 0};
        properties_["GeometrySnapColor"] = Color3{1.0, 0.0, 1.0};
        properties_["HoverAnimateFrequency"] = 1.0;
        properties_["HoverThickness"] = 4.0;
        properties_["JointsEnabled"] = false;
        properties_["LinearSnapEnabled"] = true;
        properties_["LinearSnapIncrement"] = 1.0;
        properties_["ShowHover"] = true;
        properties_["ShowPivotIndicator"] = false;
    }
    if (className_ == "HingeConstraint")
    {
        properties_["Active"] = false;
        properties_["ActuatorType"] = EnumValue{"ActuatorType", "None", 0};
        properties_["AngularResponsiveness"] = 45.0;
        properties_["AngularSpeed"] = 0.0;
        properties_["AngularVelocity"] = 0.0;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["CurrentAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["LimitsEnabled"] = false;
        properties_["LowerAngle"] = -45.0;
        properties_["MotorMaxAcceleration"] = 500000.0;
        properties_["MotorMaxTorque"] = 0.0;
        properties_["Radius"] = 0.15000000596046448;
        properties_["Restitution"] = 0.0;
        properties_["ServoMaxTorque"] = 0.0;
        properties_["SoftlockServoUponReachingTarget"] = false;
        properties_["TargetAngle"] = 0.0;
        properties_["UpperAngle"] = 45.0;
        properties_["Visible"] = false;
    }
    if (className_ == "ParticleEmitter")
    {
        properties_["Acceleration"] = Vector3{0.0, 0.0, 0.0};
        properties_["Brightness"] = 1.0;
        properties_["EmissionDirection"] = EnumValue{"NormalId", "Top", 1};
        properties_["Enabled"] = true;
        properties_["FlipbookBlendFrames"] = true;
        properties_["FlipbookFramerate"] = NumberRange{1.0, 1.0};
        properties_["FlipbookIncompatible"] = std::string("Particle texture must be 1024 by 1024 to use flipbooks.");
        properties_["FlipbookLayout"] = EnumValue{"ParticleFlipbookLayout", "None", 0};
        properties_["FlipbookMode"] = EnumValue{"ParticleFlipbookMode", "Loop", 0};
        properties_["FlipbookSizeX"] = 1.0;
        properties_["FlipbookSizeY"] = 1.0;
        properties_["FlipbookStartRandom"] = false;
        properties_["LightInfluence"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["LockedToPart"] = false;
        properties_["RotSpeed"] = NumberRange{0.0, 0.0};
        properties_["Rotation"] = NumberRange{0.0, 0.0};
        properties_["ShapeInOut"] = EnumValue{"ParticleEmitterShapeInOut", "Outward", 0};
        properties_["ShapePartial"] = 1.0;
        properties_["ShapeStyle"] = EnumValue{"ParticleEmitterShapeStyle", "Volume", 0};
        properties_["Texture"] = std::string("rbxasset://textures/particles/sparkles_main.dds");
        properties_["TimeScale"] = 1.0;
        properties_["VelocityInheritance"] = 0.0;
        properties_["VelocitySpread"] = 0.0;
        properties_["WindAffectsDrag"] = false;
        properties_["ZOffset"] = 0.0;
    }
    if (className_ == "ProximityPrompt")
    {
        properties_["ActionText"] = std::string("Interact");
        properties_["AutoLocalize"] = true;
        properties_["ClickablePrompt"] = true;
        properties_["Enabled"] = true;
        properties_["Exclusivity"] = EnumValue{"ProximityPromptExclusivity", "OnePerButton", 0};
        properties_["GamepadKeyCode"] = EnumValue{"KeyCode", "ButtonX", 1000};
        properties_["HoldDuration"] = 0.0;
        properties_["KeyboardKeyCode"] = EnumValue{"KeyCode", "E", 101};
        properties_["MaxActivationDistance"] = 10.0;
        properties_["MaxIndicatorDistance"] = 0.0;
        properties_["ObjectText"] = std::string("");
        properties_["RequiresLineOfSight"] = true;
        properties_["RootLocalizationTable"] = std::monostate{};
        properties_["Style"] = EnumValue{"ProximityPromptStyle", "Default", 0};
        properties_["UIOffset"] = Vector2{0.0, 0.0};
    }
    if (className_ == "RopeConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["CurrentDistance"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Length"] = 5.0;
        properties_["Restitution"] = 0.0;
        properties_["Thickness"] = 0.10000000149011612;
        properties_["Visible"] = false;
        properties_["WinchEnabled"] = false;
        properties_["WinchForce"] = 10000.0;
        properties_["WinchResponsiveness"] = 45.0;
        properties_["WinchSpeed"] = 2.0;
        properties_["WinchTarget"] = 5.0;
    }
    if (className_ == "Sound")
    {
        properties_["AcousticSimulationEnabled"] = true;
        properties_["EmitterSize"] = 10.0;
        properties_["IsLoaded"] = false;
        properties_["IsPaused"] = true;
        properties_["IsPlaying"] = false;
        properties_["LoopRegion"] = NumberRange{0.0, 60000.0};
        properties_["MaxDistance"] = 10000.0;
        properties_["MinDistance"] = 10.0;
        properties_["Pitch"] = 1.0;
        properties_["PlayOnRemove"] = false;
        properties_["PlaybackLoudness"] = 0.0;
        properties_["PlaybackRegion"] = NumberRange{0.0, 60000.0};
        properties_["PlaybackRegionsEnabled"] = false;
        properties_["SoundGroup"] = std::monostate{};
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["isPlaying"] = false;
    }
    if (className_ == "SpringConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Coils"] = 3.0;
        properties_["CurrentLength"] = 0.0;
        properties_["Damping"] = 0.0;
        properties_["Enabled"] = true;
        properties_["FreeLength"] = 1.0;
        properties_["LimitsEnabled"] = false;
        properties_["MaxForce"] = std::numeric_limits<double>::infinity();
        properties_["MaxLength"] = 5.0;
        properties_["MinLength"] = 0.0;
        properties_["Radius"] = 0.4000000059604645;
        properties_["Stiffness"] = 0.0;
        properties_["Thickness"] = 0.10000000149011612;
        properties_["Visible"] = false;
    }
    if (className_ == "StarterPlayer")
    {
        properties_["AutoJumpEnabled"] = true;
        properties_["CameraMaxZoomDistance"] = 128.0;
        properties_["CameraMinZoomDistance"] = 0.5;
        properties_["CameraMode"] = EnumValue{"CameraMode", "Classic", 0};
        properties_["CharacterBreakJointsOnDeath"] = false;
        properties_["CharacterJumpHeight"] = 7.199999809265137;
        properties_["CharacterJumpPower"] = 50.0;
        properties_["CharacterMaxSlopeAngle"] = 89.0;
        properties_["CharacterUseJumpPower"] = false;
        properties_["CharacterWalkSpeed"] = 16.0;
        properties_["ClassicDeath"] = true;
        properties_["DevCameraOcclusionMode"] = EnumValue{"DevCameraOcclusionMode", "Zoom", 0};
        properties_["DevComputerCameraMovementMode"] = EnumValue{"DevComputerCameraMovementMode", "UserChoice", 0};
        properties_["DevComputerMovementMode"] = EnumValue{"DevComputerMovementMode", "UserChoice", 0};
        properties_["DevTouchCameraMovementMode"] = EnumValue{"DevTouchCameraMovementMode", "UserChoice", 0};
        properties_["DevTouchMovementMode"] = EnumValue{"DevTouchMovementMode", "UserChoice", 0};
        properties_["EnableMouseLockOption"] = true;
        properties_["HealthDisplayDistance"] = 100.0;
        properties_["LoadCharacterAppearance"] = true;
        properties_["LuaCharacterController"] = EnumValue{"CharacterControlMode", "Default", 0};
        properties_["NameDisplayDistance"] = 100.0;
        properties_["UserEmotesEnabled"] = true;
    }
    if (className_ == "Stats")
    {
        properties_["ContactsCount"] = 0.0;
        properties_["DataReceiveKbps"] = 0.3860374093055725;
        properties_["DataSendKbps"] = 0.4075583219528198;
        properties_["FrameTime"] = 0.06012890115380287;
        properties_["HeartbeatTime"] = 0.0008391743758693337;
        properties_["HeartbeatTimeMs"] = 0.8391743898391724;
        properties_["InstanceCount"] = 3843.0;
        properties_["MemoryTrackingEnabled"] = true;
        properties_["MovingPrimitivesCount"] = 0.0;
        properties_["PhysicsReceiveKbps"] = 0.0;
        properties_["PhysicsSendKbps"] = 0.0;
        properties_["PhysicsStepTime"] = 0.0;
        properties_["PhysicsStepTimeMs"] = 0.0;
        properties_["PrimitivesCount"] = 18.0;
        properties_["RenderCPUFrameTime"] = 0.0024683999363332987;
        properties_["RenderGPUFrameTime"] = 5.208333320183556e-08;
        properties_["SceneDrawcallCount"] = 3.0;
        properties_["SceneTriangleCount"] = 28.0;
        properties_["ShadowsDrawcallCount"] = 0.0;
        properties_["ShadowsTriangleCount"] = 0.0;
        properties_["UI2DDrawcallCount"] = 1.0;
        properties_["UI2DTriangleCount"] = 42.0;
        properties_["UI3DDrawcallCount"] = 0.0;
        properties_["UI3DTriangleCount"] = 0.0;
    }
    if (className_ == "SurfaceGui")
    {
        properties_["AbsolutePosition"] = Vector2{0.0, 0.0};
        properties_["Active"] = true;
        properties_["Adornee"] = std::monostate{};
        properties_["AutoLocalize"] = true;
        properties_["CanvasSize"] = Vector2{800.0, 600.0};
        properties_["ClipsDescendants"] = false;
        properties_["LightInfluence"] = 0.0;
        properties_["Localize"] = true;
        properties_["MaxDistance"] = 0.0;
        properties_["RootLocalizationTable"] = std::monostate{};
        properties_["SelectionBehaviorDown"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorLeft"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorRight"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionBehaviorUp"] = EnumValue{"SelectionBehavior", "Escape", 0};
        properties_["SelectionGroup"] = false;
        properties_["SizingMode"] = EnumValue{"SurfaceGuiSizingMode", "FixedSize", 0};
        properties_["ToolPunchThroughDistance"] = 0.0;
        properties_["ZIndexBehavior"] = EnumValue{"ZIndexBehavior", "Global", 0};
        properties_["ZOffset"] = 0.0;
    }
    if (className_ == "Texture")
    {
        properties_["AutoLocalize"] = true;
        properties_["Color3"] = Color3{1.0, 1.0, 1.0};
        properties_["ColorMap"] = std::string("");
        properties_["EmissiveStrength"] = 1.0;
        properties_["EmissiveTint"] = Color3{1.0, 1.0, 1.0};
        properties_["Face"] = EnumValue{"NormalId", "Front", 5};
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["OffsetStudsU"] = 0.0;
        properties_["OffsetStudsV"] = 0.0;
        properties_["Rotation"] = 0.0;
        properties_["Shiny"] = 20.0;
        properties_["Specular"] = 0.0;
        properties_["StudsPerTileU"] = 2.0;
        properties_["StudsPerTileV"] = 2.0;
        properties_["Texture"] = std::string("");
        properties_["Transparency"] = 0.0;
        properties_["UVOffset"] = Vector2{0.0, 0.0};
        properties_["UVScale"] = Vector2{1.0, 1.0};
        properties_["ZIndex"] = 1.0;
    }
    if (className_ == "UserInputService")
    {
        properties_["AccelerometerEnabled"] = false;
        properties_["GamepadEnabled"] = false;
        properties_["GyroscopeEnabled"] = false;
        properties_["KeyboardEnabled"] = true;
        properties_["ModalEnabled"] = false;
        properties_["MouseBehavior"] = EnumValue{"MouseBehavior", "Default", 0};
        properties_["MouseDeltaSensitivity"] = 1.0;
        properties_["MouseEnabled"] = true;
        properties_["MouseIcon"] = std::string("");
        properties_["MouseIconEnabled"] = true;
        properties_["OnScreenKeyboardPosition"] = Vector2{0.0, 0.0};
        properties_["OnScreenKeyboardSize"] = Vector2{0.0, 0.0};
        properties_["OnScreenKeyboardVisible"] = false;
        properties_["PreferredInput"] = EnumValue{"PreferredInput", "KeyboardAndMouse", 0};
        properties_["TouchEnabled"] = false;
        properties_["UserHeadCFrame"] = CFrame{};
        properties_["VREnabled"] = false;
    }

    // *** SECOND CAPTURE PASS: 230 MORE DEFAULTS, 31 CLASSES. *** These are members a
    // real client has that this host did not, taken from the forward canary and
    // read off a live client in a single probe (BULKPROP1, 2026-08-31). Every
    // value here is MEASURED -- none is a documented default or a guess.
    //
    // Properties are the tractable half of the forward gap precisely because a
    // property IS a default: it can be read once and written down. The 875
    // absent FUNCTIONS cannot be treated this way; they need behaviour.
    //
    // 35 captured values are NOT here, because their types need a record this
    // seeding path cannot build: Content (7), BrickColor (6), NumberSequence (3)
    // and ColorSequence (1). They are listed in the probe output and remain
    // absent rather than being approximated with a wrong type.
    if (className_ == "Animator")
    {
        properties_["EvaluationThrottled"] = false;
        properties_["PreferLodEnabled"] = true;
        properties_["RootMotion"] = CFrame{};
        properties_["RootMotionWeight"] = 0.0;
    }
    if (className_ == "Attachment")
    {
        properties_["CFrame"] = CFrame{};
        properties_["Rotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["WorldAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["WorldCFrame"] = CFrame{};
        properties_["WorldOrientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["WorldPosition"] = Vector3{0.0, 0.0, 0.0};
        properties_["WorldRotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["WorldSecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "Beam")
    {
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Brightness"] = 1.0;
        properties_["Enabled"] = true;
        properties_["LightEmission"] = 0.0;
        properties_["LightInfluence"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Texture"] = std::string("");
        properties_["TextureMode"] = EnumValue{"TextureMode", "Stretch", 0};
        properties_["TextureSpeed"] = 1.0;
        properties_["ZOffset"] = 0.0;
    }
    if (className_ == "Camera")
    {
        properties_["CameraSubject"] = std::monostate{};
        properties_["DiagonalFieldOfView"] = 88.87653350830078;
        properties_["FieldOfViewMode"] = EnumValue{"FieldOfViewMode", "Vertical", 0};
        properties_["HeadLocked"] = true;
        properties_["MaxAxisFieldOfView"] = 70.0;
        properties_["NearPlaneZ"] = -0.5;
        properties_["VRTiltAndRollEnabled"] = false;
    }
    if (className_ == "FileMesh")
    {
        properties_["MeshId"] = std::string("");
        properties_["TextureId"] = std::string("");
    }
    if (className_ == "GuiService")
    {
        properties_["AutoSelectGuiEnabled"] = true;
        properties_["CoreGuiNavigationEnabled"] = true;
        properties_["GuiNavigationEnabled"] = true;
        properties_["IsModalDialog"] = false;
        properties_["IsWindows"] = true;
        properties_["MenuIsOpen"] = false;
        properties_["PreferredTextSize"] = EnumValue{"PreferredTextSize", "Medium", 1};
        properties_["PreferredTransparency"] = 1.0;
        properties_["ReducedMotionEnabled"] = false;
        properties_["SelectedObject"] = std::monostate{};
        properties_["TouchControlsEnabled"] = true;
        properties_["ViewportDisplaySize"] = EnumValue{"DisplaySize", "Medium", 1};
    }
    if (className_ == "ImageButton")
    {
        properties_["HoverHapticEffect"] = std::monostate{};
        properties_["IsLoaded"] = false;
        properties_["PressHapticEffect"] = std::monostate{};
    }
    if (className_ == "IncrementalPatchBuilder")
    {
        properties_["AddPathsToBundle"] = false;
        properties_["BuildDebouncePeriod"] = 0.1;
        properties_["HighCompression"] = false;
        properties_["SerializePatch"] = true;
        properties_["UseFileLevelCompressionInsteadOfChunk"] = false;
        properties_["ZstdCompression"] = false;
    }
    if (className_ == "Lighting")
    {
        properties_["ColorShift_Bottom"] = Color3{0.0, 0.0, 0.0};
        properties_["ColorShift_Top"] = Color3{0.0, 0.0, 0.0};
        properties_["Outlines"] = false;
        properties_["ShadowColor"] = Color3{0.7, 0.7, 0.72};
        properties_["ShadowSoftness"] = 0.20000000298023224;
    }
    if (className_ == "Motor")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["CurrentAngle"] = 0.0;
        properties_["DesiredAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["MaxVelocity"] = 0.0;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["part1"] = std::monostate{};
    }
    if (className_ == "Motor6D")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["CurrentAngle"] = 0.0;
        properties_["DesiredAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["MaxVelocity"] = 0.0;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["Transform"] = CFrame{};
        properties_["part1"] = std::monostate{};
    }
    if (className_ == "Players")
    {
        properties_["BubbleChat"] = false;
        properties_["CharacterAutoLoads"] = true;
        properties_["ClassicChat"] = true;
        properties_["PreferredPlayers"] = 60.0;
        properties_["RespawnTime"] = 3.0;
        properties_["numPlayers"] = 1.0;
    }
    if (className_ == "RodConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["CurrentDistance"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Length"] = 5.0;
        properties_["LimitAngle0"] = 90.0;
        properties_["LimitAngle1"] = 90.0;
        properties_["LimitsEnabled"] = false;
        properties_["Thickness"] = 0.10000000149011612;
        properties_["Visible"] = false;
    }
    if (className_ == "Seat")
    {
        properties_["Disabled"] = false;
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Occupant"] = std::monostate{};
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "SoundService")
    {
        properties_["AcousticSimulationEnabled"] = false;
        properties_["DiffractionEnabled"] = true;
        properties_["ListenerCFrame"] = CFrame{};
        properties_["ListenerObject"] = std::monostate{};
        properties_["ListenerType"] = EnumValue{"ListenerType", "Camera", 0};
        properties_["OcclusionEnabled"] = true;
        properties_["ReverbEnabled"] = true;
    }
    if (className_ == "SpawnLocation")
    {
        properties_["AllowTeamChangeOnTouch"] = false;
        properties_["Duration"] = 10.0;
        properties_["Enabled"] = true;
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Neutral"] = true;
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "StudioService")
    {
        properties_["ActiveScript"] = std::monostate{};
        properties_["DraggerSolveConstraints"] = false;
        properties_["DrawConstraintsOnTop"] = true;
        properties_["GridSize"] = 1.0;
        properties_["RotateIncrement"] = 45.0;
        properties_["ShowConstraintDetails"] = false;
        properties_["StudioLocaleId"] = std::string("en_US");
        properties_["UseLocalSpace"] = true;
    }
    if (className_ == "TestService")
    {
        properties_["AutoRuns"] = true;
        properties_["Description"] = std::string("");
        properties_["ErrorCount"] = 0.0;
        properties_["ExecuteWithStudioRun"] = false;
        properties_["Is30FpsThrottleEnabled"] = true;
        properties_["IsPhysicsEnvironmentalThrottled"] = true;
        properties_["IsSleepAllowed"] = true;
        properties_["NumberOfPlayers"] = 0.0;
        properties_["SimulateSecondsLag"] = 0.0;
        properties_["TestCount"] = 0.0;
        properties_["ThrottlePhysicsToRealtime"] = true;
        properties_["Timeout"] = 10.0;
        properties_["WarnCount"] = 0.0;
    }
    if (className_ == "TextButton")
    {
        properties_["ContentText"] = std::string("Button");
        properties_["HoverHapticEffect"] = std::monostate{};
        properties_["LocalizedText"] = std::string("");
        properties_["PressHapticEffect"] = std::monostate{};
        properties_["TextFits"] = false;
    }
    if (className_ == "TextLabel")
    {
        properties_["ContentText"] = std::string("Label");
        properties_["LocalizedText"] = std::string("");
        properties_["TextFits"] = false;
    }
    if (className_ == "Tool")
    {
        properties_["CanBeDropped"] = true;
        properties_["Enabled"] = true;
        properties_["Grip"] = CFrame{};
        properties_["GripForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["GripPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["GripRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["GripUp"] = Vector3{0.0, 1.0, 0.0};
        properties_["ManualActivationOnly"] = false;
        properties_["RequiresHandle"] = true;
        properties_["TextureId"] = std::string("");
        properties_["ToolTip"] = std::string("");
    }
    if (className_ == "Trail")
    {
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Brightness"] = 1.0;
        properties_["Enabled"] = true;
        properties_["FaceCamera"] = false;
        properties_["LightInfluence"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["MaxLength"] = 0.0;
        properties_["Texture"] = std::string("");
        properties_["TextureLength"] = 1.0;
        properties_["TextureMode"] = EnumValue{"TextureMode", "Stretch", 0};
    }
    if (className_ == "UIGradient")
    {
        properties_["Scale"] = 1.0;
        properties_["TileMode"] = EnumValue{"GradientTileMode", "Clamp", 0};
        properties_["Type"] = EnumValue{"GradientType", "Linear", 0};
    }
    if (className_ == "UIGridLayout")
    {
        properties_["AbsoluteCellCount"] = Vector2{0.0, 0.0};
        properties_["AbsoluteCellSize"] = Vector2{100.0, 100.0};
        properties_["FillDirectionMaxCells"] = 0.0;
        properties_["StartCorner"] = EnumValue{"StartCorner", "TopLeft", 0};
    }
    if (className_ == "UIPageLayout")
    {
        properties_["Animated"] = true;
        properties_["Circular"] = false;
        properties_["CurrentPage"] = std::monostate{};
        properties_["EasingDirection"] = EnumValue{"EasingDirection", "Out", 1};
        properties_["GamepadInputEnabled"] = true;
        properties_["ScrollWheelInputEnabled"] = true;
        properties_["TouchInputEnabled"] = true;
        properties_["TweenTime"] = 1.0;
    }
    if (className_ == "UIStroke")
    {
        properties_["BorderStrokePosition"] = EnumValue{"BorderStrokePosition", "Outer", 0};
        properties_["LineJoinMode"] = EnumValue{"LineJoinMode", "Round", 0};
        properties_["StrokeSizingMode"] = EnumValue{"StrokeSizingMode", "FixedSize", 0};
        properties_["ZIndex"] = 1.0;
    }
    if (className_ == "VRService")
    {
        properties_["AutomaticScaling"] = EnumValue{"VRScaling", "World", 0};
        properties_["AvatarGestures"] = false;
        properties_["ControllerModels"] = EnumValue{"VRControllerModelMode", "Transparent", 1};
        properties_["FadeOutViewOnCollision"] = true;
        properties_["GuiInputUserCFrame"] = EnumValue{"UserCFrame", "Head", 0};
        properties_["LaserPointer"] = EnumValue{"VRLaserPointerMode", "Pointer", 1};
        properties_["ThirdPersonFollowCamEnabled"] = true;
        properties_["VREnabled"] = false;
    }
    if (className_ == "VehicleSeat")
    {
        properties_["AreHingesDetected"] = 0.0;
        properties_["Disabled"] = false;
        properties_["HeadsUpDisplay"] = true;
        properties_["MaxSpeed"] = 25.0;
        properties_["Occupant"] = std::monostate{};
        properties_["Steer"] = 0.0;
        properties_["SteerFloat"] = 0.0;
        properties_["Throttle"] = 0.0;
        properties_["ThrottleFloat"] = 0.0;
        properties_["Torque"] = 10.0;
        properties_["TurnSpeed"] = 1.0;
    }
    if (className_ == "VideoFrame")
    {
        properties_["IsLoaded"] = false;
        properties_["Looped"] = false;
        properties_["Playing"] = false;
        properties_["Resolution"] = Vector2{0.0, 0.0};
        properties_["RollOffMaxDistance"] = 10000.0;
        properties_["RollOffMinDistance"] = 1.0;
        properties_["RollOffMode"] = EnumValue{"RollOffMode", "Inverse", 0};
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["Video"] = std::string("");
        properties_["Volume"] = 1.0;
    }
    if (className_ == "ViewportFrame")
    {
        properties_["Ambient"] = Color3{0.784314, 0.784314, 0.784314};
        properties_["CurrentCamera"] = std::monostate{};
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageTransparency"] = 0.0;
        properties_["LightColor"] = Color3{0.54902, 0.54902, 0.54902};
        properties_["LightDirection"] = Vector3{-1.0, -1.0, -1.0};
    }
    if (className_ == "Weld")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["Enabled"] = true;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["part1"] = std::monostate{};
    }

    // *** SECOND CAPTURE PASS: 234 MORE DEFAULTS, 31 CLASSES. *** These are members a
    // real client has that this host did not, taken from the forward canary and
    // read off a live client in a single probe (BULKPROP1, 2026-08-31). Every
    // value here is MEASURED -- none is a documented default or a guess.
    //
    // Properties are the tractable half of the forward gap precisely because a
    // property IS a default: it can be read once and written down. The 875
    // absent FUNCTIONS cannot be treated this way; they need behaviour.
    //
    // 27 captured values are NOT here, because their types need a record this
    // seeding path cannot build: Content (7), BrickColor (6), NumberSequence (3)
    // and ColorSequence (1). They are listed in the probe output and remain
    // absent rather than being approximated with a wrong type.
    if (className_ == "Animator")
    {
        properties_["EvaluationThrottled"] = false;
        properties_["PreferLodEnabled"] = true;
        properties_["RootMotion"] = CFrame{};
        properties_["RootMotionWeight"] = 0.0;
    }
    if (className_ == "Attachment")
    {
        properties_["CFrame"] = CFrame{};
        properties_["Rotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["WorldAxis"] = Vector3{1.0, 0.0, 0.0};
        properties_["WorldCFrame"] = CFrame{};
        properties_["WorldOrientation"] = Vector3{-0.0, 0.0, 0.0};
        properties_["WorldPosition"] = Vector3{0.0, 0.0, 0.0};
        properties_["WorldRotation"] = Vector3{-0.0, 0.0, -0.0};
        properties_["WorldSecondaryAxis"] = Vector3{0.0, 1.0, 0.0};
    }
    if (className_ == "Beam")
    {
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Brightness"] = 1.0;
        properties_["Enabled"] = true;
        properties_["LightEmission"] = 0.0;
        properties_["LightInfluence"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Texture"] = std::string("");
        properties_["TextureMode"] = EnumValue{"TextureMode", "Stretch", 0};
        properties_["TextureSpeed"] = 1.0;
        properties_["ZOffset"] = 0.0;
    }
    if (className_ == "Camera")
    {
        properties_["CameraSubject"] = std::monostate{};
        properties_["CoordinateFrame"] = CFrame{};
        properties_["DiagonalFieldOfView"] = 88.87653350830078;
        properties_["FieldOfViewMode"] = EnumValue{"FieldOfViewMode", "Vertical", 0};
        properties_["HeadLocked"] = true;
        properties_["MaxAxisFieldOfView"] = 70.0;
        properties_["NearPlaneZ"] = -0.5;
        properties_["VRTiltAndRollEnabled"] = false;
        properties_["focus"] = CFrame{};
    }
    if (className_ == "FileMesh")
    {
        properties_["MeshId"] = std::string("");
        properties_["TextureId"] = std::string("");
    }
    if (className_ == "GuiService")
    {
        properties_["AutoSelectGuiEnabled"] = true;
        properties_["CoreGuiNavigationEnabled"] = true;
        properties_["GuiNavigationEnabled"] = true;
        properties_["IsModalDialog"] = false;
        properties_["IsWindows"] = true;
        properties_["MenuIsOpen"] = false;
        properties_["PreferredTextSize"] = EnumValue{"PreferredTextSize", "Medium", 1};
        properties_["PreferredTransparency"] = 1.0;
        properties_["ReducedMotionEnabled"] = false;
        properties_["SelectedObject"] = std::monostate{};
        properties_["TopbarInset"] = Rect{Vector2{0.0, 0.0}, Vector2{0.0, 0.0}};
        properties_["TouchControlsEnabled"] = true;
        properties_["ViewportDisplaySize"] = EnumValue{"DisplaySize", "Medium", 1};
    }
    if (className_ == "ImageButton")
    {
        properties_["HoverHapticEffect"] = std::monostate{};
        properties_["IsLoaded"] = false;
        properties_["PressHapticEffect"] = std::monostate{};
    }
    if (className_ == "IncrementalPatchBuilder")
    {
        properties_["AddPathsToBundle"] = false;
        properties_["BuildDebouncePeriod"] = 0.1;
        properties_["HighCompression"] = false;
        properties_["SerializePatch"] = true;
        properties_["UseFileLevelCompressionInsteadOfChunk"] = false;
        properties_["ZstdCompression"] = false;
    }
    if (className_ == "Lighting")
    {
        properties_["ColorShift_Bottom"] = Color3{0.0, 0.0, 0.0};
        properties_["ColorShift_Top"] = Color3{0.0, 0.0, 0.0};
        properties_["Outlines"] = false;
        properties_["ShadowColor"] = Color3{0.7, 0.7, 0.72};
        properties_["ShadowSoftness"] = 0.20000000298023224;
    }
    if (className_ == "Motor")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["CurrentAngle"] = 0.0;
        properties_["DesiredAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["MaxVelocity"] = 0.0;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["part1"] = std::monostate{};
    }
    if (className_ == "Motor6D")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["CurrentAngle"] = 0.0;
        properties_["DesiredAngle"] = 0.0;
        properties_["Enabled"] = true;
        properties_["MaxVelocity"] = 0.0;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["Transform"] = CFrame{};
        properties_["part1"] = std::monostate{};
    }
    if (className_ == "Players")
    {
        properties_["BubbleChat"] = false;
        properties_["CharacterAutoLoads"] = true;
        properties_["ClassicChat"] = true;
        properties_["PreferredPlayers"] = 60.0;
        properties_["RespawnTime"] = 3.0;
        properties_["numPlayers"] = 1.0;
    }
    if (className_ == "RodConstraint")
    {
        properties_["Active"] = false;
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["CurrentDistance"] = 0.0;
        properties_["Enabled"] = true;
        properties_["Length"] = 5.0;
        properties_["LimitAngle0"] = 90.0;
        properties_["LimitAngle1"] = 90.0;
        properties_["LimitsEnabled"] = false;
        properties_["Thickness"] = 0.10000000149011612;
        properties_["Visible"] = false;
    }
    if (className_ == "Seat")
    {
        properties_["Disabled"] = false;
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Occupant"] = std::monostate{};
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "SoundService")
    {
        properties_["AcousticSimulationEnabled"] = false;
        properties_["DiffractionEnabled"] = true;
        properties_["ListenerCFrame"] = CFrame{};
        properties_["ListenerObject"] = std::monostate{};
        properties_["ListenerType"] = EnumValue{"ListenerType", "Camera", 0};
        properties_["OcclusionEnabled"] = true;
        properties_["ReverbEnabled"] = true;
    }
    if (className_ == "SpawnLocation")
    {
        properties_["AllowTeamChangeOnTouch"] = false;
        properties_["Duration"] = 10.0;
        properties_["Enabled"] = true;
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["Neutral"] = true;
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "StudioService")
    {
        properties_["ActiveScript"] = std::monostate{};
        properties_["DraggerSolveConstraints"] = false;
        properties_["DrawConstraintsOnTop"] = true;
        properties_["GridSize"] = 1.0;
        properties_["RotateIncrement"] = 45.0;
        properties_["ShowConstraintDetails"] = false;
        properties_["StudioLocaleId"] = std::string("en_US");
        properties_["UseLocalSpace"] = true;
    }
    if (className_ == "TestService")
    {
        properties_["AutoRuns"] = true;
        properties_["Description"] = std::string("");
        properties_["ErrorCount"] = 0.0;
        properties_["ExecuteWithStudioRun"] = false;
        properties_["Is30FpsThrottleEnabled"] = true;
        properties_["IsPhysicsEnvironmentalThrottled"] = true;
        properties_["IsSleepAllowed"] = true;
        properties_["NumberOfPlayers"] = 0.0;
        properties_["SimulateSecondsLag"] = 0.0;
        properties_["TestCount"] = 0.0;
        properties_["ThrottlePhysicsToRealtime"] = true;
        properties_["Timeout"] = 10.0;
        properties_["WarnCount"] = 0.0;
    }
    if (className_ == "TextButton")
    {
        properties_["ContentText"] = std::string("Button");
        properties_["HoverHapticEffect"] = std::monostate{};
        properties_["LocalizedText"] = std::string("");
        properties_["PressHapticEffect"] = std::monostate{};
        properties_["TextFits"] = false;
    }
    if (className_ == "TextLabel")
    {
        properties_["ContentText"] = std::string("Label");
        properties_["LocalizedText"] = std::string("");
        properties_["TextFits"] = false;
    }
    if (className_ == "Tool")
    {
        properties_["CanBeDropped"] = true;
        properties_["Enabled"] = true;
        properties_["Grip"] = CFrame{};
        properties_["GripForward"] = Vector3{-0.0, -0.0, -1.0};
        properties_["GripPos"] = Vector3{0.0, 0.0, 0.0};
        properties_["GripRight"] = Vector3{1.0, 0.0, 0.0};
        properties_["GripUp"] = Vector3{0.0, 1.0, 0.0};
        properties_["ManualActivationOnly"] = false;
        properties_["RequiresHandle"] = true;
        properties_["TextureId"] = std::string("");
        properties_["ToolTip"] = std::string("");
    }
    if (className_ == "Trail")
    {
        properties_["Attachment0"] = std::monostate{};
        properties_["Attachment1"] = std::monostate{};
        properties_["Brightness"] = 1.0;
        properties_["Enabled"] = true;
        properties_["FaceCamera"] = false;
        properties_["LightInfluence"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["MaxLength"] = 0.0;
        properties_["Texture"] = std::string("");
        properties_["TextureLength"] = 1.0;
        properties_["TextureMode"] = EnumValue{"TextureMode", "Stretch", 0};
    }
    if (className_ == "UIGradient")
    {
        properties_["Scale"] = 1.0;
        properties_["TileMode"] = EnumValue{"GradientTileMode", "Clamp", 0};
        properties_["Type"] = EnumValue{"GradientType", "Linear", 0};
    }
    if (className_ == "UIGridLayout")
    {
        properties_["AbsoluteCellCount"] = Vector2{0.0, 0.0};
        properties_["AbsoluteCellSize"] = Vector2{100.0, 100.0};
        properties_["CellPadding"] = UDim2{UDim{0.0, 5}, UDim{0.0, 5}};
        properties_["CellSize"] = UDim2{UDim{0.0, 100}, UDim{0.0, 100}};
        properties_["FillDirectionMaxCells"] = 0.0;
        properties_["StartCorner"] = EnumValue{"StartCorner", "TopLeft", 0};
    }
    if (className_ == "UIPageLayout")
    {
        properties_["Animated"] = true;
        properties_["Circular"] = false;
        properties_["CurrentPage"] = std::monostate{};
        properties_["EasingDirection"] = EnumValue{"EasingDirection", "Out", 1};
        properties_["GamepadInputEnabled"] = true;
        properties_["ScrollWheelInputEnabled"] = true;
        properties_["TouchInputEnabled"] = true;
        properties_["TweenTime"] = 1.0;
    }
    if (className_ == "UIStroke")
    {
        properties_["BorderOffset"] = UDim{0.0, 0};
        properties_["BorderStrokePosition"] = EnumValue{"BorderStrokePosition", "Outer", 0};
        properties_["LineJoinMode"] = EnumValue{"LineJoinMode", "Round", 0};
        properties_["StrokeSizingMode"] = EnumValue{"StrokeSizingMode", "FixedSize", 0};
        properties_["ZIndex"] = 1.0;
    }
    if (className_ == "VRService")
    {
        properties_["AutomaticScaling"] = EnumValue{"VRScaling", "World", 0};
        properties_["AvatarGestures"] = false;
        properties_["ControllerModels"] = EnumValue{"VRControllerModelMode", "Transparent", 1};
        properties_["FadeOutViewOnCollision"] = true;
        properties_["GuiInputUserCFrame"] = EnumValue{"UserCFrame", "Head", 0};
        properties_["LaserPointer"] = EnumValue{"VRLaserPointerMode", "Pointer", 1};
        properties_["ThirdPersonFollowCamEnabled"] = true;
        properties_["VREnabled"] = false;
    }
    if (className_ == "VehicleSeat")
    {
        properties_["AreHingesDetected"] = 0.0;
        properties_["Disabled"] = false;
        properties_["HeadsUpDisplay"] = true;
        properties_["MaxSpeed"] = 25.0;
        properties_["Occupant"] = std::monostate{};
        properties_["Steer"] = 0.0;
        properties_["SteerFloat"] = 0.0;
        properties_["Throttle"] = 0.0;
        properties_["ThrottleFloat"] = 0.0;
        properties_["Torque"] = 10.0;
        properties_["TurnSpeed"] = 1.0;
    }
    if (className_ == "VideoFrame")
    {
        properties_["IsLoaded"] = false;
        properties_["Looped"] = false;
        properties_["Playing"] = false;
        properties_["Resolution"] = Vector2{0.0, 0.0};
        properties_["RollOffMaxDistance"] = 10000.0;
        properties_["RollOffMinDistance"] = 1.0;
        properties_["RollOffMode"] = EnumValue{"RollOffMode", "Inverse", 0};
        properties_["TimeLength"] = 0.0;
        properties_["TimePosition"] = 0.0;
        properties_["Video"] = std::string("");
        properties_["Volume"] = 1.0;
    }
    if (className_ == "ViewportFrame")
    {
        properties_["Ambient"] = Color3{0.784314, 0.784314, 0.784314};
        properties_["CurrentCamera"] = std::monostate{};
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageTransparency"] = 0.0;
        properties_["LightColor"] = Color3{0.54902, 0.54902, 0.54902};
        properties_["LightDirection"] = Vector3{-1.0, -1.0, -1.0};
    }
    if (className_ == "Weld")
    {
        properties_["Active"] = false;
        properties_["C0"] = CFrame{};
        properties_["C1"] = CFrame{};
        properties_["Enabled"] = true;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
        properties_["part1"] = std::monostate{};
    }

    // *** THIRD CAPTURE PASS: 61 MORE DEFAULTS, 30 CLASSES. *** These are members a
    // real client has that this host did not, taken from the forward canary and
    // read off a live client in a single probe (BULKPROP1, 2026-08-31). Every
    // value here is MEASURED -- none is a documented default or a guess.
    //
    // Properties are the tractable half of the forward gap precisely because a
    // property IS a default: it can be read once and written down. The 875
    // absent FUNCTIONS cannot be treated this way; they need behaviour.
    //
    // 53 captured values are NOT here, because their types need a record this
    // seeding path cannot build: Content (7), BrickColor (6), NumberSequence (3)
    // and ColorSequence (1). They are listed in the probe output and remain
    // absent rather than being approximated with a wrong type.
    if (className_ == "Animation")
    {
        properties_["AnimationId"] = std::string("");
    }
    if (className_ == "AssetDeliveryProxy")
    {
        properties_["Interface"] = std::string("");
        properties_["Port"] = 0.0;
        properties_["StartServer"] = false;
    }
    if (className_ == "Chat")
    {
        properties_["BubbleChatEnabled"] = true;
    }
    if (className_ == "ContentProvider")
    {
        properties_["BaseUrl"] = std::string("https://www.roblox.com/");
        properties_["RequestQueueSize"] = 0.0;
    }
    if (className_ == "CoreGuiConfiguration")
    {
        properties_["CapturesViewConfiguration"] = std::monostate{};
        properties_["PlayerListConfiguration"] = std::monostate{};
        properties_["SelfViewConfiguration"] = std::monostate{};
    }
    if (className_ == "Debris")
    {
        properties_["MaxItems"] = 1000.0;
    }
    if (className_ == "ImageLabel")
    {
        properties_["IsLoaded"] = false;
    }
    if (className_ == "InsertService")
    {
        properties_["AllowInsertFreeModels"] = false;
    }
    if (className_ == "LocalScript")
    {
        properties_["Enabled"] = true;
        properties_["LinkedSource"] = std::string("");
    }
    if (className_ == "LocalizationService")
    {
        properties_["RobloxLocaleId"] = std::string("en-us");
        properties_["SystemLocaleId"] = std::string("en-us");
    }
    if (className_ == "MeshPart")
    {
        properties_["MeshSize"] = Vector3{0.0, 0.0, 0.0};
        properties_["TextureID"] = std::string("");
    }
    if (className_ == "ModuleScript")
    {
        properties_["LinkedSource"] = std::string("");
    }
    if (className_ == "NegateOperation")
    {
        properties_["MeshSize"] = Vector3{1.0, 1.0, 1.0};
        properties_["UsePartColor"] = false;
    }
    if (className_ == "Part")
    {
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "PartOperation")
    {
        properties_["MeshSize"] = Vector3{1.0, 1.0, 1.0};
        properties_["UsePartColor"] = false;
    }
    if (className_ == "PathfindingService")
    {
        properties_["EmptyCutoff"] = 0.0;
    }
    if (className_ == "PlayerDataService")
    {
        properties_["LoadFailureBehavior"] = EnumValue{"PlayerDataLoadFailureBehavior", "Failure", 0};
    }
    if (className_ == "ProximityPromptService")
    {
        properties_["Enabled"] = true;
        properties_["MaxIndicatorsVisible"] = 16.0;
        properties_["MaxPromptsVisible"] = 16.0;
    }
    if (className_ == "Script")
    {
        properties_["Enabled"] = true;
        properties_["LinkedSource"] = std::string("");
    }
    if (className_ == "Selection")
    {
        properties_["SelectionThickness"] = 0.019999999552965164;
    }
    if (className_ == "SpecialMesh")
    {
        properties_["MeshId"] = std::string("");
        properties_["TextureId"] = std::string("");
    }
    if (className_ == "StarterGui")
    {
        properties_["ResetPlayerGuiOnSpawn"] = true;
        properties_["ScreenOrientation"] = EnumValue{"ScreenOrientation", "Sensor", 4};
        properties_["ShowDevelopmentGui"] = true;
    }
    if (className_ == "Team")
    {
        properties_["AutoAssignable"] = true;
        properties_["AutoColorCharacters"] = true;
        properties_["Score"] = 0.0;
    }
    if (className_ == "TextBox")
    {
        properties_["ContentText"] = std::string("TextBox");
        properties_["TextFits"] = false;
    }
    if (className_ == "Tween")
    {
        properties_["Instance"] = std::monostate{};
        properties_["PlaybackState"] = EnumValue{"PlaybackState", "Begin", 0};
    }
    if (className_ == "UICorner")
    {
        properties_["BottomLeftRadius"] = UDim{0.0, 8};
        properties_["BottomRightRadius"] = UDim{0.0, 8};
        properties_["TopLeftRadius"] = UDim{0.0, 8};
        properties_["TopRightRadius"] = UDim{0.0, 8};
    }
    if (className_ == "UITableLayout")
    {
        properties_["FillEmptySpaceColumns"] = false;
        properties_["FillEmptySpaceRows"] = false;
        properties_["MajorAxis"] = EnumValue{"TableMajorAxis", "RowMajor", 0};
    }
    if (className_ == "UnionOperation")
    {
        properties_["MeshSize"] = Vector3{1.0, 1.0, 1.0};
        properties_["UsePartColor"] = false;
    }
    if (className_ == "WedgePart")
    {
        properties_["FormFactor"] = EnumValue{"FormFactor", "Brick", 1};
        properties_["formFactor"] = EnumValue{"FormFactor", "Brick", 1};
    }
    if (className_ == "WeldConstraint")
    {
        properties_["Active"] = false;
        properties_["Enabled"] = true;
        properties_["Part0"] = std::monostate{};
        properties_["Part1"] = std::monostate{};
    }

    // *** THE SETTINGS TREE: 24 DEFAULTS, 5 CLASSES. *** These are members a
    // real client has that this host did not, taken from the forward canary and
    // read off a live client in a single probe (BULKPROP1, 2026-08-31). Every
    // value here is MEASURED -- none is a documented default or a guess.
    //
    // Properties are the tractable half of the forward gap precisely because a
    // property IS a default: it can be read once and written down. The 875
    // absent FUNCTIONS cannot be treated this way; they need behaviour.
    //
    // 0 captured values are NOT here, because their types need a record this
    // seeding path cannot build: Content (7), BrickColor (6), NumberSequence (3)
    // and ColorSequence (1). They are listed in the probe output and remain
    // absent rather than being approximated with a wrong type.
    if (className_ == "NetworkSettings")
    {
        properties_["IncomingReplicationLag"] = 0.0;
        properties_["PrintJoinSizeBreakdown"] = false;
        properties_["PrintPhysicsErrors"] = false;
        properties_["PrintStreamInstanceQuota"] = false;
        properties_["RandomizeJoinInstanceOrder"] = true;
        properties_["RenderStreamedRegions"] = false;
        properties_["ShowActiveAnimationAsset"] = false;
    }
    if (className_ == "TaskScheduler")
    {
        properties_["SchedulerDutyCycle"] = 0.0;
        properties_["SchedulerRate"] = 0.0;
        properties_["ThreadPoolConfig"] = EnumValue{"ThreadPoolConfig", "Auto", 0};
        properties_["ThreadPoolSize"] = 12.0;
    }
    if (className_ == "TeleportService")
    {
        properties_["CustomizedTeleportUI"] = false;
    }
    if (className_ == "TrussPart")
    {
        properties_["Style"] = EnumValue{"Style", "AlternatingSupports", 0};
    }
    if (className_ == "UserGameSettings")
    {
        properties_["ComputerCameraMovementMode"] = EnumValue{"ComputerCameraMovementMode", "Default", 0};
        properties_["ComputerMovementMode"] = EnumValue{"ComputerMovementMode", "Default", 0};
        properties_["ControlMode"] = EnumValue{"ControlMode", "Classic", 0};
        properties_["GamepadCameraSensitivity"] = 1.0;
        properties_["MouseSensitivity"] = 1.0;
        properties_["RCCProfilerRecordFrameRate"] = 1.0;
        properties_["RCCProfilerRecordTimeFrame"] = 1.0;
        properties_["RotationType"] = EnumValue{"RotationType", "MovementRelative", 0};
        properties_["SavedQualityLevel"] = EnumValue{"SavedQualitySetting", "Automatic", 0};
        properties_["TouchCameraMovementMode"] = EnumValue{"TouchCameraMovementMode", "Default", 0};
        properties_["TouchMovementMode"] = EnumValue{"TouchMovementMode", "Default", 0};
    }

    // Narrow the DEFAULTS through the same float32 rule that applies on write.
    // Without this a property could be a float once a script assigned to it and
    // a double until then -- Humanoid.JumpHeight read 7.2000000000000002 as a
    // default and 7.1999998092651367 after being set to the same number.
    for (auto& entry : properties_)
        if (propertyIsFloat32(entry.first) && !classStoresDoubles(className_))
            if (const double* number = std::get_if<double>(&entry.second))
                entry.second = static_cast<double>(static_cast<float>(*number));
}

namespace {
// *** ONE CLASS STORES THESE AS DOUBLES. *** The float32 rule is keyed on the
// property NAME, which is right for every class measured but one:
//
//     Frame.BackgroundTransparency      = 0.1  ->  0.10000000149011612
//     TextLabel.BackgroundTransparency  = 0.1  ->  0.10000000149011612
//     Part.Transparency                 = 0.1  ->  0.10000000149011612
//     Decal.Transparency                = 0.1  ->  0.10000000149011612
//     Frame.Rotation                    = 0.1  ->  0.10000000149011612
//     BubbleChatMessageProperties.BackgroundTransparency = 0.1  ->  0.1
//
// Measured 2026-08-31 (probe F32TRANS), on the ASSIGNMENT round-trip and on the
// default independently -- that class ships 0.1 and reads back 0.1.
//
// It was found because 0.1 is the only fractional value in any capture of these
// properties: every other one is 0 or 1, which is exact in float32 and so
// cannot tell a narrowed value from a stored one. A single discriminating row
// out of 1,479, and it only surfaced once the captured VALUES were asserted
// rather than just their presence.
[[nodiscard]] bool classStoresDoubles(std::string_view className) noexcept
{
    return className == "BubbleChatMessageProperties";
}
} // namespace

namespace
{
// Whether a write stores what is already there, compared exactly and
// componentwise (values are stored narrowed already), as robloxValuesEqual in
// RobloxEnvironment.cpp compares them; a record field by field.
bool storedValuesEqual(const Value& left, const Value& right)
{
    if (left.index() != right.index())
        return false;
    return std::visit([&right](const auto& item) -> bool {
        using T = std::decay_t<decltype(item)>;
        const auto& other = std::get<T>(right);
        if constexpr (std::is_same_v<T, std::monostate>)
            return true;
        else if constexpr (std::is_same_v<T, Vector2>)
            return item.x == other.x && item.y == other.y;
        else if constexpr (std::is_same_v<T, Vector3>)
            return item.x == other.x && item.y == other.y && item.z == other.z;
        else if constexpr (std::is_same_v<T, Color3>)
            return item.r == other.r && item.g == other.g && item.b == other.b;
        else if constexpr (std::is_same_v<T, UDim>)
            return item.scale == other.scale && item.offset == other.offset;
        else if constexpr (std::is_same_v<T, UDim2>)
            return item.x.scale == other.x.scale && item.x.offset == other.x.offset && item.y.scale == other.y.scale
                && item.y.offset == other.y.offset;
        else if constexpr (std::is_same_v<T, CFrame>)
            return item.position.x == other.position.x && item.position.y == other.position.y
                && item.position.z == other.position.z && item.rotation == other.rotation;
        else if constexpr (std::is_same_v<T, NumberRange>)
            return item.minimum == other.minimum && item.maximum == other.maximum;
        else if constexpr (std::is_same_v<T, Rect>)
            return item.minimum.x == other.minimum.x && item.minimum.y == other.minimum.y
                && item.maximum.x == other.maximum.x && item.maximum.y == other.maximum.y;
        else if constexpr (std::is_same_v<T, EnumValue>)
            return item.enumName == other.enumName && item.itemName == other.itemName && item.value == other.value;
        else if constexpr (std::is_same_v<T, InstanceRef>)
            return item.value.lock() == other.value.lock();
        else if constexpr (std::is_same_v<T, std::shared_ptr<const RecordValue>>)
        {
            if (item == other)
                return true;
            if (!item || !other || item->typeName != other->typeName || item->childTypeName != other->childTypeName
                || item->fields.size() != other->fields.size() || item->positional.size() != other->positional.size()
                || item->children.size() != other->children.size())
                return false;
            for (std::size_t i = 0; i < item->fields.size(); ++i)
                if (item->fields[i].first != other->fields[i].first
                    || !storedValuesEqual(item->fields[i].second, other->fields[i].second))
                    return false;
            for (std::size_t i = 0; i < item->positional.size(); ++i)
                if (!storedValuesEqual(item->positional[i], other->positional[i]))
                    return false;
            for (std::size_t i = 0; i < item->children.size(); ++i)
            {
                if (item->children[i].size() != other->children[i].size())
                    return false;
                for (std::size_t j = 0; j < item->children[i].size(); ++j)
                    if (item->children[i][j].first != other->children[i][j].first
                        || !storedValuesEqual(item->children[i][j].second, other->children[i][j].second))
                        return false;
            }
            return true;
        }
        else
            return item == other; // bool, int64, double, string
    }, left);
}
} // namespace

void Instance::setName(std::string name)
{
    if (name_ == name)
        return;
    name_ = std::move(name);
    properties_["Name"] = name_;
    if (owner_)
        owner_->emit({ModelEventType::PropertyChanged, shared_from_this(), {}, "Name"});
}

bool Instance::setParent(const std::shared_ptr<Instance>& newParent, std::string& error)
{
    // Assigning the parent an instance already has is a no-op, and it is
    // checked BEFORE the lock: a destroyed instance accepts `Parent = nil`
    // silently on a client, where this raised "... new parent NULL". Measured
    // 2026-10-16 (probe INST1).
    if (!newParent && parent_.expired())
        return true;
    if (destroyed_)
    {
        // MEASURED: a client names the instance and both parents rather than
        // describing the condition. NULL is literal -- a destroyed instance has
        // no parent, and a client prints NULL there, not nil.
        error = "The Parent property of " + name_
              + " is locked, current parent: NULL, new parent "
              + (newParent ? newParent->name() : std::string("NULL"));
        return false;
    }
    if (newParent && newParent.get() == this)
    {
        error = "an Instance cannot be parented to itself";
        return false;
    }
    if (newParent && newParent->isDescendantOf(shared_from_this()))
    {
        error = "parent assignment would create an ancestry cycle";
        return false;
    }

    std::shared_ptr<Instance> oldParent = parent_.lock();
    if (oldParent == newParent)
        return true;

    const std::vector<std::shared_ptr<Instance>> subtree = [&]() {
        std::vector<std::shared_ptr<Instance>> values{shared_from_this()};
        appendDescendants(shared_from_this(), values);
        return values;
    }();
    const std::vector<std::shared_ptr<Instance>> oldAncestors = ancestorChain(oldParent);

    if (owner_)
    {
        for (const std::shared_ptr<Instance>& ancestor : oldAncestors)
            for (const std::shared_ptr<Instance>& descendant : subtree)
                owner_->emit({ModelEventType::DescendantRemoving, ancestor, descendant, {}});
    }

    if (oldParent)
    {
        oldParent->removeChildPointer(this);
        if (owner_)
            owner_->emit({ModelEventType::ChildRemoved, oldParent, shared_from_this(), {}});
    }

    parent_ = newParent;
    if (newParent)
    {
        newParent->children_.push_back(shared_from_this());
        if (owner_)
            owner_->emit({ModelEventType::ChildAdded, newParent, shared_from_this(), {}});
    }

    if (owner_)
    {
        const std::vector<std::shared_ptr<Instance>> newAncestors = ancestorChain(newParent);
        for (const std::shared_ptr<Instance>& ancestor : newAncestors)
            for (const std::shared_ptr<Instance>& descendant : subtree)
                owner_->emit({ModelEventType::DescendantAdded, ancestor, descendant, {}});
        owner_->emit({ModelEventType::AncestryChanged, shared_from_this(), newParent, {}});
        owner_->emit({ModelEventType::PropertyChanged, shared_from_this(), {}, "Parent"});
    }
    return true;
}

void Instance::setArchivable(bool value)
{
    if (archivable_ == value)
        return;
    archivable_ = value;
    properties_["Archivable"] = value;
    if (owner_)
        owner_->emit({ModelEventType::PropertyChanged, shared_from_this(), {}, "Archivable"});
}

void Instance::clearProperty(std::string_view name)
{
    properties_.erase(std::string(name));
}

namespace
{
// Properties a client stores as a FLOAT32. Narrowed on write so a read cannot
// hand back a double the engine never held -- the same defect CFrame's position
// had, one level up.
//
// This is a NAME LIST rather than a rule because there is no type information to
// drive one: the generated class table carries creatable/service names only. And
// a blanket "narrow every number" would be WRONG -- a UserId of 1234567890 comes
// back as 1234567936 through float32, so the safe default is to narrow nothing
// and add names as they are measured.
bool propertyIsFloat32(std::string_view name)
{
    return name == "Transparency" || name == "Reflectance"
        || name == "BackgroundTransparency" || name == "Rotation"
        || name == "Brightness" || name == "Range" || name == "ClockTime"
        || name == "TextTransparency" || name == "TextStrokeTransparency"
        || name == "Scale" || name == "Thickness" || name == "LineHeight"
        || name == "Friction" || name == "Elasticity"
        || name == "Width0" || name == "Width1" || name == "TextureLength"
        || name == "LightInfluence" || name == "PixelsPerStud"
        || name == "ImageTransparency" || name == "Opacity" || name == "RiseVelocity"
        || name == "Heat" || name == "JumpHeight" || name == "MaxSlopeAngle"
        || name == "Rate" || name == "Drag" || name == "LightEmission"
        || name == "MinLength" || name == "Lifetime"
        || name == "RollOffMinDistance" || name == "RollOffMaxDistance"
        // Camera scalars. FieldOfView set to 70.7 read back 70.700000000000003
        // here against a client's 70.699996948242188 -- stored double where a
        // client stores float32. Measured, RBX_65.
        || name == "FieldOfView" || name == "HeadScale";
}

// Material densities, as a client reports them through Mass. Plastic is the
// BasePart default and the only one measured so far (RBX_64: a 1.1 x 2.2 x 3.3
// part has Mass 5.5901999473571777, which is the volume times 0.7).
double densityForMaterial(std::string_view material)
{
    // *** MEASURED, ALL 45. *** This was a hand-written approximation that
    // GROUPED materials and fell back to 0.7 for anything unlisted, and several
    // were badly wrong -- Air answered 0.7 against a real 0.01 (70x), Glass 0.92
    // against 2.403, Sand 0.9 against 1.602, Cobblestone 2.0 against 2.691. Mass
    // is volume x density, so every one of those made a part weigh the wrong
    // amount. Even Ice, which looked right, was 0.92 against a real 0.919 -- a
    // 2x2x2 part reported 7.36 where a client reports 7.3520002365112305.
    //
    // Captured from a real client 2026-08-30 (Studio harness, probe MATPROPS1)
    // by walking Enum.Material:GetEnumItems().
    //
    // *** KEEP IN SYNC with physicalPropertiesFor in RobloxEnvironment.cpp, ***
    // which carries the same densities plus the other five fields and serves
    // PhysicalProperties.new(Material) and CurrentPhysicalProperties. Two tables
    // from one capture; a mismatch shows up as Mass disagreeing with
    // CurrentPhysicalProperties.Density on the same part.
    struct MaterialDensity { std::string_view name; double density; };
    static constexpr std::array<MaterialDensity, 45> kDensities = {{
        {"Plastic", 0.699999988},
        {"SmoothPlastic", 0.699999988},
        {"Neon", 0.699999988},
        {"Wood", 0.349999994},
        {"WoodPlanks", 0.349999994},
        {"Marble", 2.56299996},
        {"Basalt", 2.69099998},
        {"Slate", 2.69099998},
        {"CrackedLava", 2.69099998},
        {"Concrete", 2.40300012},
        {"Limestone", 2.69099998},
        {"Granite", 2.69099998},
        {"Pavement", 2.69099998},
        {"Brick", 1.92200005},
        {"Pebble", 2.40300012},
        {"Cobblestone", 2.69099998},
        {"Rock", 2.69099998},
        {"Sandstone", 2.69099998},
        {"CorrodedMetal", 7.8499999},
        {"DiamondPlate", 7.8499999},
        {"Foil", 2.70000005},
        {"Metal", 7.8499999},
        {"Grass", 0.899999976},
        {"LeafyGrass", 0.899999976},
        {"Sand", 1.602},
        {"Fabric", 0.699999988},
        {"Snow", 0.899999976},
        {"Mud", 0.899999976},
        {"Ground", 0.899999976},
        {"Asphalt", 2.3599999},
        {"Salt", 2.16499996},
        {"Ice", 0.91900003},
        {"Glacier", 0.91900003},
        {"Glass", 2.40300012},
        {"ForceField", 2.40300012},
        {"Air", 0.00999999978},
        {"Water", 1},
        {"Cardboard", 0.699999988},
        {"Carpet", 1.10000002},
        {"CeramicTiles", 2.4000001},
        {"ClayRoofTiles", 2},
        {"RoofShingles", 2.3599999},
        {"Leather", 0.860000014},
        {"Plaster", 0.75},
        {"Rubber", 1.29999995},
    }};
    for (const MaterialDensity& row : kDensities)
        if (row.name == material)
            return row.density;
    // An unknown or empty material is plastic, as it was before.
    return 0.7;
}
} // namespace

// Mass is VOLUME x DENSITY on a client, not a constant. This host stored a flat
// 8.0 -- the default part's volume at unit density -- so it ignored both the Size
// that was set and the material. A 1.1 x 2.2 x 3.3 Plastic part reported 8 where
// a client reports 5.5901999473571777. Measured, RBX_64.
void Instance::refreshMass()
{
    if (!DataModel::classIsA(className_, "BasePart"))
        return;
    const auto size = properties_.find("Size");
    if (size == properties_.end())
        return;
    const Vector3* extent = std::get_if<Vector3>(&size->second);
    if (!extent)
        return;
    std::string material = "Plastic";
    if (const auto found = properties_.find("Material"); found != properties_.end())
        if (const EnumValue* item = std::get_if<EnumValue>(&found->second))
            material = item->itemName;
    // *** MEASURED 2026-08-30 (probe CUSTOMPP1): the custom density DOES win. ***
    // This note used to say the override was "not wired in because ... nobody has
    // measured what a client reports for a part carrying one". A client, on a
    // 2x2x2 part (volume 8):
    //
    //   Plastic, no custom                 Mass 5.6    = 8 x 0.7
    //   CustomPhysicalProperties(5, ...)   Mass 40     = 8 x 5
    //   Material -> Ice, custom still set  Mass 40     -- the custom still wins
    //   custom cleared, Ice                Mass 7.352  = 8 x 0.919
    //
    // The record is stored as a shared_ptr<const RecordValue>, so its Density is
    // read out of `fields` rather than being a plain Value alternative -- which is
    // what the old note gave as the reason for not doing it.
    double density = densityForMaterial(material);
    if (const auto custom = properties_.find("CustomPhysicalProperties");
        custom != properties_.end())
    {
        if (const auto* record =
                std::get_if<std::shared_ptr<const RecordValue>>(&custom->second))
            if (*record)
                for (const auto& field : (*record)->fields)
                    if (field.first == "Density")
                        if (const double* value = std::get_if<double>(&field.second))
                            density = *value;
    }
    // *** THE VOLUME USES THE float32 SIZE, NOT THE STORED DOUBLE. *** Size is
    // stored as a double (the default Y is 1.2) but a script READS float32 of
    // it (1.2000000476837158), because Vector3 components are narrowed on the
    // way out. Computing the volume from the stored double gave 9.6 and a mass
    // of 6.71999979019165, while a client answers 6.7200002670288086 -- the
    // float32 volume 9.600000381469727 times 0.7.
    //
    // The symptom was that a part whose Material was changed and changed BACK
    // no longer equalled an untouched one: the initial Mass was right and the
    // recomputed Mass was not, so `p.Mass == q.Mass` was false for two
    // identical parts. Measured 2026-08-31 (probe MASS1), where a client
    // answers the same value for both and equal = true.
    const auto narrow = [](double v) {
        return static_cast<double>(static_cast<float>(v));
    };
    const double mass = static_cast<double>(static_cast<float>(
        narrow(extent->x) * narrow(extent->y) * narrow(extent->z) * density));
    properties_["Mass"] = mass;
    properties_["AssemblyMass"] = mass;
}

void Instance::setProperty(std::string name, Value value)
{
    if (const double* number = std::get_if<double>(&value);
        number && propertyIsFloat32(name) && !classStoresDoubles(className_))
        value = static_cast<double>(static_cast<float>(*number));

    // *** TWO PROPERTIES CLAMP ON WRITE, AND THEY DISAGREE ABOUT NaN. ***
    // Measured 2026-08-31 (probe CLAMPS) by assigning each of
    // 0, 0.1, 0.9, 1, 5, 70, 120, 121, 179, 180, 1000, -5, -0.5, inf, -inf, nan
    // and reading back:
    //
    //     Camera/ViewportCamera.FieldOfView   [1, 120]     nan -> 1
    //     SurfaceGui.PixelsPerStud            [1, 10000]   nan -> nan
    //
    // The NaN difference is why these are written out rather than passed to
    // std::clamp: clamp leaves NaN alone (both comparisons are false), which is
    // right for PixelsPerStud and wrong for FieldOfView. Writing the FOV bound
    // as !(v >= low) catches NaN on the low side, exactly as a client does.
    //
    // Found by sweeping every float32-listed property for class exceptions --
    // it was looking for narrowing differences and turned up clamping instead.
    if (double* number = std::get_if<double>(&value))
    {
        bool refused = false;
        if (applyNumericClamp(*this, name, *number, refused) && refused)
            return;   // the client refuses this write; the stored value stands
    }
    // See the Attachment defaults above: a client stores Orientation.X as
    // NEGATIVE zero, and assigning a plain (0, 0, 0) does not clear it. Only the
    // X component, and only a zero -- every other value is stored as given.
    if (name == "Orientation" && isA("Attachment"))
    {
        if (Vector3* angles = std::get_if<Vector3>(&value))
            if (angles->x == 0.0)
                angles->x = -0.0;
    }

    // TextSize is an INTEGER on a client: setting 17.7 reads back 17, not 17.7.
    // Truncated rather than rounded -- 17.7 would round to 18. Measured, RBX_65.
    if (name == "TextSize")
        if (const double* number = std::get_if<double>(&value))
            value = std::trunc(*number);
    // A BasePart's Color is stored as 8 BITS PER CHANNEL, so it does not read
    // back what was written: setting 0.3 gives 0.29803922772407532, which is
    // exactly 76/255. Measured, RBX_64.
    //
    // The rule is TRUNCATION, and that single value settles it rather than
    // leaving a tie: 0.3 is not representable, so the stored float32 is
    // 0.30000001192092896 and times 255 that is 76.500003 -- just ABOVE the
    // halfway point. Rounding to nearest would give 77 and read back
    // 0.30196079611778259. A client gives 76, so it floors.
    //
    // This is a BasePart property specifically. A Frame's BackgroundColor3 keeps
    // full float32 precision in the same capture -- 0.3 reads back as
    // 0.30000001192092896 -- so the quantisation belongs to the part, not to
    // Color3 itself, and must not be applied to GUI colours.
    if (name == "Color" && isA("BasePart"))
    {
        if (const Color3* colour = std::get_if<Color3>(&value))
        {
            const auto quantise = [](double channel) {
                const double scaled = static_cast<double>(static_cast<float>(channel)) * 255.0;
                const double clamped = std::clamp(std::floor(scaled), 0.0, 255.0);
                // Divided: the one level this is MEASURED at (76) falls where
                // the two forms agree, so the form is not pinned by anything.
                // Divided is the safer default per the note on the helpers.
                return channel8Divided(clamped);
            };
            value = Color3{quantise(colour->r), quantise(colour->g), quantise(colour->b)};
        }
    }
    // AnchorPoint is CLAMPED to [0, 1] by a client, not merely stored: setting
    // 1.1 reads back 1, not 1.1000000238418579.
    if (name == "AnchorPoint")
    {
        if (const UDim2* pair = std::get_if<UDim2>(&value))
            value = UDim2{{std::clamp(pair->x.scale, 0.0, 1.0), pair->x.offset},
                          {std::clamp(pair->y.scale, 0.0, 1.0), pair->y.offset}};
        else if (const Vector2* point = std::get_if<Vector2>(&value))
            value = Vector2{std::clamp(point->x, 0.0, 1.0), std::clamp(point->y, 0.0, 1.0)};
    }
    if (name == "Name")
    {
        setName(valueToString(value));
        return;
    }
    if (name == "Archivable")
    {
        setArchivable(valueToBoolean(value, true));
        return;
    }

    // *** A WRITE OF THE VALUE ALREADY HELD CHANGES NOTHING. *** (owner,
    // 2026-10-12; E1) A client fires neither Changed nor the property's own
    // signal for it -- measured in Studio: Name "A" written twice more fired
    // nothing, and an Anchored handler re-setting true fired once. Firing it
    // made a handler that re-sets its own property recurse until the native
    // stack gave out (Infinite Yield's enableshiftlock, on DevEnableMouseLock).
    if (const Value* held = property(name); held && storedValuesEqual(*held, value))
        return;

    if (name == "CFrame")
    {
        const CFrame frame = valueToCFrame(value);
        properties_["CFrame"] = frame;
        properties_["Position"] = frame.position;
    }
    else if (name == "Position" && DataModel::classIsA(className_, "BasePart"))
    {
        const Vector3 position = valueToVector3(value);
        properties_["Position"] = position;
        CFrame frame = valueToCFrame(properties_["CFrame"]);
        frame.position = position;
        properties_["CFrame"] = frame;
    }
    else
    {
        properties_[name] = std::move(value);
    }
    if (name == "Size" || name == "Material" || name == "CustomPhysicalProperties")
        refreshMass();

    if (owner_)
        owner_->emit({ModelEventType::PropertyChanged, shared_from_this(), {}, std::move(name)});
}

void Instance::setAttribute(std::string name, Value value)
{
    attributes_[name] = std::move(value);
    if (owner_)
        owner_->emit({ModelEventType::AttributeChanged, shared_from_this(), {}, std::move(name)});
}

void Instance::removeAttribute(std::string_view name)
{
    if (attributes_.erase(std::string(name)) != 0 && owner_)
        owner_->emit({ModelEventType::AttributeChanged, shared_from_this(), {}, std::string(name)});
}

const Value* Instance::property(std::string_view name) const
{
    const auto iterator = properties_.find(std::string(name));
    return iterator == properties_.end() ? nullptr : &iterator->second;
}

const Value* Instance::attribute(std::string_view name) const
{
    const auto iterator = attributes_.find(std::string(name));
    return iterator == attributes_.end() ? nullptr : &iterator->second;
}

std::shared_ptr<Instance> Instance::findFirstChild(std::string_view childName, bool recursive) const
{
    for (const std::shared_ptr<Instance>& child : children_)
    {
        if (child->name() == childName)
            return child;
    }
    if (recursive)
    {
        for (const std::shared_ptr<Instance>& child : children_)
            if (std::shared_ptr<Instance> found = child->findFirstChild(childName, true))
                return found;
    }
    return {};
}

std::shared_ptr<Instance> Instance::findFirstChildOfClass(std::string_view className, bool recursive) const
{
    for (const std::shared_ptr<Instance>& child : children_)
    {
        if (child->className() == className)
            return child;
    }
    if (recursive)
    {
        for (const std::shared_ptr<Instance>& child : children_)
            if (std::shared_ptr<Instance> found = child->findFirstChildOfClass(className, true))
                return found;
    }
    return {};
}

std::shared_ptr<Instance> Instance::findFirstAncestor(std::string_view ancestorName) const
{
    std::shared_ptr<Instance> current = parent();
    while (current)
    {
        if (current->name() == ancestorName)
            return current;
        current = current->parent();
    }
    return {};
}

std::shared_ptr<Instance> Instance::findFirstAncestorOfClass(std::string_view className) const
{
    std::shared_ptr<Instance> current = parent();
    while (current)
    {
        if (current->className() == className)
            return current;
        current = current->parent();
    }
    return {};
}

std::vector<std::shared_ptr<Instance>> Instance::descendants() const
{
    std::vector<std::shared_ptr<Instance>> result;
    appendDescendants(const_cast<Instance*>(this)->shared_from_this(), result);
    return result;
}

bool Instance::isDescendantOf(const std::shared_ptr<Instance>& other) const
{
    if (!other)
        return false;
    std::shared_ptr<Instance> current = parent();
    while (current)
    {
        if (current == other)
            return true;
        current = current->parent();
    }
    return false;
}

bool Instance::isAncestorOf(const std::shared_ptr<Instance>& other) const
{
    return other && other->isDescendantOf(const_cast<Instance*>(this)->shared_from_this());
}

bool Instance::isA(std::string_view className) const
{
    return DataModel::classIsA(className_, className);
}

std::string Instance::fullName() const
{
    // The DataModel is left OUT of a descendant's path -- Workspace.Part, not
    // Place5.Workspace.Part -- which is right, and which left the DataModel's
    // own full name EMPTY, so a member miss on game read
    //     NotAProperty is not a valid member of DataModel ""
    //
    // This returned the literal "Game", on the stated grounds that "a client
    // answers Game". It does not: a client answers the PLACE's name, and the
    // capture saying so (INST1) was already on disk --
    //     NotAProperty is not a valid member of DataModel "Place5"
    // Returning the DataModel's own name rather than any literal means this
    // follows --placename, and would follow a rename by a script too.
    if (!parent() && className() == "DataModel")
        return name();

    std::vector<std::string> components;
    const Instance* current = this;
    while (current)
    {
        const std::shared_ptr<Instance> currentParent = current->parent();
        if (!currentParent)
        {
            if (current->className() != "DataModel")
                components.push_back(current->name());
            break;
        }
        components.push_back(current->name());
        if (currentParent->className() == "DataModel")
            break;
        current = currentParent.get();
    }

    std::reverse(components.begin(), components.end());
    std::ostringstream output;
    for (std::size_t index = 0; index < components.size(); ++index)
    {
        if (index != 0)
            output << '.';
        output << components[index];
    }
    return output.str();
}

std::shared_ptr<Instance> Instance::clone() const
{
    if (!owner_ || !archivable_ || destroyed_)
        return {};

    std::shared_ptr<Instance> result = owner_->createInstance(className_);
    result->name_ = name_;
    result->archivable_ = archivable_;
    result->properties_ = properties_;
    result->attributes_ = attributes_;
    for (const std::shared_ptr<Instance>& child : children_)
    {
        if (std::shared_ptr<Instance> clonedChild = child->clone())
        {
            std::string ignored;
            clonedChild->setParent(result, ignored);
        }
    }
    return result;
}

void Instance::clearAllChildren()
{
    std::vector<std::shared_ptr<Instance>> copy = children_;
    for (const std::shared_ptr<Instance>& child : copy)
        child->destroy();
}

void Instance::destroy()
{
    if (destroyed_)
        return;
    if (owner_)
        owner_->emit({ModelEventType::Destroying, shared_from_this(), {}, {}});
    clearAllChildren();
    std::string ignored;
    setParent({}, ignored);
    destroyed_ = true;
}

void Instance::removeChildPointer(const Instance* child)
{
    children_.erase(
        std::remove_if(children_.begin(), children_.end(), [child](const std::shared_ptr<Instance>& value) {
            return value.get() == child;
        }),
        children_.end()
    );
}

DataModel::DataModel()
{
    root_ = std::shared_ptr<Instance>(new Instance(this, nextId_++, "DataModel"));
    // *** NOT "Game". *** The DataModel is named after the PLACE -- measured
    // 2026-08-30 (DMNAME1, INST1), where a real client answered "Place4" and
    // then "Place5" as the place changed. "Game" is a value no client reports,
    // which made it a tell on its own. Place1 is Studio's name for a fresh
    // unsaved place, so it is at least a string a client really does produce;
    // --placename overrides it, and callers that care should set it.
    root_->name_ = "Place1";
    root_->properties_["Name"] = std::string("Place1");
    createDefaultServices();
}

std::shared_ptr<Instance> DataModel::root() const { return root_; }
std::shared_ptr<Instance> DataModel::workspace() const { return workspace_.lock(); }
std::shared_ptr<Instance> DataModel::localPlayer() const { return localPlayer_.lock(); }

std::shared_ptr<Instance> DataModel::createInstance(std::string className)
{
    if (className.empty())
        className = "Folder";
    std::shared_ptr<Instance> instance(new Instance(this, nextId_++, std::move(className)));
    created_.push_back(instance);
    return instance;
}

std::shared_ptr<Instance> DataModel::getService(std::string_view className)
{
    const std::string key = lower(className);
    const auto iterator = services_.find(key);
    if (iterator != services_.end())
    {
        if (std::shared_ptr<Instance> existing = iterator->second.lock())
            return existing;
    }

    std::shared_ptr<Instance> service = createInstance(std::string(className));
    // A handful of services are NAMED differently from their class. RunService
    // reports "Run Service", with a space -- measured on a client -- so a probe
    // reading .Name sees something the class name does not give it.
    // Swept every service under `game` 2026-08-31 (probe SVCNAME1): of 139,
    // exactly THREE are named differently from their class, and RunService was
    // the only one here. The other two were absent, so tostring() and .Name
    // answered the class name for them.
    //
    // Studio also carries a few objects whose Name is the literal "Instance"
    // (AssetDeliveryProxy, VirtualUser) and some with a blank ClassName; those
    // are Studio-context artifacts rather than members of a running game, and
    // are deliberately not modelled.
    static const std::unordered_map<std::string, std::string> spacedNames = {
        {"RunService", "Run Service"},
        {"ScriptContext", "Script Context"},
        {"TeleportService", "Teleport Service"},
        // The settings tree, whose names are display names rather than class
        // names. Reached through settings()/UserSettings() rather than game,
        // but created by this same path.
        {"GlobalSettings", "Global Settings"},
        {"UserSettings", "GlobalBasicSettings"},
        {"UserGameSettings", "GameSettings"},
        {"GameSettings", "Game Options"},
        {"NetworkSettings", "Network"},
        {"TaskScheduler", "Task Scheduler"},
        {"DebugSettings", "Diagnostics"},
        {"RenderSettings", "Rendering"},
        {"LuaSettings", "Lua"},
        {"PhysicsSettings", "Physics"},
    };
    const auto named = spacedNames.find(std::string(className));
    service->name_ = named != spacedNames.end() ? named->second : std::string(className);
    service->properties_["Name"] = service->name_;
    std::string error;
    service->setParent(root_, error);
    services_[key] = service;
    if (className == "Workspace")
        workspace_ = service;
    return service;
}

std::shared_ptr<Instance> DataModel::findService(std::string_view className) const
{
    const auto iterator = services_.find(lower(className));
    return iterator == services_.end() ? std::shared_ptr<Instance>{} : iterator->second.lock();
}

std::shared_ptr<Instance> DataModel::findPath(std::string_view path) const
{
    const std::vector<std::string> parts = splitPath(path);
    if (parts.empty())
        return root_;

    std::size_t index = 0;
    std::shared_ptr<Instance> current = root_;
    if (equalsIgnoreCase(parts[0], "game") || equalsIgnoreCase(parts[0], "DataModel"))
        ++index;
    else if (equalsIgnoreCase(parts[0], "workspace"))
    {
        current = workspace();
        ++index;
    }

    for (; index < parts.size() && current; ++index)
    {
        const std::string& part = parts[index];
        std::shared_ptr<Instance> next = current->findFirstChild(part, false);
        if (!next && current == root_)
        {
            // Services are commonly referenced with class names whose case differs from Name.
            for (const std::shared_ptr<Instance>& child : root_->children())
            {
                if (equalsIgnoreCase(child->name(), part) || equalsIgnoreCase(child->className(), part))
                {
                    next = child;
                    break;
                }
            }
        }
        current = next;
    }
    return current;
}

std::vector<std::shared_ptr<Instance>> DataModel::allInstances() const
{
    std::vector<std::shared_ptr<Instance>> result{root_};
    appendDescendants(root_, result);
    return result;
}

std::vector<std::shared_ptr<Instance>> DataModel::nilInstances() const
{
    std::vector<std::shared_ptr<Instance>> result;
    std::vector<std::weak_ptr<Instance>> live;
    live.reserve(created_.size());
    for (const std::weak_ptr<Instance>& weak : created_)
    {
        std::shared_ptr<Instance> instance = weak.lock();
        if (!instance)
            continue;                       // gone; drop it from the list
        live.push_back(weak);
        if (instance != root_ && !instance->parent())
            result.push_back(std::move(instance));
    }
    created_.swap(live);
    return result;
}

void DataModel::setEventSink(EventSink sink)
{
    eventSink_ = std::move(sink);
}

void DataModel::emit(ModelEvent event) const
{
    if (eventSink_)
        eventSink_(event);
}

void DataModel::attachRoots(const std::vector<std::shared_ptr<Instance>>& roots, const std::shared_ptr<Instance>& parent)
{
    for (const std::shared_ptr<Instance>& instance : roots)
    {
        std::string error;
        instance->setParent(parent, error);
    }
}

bool DataModel::classIsA(std::string_view className, std::string_view target)
{
    if (className == target || target == "Instance")
        return true;

    const std::string original(className);
    std::string current(original);
    std::unordered_set<std::string> visited;
    while (!current.empty() && visited.insert(current).second)
    {
        const auto iterator = inheritance().find(current);
        if (iterator == inheritance().end())
            break;
        current = iterator->second;
        if (current == target)
            return true;
    }

    // Unknown Roblox classes are still Instances. Service suffixes receive a useful fallback.
    if (target == "Service" && original.ends_with("Service"))
        return true;
    return false;
}

bool DataModel::isKnownClass(std::string_view className)
{
    if (className == "Instance")
        return true;
    const std::string name(className);
    if (inheritance().count(name))
        return true;
    for (const auto& [child, parent] : inheritance())
        if (parent == name)
            return true;
    return false;
}

bool DataModel::isRenderablePart(std::string_view className)
{
    return classIsA(className, "BasePart") && className != "Terrain";
}

bool DataModel::isGuiObject(std::string_view className)
{
    return classIsA(className, "GuiObject");
}

bool DataModel::isGuiBase2d(std::string_view className)
{
    return classIsA(className, "GuiBase2d");
}

bool DataModel::isGuiButton(std::string_view className)
{
    return classIsA(className, "GuiButton");
}

bool DataModel::isLayerCollector(std::string_view className)
{
    return classIsA(className, "LayerCollector");
}

bool DataModel::isServiceClass(std::string_view className)
{
    return classIsA(className, "Service") || className == "Workspace" || className == "DataModel";
}

void DataModel::createDefaultServices()
{
    static constexpr std::string_view serviceNames[] = {
        "Workspace", "Players", "ReplicatedStorage", "ReplicatedFirst", "ServerStorage",
        "ServerScriptService", "StarterGui", "StarterPlayer", "Lighting", "SoundService",
        "TweenService", "RunService", "UserInputService", "ContextActionService", "HttpService",
        "EncodingService",
        "CollectionService", "Debris", "MarketplaceService", "Teams", "TextService", "GuiService",
        "CoreGui", "Stats", "TestService", "InsertService", "LocalizationService", "TeleportService",
        "PathfindingService", "PhysicsService", "ProximityPromptService", "MaterialService",
    };

    for (std::string_view name : serviceNames)
        (void)getService(name);

    // CoreGui's two documented properties. Version is read-only in Roblox;
    // it is seeded with the value a live client reports rather than left absent.
    if (const std::shared_ptr<Instance> coreGui = getService("CoreGui"))
    {
        coreGui->setProperty("Version", std::int64_t{10});

        // *** CoreGui HAS A RobloxGui CHILD. *** Measured 2026-08-30 (probe
        // VELOIX2) against a real client: a ScreenGui named RobloxGui, whose
        // GetFullName is "CoreGui.RobloxGui". It was absent here, and an
        // anti-tamper sample walked straight into it:
        //
        //     local rg = cg:FindFirstChild("RobloxGui")
        //     if rg == nil then kill() end
        //     if rg.ClassName ~= "ScreenGui" then kill() end
        //
        // Its kill() only sets a flag, so the nil fell through to the next line
        // and the run died with "attempt to index nil with 'ClassName'" -- the
        // whole script, not just the check. Every other check in that sample
        // passed, so this one absence was the entire difference.
        //
        // Only RobloxGui is created. The same capture shows a Studio client
        // with eight CoreGui children (DraggerUI, PathEditFolder and the other
        // six), but those are STUDIO's own editor UI, not a player's, and
        // inventing them would be guessing at a set this host has no capture
        // for in a real game client.
        std::shared_ptr<Instance> robloxGui = createInstance("ScreenGui");
        robloxGui->setName("RobloxGui");
        std::string coreGuiError;
        robloxGui->setParent(coreGui, coreGuiError);
    }

    // *** WORKSPACE DEFAULTS, CAPTURED FROM A REAL CLIENT *** (studio-harness/
    // WORKSPACE1.txt). A sample stopped on workspace.Gravity, which no client
    // refuses. Values measured rather than written from memory -- Gravity is
    // the float32 of 196.2 and AirDensity is 0.0012000000569969416, neither of
    // which I would have typed correctly.
    //
    // *** AND THE CAPTURE IS WHY SEVERAL ARE ABSENT. *** The API dump lists
    // StreamingMinRadius, StreamingTargetRadius, StreamingIntegrityMode,
    // TouchesUseCollisionGroups, SignalBehavior, ModelStreamingBehavior,
    // StreamOutBehavior, PhysicsSteppingMethod and FluidForces as Security
    // "None" -- yet a real client RAISES "not a valid member of Workspace" on
    // every one of them. Adding them on the dump's word would have answered
    // where a client refuses, which is a tamper tell. The Security field is
    // necessary and NOT sufficient; only a capture settles it.
    if (const std::shared_ptr<Instance> ws = workspace())
    {
        ws->setProperty("Gravity", 196.19999694824219);
        ws->setProperty("FallenPartsDestroyHeight", -500.0);
        ws->setProperty("FallHeightEnabled", true);
        ws->setProperty("AirDensity", 0.0012000000569969416);
        ws->setProperty("AirTurbulenceIntensity", 0.0);
        ws->setProperty("GlobalWind", Vector3{});
        ws->setProperty("InsertPoint", Vector3{});
        ws->setProperty("AllowThirdPartySales", false);
        ws->setProperty("ClientAnimatorThrottling",
                        EnumValue{"ClientAnimatorThrottlingMode", "Default", 0});
        ws->setProperty("Retargeting", EnumValue{"AnimatorRetargetingMode", "Default", 0});
    }
    // *** STARTERPLAYER IS NEVER EMPTY ON A CLIENT. *** It always carries
    // StarterPlayerScripts and StarterCharacterScripts, in that order
    // (studio-harness SVCKIDS1). This host answered an EMPTY GetChildren(),
    // and that is not a cosmetic gap: a Luraph sample branches on
    // RunService:IsServer(), and on the server path it walks StarterPlayer's
    // children and then never returns. Under `--roblox local` the same sample
    // takes the client path, never looks, and completes -- which is why this
    // presented as "runs under --executor and --roblox local, hangs under
    // --roblox server" rather than as a missing member.
    //
    // Nothing is parented INTO them here. A fresh place has both containers
    // empty, which is what was measured, and inventing contents would be the
    // same class of mistake one level down.
    if (const std::shared_ptr<Instance> starterPlayer = getService("StarterPlayer"))
    {
        for (const char* name : {"StarterPlayerScripts", "StarterCharacterScripts"})
        {
            std::shared_ptr<Instance> child = createInstance(name);
            child->setName(name);
            std::string childError;
            child->setParent(starterPlayer, childError);
        }
    }

    // Terrain is an INSTANCE, not a scalar: a client answers a Terrain object
    // named "Terrain" parented to Workspace, so it is created rather than
    // stored as a property value.
    {
        std::shared_ptr<Instance> terrain = createInstance("Terrain");
        terrain->setName("Terrain");
        std::string terrainError;
        terrain->setParent(workspace(), terrainError);
        workspace()->setProperty("Terrain", InstanceRef{terrain});
    }
    std::shared_ptr<Instance> camera = createInstance("Camera");
    camera->setName("Camera");
    std::string error;
    camera->setParent(workspace(), error);
    workspace()->setProperty("CurrentCamera", InstanceRef{camera});
    // The CLASS default is Fixed (RBX_68, Instance.new("Camera")), but the camera a
    // running client puts in CurrentCamera is Custom. That second value is NOT
    // measured -- it is what this host has always reported and what a client shows
    // in practice -- so it is set here explicitly rather than left to the default.
    camera->setProperty("CameraType", EnumValue{"CameraType", "Custom", 5});

    std::shared_ptr<Instance> player = createInstance("Player");
    // A real-looking account name. This used to be the literal "LocalPlayer",
    // which no account is called -- a sample reading LocalPlayer.Name got a
    // value it could recognise as impossible, and protectors read it for
    // licence checks and per-user gating.
    player->setName("petduplicatordude");
    player->setProperty("DisplayName", std::string("petduplicatordude"));
    // A real logged-in account, not UserId 0 -- protectors send LocalPlayer.UserId
    // to their license server, and 0 reads as "no player".
    player->setProperty("UserId", std::int64_t{4484524399});
    // Set on the LOCAL player only, the same way UserId is: the class default
    // stays 0 for any other Player. An account zero days old is as unlikely as
    // one named "LocalPlayer".
    player->setProperty("AccountAge", std::int64_t{913});
    // LocaleId is deliberately NOT set here. It looks like a placeholder --
    // empty, while every LocalizationService locale field is "en-us" -- but a
    // LIVE CLIENT returns empty for it (studio-harness/PLAYER1.txt, player
    // csdgreagt43: `LocaleId string` with no value). The service reports the
    // client's locale; this per-player field is simply blank on a real client.
    // tests/fixtures/missing_members.luau pins it with 27 other captured Player
    // defaults, and that test is what caught an attempt to "fix" it.
    // A client reports CharacterAppearanceId equal to the account's UserId;
    // it tracks whatever identity this host uses rather than a captured one.
    player->setProperty("CharacterAppearanceId", std::int64_t{4484524399});
    player->setParent(getService("Players"), error);
    localPlayer_ = player;
    getService("Players")->setProperty("LocalPlayer", InstanceRef{player});

    for (std::string_view childClass : {"PlayerGui", "PlayerScripts", "Backpack"})
    {
        std::shared_ptr<Instance> child = createInstance(std::string(childClass));
        child->setName(std::string(childClass));
        child->setParent(player, error);
    }

    std::shared_ptr<Instance> character = createInstance("Model");
    // Roblox names the character model after the player, so this tracks the
    // name above rather than repeating the old literal.
    character->setName("petduplicatordude");
    character->setParent(workspace(), error);
    player->setProperty("Character", InstanceRef{character});

    std::shared_ptr<Instance> humanoid = createInstance("Humanoid");
    humanoid->setName("Humanoid");
    humanoid->setParent(character, error);

    std::shared_ptr<Instance> rootPart = createInstance("Part");
    rootPart->setName("HumanoidRootPart");
    rootPart->setProperty("Anchored", true);
    rootPart->setProperty("Transparency", 1.0);
    rootPart->setParent(character, error);
    character->setProperty("PrimaryPart", InstanceRef{rootPart});

    // Every real character carries an `Animate` LocalScript, and five UNC tests
    // reach for it by name -- getsenv, getscriptclosure, getscriptbytecode,
    // getscripthash and loadstring all failed with "attempt to index nil with
    // 'Source'" because the character had no scripts at all. The body is a
    // plausible stand-in rather than Roblox's real one: what those functions
    // need is a script whose Source compiles.
    std::shared_ptr<Instance> animate = createInstance("LocalScript");
    animate->setName("Animate");
    animate->setProperty("Source", std::string(R"LUA(
local Figure = script.Parent
local Humanoid = Figure:WaitForChild('Humanoid')
local pose = 'Standing'
local function onRunning(speed)
    if speed > 0.01 then pose = 'Running' else pose = 'Standing' end
end
local function onDied() pose = 'Dead' end
Humanoid.Died:Connect(onDied)
Humanoid.Running:Connect(onRunning)
)LUA"));
    animate->setParent(character, error);

    std::shared_ptr<Instance> head = createInstance("Part");
    head->setName("Head");
    head->setParent(character, error);
}

std::string valueToString(const Value& value)
{
    return std::visit([](const auto& item) -> std::string {
        using T = std::decay_t<decltype(item)>;
        if constexpr (std::is_same_v<T, std::monostate>) return "nil";
        else if constexpr (std::is_same_v<T, bool>) return item ? "true" : "false";
        else if constexpr (std::is_same_v<T, std::int64_t>) return std::to_string(item);
        else if constexpr (std::is_same_v<T, double>)
        {
            std::ostringstream stream;
            stream << std::setprecision(15) << item;
            return stream.str();
        }
        else if constexpr (std::is_same_v<T, std::string>) return item;
        else if constexpr (std::is_same_v<T, Vector2>) return std::to_string(item.x) + ", " + std::to_string(item.y);
        else if constexpr (std::is_same_v<T, Vector3>) return std::to_string(item.x) + ", " + std::to_string(item.y) + ", " + std::to_string(item.z);
        else if constexpr (std::is_same_v<T, Color3>) return std::to_string(item.r) + ", " + std::to_string(item.g) + ", " + std::to_string(item.b);
        else if constexpr (std::is_same_v<T, UDim>) return "{" + std::to_string(item.scale) + ", " + std::to_string(item.offset) + "}";
        else if constexpr (std::is_same_v<T, UDim2>) return "{" + std::to_string(item.x.scale) + ", " + std::to_string(item.x.offset) + "}, {" + std::to_string(item.y.scale) + ", " + std::to_string(item.y.offset) + "}";
        else if constexpr (std::is_same_v<T, CFrame>) return std::to_string(item.position.x) + ", " + std::to_string(item.position.y) + ", " + std::to_string(item.position.z);
        else if constexpr (std::is_same_v<T, NumberRange>) return std::to_string(item.minimum) + " " + std::to_string(item.maximum);
        else if constexpr (std::is_same_v<T, Rect>) return "Rect";
        else if constexpr (std::is_same_v<T, EnumValue>) return "Enum." + item.enumName + "." + item.itemName;
        else if constexpr (std::is_same_v<T, InstanceRef>)
        {
            if (std::shared_ptr<Instance> instance = item.value.lock())
                return instance->fullName();
            return "nil";
        }
        else return {};
    }, value);
}

double valueToNumber(const Value& value, double fallback)
{
    if (const auto* number = std::get_if<double>(&value)) return *number;
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return static_cast<double>(*integer);
    if (const auto* boolean = std::get_if<bool>(&value)) return *boolean ? 1.0 : 0.0;
    return fallback;
}

bool valueToBoolean(const Value& value, bool fallback)
{
    if (const auto* boolean = std::get_if<bool>(&value)) return *boolean;
    if (const auto* number = std::get_if<double>(&value)) return *number != 0.0;
    if (const auto* integer = std::get_if<std::int64_t>(&value)) return *integer != 0;
    return fallback;
}

Vector2 valueToVector2(const Value& value, Vector2 fallback)
{
    if (const auto* vector = std::get_if<Vector2>(&value)) return *vector;
    return fallback;
}

Vector3 valueToVector3(const Value& value, Vector3 fallback)
{
    if (const auto* vector = std::get_if<Vector3>(&value)) return *vector;
    if (const auto* frame = std::get_if<CFrame>(&value)) return frame->position;
    return fallback;
}

Color3 valueToColor3(const Value& value, Color3 fallback)
{
    if (const auto* color = std::get_if<Color3>(&value)) return *color;
    return fallback;
}

UDim2 valueToUDim2(const Value& value, UDim2 fallback)
{
    if (const auto* dimension = std::get_if<UDim2>(&value)) return *dimension;
    return fallback;
}

CFrame valueToCFrame(const Value& value, CFrame fallback)
{
    if (const auto* frame = std::get_if<CFrame>(&value)) return *frame;
    if (const auto* position = std::get_if<Vector3>(&value))
    {
        fallback.position = *position;
        return fallback;
    }
    return fallback;
}

CFrame cframeFromEuler(double xRadians, double yRadians, double zRadians, Vector3 position)
{
    // *** THE WHOLE ROUND TRIP IS float32, INCLUDING THE INPUT ANGLE. ***
    //
    // A client stores a CFrame as twelve float32s, so the rotation basis below
    // is float32 and ToEulerAnglesXYZ extracts from float32. The part that is
    // easy to get wrong -- and that a first attempt DID get wrong -- is the
    // ANGLE ITSELF: CFrame.Angles takes float parameters, so the argument is
    // narrowed BEFORE the trig, not after.
    //
    // Measured against Studio at three angles, which separate the candidates
    // cleanly:
    //
    //                       0.2                    0.1                    1/3
    //   Studio              0.19999998807907104    0.10000000149011612    0.3333333432674408
    //   round the RESULT    0.20000000298023224 X  0.10000000149011612    0.3333333432674408   2/3
    //   f32 basis only      0.19999998807907104    0.099999994039535522 X 0.33333331346511841 X 1/3
    //   f32 IN and out      0.19999998807907104    0.10000000149011612    0.3333333432674408   3/3
    //
    // Note the middle row: narrowing only the basis, which is the obvious
    // reading of "store it as float32", is right at 0.2 and WRONG at the other
    // two. And note the top row: rounding the answer on the way out is right at
    // 0.1 and 1/3 and wrong at 0.2, because float32(0.2) = 0.20000000298023224
    // while a client answers one float32 ULP BELOW that. Neither halfway model
    // survives all three; only narrowing at both ends does.
    CFrame frame;
    frame.position = position;
    frame.rotation = rotationFromEuler("XYZ", xRadians, yRadians, zRadians);
    return frame;
}

std::array<double, 9> rotationFromEuler(std::string_view order, double xRadians, double yRadians,
                                        double zRadians)
{
    // *** THE PRODUCT OF THE THREE AXIS MATRICES, LEFT TO RIGHT, WITH THEIR
    // STRUCTURAL ZEROS LEFT OUT OF EVERY SUM. *** (A * B) * C in float32 gets
    // every non-zero entry right for all six orders, but the SIGN OF ZERO wrong
    // wherever a sum of exact zeros meets a -sin(0): a client answers -0 for
    // fromEulerAngles(0, pi/2, 0, YXZ)[1][2], the closed-form -sin(x), where a
    // plain product sums 0 + -0 + 0 = +0. Dropping the terms that are zero by
    // construction is exactly the closed form, and fits 78/78 across the six
    // orders (FIT1); the plain product fits 70/78, right-associated 32/78.
    //
    // cos and sin are the UCRT's cosf/sinf of the float32 angle, not the
    // correctly rounded value: they differ on 0.26% of angles, and a client
    // matched the UCRT on 24 of 24 such angles and the correctly rounded value
    // on none (FIT3). The angle is narrowed first -- the parameters are floats.
    struct Axis
    {
        float value[9];
        bool zero[9];
    };
    const auto axisMatrix = [](char which, float angle) {
        const float c = ::cosf(angle);
        const float s = ::sinf(angle);
        Axis m{};
        for (int i = 0; i < 9; ++i)
        {
            m.value[i] = 0.0f;
            m.zero[i] = true;
        }
        const auto set = [&m](int i, float v) {
            m.value[i] = v;
            m.zero[i] = false;
        };
        if (which == 'X')
        {
            set(0, 1.0f); set(4, c); set(5, -s); set(7, s); set(8, c);
        }
        else if (which == 'Y')
        {
            set(0, c); set(2, s); set(4, 1.0f); set(6, -s); set(8, c);
        }
        else
        {
            set(0, c); set(1, -s); set(3, s); set(4, c); set(8, 1.0f);
        }
        return m;
    };
    const auto product = [](const Axis& a, const Axis& b) {
        Axis out{};
        for (int row = 0; row < 3; ++row)
        {
            for (int col = 0; col < 3; ++col)
            {
                bool any = false;
                float sum = 0.0f;
                for (int k = 0; k < 3; ++k)
                {
                    if (a.zero[row * 3 + k] || b.zero[k * 3 + col])
                        continue;
                    const float term = a.value[row * 3 + k] * b.value[k * 3 + col];
                    sum = any ? sum + term : term;
                    any = true;
                }
                out.value[row * 3 + col] = any ? sum : 0.0f;
                out.zero[row * 3 + col] = !any;
            }
        }
        return out;
    };
    const auto angleFor = [&](char which) {
        return static_cast<float>(which == 'X' ? xRadians : (which == 'Y' ? yRadians : zRadians));
    };
    std::string_view use = order.size() == 3 ? order : std::string_view("XYZ");
    const Axis first = axisMatrix(use[0], angleFor(use[0]));
    const Axis second = axisMatrix(use[1], angleFor(use[1]));
    const Axis third = axisMatrix(use[2], angleFor(use[2]));
    const Axis result = product(product(first, second), third);
    std::array<double, 9> rotation{};
    for (std::size_t i = 0; i < 9; ++i)
        rotation[i] = static_cast<double>(result.value[i]);
    return rotation;
}

CFrame multiply(const CFrame& left, const CFrame& right)
{
    // FLOAT32 THROUGHOUT, exactly as transformPoint below and for the same
    // reason. The ROTATION product was accumulated in double and rounded once at
    // the boundary, which is one ULP out: (cf * cf2) rotation[0] came back
    // 0.26405200362205505 against a client's 0.26405203342437744. Rounding after
    // every multiply and add reproduces the client value exactly.
    //
    // Narrowing the stored rotation at the push boundary is necessary but NOT
    // sufficient: with it narrowed the answer was still the double-accumulated
    // one, so the accumulation width is a second, independent difference -- the
    // same pair of causes RBX_62 exposed for the position. Measured, RBX_62.
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    CFrame result;
    for (int row = 0; row < 3; ++row)
    {
        for (int column = 0; column < 3; ++column)
        {
            double sum = r(left.rotation[row * 3] * right.rotation[column]);
            for (int inner = 1; inner < 3; ++inner)
                sum = r(sum + r(left.rotation[row * 3 + inner]
                                * right.rotation[inner * 3 + column]));
            result.rotation[row * 3 + column] = sum;
        }
    }
    result.position = transformPoint(left, right.position);
    return result;
}

Vector3 transformPoint(const CFrame& frame, const Vector3& point)
{
    // FLOAT32 THROUGHOUT, rounding after every multiply and add -- the same rule
    // RBX_61 pinned for Lerp. Accumulating in double and rounding once gives
    // (cf * cf2).X = 3.1400697231292725 where a client says 3.1400694847106934.
    // Narrowing the CFrame's stored position (which is the root defect, RBX_62)
    // is necessary but NOT sufficient for this one: with the position already
    // float32 the answer was still the double-accumulated value, so the
    // accumulation width is a second, independent difference.
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };
    const auto axis = [&r](double base, double a, double x, double b, double y, double c, double z) {
        // THE THREE PRODUCTS ARE SUMMED FIRST, and the position added LAST.
        // Folding the position in at the start -- which is what this did --
        // agrees on some inputs and not others: cf * cf2 came out right either
        // way, but PointToWorldSpace answered 6.9634075164794922 against a
        // client's 6.963407039642334. Measured, RBX_60.
        return r(r(r(r(a * x) + r(b * y)) + r(c * z)) + base);
    };
    return {
        axis(frame.position.x, frame.rotation[0], point.x, frame.rotation[1], point.y, frame.rotation[2], point.z),
        axis(frame.position.y, frame.rotation[3], point.x, frame.rotation[4], point.y, frame.rotation[5], point.z),
        axis(frame.position.z, frame.rotation[6], point.x, frame.rotation[7], point.y, frame.rotation[8], point.z),
    };
}
bool isKnownClassName(std::string_view name)
{
    if (customluau::robloxclasses::isCreatable(name)
        || customluau::robloxclasses::isService(name))
        return true;
    return knownClassNames().count(std::string(name)) != 0;
}

} // namespace roblox
