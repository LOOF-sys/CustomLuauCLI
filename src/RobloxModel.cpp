#include "RobloxModel.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <iomanip>
#include <sstream>
#include <stdexcept>
#include <type_traits>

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

        {"BasePart", "PVInstance"},
        {"Part", "BasePart"},
        {"MeshPart", "BasePart"},
        {"UnionOperation", "PartOperation"},
        {"NegateOperation", "PartOperation"},
        {"PartOperation", "BasePart"},
        {"SpawnLocation", "Part"},
        {"Seat", "Part"},
        {"VehicleSeat", "BasePart"},
        {"TrussPart", "BasePart"},
        {"WedgePart", "FormFactorPart"},
        {"CornerWedgePart", "Part"},
        {"FormFactorPart", "BasePart"},
        {"Terrain", "BasePart"},

        {"Attachment", "Instance"},
        {"Bone", "Attachment"},
        {"Constraint", "Instance"},
        {"WeldConstraint", "Constraint"},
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
        {"SurfaceGui", "LayerCollector"},
        {"BillboardGui", "LayerCollector"},
        {"GuiBase2d", "Instance"},
        // Path2D is a GuiBase2d, NOT a GuiObject: it carries the Absolute
        // members and none of the Size/Position/BackgroundColor3 ones.
        {"Path2D", "GuiBase2d"},
        {"GuiObject", "GuiBase2d"},
        {"Frame", "GuiObject"},
        {"ScrollingFrame", "GuiObject"},
        {"CanvasGroup", "GuiObject"},
        {"GuiButton", "GuiObject"},
        {"TextButton", "GuiButton"},
        {"ImageButton", "GuiButton"},
        {"TextLabel", "GuiObject"},
        {"TextBox", "GuiObject"},
        {"ImageLabel", "GuiObject"},
        {"ViewportFrame", "GuiObject"},
        {"VideoFrame", "GuiObject"},
        {"UIComponent", "Instance"},
        {"UIListLayout", "UIGridStyleLayout"},
        {"UIGridLayout", "UIGridStyleLayout"},
        {"UIPageLayout", "UIGridStyleLayout"},
        {"UITableLayout", "UIGridStyleLayout"},
        {"UIGridStyleLayout", "UIComponent"},
        {"UIPadding", "UIComponent"},
        {"UICorner", "UIComponent"},
        {"UIStroke", "UIComponent"},
        {"UIScale", "UIComponent"},
        {"UIAspectRatioConstraint", "UIComponent"},
        {"UISizeConstraint", "UIComponent"},
        {"UITextSizeConstraint", "UIComponent"},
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
        {"SelectionBox", "Instance"},
        {"SelectionSphere", "Instance"},

        {"Backpack", "Instance"},
        {"PlayerScripts", "Instance"},
        {"Tool", "BackpackItem"},
        {"HopperBin", "BackpackItem"},
        {"BackpackItem", "Instance"},
        {"Player", "Instance"},
        {"Team", "Instance"},

        {"Tween", "Instance"},
        {"RBXScriptConnection", "Instance"},

        {"Service", "Instance"},
        {"Players", "Service"},
        {"ReplicatedStorage", "Service"},
        {"ReplicatedFirst", "Service"},
        {"ServerStorage", "Service"},
        {"ServerScriptService", "Service"},
        {"StarterGui", "Service"},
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
        {"GlobalSettings", "Instance"},
        {"UserSettings", "Instance"},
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
    };
    return values;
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
        // No SelectedControlPoint: Roblox has no such property, and inventing
        // one answered where a real client raises.
    }

    // SoundService carried no properties at all, so DistanceFactor -- which is
    // documented and which a sample read directly -- threw "not a valid member".
    // The neighbours are seeded at the same time for the same reason: they are
    // documented, they have known defaults, and adding them one report at a
    // time costs a round trip each.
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
        properties_["Size"] = Vector3{4.0, 1.0, 2.0};
        properties_["CFrame"] = CFrame{};
        properties_["Color"] = Color3{0.639, 0.635, 0.647};
        properties_["Transparency"] = 0.0;
        properties_["LocalTransparencyModifier"] = 0.0;
        properties_["Anchored"] = false;
        properties_["CanCollide"] = true;
        properties_["CanTouch"] = true;
        properties_["CanQuery"] = true;
        properties_["Material"] = EnumValue{"Material", "Plastic", 256};
        properties_["Reflectance"] = 0.0;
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
        properties_["ExtentsSize"] = Vector3{4.0, 1.0, 2.0};
        properties_["CenterOfMass"] = Vector3{};
        properties_["AssemblyCenterOfMass"] = Vector3{};
        // Recomputed by refreshMass() whenever Size or Material changes; this is
        // only the value for the default 4 x 1 x 2 Plastic part.
        properties_["Mass"] = 5.5999999046325684;
        properties_["AssemblyMass"] = 5.5999999046325684;
        properties_["Locked"] = false;
        properties_["Massless"] = false;
        properties_["CastShadow"] = true;
        properties_["EnableFluidForces"] = true;
        properties_["AudioCanCollide"] = false;
        properties_["CollisionGroup"] = std::string("Default");
        properties_["MaterialVariant"] = std::string();
        properties_["ReceiveAge"] = 0.0;
        properties_["ResizeIncrement"] = 1.0;
        properties_["RootPriority"] = std::int64_t{0};
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
        for (const char* face : {"TopSurface", "BottomSurface", "LeftSurface",
                                 "RightSurface", "FrontSurface", "BackSurface"})
            properties_[face] = EnumValue{"SurfaceType", "Smooth", 0};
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
        properties_["Enabled"] = true;
        properties_["DisplayOrder"] = std::int64_t{0};
        properties_["IgnoreGuiInset"] = false;
        properties_["ResetOnSpawn"] = true;
    }

    // Layout and constraint objects carry read-only measurements that scripts
    // read directly. Infinite Yield stops on `cmdListLayout.AbsoluteContentSize.Y`
    // without them, because a missing property reads as nil and is then indexed.
    if (className_ == "UIListLayout" || className_ == "UIGridLayout"
        || className_ == "UIPageLayout" || className_ == "UITableLayout"
        || className_ == "UIGridStyleLayout" || className_ == "UIFlexItem")
    {
        properties_["AbsoluteContentSize"] = Vector2{};
        properties_["FillDirection"] = std::string{"Vertical"};
        properties_["Padding"] = UDim{};
        properties_["SortOrder"] = std::string{"LayoutOrder"};
        properties_["HorizontalAlignment"] = std::string{"Left"};
        properties_["VerticalAlignment"] = std::string{"Top"};
    }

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

    if (className_ == "UISizeConstraint" || className_ == "UITextSizeConstraint"
        || className_ == "UIAspectRatioConstraint")
    {
        properties_["MinSize"] = Vector2{};
        properties_["MaxSize"] = Vector2{1e9, 1e9};
        properties_["MinTextSize"] = std::int64_t{1};
        properties_["MaxTextSize"] = std::int64_t{100};
        properties_["AspectRatio"] = 1.0;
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
        properties_["Size"] = UDim2{UDim{0.0, 100}, UDim{0.0, 100}};
        properties_["AnchorPoint"] = Vector2{};
        properties_["AbsolutePosition"] = Vector2{};
        properties_["AbsoluteSize"] = Vector2{100.0, 100.0};
        properties_["Visible"] = true;
        properties_["Active"] = false;
        properties_["Selectable"] = false;
        properties_["ClipsDescendants"] = false;
        properties_["BackgroundColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["BackgroundTransparency"] = 0.0;
        properties_["BorderColor3"] = Color3{};
        properties_["BorderSizePixel"] = std::int64_t{1};
        properties_["Rotation"] = 0.0;
        properties_["ZIndex"] = std::int64_t{1};
        properties_["LayoutOrder"] = std::int64_t{0};
    }

    if (className_ == "TextLabel" || className_ == "TextButton" || className_ == "TextBox")
    {
        properties_["Text"] = std::string{};
        properties_["TextColor3"] = Color3{};
        properties_["TextTransparency"] = 0.0;
        properties_["TextSize"] = 14.0;
        properties_["TextScaled"] = false;
        properties_["TextWrapped"] = false;
        properties_["RichText"] = false;
        properties_["Font"] = EnumValue{"Font", "Legacy", 0};
    }

    if (className_ == "ImageLabel" || className_ == "ImageButton")
    {
        properties_["Image"] = std::string{};
        properties_["ImageColor3"] = Color3{1.0, 1.0, 1.0};
        properties_["ImageTransparency"] = 0.0;
    }

    if (className_ == "Camera")
    {
        properties_["CFrame"] = CFrame{Vector3{0.0, 8.0, 18.0}};
        properties_["Focus"] = CFrame{};
        properties_["FieldOfView"] = 70.0;
        properties_["CameraType"] = EnumValue{"CameraType", "Custom", 5};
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
        properties_["DisplayName"] = name_;
        properties_["AccountAge"] = std::int64_t{0};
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
    if (className_ == "Vector3Value") properties_["Value"] = Vector3{};
    if (className_ == "CFrameValue") properties_["Value"] = CFrame{};
    if (className_ == "Color3Value") properties_["Value"] = Color3{};

    if (DataModel::classIsA(className_, "LuaSourceContainer"))
    {
        properties_["Source"] = std::string{};
        properties_["Disabled"] = false;
    }
}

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
        || name == "BackgroundTransparency" || name == "Rotation";
}

