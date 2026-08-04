param(
    [Parameter(Mandatory = $true)]
    [string]$Executable
)

$ErrorActionPreference = "Stop"
$exe = (Resolve-Path $Executable).Path
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("custom-luau-symbolizer-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $temp | Out-Null

try {
    $fixture = Join-Path $temp "symbolize.luau"
    $fixtureSource = @'
local function transform(value)
    local doubled = value * 2
    return doubled + 1
end

local result = transform(21)
analysisResult = result
print(result)
return result
'@
    [System.IO.File]::WriteAllText(
        $fixture,
        $fixtureSource,
        [System.Text.UTF8Encoding]::new($false)
    )

    Push-Location $temp
    try {
        # instrument=true, bytecode=true, context=true, noPure=false,
        # transfer=100, invalidate=1000, tableVreg=0, learning=false,
        # outputReinforcement=0, pair=true, vreg=80,
        # maxInterrupts=1000000, live decompile=true, segmented=false
        & $exe --symbolize "[true,true,true,false,100,1000,0,false,0,true,80,1000000,true,false]" -O0 -g2 $fixture
        if ($LASTEXITCODE -ne 0) {
            throw "consolidated --symbolize regression exited with $LASTEXITCODE"
        }
    }
    finally {
        Pop-Location
    }

    $container = Join-Path $temp "reassembly.bin"
    $decompiled = Join-Path $temp "decompiled.lua"
    if (-not (Test-Path -LiteralPath $container)) {
        throw "symbolization did not create reassembly.bin"
    }
    if (-not (Test-Path -LiteralPath $decompiled)) {
        throw "live decompilation did not create decompiled.lua"
    }

    $magic = [System.IO.File]::ReadAllBytes($container)[0..7]
    $expected = [byte[]](0x43, 0x4c, 0x52, 0x42, 0x49, 0x4e, 0x31, 0x00)
    if ([BitConverter]::ToString($magic) -ne [BitConverter]::ToString($expected)) {
        throw "reassembly.bin does not begin with the CLRBIN1 container signature"
    }

    $source = Get-Content -LiteralPath $decompiled -Raw
    if ([string]::IsNullOrWhiteSpace($source)) {
        throw "decompiled.lua is empty"
    }

    Push-Location $temp
    try {
        & $exe --symbolize "[false,false,false,false,0,0,0,false,0,false,0,1000000,true,true]" -O0 -g2 $fixture
        if ($LASTEXITCODE -ne 0) {
            throw "segmented --symbolize regression exited with $LASTEXITCODE"
        }
    }
    finally {
        Pop-Location
    }

    $segment = Join-Path $temp "decompiled-seg-1.lua"
    if (-not (Test-Path -LiteralPath $segment)) {
        throw "segmented decompilation did not create decompiled-seg-1.lua"
    }
    $segmentSource = Get-Content -LiteralPath $segment -Raw
    if ($segmentSource -notmatch 'print\(' -or
        $segmentSource -notmatch 'Newly discovered dynamic Luau execution slice') {
        throw "segmented output did not retain the observed print call and execution slice"
    }

    Write-Host "Consolidated symbolizer, full live decompiler, and segmented decompiler regressions passed."
}
finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
