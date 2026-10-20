#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <variant>
#include <vector>

namespace roblox
{
struct Vector2
{
    double x = 0.0;
    double y = 0.0;
};

struct Vector3
{
    double x = 0.0;
    double y = 0.0;
    double z = 0.0;
};

struct Color3
{
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
};

struct UDim
{
    double scale = 0.0;
    std::int32_t offset = 0;
};

struct UDim2
{
    UDim x;
    UDim y;
};

struct CFrame
{
    Vector3 position;
    std::array<double, 9> rotation{1.0, 0.0, 0.0, 0.0, 1.0, 0.0, 0.0, 0.0, 1.0};
};

struct NumberRange
{
    double minimum = 0.0;
    double maximum = 0.0;
};

struct Rect
{
    Vector2 minimum;
    Vector2 maximum;
};

struct EnumValue
{
    std::string enumName;
    std::string itemName;
    std::int64_t value = 0;
};

class Instance;
class DataModel;

struct InstanceRef
{
    std::weak_ptr<Instance> value;
};

struct RecordValue;

using Value = std::variant<
    std::monostate,
    bool,
    std::int64_t,
    double,
    std::string,
    Vector2,
    Vector3,
    Color3,
    UDim,
    UDim2,
    CFrame,
    NumberRange,
    Rect,
    EnumValue,
    InstanceRef,
    std::shared_ptr<const RecordValue>
>;

// A record datatype -- PhysicalProperties, NumberSequence, Font and the rest of
// the types the environment models as records -- stored on an instance property.
//
// Held behind a shared_ptr because a record's fields are themselves Values, which
// makes the variant recursive. A record is immutable once built, so sharing one
// between copies is safe and copying a property stays a pointer copy.
//
// `children` carries the keypoint arrays NumberSequence and ColorSequence hold:
// those keypoints are themselves records rather than Values, so they cannot live
// in `fields`. This mirrors RecordBox in the environment exactly, which is what
// lets a record survive a round trip through a property unchanged.
struct RecordValue
{
    std::string typeName;
    std::vector<std::pair<std::string, Value>> fields;
    std::vector<Value> positional;
    std::string childTypeName;
    std::vector<std::vector<std::pair<std::string, Value>>> children;
};

enum class ModelEventType
{
    PropertyChanged,
    AttributeChanged,
    ChildAdded,
    ChildRemoved,
    DescendantAdded,
    DescendantRemoving,
    AncestryChanged,
    Destroying,
};

struct ModelEvent
{
    ModelEventType type = ModelEventType::PropertyChanged;
    std::shared_ptr<Instance> instance;
    std::shared_ptr<Instance> related;
    std::string name;
};

class Instance : public std::enable_shared_from_this<Instance>
{
public:
    [[nodiscard]] std::uint64_t id() const noexcept;
    [[nodiscard]] const std::string& className() const noexcept;
    [[nodiscard]] const std::string& name() const noexcept;
    [[nodiscard]] bool destroyed() const noexcept;
    [[nodiscard]] bool archivable() const noexcept;
    [[nodiscard]] std::shared_ptr<Instance> parent() const;
    [[nodiscard]] const std::vector<std::shared_ptr<Instance>>& children() const noexcept;
    [[nodiscard]] const std::unordered_map<std::string, Value>& properties() const noexcept;
    [[nodiscard]] const std::unordered_map<std::string, Value>& attributes() const noexcept;

    void setName(std::string name);
    bool setParent(const std::shared_ptr<Instance>& parent, std::string& error);
    void setArchivable(bool value);
    void setProperty(std::string name, Value value);
    void refreshMass();
    // Drop an instance's own value for a property, so it reads as the class
    // default again. What Instance:ResetPropertyToDefault does.
    void clearProperty(std::string_view name);
    void setAttribute(std::string name, Value value);
    void removeAttribute(std::string_view name);

    [[nodiscard]] const Value* property(std::string_view name) const;
    [[nodiscard]] const Value* attribute(std::string_view name) const;
    [[nodiscard]] std::shared_ptr<Instance> findFirstChild(std::string_view name, bool recursive = false) const;
    [[nodiscard]] std::shared_ptr<Instance> findFirstChildOfClass(std::string_view className, bool recursive = false) const;
    [[nodiscard]] std::shared_ptr<Instance> findFirstAncestor(std::string_view name) const;
    [[nodiscard]] std::shared_ptr<Instance> findFirstAncestorOfClass(std::string_view className) const;
    [[nodiscard]] std::vector<std::shared_ptr<Instance>> descendants() const;
    [[nodiscard]] bool isDescendantOf(const std::shared_ptr<Instance>& other) const;
    [[nodiscard]] bool isAncestorOf(const std::shared_ptr<Instance>& other) const;
    [[nodiscard]] bool isA(std::string_view className) const;
    [[nodiscard]] std::string fullName() const;

    [[nodiscard]] std::shared_ptr<Instance> clone() const;
    void clearAllChildren();
    void destroy();

private:
    friend class DataModel;

