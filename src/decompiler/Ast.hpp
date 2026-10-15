// The decompiler's syntax tree: a C++ port of Medal's `ast` crate.
//
// Rust enums are std::variant subclasses, `Box<T>` is a deep-copying owning
// pointer, `RcLocal` is a shared local identified by its creation number, and
// the blocks of control statements (`Arc<Mutex<Block>>` in Rust) are shared:
// copying an `If` shares its blocks, exactly as cloning one does in Medal.
// The traits Medal dispatches with enum_dispatch -- LocalRw, Traverse,
// SideEffects, Reduce -- are free functions over these types.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

namespace medal
{

// A byte string (Rust `Vec<u8>`): Lua strings are not UTF-8.
using Bytes = std::string;

template<class... Ts>
struct Overloaded : Ts...
{
    using Ts::operator()...;
};
template<class... Ts>
Overloaded(Ts...) -> Overloaded<Ts...>;

// Rust's Box<T>: owning, deep-copying, never null once constructed.
template<class T>
class Box
{
public:
    Box() = default;
    Box(T value)
        : ptr_(std::make_unique<T>(std::move(value)))
    {
    }
    Box(const Box& other)
        : ptr_(other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr)
    {
    }
    Box(Box&&) noexcept = default;
    Box& operator=(const Box& other)
    {
        if (this != &other)
            ptr_ = other.ptr_ ? std::make_unique<T>(*other.ptr_) : nullptr;
        return *this;
    }
    Box& operator=(Box&&) noexcept = default;
    ~Box() = default;

    T& operator*() { return *ptr_; }
    const T& operator*() const { return *ptr_; }
    T* operator->() { return ptr_.get(); }
    const T* operator->() const { return ptr_.get(); }
    T* get() { return ptr_.get(); }
    const T* get() const { return ptr_.get(); }
    explicit operator bool() const { return static_cast<bool>(ptr_); }

private:
    std::unique_ptr<T> ptr_;
};

// --------------------------------------------------------------- locals

enum class IdentifierContext
{
    Local,
    Parameter,
    GlobalExpression,
    FunctionName,
    MethodName,
    MemberName,
    TableField,
    TypeDeclaration,
};

bool isValidIdentifierIn(std::string_view name, IdentifierContext context);
inline bool isValidIdentifier(std::string_view name)
{
    return isValidIdentifierIn(name, IdentifierContext::Local);
}

struct LocalCell
{
    std::optional<std::string> name;
    std::uint64_t id = 0;
};

// A local's identity is its creation number, shared by every copy. Unlike
// Medal's `RcLocal::default()`, a default-constructed RcLocal is EMPTY; a new
// local is RcLocal::fresh().
class RcLocal
{
public:
    RcLocal() = default;
    static RcLocal fresh(std::optional<std::string> name = std::nullopt);

    bool valid() const { return static_cast<bool>(cell_); }
    std::uint64_t id() const { return cell_ ? cell_->id : ~std::uint64_t(0); }
    // The name is shared by every copy of the local (Medal locks the cell).
    std::optional<std::string>& name() const { return cell_->name; }
    std::string display() const;

    friend bool operator==(const RcLocal& a, const RcLocal& b) { return a.id() == b.id(); }
    friend bool operator!=(const RcLocal& a, const RcLocal& b) { return a.id() != b.id(); }
    friend bool operator<(const RcLocal& a, const RcLocal& b) { return a.id() < b.id(); }
    friend bool operator>(const RcLocal& a, const RcLocal& b) { return a.id() > b.id(); }
    friend bool operator<=(const RcLocal& a, const RcLocal& b) { return a.id() <= b.id(); }
    friend bool operator>=(const RcLocal& a, const RcLocal& b) { return a.id() >= b.id(); }

private:
    std::shared_ptr<LocalCell> cell_;
};

struct RcLocalHash
{
    std::size_t operator()(const RcLocal& local) const noexcept { return std::hash<std::uint64_t>()(local.id()); }
};

// --------------------------------------------------------------- leaves

enum class GlobalOrigin
{
    Dynamic,
    CompilerImport,
    // printed as it is: text the listing was handed (symbolic.vip's
    // condition), not a name
    Verbatim,
};

struct Global
{
    Bytes name;
    GlobalOrigin origin = GlobalOrigin::Dynamic;

