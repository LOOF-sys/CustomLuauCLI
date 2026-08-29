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

        // The Light branch was absent, so PointLight:IsA("Light") answered FALSE
        // where a client answers true -- a guest-visible difference, not just an
        // internal one, and these samples fingerprint their environment by
        // exactly this kind of query.
        {"Light", "Instance"},
        {"PointLight", "Light"},
        {"SpotLight", "Light"},
        {"SurfaceLight", "Light"},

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

namespace { bool propertyIsFloat32(std::string_view name); }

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
        properties_["Shape"] = EnumValue{"PartType", "Block", 1};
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
        // ENUM-TYPED, not strings. These were plain std::string, so typeof()
        // answered "string" where a client answers "EnumItem", tostring()
        // differed, and using one as a table key behaved differently -- the same
        // class of defect as the un-interned EnumItems, one level up. Values
        // taken from the host's own enum table rather than written from memory.
        // SortOrder's default was ALSO wrong: Name, not LayoutOrder. RBX_67.
        properties_["FillDirection"] = EnumValue{"FillDirection", "Vertical", 1};
        properties_["HorizontalFlex"] = EnumValue{"UIFlexAlignment", "None", 0};
        properties_["VerticalFlex"] = EnumValue{"UIFlexAlignment", "None", 0};
        properties_["ItemLineAlignment"] = EnumValue{"ItemLineAlignment", "Automatic", 0};
        properties_["Wraps"] = false;
        // UIGridLayout is the exception: it fills HORIZONTALLY where the other
        // layout classes fill vertically. UIPageLayout also carries an easing
        // pair the others do not. Measured, RBX_68.
        if (className_ == "UIGridLayout")
            properties_["FillDirection"] = EnumValue{"FillDirection", "Horizontal", 0};
        if (className_ == "UIPageLayout")
            properties_["EasingStyle"] = EnumValue{"EasingStyle", "Back", 2};
        properties_["Padding"] = UDim{};
        properties_["SortOrder"] = EnumValue{"SortOrder", "Name", 0};
        properties_["HorizontalAlignment"] = EnumValue{"HorizontalAlignment", "Left", 1};
        properties_["VerticalAlignment"] = EnumValue{"VerticalAlignment", "Top", 1};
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
        // INFINITY on a client, not 1e9. A script comparing against math.huge
        // or formatting it sees a different value entirely.
        properties_["MaxSize"] = Vector2{std::numeric_limits<double>::infinity(),
                                         std::numeric_limits<double>::infinity()};
        properties_["MinTextSize"] = std::int64_t{1};
        properties_["MaxTextSize"] = std::int64_t{100};
        properties_["AspectRatio"] = 1.0;
    }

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
    if (className_ == "ScreenGui")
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
        // TextButton's default text is 27/42/53, not black like TextLabel's.
        properties_["TextColor3"] = (className_ == "TextButton")
                                        ? Color3{channel8Reciprocal(27.0),
                                                 channel8Reciprocal(42.0),
                                                 channel8Reciprocal(53.0)}
                                        : Color3{};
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
        // NOT added: TeamColor is a BrickColor, which this model has no type for,
        // and User is the User datatype AND carries a per-account token. Both stay
        // absent rather than faked -- see the SelectionBox note for the same call.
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

    if (DataModel::classIsA(className_, "LuaSourceContainer"))
    {
        properties_["Source"] = std::string{};
        properties_["Disabled"] = false;
    }

    // Narrow the DEFAULTS through the same float32 rule that applies on write.
    // Without this a property could be a float once a script assigned to it and
    // a double until then -- Humanoid.JumpHeight read 7.2000000000000002 as a
    // default and 7.1999998092651367 after being set to the same number.
    for (auto& entry : properties_)
        if (propertyIsFloat32(entry.first))
            if (const double* number = std::get_if<double>(&entry.second))
                entry.second = static_cast<double>(static_cast<float>(*number));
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
    player->setName("LocalPlayer");
    player->setProperty("DisplayName", std::string("LocalPlayer"));
    // A real logged-in account, not UserId 0 -- protectors send LocalPlayer.UserId
    // to their license server, and 0 reads as "no player".
    player->setProperty("UserId", std::int64_t{4484524399});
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
} // namespace roblox
