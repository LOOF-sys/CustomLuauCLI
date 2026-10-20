// Medal's `formatter.rs` and the Display impls of every node.
#include "Ast.hpp"

#include <charconv>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <unordered_map>

namespace medal
{

namespace
{

// The shortest round-trip digits of a value and its decimal exponent:
// value = 0.d1d2d3... x 10^(exponent) is NOT the form; value = d1.d2d3... x
// 10^exponent is.
template<class F>
void shortestDigits(F value, std::string& digits, int& exponent)
{
    char buffer[64];
    const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value, std::chars_format::scientific);
    std::string text(buffer, result.ptr);
    const std::size_t e = text.find('e');
    std::string mantissa = text.substr(0, e);
    exponent = std::stoi(text.substr(e + 1));
    digits.clear();
    for (char c : mantissa)
        if (c >= '0' && c <= '9')
            digits.push_back(c);
    // trailing zeros of the mantissa carry no information
    while (digits.size() > 1 && digits.back() == '0')
        digits.pop_back();
}

// Rust ryu's format_finite (dtolnay/ryu pretty.rs).
std::string ryuFormat(double value)
{
    if (value == 0)
        return std::signbit(value) ? "-0.0" : "0.0";
    std::string out;
    if (value < 0)
    {
        out.push_back('-');
        value = -value;
    }
    std::string digits;
    int sciExponent = 0;
    shortestDigits(value, digits, sciExponent);
    const int length = static_cast<int>(digits.size());
    const int kk = sciExponent + 1;   // 10^(kk-1) <= v < 10^kk
    const int k = kk - length;        // v = digits x 10^k
    if (0 <= k && kk <= 16)
    {
        out += digits;
        out.append(static_cast<std::size_t>(k), '0');
        out += ".0";
    }
    else if (0 < kk && kk <= 16)
    {
        out += digits.substr(0, static_cast<std::size_t>(kk));
        out.push_back('.');
        out += digits.substr(static_cast<std::size_t>(kk));
    }
    else if (-5 < kk && kk <= 0)
    {
        out += "0.";
        out.append(static_cast<std::size_t>(-kk), '0');
        out += digits;
    }
    else if (length == 1)
    {
        out += digits;
        out.push_back('e');
        out += std::to_string(kk - 1);
    }
    else
    {
        out.push_back(digits[0]);
        out.push_back('.');
        out += digits.substr(1);
        out.push_back('e');
        out += std::to_string(kk - 1);
    }
    return out;
}

// Rust's Display for f32/f64: shortest round-trip digits, never in exponent
// form, no ".0" on an integral value.
template<class F>
std::string rustFloatDisplay(F value)
{
    if (std::isnan(value))
        return "NaN";
    if (std::isinf(value))
        return value > 0 ? "inf" : "-inf";
    if (value == 0)
        return std::signbit(value) ? "-0" : "0";
    std::string out;
    if (value < 0)
    {
        out.push_back('-');
        value = -value;
    }
    std::string digits;
    int sciExponent = 0;
    shortestDigits(value, digits, sciExponent);
    const int length = static_cast<int>(digits.size());
    const int point = sciExponent + 1; // digits before the decimal point
    if (point <= 0)
    {
        out += "0.";
        out.append(static_cast<std::size_t>(-point), '0');
        out += digits;
    }
    else if (point >= length)
    {
        out += digits;
        out.append(static_cast<std::size_t>(point - length), '0');
    }
    else
    {
        out += digits.substr(0, static_cast<std::size_t>(point));
        out.push_back('.');
        out += digits.substr(static_cast<std::size_t>(point));
    }
    return out;
}

bool isNameIn(const Bytes& name, IdentifierContext context)
{
    return isValidIdentifierIn(name, context);
}

constexpr std::size_t kColumnBudget = 120;
constexpr std::size_t kTableColumnBudget = 500;
constexpr std::size_t kDeclarationRunBreak = 3;

// *** A CALL IS FORMATTED ONCE PER INDENTATION. *** formatArgList measures its
// arguments (toString), may format them inline into a scratch buffer and then
// format them wrapped: three renderings of every argument, each of which does
// the same for its own arguments -- 3^depth for a call nested `depth` deep.
// symbolic.decompile of a SHA-256 round chain (bit32 calls nested inside one
// another) never finished; `--decompile` of `pick(pick(...), "long text")`
// took 16 s at 16 levels and did not end at 18. What a Formatter appends for a
// call depends only on the call node and on the formatter's indentation level,
// indentation mode and dialect (it only appends to `out`), so the text is kept
// for as long as the outermost formatting call runs and is reused.
//
// Keyed by the node's address, so the nodes must outlive the memo: the AST a
// caller hands in does. A temporary copy the formatter makes itself (a table
// without its shadowed fields, a SetList's values: Box deep-copies) gets a memo
// of its own for as long as it lives (CallMemoBarrier), so no address of a
// freed copy is ever looked up.
struct CallMemoKey
{
    const void* node = nullptr;
    std::size_t level = 0;
    std::uint8_t spaces = 0;
    bool tab = true;
    int dialect = 0;

