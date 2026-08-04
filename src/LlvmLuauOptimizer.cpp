#include "LlvmLuauOptimizer.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <span>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <Windows.h>
#else
#include <dlfcn.h>
#endif

namespace
{
using OpaqueRef = void*;

constexpr int kOpcodeFNeg = 66;
constexpr int kOpcodeAdd = 8;
constexpr int kOpcodeFAdd = 9;
constexpr int kOpcodeSub = 10;
constexpr int kOpcodeFSub = 11;
constexpr int kOpcodeMul = 12;
constexpr int kOpcodeFMul = 13;
constexpr int kOpcodeUDiv = 14;
constexpr int kOpcodeSDiv = 15;
constexpr int kOpcodeFDiv = 16;
constexpr int kOpcodeURem = 17;
constexpr int kOpcodeSRem = 18;
constexpr int kOpcodeFRem = 19;
constexpr int kOpcodeShl = 20;
constexpr int kOpcodeLShr = 21;
constexpr int kOpcodeAShr = 22;
constexpr int kOpcodeAnd = 23;
constexpr int kOpcodeOr = 24;
constexpr int kOpcodeXor = 25;
constexpr int kOpcodeTrunc = 30;
constexpr int kOpcodeZExt = 31;
constexpr int kOpcodeSExt = 32;
constexpr int kOpcodeFPToUI = 33;
constexpr int kOpcodeFPToSI = 34;
constexpr int kOpcodeUIToFP = 35;
constexpr int kOpcodeSIToFP = 36;
constexpr int kOpcodeFPTrunc = 37;
constexpr int kOpcodeFPExt = 38;
constexpr int kOpcodePtrToInt = 39;
constexpr int kOpcodeIntToPtr = 40;
constexpr int kOpcodeBitCast = 41;
constexpr int kOpcodeICmp = 42;
constexpr int kOpcodeFCmp = 43;
constexpr int kOpcodeCall = 45;

constexpr int kIntEq = 32;
constexpr int kIntNe = 33;
constexpr int kIntUgt = 34;
constexpr int kIntUge = 35;
constexpr int kIntUlt = 36;
constexpr int kIntUle = 37;
constexpr int kIntSgt = 38;
constexpr int kIntSge = 39;
constexpr int kIntSlt = 40;
constexpr int kIntSle = 41;

constexpr int kRealOeq = 1;
constexpr int kRealOgt = 2;
constexpr int kRealOge = 3;
constexpr int kRealOlt = 4;
constexpr int kRealOle = 5;
constexpr int kRealOne = 6;
constexpr int kRealUeq = 9;
constexpr int kRealUgt = 10;
constexpr int kRealUge = 11;
constexpr int kRealUlt = 12;
constexpr int kRealUle = 13;
constexpr int kRealUne = 14;

std::string_view trim(std::string_view value)
{
    while (!value.empty() && (value.front() == ' ' || value.front() == '\t' ||
                              value.front() == '\r' || value.front() == '\n'))
        value.remove_prefix(1);
    while (!value.empty() && (value.back() == ' ' || value.back() == '\t' ||
                              value.back() == '\r' || value.back() == '\n'))
        value.remove_suffix(1);
    return value;
}

bool allDigits(std::string_view value)
{
    return !value.empty() && std::all_of(value.begin(), value.end(), [](unsigned char ch) {
        return ch >= '0' && ch <= '9';
    });
}

bool isObservedTableExpression(std::string_view value)
{
    constexpr std::string_view prefix = "__observed_tables[\"0x";
    constexpr std::string_view suffix = "\"]";
    if (!value.starts_with(prefix) || !value.ends_with(suffix) ||
        value.size() <= prefix.size() + suffix.size())
        return false;
    const std::string_view address = value.substr(
        prefix.size(),
        value.size() - prefix.size() - suffix.size()
    );
    return std::all_of(address.begin(), address.end(), [](unsigned char ch) {
        return (ch >= '0' && ch <= '9') ||
            (ch >= 'a' && ch <= 'f') ||
            (ch >= 'A' && ch <= 'F');
    });
}

bool isObservedStringExpression(std::string_view value)
{
    constexpr std::string_view prefix = "__observed_strings[";
    constexpr std::string_view suffix = "]";
    if (!value.starts_with(prefix) || !value.ends_with(suffix) ||
        value.size() <= prefix.size() + suffix.size())
        return false;
    return allDigits(value.substr(
        prefix.size(),
        value.size() - prefix.size() - suffix.size()
    ));
}

std::size_t registerPrefixLength(std::string_view text)
{
    if (text.starts_with("ar_v"))
    {
        std::size_t position = 4;
        const std::size_t digits = position;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9')
            ++position;
        return position == digits ? 0 : position;
    }

    if (text.starts_with("__frames["))
    {
        const std::size_t close = text.find(']', 9);
        if (close == std::string_view::npos || !allDigits(text.substr(9, close - 9)))
            return 0;
        std::size_t position = close + 1;
        if (position + 2 > text.size() || text[position] != '.' ||
            (text[position + 1] != 'v' && text[position + 1] != 'u'))
            return 0;
        position += 2;
        const std::size_t digits = position;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9')
            ++position;
        if (position == digits)
            return 0;
        if (text.substr(position).starts_with(".value"))
            position += 6;
        return position;
    }

    if (text.size() >= 2 && (text.front() == 'v' || text.front() == 'u'))
    {
        std::size_t position = 1;
        while (position < text.size() && text[position] >= '0' && text[position] <= '9')
            ++position;
        if (position == 1)
            return 0;
        if (text.substr(position).starts_with(".value"))
            position += 6;
        return position;
    }
    return 0;
}

bool isRegisterName(std::string_view text)
{
    text = trim(text);
    return registerPrefixLength(text) == text.size();
}

bool hasBalancedOuterParentheses(std::string_view text)
{
    if (text.size() < 2 || text.front() != '(' || text.back() != ')')
        return false;
    int depth = 0;
    char quote = 0;
    bool escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        const char ch = text[i];
        if (quote != 0)
        {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == quote)
                quote = 0;
            continue;
        }
        if (ch == '\'' || ch == '"')
        {
            quote = ch;
            continue;
        }
        if (ch == '(')
            ++depth;
        else if (ch == ')')
        {
            --depth;
            if (depth == 0 && i + 1 != text.size())
                return false;
            if (depth < 0)
                return false;
        }
    }
    return depth == 0 && quote == 0;
}

std::string_view stripOuterParentheses(std::string_view text)
{
    text = trim(text);
    while (hasBalancedOuterParentheses(text))
        text = trim(text.substr(1, text.size() - 2));
    return text;
}

std::optional<std::size_t> topLevelAssignment(std::string_view text)
{
    int parentheses = 0;
    int brackets = 0;
    int braces = 0;
    char quote = 0;
    bool escaped = false;
    for (std::size_t i = 0; i < text.size(); ++i)
    {
        const char ch = text[i];
        if (quote != 0)
        {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == quote)
                quote = 0;
            continue;
        }
        if (ch == '\'' || ch == '"')
        {
            quote = ch;
            continue;
        }
        if (ch == '(') ++parentheses;
        else if (ch == ')') --parentheses;
        else if (ch == '[') ++brackets;
        else if (ch == ']') --brackets;
        else if (ch == '{') ++braces;
        else if (ch == '}') --braces;
        else if (ch == '=' && parentheses == 0 && brackets == 0 && braces == 0)
        {
            const char previous = i == 0 ? '\0' : text[i - 1];
            const char next = i + 1 >= text.size() ? '\0' : text[i + 1];
            if (previous != '=' && previous != '~' && previous != '<' && previous != '>' && next != '=')
                return i;
        }
        if (parentheses < 0 || brackets < 0 || braces < 0)
            return std::nullopt;
    }
    return std::nullopt;
}

std::optional<std::size_t> findTopLevelOperator(std::string_view text, std::string_view operation)
{
    int parentheses = 0;
    int brackets = 0;
    int braces = 0;
    char quote = 0;
    bool escaped = false;
    std::optional<std::size_t> found;
    for (std::size_t i = 0; i + operation.size() <= text.size(); ++i)
    {
        const char ch = text[i];
        if (quote != 0)
        {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == quote)
                quote = 0;
            continue;
        }
        if (ch == '\'' || ch == '"')
        {
            quote = ch;
            continue;
        }
        if (ch == '(') ++parentheses;
        else if (ch == ')') --parentheses;
        else if (ch == '[') ++brackets;
        else if (ch == ']') --brackets;
        else if (ch == '{') ++braces;
        else if (ch == '}') --braces;
        if (parentheses == 0 && brackets == 0 && braces == 0 &&
            text.substr(i, operation.size()) == operation)
            found = i;
    }
    return found;
}

