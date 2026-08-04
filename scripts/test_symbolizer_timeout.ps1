param(
    [string]$Executable = "",
    [switch]$KeepTrace
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$fixture = Join-Path $root "tests\fixtures\timeout.luau"

if (-not $Executable) {
    $candidates = @(
        (Join-Path $root "out\build\vs2022-x64\Release\custom-luau.exe"),
        (Join-Path $root "out\build\windows-ninja\custom-luau.exe")
    )

    $Executable = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
    if (-not $Executable) {
        throw "custom-luau.exe was not found; pass -Executable with the built executable path"
    }
}

$exe = (Resolve-Path $Executable).Path
$trace = Join-Path ([System.IO.Path]::GetTempPath()) "custom-luau-symbolizer-timeout-$PID.txt"

try {
    & $exe --symbolize --timeout 0.1 --symbolize-output $trace `
        --symbolize-max-events 32 $fixture

    if ($LASTEXITCODE -ne 124) {
        throw "expected timeout exit code 124, got $LASTEXITCODE"
    }

    if (-not (Test-Path $trace)) {
        throw "symbolizer did not create the timeout trace: $trace"
    }

    $content = Get-Content -Raw -LiteralPath $trace
    $required = @(
        'format_version: 13',
        'timeout_seconds: 0.1',
        '=== trace summary ===',
        'timed_out: true',
        'callback_failed: false',
        'symbolization timeout exceeded'
    )

    foreach ($text in $required) {
        if (-not $content.Contains($text)) {
            throw "timeout trace is missing required text: $text"
        }
    }

    Write-Host "Symbolizer timeout regression passed."
    Write-Host "Trace: $trace"
}
finally {
    if (-not $KeepTrace -and (Test-Path $trace)) {
        Remove-Item -Force -LiteralPath $trace
    }
}
