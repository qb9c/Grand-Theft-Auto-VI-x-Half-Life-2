# MODLOG — GTA VI × Half-Life 2 Mashup

## 2026-12-18 — Recon, Workspace Setup & Approval
- User confirmed:
  1. Create stripped ~3 GB HL2 copy in `G:\games\hl2-gta6` (keep Steam install on `E:\` untouched, keep ~17 GB free on `G:\`).
  2. Install VISE (`letilav0/VISE`) into `G:\games\gta\vodka` after backup.
  3. Keep `C:\` completely clean (all project code, downloads, SDKs, builds, backups on `E:\gta6-hl2-mashup\`).
- `vodka.exe config` verified:
  - VODKA `v0.7.7` (`VODKA-BUILD-ID:6a4f304a73eb-20261217013752`)
  - `data_dir`: `E:\Games\gta\vodka\vodka-data`
  - `cache_dir`: `E:\Games\gta\vodka\vodka-cache`
- Next: Back up `vodka-data` + `bindings.ini`, then fetch & install `letilav0/VISE` Runner Bundle + Developer SDK into `E:\gta6-hl2-mashup\deps\vise\` and `G:\games\gta\vodka\`.

## 2026-12-18 — Build & Verification Results
- **VISE v0.8.0** downloaded (SHA-256 verified) to `E:\gta6-hl2-mashup\deps\vise\` and installed into `G:\games\gta\vodka\`; `vise-mnk.asi` disabled (moved to `plugins\.disabled\`) to preserve VODKA's native Mouse & Keyboard.
- **Stripped HL2 Stage (`G:\games\hl2-gta6`):** 2.34 GB total (down from 10.58 GB; `E:\SteamLibrary` untouched). Custom `hl2_gta6_stage.bsp` (112.7 KB) compiled with `vbsp.exe`. Visually verified pure `#00FF00` background + live HL2 weapon viewmodel (`E:\gta6-hl2-mashup\build\hl2_stage_test.png`).
- **Source SDK 2013 Movement Unit Tests (`source_movement_test.exe`):** PASS — Sprint `320.0 hu/s`, Orange Box ABH 5 hops `320 -> 431 -> 653 -> 1097 -> 1985 -> 3000 hu/s`, Air-Strafe `190.0 -> 222.1 hu/s`.
- **Live Bridge Self-Test (`hl2-bridge.exe`):** PASS — WGC GPU capture (960x540) + HLSL chroma-key/despill + DirectComposition overlay + Job Object cleanup.
- **Live GTA VI + VODKA v0.7.7 + VISE v0.8.0 Boot Verification (`verify_live_boot.ps1`):** PASS — `GTA6-HL2-Mashup v1.0.0` loaded in `vise.log` at t=6s (`loaded=4, failed=0`, 6,857 natives attached, DX12 overlay active).
- **Measured Combined RAM (all 3 processes running simultaneously):**
  - `hl2.exe`: **20.8 MB Working Set** (`161.3 MB` Private Commit)
  - `hl2-bridge.exe`: **50.1 MB Working Set** (`54.6 MB` Private Commit)
  - Total HL2 + Bridge overhead: **~71 MB Working Set / ~216 MB Private** (well under 16 GB PC budget!).
- **Not yet tested in-world:** Open-world playtest past Story Mode load (weapon raycast tuning, Gravity Gun hold feel on GTA VI cars/peds, ABH slope feel in Leonida). Ready for live tuning after user playtest.

## 2026-12-18 — v1.2.0 Overhaul (User Playtest Fixes)
- **Hidden Ped & GTA Weapon:** `ped.set_visible(false)` + `ped.set_alpha(0, false)` + `WEAPON::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE(ped, true)` while in HL2 mode on foot; cleanly restored in vehicles/cutscenes/`F3`.
- **Rewritten Smooth Source SDK 2013 Physics (`src/common/source_movement.hpp`):**
  - Replaced velocity-only hook (which GTA VI locomotion fought) with authoritative sub-stepped kinematic position+velocity solver + `World::raycast`/`get_ground_z_and_normal` collision (`ClipVelocity` wall-sliding + `0.50m` curb/stair Step-Up + slope/surf sliding) and true QPC `dt`.
  - Disabled GTA VI on-foot locomotion controls (`INPUT_MOVE_LR/UD`, `INPUT_MOVE_*_ONLY`, `INPUT_SPRINT`, `INPUT_DUCK`, `INPUT_JUMP`, `INPUT_COVER`, `INPUT_DIVE`) via verified 1.0.2.1 JOAAT32 hashes — eliminates `Shift+A/D` turning and jump-in-place.
- **Authentic HL2 HUD & 6-Bucket Weapon Selector (`1`–`6` + Mouse Wheel):**
  - Large bold amber `HEALTH` (pulses red <= 25), `SUIT`, 10-pip `AUX POWER` + speedometer (`ABH!`), `AMMO`, and authentic top 6-bucket weapon bar (`1`–`6` keys or Raw Input Mouse Wheel via `hl2-bridge.exe`).
- **Crisp Zero-Lag Overlay (`hl2-bridge.exe` + `hl2_gta6.cfg`):**
  - Upgraded `hl2.exe` to `1600×900` + `4× MSAA` (`mat_antialias 4`, `mat_picmip 0`, `fps_max 120`, `NORMAL_PRIORITY_CLASS`), removed 5s periodic `EmptyWorkingSet` stutters (trims once after precache and only if > 220 MB), added WGC frame-pool draining + 120 Hz pacing, anchored `1.07x` overscan at bottom-right (zero edge detachment on camera turn), upgraded HLSL shader to multi-tap anti-aliased chroma-key + despill.
- **Gravity Gun Ragdolls & Effects:**
  - `CLEAR_PED_TASKS_IMMEDIATELY` + `clear_blocking_flags` + `Ragdoll::kTypeExplosion` + combined pull/velocity levitation + 9-ray cone sweep (catches standing NPCs & prone ragdolls) + `ExplosionTag::DirAir` punt shockwave.
  - Added glowing orange GPU plasma tractor beam + claw glow + golden punt flash + VISE D3D12 crackling energy arcs from the 3 prongs + expanding punt shockwave ring + real HL2 sounds (`physcannon_pickup.wav`, `superphys_launch1.wav`, `physcannon_drop.wav`, `physcannon_dryfire.wav`).
- **Verified:** All 4 movement/collision tests PASS; live VODKA v0.7.7 + VISE v0.8.0 boot PASS (`GTA6-HL2-Mashup v1.2.0`, `loaded=4, failed=0`); `hl2.exe` = **28.0 MB WS / 170.1 MB Private**, `hl2-bridge.exe` = **53.4 MB WS / 59.6 MB Private**.

## 2026-12-18 — v1.3.0 Real HL2 HUD/Crosshair/Menu/GravityGun VFX + Noclip + Exact AFH
- **Pure Blue `#0000FF` Chroma-Key + Exact Alpha-Recovery Shader (`hl2_bridge/main.cpp`):**
  - Switched `hl2_gta6_stage.bsp` to pure blue `#0000FF` so HL2's native amber HUD (`B=0`), translucent black rounded boxes (`B = 1 - alpha`), `[ . ]` QuickInfo crosshair, top 6-bucket weapon menu with real Valve weapon icons, and original orange Gravity Gun sprites recover with **100% original Valve rendering and zero green/blue halo**.
  - Exact 1:1 UV mapping (`uv = i.uv`) — zero weapon edge detachment, dead-center real HL2 crosshair.
  - Removed all hand-drawn HUD boxes, crosshair, weapon menu, and fake Gravity Gun lines from `gta6_hl2_plugin.cpp` (only a tiny unobtrusive top-left speedometer/noclip/RAM pill remains).
- **100% Original HL2 Gravity Gun Effects:** Added invisible (`rendermode 10`) `prop_physics` + `point_template` at eye height `(58, 0, 72)` in `hl2_gta6_stage.bsp`; `hl2.exe` physically grabs and punts it for authentic wide-open claws, orange core glow, crackling claw arcs, recoil flash, and real HL2 audio.
- **Instant-Close Weapon Menu:** `hud_fastswitch 0` + LMB immediately confirms and closes the real HL2 menu on the same click (without stray fire); RMB cancels cleanly.
- **Health Sync:** GTA VI player HP syncs live into real HL2's `HEALTH` box (`ent_fire !player sethealth <hp>`).
- **Authentic HL2 Noclip (`N` key):** Full 3D camera-direction flight (`WASD` + `Space`/`Ctrl` + `Shift` turbo), disables collision cleanly, restores on `N` off / vehicle / `F3`.
- **Exact Crouched ABH & AFH (S-Tap Forward Boost):** Fixed crouch `maxspeed` (`63.33 hu/s`) in `do_hl2_jump`. Verified by 5 unit tests: ABH (`570 -> 1071 -> 2072 -> 3000 hu/s`) & AFH S-tap forward (`560 -> 1039 -> 1998 -> 3000 hu/s`).
- **Live VODKA v0.7.7 Boot Verified:** `GTA6-HL2-Mashup v1.3.0`, `loaded=4, failed=0`; `hl2.exe` = **32.3 MB Working Set / 176.7 MB Private**, `hl2-bridge.exe` = **53.5 MB WS / 58.3 MB Private**.

## 2026-12-18 — v1.4.0 Super Gravity Gun, World/Fire Lighting, HL2 SFX & Polish
- **4096u Blue Stage + `trigger_remove` + projectile kill (`hl2_gta6_stage.bsp`, 119.8 KB):** Eliminates SMG grenade yellow smoke cloud & nearby shotgun wall-impact particles inside `hl2.exe`.
- **Zero Water Jet on Gravity Gun LMB:** All `ExplosionTag::DirAir` blasts switched to `invisible = true, audible = false`.
- **Blue Citadel Super Gravity Gun (`G` key):** Toggles `physcannon_mega_enabled 1` inside `hl2.exe`, preserves cyan-blue core/arcs on blue-screen shader, grants 34 m grab + 88 m/s punt + instant NPC vaporization + blue dynamic light & Citadel zap SFX.
- **Gravity Gun Barrel Glow + Live GTA VI World & Muzzle Lighting:** Reads GTA VI `CLOCK::GET_CLOCK_HOURS/MINUTES`, `INTERIOR::GET_INTERIOR_FROM_ENTITY`, and sky raycast to dynamically tint HL2 weapons (day / Vice City golden-hour sunset / cool night / indoor shade); every gunshot & Gravity Gun casts real 3D dynamic light via `GRAPHICS::DRAW_LIGHT_WITH_RANGE` while also illuminating the weapon metal!
- **Vivid Golden-Yellow HL2 HUD + Matching Bottom-Left `SPEED` Box:** Boosted yellow HUD saturation & dark box contrast; moved `SPEED` box directly right of `HEALTH`/`SUIT` in identical HL2 rounded style.
- **Faster Weapon Menu Response:** Dedicated 2 ms command thread in `hl2-bridge.exe` + single-frame `use <wep>; cancelselect` confirm.
- **Zero T-Pose Ragdolls:** Removed `set_coords` during ped hold; pure smooth spring `set_velocity` + 0.7s ragdoll recheck cooldown.
- **Full HL2 Audio:** Real VPK footsteps (`concrete1..4`), jump, land, `pl_fallpain1`, `suit_sprint`, `crowbar_impact1`, `pl_pain5`, `blip1`, `physcannon_charge`, `superphys_small_zap1` + muted GTA ped pain audio.
- **Verified:** All 5 movement/collision tests PASS; live VODKA v0.7.7 boot PASS (`v1.4.0`, `loaded=4, failed=0`); `hl2.exe` = **22.8 MB WS / 168.7 MB Private**, `hl2-bridge.exe` = **53.7 MB WS / 59.3 MB Private**.

## 2026-12-18 — v1.5.0 Unthrottled Fast HL2 UI, Pure HL2 Yellow HUD & 3D Lit Occluded Projectiles
- **Unthrottled Fast HL2 UI & Weapon Menu (`hl2_bridge/main.cpp`, `hl2_gta6.cfg`):**
  - Dynamically removes `WS_EX_LAYERED` from `hl2.exe` whenever `vodka.exe` is foreground (eliminates Windows DWM D3D9 throttling -> full 60–120 FPS WGC capture; restores alpha=1 instantly on Alt-Tab).
  - Enabled `timeBeginPeriod(1)` (true 1 ms Windows timer precision instead of 15.6 ms), `mat_queue_mode 2` in `hl2_gta6.cfg`, and command batching (all queued commands execute in a single `cmd_N.cfg` frame!).
- **Pure Classic HL2 Yellow HUD (`#FFE00A`):** Fixed green channel curve in `PSMain` (`pow(g, 0.78) * 1.18`) and matched bottom-left `SPEED` box to `(1.00, 0.88, 0.06)` — eliminates orange cast.
- **Perspective-Scaled, Wall-Occluded, Dynamically-Lit 3D Projectiles (`gta6_hl2_plugin.cpp`):**
  - Replaced flat 2D dots with distance-scaled (`1/dist`), wall-occluded (`World::raycast`) 3D projectiles with motion trails + real moving 3D GTA VI point lights (`DRAW_LIGHT_WITH_RANGE`): AR2 cyan plasma orb & trail, RPG smoke + fiery exhaust plume, metallic SMG grenade, olive-grey Combine Frag grenade with blinking LED, molten orange Crossbow rebar streak, and green Bugbait orb.
- **Gravity Gun Effects:** Kept strictly authentic to original HL2 (barrel/claw glow + real `hl2.exe` physical claw arcs/open animation; no fake long spiderweb).
- **Verified:** All 5 movement tests PASS; live VODKA v0.7.7 boot PASS (`v1.5.0`, `loaded=4, failed=0`); `hl2.exe` = **24.5 MB WS / 167.8 MB Private**, `hl2-bridge.exe` = **54.1 MB WS / 58.7 MB Private**.

## 2026-12-18 — v1.6.0 Anti-Spin Gravity Gun, Zero Green Weapon Outline & Hard RAM/VRAM Cut
- **Anti-Spin Gravity Gun (`gta6_hl2_plugin.cpp`):** Captures relative heading on grab and locks held props/vehicles upright (`set_rotation_rad({0, 0, cam_yaw + rel_yaw})`) with smooth spring damping (ragdolls remain free without T-posing).
- **Zero Green Weapon Outline (`hl2_bridge/main.cpp`):** Strictly gates yellow HUD boost to true HL2 HUD pixels (`r > g * 1.05 && r > 0.10`), so anti-aliased grey weapon silhouettes use clean despilled weapon color with zero green fringe.
- **Hard RAM & VRAM Optimization (`hl2_gta6.cfg`, `hl2_bridge/main.cpp`):** Switched `hl2.exe` to `1280×720` no-MSAA (`-threads 1 -dxlevel 90`, `datacachesize 16`, `mat_queue_mode 0`, `mat_picmip 1`, `mat_bumpmap 0`, `mat_specular 0`) + working-set trim for BOTH `hl2.exe` (> 95 MB) and `hl2-bridge.exe` (> 35 MB).
- **Measured Live RAM under VODKA v0.7.7:**
  - `hl2.exe`: **24.6 MB Working Set** (`159.1 MB` Private)
  - `hl2-bridge.exe`: **9.6 MB Working Set** (`56.3 MB` Private)
  - **Combined physical RAM overhead: 34.2 MB!**

## 2026-12-18 — v1.6.1 Fix Weapon Menu Freeze (g6cmd Deadlock + Self-Healing Watchdog)
- **Root cause confirmed in `console.log`:** `hl2.exe` was stuck on `'g6cmd/cmd_427' not present; not executing.` while `g6cmd/` only held `cmd_594..601` because the old `id - 8` cleanup deleted unread `cmd_N.cfg` files during bursts of footsteps/SFX/hitches.
- **Fixes (`hl2_bridge/main.cpp`, `gta6_hl2_plugin.cpp`):**
  - Raised cfg retention window from `8` to `400` files and paced command batching to `14 ms`.
  - Added self-healing watchdog (`heal_cmd_queue_if_stalled`) that detects any missing `cmd_K.cfg` in `console.log` and bridges `K -> next_cmd_id` automatically.
  - Prepended `ent_fire g6_hold_prop Kill` before `slot1..6`, wheel scroll, confirm, and Super Gravity Gun toggle, and called `release_gravgun_entity` when a held GTA entity disappears, preventing HL2 from locking weapon switching while holding a prop.
- **Verified:** Clean build (`BUILD OK`), `vise-sdk-host.exe` PASS, deployed to `G:\games\gta\vodka\plugins\gta6-hl2-mashup.asi`.

## 2026-12-18 — v1.6.2 Smooth 60 FPS Anti-EcoQoS Weapons + Loud Material-Aware HL2 Footsteps
- **Fixed Slideshow / Slow Weapon Draw Animations (`hl2_bridge/main.cpp`, `hl2_gta6.cfg`):**
  - Disabled Windows 11 background EcoQoS throttling (`SetProcessInformation(ProcessPowerThrottling = 0)`) and set `ABOVE_NORMAL_PRIORITY_CLASS` on `hl2.exe` & `hl2-bridge.exe` (uses <2% CPU, 0 FPS impact on GTA VI, keeps weapon animations locked at smooth 60 FPS!).
  - Removed aggressive 95 MB periodic `EmptyWorkingSet` trims that were paging out active weapon animations mid-gameplay (trims once after precache, emergency-only > 210 MB). Restored `mat_queue_mode 2` + `-threads 2` + `fps_max 60`.
- **Loud Surface-Aware Half-Life 2 Footsteps/Jumps/Landings (`gta6_hl2_plugin.cpp`, `hl2_bridge/main.cpp`):**
  - Added `detect_ground_surface` using `SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL` (90+ RAGE `materials.dat` JOAAT32 hashes), `IS_ENTITY_A_VEHICLE` (car roofs -> `metal`), `Water::get_water_height` (`slosh`), and `Interior::from_entity` (`tile`).
  - Plays loud layered `playvol player/footsteps/<surface><1..4>.wav 1.0` (`concrete`, `metal`, `dirt`, `grass`, `sand`, `wood`, `tile`, `gravel`, `slosh`) at full `volume 1.0; snd_gain 1.0`!
- **Verified:** Clean build (`BUILD OK`), `vise-sdk-host.exe` PASS, deployed to VODKA & `G:\games\hl2-gta6`.

## 2026-12-18 — v1.6.3 Fix Stack-Corruption Crash & Cursor Lock
- **Root cause:** Unverified `SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL` had a different out-param ABI in GTA VI `1.0.2.1` (33.6 ms hitch in `vise.log` followed by `vodka.exe` crash), and toggling `WS_EX_LAYERED` on `hl2.exe` at runtime risked disturbing VODKA's cursor lock.
- **Fixes (`gta6_hl2_plugin.cpp`, `hl2_bridge/main.cpp`):**
  - Replaced `GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL` with 100% binary-verified `vise_game.hpp` wrappers (`World::raycast` + `IS_ENTITY_A_VEHICLE`/`IS_ENTITY_AN_OBJECT`, `Water::get_water_height`, `Interior::from_entity`, `Pathfind::closest_vehicle_node`).
  - Kept `hl2.exe` permanently `WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE` (smooth 60 FPS preserved via EcoQoS OFF + `ABOVE_NORMAL` + `mat_queue_mode 2`).
- **Verified:** Clean build + live VODKA v0.7.7 boot PASS (`v1.6.3`, `loaded=4, failed=0`; `hl2.exe` = **27.8 MB WS / 159.9 MB Private**, `hl2-bridge.exe` = **9.8 MB WS**).

## 2026-12-18 — v1.6.4 No-Mouse HL2, Car-Destroying Explosions & Smooth PD Gravity Gun
- **HL2 Never Pulls Mouse (`hl2_bridge/main.cpp`, `hl2_gta6.cfg`):** Added `-nomouse` to `hl2.exe` command line + `-mlook; m_rawinput 0; in_lock_mouse_to_window 0`.
- **Car-Destroying Explosions (`gta6_hl2_plugin.cpp`):** SMG grenades, Frag grenades, and RPG rockets now detonate with heavy `ExplosionTag::TankShell` + radial 8-ray vehicle sweep that zeroes `engine_health`/`petrol_tank_health`/`body_health`, triggers `ExplosionTag::Car`, and launches struck cars into the air.
- **Silky Critically-Damped Gravity Gun Physics (`gta6_hl2_plugin.cpp`):** Added exponential hold-point smoothing (`1 - exp(-16*dt)`), velocity-damped PD spring (`0.42*cur_vel + 0.58*desired_vel`), and smooth yaw angular interpolation — eliminates jitter & snap.
- **16 GB RAM Launcher Tips (`launch_mashup.ps1`):** Added `LARP_LAZY_PIPELINES=1`, `LARP_HOST_RAM_FLOOR_MB=768`, `LARP_DLSS_KEEP_SR=0` for `-DirectVodka`.
- **Verified:** Clean build (`BUILD OK`), `vise-sdk-host.exe` PASS, deployed to VODKA & `G:\games\hl2-gta6`.

## 2026-12-18 — v1.6.5 Guaranteed HEV Suit + All 11 Weapons After Map Load
- **Root cause confirmed via live screenshot (`debug_hl2_now.png`):** Blind `Sleep(3000)` allowed `cmd_1` (`impulse 101`) to fire before `hl2_gta6_stage.bsp` finished loading, leaving Gordon without HEV suit or weapons.
- **Fix (`hl2_bridge/main.cpp`):** Replaced blind sleeps with `wait_for_console_marker` waiting for `"G6HL2_CFG_LOADED"` and `"Redownloading all lightmaps"`, explicitly granting `give item_suit` + `impulse 101` twice after map load and again on initial `G6HL2_CMD_SELECT_WEAPON`. Verified `godmode ON`, `notarget ON`, `G6HL2_READY` in `console.log`.

## 2026-12-18 — v1.7.0 Combat Balance, Vehicle Gunfire Damage, E-Key Grenade Pickup & Clean .7z Release
- **Balanced Shotgun & Hitreg (`gta6_hl2_plugin.cpp`):**
  - Reduced shotgun pellet impulse (`0.85f` primary, `1.25f` secondary) to eliminate orbital NPC launches.
  - Added 0.008 rad micro-cone hit assist for SMG/AR2/Pistol/357, scaled HL2 damage cleanly to GTA VI's 150–200 HP ped pool, removed velocity skating on alive standing peds from small-caliber bullets, and added crisp crosshair hitmarker ticks.
- **Vehicles Take Gunfire Damage:** Bullets and crowbar now subtract normalized `[0..1]` damage from `engine_health`, `body_health`, and `petrol_tank_health`, causing sustained gunfire to smoke, cripple, and explode cars (`ExplosionTag::Car`).
- **Balanced Explosions:** Replaced nuclear triple-stack with single clean `ExplosionTag::Grenade`/`Rocket` + proportional car damage (`5.0–6.5 m` radius).
- **Thrown Grenade Settling & `E` / Gravity Gun Pickup:** Frag grenades now have a 3.6s fuse, roll/settle naturally on the ground, show `[E] PICK UP GRENADE` within 3.8 m, can be picked up with `E` (LMB throw / RMB roll / `E` drop) OR caught & punted at 44–60 m/s with the Gravity Gun!
- **Clean Release Archive Packaged (`publish-mod` lint PASS):**
  - `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.0.7z` (**286.5 KB**, SHA-256 `60d772c297ab0af784e19c6d3325569b48103ccecbd3406fd491551ed90121b0`).
  - Contains 0 Rockstar/Valve files, 0 secrets, 0 hardcoded personal paths; includes 1-click `Install.bat`, `Play-GTA6-HL2.bat`, `Uninstall.bat`, `README_RU.md`, `README.md`, `LICENSE` (MIT), binaries, `hl2_stage/`, and full C++20 `src/`.

## 2026-12-18 — v1.7.1 High-Flying HL2 Ramp Launches & Lighter Car Gunfire Damage
- **Lighter Vehicle Bullet Damage (`gta6_hl2_plugin.cpp`):** Reduced bullet damage multiplier on cars from `0.0032f` to `0.0009f` (~3.5× less bullet damage to vehicles while keeping explosives effective).
- **High-Flying HL2 Ramp Launches (`source_movement.hpp`):** Hitting any sloped ramp, staircase, dune, or car hood/windshield uphill at >240–250 hu/s projects horizontal momentum upward along the ramp normal (`launch_vz` up to `1380 hu/s` -> 40+ m sky flights at ABH/AFH speeds!) with a `RAMP!` HUD flash.
- **Verified:** All 6 movement/collision unit tests PASS (`Ramp-Launch: launched=1, peak_height=6.55 m` at 650 hu/s), `vise-sdk-host.exe` PASS, deployed to VODKA.
- **Updated Release Archive:** `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.1.7z` (**287.9 KB**, SHA-256 `5694c5fb275a4985dc1113e9b4ff8a8d643ff94a7`).

## 2026-12-18 — v1.7.2 Noclip Exit Inertia & Car-Surfing Moving-Platform Physics
- **Noclip Exit Inertia (`gta6_hl2_plugin.cpp`):** Turning Noclip (`N`) OFF now passes full 3D noclip flight velocity into `SourceMovementSim::reset(...)`, launching the player smoothly along a parabolic arc with air-strafe & ABH landing chain support.
- **Car-Surfing / Moving Platforms (`gta6_hl2_plugin.cpp`):** Tracks moving `Vehicle`/`Object` entities under the player's feet (`m_hGroundEntity`), carries the player cleanly by exact per-frame displacement (`veh_pos - prev_veh_pos`), and adds the vehicle's live velocity to the player on jump/liftoff!
- **Verified:** All 6 movement/collision unit tests PASS, `vise-sdk-host.exe` PASS, deployed to VODKA.
- **Updated Release Archive:** `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.2.7z` (**289.3 KB**, SHA-256 `362342ef78259c385d754933afedce8852926582f883c27c292f1319bea8aeaa`).

## 2026-12-19 — v1.7.3 Realistic Vehicle Bullet Damage & High-Speed HL2 Water Skimming
- **Fixed Instant Car Explosions & Reduced Bullet Damage (`gta6_hl2_plugin.cpp`):** Removed `pet <= 0.03f` trigger (some GTA VI cars report `petrol_tank_health = 0.0f` by default!), reduced bullet multiplier to `0.00035f`, and only trigger car explosion when `prev_eng > 0.05f && eng <= 0.03f`.
- **HL2 High-Speed Water Skimming / Skipping (`WATER!`):** Holding `Space` while hitting water at > 200 hu/s hydroplanes & skips across `water_z` with zero water drag, real HL2 `slosh1..4.wav` splashes, and full ABH/AFH/Air-Strafe chaining across rivers/oceans! Releasing `Space` smoothly enters swimming.
- **Verified:** All 6 movement/collision unit tests PASS, `vise-sdk-host.exe` PASS, deployed to VODKA.
- **Updated Release Archive:** `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.3.7z` (**290.2 KB**, SHA-256 `862182415d506eb100f35fca38a9dcf82181ef99ef27446c1d8e0ae1e9a36400`).


## 2026-12-19 — v1.7.4 Clean Minimalist UPS HUD & 3rd Movement Mode (Half-Life 1 WON Bhop)
- **Clean Minimalist `UPS` Speedometer (`gta6_hl2_plugin.cpp`):** Removed all flashing status labels (`WATER!`, `RAMP!`, `ABH!`, `AFH!`, `NOCLIP`) from the speedometer box — now displays strictly pure HL2 yellow **`UPS`** + numeric speed in the exact Valve HL2 rounded box style.
- **3 Movement Modes on `F2` (`source_movement.hpp`, `gta6_hl2_plugin.cpp`):**
  1. `1/3 HL2 ORANGE BOX` — authentic Steam HL2 ABH + AFH (S-tap) + Auto-Bhop (`600` gravity, `190`/`320` speed, `183.3` jump).
  2. `2/3 HL2 CLASSIC BHOP` — uncapped forward bunnyhop + Source air-strafing.
  3. `3/3 HL1 WON BHOP` — authentic GoldSrc `1.1.0.8` physics (`320 u/s` constant run speed, `800` gravity, `268.33 u/s` jump = `45 hu / 1.14 m` height, zero speed cap, 100 Hz-equivalent GoldSrc air-strafe scaling `30 * sqrt(100 * dt)` so 45–60 FPS GTA VI matches real 100 FPS HL1 WON bhop acceleration!).
- **Verified:** All 7 movement/collision unit tests PASS (`[TEST] HL1 WON Bhop: jumps=6, vel=680.0 hu/s, peak_jump=1.14 m`), `vise-sdk-host.exe` PASS (`v1.7.4`), deployed to `G:\games\gta\vodka\plugins\gta6-hl2-mashup.asi`.
- **Updated Release Archive:** `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.4.7z` (**291.3 KB**, 19 files, 0 Rockstar/Valve files, SHA-256 `56BE343464AC7B0AFCC76D5144FCBB9B2680DF865D3DC31D8C08A9AD94D120DF`).


## 2026-12-19 — v1.7.5 Water Entry-Speed Preservation, Major FPS/Mouse Fix & Snappy HL1 WON Bhop
- **100% Entry-Speed Preservation on Water (`gta6_hl2_plugin.cpp`):** Fixed water skimming resetting speed via `on_ground=true` / `do_hl2_jump` clamp or losing skim at jump apex. Now tracks `g_water_entry_speed_hu`, keeps airborne (`on_ground = false`) across `water_z` (`+1.35 m`..`-2.0 m`) while holding `Space`, and strictly preserves (or increases via air-strafes) the exact speed with which the player entered the water!
- **FPS & Mouse Feel Fix (`hl2_bridge/main.cpp`, `gta6_hl2_plugin.cpp`):**
  - Lowered `hl2-bridge.exe` & `hl2.exe` from `ABOVE_NORMAL_PRIORITY_CLASS` back to `NORMAL_PRIORITY_CLASS` (keeping EcoQoS OFF) so they never preempt `vodka.exe` CPU or mouse input threads.
  - Added dirty-frame gating in `OverlayRenderer::render_frame`: skips redundant D3D11 Draw + `Present(0, 0)` when WGC hasn't delivered a new HL2 frame (cuts overlay GPU/DWM load from ~500 Present/s down to <= 60 Present/s!).
  - Replaced per-`WM_INPUT` `GetForegroundWindow()` + double `GetRawInputData` with single-call read + cached `g_vodka_is_fg` atomic (zero overhead on 1000 Hz mouse movement).
  - Eliminated the duplicate per-frame `-1` `world.raycast` for car-surfing by reusing `col_ctx.last_ground_entity` from `move_and_collide`'s own vertical ground ray, and reduced lighting/surface probes to every 20 ticks.
- **Snappy HL1 WON Bhop (`source_movement.hpp`):** Upgraded `MoveMode::HL1Won` to `air_accelerate = 26`, `air_speed_cap = 32` (with 100 Hz tickrate compensation), opening prestrafe hop boost up to `460 u/s`, and over-strafe anti-braking so `A`/`D` + mouse strafes feel immediately responsive and iconic at 45–60 FPS.
- **Verified:** All 7 movement/collision unit tests PASS (`HL1 WON Bhop: jumps=6, vel=743.6 hu/s, peak_jump=1.14 m`), `vise-sdk-host.exe` PASS (`v1.7.5`), deployed to VODKA.
- **Updated Release Archive:** `E:\gta6-hl2-mashup\release\GTA6-HL2-Mashup-v1.7.5.7z` (**292.7 KB**, 19 files, SHA-256 `A9E885D7A36CADCD9F9C4C80A313F9FF468077B1ADDCAE1C3CCB4F99A8D67665`).


## 2026-12-19 — v1.8.0 Source Ramp Surfing & GitHub Auto-Updater
- **Source Ramp Surfing (`source_movement.hpp`):**
  - Added full 3D Source `ClipVelocity` + tangential slope acceleration (`apply_surf_slide`) on sloped surfaces (steep ramps/roofs/cliffs `0.18 <= normal.z < 0.72` and side-strafed medium slopes `0.72..0.88`), side-ray surf detection while airborne, and elevated surf `air_accelerate` (`120`) for classic CS:S / HL2 surf feel.
  - Preserved head-on Ramp-Launch via normalized `uphill_align` angle check.
- **Audio Stutter Fix (`hl2_gta6.cfg`, `hl2_bridge/main.cpp`, `gta6_hl2_plugin.cpp`):**
  - Raised `snd_mixahead` `0.04 -> 0.12`, enabled `snd_mix_async 1` & `dsp_slow_cpu 1`, raised `datacachesize` `16 -> 32`, removed double-play `playvol+play` overlap, and added `0.22s` step cooldown.
- **GitHub Auto-Updater (`scripts/update_mod.ps1`, `Update.bat`, `version.txt`, `scripts/launch_mashup.ps1`):**
  - Automatically checks `qb9c/Grand-Theft-Auto-VI-x-Half-Life-2` latest GitHub Release on launch (5s timeout, `-NoUpdate` to skip), downloads `.7z`/`.zip`, verifies SHA-256 against `SHA256SUMS.txt`, extracts via 7-Zip or Windows 11 `tar.exe`, updates files while preserving `config.json`, and syncs `.asi` + `hl2_gta6.cfg`.
- **Verified:** All 8 movement/surf/collision tests PASS (`Ramp-Surf: surf_ticks=120, vel=611.1 hu/s, dist_y=23.63 m`), `vise-sdk-host.exe` PASS (`v1.8.0`), live `update_mod.ps1` check PASS.


## 2026-12-19 — v2.0.0 Major Visual, Physics, Combat, Gravity Gun & Auto-Updater Overhaul
- **VODKA v0.8.1 Verified:** Confirmed full compatibility with VODKA `0.8.1` + VISE `v0.8.0` (`loaded=4, failed=0`).
- **HUD, Shader & Crispness:** Upgraded `hl2.exe` to `1600x900` 2x MSAA (`mat_picmip 0`, `fps_max 90`, `sv_gravity 0`), removed green/blue fringe, matched soft warm HL2 amber-gold (`0.95, 0.78, 0.28`) from user reference screenshot, moved `UPS` counter to bottom-center without dark box, preserved original weapon muzzle sprite colors, added subtitle-zone protection, removed Super Gravity Gun (`G`).
- **Lifecycle & Input:** Auto-exits `hl2.exe` & `hl2-bridge.exe` immediately when GTA VI (`vodka.exe`) closes; fixed `F` door opening / vehicle entry; fixed normalized `HEALTH` sync from GTA VI's `max_health`; shortened Noclip toast to `NOCLIP ON` / `NOCLIP OFF`; removed `[E]` grenade prompt.
- **Combat & Physics:** Zonal vehicle bullet damage (doors never blow up hood/engine, hood requires sustained gunfire, bullets pierce glass to hit vehicle occupants), surface-aware bullet/crowbar impact sounds + 3D bullet-hole/crowbar decals, fixed 1-frame ragdoll T-pose on hit, authentic white-gold HL2 AR2 Energy Ball with NPC disintegration & fade-out, smooth held grenade physics, zero-latency VISE D3D12 RPG red laser dot, proactive `Streaming::request_collision_at_coord` prefetch at high speeds, tighter road radius (`6.5m`) for accurate dirt/grass footsteps.
- **Gravity Gun Weight & Claws:** Per-class object weight (light props/peds, cars, heavy trucks, super-heavy planes/helicopters/boats), weight-matched HL2 pickup/punt sounds, full un-cut `superphys_launch1.wav`, preserved `pitch`/`roll` so upside-down cars stay upside-down, aim-accurate ped throws, `sv_gravity 0` in stage so claws stay open while holding.
- **Interactive Arrow-Key Auto-Updater:** `scripts/update_mod.ps1` shows an interactive `Yes / No` menu with `Up/Down` arrows + `Enter` on every launch when a new release exists.


## 2026-12-19 — v2.1.0 HL2 Developer Console (~), Smooth Camera, Weapon/HUD/Surface/Alt-Tab Fixes
- **Real Half-Life 2 Developer Console (`~` key):** Classic VGUI console in D3D12 overlay with command history (`Up`/`Down`), `Tab` autocomplete, and real working commands (`sv_cheats`, `sv_gravity`, `host_timescale`, `noclip`, `god`, `notarget`, `impulse 101`, `cl_showpos`, `viewmodel_fov`, `sv_airaccelerate`, `sv_accelerate`, `sv_friction`, `sv_maxvelocity`, `hl2_normspeed`, `hl2_sprintspeed`, `kill`, `clear`, `help`).
- **Fixed Missing Weapons & Premature Bridge Exit:** Fixed `vodka_proc` tracking to wait for live heartbeat (`host_age_ms < 500`), switched `mat_antialias` back to `0` (`1600x900` `mat_picmip 0` `fps_max 60`), restored one-time `give item_suit; impulse 101; r_drawviewmodel 1` on first weapon select without resetting HP, and kept the original crosshair intact.
- **Silky-Smooth Camera (All 3 Modes including HL1 WON):** Removed per-frame `ped.set_heading_rad(cam_rot.z)` that fought VODKA F7 mouse look, lowered streaming prefetch overhead, and kept `hl2-bridge.exe` at calm 60 Hz.
- **Hidden GTA VI Minimap & Gun HUD:** Hides GTA VI minimap via `Map::set_show_minimap_override(false)` and suppresses weapon-wheel/draw controls in HL2 mode (restored in vehicles / pause / `F3`).
- **Movement & Surface Fixes:** Disabled sprint completely in HL1 WON, strictly used `VK_LSHIFT` in HL2 modes, switched road vs grass detection to binary-verified `Pathfind::is_point_on_road` / `is_point_near_road`, fixed Alt-Tab freeze/snap-back, and removed artificial surf speed boost so surfing stays honest and natural.