std::optional<double> parseNumber(std::string_view text)
{
    text = trim(text);
    if (text.empty())
        return std::nullopt;
    std::string owned(text);
    char* end = nullptr;
    const double value = std::strtod(owned.c_str(), &end);
    if (end != owned.c_str() + static_cast<std::ptrdiff_t>(owned.size()))
        return std::nullopt;
    return value;
}

std::string llvmDouble(double value)
{
    const std::uint64_t bits = std::bit_cast<std::uint64_t>(value);
    std::ostringstream stream;
    stream << "0x" << std::hex << std::uppercase << std::setw(16) << std::setfill('0') << bits;
    return stream.str();
}

std::string luaDouble(double value)
{
    if (std::isnan(value))
        return "(0 / 0)";
    if (std::isinf(value))
        return std::signbit(value) ? "-math.huge" : "math.huge";
    if (value == 0 && std::signbit(value))
        return "-0.0";

    char buffer[128]{};
    const auto conversion = std::to_chars(
        buffer,
        buffer + sizeof(buffer),
        value,
        std::chars_format::general,
        std::numeric_limits<double>::max_digits10
    );
    if (conversion.ec == std::errc{})
        return std::string(buffer, conversion.ptr);
    std::ostringstream fallback;
    fallback << std::setprecision(std::numeric_limits<double>::max_digits10) << value;
    return fallback.str();
}

class LlvmApi
{
public:
    using ContextCreateFn = OpaqueRef (*)();
    using ContextDisposeFn = void (*)(OpaqueRef);
    using CreateMemoryBufferFn = OpaqueRef (*)(const char*, std::size_t, const char*);
    using ParseIrFn = int (*)(OpaqueRef, OpaqueRef, OpaqueRef*, char**);
    using DisposeMessageFn = void (*)(char*);
    using DisposeModuleFn = void (*)(OpaqueRef);
    using CreatePassOptionsFn = OpaqueRef (*)();
    using DisposePassOptionsFn = void (*)(OpaqueRef);
    using RunPassesFn = OpaqueRef (*)(OpaqueRef, const char*, OpaqueRef, OpaqueRef);
    using GetErrorMessageFn = char* (*)(OpaqueRef);
    using DisposeErrorMessageFn = void (*)(char*);
    using GetNamedFunctionFn = OpaqueRef (*)(OpaqueRef, const char*);
    using GetFirstBasicBlockFn = OpaqueRef (*)(OpaqueRef);
    using GetNextBasicBlockFn = OpaqueRef (*)(OpaqueRef);
    using GetFirstInstructionFn = OpaqueRef (*)(OpaqueRef);
    using GetNextInstructionFn = OpaqueRef (*)(OpaqueRef);
    using IsAValueFn = OpaqueRef (*)(OpaqueRef);
    using GetCalledValueFn = OpaqueRef (*)(OpaqueRef);
    using GetValueNameFn = const char* (*)(OpaqueRef, std::size_t*);
    using GetNumArgOperandsFn = unsigned (*)(OpaqueRef);
    using GetArgOperandFn = OpaqueRef (*)(OpaqueRef, unsigned);
    using ConstIntGetZExtValueFn = unsigned long long (*)(OpaqueRef);
    using ConstIntGetSExtValueFn = long long (*)(OpaqueRef);
    using ConstRealGetDoubleFn = double (*)(OpaqueRef, int*);
    using GetInstructionOpcodeFn = int (*)(OpaqueRef);
    using GetNumOperandsFn = int (*)(OpaqueRef);
    using GetOperandFn = OpaqueRef (*)(OpaqueRef, unsigned);
    using GetPredicateFn = int (*)(OpaqueRef);
    using PrintValueToStringFn = char* (*)(OpaqueRef);

    // LLVM installs process/thread-local cleanup callbacks. Unloading the DLL
    // before process teardown leaves those callbacks pointing at unmapped code,
    // so the library handle intentionally remains loaded for process lifetime.
    ~LlvmApi() = default;

    LlvmApi(const LlvmApi&) = delete;
    LlvmApi& operator=(const LlvmApi&) = delete;

    static std::unique_ptr<LlvmApi> load(std::string& error)
    {
        std::unique_ptr<LlvmApi> api(new LlvmApi);
        if (!api->open(error) || !api->loadFunctions(error))
            return nullptr;
        return api;
    }

    [[nodiscard]] const std::string& libraryPath() const noexcept { return libraryPath_; }

    ContextCreateFn contextCreate{};
    ContextDisposeFn contextDispose{};
    CreateMemoryBufferFn createMemoryBuffer{};
    ParseIrFn parseIr{};
    DisposeMessageFn disposeMessage{};
    DisposeModuleFn disposeModule{};
    CreatePassOptionsFn createPassOptions{};
    DisposePassOptionsFn disposePassOptions{};
    RunPassesFn runPasses{};
    GetErrorMessageFn getErrorMessage{};
    DisposeErrorMessageFn disposeErrorMessage{};
    GetNamedFunctionFn getNamedFunction{};
    GetFirstBasicBlockFn getFirstBasicBlock{};
    GetNextBasicBlockFn getNextBasicBlock{};
    GetFirstInstructionFn getFirstInstruction{};
    GetNextInstructionFn getNextInstruction{};
    IsAValueFn isACallInst{};
    IsAValueFn isAConstantInt{};
    IsAValueFn isAConstantFp{};
    IsAValueFn isAConstantExpr{};
    GetCalledValueFn getCalledValue{};
    GetValueNameFn getValueName{};
    GetNumArgOperandsFn getNumArgOperands{};
    GetArgOperandFn getArgOperand{};
    ConstIntGetZExtValueFn constIntGetZExtValue{};
    ConstIntGetSExtValueFn constIntGetSExtValue{};
    ConstRealGetDoubleFn constRealGetDouble{};
    GetInstructionOpcodeFn getInstructionOpcode{};
    GetInstructionOpcodeFn getConstOpcode{};
    GetNumOperandsFn getNumOperands{};
    GetOperandFn getOperand{};
    GetPredicateFn getICmpPredicate{};
    GetPredicateFn getFCmpPredicate{};
    PrintValueToStringFn printValueToString{};

private:
    LlvmApi() = default;

#ifdef _WIN32
    static std::wstring environment(const wchar_t* name)
    {
        const DWORD length = GetEnvironmentVariableW(name, nullptr, 0);
        if (length == 0)
            return {};
        std::wstring value(length, L'\0');
        const DWORD written = GetEnvironmentVariableW(name, value.data(), length);
        if (written == 0 || written >= length)
            return {};
        value.resize(written);
        return value;
    }

    bool open(std::string& error)
    {
        std::vector<std::filesystem::path> candidates;
        const std::wstring explicitPath = environment(L"CUSTOM_LUAU_LLVM_C");
        if (!explicitPath.empty())
            candidates.emplace_back(explicitPath);

        wchar_t executableBuffer[32768]{};
        const DWORD executableLength = GetModuleFileNameW(nullptr, executableBuffer, 32768);
        if (executableLength != 0 && executableLength < 32768)
            candidates.emplace_back(std::filesystem::path(executableBuffer).parent_path() / "LLVM-C.dll");

        const std::wstring programFiles = environment(L"ProgramFiles");
        if (!programFiles.empty())
        {
            candidates.emplace_back(std::filesystem::path(programFiles) / "LLVM" / "bin" / "LLVM-C.dll");
            static constexpr const wchar_t* editions[] = {
                L"Community", L"Professional", L"Enterprise", L"BuildTools",
            };
            for (const wchar_t* edition : editions)
            {
                const std::filesystem::path llvmRoot =
                    std::filesystem::path(programFiles) / "Microsoft Visual Studio" / "2022" /
                    edition / "VC" / "Tools" / "Llvm";
#if defined(_M_ARM64)
                candidates.emplace_back(llvmRoot / "ARM64" / "bin" / "LLVM-C.dll");
#else
                candidates.emplace_back(llvmRoot / "x64" / "bin" / "LLVM-C.dll");
#endif
                candidates.emplace_back(llvmRoot / "bin" / "LLVM-C.dll");
            }
        }

        for (const std::filesystem::path& candidate : candidates)
        {
            if (candidate.empty())
                continue;
            HMODULE module = LoadLibraryW(candidate.c_str());
            if (!module)
                continue;
            library_ = module;
            libraryPath_ = candidate.string();
            return true;
        }

        HMODULE module = LoadLibraryW(L"LLVM-C.dll");
        if (module)
        {
            library_ = module;
            libraryPath_ = "LLVM-C.dll";
            return true;
        }
        error = "unable to load LLVM-C.dll; install LLVM 19/Visual Studio LLVM tools or set CUSTOM_LUAU_LLVM_C to LLVM-C.dll";
        return false;
    }

