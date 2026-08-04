param(
    [Parameter(Mandatory = $true)]
    [string]$Executable
)

$ErrorActionPreference = "Stop"
$exe = (Resolve-Path $Executable).Path
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("custom-luau-reassemble-pure-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $temp | Out-Null

try {
    $script = Join-Path $temp "pure-reassembly.luau"
    Set-Content -LiteralPath $script -Encoding UTF8 -NoNewline -Value @'
local values = {4, 7, 9}
local total = 0
for _, value in values do
    if value > 5 then
        total += value
    end
end
print(total)
'@

    Push-Location $temp
    try {
        & $exe --reassemble-pure $script
        if ($LASTEXITCODE -ne 0) {
            throw "--reassemble-pure exited with $LASTEXITCODE"
        }
    }
    finally {
        Pop-Location
    }

    $output = Join-Path $temp "reassembly.luauasm"
    if (-not (Test-Path -LiteralPath $output)) {
        throw "--reassemble-pure did not create reassembly.luauasm"
    }

    $assembly = Get-Content -LiteralPath $output -Raw
    if (-not [regex]::IsMatch($assembly, '(?m)^(LOAD|GET|SET|CALL|RETURN|JUMP|FOR)[A-Z0-9_]*(\s|$)')) {
        throw "reassembly.luauasm did not contain recognizable Luau assembly"
    }

    $forbidden = @('function ', 'source:', 'line:', 'pc=', 'symbol=', '-- ')
    foreach ($text in $forbidden) {
        if ($assembly.Contains($text)) {
            throw "pure reassembly contains forbidden annotation text: $text"
        }
    }

    Write-Host "Pure reassembly regression passed."
}
finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
