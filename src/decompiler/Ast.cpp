// Medal's `ast` crate: node behaviour (identity, equality, LocalRw,
// SideEffects, Traverse, Reduce). Display lives in AstFormat.cpp.
#include "Ast.hpp"

#include <atomic>
#include <cmath>
#include <limits>

namespace medal
{

// --------------------------------------------------------------- identifiers

bool isValidIdentifierIn(std::string_view name, IdentifierContext context)
{
    (void)context; // every supported Luau context shares one keyword set
    if (name.empty())
        return false;
    for (std::size_t i = 0; i < name.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char>(name[i]);
        const bool digit = c >= '0' && c <= '9';
        const bool alpha = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z');
        if (!((i != 0 && digit) || alpha || c == '_'))
            return false;
    }
    static const char* const kHardKeywords[] = {"and", "break", "do", "else", "elseif", "end", "false", "for", "function", "if", "in",
        "local", "nil", "not", "or", "repeat", "return", "then", "true", "until", "while"};
    for (const char* keyword : kHardKeywords)
        if (name == keyword)
            return false;
    return true;
}

// --------------------------------------------------------------- locals

namespace
{
std::atomic<std::uint64_t> gNextLocalId{0};
}

RcLocal RcLocal::fresh(std::optional<std::string> name)
{
    RcLocal local;
    local.cell_ = std::make_shared<LocalCell>();
    local.cell_->name = std::move(name);
    local.cell_->id = gNextLocalId.fetch_add(1, std::memory_order_relaxed);
    return local;
}

std::string RcLocal::display() const
{
    if (!cell_)
        return "UNNAMED_LOCAL";
    if (cell_->name)
        return *cell_->name;
    return "UNNAMED_" + std::to_string(cell_->id);
}

// --------------------------------------------------------------- constructors

Index::Index(RValue l, RValue r)
    : left(std::move(l))
    , right(std::move(r))
{
}

Call::Call(RValue v, std::vector<RValue> args)
    : value(std::move(v))
    , arguments(std::move(args))
{
}

MethodCall::MethodCall(RValue v, std::string m, std::vector<RValue> args)
    : value(std::move(v))
    , method(std::move(m))
    , arguments(std::move(args))
{
}

Unary::Unary(RValue v, UnaryOperation op)
    : value(std::move(v))
    , operation(op)
{
}

Binary::Binary(RValue l, RValue r, BinaryOperation op)
    : left(std::move(l))
    , right(std::move(r))
    , operation(op)
{
}

Conditional::Conditional(RValue c, RValue t, RValue e)
    : condition(std::move(c))
    , thenValue(std::move(t))
    , elseValue(std::move(e))
{
}

BlockPtr makeBlock()
{
    return std::make_shared<Block>();
}

BlockPtr makeBlock(Block block)
{
    return std::make_shared<Block>(std::move(block));
}

If makeIf(RValue condition, Block thenBlock, Block elseBlock)
{
    If result;
    result.condition = std::move(condition);
    result.thenBlock = makeBlock(std::move(thenBlock));
    result.elseBlock = makeBlock(std::move(elseBlock));
    return result;
}

NumForInit NumForInit::make(const RcLocal& counter, const RcLocal& limit, const RcLocal& step)
{
    NumForInit init{{LValue(counter), RValue(counter)}, {LValue(limit), RValue(limit)}, {LValue(step), RValue(step)}};
    return init;
}

NumForNext NumForNext::make(const RcLocal& counter, RValue limit, RValue step)
{
    NumForNext next{{LValue(counter), RValue(counter)}, std::move(limit), std::move(step)};
    return next;
}

GenericForInit GenericForInit::make(const RcLocal& generator, const RcLocal& state, const RcLocal& initialControl)
{
    GenericForInit init;
    init.assign = Assign({LValue(generator), LValue(state), LValue(initialControl)}, {RValue(generator), RValue(state), RValue(initialControl)});
    return init;
}

GenericForNext GenericForNext::make(std::vector<RcLocal> resLocals, RValue generator, const RcLocal& state, const RcLocal& internalControl)
{
    GenericForNext next;
    for (RcLocal& local : resLocals)
        next.resLocals.emplace_back(std::move(local));
    next.generator = std::move(generator);
    next.state = RValue(state);
    next.internalControl = {LValue(internalControl), RValue(internalControl)};
    return next;
}

// --------------------------------------------------------------- precedence

bool isComparator(BinaryOperation op)
{
    switch (op)
    {
    case BinaryOperation::Equal:
    case BinaryOperation::NotEqual:
    case BinaryOperation::LessThanOrEqual:
    case BinaryOperation::GreaterThanOrEqual:
    case BinaryOperation::LessThan:
    case BinaryOperation::GreaterThan:
        return true;
    default:
        return false;
    }
}

const char* binaryOperationText(BinaryOperation op)
{
    switch (op)
    {
    case BinaryOperation::Add: return "+";
    case BinaryOperation::Sub: return "-";
    case BinaryOperation::Mul: return "*";
    case BinaryOperation::Div: return "/";
    case BinaryOperation::Mod: return "%";
    case BinaryOperation::Pow: return "^";
    case BinaryOperation::Concat: return "..";
    case BinaryOperation::Equal: return "==";
    case BinaryOperation::NotEqual: return "~=";
    case BinaryOperation::LessThanOrEqual: return "<=";
    case BinaryOperation::GreaterThanOrEqual: return ">=";
    case BinaryOperation::LessThan: return "<";
    case BinaryOperation::GreaterThan: return ">";
    case BinaryOperation::And: return "and";
    case BinaryOperation::Or: return "or";
    case BinaryOperation::IDiv: return "//";
    }
    return "?";
}

int Binary::precedence() const
{
    switch (operation)
    {
    case BinaryOperation::Pow: return 8;
    case BinaryOperation::Mul:
    case BinaryOperation::Div:
    case BinaryOperation::Mod:
    case BinaryOperation::IDiv: return 6;
    case BinaryOperation::Add:
    case BinaryOperation::Sub: return 5;
    case BinaryOperation::Concat: return 4;
    case BinaryOperation::LessThan:
    case BinaryOperation::GreaterThan:
    case BinaryOperation::LessThanOrEqual:
    case BinaryOperation::GreaterThanOrEqual:
    case BinaryOperation::Equal:
    case BinaryOperation::NotEqual: return 3;
    case BinaryOperation::And: return 2;
    case BinaryOperation::Or: return 1;
    }
    return 0;
}

bool Binary::leftGroup() const
{
    return precedence() > left->precedence() || (precedence() == left->precedence() && rightAssociative());
}

bool Binary::rightGroup() const
{
    if (precedence() > right->precedence())
        return true;
    return precedence() == right->precedence() && !rightAssociative() && !rightChildReassociates();
}

bool Unary::group() const
{
    if (precedence() > value->precedence())
        return true;
    if (operation != UnaryOperation::Negate)
        return false;
    if (const Unary* inner = value->as<Unary>(); inner && inner->operation == UnaryOperation::Negate)
        return true;
    if (const Literal* literal = value->as<Literal>(); literal && literal->kind == Literal::Kind::Number && std::isfinite(literal->number)
                                                      && std::signbit(literal->number))
        return true;
    return false;
}

int RValue::precedence() const
{
    if (const Binary* binary = as<Binary>())
        return binary->precedence();
    if (const Unary* unary = as<Unary>())
        return unary->precedence();
    if (is<Conditional>())
        return 0;
    if (const Literal* literal = as<Literal>())
    {
        if (literal->kind == Literal::Kind::Number && std::isfinite(literal->number) && std::signbit(literal->number))
            return 7;
        if (literal->kind == Literal::Kind::Integer && literal->integer < 0)
            return 7;
    }
    return 9;
}

std::optional<LValue> RValue::intoLvalue() const
{
    if (const RcLocal* local = as<RcLocal>())
        return LValue(*local);
    if (const Global* global = as<Global>())
        return LValue(*global);
    if (const Index* index = as<Index>())
        return LValue(*index);
    return std::nullopt;
}

// --------------------------------------------------------------- equality

bool operator==(const Literal& a, const Literal& b)
{
    if (a.kind != b.kind)
        return false;
    switch (a.kind)
    {
    case Literal::Kind::Nil: return true;
    case Literal::Kind::Boolean: return a.boolean == b.boolean;
    case Literal::Kind::Number: return a.number == b.number;
    case Literal::Kind::Integer: return a.integer == b.integer;
    case Literal::Kind::String: return a.string == b.string;
    case Literal::Kind::Vector: return a.vector[0] == b.vector[0] && a.vector[1] == b.vector[1] && a.vector[2] == b.vector[2];
    case Literal::Kind::VectorD: return a.vectorD[0] == b.vectorD[0] && a.vectorD[1] == b.vectorD[1] && a.vectorD[2] == b.vectorD[2];
    }
    return false;
}

bool operator==(const Index& a, const Index& b)
{
    return *a.left == *b.left && *a.right == *b.right;
}

bool operator==(const Call& a, const Call& b)
{
    return *a.value == *b.value && a.arguments == b.arguments;
}

bool operator==(const MethodCall& a, const MethodCall& b)
{
    return *a.value == *b.value && a.method == b.method && a.arguments == b.arguments;
}

bool operator==(const Table& a, const Table& b)
{
    if (a.fields.size() != b.fields.size())
        return false;
    for (std::size_t i = 0; i < a.fields.size(); ++i)
    {
        const TableField& x = a.fields[i];
        const TableField& y = b.fields[i];
        if (x.key.has_value() != y.key.has_value())
            return false;
        if (x.key && !(*x.key == *y.key))
            return false;
        if (!(x.value == y.value))
            return false;
    }
    return true;
}

bool operator==(const Unary& a, const Unary& b)
{
    return a.operation == b.operation && *a.value == *b.value;
}

bool operator==(const Binary& a, const Binary& b)
{
    return a.operation == b.operation && *a.left == *b.left && *a.right == *b.right;
}

bool operator==(const Conditional& a, const Conditional& b)
{
    return *a.condition == *b.condition && *a.thenValue == *b.thenValue && *a.elseValue == *b.elseValue;
}

bool operator==(const Closure& a, const Closure& b)
{
    return a.function == b.function && a.upvalues == b.upvalues;
}

bool operator==(const Select& a, const Select& b)
{
    if (a.index() != b.index())
        return false;
    return std::visit(
        [&](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            return x == std::get<T>(b);
        },
        static_cast<const Select::variant&>(a));
}

bool operator==(const RValue& a, const RValue& b)
{
    if (a.index() != b.index())
        return false;
    return std::visit(
        [&](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            return x == std::get<T>(b);
        },
        static_cast<const RValue::variant&>(a));
}

bool operator==(const LValue& a, const LValue& b)
{
    if (a.index() != b.index())
        return false;
    return std::visit(
        [&](const auto& x) {
            using T = std::decay_t<decltype(x)>;
            return x == std::get<T>(b);
        },
        static_cast<const LValue::variant&>(a));
}

bool operator==(const Assign& a, const Assign& b)
{
    return a.left == b.left && a.right == b.right && a.prefix == b.prefix && a.parallel == b.parallel;
}

bool operator==(const Return& a, const Return& b)
{
    return a.values == b.values;
}

namespace
{
bool statementEqual(const Statement& a, const Statement& b)
{
    if (a.index() != b.index())
        return false;
    return std::visit(
        Overloaded{
            [&](const Empty&) { return true; },
            [&](const Call& x) { return x == std::get<Call>(b); },
            [&](const MethodCall& x) { return x == std::get<MethodCall>(b); },
            [&](const Assign& x) { return x == std::get<Assign>(b); },
            [&](const Class& x) {
                const Class& y = std::get<Class>(b);
                if (!(x.target == y.target) || x.sourceName != y.sourceName || x.properties != y.properties || x.methods.size() != y.methods.size())
                    return false;
                for (std::size_t i = 0; i < x.methods.size(); ++i)
                    if (x.methods[i].name != y.methods[i].name || !(x.methods[i].value == y.methods[i].value))
                        return false;
                return true;
            },
            // Medal compares blocks of control statements as never equal.
            [&](const If&) { return false; },
            [&](const Do&) { return false; },
            [&](const Goto& x) { return x.label == std::get<Goto>(b).label; },
            [&](const Label& x) { return x == std::get<Label>(b); },
            [&](const While&) { return false; },
            [&](const Repeat&) { return false; },
            [&](const NumForInit& x) {
                const NumForInit& y = std::get<NumForInit>(b);
                return x.counter == y.counter && x.limit == y.limit && x.step == y.step;
            },
            [&](const NumForNext& x) {
                const NumForNext& y = std::get<NumForNext>(b);
                return x.counter == y.counter && x.limit == y.limit && x.step == y.step;
            },
            [&](const NumericFor&) { return false; },
            [&](const GenericForInit& x) { return x.assign == std::get<GenericForInit>(b).assign; },
            [&](const GenericForNext& x) {
                const GenericForNext& y = std::get<GenericForNext>(b);
                return x.resLocals == y.resLocals && x.generator == y.generator && x.state == y.state && x.internalControl == y.internalControl;
            },
            [&](const GenericFor&) { return false; },
            [&](const Return& x) { return x == std::get<Return>(b); },
            [&](const Continue&) { return true; },
            [&](const Break&) { return true; },
            [&](const Close& x) { return x.locals == std::get<Close>(b).locals; },
            [&](const SetList& x) {
                const SetList& y = std::get<SetList>(b);
                return x.objectLocal == y.objectLocal && x.index == y.index && x.values == y.values && x.tail == y.tail;
            },
            [&](const Comment& x) { return x.text == std::get<Comment>(b).text; },
        },
        static_cast<const Statement::variant&>(a));
}
} // namespace

bool operator==(const Statement& a, const Statement& b)
{
    return statementEqual(a, b);
}

bool operator==(const Block& a, const Block& b)
{
    if (a.size() != b.size())
        return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (!(a[i] == b[i]))
            return false;
    return true;
}

// --------------------------------------------------------------- LocalRw

namespace
{
template<class Out>
void appendAll(Out& out, Out&& more)
{
    out.insert(out.end(), more.begin(), more.end());
}

void readInto(const RValue& value, LocalRefs& out);
void readIntoMut(RValue& value, LocalRefsMut& out);

void readArgs(const std::vector<RValue>& values, LocalRefs& out)
{
    for (const RValue& value : values)
        readInto(value, out);
}

void readArgsMut(std::vector<RValue>& values, LocalRefsMut& out)
{
    for (RValue& value : values)
        readIntoMut(value, out);
}

void readSelect(const Select& select, LocalRefs& out)
{
    std::visit(Overloaded{
                   [&](const VarArg&) {},
                   [&](const Call& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
                   [&](const MethodCall& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
               },
        static_cast<const Select::variant&>(select));
}

void readSelectMut(Select& select, LocalRefsMut& out)
{
    std::visit(Overloaded{
                   [&](VarArg&) {},
                   [&](Call& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
                   [&](MethodCall& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
               },
        static_cast<Select::variant&>(select));
}

void readInto(const RValue& value, LocalRefs& out)
{
    std::visit(Overloaded{
                   [&](const RcLocal& local) { out.push_back(&local); },
                   [&](const Global&) {},
                   [&](const Call& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
                   [&](const MethodCall& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
                   [&](const VarArg&) {},
                   [&](const Table& table) {
                       for (const TableField& field : table.fields)
                       {
                           if (field.key)
                               readInto(*field.key, out);
                           readInto(field.value, out);
                       }
                   },
                   [&](const Literal&) {},
                   [&](const Index& index) {
                       readInto(*index.left, out);
                       readInto(*index.right, out);
                   },
                   [&](const Unary& unary) { readInto(*unary.value, out); },
                   [&](const Binary& binary) {
                       readInto(*binary.left, out);
                       readInto(*binary.right, out);
                   },
                   [&](const Conditional& conditional) {
                       readInto(*conditional.condition, out);
                       readInto(*conditional.thenValue, out);
                       readInto(*conditional.elseValue, out);
                   },
                   [&](const Closure& closure) {
                       for (const Upvalue& upvalue : closure.upvalues)
                           out.push_back(&upvalue.local);
                   },
                   [&](const Select& select) { readSelect(select, out); },
               },
        static_cast<const RValue::variant&>(value));
}

void readIntoMut(RValue& value, LocalRefsMut& out)
{
    std::visit(Overloaded{
                   [&](RcLocal& local) { out.push_back(&local); },
                   [&](Global&) {},
                   [&](Call& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
                   [&](MethodCall& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
                   [&](VarArg&) {},
                   [&](Table& table) {
                       for (TableField& field : table.fields)
                       {
                           if (field.key)
                               readIntoMut(*field.key, out);
                           readIntoMut(field.value, out);
                       }
                   },
                   [&](Literal&) {},
                   [&](Index& index) {
                       readIntoMut(*index.left, out);
                       readIntoMut(*index.right, out);
                   },
                   [&](Unary& unary) { readIntoMut(*unary.value, out); },
                   [&](Binary& binary) {
                       readIntoMut(*binary.left, out);
                       readIntoMut(*binary.right, out);
                   },
                   [&](Conditional& conditional) {
                       readIntoMut(*conditional.condition, out);
                       readIntoMut(*conditional.thenValue, out);
                       readIntoMut(*conditional.elseValue, out);
                   },
                   [&](Closure& closure) {
                       for (Upvalue& upvalue : closure.upvalues)
                           out.push_back(&upvalue.local);
                   },
                   [&](Select& select) { readSelectMut(select, out); },
               },
        static_cast<RValue::variant&>(value));
}

void lvalueReadInto(const LValue& value, LocalRefs& out)
{
    if (const Index* index = value.as<Index>())
    {
        readInto(*index->left, out);
        readInto(*index->right, out);
    }
}

void lvalueReadIntoMut(LValue& value, LocalRefsMut& out)
{
    if (Index* index = value.as<Index>())
    {
        readIntoMut(*index->left, out);
        readIntoMut(*index->right, out);
    }
}

void lvalueWrittenInto(const LValue& value, LocalRefs& out)
{
    if (const RcLocal* local = value.as<RcLocal>())
        out.push_back(local);
}

void lvalueWrittenIntoMut(LValue& value, LocalRefsMut& out)
{
    if (RcLocal* local = value.as<RcLocal>())
        out.push_back(local);
}

void assignRead(const Assign& assign, LocalRefs& out)
{
    for (const LValue& lvalue : assign.left)
        lvalueReadInto(lvalue, out);
    readArgs(assign.right, out);
}

void assignReadMut(Assign& assign, LocalRefsMut& out)
{
    for (LValue& lvalue : assign.left)
        lvalueReadIntoMut(lvalue, out);
    readArgsMut(assign.right, out);
}

void statementRead(const Statement& statement, LocalRefs& out)
{
    std::visit(Overloaded{
                   [&](const Empty&) {},
                   [&](const Call& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
                   [&](const MethodCall& call) {
                       readInto(*call.value, out);
                       readArgs(call.arguments, out);
                   },
                   [&](const Assign& assign) { assignRead(assign, out); },
                   [&](const Class& cls) {
                       for (const ClassMethod& method : cls.methods)
                           readInto(method.value, out);
                   },
                   [&](const If& stmt) { readInto(stmt.condition, out); },
                   [&](const Do&) {},
                   [&](const Goto&) {},
                   [&](const Label&) {},
                   [&](const While& stmt) { readInto(stmt.condition, out); },
                   [&](const Repeat& stmt) { readInto(stmt.condition, out); },
                   [&](const NumForInit& init) {
                       readInto(init.counter.second, out);
                       readInto(init.limit.second, out);
                       readInto(init.step.second, out);
                   },
                   [&](const NumForNext& next) {
                       readInto(next.counter.second, out);
                       readInto(next.step, out);
                       readInto(next.limit, out);
                   },
                   [&](const NumericFor& loop) {
                       readInto(loop.initial, out);
                       readInto(loop.limit, out);
                       readInto(loop.step, out);
                   },
                   [&](const GenericForInit& init) { assignRead(init.assign, out); },
                   [&](const GenericForNext& next) {
                       readInto(next.generator, out);
                       readInto(next.state, out);
                       readInto(next.internalControl.second, out);
                   },
                   [&](const GenericFor& loop) { readArgs(loop.right, out); },
                   [&](const Return& ret) { readArgs(ret.values, out); },
                   [&](const Continue&) {},
                   [&](const Break&) {},
                   [&](const Close&) {},
                   [&](const SetList& setList) {
                       out.push_back(&setList.objectLocal);
                       readArgs(setList.values, out);
                       if (setList.tail)
                           readInto(*setList.tail, out);
                   },
                   [&](const Comment&) {},
               },
        static_cast<const Statement::variant&>(statement));
}

void statementReadMut(Statement& statement, LocalRefsMut& out)
{
    std::visit(Overloaded{
                   [&](Empty&) {},
                   [&](Call& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
                   [&](MethodCall& call) {
                       readIntoMut(*call.value, out);
                       readArgsMut(call.arguments, out);
                   },
                   [&](Assign& assign) { assignReadMut(assign, out); },
                   [&](Class& cls) {
                       for (ClassMethod& method : cls.methods)
                           readIntoMut(method.value, out);
                   },
                   [&](If& stmt) { readIntoMut(stmt.condition, out); },
                   [&](Do&) {},
                   [&](Goto&) {},
                   [&](Label&) {},
                   [&](While& stmt) { readIntoMut(stmt.condition, out); },
                   [&](Repeat& stmt) { readIntoMut(stmt.condition, out); },
                   [&](NumForInit& init) {
                       readIntoMut(init.counter.second, out);
                       readIntoMut(init.limit.second, out);
                       readIntoMut(init.step.second, out);
                   },
                   [&](NumForNext& next) {
                       readIntoMut(next.counter.second, out);
                       readIntoMut(next.step, out);
                       readIntoMut(next.limit, out);
                   },
                   [&](NumericFor& loop) {
                       readIntoMut(loop.initial, out);
                       readIntoMut(loop.limit, out);
                       readIntoMut(loop.step, out);
                   },
                   [&](GenericForInit& init) { assignReadMut(init.assign, out); },
                   [&](GenericForNext& next) {
                       readIntoMut(next.generator, out);
                       readIntoMut(next.state, out);
                       readIntoMut(next.internalControl.second, out);
                   },
                   [&](GenericFor& loop) { readArgsMut(loop.right, out); },
                   [&](Return& ret) { readArgsMut(ret.values, out); },
                   [&](Continue&) {},
                   [&](Break&) {},
                   [&](Close&) {},
                   [&](SetList& setList) {
                       out.push_back(&setList.objectLocal);
                       readArgsMut(setList.values, out);
                       if (setList.tail)
                           readIntoMut(*setList.tail, out);
                   },
                   [&](Comment&) {},
               },
        static_cast<Statement::variant&>(statement));
}

void statementWritten(const Statement& statement, LocalRefs& out)
{
    std::visit(Overloaded{
                   [&](const Assign& assign) {
                       for (const LValue& lvalue : assign.left)
                           lvalueWrittenInto(lvalue, out);
                   },
                   [&](const Class& cls) { out.push_back(&cls.target); },
                   [&](const NumForInit& init) {
                       lvalueWrittenInto(init.counter.first, out);
                       lvalueWrittenInto(init.limit.first, out);
                       lvalueWrittenInto(init.step.first, out);
                   },
                   [&](const NumForNext& next) { lvalueWrittenInto(next.counter.first, out); },
                   [&](const NumericFor& loop) { out.push_back(&loop.counter); },
                   [&](const GenericForInit& init) {
                       for (const LValue& lvalue : init.assign.left)
                           lvalueWrittenInto(lvalue, out);
                   },
                   [&](const GenericForNext& next) {
                       for (const LValue& lvalue : next.resLocals)
                           lvalueWrittenInto(lvalue, out);
                       lvalueWrittenInto(next.internalControl.first, out);
                   },
                   [&](const GenericFor& loop) {
                       for (const RcLocal& local : loop.resLocals)
                           out.push_back(&local);
                   },
                   [&](const auto&) {},
               },
        static_cast<const Statement::variant&>(statement));
}

void statementWrittenMut(Statement& statement, LocalRefsMut& out)
{
    std::visit(Overloaded{
                   [&](Assign& assign) {
                       for (LValue& lvalue : assign.left)
                           lvalueWrittenIntoMut(lvalue, out);
                   },
                   [&](Class& cls) { out.push_back(&cls.target); },
                   [&](NumForInit& init) {
                       lvalueWrittenIntoMut(init.counter.first, out);
                       lvalueWrittenIntoMut(init.limit.first, out);
                       lvalueWrittenIntoMut(init.step.first, out);
                   },
                   [&](NumForNext& next) { lvalueWrittenIntoMut(next.counter.first, out); },
                   [&](NumericFor& loop) { out.push_back(&loop.counter); },
                   [&](GenericForInit& init) {
                       for (LValue& lvalue : init.assign.left)
                           lvalueWrittenIntoMut(lvalue, out);
                   },
                   [&](GenericForNext& next) {
                       for (LValue& lvalue : next.resLocals)
                           lvalueWrittenIntoMut(lvalue, out);
                       lvalueWrittenIntoMut(next.internalControl.first, out);
                   },
                   [&](GenericFor& loop) {
                       for (RcLocal& local : loop.resLocals)
                           out.push_back(&local);
                   },
                   [&](auto&) {},
               },
        static_cast<Statement::variant&>(statement));
}
} // namespace

LocalRefs valuesRead(const RValue& value)
{
    LocalRefs out;
    readInto(value, out);
    return out;
}

LocalRefsMut valuesReadMut(RValue& value)
{
    LocalRefsMut out;
    readIntoMut(value, out);
    return out;
}

LocalRefs valuesRead(const LValue& value)
{
    LocalRefs out;
    lvalueReadInto(value, out);
    return out;
}

LocalRefsMut valuesReadMut(LValue& value)
{
    LocalRefsMut out;
    lvalueReadIntoMut(value, out);
    return out;
}

LocalRefs valuesWritten(const LValue& value)
{
    LocalRefs out;
    lvalueWrittenInto(value, out);
    return out;
}

LocalRefsMut valuesWrittenMut(LValue& value)
{
    LocalRefsMut out;
    lvalueWrittenIntoMut(value, out);
    return out;
}

LocalRefs valuesRead(const Statement& statement)
{
    LocalRefs out;
    statementRead(statement, out);
    return out;
}

LocalRefsMut valuesReadMut(Statement& statement)
{
    LocalRefsMut out;
    statementReadMut(statement, out);
    return out;
}

LocalRefs valuesWritten(const Statement& statement)
{
    LocalRefs out;
    statementWritten(statement, out);
    return out;
}

LocalRefsMut valuesWrittenMut(Statement& statement)
{
    LocalRefsMut out;
    statementWrittenMut(statement, out);
    return out;
}

LocalRefs values(const Statement& statement)
{
    LocalRefs out;
    statementRead(statement, out);
    statementWritten(statement, out);
    return out;
}

LocalRefs values(const RValue& value)
{
    return valuesRead(value);
}

LocalRefs valuesRead(const Call& call)
{
    LocalRefs out;
    readInto(*call.value, out);
    readArgs(call.arguments, out);
    return out;
}

LocalRefs valuesRead(const Assign& assign)
{
    LocalRefs out;
    assignRead(assign, out);
    return out;
}

LocalRefs valuesWritten(const Assign& assign)
{
    LocalRefs out;
    for (const LValue& lvalue : assign.left)
        lvalueWrittenInto(lvalue, out);
    return out;
}

LocalRefsMut valuesReadMut(Assign& assign)
{
    LocalRefsMut out;
    assignReadMut(assign, out);
    return out;
}

LocalRefsMut valuesWrittenMut(Assign& assign)
{
    LocalRefsMut out;
    for (LValue& lvalue : assign.left)
        lvalueWrittenIntoMut(lvalue, out);
    return out;
}

void replaceValuesRead(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal)
{
    for (RcLocal* value : valuesReadMut(statement))
        if (*value == oldLocal)
            *value = newLocal;
}

void replaceValuesWritten(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal)
{
    for (RcLocal* value : valuesWrittenMut(statement))
        if (*value == oldLocal)
            *value = newLocal;
}

void replaceValues(Statement& statement, const RcLocal& oldLocal, const RcLocal& newLocal)
{
    replaceValuesRead(statement, oldLocal, newLocal);
    replaceValuesWritten(statement, oldLocal, newLocal);
}

void replaceValuesRead(RValue& value, const RcLocal& oldLocal, const RcLocal& newLocal)
{
    for (RcLocal* local : valuesReadMut(value))
        if (*local == oldLocal)
            *local = newLocal;
}

// --------------------------------------------------------------- SideEffects

bool hasSideEffects(const Table& table)
{
    for (const TableField& field : table.fields)
    {
        if (field.key && hasSideEffects(*field.key))
            return true;
        if (hasSideEffects(field.value))
            return true;
    }
    return false;
}

bool hasSideEffects(const RValue& value)
{
    return std::visit(Overloaded{
                          [](const RcLocal&) { return false; },
                          [](const Global&) { return true; },
                          [](const Call&) { return true; },
                          [](const MethodCall&) { return true; },
                          [](const VarArg&) { return false; },
                          [](const Table& table) { return hasSideEffects(table); },
                          [](const Literal&) { return false; },
                          [](const Index&) { return true; },
                          [](const Unary& unary) {
                              return unary.operation == UnaryOperation::Negate || unary.operation == UnaryOperation::Length
                                  || hasSideEffects(*unary.value);
                          },
                          [](const Binary& binary) {
                              if (binary.operation == BinaryOperation::And || binary.operation == BinaryOperation::Or)
                                  return hasSideEffects(*binary.left) || hasSideEffects(*binary.right);
                              return true;
                          },
                          [](const Conditional& conditional) {
                              return hasSideEffects(*conditional.condition) || hasSideEffects(*conditional.thenValue)
                                  || hasSideEffects(*conditional.elseValue);
                          },
                          [](const Closure&) { return false; },
                          [](const Select& select) { return !std::holds_alternative<VarArg>(select); },
                      },
        static_cast<const RValue::variant&>(value));
}

bool hasSideEffects(const LValue& value)
{
    return !value.is<RcLocal>();
}

bool hasSideEffects(const Statement& statement)
{
    return std::visit(Overloaded{
                          [](const Empty&) { return false; },
                          [](const Assign& assign) {
                              for (const RValue& value : assign.right)
                                  if (hasSideEffects(value))
                                      return true;
                              for (const LValue& value : assign.left)
                                  if (hasSideEffects(value))
                                      return true;
                              return false;
                          },
                          [](const Label&) { return false; },
                          [](const GenericForInit& init) {
                              for (const RValue& value : init.assign.right)
                                  if (hasSideEffects(value))
                                      return true;
                              for (const LValue& value : init.assign.left)
                                  if (hasSideEffects(value))
                                      return true;
                              return false;
                          },
                          [](const Close&) { return false; },
                          [](const SetList& setList) {
                              for (const RValue& value : setList.values)
                                  if (hasSideEffects(value))
                                      return true;
                              return setList.tail && hasSideEffects(*setList.tail);
                          },
                          [](const Comment&) { return false; },
                          [](const auto&) { return true; },
                      },
        static_cast<const Statement::variant&>(statement));
}

// --------------------------------------------------------------- Traverse

RValueRefs rvalues(const RValue& value)
{
    RValueRefs out;
    std::visit(Overloaded{
                   [&](const Call& call) {
                       out.push_back(call.value.get());
                       for (const RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](const MethodCall& call) {
                       out.push_back(call.value.get());
                       for (const RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](const Table& table) {
                       for (const TableField& field : table.fields)
                       {
                           if (field.key)
                               out.push_back(&*field.key);
                           out.push_back(&field.value);
                       }
                   },
                   [&](const Index& index) {
                       out.push_back(index.left.get());
                       out.push_back(index.right.get());
                   },
                   [&](const Unary& unary) { out.push_back(unary.value.get()); },
                   [&](const Binary& binary) {
                       out.push_back(binary.left.get());
                       out.push_back(binary.right.get());
                   },
                   [&](const Conditional& conditional) {
                       out.push_back(conditional.condition.get());
                       out.push_back(conditional.thenValue.get());
                       out.push_back(conditional.elseValue.get());
                   },
                   [&](const Select& select) {
                       std::visit(Overloaded{
                                      [&](const VarArg&) {},
                                      [&](const Call& call) {
                                          out.push_back(call.value.get());
                                          for (const RValue& arg : call.arguments)
                                              out.push_back(&arg);
                                      },
                                      [&](const MethodCall& call) {
                                          out.push_back(call.value.get());
                                          for (const RValue& arg : call.arguments)
                                              out.push_back(&arg);
                                      },
                                  },
                           static_cast<const Select::variant&>(select));
                   },
                   [&](const auto&) {},
               },
        static_cast<const RValue::variant&>(value));
    return out;
}

RValueRefsMut rvaluesMut(RValue& value)
{
    RValueRefsMut out;
    std::visit(Overloaded{
                   [&](Call& call) {
                       out.push_back(call.value.get());
                       for (RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](MethodCall& call) {
                       out.push_back(call.value.get());
                       for (RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](Table& table) {
                       for (TableField& field : table.fields)
                       {
                           if (field.key)
                               out.push_back(&*field.key);
                           out.push_back(&field.value);
                       }
                   },
                   [&](Index& index) {
                       out.push_back(index.left.get());
                       out.push_back(index.right.get());
                   },
                   [&](Unary& unary) { out.push_back(unary.value.get()); },
                   [&](Binary& binary) {
                       out.push_back(binary.left.get());
                       out.push_back(binary.right.get());
                   },
                   [&](Conditional& conditional) {
                       out.push_back(conditional.condition.get());
                       out.push_back(conditional.thenValue.get());
                       out.push_back(conditional.elseValue.get());
                   },
                   [&](Select& select) {
                       std::visit(Overloaded{
                                      [&](VarArg&) {},
                                      [&](Call& call) {
                                          out.push_back(call.value.get());
                                          for (RValue& arg : call.arguments)
                                              out.push_back(&arg);
                                      },
                                      [&](MethodCall& call) {
                                          out.push_back(call.value.get());
                                          for (RValue& arg : call.arguments)
                                              out.push_back(&arg);
                                      },
                                  },
                           static_cast<Select::variant&>(select));
                   },
                   [&](auto&) {},
               },
        static_cast<RValue::variant&>(value));
    return out;
}

RValueRefs rvalues(const LValue& value)
{
    RValueRefs out;
    if (const Index* index = value.as<Index>())
    {
        out.push_back(index->left.get());
        out.push_back(index->right.get());
    }
    return out;
}

RValueRefsMut rvaluesMut(LValue& value)
{
    RValueRefsMut out;
    if (Index* index = value.as<Index>())
    {
        out.push_back(index->left.get());
        out.push_back(index->right.get());
    }
    return out;
}

RValueRefs rvalues(const Statement& statement)
{
    RValueRefs out;
    std::visit(Overloaded{
                   [&](const Call& call) {
                       out.push_back(call.value.get());
                       for (const RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](const MethodCall& call) {
                       out.push_back(call.value.get());
                       for (const RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](const Assign& assign) {
                       for (const RValue& value : assign.right)
                           out.push_back(&value);
                   },
                   [&](const Class& cls) {
                       for (const ClassMethod& method : cls.methods)
                           out.push_back(&method.value);
                   },
                   [&](const If& stmt) { out.push_back(&stmt.condition); },
                   [&](const While& stmt) { out.push_back(&stmt.condition); },
                   [&](const Repeat& stmt) { out.push_back(&stmt.condition); },
                   [&](const NumForInit& init) {
                       out.push_back(&init.counter.second);
                       out.push_back(&init.limit.second);
                       out.push_back(&init.step.second);
                   },
                   [&](const NumForNext& next) {
                       out.push_back(&next.counter.second);
                       out.push_back(&next.step);
                       out.push_back(&next.limit);
                   },
                   [&](const NumericFor& loop) {
                       out.push_back(&loop.initial);
                       out.push_back(&loop.limit);
                       out.push_back(&loop.step);
                   },
                   [&](const GenericForInit& init) {
                       for (const RValue& value : init.assign.right)
                           out.push_back(&value);
                   },
                   [&](const GenericForNext& next) {
                       out.push_back(&next.generator);
                       out.push_back(&next.state);
                       out.push_back(&next.internalControl.second);
                   },
                   [&](const GenericFor& loop) {
                       for (const RValue& value : loop.right)
                           out.push_back(&value);
                   },
                   [&](const Return& ret) {
                       for (const RValue& value : ret.values)
                           out.push_back(&value);
                   },
                   [&](const SetList& setList) {
                       for (const RValue& value : setList.values)
                           out.push_back(&value);
                       if (setList.tail)
                           out.push_back(&*setList.tail);
                   },
                   [&](const auto&) {},
               },
        static_cast<const Statement::variant&>(statement));
    return out;
}

RValueRefsMut rvaluesMut(Statement& statement)
{
    RValueRefsMut out;
    std::visit(Overloaded{
                   [&](Call& call) {
                       out.push_back(call.value.get());
                       for (RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](MethodCall& call) {
                       out.push_back(call.value.get());
                       for (RValue& arg : call.arguments)
                           out.push_back(&arg);
                   },
                   [&](Assign& assign) {
                       for (RValue& value : assign.right)
                           out.push_back(&value);
                   },
                   [&](Class& cls) {
                       for (ClassMethod& method : cls.methods)
                           out.push_back(&method.value);
                   },
                   [&](If& stmt) { out.push_back(&stmt.condition); },
                   [&](While& stmt) { out.push_back(&stmt.condition); },
                   [&](Repeat& stmt) { out.push_back(&stmt.condition); },
                   [&](NumForInit& init) {
                       out.push_back(&init.counter.second);
                       out.push_back(&init.limit.second);
                       out.push_back(&init.step.second);
                   },
                   [&](NumForNext& next) {
                       out.push_back(&next.counter.second);
                       out.push_back(&next.step);
                       out.push_back(&next.limit);
                   },
                   [&](NumericFor& loop) {
                       out.push_back(&loop.initial);
                       out.push_back(&loop.limit);
                       out.push_back(&loop.step);
                   },
                   [&](GenericForInit& init) {
                       for (RValue& value : init.assign.right)
                           out.push_back(&value);
                   },
                   [&](GenericForNext& next) {
                       out.push_back(&next.generator);
                       out.push_back(&next.state);
                       out.push_back(&next.internalControl.second);
                   },
                   [&](GenericFor& loop) {
                       for (RValue& value : loop.right)
                           out.push_back(&value);
                   },
                   [&](Return& ret) {
                       for (RValue& value : ret.values)
                           out.push_back(&value);
                   },
                   [&](SetList& setList) {
                       for (RValue& value : setList.values)
                           out.push_back(&value);
                       if (setList.tail)
                           out.push_back(&*setList.tail);
                   },
                   [&](auto&) {},
               },
        static_cast<Statement::variant&>(statement));
    return out;
}

LValueRefsMut lvaluesMut(Statement& statement)
{
    LValueRefsMut out;
    std::visit(Overloaded{
                   [&](Assign& assign) {
                       for (LValue& value : assign.left)
                           out.push_back(&value);
                   },
                   [&](NumForInit& init) {
                       out.push_back(&init.counter.first);
                       out.push_back(&init.limit.first);
                       out.push_back(&init.step.first);
                   },
                   [&](NumForNext& next) { out.push_back(&next.counter.first); },
                   [&](GenericForInit& init) {
                       for (LValue& value : init.assign.left)
                           out.push_back(&value);
                   },
                   [&](GenericForNext& next) {
                       for (LValue& value : next.resLocals)
                           out.push_back(&value);
                       out.push_back(&next.internalControl.first);
                   },
                   [&](auto&) {},
               },
        static_cast<Statement::variant&>(statement));
    return out;
}

// --------------------------------------------------------------- Reduce

namespace
{
RValue boolean(bool value)
{
    return RValue(Literal::fromBool(value));
}

const Literal* literalOf(const RValue& value)
{
    return value.as<Literal>();
}

bool isBoolLiteral(const RValue& value, bool* out = nullptr)
{
    const Literal* literal = literalOf(value);
    if (!literal || literal->kind != Literal::Kind::Boolean)
        return false;
    if (out)
        *out = literal->boolean;
    return true;
}

bool isStringLiteral(const RValue& value)
{
    const Literal* literal = literalOf(value);
    return literal && literal->kind == Literal::Kind::String;
}

bool isNot(const RValue& value)
{
    const Unary* unary = value.as<Unary>();
    return unary && unary->operation == UnaryOperation::Not;
}

BinaryOperation flipAndOr(BinaryOperation op)
{
    return op == BinaryOperation::And ? BinaryOperation::Or : BinaryOperation::And;
}

RValue reduceUnary(Unary unary);
RValue reduceConditionUnary(Unary unary);
RValue reduceBinary(Binary binary);
RValue reduceConditionBinary(Binary binary);

RValue reduceConditionTable(Table table)
{
    if (hasSideEffects(table))
        return RValue(std::move(table));
    return boolean(true);
}

RValue reduceConditionLiteral(const Literal& literal)
{
    return boolean(!(literal.kind == Literal::Kind::Nil || (literal.kind == Literal::Kind::Boolean && !literal.boolean)));
}

// (left, right, op) once both sides are reduced -- shared by reduce and
// reduce_condition for the first cases, which are identical.
RValue reduceBinaryParts(RValue left, RValue right, BinaryOperation op, bool condition)
{
    const bool andOr = op == BinaryOperation::And || op == BinaryOperation::Or;
    if (andOr && isNot(left) && isNot(right))
    {
        Box<RValue> a = std::move(left.as<Unary>()->value);
        Box<RValue> b = std::move(right.as<Unary>()->value);
        return RValue(Unary(RValue(Binary(std::move(*a), std::move(*b), flipAndOr(op))), UnaryOperation::Not));
    }
    bool l = false;
    bool r = false;
    if (andOr && isBoolLiteral(left, &l) && isBoolLiteral(right, &r))
        return boolean(op == BinaryOperation::And ? (l && r) : (l || r));
    if (andOr && isBoolLiteral(left, &l))
    {
        if (op == BinaryOperation::And && !l)
            return boolean(false);
        if (op == BinaryOperation::And)
            return reduce(std::move(right));
        if (op == BinaryOperation::Or && l)
            return boolean(true);
        return reduce(std::move(right));
    }
    if (condition)
    {
        if (andOr && isBoolLiteral(right, &r))
        {
            if (op == BinaryOperation::And && !r)
                return boolean(false);
            if (op == BinaryOperation::And)
                return reduce(std::move(left));
            if (op == BinaryOperation::Or && r)
                return boolean(true);
            return reduce(std::move(left));
        }
    }
    else
    {
        if (op == BinaryOperation::And && !hasSideEffects(left) && !hasSideEffects(right) && left == right)
            return left;
        // (not x and true) or false  ->  not x
        if (op == BinaryOperation::Or && isBoolLiteral(right, &r) && !r)
        {
            if (const Binary* inner = left.as<Binary>(); inner && inner->operation == BinaryOperation::And && isNot(*inner->left))
            {
                bool t = false;
                if (isBoolLiteral(*inner->right, &t) && t)
                    return RValue(*inner->left);
            }
        }
        if (op == BinaryOperation::Or && left == right)
            return left;
    }
    if (op == BinaryOperation::Concat && isStringLiteral(left) && isStringLiteral(right))
        return RValue(Literal::fromString(left.as<Literal>()->string + right.as<Literal>()->string));
    return RValue(Binary(std::move(left), std::move(right), op));
}

RValue reduceBinary(Binary binary)
{
    RValue left = reduce(std::move(*binary.left));
    RValue right = reduce(std::move(*binary.right));
    return reduceBinaryParts(std::move(left), std::move(right), binary.operation, false);
}

RValue reduceConditionBinary(Binary binary)
{
    const bool andOr = binary.operation == BinaryOperation::And || binary.operation == BinaryOperation::Or;
    RValue left = andOr ? reduceCondition(std::move(*binary.left)) : reduce(std::move(*binary.left));
    RValue right = andOr ? reduceCondition(std::move(*binary.right)) : reduce(std::move(*binary.right));
    return reduceBinaryParts(std::move(left), std::move(right), binary.operation, true);
}

bool doesReduce(const RValue& value)
{
    return !(reduceCondition(value) == value);
}

bool isBooleanValued(const RValue& value)
{
    if (const Binary* binary = value.as<Binary>())
    {
        if (isComparator(binary->operation))
            return true;
        if (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or)
            return isBooleanValued(*binary->left) && isBooleanValued(*binary->right);
        return false;
    }
    return isBoolLiteral(value);
}

RValue ensureBoolean(RValue value)
{
    if (isBooleanValued(value))
        return value;
    return RValue(Binary(RValue(Binary(std::move(value), boolean(true), BinaryOperation::And)), boolean(false), BinaryOperation::Or));
}

// The cases reduce and reduce_condition share once `value` is reduced.
std::optional<RValue> reduceUnaryCommon(RValue& value, UnaryOperation op, bool condition)
{
    bool b = false;
    if (op == UnaryOperation::Not && isBoolLiteral(value, &b))
        return boolean(!b);
    if (op == UnaryOperation::Not && isNot(value))
    {
        RValue inner = std::move(*value.as<Unary>()->value);
        return condition ? reduceCondition(std::move(inner)) : ensureBoolean(reduceCondition(std::move(inner)));
    }
    if (const Literal* literal = value.as<Literal>(); literal && op == UnaryOperation::Negate)
    {
        if (literal->kind == Literal::Kind::Number)
            return RValue(Literal::fromNumber(-literal->number));
        if (literal->kind == Literal::Kind::Integer && literal->integer != std::numeric_limits<std::int64_t>::min())
            return RValue(Literal::fromInteger(-literal->integer));
    }
    if (op == UnaryOperation::Length)
    {
        // __len has to return a number, and numbers are always truthy
        if (condition)
            return boolean(true);
        if (const Literal* literal = value.as<Literal>(); literal && literal->kind == Literal::Kind::String)
            return RValue(Literal::fromNumber(static_cast<double>(literal->string.size())));
    }
    if (op == UnaryOperation::Not)
    {
        if (Binary* binary = value.as<Binary>())
        {
            // `not (a < b)` is not `a >= b` (NaN); only equality flips.
            if (binary->operation == BinaryOperation::Equal || binary->operation == BinaryOperation::NotEqual)
            {
                Binary flipped(std::move(*binary->left), std::move(*binary->right),
                    binary->operation == BinaryOperation::Equal ? BinaryOperation::NotEqual : BinaryOperation::Equal);
                return condition ? reduceConditionBinary(std::move(flipped)) : reduceBinary(std::move(flipped));
            }
            if (binary->operation == BinaryOperation::And || binary->operation == BinaryOperation::Or)
            {
                const bool reduces = doesReduce(RValue(Unary(*binary->left, UnaryOperation::Not)))
                    || doesReduce(RValue(Unary(*binary->right, UnaryOperation::Not)));
                if (reduces)
                {
                    RValue left = reduceConditionUnary(Unary(std::move(*binary->left), UnaryOperation::Not));
                    RValue right = reduceConditionUnary(Unary(std::move(*binary->right), UnaryOperation::Not));
                    RValue result = reduceConditionBinary(Binary(std::move(left), std::move(right), flipAndOr(binary->operation)));
                    return condition ? std::move(result) : ensureBoolean(std::move(result));
                }
            }
        }
    }
    return std::nullopt;
}

RValue reduceUnary(Unary unary)
{
    RValue value = reduce(std::move(*unary.value));
    if (auto reduced = reduceUnaryCommon(value, unary.operation, false))
        return std::move(*reduced);
    return RValue(Unary(std::move(value), unary.operation));
}

RValue reduceConditionUnary(Unary unary)
{
    RValue value = reduceCondition(std::move(*unary.value));
    if (auto reduced = reduceUnaryCommon(value, unary.operation, true))
        return std::move(*reduced);
    return RValue(Unary(std::move(value), unary.operation));
}
} // namespace

RValue reduce(RValue value)
{
    if (Unary* unary = value.as<Unary>())
        return reduceUnary(std::move(*unary));
    if (Binary* binary = value.as<Binary>())
        return reduceBinary(std::move(*binary));
    return value;
}

RValue reduceCondition(RValue value)
{
    if (Unary* unary = value.as<Unary>())
        return reduceConditionUnary(std::move(*unary));
    if (Binary* binary = value.as<Binary>())
        return reduceConditionBinary(std::move(*binary));
    if (const Literal* literal = value.as<Literal>())
        return reduceConditionLiteral(*literal);
    if (Table* table = value.as<Table>())
        return reduceConditionTable(std::move(*table));
    if (value.is<Closure>())
        return boolean(true);
    return value;
}

// --------------------------------------------------------------- results

RValue selectIntoRvalue(Select select, ResultDemand demand)
{
    // a discarded result producer must be emitted as a statement
    if (!demand.open && demand.exact == 1)
        return RValue(std::move(select));
    return std::visit([](auto&& inner) { return RValue(std::move(inner)); }, static_cast<Select::variant&&>(select));
}

// --------------------------------------------------------------- tables

Table tableWithoutShadowedLiteralFields(const Table& table)
{
    Table result;
    result.fields.reserve(table.fields.size());
    for (std::size_t index = 0; index < table.fields.size(); ++index)
    {
        const TableField& field = table.fields[index];
        bool shadowed = false;
        if (field.key && field.key->is<Literal>() && !hasSideEffects(field.value))
        {
            const Literal& literal = *field.key->as<Literal>();
            for (std::size_t later = index + 1; later < table.fields.size() && !shadowed; ++later)
            {
                const auto& laterKey = table.fields[later].key;
                shadowed = laterKey && laterKey->is<Literal>() && *laterKey->as<Literal>() == literal;
            }
        }
        if (!shadowed)
            result.fields.push_back(field);
    }
    return result;
}

} // namespace medal