    OpaqueRef symbol(const char* name) const
    {
        return reinterpret_cast<OpaqueRef>(GetProcAddress(static_cast<HMODULE>(library_), name));
    }
#else
    bool open(std::string& error)
    {
        const char* explicitPath = std::getenv("CUSTOM_LUAU_LLVM_C");
        static constexpr const char* names[] = {
            "libLLVM.so", "libLLVM-19.so", "libLLVM.so.19", "libLLVM.dylib",
        };
        if (explicitPath && *explicitPath)
        {
            library_ = dlopen(explicitPath, RTLD_NOW | RTLD_LOCAL);
            if (library_)
                libraryPath_ = explicitPath;
        }
        for (const char* name : names)
        {
            if (library_)
                break;
            library_ = dlopen(name, RTLD_NOW | RTLD_LOCAL);
            if (library_)
                libraryPath_ = name;
        }
        if (!library_)
        {
            error = "unable to load libLLVM 19; install LLVM or set CUSTOM_LUAU_LLVM_C";
            return false;
        }
        return true;
    }

    OpaqueRef symbol(const char* name) const { return dlsym(library_, name); }
#endif

    template<typename T>
    bool bind(T& destination, const char* name, std::string& error)
    {
        destination = reinterpret_cast<T>(symbol(name));
        if (destination)
            return true;
        error = "the loaded LLVM C API is missing " + std::string(name);
        return false;
    }

    bool loadFunctions(std::string& error)
    {
#define LOAD_LLVM(member, name) if (!bind(member, name, error)) return false
        LOAD_LLVM(contextCreate, "LLVMContextCreate");
        LOAD_LLVM(contextDispose, "LLVMContextDispose");
        LOAD_LLVM(createMemoryBuffer, "LLVMCreateMemoryBufferWithMemoryRangeCopy");
        LOAD_LLVM(parseIr, "LLVMParseIRInContext");
        LOAD_LLVM(disposeMessage, "LLVMDisposeMessage");
        LOAD_LLVM(disposeModule, "LLVMDisposeModule");
        LOAD_LLVM(createPassOptions, "LLVMCreatePassBuilderOptions");
        LOAD_LLVM(disposePassOptions, "LLVMDisposePassBuilderOptions");
        LOAD_LLVM(runPasses, "LLVMRunPasses");
        LOAD_LLVM(getErrorMessage, "LLVMGetErrorMessage");
        LOAD_LLVM(disposeErrorMessage, "LLVMDisposeErrorMessage");
        LOAD_LLVM(getNamedFunction, "LLVMGetNamedFunction");
        LOAD_LLVM(getFirstBasicBlock, "LLVMGetFirstBasicBlock");
        LOAD_LLVM(getNextBasicBlock, "LLVMGetNextBasicBlock");
        LOAD_LLVM(getFirstInstruction, "LLVMGetFirstInstruction");
        LOAD_LLVM(getNextInstruction, "LLVMGetNextInstruction");
        LOAD_LLVM(isACallInst, "LLVMIsACallInst");
        LOAD_LLVM(isAConstantInt, "LLVMIsAConstantInt");
        LOAD_LLVM(isAConstantFp, "LLVMIsAConstantFP");
        LOAD_LLVM(isAConstantExpr, "LLVMIsAConstantExpr");
        LOAD_LLVM(getCalledValue, "LLVMGetCalledValue");
        LOAD_LLVM(getValueName, "LLVMGetValueName2");
        LOAD_LLVM(getNumArgOperands, "LLVMGetNumArgOperands");
        LOAD_LLVM(getArgOperand, "LLVMGetArgOperand");
        LOAD_LLVM(constIntGetZExtValue, "LLVMConstIntGetZExtValue");
        LOAD_LLVM(constIntGetSExtValue, "LLVMConstIntGetSExtValue");
        LOAD_LLVM(constRealGetDouble, "LLVMConstRealGetDouble");
        LOAD_LLVM(getInstructionOpcode, "LLVMGetInstructionOpcode");
        LOAD_LLVM(getConstOpcode, "LLVMGetConstOpcode");
        LOAD_LLVM(getNumOperands, "LLVMGetNumOperands");
        LOAD_LLVM(getOperand, "LLVMGetOperand");
        LOAD_LLVM(getICmpPredicate, "LLVMGetICmpPredicate");
        LOAD_LLVM(getFCmpPredicate, "LLVMGetFCmpPredicate");
        LOAD_LLVM(printValueToString, "LLVMPrintValueToString");
#undef LOAD_LLVM
        return true;
    }

    OpaqueRef library_{};
    std::string libraryPath_;
};

enum class ValueKind
{
    Word,
    Number,
    Boolean,
    Table,
};

struct LiftedValue
{
    ValueKind kind = ValueKind::Word;
    std::string operand;
    std::optional<std::uint64_t> literalHandle;
    std::optional<std::uint64_t> tableHandle;
};

enum class LiteralKind
{
    String,
    Nil,
    Table,
    ObservedTable,
};

bool isTableLiteral(LiteralKind kind)
{
    return kind == LiteralKind::Table || kind == LiteralKind::ObservedTable;
}

struct LiteralRecord
{
    LiteralKind kind = LiteralKind::String;
    std::string source;
};

struct TableReference
{
    std::string base;
    std::string keyIdentity;
    std::string keySuffix;
};

struct TableSlot
{
    std::string pointer;
    ValueKind kind = ValueKind::Word;
    std::string keySuffix;
    std::uint64_t sequence = 0;
};

struct TableState
{
    std::uint64_t handle = 0;
    std::unordered_map<std::string, TableSlot> slots;
};

struct RegisterSink
{
    std::uint64_t id = 0;
    OpaqueRef value{};
    ValueKind kind = ValueKind::Word;
};

struct TableSink
{
    std::uint64_t id = 0;
    OpaqueRef value{};
    ValueKind kind = ValueKind::Word;
};

struct RenderedValue
{
    std::string text;
    std::optional<std::uint64_t> tableHandle;
};

class TraceBlock
{
public:
    TraceBlock(
        LlvmApi& api,
        LlvmLuauOptimizationStats& stats,
        LlvmLuauOptimizationOptions options,
        std::string functionName = "__cluau_trace",
        std::uint32_t parameterCount = 0
    )
        : api_(api)
        , stats_(stats)
        , options_(options)
        , functionName_(std::move(functionName))
        , parameterCount_(parameterCount)
    {
    }

    [[nodiscard]] std::size_t lineCount() const noexcept { return lineCount_; }
    [[nodiscard]] std::size_t approximateIrSize() noexcept
    {
        const std::streampos position = body_.tellp();
        return position < std::streampos{} ? 0 : static_cast<std::size_t>(position);
    }
    [[nodiscard]] bool empty() const noexcept { return lineCount_ == 0 && assigned_.empty(); }

    void addLine(std::string line)
    {
        ++lineCount_;
        ++stats_.inputLines;
        if (tryLift(line))
        {
            std::size_t pendingValues = assigned_.size();
            for (const auto& [_, table] : tables_)
                pendingValues += table.slots.size();
            if (pendingValues >= 48)
                flushRegion();
            return;
        }
        flushRegion();
        const std::uint64_t id = nextLineId_++;
        lines_.emplace(id, std::move(line));
        body_ << "  call void @__cluau_line(i64 " << id << ")\n";
        const std::string_view stripped = trim(lines_.at(id));
        if (!stripped.empty() && !stripped.starts_with("--"))
            ++stats_.opaqueInstructions;
    }

    bool finish(std::ostream& output, std::string& error)
    {
        flushRegion();
        if (lineCount_ == 0 && body_.str().empty())
            return true;

        std::ostringstream moduleText;
        moduleText
            << "; CustomLuau trace-aware LLVM optimization block\n"
            << "declare i64 @__cluau_input_i64(i64) #0\n"
            << "declare double @__cluau_input_f64(i64) #0\n"
            << "declare i1 @__cluau_input_i1(i64) #0\n"
            << "declare void @__cluau_sink_i64(i64, i64)\n"
            << "declare void @__cluau_sink_f64(i64, double)\n"
            << "declare void @__cluau_sink_i1(i64, i1)\n"
            << "declare void @__cluau_table_sink_i64(i64, i64)\n"
            << "declare void @__cluau_table_sink_f64(i64, double)\n"
            << "declare void @__cluau_table_sink_i1(i64, i1)\n"
            << "declare void @__cluau_flush()\n"
            << "declare void @__cluau_line(i64)\n"
            << "define void @" << functionName_ << '(';
        for (std::uint32_t index = 0; index < parameterCount_; ++index)
        {
            if (index != 0)
                moduleText << ", ";
            moduleText << "i64 %arg" << index + 1;
        }
        moduleText
            << ") {\nentry:\n"
            << body_.str()
            << "  ret void\n}\n"
            << "attributes #0 = { mustprogress nofree nosync nounwind willreturn memory(none) }\n";

        OpaqueRef context = api_.contextCreate();
        if (!context)
        {
            error = "LLVMContextCreate failed";
            return false;
        }
        const std::string ir = moduleText.str();
        OpaqueRef buffer = api_.createMemoryBuffer(ir.data(), ir.size(), "custom-luau-trace.ll");
        OpaqueRef module = nullptr;
        char* parseMessage = nullptr;
        if (!buffer || api_.parseIr(context, buffer, &module, &parseMessage) != 0 || !module)
        {
            error = "LLVM rejected generated trace IR";
            if (parseMessage)
            {
                error += ": ";
                error += parseMessage;
                api_.disposeMessage(parseMessage);
            }
            api_.contextDispose(context);
            return false;
        }

        OpaqueRef passOptions = api_.createPassOptions();
        OpaqueRef passError = api_.runPasses(module, "default<O2>", nullptr, passOptions);
        if (passOptions)
            api_.disposePassOptions(passOptions);
        if (passError)
        {
            char* message = api_.getErrorMessage(passError);
            error = "LLVM O2 pass pipeline failed";
            if (message)
            {
                error += ": ";
                error += message;
                api_.disposeErrorMessage(message);
            }
            api_.disposeModule(module);
            api_.contextDispose(context);
            return false;
        }

        if (functionName_ != "__cluau_trace")
        {
            output << "--!custom-luau-llvm-function " << functionName_ << ' '
                   << parameterCount_ << '\n';
        }
        const bool rendered = renderModule(module, output, error);
        api_.disposeModule(module);
        api_.contextDispose(context);
        if (rendered)
            ++stats_.optimizedBlocks;
        return rendered;
    }

private:
    struct AssignedValue
    {
        LiftedValue value;
        std::uint64_t sequence = 0;
        std::uint64_t sinkId = 0;
        std::string indentation;
    };

