<div align="center">

# Grand Theft Auto VI x Half-Life 2

[![Release](https://img.shields.io/badge/Release-v2.9.0-FFCC00?style=for-the-badge)](../../releases/latest)
[![Gameplay 20.12.26](https://img.shields.io/badge/Gameplay%2020.12.26-YouTube-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/watch?v=SUX7UlBlsQw)
[![Gameplay 18.12.26](https://img.shields.io/badge/Gameplay%2018.12.26-YouTube-FF0000?style=for-the-badge&logo=youtube&logoColor=white)](https://www.youtube.com/watch?v=wHIyXJqudLc)
[![License](https://img.shields.io/badge/License-MIT-blue?style=for-the-badge)](LICENSE)
[![Boosty](https://img.shields.io/badge/Boosty-qbqbc-F15F2C?style=for-the-badge&logo=boosty&logoColor=white)](https://boosty.to/qbqbc)

[![Preview](media/preview.gif)](https://www.youtube.com/watch?v=SUX7UlBlsQw)

Gameplay (20.12.26): https://www.youtube.com/watch?v=SUX7UlBlsQw
Gameplay (18.12.26): https://www.youtube.com/watch?v=wHIyXJqudLc

[Download v2.9.0](../../releases/latest) | [Boosty](https://boosty.to/qbqbc)

</div>

## Screenshots

<table>
  <tr>
    <td width="50%"><img src="media/shot_gravgun_police.jpg" alt="" /></td>
    <td width="50%"><img src="media/shot_rpg_explosion.jpg" alt="" /></td>
  </tr>
  <tr>
    <td width="50%"><img src="media/shot_pistol_3000ups.jpg" alt="" /></td>
    <td width="50%"><img src="media/shot_sky_crowbar.jpg" alt="" /></td>
  </tr>
</table>

<p align="center">
  <img src="media/shot_highway_gravgun.jpg" width="85%" alt="" />
</p>

## Controls

| Key | Action |
|---|---|
| `F7` | First-person |
| `F3` | Toggle HL2 mode |
| `F2` | Movement mode |
| `N` | Noclip |
| `G` | Super Gravity Gun |
| `E` | Pick up / drop props & grenade |
| `` `~` `` | HL2 Console (`sv_cheats`, `sv_infinity_ammo`, `impulse 101`, `bind`, `sv_gravity`, `host_timescale`, `sv_noclipspeed`) |
| `Space` | Bhop / air-strafe |
| `1`-`6` / Wheel | Weapons |
| `LMB` / `RMB` / `R` | Primary / Secondary / Reload |

## Requirements

- Windows 10/11 x64, 32 GB RAM recommended (16 GB works, world streaming hitches at high speeds), D3D12 GPU
- GTA VI (`1.0.2.1`) + VODKA (`v0.8.1`)
- Official Steam Half-Life 2 (AppID `220`)

## Install

1. Download `GTA6-HL2-Mashup-v2.9.0.7z` from [Releases](../../releases/latest) and extract it.
2. Run `Install.bat` and select your VODKA folder, Steam Half-Life 2 folder, and a destination for `hl2-gta6` (~2.3 GB).
3. Run `Play-GTA6-HL2.bat`, launch GTA VI in VODKA, and press `F7`.

Updates are checked and applied automatically on launch (or run `Update.bat`). Run `Uninstall.bat` to remove.

## Build

VS 2022 (MSVC x64) + Windows SDK + [VISE SDK v0.8.0](https://github.com/letilav0/VISE/releases/tag/v0.8.0):

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File scripts\build_all.ps1
```

## License

No Rockstar Games or Valve files are included. [MIT](LICENSE) | VISE by [letilav0](https://github.com/letilav0/VISE) | Boosty: https://boosty.to/qbqbc
