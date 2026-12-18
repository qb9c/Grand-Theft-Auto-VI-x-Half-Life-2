param(
    [string]$VodkaDir   = '',
    [string]$SteamHL2   = '',
    [string]$StageHL2   = ''
)

$ErrorActionPreference = 'Stop'
$Root = Split-Path -Parent $PSScriptRoot

Write-Host "====================================================================" -ForegroundColor Yellow
Write-Host "  GTA VI x Half-Life 2 Mashup (v1.7.0) — 1-Click Installer" -ForegroundColor Yellow
Write-Host "====================================================================" -ForegroundColor Yellow
Write-Host ""

# 1. Auto-detect Steam Half-Life 2
if (-not $SteamHL2) {
    $candidates = @(
        'C:\Program Files (x86)\Steam\steamapps\common\Half-Life 2',
        'D:\SteamLibrary\steamapps\common\Half-Life 2',
        'E:\SteamLibrary\steamapps\common\Half-Life 2',
        'F:\SteamLibrary\steamapps\common\Half-Life 2',
        'G:\SteamLibrary\steamapps\common\Half-Life 2'
    )
    foreach ($c in $candidates) {
        if (Test-Path "$c\hl2.exe") { $SteamHL2 = $c; break }
    }
    $in = Read-Host "Steam Half-Life 2 folder [$SteamHL2]"
    if ($in) { $SteamHL2 = $in.Trim('"') }
}
if (-not (Test-Path "$SteamHL2\hl2.exe")) {
    throw "hl2.exe not found in '$SteamHL2'. Please install Half-Life 2 via Steam first."
}
if (-not (Test-Path "$SteamHL2\bin\vbsp.exe")) {
    throw "bin\vbsp.exe not found in '$SteamHL2'."
}

# 2. Ask for VODKA directory
if (-not $VodkaDir) {
    $vIn = Read-Host "VODKA folder (containing vodka.exe)"
    $VodkaDir = $vIn.Trim('"')
}
if (-not (Test-Path "$VodkaDir\vodka.exe")) {
    throw "vodka.exe not found in '$VodkaDir'."
}

# 3. Ask for lean ~2.3 GB stripped HL2 stage destination
if (-not $StageHL2) {
    $defaultStage = Join-Path (Split-Path -Parent $VodkaDir) 'hl2-gta6'
    $sIn = Read-Host "Target folder for ultra-low-RAM HL2 stage (~2.3 GB) [$defaultStage]"
    $StageHL2 = if ($sIn) { $sIn.Trim('"') } else { $defaultStage }
}

# 4. Install official VISE v0.8.0 into VODKA if missing
if (-not (Test-Path "$VodkaDir\vise_core.dll")) {
    Write-Host "`n[1/4] VISE not detected in $VodkaDir — downloading official letilav0/VISE v0.8.0..." -ForegroundColor Cyan
    $tmpVise = Join-Path $Root '_vise_dl'
    New-Item -ItemType Directory -Force -Path $tmpVise | Out-Null
    $base = 'https://github.com/letilav0/VISE/releases/download/v0.8.0'
    $zipPath = Join-Path $tmpVise 'VISE-Runner-Bundle-0.8.0-windows-x64.zip'
    $expectedHash = '307B6FFC63B6CDB5E80CEF568051075104BA65164B2D52C5B6FD64345B084982'

    Invoke-WebRequest -Uri "$base/VISE-Runner-Bundle-0.8.0-windows-x64.zip" -OutFile $zipPath -UseBasicParsing
    $actualHash = (Get-FileHash -Algorithm SHA256 $zipPath).Hash.ToUpper()
    if ($actualHash -ne $expectedHash) {
        throw "VISE SHA-256 mismatch! Expected $expectedHash, got $actualHash"
    }
    Write-Host "[OK] VISE v0.8.0 SHA-256 verified." -ForegroundColor Green

    $extDir = Join-Path $tmpVise 'extracted'
    Expand-Archive -Path $zipPath -DestinationPath $extDir -Force
    $instCmd = Join-Path $extDir 'VISE-Runner-Bundle-0.8.0-windows-x64\Install-VISE.cmd'
    & $instCmd /install $VodkaDir -Menu vise
    if ($LASTEXITCODE -ne 0) { throw "Install-VISE.cmd failed with code $LASTEXITCODE" }

    # Disable vise-mnk.asi so VODKA's native Mouse & Keyboard stays active
    if (Test-Path "$VodkaDir\plugins\vise-mnk.asi") {
        New-Item -ItemType Directory -Force -Path "$VodkaDir\plugins\.disabled" | Out-Null
        Move-Item "$VodkaDir\plugins\vise-mnk.asi" "$VodkaDir\plugins\.disabled\vise-mnk.asi" -Force
        Write-Host "[OK] Disabled vise-mnk.asi to preserve VODKA native M&K." -ForegroundColor Green
    }
    Remove-Item $tmpVise -Recurse -Force -ErrorAction SilentlyContinue
} else {
    Write-Host "`n[1/4] VISE already installed in $VodkaDir." -ForegroundColor Green
}

# 5. Build stripped ~2.3 GB Half-Life 2 stage + compile blue chroma-key BSP
Write-Host "`n[2/4] Building ultra-low-RAM Half-Life 2 stage at $StageHL2 (~2.3 GB)..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path `
    $StageHL2,
    "$StageHL2\bin",
    "$StageHL2\platform",
    "$StageHL2\hl2\bin",
    "$StageHL2\hl2\cfg\g6cmd",
    "$StageHL2\hl2\maps",
    "$StageHL2\hl2\materials\gta6hl2",
    "$StageHL2\hl2\resource",
    "$StageHL2\hl2\scripts" | Out-Null

