param(
    [string]$Tag = "0.731"
)

$ErrorActionPreference = "Stop"
$ProjectRoot = Split-Path -Parent $PSScriptRoot
$Destination = Join-Path $ProjectRoot "third_party\luau"

if (Test-Path $Destination) {
    throw "Luau already exists at $Destination. Remove it first to replace the checkout."
}

git clone --depth 1 --branch $Tag https://github.com/luau-lang/luau.git $Destination
Write-Host "Luau $Tag was cloned to $Destination"
Write-Host "CMake will now use this editable source tree automatically."