    Global() = default;
    explicit Global(Bytes n, GlobalOrigin o = GlobalOrigin::Dynamic)
        : name(std::move(n))
        , origin(o)
    {
    }
    static Global compilerImport(Bytes n) { return Global(std::move(n), GlobalOrigin::CompilerImport); }
    friend bool operator==(const Global& a, const Global& b) { return a.name == b.name && a.origin == b.origin; }
};

struct Literal
{
    enum class Kind
    {
        Nil,
        Boolean,
        Number,
        Integer,
        String,
        Vector,
        VectorD,
    };
    Kind kind = Kind::Nil;
    bool boolean = false;
    double number = 0;
    std::int64_t integer = 0;
    Bytes string;
    float vector[3] = {0, 0, 0};
    double vectorD[3] = {0, 0, 0};

    static Literal nil() { return {}; }
    static Literal fromBool(bool v)
    {
        Literal l;
        l.kind = Kind::Boolean;
        l.boolean = v;
        return l;
    }
    static Literal fromNumber(double v)
    {
        Literal l;
        l.kind = Kind::Number;
        l.number = v;
        return l;
    }
    static Literal fromInteger(std::int64_t v)
    {
        Literal l;
        l.kind = Kind::Integer;
        l.integer = v;
        return l;
    }
    static Literal fromString(Bytes v)
    {
        Literal l;
        l.kind = Kind::String;
        l.string = std::move(v);
        return l;
    }
    static Literal fromVector(float x, float y, float z)
    {
        Literal l;
        l.kind = Kind::Vector;
        l.vector[0] = x;
        l.vector[1] = y;
        l.vector[2] = z;
        return l;
    }
    static Literal fromVectorD(double x, double y, double z)
    {
        Literal l;
        l.kind = Kind::VectorD;
        l.vectorD[0] = x;
        l.vectorD[1] = y;
        l.vectorD[2] = z;
        return l;
    }
    bool isNil() const { return kind == Kind::Nil; }
    bool isBoolean() const { return kind == Kind::Boolean; }
    bool isNumber() const { return kind == Kind::Number; }
    bool isInteger() const { return kind == Kind::Integer; }
    bool isString() const { return kind == Kind::String; }
};
bool operator==(const Literal& a, const Literal& b);
inline bool operator!=(const Literal& a, const Literal& b) { return !(a == b); }

struct VarArg
{
    friend bool operator==(const VarArg&, const VarArg&) { return true; }
};

// --------------------------------------------------------------- expressions

struct RValue;
struct LValue;
struct Statement;
struct Block;
struct Function;

struct Index
{
    Box<RValue> left;
    Box<RValue> right;
    Index() = default;
    Index(RValue l, RValue r);
};

struct Call
{
    Box<RValue> value;
    std::vector<RValue> arguments;
    Call() = default;
    Call(RValue v, std::vector<RValue> args);
};

struct MethodCall
{
    Box<RValue> value;
    std::string method;
    std::vector<RValue> arguments;
    MethodCall() = default;
    MethodCall(RValue v, std::string m, std::vector<RValue> args);
};

struct TableField;
struct Table
{
    std::vector<TableField> fields;
};

enum class UnaryOperation
{
    Not,
    Negate,
    Length,
};

struct Unary
{
    Box<RValue> value;
    UnaryOperation operation = UnaryOperation::Not;
    Unary() = default;
    Unary(RValue v, UnaryOperation op);
    int precedence() const { return 7; }
    bool group() const;
};

enum class BinaryOperation
{
    Add,
    Sub,
    Mul,
    Div,
    Mod,
    Pow,
    Concat,
    Equal,
    NotEqual,
    LessThanOrEqual,
    GreaterThanOrEqual,
    LessThan,
    GreaterThan,
    And,
    Or,
    IDiv,
};
bool isComparator(BinaryOperation op);
const char* binaryOperationText(BinaryOperation op);

struct Binary
{
    Box<RValue> left;
    Box<RValue> right;
    BinaryOperation operation = BinaryOperation::Add;
    Binary() = default;
    Binary(RValue l, RValue r, BinaryOperation op);
    int precedence() const;
    bool rightAssociative() const { return operation == BinaryOperation::Pow || operation == BinaryOperation::Concat; }
    bool rightChildReassociates() const { return operation == BinaryOperation::And || operation == BinaryOperation::Or; }
    bool leftGroup() const;
    bool rightGroup() const;
};

struct Conditional
{
    Box<RValue> condition;
    Box<RValue> thenValue;
    Box<RValue> elseValue;
    Conditional() = default;
    Conditional(RValue c, RValue t, RValue e);
};

struct Upvalue
{
    enum class Kind
    {
        Copy,
        Ref,
    };
    Kind kind = Kind::Copy;
    RcLocal local;
    friend bool operator==(const Upvalue& a, const Upvalue& b) { return a.kind == b.kind && a.local == b.local; }
};

using FunctionPtr = std::shared_ptr<Function>;

struct Closure
{
    // shared, compared by address (Medal: ByAddress<Arc<Mutex<Function>>>)
    FunctionPtr function;
    std::vector<Upvalue> upvalues;
};

struct Select : std::variant<VarArg, Call, MethodCall>
{
    using variant::variant;
};

struct RValue : std::variant<RcLocal, Global, Call, MethodCall, VarArg, Table, Literal, Index, Unary, Binary, Conditional, Closure, Select>
{
    using variant::variant;

