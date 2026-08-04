param(
    [Parameter(Mandatory = $true)]
    [string]$Executable,
    [switch]$KeepArtifacts
)

$ErrorActionPreference = "Stop"
$exe = (Resolve-Path $Executable).Path
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("custom-luau-lineage-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $temp | Out-Null

function Assert-Contains([string]$Content, [string]$Needle, [string]$Label) {
    if (-not $Content.Contains($Needle)) {
        throw "$Label is missing required text: $Needle"
    }
}

function Invoke-TextTrace([string]$Tuple, [string]$Script, [string]$Destination) {
    Remove-Item -LiteralPath (Join-Path $temp "symbolization.txt") -Force -ErrorAction SilentlyContinue
    & $exe --symbolize $Tuple -O0 -g2 $Script
    if ($LASTEXITCODE -ne 0) {
        throw "symbolization exited with $LASTEXITCODE for tuple $Tuple"
    }
    $generated = Join-Path $temp "symbolization.txt"
    if (-not (Test-Path -LiteralPath $generated)) {
        throw "symbolization.txt was not generated"
    }
    Move-Item -LiteralPath $generated -Destination $Destination -Force
}

try {
    $fixture = Join-Path $temp "lineage.luau"
    $fixtureSource = @'
local vregs = {}
vregs[124] = math.floor(77.9)
local left = vregs[124]
local right = 5
local total = left + right
analysisResult = total
print(total)
'@
    [System.IO.File]::WriteAllText(
        $fixture,
        $fixtureSource,
        [System.Text.UTF8Encoding]::new($false)
    )

    Push-Location $temp
    try {
        $compactPath = Join-Path $temp "compact.txt"
        Invoke-TextTrace "[false,false,false,false,100,1000,0,false,0,false,0,1000000,false]" $fixture $compactPath
        $compact = Get-Content -LiteralPath $compactPath -Raw
        Assert-Contains $compact "=== trace summary ===" "compact trace"
        Assert-Contains $compact "DIRECT_TRANSFER" "compact trace"

        $contextPath = Join-Path $temp "context.txt"
        Invoke-TextTrace "[true,false,true,false,100,1000,0,false,0,true,80,1000000,false]" $fixture $contextPath
        $context = Get-Content -LiteralPath $contextPath -Raw
        Assert-Contains $context "pair_symbolize: true" "context trace"
        Assert-Contains $context "context:" "context trace"
        Assert-Contains $context "frames:" "context trace"
        Assert-Contains $context "raw_stack:" "context trace"
        Assert-Contains $context "recent_instructions:" "context trace"

        $impurePath = Join-Path $temp "allow-impure.txt"
        Invoke-TextTrace "[false,false,false,true,100,1000,0,false,0,false,0,1000000,false]" $fixture $impurePath
        $impure = Get-Content -LiteralPath $impurePath -Raw
        Assert-Contains $impure "require_pure_transfers: false" "allow-impure trace"

        $vregPath = Join-Path $temp "vreg-expiration.txt"
        Invoke-TextTrace "[false,false,false,false,100,1,0,false,0,false,1,1000000,false]" $fixture $vregPath
        $vreg = Get-Content -LiteralPath $vregPath -Raw
        Assert-Contains $vreg "vreg_time: 1" "vreg expiration trace"
    }
    finally {
        Pop-Location
    }

    Write-Host "Consolidated symbolizer lineage regression passed."
    if ($KeepArtifacts) {
        Write-Host "Artifacts: $temp"
    }
}
finally {
    if (-not $KeepArtifacts) {
        Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
    }
}
