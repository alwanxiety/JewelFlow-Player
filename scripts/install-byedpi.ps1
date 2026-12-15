$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$destination = Join-Path $root 'third_party/byedpi'
New-Item -ItemType Directory -Force -Path $destination | Out-Null
$version = '0.17.3'
$sha256 = '70D2C94147193CB915F9C6EB5144B8D404DACBCFA90BDA2383B6B211AFAFA456'
$temporary = Join-Path ([System.IO.Path]::GetTempPath()) ("jewelflow-byedpi-" + [guid]::NewGuid())
New-Item -ItemType Directory -Path $temporary | Out-Null
$zip = Join-Path $temporary 'upstream.zip'
try {
    Invoke-WebRequest "https://github.com/hufrea/byedpi/releases/download/v$version/byedpi-17.3-x86_64-w64.zip" -OutFile $zip
    if ((Get-FileHash -LiteralPath $zip -Algorithm SHA256).Hash -ne $sha256) {
        throw 'ByeDPI archive SHA-256 mismatch.'
    }
    Expand-Archive -LiteralPath $zip -DestinationPath $temporary
    Copy-Item -LiteralPath (Join-Path $temporary 'ciadpi.exe') -Destination $destination -Force
} finally {
    foreach ($name in 'upstream.zip', 'ciadpi.exe', 'byedpi.bat', 'service_install.bat', 'service_restart.bat', 'service_delete.bat') {
        $file = Join-Path $temporary $name
        if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file }
    }
    Remove-Item -LiteralPath $temporary
}