    struct DestinationRecord
    {
        std::string name;
        std::string indentation;
    };

    struct TableSinkMeta
    {
        std::uint64_t tableHandle = 0;
        std::string keySuffix;
        ValueKind kind = ValueKind::Word;
    };

    std::string nextValue()
    {
        return "%v" + std::to_string(nextValueId_++);
    }

    std::string nextSlot()
    {
        return "%s" + std::to_string(nextSlotId_++);
    }

    static std::string llvmType(ValueKind kind)
    {
        switch (kind)
        {
        case ValueKind::Number: return "double";
        case ValueKind::Boolean: return "i1";
        case ValueKind::Word:
        case ValueKind::Table: return "i64";
        }
        return "i64";
    }

    LiftedValue input(std::string_view source, ValueKind kind)
    {
        const std::string key = std::to_string(static_cast<int>(kind)) + ":" + std::string(source);
        if (const auto found = inputsByKey_.find(key); found != inputsByKey_.end())
            return found->second;

        const std::uint64_t id = nextInputId_++;
        inputs_.emplace(id, std::string(source));
        LiftedValue value;
        value.kind = kind;
        value.operand = nextValue();
        const char* function = kind == ValueKind::Number
            ? "@__cluau_input_f64"
            : kind == ValueKind::Boolean
                ? "@__cluau_input_i1"
                : "@__cluau_input_i64";
        body_ << "  " << value.operand << " = call " << llvmType(kind) << ' '
              << function << "(i64 " << id << ")\n";
        inputsByKey_.emplace(key, value);
        return value;
    }

    LiftedValue wordLiteral(std::string source, LiteralKind kind, bool unique)
    {
        const std::string cacheKey = std::to_string(static_cast<int>(kind)) + ":" + source;
        if (!unique)
        {
            if (const auto found = literalByKey_.find(cacheKey); found != literalByKey_.end())
            {
                LiftedValue value;
                value.kind = isTableLiteral(kind) ? ValueKind::Table : ValueKind::Word;
                value.operand = std::to_string(found->second);
                value.literalHandle = found->second;
                if (isTableLiteral(kind))
                {
                    value.tableHandle = found->second;
                    tables_.try_emplace(found->second, TableState{found->second, {}});
                }
                return value;
            }
        }

        const std::uint64_t handle = nextLiteralHandle_++;
        literals_.emplace(handle, LiteralRecord{kind, std::move(source)});
        if (!unique)
            literalByKey_.emplace(cacheKey, handle);
        LiftedValue value;
        value.kind = isTableLiteral(kind) ? ValueKind::Table : ValueKind::Word;
        value.operand = std::to_string(handle);
        value.literalHandle = handle;
        if (isTableLiteral(kind))
        {
            value.tableHandle = handle;
            tables_.emplace(handle, TableState{handle, {}});
        }
        return value;
    }

    LiftedValue numberLiteral(double value) const
    {
        return LiftedValue{ValueKind::Number, llvmDouble(value), std::nullopt, std::nullopt};
    }

    LiftedValue booleanLiteral(bool value) const
    {
        return LiftedValue{ValueKind::Boolean, value ? "true" : "false", std::nullopt, std::nullopt};
    }

    LiftedValue binaryNumber(std::string_view opcode, const LiftedValue& left, const LiftedValue& right)
    {
        LiftedValue result;
        result.kind = ValueKind::Number;
        result.operand = nextValue();
        body_ << "  " << result.operand << " = " << opcode << " double "
              << left.operand << ", " << right.operand << "\n";
        return result;
    }

    LiftedValue comparison(std::string_view opcode, std::string_view predicate,
                           const LiftedValue& left, const LiftedValue& right)
    {
        LiftedValue result;
        result.kind = ValueKind::Boolean;
        result.operand = nextValue();
        body_ << "  " << result.operand << " = " << opcode << ' ' << predicate << ' '
              << llvmType(left.kind) << ' ' << left.operand << ", " << right.operand << "\n";
        return result;
    }

    std::optional<TableReference> parseTableReference(std::string_view expression)
    {
        expression = trim(expression);
        const std::size_t baseLength = registerPrefixLength(expression);
        if (baseLength == 0 || baseLength == expression.size())
            return std::nullopt;

        TableReference reference;
        reference.base = std::string(expression.substr(0, baseLength));
        std::string_view suffix = expression.substr(baseLength);
        if (suffix.front() == '.')
        {
            const std::string_view field = suffix.substr(1);
            if (field.empty() || !(std::isalpha(static_cast<unsigned char>(field.front())) || field.front() == '_') ||
                !std::all_of(field.begin() + 1, field.end(), [](unsigned char ch) {
                    return std::isalnum(ch) || ch == '_';
                }))
                return std::nullopt;
            reference.keyIdentity = "field:" + std::string(field);
            reference.keySuffix = std::string(suffix);
            return reference;
        }

        if (suffix.size() < 3 || suffix.front() != '[' || suffix.back() != ']')
            return std::nullopt;
        std::string_view key = stripOuterParentheses(trim(suffix.substr(1, suffix.size() - 2)));
        if (key.empty())
            return std::nullopt;

        if ((key.front() == '"' || key.front() == '\'') && key.size() >= 2 && key.back() == key.front())
        {
            reference.keyIdentity = "string:" + std::string(key);
            reference.keySuffix = "[" + std::string(key) + "]";
            return reference;
        }
        if (const auto numeric = parseNumber(key))
        {
            reference.keyIdentity = "number:" + llvmDouble(*numeric);
            reference.keySuffix = "[" + luaDouble(*numeric) + "]";
            return reference;
        }
        if (isRegisterName(key))
        {
            const auto found = registerValues_.find(std::string(key));
            if (found == registerValues_.end())
                return std::nullopt;
            const LiftedValue& value = found->second;
            if (value.kind == ValueKind::Number)
            {
                // Only literal number operands are accepted as stable table keys.
                if (!value.operand.starts_with("0x"))
                    return std::nullopt;
                reference.keyIdentity = "number:" + value.operand;
                const std::uint64_t bits = std::stoull(value.operand.substr(2), nullptr, 16);
                reference.keySuffix = "[" + luaDouble(std::bit_cast<double>(bits)) + "]";
                return reference;
            }
            if (value.literalHandle)
            {
                const auto literal = literals_.find(*value.literalHandle);
                if (literal != literals_.end() && literal->second.kind == LiteralKind::String)
                {
                    reference.keyIdentity = "string:" + literal->second.source;
                    reference.keySuffix = "[" + literal->second.source + "]";
                    return reference;
                }
            }
        }
        return std::nullopt;
    }

    std::optional<LiftedValue> loadTable(const TableReference& reference)
    {
        const auto base = registerValues_.find(reference.base);
        if (base == registerValues_.end() || !base->second.tableHandle)
            return std::nullopt;
        const auto table = tables_.find(*base->second.tableHandle);
        if (table == tables_.end())
            return std::nullopt;
        const auto slot = table->second.slots.find(reference.keyIdentity);
        if (slot == table->second.slots.end())
            return std::nullopt;

        LiftedValue result;
        result.kind = slot->second.kind;
        result.operand = nextValue();
        body_ << "  " << result.operand << " = load " << llvmType(result.kind)
              << ", ptr " << slot->second.pointer << "\n";
        return result;
    }

