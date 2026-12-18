$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot
$CfgPath = Join-Path $Root 'config.json'

if (-not (Test-Path $CfgPath)) {
    throw "config.json not found! Run Install.bat first."
}
$cfg = Get-Content $CfgPath -Raw | ConvertFrom-Json
$VodkaDir  = $cfg.vodka_dir
$StageHL2  = $cfg.stage_hl2
$BridgeExe = Join-Path $Root 'bin\hl2-bridge.exe'
$PluginSrc = Join-Path $Root 'bin\gta6-hl2-mashup.asi'
$PluginDst = Join-Path $VodkaDir 'plugins\gta6-hl2-mashup.asi'

Copy-Item -Path $PluginSrc -Destination $PluginDst -Force

# Stop any stale hl2-bridge / hl2 from previous runs
Get-Process -Name 'hl2-bridge','hl2' -ErrorAction SilentlyContinue | ForEach-Object {
    Stop-Process -Id $_.Id -Force -ErrorAction SilentlyContinue
}

Write-Host "[*] Starting hl2-bridge.exe (ultra-low-RAM HL2 stage at $StageHL2)..." -ForegroundColor Cyan
Start-Process -FilePath $BridgeExe -ArgumentList @('--hl2-dir', $StageHL2) -WorkingDirectory $Root | Out-Null

Write-Host @"

====================================================================
  GTA VI x HALF-LIFE 2 MASHUP (v1.7.5) — CONTROLS
====================================================================
  F7             : First-Person Camera (VODKA built-in)
  F3             : Toggle HL2 Mode ON / OFF
  F2             : Cycle Movement (HL2 OB ABH -> HL2 Classic -> HL1 WON Bhop)
  N              : Toggle HL2 NOCLIP (WASD + Space/Ctrl, Shift = Fast)
  G              : Toggle BLUE CITADEL SUPER GRAVITY GUN
  E              : Pick up thrown Frag Grenade (LMB throw / RMB roll)
  1 - 6 / Wheel  : Real HL2 Weapon Menu (LMB confirm, RMB cancel)
  Space (hold)   : Auto-Bhop + Air-Strafe
====================================================================
"@ -ForegroundColor Yellow

Write-Host "[*] Launching VODKA Launcher (click Play, then press F7 in-game)..." -ForegroundColor Green
Start-Process -FilePath (Join-Path $VodkaDir 'vodka-launcher.exe') -WorkingDirectory $VodkaDir