    Instance(DataModel* owner, std::uint64_t id, std::string className);
    void initializeDefaults();
    void removeChildPointer(const Instance* child);

    DataModel* owner_ = nullptr;
    std::uint64_t id_ = 0;
    std::string className_;
    std::string name_;
    std::weak_ptr<Instance> parent_;
    std::vector<std::shared_ptr<Instance>> children_;
    std::unordered_map<std::string, Value> properties_;
    std::unordered_map<std::string, Value> attributes_;
    bool archivable_ = true;
    bool destroyed_ = false;
};

class DataModel
{
public:
    using EventSink = std::function<void(const ModelEvent&)>;

    DataModel();

    [[nodiscard]] std::shared_ptr<Instance> root() const;
    [[nodiscard]] std::shared_ptr<Instance> workspace() const;
    [[nodiscard]] std::shared_ptr<Instance> localPlayer() const;
    [[nodiscard]] std::shared_ptr<Instance> createInstance(std::string className);
    [[nodiscard]] std::shared_ptr<Instance> getService(std::string_view className);
    [[nodiscard]] std::shared_ptr<Instance> findService(std::string_view className) const;
    [[nodiscard]] std::shared_ptr<Instance> findPath(std::string_view path) const;
    [[nodiscard]] std::vector<std::shared_ptr<Instance>> allInstances() const;
    // Instances that exist but hang off nothing. `allInstances` walks down
    // from the root, so it can never see one; `getnilinstances` returned an
    // empty array for every script that asked.
    [[nodiscard]] std::vector<std::shared_ptr<Instance>> nilInstances() const;

    void setEventSink(EventSink sink);
    void emit(ModelEvent event) const;
    // The id the next instance made will have (ids only grow): one made after
    // this was read has at least this id. The symbolic engine's instance
    // tracing tells a call that made an instance by it.
    [[nodiscard]] std::uint64_t nextInstanceId() const noexcept { return nextId_; }
    void attachRoots(const std::vector<std::shared_ptr<Instance>>& roots, const std::shared_ptr<Instance>& parent);

    [[nodiscard]] static bool classIsA(std::string_view className, std::string_view target);
    // A class the model's hierarchy names (Instance included): one a host
    // cannot make again (xdebug.add_class).
    [[nodiscard]] static bool isKnownClass(std::string_view className);
    [[nodiscard]] static bool isRenderablePart(std::string_view className);
    [[nodiscard]] static bool isGuiObject(std::string_view className);
    [[nodiscard]] static bool isGuiBase2d(std::string_view className);
    [[nodiscard]] static bool isGuiButton(std::string_view className);
    [[nodiscard]] static bool isLayerCollector(std::string_view className);
    [[nodiscard]] static bool isServiceClass(std::string_view className);

private:
    void createDefaultServices();

    std::uint64_t nextId_ = 1;
    std::shared_ptr<Instance> root_;
    // Weak so tracking never keeps an instance alive; pruned on read.
    mutable std::vector<std::weak_ptr<Instance>> created_;
    std::weak_ptr<Instance> workspace_;
    std::weak_ptr<Instance> localPlayer_;
    std::unordered_map<std::string, std::weak_ptr<Instance>> services_;
    EventSink eventSink_;
};

[[nodiscard]] std::string valueToString(const Value& value);
[[nodiscard]] double valueToNumber(const Value& value, double fallback = 0.0);
[[nodiscard]] bool valueToBoolean(const Value& value, bool fallback = false);
[[nodiscard]] Vector2 valueToVector2(const Value& value, Vector2 fallback = {});
[[nodiscard]] Vector3 valueToVector3(const Value& value, Vector3 fallback = {});
[[nodiscard]] Color3 valueToColor3(const Value& value, Color3 fallback = {});
[[nodiscard]] UDim2 valueToUDim2(const Value& value, UDim2 fallback = {});
[[nodiscard]] CFrame valueToCFrame(const Value& value, CFrame fallback = {});

[[nodiscard]] CFrame cframeFromEuler(double xRadians, double yRadians, double zRadians, Vector3 position = {});
// Roblox's rotation for Euler angles applied in `order` ("XYZ", "XZY", "YXZ",
// "YZX", "ZXY", "ZYX"): the float32 product of the axis rotations, left to right.
[[nodiscard]] std::array<double, 9> rotationFromEuler(std::string_view order, double xRadians,
                                                      double yRadians, double zRadians);
[[nodiscard]] CFrame multiply(const CFrame& left, const CFrame& right);
[[nodiscard]] Vector3 transformPoint(const CFrame& frame, const Vector3& point);
// Whether Roblox knows this class name AT ALL -- creatable, service, or an
// abstract one like Instance/BasePart/GuiObject that only ever appears as a
// base. GetService needs the distinction: a client answers nil for a known
// class that is not a service and only RAISES for a name it does not know.
[[nodiscard]] bool isKnownClassName(std::string_view name);

} // namespace roblox