    bool operator==(const CallMemoKey& other) const
    {
        return node == other.node && level == other.level && spaces == other.spaces && tab == other.tab && dialect == other.dialect;
    }
};

struct CallMemoHash
{
    std::size_t operator()(const CallMemoKey& key) const
    {
        std::size_t h = std::hash<const void*>{}(key.node);
        h ^= (key.level * 0x9e3779b97f4a7c15ULL) + (h << 6) + (h >> 2);
        h ^= (static_cast<std::size_t>(key.spaces) << 1 | (key.tab ? 1u : 0u)) + (static_cast<std::size_t>(key.dialect) << 16) + (h << 6) + (h >> 2);
        return h;
    }
};

struct CallMemo
{
    std::unordered_map<CallMemoKey, std::string, CallMemoHash> texts;
    std::size_t bytes = 0;
};

// What the memo may hold before it starts again (an outermost call formats a
// whole listing: every call's text, at every depth, would otherwise stay).
constexpr std::size_t kCallMemoBudget = std::size_t(256) << 20;

thread_local CallMemo* gCallMemo = nullptr;

// The outermost formatting call owns the memo; nested ones share it.
class CallMemoScope
{
public:
    CallMemoScope()
    {
        if (!gCallMemo)
        {
            gCallMemo = &memo_;
            owner_ = true;
        }
    }
    ~CallMemoScope()
    {
        if (owner_)
            gCallMemo = nullptr;
    }
    CallMemoScope(const CallMemoScope&) = delete;
    CallMemoScope& operator=(const CallMemoScope&) = delete;

private:
    CallMemo memo_;
    bool owner_ = false;
};

// A memo of its own while a temporary copy of AST nodes is formatted.
class CallMemoBarrier
{
public:
    CallMemoBarrier()
        : saved_(gCallMemo)
    {
        gCallMemo = &memo_;
    }
    ~CallMemoBarrier() { gCallMemo = saved_; }
    CallMemoBarrier(const CallMemoBarrier&) = delete;
    CallMemoBarrier& operator=(const CallMemoBarrier&) = delete;

private:
    CallMemo memo_;
    CallMemo* saved_;
};

class Formatter
{
public:
    std::size_t indentationLevel = 0;
    IndentationMode indentationMode;
    std::string& out;
    OutputDialect dialect = OutputDialect::Luau;

    Formatter(std::string& output, std::size_t level = 0, IndentationMode mode = {}, OutputDialect d = OutputDialect::Luau)
        : indentationLevel(level)
        , indentationMode(mode)
        , out(output)
        , dialect(d)
    {
    }

    void indent()
    {
        for (std::size_t i = 0; i < indentationLevel; ++i)
        {
            if (indentationMode.tab)
                out.push_back('\t');
            else
                out.append(indentationMode.spaces, ' ');
        }
    }

    std::size_t indentationWidth() const
    {
        const std::size_t perLevel = indentationMode.tab ? 1 : indentationMode.spaces;
        return perLevel * indentationLevel;
    }

    // (function() end)()  (function() end)[1]
    static bool shouldWrapLeftRvalue(const RValue& value)
    {
        if (value.is<RcLocal>() || value.is<Global>() || value.is<Index>())
            return false;
        if (const Select* select = value.as<Select>())
            return std::holds_alternative<VarArg>(*select);
        return true;
    }

    static bool startsWithParenthesis(const RValue& value)
    {
        if (shouldWrapLeftRvalue(value))
            return true;
        if (const Index* index = value.as<Index>())
            return startsWithParenthesis(*index->left);
        return false;
    }

    void formatBlock(const Block& block)
    {
        ++indentationLevel;
        formatBlockNoIndent(block);
        --indentationLevel;
    }

    static bool valueRendersMultiline(const RValue& value, std::size_t indentationWidth)
    {
        if (const Closure* closure = value.as<Closure>())
            return !closure->function->body.empty();
        if (const Table* table = value.as<Table>())
            return tableRendersMultiline(*table, indentationWidth);
        return false;
    }

    static bool isDeclaration(const Statement& statement)
    {
        const Assign* assign = statement.as<Assign>();
        return assign && assign->prefix;
    }

    static bool definesFunction(const Statement& statement)
    {
        if (const Assign* assign = statement.as<Assign>(); assign && assign->right.size() == 1)
        {
            const Closure* closure = assign->right[0].as<Closure>();
            return closure && !closure->function->body.empty();
        }
        return statement.is<Class>();
    }

    static bool needsBlankBetween(const Statement& previous, const Statement& next, std::size_t declarationRun)
    {
        if (previous.is<Comment>() || previous.is<Empty>() || next.is<Comment>() || next.is<Empty>())
            return false;
        if (definesFunction(previous) || definesFunction(next))
            return true;
        return declarationRun >= kDeclarationRunBreak && !isDeclaration(next);
    }

    static bool isAmbiguous(const RValue& value)
    {
        if (value.is<RcLocal>() || value.is<Global>() || value.is<Index>() || value.is<Call>() || value.is<MethodCall>())
            return true;
        if (const Select* select = value.as<Select>())
            return !std::holds_alternative<VarArg>(*select);
        if (const Binary* binary = value.as<Binary>())
            return isAmbiguous(*binary->right);
        if (const Conditional* conditional = value.as<Conditional>())
            return isAmbiguous(*conditional->elseValue);
        return false;
    }

    // A region marker (a comment whose text starts with \x01): the symbolic
    // decompiler's note of where a part of its reconstruction begins or ends,
    // removed from the text again once its line is known. It is on a line of
    // its own and changes nothing else: the blank lines, the declaration runs
    // and the `;` between statements are decided as if it were not there.
    static bool isRegionMarker(const Statement& statement)
    {
        const Comment* comment = statement.as<Comment>();
        return comment && !comment->text.empty() && comment->text[0] == '\x01';
    }