    std::optional<LiftedValue> parseExpression(std::string_view expression)
    {
        expression = stripOuterParentheses(expression);
        if (expression.empty())
            return std::nullopt;

        if (isRegisterName(expression))
        {
            const std::string key(expression);
            if (const auto found = registerValues_.find(key); found != registerValues_.end())
                return found->second;
            return input(expression, ValueKind::Word);
        }

        if (const auto tableReference = parseTableReference(expression))
        {
            if (const auto loaded = loadTable(*tableReference))
                return loaded;
        }

        if (expression == "{}" && options_.optimizeTableMemory)
            return wordLiteral("{}", LiteralKind::Table, true);
        if (isObservedTableExpression(expression))
            return wordLiteral(std::string(expression), LiteralKind::ObservedTable, false);
        if (isObservedStringExpression(expression))
            return wordLiteral(std::string(expression), LiteralKind::String, false);
        if (expression == "true")
            return booleanLiteral(true);
        if (expression == "false")
            return booleanLiteral(false);
        if (expression == "nil")
            return wordLiteral("nil", LiteralKind::Nil, false);
        if ((expression.front() == '"' || expression.front() == '\'') &&
            expression.size() >= 2 && expression.back() == expression.front())
            return wordLiteral(std::string(expression), LiteralKind::String, false);
        if (const auto number = parseNumber(expression))
            return numberLiteral(*number);

        if (expression.starts_with("-"))
        {
            if (const auto operand = parseExpression(expression.substr(1));
                operand && operand->kind == ValueKind::Number)
            {
                LiftedValue result;
                result.kind = ValueKind::Number;
                result.operand = nextValue();
                body_ << "  " << result.operand << " = fneg double " << operand->operand << "\n";
                return result;
            }
        }

        struct BinaryOperation
        {
            std::string_view token;
            std::string_view llvmOpcode;
        };
        static constexpr BinaryOperation arithmetic[] = {
            {" + ", "fadd"}, {" - ", "fsub"},
            {" * ", "fmul"}, {" / ", "fdiv"},
        };
        for (const BinaryOperation& operation : arithmetic)
        {
            const auto position = findTopLevelOperator(expression, operation.token);
            if (!position)
                continue;
            const auto left = parseExpression(expression.substr(0, *position));
            const auto right = parseExpression(expression.substr(*position + operation.token.size()));
            if (left && right && left->kind == ValueKind::Number && right->kind == ValueKind::Number)
                return binaryNumber(operation.llvmOpcode, *left, *right);
            return std::nullopt;
        }

        struct ComparisonOperation
        {
            std::string_view token;
            std::string_view floatingPredicate;
            std::string_view integerPredicate;
        };
        static constexpr ComparisonOperation comparisons[] = {
            {" == ", "oeq", "eq"}, {" ~= ", "une", "ne"},
            {" <= ", "ole", "sle"}, {" >= ", "oge", "sge"},
            {" < ", "olt", "slt"}, {" > ", "ogt", "sgt"},
        };
        for (const ComparisonOperation& operation : comparisons)
        {
            const auto position = findTopLevelOperator(expression, operation.token);
            if (!position)
                continue;
            const auto left = parseExpression(expression.substr(0, *position));
            const auto right = parseExpression(expression.substr(*position + operation.token.size()));
            if (!left || !right || left->kind != right->kind)
                return std::nullopt;
            if (left->kind == ValueKind::Number)
                return comparison("fcmp", operation.floatingPredicate, *left, *right);
            if ((operation.token == " == " || operation.token == " ~= ") &&
                (left->kind == ValueKind::Word || left->kind == ValueKind::Table ||
                 left->kind == ValueKind::Boolean))
                return comparison("icmp", operation.integerPredicate, *left, *right);
            return std::nullopt;
        }

        return std::nullopt;
    }

    bool storeTable(const TableReference& reference, const LiftedValue& value)
    {
        if (!options_.optimizeTableMemory)
            return false;
        if (value.kind == ValueKind::Table)
            return false;
        const auto base = registerValues_.find(reference.base);
        if (base == registerValues_.end() || !base->second.tableHandle)
            return false;
        auto table = tables_.find(*base->second.tableHandle);
        if (table == tables_.end())
            return false;

        TableSlot& slot = table->second.slots[reference.keyIdentity];
        if (slot.pointer.empty() || slot.kind != value.kind)
        {
            slot.pointer = nextSlot();
            slot.kind = value.kind;
            body_ << "  " << slot.pointer << " = alloca " << llvmType(value.kind) << "\n";
        }
        body_ << "  store " << llvmType(value.kind) << ' ' << value.operand
              << ", ptr " << slot.pointer << "\n";
        slot.keySuffix = reference.keySuffix;
        slot.sequence = ++assignmentSequence_;
        ++stats_.liftedTableStores;
        return true;
    }

    bool tryLift(std::string_view line)
    {
        const std::string_view stripped = trim(line);
        if (stripped.empty() || stripped.starts_with("--") || stripped.starts_with("local "))
            return false;
        const auto assignment = topLevelAssignment(stripped);
        if (!assignment)
            return false;

        const std::string_view left = trim(stripped.substr(0, *assignment));
        const std::string_view right = trim(stripped.substr(*assignment + 1));
        if (left.empty() || right.empty() || right.find(';') != std::string_view::npos)
            return false;

        const auto value = parseExpression(right);
        if (!value)
            return false;

        if (isRegisterName(left))
        {
            const std::string destination(left);
            const std::size_t indentationLength = line.find_first_not_of(" \t");
            const std::string indentation = indentationLength == std::string_view::npos
                ? std::string{}
                : std::string(line.substr(0, indentationLength));
            registerValues_[destination] = *value;
            AssignedValue& assigned = assigned_[destination];
            assigned.value = *value;
            assigned.sequence = ++assignmentSequence_;
            assigned.indentation = indentation;
            if (assigned.sinkId == 0)
            {
                assigned.sinkId = nextDestinationId_++;
                destinations_.emplace(assigned.sinkId, DestinationRecord{destination, indentation});
            }
            else
                destinations_[assigned.sinkId].indentation = indentation;
            ++stats_.liftedAssignments;
            return true;
        }

        if (const auto table = parseTableReference(left))
            return storeTable(*table, *value);
        return false;
    }

    void flushRegion()
    {
        if (assigned_.empty() && tables_.empty())
        {
            resetRegion();
            return;
        }

        std::vector<std::pair<std::string, AssignedValue*>> ordered;
        ordered.reserve(assigned_.size());
        for (auto& [destination, value] : assigned_)
            ordered.emplace_back(destination, &value);
        std::stable_sort(ordered.begin(), ordered.end(), [](const auto& left, const auto& right) {
            return left.second->sequence < right.second->sequence;
        });

        std::unordered_set<std::uint64_t> liveTables;
        for (const auto& [destination, assigned] : ordered)
        {
            (void)destination;
            const LiftedValue& value = assigned->value;
            const char* sink = value.kind == ValueKind::Number
                ? "@__cluau_sink_f64"
                : value.kind == ValueKind::Boolean
                    ? "@__cluau_sink_i1"
                    : "@__cluau_sink_i64";
            body_ << "  call void " << sink << "(i64 " << assigned->sinkId << ", "
                  << llvmType(value.kind) << ' ' << value.operand << ")\n";
            if (value.tableHandle)
                liveTables.insert(*value.tableHandle);
        }

        for (const std::uint64_t handle : liveTables)
        {
            const auto table = tables_.find(handle);
            if (table == tables_.end())
                continue;
            std::vector<const TableSlot*> slots;
            slots.reserve(table->second.slots.size());
            for (const auto& [key, slot] : table->second.slots)
            {
                (void)key;
                slots.push_back(&slot);
            }
            std::stable_sort(slots.begin(), slots.end(), [](const TableSlot* left, const TableSlot* right) {
                return left->sequence < right->sequence;
            });
            for (const TableSlot* slot : slots)
            {
                const std::uint64_t sinkId = nextTableSinkId_++;
                tableSinks_.emplace(sinkId, TableSinkMeta{handle, slot->keySuffix, slot->kind});
                const std::string loaded = nextValue();
                body_ << "  " << loaded << " = load " << llvmType(slot->kind)
                      << ", ptr " << slot->pointer << "\n";
                const char* sink = slot->kind == ValueKind::Number
                    ? "@__cluau_table_sink_f64"
                    : slot->kind == ValueKind::Boolean
                        ? "@__cluau_table_sink_i1"
                        : "@__cluau_table_sink_i64";
                body_ << "  call void " << sink << "(i64 " << sinkId << ", "
                      << llvmType(slot->kind) << ' ' << loaded << ")\n";
            }
        }
        body_ << "  call void @__cluau_flush()\n";
        resetRegion();
    }

    void resetRegion()
    {
        registerValues_.clear();
        assigned_.clear();
        inputsByKey_.clear();
        tables_.clear();
    }

    std::string valueName(OpaqueRef value) const
    {
        std::size_t length = 0;
        const char* name = api_.getValueName(value, &length);
        return name && length != 0 ? std::string(name, length) : std::string{};
    }