// Material densities, as a client reports them through Mass. Plastic is the
// BasePart default and the only one measured so far (RBX_64: a 1.1 x 2.2 x 3.3
// part has Mass 5.5901999473571777, which is the volume times 0.7).
double densityForMaterial(std::string_view material)
{
    if (material == "Plastic" || material == "SmoothPlastic" || material.empty()) return 0.7;
    if (material == "Wood" || material == "WoodPlanks") return 0.35;
    if (material == "Slate" || material == "Concrete") return 2.691;
    if (material == "Brick" || material == "Cobblestone") return 2.0;
    if (material == "Granite" || material == "Marble" || material == "Limestone") return 2.691;
    if (material == "Metal" || material == "CorrodedMetal" || material == "DiamondPlate") return 7.85;
    if (material == "Grass" || material == "Sand" || material == "Fabric") return 0.9;
    if (material == "Ice" || material == "Glass") return 0.92;
    if (material == "Neon" || material == "ForceField" || material == "Air") return 0.7;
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
    // NOTE: CustomPhysicalProperties should override the material density here.
    // It is not wired in because that record's stored representation is not a
    // plain Value alternative, and nobody has measured what a client reports for
    // a part carrying one -- so this would be a guess on top of a guess.
    const double density = densityForMaterial(material);
    const double mass = static_cast<double>(
        static_cast<float>(extent->x * extent->y * extent->z * density));
    properties_["Mass"] = mass;
    properties_["AssemblyMass"] = mass;
}