    void formatBlockNoIndent(const Block& block)
    {
        std::size_t declarationRun = 0;
        const Statement* previous = nullptr; // the last statement that is not a marker
        bool gapDecided = false;             // the blank line before the next one is out (or not wanted)
        for (std::size_t i = 0; i < block.size(); ++i)
        {
            const Statement& statement = block[i];
            const bool marker = isRegionMarker(statement);
            if (i != 0)
            {
                out.push_back('\n');
                if (previous && !gapDecided)
                {
                    const Statement* next = &statement;
                    for (std::size_t j = i; next && isRegionMarker(*next);)
                        next = ++j < block.size() ? &block[j] : nullptr;
                    if (next && needsBlankBetween(*previous, *next, declarationRun))
                        out.push_back('\n');
                    gapDecided = true;
                }
            }
            formatStatement(statement);
            if (marker)
                continue;
            previous = &statement;
            gapDecided = false;
            declarationRun = isDeclaration(statement) ? declarationRun + 1 : 0;

            const Statement* next = nullptr;
            for (std::size_t j = i + 1; j < block.size(); ++j)
                if (!block[j].is<Comment>())
                {
                    next = &block[j];
                    break;
                }
            if (!next)
                continue;
            bool disambiguate = false;
            if (statement.is<Call>() || statement.is<MethodCall>())
                disambiguate = true;
            else if (const Repeat* repeat = statement.as<Repeat>())
                disambiguate = isAmbiguous(repeat->condition);
            else if (const Assign* assign = statement.as<Assign>())
                disambiguate = !assign->right.empty() && isAmbiguous(assign->right.back());
            else if (const Return* ret = statement.as<Return>())
                disambiguate = !ret->values.empty() && isAmbiguous(ret->values.back());
            else if (statement.is<Goto>() || statement.is<Continue>() || statement.is<Break>())
                disambiguate = true;
            if (!disambiguate)
                continue;
            bool nextStartsWithParenthesis = false;
            if (const Assign* assign = next->as<Assign>(); assign && !assign->prefix)
            {
                if (const Index* index = assign->left[0].as<Index>())
                    nextStartsWithParenthesis = startsWithParenthesis(*index->left);
            }
            else if (const Call* call = next->as<Call>())
                nextStartsWithParenthesis = startsWithParenthesis(*call->value);
            else if (const MethodCall* methodCall = next->as<MethodCall>())
                nextStartsWithParenthesis = startsWithParenthesis(*methodCall->value);
            if (nextStartsWithParenthesis)
                out.push_back(';');
        }
    }

    void formatLvalue(const LValue& lvalue)
    {
        if (const Index* index = lvalue.as<Index>())
            formatIndex(*index);
        else
            out += toString(lvalue);
    }

    static bool areTableKeysSequential(const Table& table)
    {
        std::size_t implicitKey = 0;
        for (std::size_t index = 0; index < table.fields.size(); ++index)
        {
            const std::size_t expected = index + 1;
            const auto& key = table.fields[index].key;
            if (!key)
            {
                ++implicitKey;
                if (implicitKey != expected)
                    return false;
                continue;
            }
            const Literal* literal = key->as<Literal>();
            if (literal && literal->kind == Literal::Kind::Number)
            {
                if (!(std::isfinite(literal->number) && literal->number == static_cast<double>(expected)))
                    return false;
                continue;
            }
            if (literal && literal->kind == Literal::Kind::Integer)
            {
                if (!(literal->integer >= 0 && static_cast<std::uint64_t>(literal->integer) == expected))
                    return false;
                continue;
            }
            return false;
        }
        return true;
    }

    static bool valueStaysInline(const RValue& value)
    {
        if (const Closure* closure = value.as<Closure>())
            return closure->function->body.empty();
        for (const RValue* child : rvalues(value))
            if (!valueStaysInline(*child))
                return false;
        return true;
    }

    static bool stableCompoundIndexComponent(const RValue& value)
    {
        if (value.is<RcLocal>() || value.is<Literal>())
            return true;
        const Global* global = value.as<Global>();
        return global && global->origin == GlobalOrigin::CompilerImport;
    }

    struct Compound
    {
        const LValue* target;
        BinaryOperation operation;
        const RValue* value;
    };

    static std::optional<Compound> compoundAssignment(const Assign& assign)
    {
        if (assign.prefix || assign.parallel || assign.left.size() != 1 || assign.right.size() != 1)
            return std::nullopt;
        const Binary* binary = assign.right[0].as<Binary>();
        if (!binary)
            return std::nullopt;
        switch (binary->operation)
        {
        case BinaryOperation::Add:
        case BinaryOperation::Sub:
        case BinaryOperation::Mul:
        case BinaryOperation::Div:
        case BinaryOperation::IDiv:
        case BinaryOperation::Mod:
        case BinaryOperation::Pow:
        case BinaryOperation::Concat:
            break;
        default:
            return std::nullopt;
        }
        const LValue& target = assign.left[0];
        bool sameTarget = false;
        if (const RcLocal* local = target.as<RcLocal>())
        {
            const RcLocal* read = binary->left->as<RcLocal>();
            sameTarget = read && *read == *local;
        }
        else if (const Index* index = target.as<Index>())
        {
            const Index* read = binary->left->as<Index>();
            sameTarget = read && *read == *index && stableCompoundIndexComponent(*index->left) && stableCompoundIndexComponent(*index->right);
        }
        if (!sameTarget)
            return std::nullopt;
        return Compound{&target, binary->operation, binary->right.get()};
    }

    static bool compactedTableRendersMultiline(const Table& compacted, std::size_t indentationWidth)
    {
        if (compacted.fields.empty())
            return false;
        for (const TableField& field : compacted.fields)
            if (!valueStaysInline(field.value) || (field.key && !valueStaysInline(*field.key)))
                return true;
        std::string scratch;
        Formatter formatter(scratch, indentationWidth, IndentationMode{}, OutputDialect::Luau);
        formatter.writeTableInline(compacted);
        return scratch.find('\n') != std::string::npos || indentationWidth + scratch.size() > kTableColumnBudget;
    }

    static bool tableRendersMultiline(const Table& table, std::size_t indentationWidth)
    {
        const CallMemoBarrier barrier; // formats a copy (see CallMemo)
        return compactedTableRendersMultiline(tableWithoutShadowedLiteralFields(table), indentationWidth);
    }

    void formatTable(const Table& table)
    {
        const CallMemoBarrier barrier; // formats a copy (see CallMemo)
        const Table compacted = tableWithoutShadowedLiteralFields(table);
        if (compactedTableRendersMultiline(compacted, indentationWidth()))
            writeTableMultiline(compacted);
        else
            writeTableInline(compacted);
    }