    std::optional<std::uint64_t> constantUnsigned(OpaqueRef value) const
    {
        if (!value || !api_.isAConstantInt(value))
            return std::nullopt;
        return static_cast<std::uint64_t>(api_.constIntGetZExtValue(value));
    }

    std::string printedValue(OpaqueRef value) const
    {
        char* text = api_.printValueToString(value);
        if (!text)
            return {};
        std::string result(text);
        api_.disposeMessage(text);
        return result;
    }

    std::optional<RenderedValue> renderValue(
        OpaqueRef value,
        ValueKind expected,
        std::unordered_set<OpaqueRef>& active,
        std::string& error
    )
    {
        if (!value)
        {
            error = "LLVM produced a null optimized value";
            return std::nullopt;
        }
        if (!active.insert(value).second)
        {
            error = "LLVM optimized value graph contains a cycle";
            return std::nullopt;
        }
        struct ActiveGuard
        {
            std::unordered_set<OpaqueRef>& set;
            OpaqueRef value;
            ~ActiveGuard() { set.erase(value); }
        } guard{active, value};

        if (api_.isAConstantFp(value))
        {
            int losesInfo = 0;
            return RenderedValue{luaDouble(api_.constRealGetDouble(value, &losesInfo)), std::nullopt};
        }
        if (api_.isAConstantInt(value))
        {
            const std::uint64_t bits = api_.constIntGetZExtValue(value);
            if (expected == ValueKind::Boolean)
                return RenderedValue{bits == 0 ? "false" : "true", std::nullopt};
            if (const auto literal = literals_.find(bits); literal != literals_.end())
            {
                if (isTableLiteral(literal->second.kind))
                    return RenderedValue{literal->second.source, bits};
                return RenderedValue{literal->second.source, std::nullopt};
            }
            return RenderedValue{std::to_string(api_.constIntGetSExtValue(value)), std::nullopt};
        }

        const bool constantExpression = api_.isAConstantExpr(value) != nullptr;
        const int opcode = constantExpression
            ? api_.getConstOpcode(value)
            : api_.getInstructionOpcode(value);
        const int operandCount = api_.getNumOperands(value);
        auto operand = [&](unsigned index) -> OpaqueRef {
            return api_.getOperand(value, index);
        };

        if (opcode == kOpcodeCall && api_.isACallInst(value))
        {
            const std::string called = valueName(api_.getCalledValue(value));
            if (called == "__cluau_input_i64" || called == "__cluau_input_f64" ||
                called == "__cluau_input_i1")
            {
                const auto id = constantUnsigned(api_.getArgOperand(value, 0));
                if (id)
                {
                    if (const auto source = inputs_.find(*id); source != inputs_.end())
                        return RenderedValue{source->second, std::nullopt};
                }
            }
        }

        auto renderBinary = [&](std::string_view operation) -> std::optional<RenderedValue> {
            if (operandCount < 2)
                return std::nullopt;
            auto left = renderValue(operand(0), expected, active, error);
            auto right = renderValue(operand(1), expected, active, error);
            if (!left || !right || left->tableHandle || right->tableHandle)
                return std::nullopt;
            return RenderedValue{"(" + left->text + " " + std::string(operation) + " " + right->text + ")", std::nullopt};
        };

        switch (opcode)
        {
        case kOpcodeAdd:
        case kOpcodeFAdd: if (auto valueResult = renderBinary("+")) return valueResult; break;
        case kOpcodeSub:
        case kOpcodeFSub: if (auto valueResult = renderBinary("-")) return valueResult; break;
        case kOpcodeMul:
        case kOpcodeFMul: if (auto valueResult = renderBinary("*")) return valueResult; break;
        case kOpcodeUDiv:
        case kOpcodeSDiv:
        case kOpcodeFDiv: if (auto valueResult = renderBinary("/")) return valueResult; break;
        case kOpcodeURem:
        case kOpcodeSRem:
        case kOpcodeFRem: if (auto valueResult = renderBinary("%")) return valueResult; break;
        case kOpcodeShl: if (auto valueResult = renderBinary("* 2 ^")) return valueResult; break;
        case kOpcodeLShr:
        case kOpcodeAShr: if (auto valueResult = renderBinary("/ 2 ^")) return valueResult; break;
        case kOpcodeAnd: if (auto valueResult = renderBinary("and")) return valueResult; break;
        case kOpcodeOr: if (auto valueResult = renderBinary("or")) return valueResult; break;
        case kOpcodeXor: break;
        case kOpcodeFNeg:
            if (operandCount >= 1)
            {
                auto nested = renderValue(operand(0), expected, active, error);
                if (nested && !nested->tableHandle)
                    return RenderedValue{"(-" + nested->text + ")", std::nullopt};
            }
            break;
        case kOpcodeTrunc:
        case kOpcodeZExt:
        case kOpcodeSExt:
        case kOpcodeFPToUI:
        case kOpcodeFPToSI:
        case kOpcodeUIToFP:
        case kOpcodeSIToFP:
        case kOpcodeFPTrunc:
        case kOpcodeFPExt:
        case kOpcodePtrToInt:
        case kOpcodeIntToPtr:
        case kOpcodeBitCast:
            if (operandCount >= 1)
                return renderValue(operand(0), expected, active, error);
            break;
        case kOpcodeICmp:
        case kOpcodeFCmp:
            if (operandCount >= 2)
            {
                const int predicate = opcode == kOpcodeICmp
                    ? api_.getICmpPredicate(value)
                    : api_.getFCmpPredicate(value);
                std::string_view operation;
                if (opcode == kOpcodeICmp)
                {
                    switch (predicate)
                    {
                    case kIntEq: operation = "=="; break;
                    case kIntNe: operation = "~="; break;
                    case kIntUgt:
                    case kIntSgt: operation = ">"; break;
                    case kIntUge:
                    case kIntSge: operation = ">="; break;
                    case kIntUlt:
                    case kIntSlt: operation = "<"; break;
                    case kIntUle:
                    case kIntSle: operation = "<="; break;
                    }
                }
                else
                {
                    switch (predicate)
                    {
                    case kRealOeq:
                    case kRealUeq: operation = "=="; break;
                    case kRealOne:
                    case kRealUne: operation = "~="; break;
                    case kRealOgt:
                    case kRealUgt: operation = ">"; break;
                    case kRealOge:
                    case kRealUge: operation = ">="; break;
                    case kRealOlt:
                    case kRealUlt: operation = "<"; break;
                    case kRealOle:
                    case kRealUle: operation = "<="; break;
                    }
                }
                if (!operation.empty())
                {
                    auto left = renderValue(operand(0), opcode == kOpcodeFCmp ? ValueKind::Number : ValueKind::Word, active, error);
                    auto right = renderValue(operand(1), opcode == kOpcodeFCmp ? ValueKind::Number : ValueKind::Word, active, error);
                    if (left && right && !left->tableHandle && !right->tableHandle)
                        return RenderedValue{"(" + left->text + " " + std::string(operation) + " " + right->text + ")", std::nullopt};
                }
            }
            break;
        default:
            break;
        }

        error = "cannot lower optimized LLVM value back to Luau: " + printedValue(value);
        return std::nullopt;
    }

    static void writeMultipleAssignment(
        std::ostream& output,
        std::span<const std::string> destinations,
        std::span<const std::string> expressions,
        std::string_view indentation
    )
    {
        if (destinations.empty())
            return;
        output << indentation;
        for (std::size_t i = 0; i < destinations.size(); ++i)
        {
            if (i != 0) output << ", ";
            output << destinations[i];
        }
        output << " = ";
        for (std::size_t i = 0; i < expressions.size(); ++i)
        {
            if (i != 0) output << ", ";
            output << expressions[i];
        }
        output << '\n';
    }

    static void writeMultipleAssignmentsInBatches(
        std::ostream& output,
        std::span<const std::string> destinations,
        std::span<const std::string> expressions,
        std::string_view indentation
    )
    {
        constexpr std::size_t maxAssignmentWidth = 64;
        for (std::size_t offset = 0; offset < destinations.size(); offset += maxAssignmentWidth)
        {
            const std::size_t count = std::min(maxAssignmentWidth, destinations.size() - offset);
            writeMultipleAssignment(
                output,
                destinations.subspan(offset, count),
                expressions.subspan(offset, count),
                indentation
            );
        }
    }