void Instance::setProperty(std::string name, Value value)
{
    if (const double* number = std::get_if<double>(&value); number && propertyIsFloat32(name))
        value = static_cast<double>(static_cast<float>(*number));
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
    // Game.Workspace.Part -- which is right, and which left the DataModel's own
    // full name EMPTY. A client answers "Game", so a member miss on game read
    //     NotAProperty is not a valid member of DataModel ""
    // where a client says
    //     NotAProperty is not a valid member of DataModel "Game"
    if (!parent() && className() == "DataModel")
        return "Game";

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
    // Roblox names the DataModel "Game" with a capital G, even though the global
    // that reaches it is spelled `game`. A script can read the Name and tell the
    // difference; path lookups stay case-insensitive either way.
    root_->name_ = "Game";
    root_->properties_["Name"] = std::string("Game");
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
    static const std::unordered_map<std::string, std::string> spacedNames = {
        {"RunService", "Run Service"},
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
    }

    std::shared_ptr<Instance> camera = createInstance("Camera");
    camera->setName("Camera");
    std::string error;
    camera->setParent(workspace(), error);
    workspace()->setProperty("CurrentCamera", InstanceRef{camera});

    std::shared_ptr<Instance> player = createInstance("Player");
    player->setName("LocalPlayer");
    player->setProperty("DisplayName", std::string("LocalPlayer"));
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
    character->setName("LocalPlayer");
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
    const auto r = [](double v) { return static_cast<double>(static_cast<float>(v)); };

    const double ax = r(xRadians), ay = r(yRadians), az = r(zRadians);
    const double cx = r(std::cos(ax)), sx = r(std::sin(ax));
    const double cy = r(std::cos(ay)), sy = r(std::sin(ay));
    const double cz = r(std::cos(az)), sz = r(std::sin(az));

    // Roblox CFrame.Angles uses XYZ intrinsic rotations. Each product is
    // rounded as it is formed, the way a float32 matrix accumulates.
    CFrame frame;
    frame.position = position;
    frame.rotation = {
        r(cy * cz), r(-cy * sz), sy,
        r(r(r(sx * sy) * cz) + r(cx * sz)), r(r(-r(r(sx * sy) * sz)) + r(cx * cz)), r(-r(sx * cy)),
        r(r(-r(r(cx * sy) * cz)) + r(sx * sz)), r(r(r(cx * sy) * sz) + r(sx * cz)), r(cx * cy),
    };
    return frame;
}

CFrame multiply(const CFrame& left, const CFrame& right)
{
    CFrame result;
    for (int row = 0; row < 3; ++row)
    {
        for (int column = 0; column < 3; ++column)
        {
            result.rotation[row * 3 + column] = 0.0;
            for (int inner = 0; inner < 3; ++inner)
                result.rotation[row * 3 + column] += left.rotation[row * 3 + inner] * right.rotation[inner * 3 + column];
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
        return r(r(r(base + r(a * x)) + r(b * y)) + r(c * z));
    };
    return {
        axis(frame.position.x, frame.rotation[0], point.x, frame.rotation[1], point.y, frame.rotation[2], point.z),
        axis(frame.position.y, frame.rotation[3], point.x, frame.rotation[4], point.y, frame.rotation[5], point.z),
        axis(frame.position.z, frame.rotation[6], point.x, frame.rotation[7], point.y, frame.rotation[8], point.z),
    };
}
} // namespace roblox