    void writeTableKey(const std::optional<RValue>& key, bool sequentialKeys)
    {
        if (sequentialKeys || !key)
            return;
        if (const Literal* literal = key->as<Literal>();
            literal && literal->kind == Literal::Kind::String && isNameIn(literal->string, IdentifierContext::TableField))
        {
            out += literal->string;
            out += " = ";
            return;
        }
        out.push_back('[');
        formatRvalue(*key);
        out += "] = ";
    }

    void writeTableValue(const RValue& value, bool fillsTable)
    {
        const bool wrap = fillsTable && value.is<Select>();
        if (wrap)
            out.push_back('(');
        formatRvalue(value);
        if (wrap)
            out.push_back(')');
    }

    void writeTableInline(const Table& compacted)
    {
        if (compacted.fields.empty())
        {
            out += "{}";
            return;
        }
        const bool sequential = areTableKeysSequential(compacted);
        out += "{ ";
        for (std::size_t index = 0; index < compacted.fields.size(); ++index)
        {
            if (index != 0)
                out += ", ";
            const bool isLast = index + 1 == compacted.fields.size();
            const TableField& field = compacted.fields[index];
            writeTableKey(field.key, sequential);
            writeTableValue(field.value, isLast && (!field.key || sequential));
        }
        out += " }";
    }

    void writeTableMultiline(const Table& compacted)
    {
        const bool sequential = areTableKeysSequential(compacted);
        out += "{\n";
        ++indentationLevel;
        for (std::size_t index = 0; index < compacted.fields.size(); ++index)
        {
            const bool isLast = index + 1 == compacted.fields.size();
            const TableField& field = compacted.fields[index];
            indent();
            writeTableKey(field.key, sequential);
            writeTableValue(field.value, isLast && (!field.key || sequential));
            if (!isLast)
                out.push_back(',');
            out.push_back('\n');
        }
        --indentationLevel;
        indent();
        out.push_back('}');
    }

    void formatUnary(const Unary& unary)
    {
        switch (unary.operation)
        {
        case UnaryOperation::Not: out += "not "; break;
        case UnaryOperation::Negate: out += "-"; break;
        case UnaryOperation::Length: out += "#"; break;
        }
        const bool wrap = unary.group();
        if (wrap)
            out.push_back('(');
        formatRvalue(*unary.value);
        if (wrap)
            out.push_back(')');
    }

    void formatBinary(const Binary& binary)
    {
        const bool wrapLeft = binary.leftGroup();
        if (wrapLeft)
            out.push_back('(');
        formatRvalue(*binary.left);
        if (wrapLeft)
            out.push_back(')');
        out.push_back(' ');
        out += binaryOperationText(binary.operation);
        out.push_back(' ');
        const bool wrapRight = binary.rightGroup();
        if (wrapRight)
            out.push_back('(');
        formatRvalue(*binary.right);
        if (wrapRight)
            out.push_back(')');
    }

    void formatClosureParametersFrom(const Closure& closure, std::size_t skip)
    {
        const Function& function = *closure.function;
        bool first = true;
        for (std::size_t i = skip; i < function.parameters.size(); ++i)
        {
            if (!first)
                out += ", ";
            first = false;
            out += function.parameters[i].display();
        }
        if (function.isVariadic)
        {
            if (!first)
                out += ", ";
            out += "...";
        }
    }

    void formatClosureBody(const Closure& closure)
    {
        const Function& function = *closure.function;
        if (!function.body.empty())
        {
            out.push_back('\n');
            formatBlock(function.body);
            out.push_back('\n');
            indent();
        }
        else
        {
            out.push_back(' ');
        }
    }

    void formatClosure(const Closure& closure)
    {
        out += "function(";
        formatClosureParametersFrom(closure, 0);
        out.push_back(')');
        formatClosureBody(closure);
        out += "end";
    }

    void formatNamedFunction(const LValue& name, const Closure& closure)
    {
        if (closure.function->isMethod)
            if (const Index* index = name.as<Index>())
                if (const Literal* method = index->right->as<Literal>();
                    method && method->kind == Literal::Kind::String && isNameIn(method->string, IdentifierContext::MethodName))
                {
                    out += "function ";
                    formatRvalue(*index->left);
                    out.push_back(':');
                    out += method->string;
                    out.push_back('(');
                    formatClosureParametersFrom(closure, 1);
                    out.push_back(')');
                    formatClosureBody(closure);
                    out += "end";
                    return;
                }
        out += "function ";
        out += toString(name);
        out.push_back('(');
        formatClosureParametersFrom(closure, 0);
        out.push_back(')');
        formatClosureBody(closure);
        out += "end";
    }

    void formatClass(const Class& cls)
    {
        out += "class " + cls.target.display() + "\n";
        ++indentationLevel;
        for (const std::string& property : cls.properties)
        {
            indent();
            out += "public " + property + "\n";
        }
        for (const ClassMethod& method : cls.methods)
        {
            indent();
            if (const Closure* closure = method.value.as<Closure>())
            {
                out += "function " + method.name + "(";
                formatClosureParametersFrom(*closure, 0);
                out.push_back(')');
                formatClosureBody(*closure);
                out += "end\n";
            }
            else
            {
                out += "function " + method.name + "(...)\n";
                ++indentationLevel;
                indent();
                out += "return ";
                formatRvalue(method.value);
                out += "(...)\n";
                --indentationLevel;
                indent();
                out += "end\n";
            }
        }
        --indentationLevel;
        indent();
        out += "end";
    }

