param(
    [switch]$NoUpdate
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$CfgPath = Join-Path $Root 'config.json'

if (-not (Test-Path $CfgPath)) {
    throw "config.json not found! Run Install.bat first."
}

# Auto-check GitHub Releases for updates (fast 5s timeout, skipped with -NoUpdate)
$Updater = Join-Path $PSScriptRoot 'update_mod.ps1'
if (-not $NoUpdate -and (Test-Path $Updater)) {
    try {
        & $Updater -QuietIfUpToDate
    } catch {
        Write-Warning "Auto-update skipped: $($_.Exception.Message)"
    }
}

$cfg = Get-Content $CfgPath -Raw | ConvertFrom-Json
$VodkaDir  = $cfg.vodka_dir
$StageHL2  = $cfg.stage_hl2
$BridgeExe = Join-Path $Root 'bin\hl2-bridge.exe'
$PluginSrc = Join-Path $Root 'bin\gta6-hl2-mashup.asi'
$PluginDst = Join-Path $VodkaDir 'plugins\gta6-hl2-mashup.asi'

Copy-Item -Path $PluginSrc -Destination $PluginDst -Force
$Hl2CfgSrc = Join-Path $Root 'hl2_stage\hl2_gta6.cfg'
$Hl2CfgDst = Join-Path $StageHL2 'hl2\cfg\hl2_gta6.cfg'
if ((Test-Path $Hl2CfgSrc) -and (Test-Path (Split-Path -Parent $Hl2CfgDst))) {
    Copy-Item -Path $Hl2CfgSrc -Destination $Hl2CfgDst -Force
}

# Stop any stale hl2-bridge / hl2 from previous runs
Get-Process -Name 'hl2-bridge','hl2' -ErrorAction SilentlyContinue | ForEach-Object {
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}

Write-Host "[*] Starting hl2-bridge.exe ($StageHL2)..." -ForegroundColor Cyan
Start-Process -FilePath $BridgeExe -ArgumentList @('--hl2-dir', $StageHL2) -WorkingDirectory $Root | Out-Null

Write-Host @"

====================================================================
  GTA VI x HALF-LIFE 2 (v1.8.0) - CONTROLS
====================================================================
  F7             : First-Person Camera (VODKA)
  F3             : Toggle HL2 Mode
  F2             : Movement Mode (HL2 Orange Box / HL2 Classic / HL1 WON)
  N              : Noclip (WASD + Space/Ctrl, Shift = Fast, exit inertia)
  G              : Super Gravity Gun
  E              : Pick up / drop Frag Grenade
  1 - 6 / Wheel  : Weapon Menu (LMB confirm, RMB cancel)
  Space (hold)   : Auto-Bhop, Air-Strafe, Water Skimming
  A / D on ramps : Source Ramp Surfing
====================================================================
"@ -ForegroundColor Yellow

Write-Host "[*] Launching VODKA Launcher..." -ForegroundColor Green
Start-Process -FilePath (Join-Path $VodkaDir 'vodka-launcher.exe') -WorkingDirectory $VodkaDir