    template<class T>
    T* as()
    {
        return std::get_if<T>(this);
    }
    template<class T>
    const T* as() const
    {
        return std::get_if<T>(this);
    }
    template<class T>
    bool is() const
    {
        return std::holds_alternative<T>(*this);
    }
    int precedence() const;
    std::optional<LValue> intoLvalue() const;
    bool isOpenMultiValue() const { return is<Call>() || is<MethodCall>() || is<VarArg>(); }
};

struct TableField
{
    std::optional<RValue> key;
    RValue value;
};

struct LValue : std::variant<RcLocal, Global, Index>
{
    using variant::variant;
    template<class T>
    T* as()
    {
        return std::get_if<T>(this);
    }
    template<class T>
    const T* as() const
    {
        return std::get_if<T>(this);
    }
    template<class T>
    bool is() const
    {
        return std::holds_alternative<T>(*this);
    }
};

// --------------------------------------------------------------- statements

struct Empty
{
};

struct Comment
{
    std::string text;
};

struct Assign
{
    std::vector<LValue> left;
    std::vector<RValue> right;
    bool prefix = false;
    bool parallel = false;
    Assign() = default;
    Assign(std::vector<LValue> l, std::vector<RValue> r)
        : left(std::move(l))
        , right(std::move(r))
    {
    }
};

struct ClassMethod;
struct Class
{
    RcLocal target;
    std::string sourceName;
    std::vector<std::string> properties;
    std::vector<ClassMethod> methods;
};

using BlockPtr = std::shared_ptr<Block>;
BlockPtr makeBlock();
BlockPtr makeBlock(Block block);

struct If
{
    RValue condition;
    BlockPtr thenBlock;
    BlockPtr elseBlock;
};
If makeIf(RValue condition, Block thenBlock, Block elseBlock);

struct Do
{
    BlockPtr block;
};

struct Label
{
    std::string name;
    friend bool operator==(const Label& a, const Label& b) { return a.name == b.name; }
    friend bool operator<(const Label& a, const Label& b) { return a.name < b.name; }
};

struct Goto
{
    Label label;
};

struct While
{
    RValue condition;
    BlockPtr block;
};

struct Repeat
{
    RValue condition;
    BlockPtr block;
};

struct NumForInit
{
    std::pair<LValue, RValue> counter;
    std::pair<LValue, RValue> limit;
    std::pair<LValue, RValue> step;
    static NumForInit make(const RcLocal& counter, const RcLocal& limit, const RcLocal& step);
};

struct NumForNext
{
    std::pair<LValue, RValue> counter;
    RValue limit;
    RValue step;
    static NumForNext make(const RcLocal& counter, RValue limit, RValue step);
};

struct NumericFor
{
    RValue initial;
    RValue limit;
    RValue step;
    RcLocal counter;
    BlockPtr block;
};

struct GenericForInit
{
    Assign assign;
    static GenericForInit make(const RcLocal& generator, const RcLocal& state, const RcLocal& initialControl);
};

struct GenericForNext
{
    std::vector<LValue> resLocals;
    RValue generator;
    RValue state;
    std::pair<LValue, RValue> internalControl;
    static GenericForNext make(std::vector<RcLocal> resLocals, RValue generator, const RcLocal& state, const RcLocal& internalControl);
};

struct GenericFor
{
    std::vector<RcLocal> resLocals;
    std::vector<RValue> right;
    BlockPtr block;
};

struct Return
{
    std::vector<RValue> values;
};

struct Continue
{
};

struct Break
{
};

struct Close
{
    std::vector<RcLocal> locals;
};

struct SetList
{
    RcLocal objectLocal;
    std::size_t index = 0;
    std::vector<RValue> values;
    std::optional<RValue> tail;
};

struct Statement : std::variant<Empty, Call, MethodCall, Assign, Class, If, Do, Goto, Label, While, Repeat, NumForInit, NumForNext, NumericFor,
                       GenericForInit, GenericForNext, GenericFor, Return, Continue, Break, Close, SetList, Comment>
{
    using variant::variant;
    template<class T>
    T* as()
    {
        return std::get_if<T>(this);
    }
    template<class T>
    const T* as() const
    {
        return std::get_if<T>(this);
    }
    template<class T>
    bool is() const
    {
        return std::holds_alternative<T>(*this);
    }
};

struct ClassMethod
{
    std::string name;
    RValue value;
};

struct Block : std::vector<Statement>
{
    using vector::vector;
    Block() = default;
    explicit Block(std::vector<Statement> statements)
        : vector(std::move(statements))
    {
    }
};

struct Function
{
    std::optional<std::string> name;
    std::vector<RcLocal> parameters;
    std::vector<RcLocal> implicitParameters;
    bool isVariadic = false;
    bool isMethod = false;
    Block body;
};

// --------------------------------------------------------------- equality

bool operator==(const RValue& a, const RValue& b);
inline bool operator!=(const RValue& a, const RValue& b) { return !(a == b); }
bool operator==(const LValue& a, const LValue& b);
inline bool operator!=(const LValue& a, const LValue& b) { return !(a == b); }
bool operator==(const Statement& a, const Statement& b);
inline bool operator!=(const Statement& a, const Statement& b) { return !(a == b); }
bool operator==(const Block& a, const Block& b);
bool operator==(const Index& a, const Index& b);
bool operator==(const Call& a, const Call& b);
bool operator==(const MethodCall& a, const MethodCall& b);
bool operator==(const Table& a, const Table& b);
bool operator==(const Unary& a, const Unary& b);
bool operator==(const Binary& a, const Binary& b);
bool operator==(const Conditional& a, const Conditional& b);
bool operator==(const Closure& a, const Closure& b);
bool operator==(const Select& a, const Select& b);
bool operator==(const Assign& a, const Assign& b);
bool operator==(const Return& a, const Return& b);

// --------------------------------------------------------------- LocalRw

using LocalRefs = std::vector<const RcLocal*>;
using LocalRefsMut = std::vector<RcLocal*>;
using RValueRefs = std::vector<const RValue*>;
using RValueRefsMut = std::vector<RValue*>;
using LValueRefsMut = std::vector<LValue*>;

// The locals a node reads and writes, in Medal's order. The *Mut forms point
// into the node, so a caller can rename in place.
LocalRefs valuesRead(const RValue& value);
LocalRefsMut valuesReadMut(RValue& value);
LocalRefs valuesRead(const LValue& value);
LocalRefsMut valuesReadMut(LValue& value);
LocalRefs valuesWritten(const LValue& value);
LocalRefsMut valuesWrittenMut(LValue& value);
LocalRefs valuesRead(const Statement& statement);
LocalRefsMut valuesReadMut(Statement& statement);
LocalRefs valuesWritten(const Statement& statement);
LocalRefsMut valuesWrittenMut(Statement& statement);
LocalRefs values(const Statement& statement);
LocalRefs values(const RValue& value);
LocalRefs valuesRead(const Call& call);
LocalRefs valuesRead(const Assign& assign);
LocalRefs valuesWritten(const Assign& assign);
LocalRefsMut valuesReadMut(Assign& assign);
LocalRefsMut valuesWrittenMut(Assign& assign);

void replaceValuesRead(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal);
void replaceValuesWritten(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal);
void replaceValues(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal);
void replaceValuesRead(RValue& value, const RcLocal& oldLocal, const RcLocal& newLocal);

// --------------------------------------------------------------- SideEffects

bool hasSideEffects(const RValue& value);
bool hasSideEffects(const LValue& value);
bool hasSideEffects(const Statement& statement);
bool hasSideEffects(const Table& table);

// --------------------------------------------------------------- Traverse

RValueRefs rvalues(const RValue& value);
RValueRefsMut rvaluesMut(RValue& value);
RValueRefs rvalues(const LValue& value);
RValueRefsMut rvaluesMut(LValue& value);
RValueRefs rvalues(const Statement& statement);
RValueRefsMut rvaluesMut(Statement& statement);
LValueRefsMut lvaluesMut(Statement& statement);
inline LValueRefsMut lvaluesMut(RValue&) { return {}; }
inline LValueRefsMut lvaluesMut(LValue&) { return {}; }

// Pre-order: the callback sees a value, then the traversal descends into what
// the callback left there.
template<class Node, class F>
void traverseRvalues(Node& node, F&& callback)
{
    for (LValue* lvalue : lvaluesMut(node))
        traverseRvalues(*lvalue, callback);
    for (RValue* rvalue : rvaluesMut(node))
    {
        callback(*rvalue);
        traverseRvalues(*rvalue, callback);
    }
}

// Post-order with early exit: the first non-empty result ends the walk.
template<class R, class Node, class F>
std::optional<R> postTraverseRvalues(Node& node, F&& callback)
{
    for (LValue* lvalue : lvaluesMut(node))
        if (auto result = postTraverseRvalues<R>(*lvalue, callback))
            return result;
    for (RValue* rvalue : rvaluesMut(node))
    {
        if (auto result = postTraverseRvalues<R>(*rvalue, callback))
            return result;
        if (auto result = callback(*rvalue))
            return result;
    }
    return std::nullopt;
}

// Post-order over lvalues and rvalues alike: callback(lvalue, nullptr) or
// callback(nullptr, rvalue).
template<class R, class Node, class F>
std::optional<R> postTraverseValues(Node& node, F&& callback)
{
    for (LValue* lvalue : lvaluesMut(node))
    {
        if (auto result = postTraverseValues<R>(*lvalue, callback))
            return result;
        if (auto result = callback(lvalue, static_cast<RValue*>(nullptr)))
            return result;
    }
    for (RValue* rvalue : rvaluesMut(node))
    {
        if (auto result = postTraverseValues<R>(*rvalue, callback))
            return result;
        if (auto result = callback(static_cast<LValue*>(nullptr), rvalue))
            return result;
    }
    return std::nullopt;
}

enum class PreOrPost
{
    Pre,
    Post,
};

template<class R, class Node, class F>
std::optional<R> traverseValues(Node& node, F&& callback)
{
    for (LValue* lvalue : lvaluesMut(node))
    {
        if (auto result = callback(PreOrPost::Pre, lvalue, static_cast<RValue*>(nullptr)))
            return result;
        if (auto result = traverseValues<R>(*lvalue, callback))
            return result;
        if (auto result = callback(PreOrPost::Post, lvalue, static_cast<RValue*>(nullptr)))
            return result;
    }
    for (RValue* rvalue : rvaluesMut(node))
    {
        if (auto result = callback(PreOrPost::Pre, static_cast<LValue*>(nullptr), rvalue))
            return result;
        if (auto result = traverseValues<R>(*rvalue, callback))
            return result;
        if (auto result = callback(PreOrPost::Post, static_cast<LValue*>(nullptr), rvalue))
            return result;
    }
    return std::nullopt;
}

// --------------------------------------------------------------- Reduce

RValue reduce(RValue value);
RValue reduceCondition(RValue value);

// --------------------------------------------------------------- results

struct ResultDemand
{
    bool open = false;
    std::size_t exact = 0;
    static ResultDemand Exact(std::size_t n) { return {false, n}; }
    static ResultDemand Open() { return {true, 0}; }
    bool hasValues() const { return open || exact != 0; }
    friend bool operator==(const ResultDemand& a, const ResultDemand& b) { return a.open == b.open && (a.open || a.exact == b.exact); }
};
RValue selectIntoRvalue(Select select, ResultDemand demand);

// --------------------------------------------------------------- tables

Table tableWithoutShadowedLiteralFields(const Table& table);

// --------------------------------------------------------------- display

enum class OutputDialect
{
    Lua51,
    Luau,
};

struct IndentationMode
{
    bool tab = true;
    std::uint8_t spaces = 0;
};

std::string escapeString(const Bytes& bytes);
std::string formatNumber(double value);
std::string toString(const RValue& value);
std::string toString(const LValue& value);
std::string toString(const Statement& statement);
std::string toString(const Block& block);
std::string toString(const Literal& literal);
std::string toString(const Global& global);
std::string formatArgList(const std::vector<RValue>& list);
std::string formatBlock(const Block& block, IndentationMode mode = {}, OutputDialect dialect = OutputDialect::Luau);

// --------------------------------------------------------------- helpers

template<class T>
RValue rv(T value)
{
    return RValue(std::move(value));
}

} // namespace medal