    void formatRvalue(const RValue& value)
    {
        if (const Call* call = value.as<Call>())
            return formatCall(*call);
        if (const MethodCall* call = value.as<MethodCall>())
            return formatMethodCall(*call);
        if (const Select* select = value.as<Select>())
        {
            if (const Call* call = std::get_if<Call>(select))
                return formatCall(*call);
            if (const MethodCall* call = std::get_if<MethodCall>(select))
                return formatMethodCall(*call);
        }
        if (const Table* table = value.as<Table>())
            return formatTable(*table);
        if (const Index* index = value.as<Index>())
            return formatIndex(*index);
        if (const Unary* unary = value.as<Unary>())
            return formatUnary(*unary);
        if (const Binary* binary = value.as<Binary>())
            return formatBinary(*binary);
        if (const Conditional* conditional = value.as<Conditional>())
            return formatConditional(*conditional);
        if (const Closure* closure = value.as<Closure>())
            return formatClosure(*closure);
        if (const Literal* literal = value.as<Literal>(); literal && literal->kind == Literal::Kind::Number)
        {
            if (std::isinf(literal->number))
            {
                out.push_back('(');
                formatBinary(Binary(RValue(Literal::fromNumber(literal->number > 0 ? 1.0 : -1.0)), RValue(Literal::fromNumber(0)), BinaryOperation::Div));
                out.push_back(')');
                return;
            }
            if (std::isnan(literal->number))
            {
                out.push_back('(');
                formatBinary(Binary(RValue(Literal::fromNumber(0)), RValue(Literal::fromNumber(0)), BinaryOperation::Div));
                out.push_back(')');
                return;
            }
        }
        out += toString(value);
    }

    void formatConditional(const Conditional& conditional)
    {
        out += "if ";
        formatRvalue(*conditional.condition);
        out += " then ";
        formatRvalue(*conditional.thenValue);
        if (const Conditional* elseIf = conditional.elseValue->as<Conditional>())
        {
            out += " else";
            formatConditional(*elseIf);
        }
        else
        {
            out += " else ";
            formatRvalue(*conditional.elseValue);
        }
    }

    void formatArgList(const std::vector<RValue>& list)
    {
        const std::size_t width = indentationWidth();
        if (list.size() > 1)
        {
            bool multiline = false;
            for (const RValue& value : list)
                multiline = multiline || valueRendersMultiline(value, width);
            if (!multiline)
            {
                std::size_t estimate = width + (list.size() - 1) * 2;
                for (const RValue& value : list)
                    estimate += toString(value).size();
                if (estimate > kColumnBudget)
                {
                    std::string scratch;
                    Formatter formatter(scratch, indentationLevel, indentationMode, dialect);
                    formatter.formatArgListInline(list);
                    if (width + scratch.size() > kColumnBudget)
                        return formatArgListWrapped(list);
                    out += scratch;
                    return;
                }
            }
        }
        formatArgListInline(list);
    }

    void formatArgListInline(const std::vector<RValue>& list)
    {
        for (std::size_t index = 0; index < list.size(); ++index)
        {
            if (index + 1 == list.size())
            {
                const bool wrap = list[index].is<Select>();
                if (wrap)
                    out.push_back('(');
                formatRvalue(list[index]);
                if (wrap)
                    out.push_back(')');
            }
            else
            {
                formatRvalue(list[index]);
                out += ", ";
            }
        }
    }

    void formatArgListWrapped(const std::vector<RValue>& list)
    {
        out.push_back('\n');
        ++indentationLevel;
        for (std::size_t index = 0; index < list.size(); ++index)
        {
            indent();
            const bool isLast = index + 1 == list.size();
            const bool wrap = isLast && list[index].is<Select>();
            if (wrap)
                out.push_back('(');
            formatRvalue(list[index]);
            if (wrap)
                out.push_back(')');
            out += isLast ? "\n" : ",\n";
        }
        --indentationLevel;
        indent();
    }

    void formatIndex(const Index& index)
    {
        const bool wrap = shouldWrapLeftRvalue(*index.left);
        if (wrap)
            out.push_back('(');
        formatRvalue(*index.left);
        if (wrap)
            out.push_back(')');
        if (const Literal* field = index.right->as<Literal>();
            field && field->kind == Literal::Kind::String && isNameIn(field->string, IdentifierContext::MemberName))
        {
            out.push_back('.');
            out += field->string;
            return;
        }
        out.push_back('[');
        formatRvalue(*index.right);
        out.push_back(']');
    }

    // Append what `format` appends, from the memo when this node was formatted
    // at this indentation before (see CallMemo).
    template<class F>
    void memoized(const void* node, F&& format)
    {
        CallMemo* memo = gCallMemo;
        if (!memo)
        {
            format();
            return;
        }
        const CallMemoKey key{node, indentationLevel, indentationMode.spaces, indentationMode.tab, static_cast<int>(dialect)};
        if (const auto found = memo->texts.find(key); found != memo->texts.end())
        {
            out += found->second;
            return;
        }
        const std::size_t start = out.size();
        format();
        // the nested calls may have filled (or restarted) the memo meanwhile
        memo = gCallMemo;
        if (!memo)
            return;
        if (memo->bytes > kCallMemoBudget)
        {
            memo->texts.clear();
            memo->bytes = 0;
        }
        memo->bytes += out.size() - start;
        memo->texts.emplace(key, out.substr(start));
    }

    void formatCall(const Call& call)
    {
        memoized(&call, [&] { formatCallText(call); });
    }

    void formatMethodCall(const MethodCall& call)
    {
        memoized(&call, [&] { formatMethodCallText(call); });
    }

    void formatCallText(const Call& call)
    {
        const bool wrap = shouldWrapLeftRvalue(*call.value);
        if (wrap)
            out.push_back('(');
        formatRvalue(*call.value);
        if (wrap)
            out.push_back(')');
        out.push_back('(');
        formatArgList(call.arguments);
        out.push_back(')');
    }

    void formatMethodCallText(const MethodCall& call)
    {
        const bool wrap = shouldWrapLeftRvalue(*call.value);
        if (wrap)
            out.push_back('(');
        formatRvalue(*call.value);
        if (wrap)
            out.push_back(')');
        out.push_back(':');
        out += call.method;
        out.push_back('(');
        formatArgList(call.arguments);
        out.push_back(')');
    }