    bool flushRendered(
        std::vector<RegisterSink>& registers,
        std::vector<TableSink>& tableValues,
        std::ostream& output,
        std::string& error
    )
    {
        if (registers.empty() && tableValues.empty())
            return true;

        struct ReadyRegister
        {
            std::string destination;
            std::string indentation;
            RenderedValue value;
        };
        std::vector<ReadyRegister> ready;
        ready.reserve(registers.size());
        for (const RegisterSink& sink : registers)
        {
            const auto destination = destinations_.find(sink.id);
            if (destination == destinations_.end())
            {
                error = "LLVM returned an unknown Luau destination id";
                return false;
            }
            std::unordered_set<OpaqueRef> active;
            auto rendered = renderValue(sink.value, sink.kind, active, error);
            if (!rendered)
                return false;
            ready.push_back({destination->second.name, destination->second.indentation, std::move(*rendered)});
        }

        struct CanonicalTable
        {
            std::string destination;
            std::string indentation;
            std::size_t scratchIndex = 0;
        };
        std::unordered_map<std::uint64_t, CanonicalTable> tableCanonical;
        const std::string indentation = ready.empty() ? std::string{} : ready.front().indentation;

        struct ReadyTableSlot
        {
            std::uint64_t tableHandle = 0;
            std::string keySuffix;
            RenderedValue value;
        };
        std::vector<ReadyTableSlot> readySlots;
        readySlots.reserve(tableValues.size());
        for (const TableSink& sink : tableValues)
        {
            const auto metadata = tableSinks_.find(sink.id);
            if (metadata == tableSinks_.end())
            {
                error = "LLVM returned an unknown table-slot sink id";
                return false;
            }
            std::unordered_set<OpaqueRef> active;
            auto rendered = renderValue(sink.value, sink.kind, active, error);
            if (!rendered || rendered->tableHandle)
                return false;
            readySlots.push_back({
                metadata->second.tableHandle,
                metadata->second.keySuffix,
                std::move(*rendered),
            });
        }

        const bool hasTable = std::any_of(ready.begin(), ready.end(), [](const ReadyRegister& item) {
            return item.value.tableHandle.has_value();
        });
        if (!hasTable && !readySlots.empty())
        {
            error = "optimized table slots have no table-address register";
            return false;
        }
        constexpr std::size_t maxDirectAssignmentWidth = 64;
        if (!hasTable && ready.size() <= maxDirectAssignmentWidth)
        {
            std::vector<std::string> destinations;
            std::vector<std::string> expressions;
            destinations.reserve(ready.size());
            expressions.reserve(ready.size());
            for (ReadyRegister& item : ready)
            {
                destinations.push_back(std::move(item.destination));
                expressions.push_back(std::move(item.value.text));
            }
            writeMultipleAssignment(output, destinations, expressions, indentation);
            stats_.emittedAssignments += destinations.size();
            registers.clear();
            tableValues.clear();
            return true;
        }

        // Evaluate every optimized expression before writing any original
        // register. This preserves old-register SSA values even when a table
        // constructor overwrites the same register that another result reads.
        std::vector<std::string> scratchExpressions;
        std::unordered_map<std::size_t, std::size_t> readyScratch;
        std::vector<std::uint64_t> tableOrder;
        for (std::size_t index = 0; index < ready.size(); ++index)
        {
            ReadyRegister& item = ready[index];
            if (!item.value.tableHandle)
            {
                scratchExpressions.push_back(item.value.text);
                readyScratch.emplace(index, scratchExpressions.size());
                continue;
            }
            const std::uint64_t handle = *item.value.tableHandle;
            const auto [iterator, inserted] = tableCanonical.emplace(
                handle,
                CanonicalTable{item.destination, item.indentation, 0}
            );
            if (inserted)
            {
                scratchExpressions.push_back(item.value.text);
                iterator->second.scratchIndex = scratchExpressions.size();
                tableOrder.push_back(handle);
            }
        }

        std::vector<std::size_t> slotScratch;
        slotScratch.reserve(readySlots.size());
        for (const ReadyTableSlot& slot : readySlots)
        {
            if (!tableCanonical.contains(slot.tableHandle))
            {
                error = "optimized table slot lost its table-address destination";
                return false;
            }
            scratchExpressions.push_back(slot.value.text);
            slotScratch.push_back(scratchExpressions.size());
        }

        if (scratchExpressions.size() > 64)
        {
            error = "LLVM lowering exceeded the scoped scratch-local limit";
            return false;
        }

        const std::string inner = indentation + "    ";
        std::vector<std::string> scratchNames;
        scratchNames.reserve(scratchExpressions.size());
        for (std::size_t index = 0; index < scratchExpressions.size(); ++index)
            scratchNames.push_back("__llvm_value_" + std::to_string(index + 1));

        output << indentation << "do\n";
        if (!scratchNames.empty())
        {
            output << inner << "local ";
            for (std::size_t index = 0; index < scratchNames.size(); ++index)
            {
                if (index != 0) output << ", ";
                output << scratchNames[index];
            }
            output << " = ";
            for (std::size_t index = 0; index < scratchExpressions.size(); ++index)
            {
                if (index != 0) output << ", ";
                output << scratchExpressions[index];
            }
            output << '\n';
        }

        std::vector<std::string> canonicalDestinations;
        std::vector<std::string> canonicalExpressions;
        canonicalDestinations.reserve(tableCanonical.size());
        canonicalExpressions.reserve(tableCanonical.size());
        for (const std::uint64_t handle : tableOrder)
        {
            const CanonicalTable& canonical = tableCanonical.at(handle);
            canonicalDestinations.push_back(canonical.destination);
            canonicalExpressions.push_back(scratchNames[canonical.scratchIndex - 1]);
        }
        writeMultipleAssignmentsInBatches(
            output,
            canonicalDestinations,
            canonicalExpressions,
            inner
        );

        std::vector<std::string> finalDestinations;
        std::vector<std::string> finalExpressions;
        for (std::size_t index = 0; index < ready.size(); ++index)
        {
            ReadyRegister& item = ready[index];
            if (!item.value.tableHandle)
            {
                finalDestinations.push_back(item.destination);
                finalExpressions.push_back(scratchNames[readyScratch.at(index) - 1]);
                continue;
            }
            const CanonicalTable& canonical = tableCanonical.at(*item.value.tableHandle);
            if (item.destination != canonical.destination)
            {
                finalDestinations.push_back(item.destination);
                finalExpressions.push_back(canonical.destination);
            }
        }
        for (std::size_t index = 0; index < readySlots.size(); ++index)
        {
            const ReadyTableSlot& slot = readySlots[index];
            const CanonicalTable& canonical = tableCanonical.at(slot.tableHandle);
            finalDestinations.push_back(canonical.destination + slot.keySuffix);
            finalExpressions.push_back(scratchNames[slotScratch[index] - 1]);
        }
        writeMultipleAssignmentsInBatches(
            output,
            finalDestinations,
            finalExpressions,
            inner
        );
        output << indentation << "end\n";
        stats_.emittedAssignments += ready.size() + readySlots.size();

        registers.clear();
        tableValues.clear();
        return true;
    }

    bool renderModule(OpaqueRef module, std::ostream& output, std::string& error)
    {
        OpaqueRef function = api_.getNamedFunction(module, functionName_.c_str());
        if (!function)
        {
            error = "LLVM optimization removed the trace function";
            return false;
        }

        std::vector<RegisterSink> registerSinks;
        std::vector<TableSink> tableSinks;
        for (OpaqueRef block = api_.getFirstBasicBlock(function); block;
             block = api_.getNextBasicBlock(block))
        {
            for (OpaqueRef instruction = api_.getFirstInstruction(block); instruction;
                 instruction = api_.getNextInstruction(instruction))
            {
                if (!api_.isACallInst(instruction))
                    continue;
                const std::string called = valueName(api_.getCalledValue(instruction));
                if (called == "__cluau_sink_i64" || called == "__cluau_sink_f64" ||
                    called == "__cluau_sink_i1")
                {
                    const auto id = constantUnsigned(api_.getArgOperand(instruction, 0));
                    if (!id)
                    {
                        error = "LLVM changed a Luau destination identifier into a nonconstant";
                        return false;
                    }
                    const ValueKind kind = called.ends_with("f64")
                        ? ValueKind::Number
                        : called.ends_with("i1") ? ValueKind::Boolean : ValueKind::Word;
                    registerSinks.push_back({*id, api_.getArgOperand(instruction, 1), kind});
                    continue;
                }
                if (called == "__cluau_table_sink_i64" || called == "__cluau_table_sink_f64" ||
                    called == "__cluau_table_sink_i1")
                {
                    const auto id = constantUnsigned(api_.getArgOperand(instruction, 0));
                    if (!id)
                    {
                        error = "LLVM changed a table-slot identifier into a nonconstant";
                        return false;
                    }
                    const ValueKind kind = called.ends_with("f64")
                        ? ValueKind::Number
                        : called.ends_with("i1") ? ValueKind::Boolean : ValueKind::Word;
                    tableSinks.push_back({*id, api_.getArgOperand(instruction, 1), kind});
                    continue;
                }
                if (called == "__cluau_flush")
                {
                    if (!flushRendered(registerSinks, tableSinks, output, error))
                        return false;
                    continue;
                }
                if (called == "__cluau_line")
                {
                    if (!flushRendered(registerSinks, tableSinks, output, error))
                        return false;
                    const auto id = constantUnsigned(api_.getArgOperand(instruction, 0));
                    if (!id)
                    {
                        error = "LLVM changed an opaque Luau instruction identifier into a nonconstant";
                        return false;
                    }
                    const auto line = lines_.find(*id);
                    if (line == lines_.end())
                    {
                        error = "LLVM returned an unknown opaque Luau instruction id";
                        return false;
                    }
                    output << line->second << '\n';
                }
            }
        }
        return flushRendered(registerSinks, tableSinks, output, error);
    }

