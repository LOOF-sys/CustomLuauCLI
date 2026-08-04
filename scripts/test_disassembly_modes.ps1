param(
    [Parameter(Mandatory = $true)]
    [string]$Executable
)

$ErrorActionPreference = "Stop"
$exe = (Resolve-Path $Executable).Path
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("custom-luau-disassembly-" + [Guid]::NewGuid().ToString("N"))
New-Item -ItemType Directory -Path $temp | Out-Null

try {
    $script = Join-Path $temp "source-marker.lua"
    $marker = "UNIQUE_SOURCE_ANNOTATION_MARKER_4CB3D9"
    Set-Content -LiteralPath $script -Encoding UTF8 -NoNewline -Value "local marker = `"$marker`"`nprint(marker)`n"

    Push-Location $temp
    try {
        & $exe --disassemble $script
        if ($LASTEXITCODE -ne 0) {
            throw "--disassemble exited with $LASTEXITCODE"
        }

        $output = Join-Path $temp "disassembly.txt"
        if (-not (Test-Path -LiteralPath $output)) {
            throw "--disassemble did not create disassembly.txt"
        }

        $plain = Get-Content -LiteralPath $output -Raw
        if ($plain.Contains($marker)) {
            throw "--disassemble unexpectedly included a source annotation"
        }
        if (-not [regex]::IsMatch($plain, '\b(LOADK|GETGLOBAL|CALL|RETURN)\b')) {
            throw "disassembly.txt did not contain recognizable Luau opcodes"
        }

        & $exe --disassemble-with-source $script 2>$null
        if ($LASTEXITCODE -eq 0) {
            throw "removed option --disassemble-with-source was unexpectedly accepted"
        }
    }
    finally {
        Pop-Location
    }

    Write-Host "Annotation-free disassembly regression passed."
}
finally {
    Remove-Item -LiteralPath $temp -Recurse -Force -ErrorAction SilentlyContinue
}
