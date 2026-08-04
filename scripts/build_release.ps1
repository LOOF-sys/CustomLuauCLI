$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot

Push-Location $ProjectRoot
try {
    cmake --preset vs2022-x64
    cmake --build --preset vs2022-release --parallel
    Write-Host "Built: out\build\vs2022-x64\Release\custom-luau.exe"
}
finally {
    Pop-Location
}