    void formatIf(const If& stmt)
    {
        out += "if ";
        formatRvalue(stmt.condition);
        out += " then\n";
        const Block& thenBlock = *stmt.thenBlock;
        if (!thenBlock.empty())
        {
            formatBlock(thenBlock);
            out.push_back('\n');
        }
        const Block& elseBlock = *stmt.elseBlock;
        if (!elseBlock.empty())
        {
            indent();
            if (elseBlock.size() == 1)
                if (const If* elseIf = elseBlock[0].as<If>())
                {
                    out += "else";
                    return formatIf(*elseIf);
                }
            out += "else\n";
            formatBlock(elseBlock);
            out.push_back('\n');
        }
        indent();
        out += "end";
    }

    static bool namedFunctionTarget(const LValue& left)
    {
        if (left.is<Global>())
            return true;
        const Index* index = left.as<Index>();
        if (!index)
            return false;
        while (true)
        {
            const Literal* key = index->right->as<Literal>();
            if (!(key && key->kind == Literal::Kind::String && isNameIn(key->string, IdentifierContext::MemberName)))
                return false;
            if (const Index* inner = index->left->as<Index>())
            {
                index = inner;
                continue;
            }
            return index->left->is<Global>() || index->left->is<RcLocal>();
        }
    }

    void formatAssign(const Assign& assign)
    {
        if (assign.prefix)
            out += "local ";
        if (assign.left.size() == 1 && assign.right.size() == 1)
            if (const Closure* closure = assign.right[0].as<Closure>())
            {
                const LValue& left = assign.left[0];
                bool recursiveLocal = false;
                if (assign.prefix)
                    if (const RcLocal* local = left.as<RcLocal>())
                        for (const Upvalue& upvalue : closure->upvalues)
                            recursiveLocal = recursiveLocal || upvalue.local == *local;
                if ((closure->function->name.has_value() || recursiveLocal) && (assign.prefix || namedFunctionTarget(left)))
                    return formatNamedFunction(left, *closure);
            }
        if (dialect != OutputDialect::Lua51)
            if (auto compound = compoundAssignment(assign))
            {
                formatLvalue(*compound->target);
                out.push_back(' ');
                out += binaryOperationText(compound->operation);
                out += "= ";
                formatRvalue(*compound->value);
                return;
            }
        for (std::size_t i = 0; i < assign.left.size(); ++i)
        {
            if (i != 0)
                out += ", ";
            formatLvalue(assign.left[i]);
        }
        if (!assign.right.empty())
            out += " = ";
        for (std::size_t i = 0; i < assign.right.size(); ++i)
        {
            if (i != 0)
                out += ", ";
            const std::size_t remainingTargets = assign.left.size() > i ? assign.left.size() - i : 0;
            const bool wrap = i + 1 == assign.right.size() && remainingTargets > 1 && assign.right[i].is<Select>();
            if (wrap)
                out.push_back('(');
            formatRvalue(assign.right[i]);
            if (wrap)
                out.push_back(')');
        }
        if (assign.parallel)
            out += " -- parallel";
    }

    void formatDo(const Do& stmt)
    {
        out += "do\n";
        formatBlock(*stmt.block);
        out.push_back('\n');
        indent();
        out += "end";
    }

    void formatWhile(const While& stmt)
    {
        out += "while ";
        formatRvalue(stmt.condition);
        out += " do\n";
        formatBlock(*stmt.block);
        out.push_back('\n');
        indent();
        out += "end";
    }

    void formatRepeat(const Repeat& stmt)
    {
        out += "repeat\n";
        formatBlock(*stmt.block);
        out.push_back('\n');
        indent();
        out += "until ";
        formatRvalue(stmt.condition);
    }

    void formatNumericFor(const NumericFor& loop)
    {
        out += "for " + loop.counter.display() + " = ";
        formatRvalue(loop.initial);
        out += ", ";
        formatRvalue(loop.limit);
        const Literal* step = loop.step.as<Literal>();
        const bool skipStep = step && step->kind == Literal::Kind::Number && step->number == 1.0;
        if (!skipStep)
        {
            out += ", ";
            formatRvalue(loop.step);
        }
        out += " do\n";
        formatBlock(*loop.block);
        out.push_back('\n');
        indent();
        out += "end";
    }

    void formatGenericFor(const GenericFor& loop)
    {
        out += "for ";
        for (std::size_t i = 0; i < loop.resLocals.size(); ++i)
        {
            if (i != 0)
                out += ", ";
            out += loop.resLocals[i].display();
        }
        out += " in ";
        std::size_t count = loop.right.size();
        while (count > 1)
        {
            const Literal* literal = loop.right[count - 1].as<Literal>();
            if (!(literal && literal->kind == Literal::Kind::Nil))
                break;
            --count;
        }
        for (std::size_t i = 0; i < count; ++i)
        {
            if (i != 0)
                out += ", ";
            formatRvalue(loop.right[i]);
        }
        out += " do\n";
        formatBlock(*loop.block);
        out.push_back('\n');
        indent();
        out += "end";
    }

    void formatReturn(const Return& ret)
    {
        out += "return";
        for (std::size_t i = 0; i < ret.values.size(); ++i)
        {
            out += i == 0 ? " " : ", ";
            const bool wrap = i + 1 == ret.values.size() && ret.values[i].is<Select>();
            if (wrap)
                out.push_back('(');
            formatRvalue(ret.values[i]);
            if (wrap)
                out.push_back(')');
        }
    }

