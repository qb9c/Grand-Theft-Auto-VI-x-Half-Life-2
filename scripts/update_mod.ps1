param(
    [switch]$QuietIfUpToDate,
    [switch]$CheckOnly,
    [switch]$Force,
    [switch]$AutoYes
)

$ErrorActionPreference = 'Stop'
[Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12

$Repo = 'qb9c/Grand-Theft-Auto-VI-x-Half-Life-2'
$Root = Split-Path -Parent $PSScriptRoot
$VerFile = Join-Path $Root 'version.txt'
$CfgPath = Join-Path $Root 'config.json'

function Show-UpdatePrompt {
    param(
        [string]$CurrentVer,
        [string]$NewVer
    )
    $selected = 0 # 0 = Yes, 1 = No
    $options = @('Yes', 'No')

    while ($true) {
        Clear-Host
        Write-Host ""
        Write-Host "  =============================================" -ForegroundColor Yellow
        Write-Host "    Update available: v$NewVer (current: v$CurrentVer)" -ForegroundColor Yellow
        Write-Host "    Download and install update?" -ForegroundColor White
        Write-Host "  =============================================" -ForegroundColor Yellow
        Write-Host ""
        for ($i = 0; $i -lt $options.Count; $i++) {
            if ($i -eq $selected) {
                Write-Host "    > [ $($options[$i]) ]" -ForegroundColor Black -BackgroundColor Yellow
            } else {
                Write-Host "      [ $($options[$i]) ]" -ForegroundColor Gray
            }
        }
        Write-Host ""
        Write-Host "  Use Up/Down arrows and press Enter" -ForegroundColor DarkGray

        $key = [System.Console]::ReadKey($true)
        switch ($key.Key) {
            'UpArrow'   { $selected = ($selected + $options.Count - 1) % $options.Count }
            'DownArrow' { $selected = ($selected + 1) % $options.Count }
            'W'         { $selected = ($selected + $options.Count - 1) % $options.Count }
            'S'         { $selected = ($selected + 1) % $options.Count }
            'Enter'     { return ($selected -eq 0) }
            'Escape'    { return $false }
        }
    }
}

$localStr = if (Test-Path $VerFile) { (Get-Content $VerFile -Raw).Trim() } else { '0.0.0' }
$localStr = $localStr -replace '^v', ''
$localVer = [version]$localStr

$headers = @{
    'User-Agent' = 'GTA6-HL2-Mashup-Updater'
    'Accept'     = 'application/vnd.github+json'
}

try {
    $rel = Invoke-RestMethod -Uri "https://api.github.com/repos/$Repo/releases/latest" -Headers $headers -TimeoutSec 5
} catch {
    if (-not $QuietIfUpToDate) {
        Write-Warning "Update check skipped (offline or GitHub unreachable): $($_.Exception.Message)"
    }
    exit 0
}

$remoteTag = [string]$rel.tag_name
$remoteStr = ($remoteTag -replace '^v', '').Trim()
try {
    $remoteVer = [version]$remoteStr
} catch {
    if (-not $QuietIfUpToDate) { Write-Warning "Unrecognized remote tag: $remoteTag" }
    exit 0
}

if (-not $Force -and $remoteVer -le $localVer) {
    if (-not $QuietIfUpToDate) {
        Write-Host "[OK] Up to date (v$localStr)." -ForegroundColor Green
    }
    exit 0
}

if ($CheckOnly) {
    Write-Host "[UPDATE] New version available: v$remoteStr (installed: v$localStr)" -ForegroundColor Yellow
    exit 0
}

if (-not $AutoYes) {
    $wantUpdate = Show-UpdatePrompt -CurrentVer $localStr -NewVer $remoteStr
    if (-not $wantUpdate) {
        Write-Host "[*] Update skipped. Continuing launch..." -ForegroundColor Gray
        exit 0
    }
}

$asset = $rel.assets | Where-Object { $_.name -match '\.(7z|zip)$' } | Select-Object -First 1
if (-not $asset) {
    Write-Warning "Release $remoteTag has no downloadable archive asset."
    exit 0
}

$tmpDir = Join-Path $Root '.update_tmp'
if (Test-Path $tmpDir) { Remove-Item -Recurse -Force $tmpDir }
New-Item -ItemType Directory -Force -Path $tmpDir | Out-Null

try {
    $dlPath = Join-Path $tmpDir $asset.name
    Write-Host "[*] Downloading $($asset.name)..." -ForegroundColor Cyan
    Invoke-WebRequest -Uri $asset.browser_download_url -OutFile $dlPath -Headers $headers -UseBasicParsing -TimeoutSec 120

    # Verify SHA-256 if SHA256SUMS.txt is attached to the release
    $sumAsset = $rel.assets | Where-Object { $_.name -eq 'SHA256SUMS.txt' } | Select-Object -First 1
    if ($sumAsset) {
        $sumPath = Join-Path $tmpDir 'SHA256SUMS.txt'
        Invoke-WebRequest -Uri $sumAsset.browser_download_url -OutFile $sumPath -Headers $headers -UseBasicParsing -TimeoutSec 30
        $expectedLine = Get-Content $sumPath | Where-Object { $_ -match [regex]::Escape($asset.name) } | Select-Object -First 1
        if ($expectedLine) {
            $expectedHash = ($expectedLine.Trim() -split '\s+')[0].ToUpperInvariant()
            $actualHash   = (Get-FileHash -Path $dlPath -Algorithm SHA256).Hash.ToUpperInvariant()
            if ($actualHash -ne $expectedHash) {
                throw "SHA-256 mismatch for $($asset.name)! Expected $expectedHash, got $actualHash."
            }
            Write-Host "[OK] SHA-256 verified." -ForegroundColor Green
        }
    }

    # Stop running bridge / HL2 so bin\hl2-bridge.exe can be replaced cleanly
    Get-Process -Name 'hl2-bridge','hl2' -ErrorAction SilentlyContinue | Stop-Process -Force -ErrorAction SilentlyContinue

    $extractDir = Join-Path $tmpDir 'extracted'
    New-Item -ItemType Directory -Force -Path $extractDir | Out-Null

    if ($asset.name -match '\.zip$') {
        Expand-Archive -Path $dlPath -DestinationPath $extractDir -Force
    } else {
        $sevenZip = @(
            (Get-Command 7z -ErrorAction SilentlyContinue | Select-Object -ExpandProperty Source),
            'C:\Program Files\7-Zip\7z.exe',
            'C:\Program Files (x86)\7-Zip\7z.exe'
        ) | Where-Object { $_ -and (Test-Path $_) } | Select-Object -First 1

        if ($sevenZip) {
            & $sevenZip x $dlPath "-o$extractDir" -y | Out-Null
            if ($LASTEXITCODE -ne 0) { throw "7-Zip extraction failed with code $LASTEXITCODE" }
        } else {
            & tar.exe -xf $dlPath -C $extractDir 2>$null
            if ($LASTEXITCODE -ne 0) {
                throw "Install 7-Zip (https://www.7-zip.org/) to auto-extract .7z updates, or download manually: $($rel.html_url)"
            }
        }
    }

    $subDirs = Get-ChildItem -Path $extractDir -Directory
    $srcRoot = if ($subDirs.Count -eq 1 -and (Test-Path (Join-Path $subDirs[0].FullName 'bin'))) {
        $subDirs[0].FullName
    } else {
        $extractDir
    }

    foreach ($item in (Get-ChildItem -Path $srcRoot)) {
        if ($item.Name -eq 'config.json') { continue }
        $dst = Join-Path $Root $item.Name
        if ($item.PSIsContainer) {
            Copy-Item -Path $item.FullName -Destination $Root -Recurse -Force
        } else {
            Copy-Item -Path $item.FullName -Destination $dst -Force
        }
    }

    Set-Content -Path $VerFile -Value $remoteStr -Encoding ASCII

    if (Test-Path $CfgPath) {
        $cfg = Get-Content $CfgPath -Raw | ConvertFrom-Json
        $asiSrc = Join-Path $Root 'bin\gta6-hl2-mashup.asi'
        if ($cfg.vodka_dir -and (Test-Path $asiSrc)) {
            $pluginsDir = Join-Path $cfg.vodka_dir 'plugins'
            if (Test-Path $pluginsDir) {
                Copy-Item -Path $asiSrc -Destination (Join-Path $pluginsDir 'gta6-hl2-mashup.asi') -Force
            }
        }
        $cfgSrc = Join-Path $Root 'hl2_stage\hl2_gta6.cfg'
        if ($cfg.stage_hl2 -and (Test-Path $cfgSrc)) {
            $hl2CfgDir = Join-Path $cfg.stage_hl2 'hl2\cfg'
            if (Test-Path $hl2CfgDir) {
                Copy-Item -Path $cfgSrc -Destination (Join-Path $hl2CfgDir 'hl2_gta6.cfg') -Force
            }
        }
    }

    Write-Host "[OK] Updated cleanly to v$remoteStr!" -ForegroundColor Green
} finally {
    if (Test-Path $tmpDir) { Remove-Item -Recurse -Force $tmpDir -ErrorAction SilentlyContinue }
}
