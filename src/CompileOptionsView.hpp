#pragma once

#include "CompileSettings.hpp"

#include "Luau/Compiler.h"

#include <string>
#include <vector>

// Borrows `settings` and owns the null-terminated arrays that
// Luau::CompileOptions points at, which the settings object cannot supply
// directly. Both must outlive any compile that uses options().
class CompileOptionsView
{
public:
    explicit CompileOptionsView(const CompileSettings& settings)
        : mutableGlobals_(terminate(settings.mutableGlobals))
        , userdataTypes_(terminate(settings.userdataTypes))
        , disabledBuiltins_(terminate(settings.disabledBuiltins))
    {
        options_.optimizationLevel = settings.optimizationLevel;
        options_.debugLevel = settings.debugLevel;
        options_.typeInfoLevel = settings.typeInfoLevel;
        options_.coverageLevel = settings.coverageLevel;
        options_.vectorPrecision = settings.vectorPrecision;

        // Luau reads these as optional C strings, so an unset knob has to stay
        // null rather than become an empty name it would try to match.
        options_.vectorLib = settings.vectorLib.empty() ? nullptr : settings.vectorLib.c_str();
        options_.vectorCtor = settings.vectorCtor.empty() ? nullptr : settings.vectorCtor.c_str();
        options_.vectorType = settings.vectorType.empty() ? nullptr : settings.vectorType.c_str();

        options_.mutableGlobals = mutableGlobals_.size() > 1 ? mutableGlobals_.data() : nullptr;
        options_.userdataTypes = userdataTypes_.size() > 1 ? userdataTypes_.data() : nullptr;
        options_.disabledBuiltins = disabledBuiltins_.size() > 1 ? disabledBuiltins_.data() : nullptr;
    }

    CompileOptionsView(const CompileOptionsView&) = delete;
    CompileOptionsView& operator=(const CompileOptionsView&) = delete;

    [[nodiscard]] Luau::CompileOptions& options() noexcept { return options_; }
    [[nodiscard]] const Luau::CompileOptions& options() const noexcept { return options_; }

private:
    static std::vector<const char*> terminate(const std::vector<std::string>& values)
    {
        std::vector<const char*> pointers;
        pointers.reserve(values.size() + 1);
        for (const std::string& value : values)
            pointers.push_back(value.c_str());
        pointers.push_back(nullptr);
        return pointers;
    }

    std::vector<const char*> mutableGlobals_;
    std::vector<const char*> userdataTypes_;
    std::vector<const char*> disabledBuiltins_;
    Luau::CompileOptions options_{};
};