    void formatStatement(const Statement& statement)
    {
        indent();
        std::visit(Overloaded{
                       [&](const Assign& s) { formatAssign(s); },
                       [&](const Class& s) { formatClass(s); },
                       [&](const If& s) { formatIf(s); },
                       [&](const Do& s) { formatDo(s); },
                       [&](const While& s) { formatWhile(s); },
                       [&](const Repeat& s) { formatRepeat(s); },
                       [&](const NumericFor& s) { formatNumericFor(s); },
                       [&](const GenericFor& s) { formatGenericFor(s); },
                       [&](const Call& s) { formatCall(s); },
                       [&](const MethodCall& s) { formatMethodCall(s); },
                       [&](const Return& s) { formatReturn(s); },
                       [&](const auto&) { out += toString(statement); },
                   },
            static_cast<const Statement::variant&>(statement));
    }
};

std::string joinRvalues(const std::vector<RValue>& values)
{
    std::string out;
    for (std::size_t i = 0; i < values.size(); ++i)
    {
        if (i)
            out += ", ";
        out += toString(values[i]);
    }
    return out;
}

std::string indentLines(const Block& block)
{
    std::string out;
    for (std::size_t i = 0; i < block.size(); ++i)
    {
        if (i)
            out += "\n\t";
        std::string line = toString(block[i]);
        std::string replaced;
        for (char c : line)
        {
            replaced.push_back(c);
            if (c == '\n')
                replaced.push_back('\t');
        }
        out += replaced;
    }
    return out;
}

template<class F>
std::string withFormatter(F&& f)
{
    const CallMemoScope memo;
    std::string out;
    Formatter formatter(out);
    f(formatter);
    return out;
}

} // namespace

// --------------------------------------------------------------- strings

std::string escapeString(const Bytes& bytes)
{
    std::string out;
    out.reserve(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i)
    {
        const unsigned char c = static_cast<unsigned char>(bytes[i]);
        if (c == ' ' || (c >= 0x21 && c <= 0x7e && c != '\\' && c != '"'))
        {
            out.push_back(static_cast<char>(c));
            continue;
        }
        switch (c)
        {
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case 12: out += "\\f"; break;
        default:
        {
            const std::string printed = std::to_string(c);
            out.push_back('\\');
            const bool nextIsDigit = i + 1 < bytes.size() && bytes[i + 1] >= '0' && bytes[i + 1] <= '9';
            if (printed.size() != 3 && nextIsDigit)
                out.append(3 - printed.size(), '0');
            out += printed;
            break;
        }
        }
    }
    return out;
}

std::string formatNumber(double value)
{
    std::string printed = ryuFormat(value);
    if (printed.size() >= 2 && printed.compare(printed.size() - 2, 2, ".0") == 0)
        printed.resize(printed.size() - 2);
    return printed;
}

// --------------------------------------------------------------- Display

std::string toString(const Literal& literal)
{
    switch (literal.kind)
    {
    case Literal::Kind::Nil: return "nil";
    case Literal::Kind::Boolean: return literal.boolean ? "true" : "false";
    case Literal::Kind::Number:
        if (std::isinf(literal.number))
            return literal.number > 0 ? "(1 / 0)" : "(-1 / 0)";
        if (std::isnan(literal.number))
            return "(0 / 0)";
        return formatNumber(literal.number);
    case Literal::Kind::Integer:
        if (literal.integer == std::numeric_limits<std::int64_t>::min())
            return "(-9223372036854775807i - 1i)";
        return std::to_string(literal.integer) + "i";
    case Literal::Kind::String: return "\"" + escapeString(literal.string) + "\"";
    case Literal::Kind::Vector:
        return "Vector3.new(" + rustFloatDisplay(literal.vector[0]) + ", " + rustFloatDisplay(literal.vector[1]) + ", "
            + rustFloatDisplay(literal.vector[2]) + ")";
    case Literal::Kind::VectorD:
        return "Vector3.new(" + rustFloatDisplay(literal.vectorD[0]) + ", " + rustFloatDisplay(literal.vectorD[1]) + ", "
            + rustFloatDisplay(literal.vectorD[2]) + ")";
    }
    return "?";
}

std::string toString(const Global& global)
{
    if (global.origin == GlobalOrigin::Verbatim)
        return global.name;
    if (isValidIdentifierIn(global.name, IdentifierContext::GlobalExpression))
        return global.name;
    return "getfenv(0)[\"" + escapeString(global.name) + "\"]";
}

std::string toString(const RValue& value)
{
    return std::visit(Overloaded{
                          [](const RcLocal& local) { return local.display(); },
                          [](const Global& global) { return toString(global); },
                          [](const Call& call) { return withFormatter([&](Formatter& f) { f.formatCall(call); }); },
                          [](const MethodCall& call) { return withFormatter([&](Formatter& f) { f.formatMethodCall(call); }); },
                          [](const VarArg&) { return std::string("..."); },
                          [](const Table& table) { return withFormatter([&](Formatter& f) { f.formatTable(table); }); },
                          [](const Literal& literal) { return toString(literal); },
                          [](const Index& index) { return withFormatter([&](Formatter& f) { f.formatIndex(index); }); },
                          [](const Unary& unary) {
                              std::string out;
                              switch (unary.operation)
                              {
                              case UnaryOperation::Not: out = "not "; break;
                              case UnaryOperation::Negate: out = "-"; break;
                              case UnaryOperation::Length: out = "#"; break;
                              }
                              return unary.group() ? out + "(" + toString(*unary.value) + ")" : out + toString(*unary.value);
                          },
                          [](const Binary& binary) {
                              const std::string left = toString(*binary.left);
                              const std::string right = toString(*binary.right);
                              return (binary.leftGroup() ? "(" + left + ")" : left) + " " + binaryOperationText(binary.operation) + " "
                                  + (binary.rightGroup() ? "(" + right + ")" : right);
                          },
                          [](const Conditional& conditional) {
                              return withFormatter([&](Formatter& f) { f.formatConditional(conditional); });
                          },
                          [](const Closure& closure) { return withFormatter([&](Formatter& f) { f.formatClosure(closure); }); },
                          [](const Select& select) {
                              return std::visit(Overloaded{
                                                    [](const VarArg&) { return std::string("..."); },
                                                    [](const Call& call) { return withFormatter([&](Formatter& f) { f.formatCall(call); }); },
                                                    [](const MethodCall& call) {
                                                        return withFormatter([&](Formatter& f) { f.formatMethodCall(call); });
                                                    },
                                                },
                                  static_cast<const Select::variant&>(select));
                          },
                      },
        static_cast<const RValue::variant&>(value));
}