    LlvmApi& api_;
    LlvmLuauOptimizationStats& stats_;
    LlvmLuauOptimizationOptions options_;
    std::string functionName_;
    std::uint32_t parameterCount_ = 0;
    std::ostringstream body_;
    std::size_t lineCount_ = 0;
    std::uint64_t nextValueId_ = 1;
    std::uint64_t nextSlotId_ = 1;
    std::uint64_t nextInputId_ = 1;
    std::uint64_t nextDestinationId_ = 1;
    std::uint64_t nextTableSinkId_ = 1;
    std::uint64_t nextLineId_ = 1;
    std::uint64_t nextLiteralHandle_ = 4'000'000'000'000'000'000ull;
    std::uint64_t assignmentSequence_ = 0;
    std::unordered_map<std::string, LiftedValue> registerValues_;
    std::unordered_map<std::string, AssignedValue> assigned_;
    std::unordered_map<std::string, LiftedValue> inputsByKey_;
    std::unordered_map<std::uint64_t, std::string> inputs_;
    std::unordered_map<std::uint64_t, DestinationRecord> destinations_;
    std::unordered_map<std::uint64_t, LiteralRecord> literals_;
    std::unordered_map<std::string, std::uint64_t> literalByKey_;
    std::unordered_map<std::uint64_t, TableState> tables_;
    std::unordered_map<std::uint64_t, TableSinkMeta> tableSinks_;
    std::unordered_map<std::uint64_t, std::string> lines_;
};

class OptimizerEngine
{
public:
    static std::unique_ptr<OptimizerEngine> create(std::string& error)
    {
        static std::mutex loadMutex;
        static LlvmApi* processApi = nullptr;
        static std::string processError;
        std::lock_guard lock(loadMutex);
        if (!processApi && processError.empty())
        {
            std::unique_ptr<LlvmApi> loaded = LlvmApi::load(processError);
            if (loaded)
                processApi = loaded.release();
        }
        if (!processApi)
        {
            error = processError;
            return nullptr;
        }
        return std::unique_ptr<OptimizerEngine>(new OptimizerEngine(processApi));
    }

    [[nodiscard]] const std::string& libraryPath() const noexcept { return api_->libraryPath(); }

    bool run(
        std::istream& input,
        std::ostream& output,
        LlvmLuauOptimizationStats& stats,
        const std::function<bool()>& cancellationRequested,
        std::string& error,
        bool& cancelled,
        LlvmLuauOptimizationOptions options
    )
    {
        constexpr std::size_t maxLinesPerBlock = 4096;
        constexpr std::size_t maxIrBytesPerBlock = 4u * 1024u * 1024u;
        constexpr std::uint64_t progressInterval = 100'000;
        std::uint64_t nextProgress = progressInterval;
        if (options.progressCallback)
            options.progressCallback("running LLVM O2 trace blocks", 0, 0);
        std::string functionName = "__cluau_trace";
        std::uint32_t parameterCount = 0;
        auto makeBlock = [&] {
            return std::make_unique<TraceBlock>(
                *api_, stats, options, functionName, parameterCount);
        };
        std::unique_ptr<TraceBlock> block = makeBlock();
        std::string line;
        while (std::getline(input, line))
        {
            if (cancellationRequested && cancellationRequested())
            {
                cancelled = true;
                error = "LLVM optimization cancelled";
                return false;
            }
            if (!line.empty() && line.back() == '\r')
                line.pop_back();

            constexpr std::string_view functionMarker =
                "--!custom-luau-llvm-function ";
            if (std::string_view(line).starts_with(functionMarker))
            {
                if (!block->finish(output, error))
                    return false;
                std::string_view descriptor = trim(
                    std::string_view(line).substr(functionMarker.size()));
                const std::size_t separator = descriptor.find(' ');
                if (separator == std::string_view::npos)
                {
                    error = "invalid internal LLVM function-boundary marker";
                    return false;
                }
                const std::string_view name = descriptor.substr(0, separator);
                const std::string_view parameters = trim(descriptor.substr(separator + 1));
                const bool validName = !name.empty() &&
                    (std::isalpha(static_cast<unsigned char>(name.front())) ||
                        name.front() == '_') &&
                    std::all_of(name.begin(), name.end(), [](unsigned char ch) {
                        return std::isalnum(ch) || ch == '_';
                    });
                std::uint32_t parsedParameters = 0;
                const auto [end, parseError] = std::from_chars(
                    parameters.data(),
                    parameters.data() + parameters.size(),
                    parsedParameters
                );
                if (!validName || parameters.empty() || parseError != std::errc{} ||
                    end != parameters.data() + parameters.size() || parsedParameters > 255)
                {
                    error = "invalid internal LLVM function-boundary descriptor";
                    return false;
                }
                functionName.assign(name);
                parameterCount = parsedParameters;
                block = makeBlock();
                continue;
            }

            block->addLine(std::move(line));
            line.clear();
            if (block->lineCount() >= maxLinesPerBlock ||
                block->approximateIrSize() >= maxIrBytesPerBlock)
            {
                if (!block->finish(output, error))
                    return false;
                if (options.progressCallback && stats.inputLines >= nextProgress)
                {
                    options.progressCallback(
                        "running LLVM O2 trace blocks",
                        stats.inputLines,
                        0
                    );
                    nextProgress = stats.inputLines + progressInterval;
                }
                block = makeBlock();
            }
        }
        if (!input.eof())
        {
            error = "failed while reading Luau assembly for LLVM optimization";
            return false;
        }
        if (!block->finish(output, error))
            return false;
        if (options.progressCallback)
            options.progressCallback(
                "running LLVM O2 trace blocks",
                stats.inputLines,
                stats.inputLines
            );
        output.flush();
        if (!output)
        {
            error = "failed while writing LLVM-optimized Luau assembly";
            return false;
        }
        return true;
    }

private:
    explicit OptimizerEngine(LlvmApi* api)
        : api_(api)
    {
    }

    LlvmApi* api_ = nullptr;
};
} // namespace

LlvmLuauOptimizationResult optimizeLuauAssemblyWithLlvm(
    std::string_view source,
    const std::function<bool()>& cancellationRequested,
    LlvmLuauOptimizationOptions options
)
{
    LlvmLuauOptimizationResult result;
    std::string loadError;
    std::unique_ptr<OptimizerEngine> engine = OptimizerEngine::create(loadError);
    if (!engine)
    {
        result.error = std::move(loadError);
        return result;
    }
    result.llvmLibrary = engine->libraryPath();

    std::istringstream input{std::string(source)};
    std::ostringstream output;
    if (!engine->run(
            input,
            output,
            result.stats,
            cancellationRequested,
            result.error,
            result.cancelled,
            options
        ))
        return result;

    result.source = output.str();
    result.ok = true;
    return result;
}

LlvmLuauOptimizationResult optimizeLuauAssemblyFileWithLlvm(
    const std::filesystem::path& inputPath,
    const std::filesystem::path& outputPath,
    const std::function<bool()>& cancellationRequested,
    LlvmLuauOptimizationOptions options
)
{
    LlvmLuauOptimizationResult result;
    std::error_code pathError;
    if (std::filesystem::equivalent(inputPath, outputPath, pathError) && !pathError)
    {
        result.error = "LLVM optimizer input and output paths must be different";
        return result;
    }

    std::string loadError;
    std::unique_ptr<OptimizerEngine> engine = OptimizerEngine::create(loadError);
    if (!engine)
    {
        result.error = std::move(loadError);
        return result;
    }
    result.llvmLibrary = engine->libraryPath();

    std::ifstream input(inputPath, std::ios::binary);
    if (!input)
    {
        result.error = "unable to open Luau assembly for LLVM optimization: " + inputPath.string();
        return result;
    }
    if (!outputPath.parent_path().empty())
    {
        std::error_code directoryError;
        std::filesystem::create_directories(outputPath.parent_path(), directoryError);
        if (directoryError)
        {
            result.error = "unable to create LLVM optimizer output directory: " + directoryError.message();
            return result;
        }
    }
    std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
    if (!output)
    {
        result.error = "unable to create LLVM-optimized Luau assembly: " + outputPath.string();
        return result;
    }

    if (!engine->run(
            input,
            output,
            result.stats,
            cancellationRequested,
            result.error,
            result.cancelled,
            options
        ))
    {
        output.close();
        std::error_code ignored;
        std::filesystem::remove(outputPath, ignored);
        return result;
    }
    result.ok = true;
    return result;
}
