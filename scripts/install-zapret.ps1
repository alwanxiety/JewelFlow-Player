$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
$version = '1.10.2'
$expected = '5EAAC9FB2E4B1ABD693487452A3FF3F4DFE9578A45F9DDDDFA4BC1F5A6BB62D5'
$destination = Join-Path $root 'third_party/zapret'
New-Item -ItemType Directory -Force -Path $destination | Out-Null
$temp = Join-Path ([System.IO.Path]::GetTempPath()) ("jewelflow-zapret-" + [guid]::NewGuid())
$archive = Join-Path $temp 'upstream.zip'
New-Item -ItemType Directory -Path $temp | Out-Null
try {
    Invoke-WebRequest "https://github.com/Flowseal/zapret-discord-youtube/releases/download/$version/zapret-discord-youtube-$version.zip" -OutFile $archive
    if ((Get-FileHash -LiteralPath $archive -Algorithm SHA256).Hash -ne $expected) {
        throw 'Zapret archive SHA-256 mismatch.'
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $zip = [IO.Compression.ZipFile]::OpenRead($archive)
    try {
        foreach ($name in 'winws.exe', 'WinDivert.dll', 'WinDivert64.sys', 'cygwin1.dll', 'stun.bin', 'tls_clienthello_www_google_com.bin') {
            $entry = $zip.GetEntry("zapret-discord-youtube-$version/bin/$name")
            if (-not $entry) { throw "Missing $name in Zapret archive." }
            [IO.Compression.ZipFileExtensions]::ExtractToFile($entry, (Join-Path $destination $name), $true)
        }
    } finally { $zip.Dispose() }
} finally {
    if (Test-Path -LiteralPath $archive) { Remove-Item -LiteralPath $archive }
    Remove-Item -LiteralPath $temp
}