std::string toString(const LValue& value)
{
    if (const RcLocal* local = value.as<RcLocal>())
        return local->display();
    if (const Global* global = value.as<Global>())
        return toString(*global);
    return withFormatter([&](Formatter& f) { f.formatIndex(*value.as<Index>()); });
}

std::string formatArgList(const std::vector<RValue>& list)
{
    std::string s;
    for (std::size_t index = 0; index < list.size(); ++index)
    {
        if (index + 1 == list.size())
            s += list[index].is<Select>() ? "(" + toString(list[index]) + ")" : toString(list[index]);
        else
            s += toString(list[index]) + ", ";
    }
    return s;
}

std::string toString(const Statement& statement)
{
    return std::visit(Overloaded{
                          [](const Empty&) { return std::string(); },
                          [](const Call& call) { return withFormatter([&](Formatter& f) { f.formatCall(call); }); },
                          [](const MethodCall& call) { return withFormatter([&](Formatter& f) { f.formatMethodCall(call); }); },
                          [](const Assign& assign) { return withFormatter([&](Formatter& f) { f.formatAssign(assign); }); },
                          [](const Class& cls) { return withFormatter([&](Formatter& f) { f.formatClass(cls); }); },
                          [](const If& stmt) { return withFormatter([&](Formatter& f) { f.formatIf(stmt); }); },
                          [](const Do& stmt) { return withFormatter([&](Formatter& f) { f.formatDo(stmt); }); },
                          [](const Goto& stmt) { return "goto " + stmt.label.name; },
                          [](const Label& label) { return "::" + label.name + "::"; },
                          [](const While& stmt) { return withFormatter([&](Formatter& f) { f.formatWhile(stmt); }); },
                          [](const Repeat& stmt) { return withFormatter([&](Formatter& f) { f.formatRepeat(stmt); }); },
                          [](const NumForInit& init) {
                              return "-- NumForInit\nlocal " + toString(init.counter.first) + ", " + toString(init.limit.first) + ", "
                                  + toString(init.step.first) + " = " + toString(init.counter.second) + ", " + toString(init.limit.second) + ", "
                                  + toString(init.step.second) + "\n-- end NumForInit";
                          },
                          [](const NumForNext& next) {
                              return "-- NumForNext\n" + toString(next.counter.first) + " = " + toString(next.counter.second) + " + "
                                  + toString(next.step) + ";\nif " + toString(next.counter.first) + " <= " + toString(next.limit)
                                  + "\n-- end NumForNext";
                          },
                          [](const NumericFor& loop) {
                              return "for " + loop.counter.display() + " = " + toString(loop.initial) + ", " + toString(loop.limit) + ", "
                                  + toString(loop.step) + " do\n" + indentLines(*loop.block) + "\nend";
                          },
                          [](const GenericForInit& init) {
                              return "-- GenericForInit\n" + withFormatter([&](Formatter& f) { f.formatAssign(init.assign); })
                                  + "\n[internal control] = " + toString(init.assign.left[2]) + "\n-- end GenericForInit";
                          },
                          [](const GenericForNext& next) {
                              std::string locals;
                              for (std::size_t i = 0; i < next.resLocals.size(); ++i)
                                  locals += (i ? ", " : "") + toString(next.resLocals[i]);
                              return "-- GenericForNext\n" + locals + " = " + toString(next.generator) + "(" + toString(next.state) + ", "
                                  + toString(next.internalControl.second) + ")\nif " + toString(next.resLocals[0]) + " ~= nil\n"
                                  + toString(next.internalControl.first) + " = " + toString(next.resLocals[0]) + "\n-- end GenericForNext";
                          },
                          [](const GenericFor& loop) {
                              std::string locals;
                              for (std::size_t i = 0; i < loop.resLocals.size(); ++i)
                                  locals += (i ? ", " : "") + loop.resLocals[i].display();
                              return "for " + locals + " in " + joinRvalues(loop.right) + " do\n" + indentLines(*loop.block) + "\nend";
                          },
                          [](const Return& ret) { return withFormatter([&](Formatter& f) { f.formatReturn(ret); }); },
                          [](const Continue&) { return std::string("continue"); },
                          [](const Break&) { return std::string("break"); },
                          [](const Close& close) {
                              std::string locals;
                              for (std::size_t i = 0; i < close.locals.size(); ++i)
                                  locals += (i ? ", " : "") + close.locals[i].display();
                              return "__close_uv(" + locals + ")";
                          },
                          [](const SetList& setList) {
                              const CallMemoBarrier barrier; // formats a copy (see CallMemo)
                              std::vector<RValue> values = setList.values;
                              if (setList.tail)
                                  values.push_back(*setList.tail);
                              return "__set_list(" + setList.objectLocal.display() + ", " + std::to_string(setList.index) + ", {"
                                  + formatArgList(values) + "})";
                          },
                          [](const Comment& comment) { return "-- " + comment.text; },
                      },
        static_cast<const Statement::variant&>(statement));
}

std::string formatBlock(const Block& block, IndentationMode mode, OutputDialect dialect)
{
    const CallMemoScope memo;
    std::string out;
    Formatter formatter(out, 0, mode, dialect);
    formatter.formatBlockNoIndent(block);
    return out;
}

std::string toString(const Block& block)
{
    return formatBlock(block);
}

} // namespace medal
