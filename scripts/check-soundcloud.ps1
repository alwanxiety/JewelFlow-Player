param([string]$Bridge, [switch]$AllowZapret)

$ErrorActionPreference = 'Stop'
if (-not $Bridge) {
    $Bridge = Join-Path $PSScriptRoot 'ym_bridge.exe'
    if (-not (Test-Path -LiteralPath $Bridge)) {
        $Bridge = Join-Path (Split-Path -Parent $PSScriptRoot) 'cmake-build-release/ym_bridge.exe'
    }
}
$Bridge = (Resolve-Path -LiteralPath $Bridge).Path
$reportDirectory = Join-Path $env:LOCALAPPDATA 'JewelFlow/SoundCloud'
New-Item -ItemType Directory -Path $reportDirectory -Force | Out-Null
$report = Join-Path $reportDirectory ("diagnostic-" + (Get-Date -Format 'yyyyMMdd-HHmmssfff') + ".json")
try {
    Write-Host 'Checking SoundCloud search, artwork, and a complete sample download.'
    $diagnosticArguments = @('--soundcloud-diagnostic', ('"' + $report + '"'))
    if ($AllowZapret) { $diagnosticArguments += '--allow-zapret' }
    $process = Start-Process -FilePath $Bridge -ArgumentList $diagnosticArguments -WindowStyle Hidden -Wait -PassThru
    if (-not (Test-Path -LiteralPath $report)) {
        throw "The bridge did not produce a diagnostic report (exit $($process.ExitCode))."
    }
    Get-Content -LiteralPath $report -Raw
    Write-Host "Report saved to $report"
    exit $process.ExitCode
} catch {
    if (-not (Test-Path -LiteralPath $report)) {
        @{ route = $null; checks = @(); error = $_.Exception.Message } |
            ConvertTo-Json | Set-Content -LiteralPath $report -Encoding UTF8
    }
    Write-Host "Report saved to $report"
    throw
}
