param(
    [Parameter(Mandatory = $true)]
    [string]$Executable
)

$ErrorActionPreference = "Stop"
$exe = (Resolve-Path $Executable).Path
$fixture = (Resolve-Path (Join-Path $PSScriptRoot "..\tests\fixtures\advanced.lua")).Path
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("custom-luau-advanced-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $temp | Out-Null

try {
    Push-Location $temp
    try {
        # Full-stream live decompilation. The final pass runs even though this
        # fixture normally completes before the first 15-second periodic pass.
        $savedPreference = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            $instrumentOutput = & $exe --symbolize "[false,false,false,false,2000,10000,0,false,0,false,0,0,true,false]" $fixture 2>&1
            $instrumentExitCode = $LASTEXITCODE
        }
        finally {
            $ErrorActionPreference = $savedPreference
        }
        if ($instrumentExitCode -ne 0) {
            throw "advanced.lua symbolization/decompilation exited with $instrumentExitCode`n$($instrumentOutput -join "`n")"
        }

        $decompiled = Join-Path $temp "decompiled.lua"
        if (-not (Test-Path -LiteralPath $decompiled)) {
            throw "advanced.lua regression did not create decompiled.lua"
        }

        $source = Get-Content -LiteralPath $decompiled -Raw
        if ($source -notmatch '\Alocal __frames = \{\}') {
            throw "full live decompile does not begin with the cumulative frame state"
        }
        if ($source -match '__decompiled_slice_') {
            throw "non-segmented full output still contains segmented slice helpers"
        }
        if ($source -match 'FULL EXECUTION-COVERAGE APPENDIX|COMPLETE RUNTIME-CALL APPENDIX') {
            throw "non-segmented full output still contains report appendices"
        }
        if ($source -match '(?m)^\s*-- sequence') {
            throw "non-segmented full output still contains per-instruction comments"
        }
        if ($source -notmatch '--\[\[return\]\]') {
            throw "full stream did not symbolize ignored return instructions"
        }
        if ($source -match '(?m)^\s*return(?:\s|$)') {
            throw "an active return can still unwind the cumulative full stream"
        }
        if ($source -notmatch '(?m)^-- symbolize: STRING_CONCAT_SYMBOLIZATION') {
            throw "full stream omitted direct CONCAT symbolization comments"
        }
        if ($source -match '(?m)^if false then print\(') {
            throw "full stream still contains a synthetic disabled print"
        }
        $nonReturnComments = [regex]::Matches(
            $source,
            '(?m)^\s*--(?!\[\[return\]\]| symbolize:)'
        ).Count
        if ($nonReturnComments -ne 0) {
            throw "full stream contains $nonReturnComments non-return comment line(s)"
        }

        $savedPreference = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        try {
            $parseOutput = & $exe --disassemble $decompiled 2>&1
            $parseExitCode = $LASTEXITCODE
        }
        finally {
            $ErrorActionPreference = $savedPreference
        }
        if ($parseExitCode -ne 0) {
            throw "generated cumulative decompiled.lua is not valid Luau (exit $parseExitCode)`n$($parseOutput -join "`n")"
        }
    }
    finally {
        Pop-Location
    }

    Write-Host "advanced.lua full-stream regression passed: cumulative, clean, return-neutralized, and valid Luau."
}
finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