Copy-Item "$SteamHL2\hl2.exe" "$StageHL2\hl2.exe" -Force
Copy-Item "$SteamHL2\steam_appid.txt" "$StageHL2\steam_appid.txt" -Force

$skipBinDirs = @('Autosaves','filters','hammerplusplus','motionmappertemplates','phonemeextractors','Prefabs','tools')
$skipBinExes = @('hammer.exe','hammerplusplus.exe','hlfaceposer.exe','hlmv.exe','hlmvplusplus.exe','vbsp.exe','vvis.exe','vrad.exe','studiomdl.exe','vpk.exe','bspzip.exe','vtex.exe','vtf2tga.exe','shadercompile.exe','qc_eyes.exe','dmxedit.exe','dmxconvert.exe','elementviewer.exe','glview.exe')
Get-ChildItem "$SteamHL2\bin" | ForEach-Object {
    if ($_.PSIsContainer) {
        if ($skipBinDirs -notcontains $_.Name) {
            Copy-Item $_.FullName "$StageHL2\bin\$($_.Name)" -Recurse -Force
        }
    } elseif ($_.Extension -ne '.mdmp' -and ($skipBinExes -notcontains $_.Name.ToLower())) {
        Copy-Item $_.FullName "$StageHL2\bin\$($_.Name)" -Force
    }
}

Copy-Item "$SteamHL2\platform\*" "$StageHL2\platform\" -Recurse -Force
Copy-Item "$SteamHL2\hl2\bin\*" "$StageHL2\hl2\bin\" -Recurse -Force
Copy-Item "$SteamHL2\hl2\resource\*" "$StageHL2\hl2\resource\" -Recurse -Force
Copy-Item "$SteamHL2\hl2\scripts\*" "$StageHL2\hl2\scripts\" -Recurse -Force
Copy-Item "$SteamHL2\hl2\cfg\*" "$StageHL2\hl2\cfg\" -Recurse -Force
foreach ($f in @('steam.inf','modelsounds.cache','whitelist.cfg')) {
    if (Test-Path "$SteamHL2\hl2\$f") { Copy-Item "$SteamHL2\hl2\$f" "$StageHL2\hl2\$f" -Force }
}

Get-ChildItem "$SteamHL2\hl2" -File | Where-Object {
    $_.Name -like 'hl2_misc*' -or $_.Name -like 'hl2_pak*' -or
    $_.Name -like 'hl2_sound_misc*' -or $_.Name -like 'hl2_textures*'
} | ForEach-Object {
    $dest = Join-Path "$StageHL2\hl2" $_.Name
    if (-not (Test-Path $dest) -or (Get-Item $dest).Length -ne $_.Length) {
        Copy-Item $_.FullName $dest -Force
    }
}

$gameinfo = @"
"GameInfo"
{
	game 		"HALF-LIFE 2"
	title 		"HALF-LIFE'"
	type		singleplayer_only

	FileSystem
	{
		SteamAppId				220

		SearchPaths
		{
			game+mod			hl2/hl2_pak.vpk
			game				|all_source_engine_paths|hl2/hl2_textures.vpk
			game				|all_source_engine_paths|hl2/hl2_sound_misc.vpk
			game				|all_source_engine_paths|hl2/hl2_misc.vpk
			platform			|all_source_engine_paths|platform/platform_misc.vpk

			mod+mod_write+default_write_path		|gameinfo_path|.
			game+game_write		hl2
			gamebin				hl2/bin
			game				|all_source_engine_paths|hl2
			platform			|all_source_engine_paths|platform
		}
	}
}
"@
[System.IO.File]::WriteAllText("$StageHL2\hl2\gameinfo.txt", $gameinfo, [System.Text.UTF8Encoding]::new($false))
Copy-Item "$Root\hl2_stage\chromakey.vmt" "$StageHL2\hl2\materials\gta6hl2\chromakey.vmt" -Force
Copy-Item "$Root\hl2_stage\hl2_gta6.cfg" "$StageHL2\hl2\cfg\hl2_gta6.cfg" -Force

Write-Host "`n[3/4] Compiling custom chroma-key stage BSP with vbsp.exe..." -ForegroundColor Cyan
$vmfWork = "$StageHL2\hl2\maps\hl2_gta6_stage.vmf"
Copy-Item "$Root\hl2_stage\hl2_gta6_stage.vmf" $vmfWork -Force
& "$SteamHL2\bin\vbsp.exe" -game "$StageHL2\hl2" $vmfWork | Out-Null
if ($LASTEXITCODE -ne 0) { throw "vbsp.exe failed with code $LASTEXITCODE" }
Remove-Item $vmfWork, "$StageHL2\hl2\maps\hl2_gta6_stage.log" -Force -ErrorAction SilentlyContinue

# 6. Install gta6-hl2-mashup.asi & save portable config.json
Write-Host "`n[4/4] Installing gta6-hl2-mashup.asi into $VodkaDir\plugins\..." -ForegroundColor Cyan
New-Item -ItemType Directory -Force -Path "$VodkaDir\plugins" | Out-Null
Copy-Item "$Root\bin\gta6-hl2-mashup.asi" "$VodkaDir\plugins\gta6-hl2-mashup.asi" -Force

$cfg = @{
    vodka_dir = $VodkaDir
    stage_hl2 = $StageHL2
    steam_hl2 = $SteamHL2
    version   = '1.7.0'
} | ConvertTo-Json -Depth 3
[System.IO.File]::WriteAllText("$Root\config.json", $cfg, [System.Text.UTF8Encoding]::new($false))

Write-Host "`n====================================================================" -ForegroundColor Green
Write-Host "  INSTALLATION COMPLETE! Run Play-GTA6-HL2.bat to play!" -ForegroundColor Green
Write-Host "====================================================================" -ForegroundColor Green
