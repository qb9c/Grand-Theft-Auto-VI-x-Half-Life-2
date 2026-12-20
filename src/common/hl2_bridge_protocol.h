#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Shared Memory & Control Protocol between GTA VI VISE plugin (host) and hl2-bridge.exe (guest)
// All structs are little-endian x64, fixed-size, pointer-free.

#define G6HL2_CONTROL_SHM_NAME L"Local\\GTA6HL2_Control_v2"
#define G6HL2_CONTROL_MAGIC    0x484C3243u /* "HL2C" */
#define G6HL2_PROTOCOL_VERSION 2u
#define G6HL2_CMD_RING_CAP     64u
#define G6HL2_MAX_OVERLAY_PROJS 8u

// All 11 Half-Life 2 weapons
typedef enum g6hl2_weapon_id {
    G6HL2_WEP_CROWBAR    = 0,  // weapon_crowbar
    G6HL2_WEP_PHYSCANNON = 1,  // weapon_physcannon (Gravity Gun)
    G6HL2_WEP_PISTOL     = 2,  // weapon_pistol
    G6HL2_WEP_357        = 3,  // weapon_357
    G6HL2_WEP_SMG1       = 4,  // weapon_smg1
    G6HL2_WEP_AR2        = 5,  // weapon_ar2
    G6HL2_WEP_SHOTGUN    = 6,  // weapon_shotgun
    G6HL2_WEP_CROSSBOW   = 7,  // weapon_crossbow
    G6HL2_WEP_FRAG       = 8,  // weapon_frag
    G6HL2_WEP_RPG        = 9,  // weapon_rpg
    G6HL2_WEP_BUGBAIT    = 10, // weapon_bugbait
    G6HL2_WEP_COUNT      = 11
} g6hl2_weapon_id_t;

typedef enum g6hl2_cmd_type {
    G6HL2_CMD_NONE               = 0,
    G6HL2_CMD_SELECT_WEAPON      = 1,  // arg0 = g6hl2_weapon_id_t (direct equip)
    G6HL2_CMD_PRIMARY_FIRE       = 2,  // arg0 = 1/0, arg1 = tap_ms
    G6HL2_CMD_SECONDARY_FIRE     = 3,  // arg0 = 1/0, arg1 = tap_ms
    G6HL2_CMD_RELOAD             = 4,
    G6HL2_CMD_GRAVGUN_HOLD       = 5,  // arg0 = 1 (grab invisible prop in HL2) / 0 (drop)
    G6HL2_CMD_GRAVGUN_PUNT       = 6,  // punt invisible prop in HL2 for 100% original blast VFX+SFX
    G6HL2_CMD_PLAY_SOUND         = 7,
    G6HL2_CMD_GRAVGUN_DRYFIRE    = 8,
    G6HL2_CMD_HL2_SLOT           = 9,  // arg0 = 1..6 (opens real HL2 top weapon selector!)
    G6HL2_CMD_HL2_WHEEL          = 10, // arg0 = +1 (invprev) / -1 (invnext)
    G6HL2_CMD_HL2_CONFIRM_WEAPON = 11, // arg0 = g6hl2_weapon_id_t (closes real HL2 menu instantly!)
    G6HL2_CMD_HL2_CANCEL_MENU    = 12, // closes real HL2 weapon menu immediately
    G6HL2_CMD_SYNC_HEALTH        = 13, // arg0 = health (1..100) synced to real HL2 HEALTH box
    G6HL2_CMD_SET_SUPER_GRAVGUN  = 14, // arg0 = 1 / 0 (legacy)
    G6HL2_CMD_PLAY_HL2_SFX       = 15, // arg0 = g6hl2_sfx_id_t
    G6HL2_CMD_VIEWMODEL_FOV      = 16, // arg0 = fov (40..100) from HL2 console
    G6HL2_CMD_IMPULSE_101        = 17, // re-grant suit/weapons via HL2 console
    G6HL2_CMD_SET_VIEWMODEL_VIS  = 18, // arg0 = 1 (show weapon) / 0 (holster during E-carry!)
    G6HL2_CMD_REFILL_WEP_AMMO    = 19, // arg0 = g6hl2_weapon_id_t (reserve top-up for sv_infinity_ammo 1)
    G6HL2_CMD_SHUTDOWN           = 99
} g6hl2_cmd_type_t;

typedef enum g6hl2_surface_id {
    G6HL2_SURF_CONCRETE = 0, // asphalt, pavement, concrete
    G6HL2_SURF_METAL    = 1, // metal, car roofs, grates, bridges
    G6HL2_SURF_DIRT     = 2, // dirt, soil, mud
    G6HL2_SURF_GRASS    = 3, // grass, bushes
    G6HL2_SURF_SAND     = 4, // Vice Beach sand
    G6HL2_SURF_WOOD     = 5, // wood docks, planks
    G6HL2_SURF_TILE     = 6, // interiors, tile, marble
    G6HL2_SURF_GRAVEL    = 7, // gravel, rocks
    G6HL2_SURF_WATER     = 8, // puddles, shallow water (slosh)
    G6HL2_SURF_CHAINLINK = 9,  // chainlink metal fences / gates
    G6HL2_SURF_SIGN      = 10, // street signs / hollow metal poles
    G6HL2_SURF_FLESH     = 11, // NPC / flesh impacts
    G6HL2_SURF_GLASS     = 12, // windows, car glass, glass cases
    G6HL2_SURF_PLASTIC   = 13, // plastic, fibreglass, rubber
    G6HL2_SURF_CARDBOARD = 14, // cardboard, paper, carpet, cloth
    G6HL2_SURF_ROCK      = 15  // rock, stone, brick, cobblestone
} g6hl2_surface_id_t;

typedef enum g6hl2_sfx_id {
    G6HL2_SFX_FOOTSTEP_1   = 1, // arg1 = g6hl2_surface_id_t
    G6HL2_SFX_FOOTSTEP_2   = 2,
    G6HL2_SFX_FOOTSTEP_3   = 3,
    G6HL2_SFX_FOOTSTEP_4   = 4,
    G6HL2_SFX_JUMP         = 5, // arg1 = g6hl2_surface_id_t
    G6HL2_SFX_LAND         = 6, // arg1 = g6hl2_surface_id_t
    G6HL2_SFX_FALL_PAIN    = 7,
    G6HL2_SFX_SUIT_SPRINT  = 8,
    G6HL2_SFX_CROWBAR_HIT  = 9,
    G6HL2_SFX_PAIN         = 10,
    G6HL2_SFX_NOCLIP        = 11,
    G6HL2_SFX_SUPER_CHARGE  = 12,
    G6HL2_SFX_SUPER_ZAP     = 13,
    G6HL2_SFX_BULLET_IMPACT = 14, // arg1 = g6hl2_surface_id_t
    G6HL2_SFX_AR2_DISSOLVE  = 15, // Combine ball NPC disintegration sound
    G6HL2_SFX_GRAV_HEAVY    = 16, // arg1 = 1 (car) / 2 (super-heavy plane/truck)
    G6HL2_SFX_GRAV_PUNT     = 17, // arg1 = 0 (light) / 1 (heavy)
    G6HL2_SFX_GRAV_DROP     = 18,
    G6HL2_SFX_USE_OK        = 19, // HL2Player.Use (common/wpn_select.wav)
    G6HL2_SFX_USE_DENY      = 20, // HL2Player.UseDeny (common/wpn_denyselect.wav)
    G6HL2_SFX_RPG_LAUNCH    = 21, // RPG rocketfire1 + rocket1 engine loop
    G6HL2_SFX_RPG_EXPLODE   = 22, // stopsound + HL2 explode3..5
    G6HL2_SFX_GREN_BOUNCE   = 23, // metal_grenade_impact_soft1..3
    G6HL2_SFX_GREN_TICK     = 24, // weapons/grenade/tick1.wav
    G6HL2_SFX_EXPLODE       = 25, // HL2 explode3..5
    G6HL2_SFX_AR2_BOUNCE    = 26, // energy_bounce1..2
    G6HL2_SFX_AR2_EXPLODE   = 27, // energy_sing_explosion2
    G6HL2_SFX_RPG_VOL       = 28, // arg1 = 1..10 live distance volume for RPG ambient_generic
    G6HL2_SFX_AMMO_PICKUP   = 29, // items/ammo_pickup.wav (impulse 101)
    G6HL2_SFX_WEP_EMPTY     = 30  // weapons/pistol/pistol_empty.wav (dryfire click)
} g6hl2_sfx_id_t;

typedef struct g6hl2_overlay_proj {
    uint32_t kind;   // 1 = FragGrenade, 2 = Ar2EnergyBall, 3 = RpgRocket
    float    x;      // normalized [0..1] screen X
    float    y;      // normalized [0..1] screen Y
    float    tx;     // motion trail tail screen X
    float    ty;     // motion trail tail screen Y
    float    dist;   // distance from camera (meters)
    float    life;   // age in seconds
    float    extra;  // Frag: fuse_frac [0..1]; AR2: bounce count; RPG: 0
} g6hl2_overlay_proj_t;

typedef struct g6hl2_cmd_entry {
    uint32_t seq;
    uint32_t type;
    int32_t  arg0;
    int32_t  arg1;
} g6hl2_cmd_entry_t;

// Flags written by GTA VI host plugin
enum {
    G6HL2_HOST_FLAG_ACTIVE          = 1u << 0, // HL2 mode enabled
    G6HL2_HOST_FLAG_SHOW_VIEWMODEL  = 1u << 1, // Show HL2 viewmodel overlay right now
    G6HL2_HOST_FLAG_FIRST_PERSON    = 1u << 2, // Player is in first-person
    G6HL2_HOST_FLAG_PAUSED          = 1u << 3, // GTA pause menu / cutscene
    G6HL2_HOST_FLAG_IN_VEHICLE      = 1u << 4, // Player inside vehicle
    G6HL2_HOST_FLAG_GROUNDED        = 1u << 5, // Player on ground
    G6HL2_HOST_FLAG_CROUCHING       = 1u << 6, // Player crouched
    G6HL2_HOST_FLAG_GRAVGUN_HOLDING = 1u << 7, // Gravity Gun currently holding an entity
    G6HL2_HOST_FLAG_RPG_LASER_ON    = 1u << 8, // RPG laser guidance active
    G6HL2_HOST_FLAG_ZOOMED          = 1u << 9, // Crossbow zoom active
    G6HL2_HOST_FLAG_SUPER_GRAVGUN   = 1u << 10, // Citadel Blue Super Gravity Gun active!
    G6HL2_HOST_FLAG_MENU_OPEN       = 1u << 11  // HL2 top weapon selector menu is open
};

// Flags written by hl2-bridge.exe
enum {
    G6HL2_BRIDGE_FLAG_ALIVE       = 1u << 0,
    G6HL2_BRIDGE_FLAG_HL2_READY   = 1u << 1,
    G6HL2_BRIDGE_FLAG_CAPTURING   = 1u << 2,
    G6HL2_BRIDGE_FLAG_OVERLAY_ON  = 1u << 3
};

typedef struct g6hl2_control_shm {
    uint32_t magic;
    uint32_t version;

    // Host -> Bridge (written by GTA VI VISE .asi)
    volatile uint32_t host_seq;        // monotonic heartbeat
    uint32_t host_pid;
    uint64_t host_hwnd;                // vodka.exe HWND for pixel-exact overlay tracking
    uint64_t host_qpc;                 // QueryPerformanceCounter timestamp
    uint32_t host_flags;               // G6HL2_HOST_FLAG_*
    uint32_t active_weapon;            // g6hl2_weapon_id_t
    float    player_speed_hu;          // horizontal speed in Source units/s (for viewmodel bob)
    float    view_yaw_delta;           // radians/frame (for 2D viewmodel inertia sway)
    float    view_pitch_delta;         // radians/frame
    float    recoil_kick;              // 0..1 visual kick
    float    rpg_laser_screen_x;       // normalized [0..1] screen position of laser dot
    float    rpg_laser_screen_y;
    float    grav_target_x;            // normalized [0..1] screen pos of Gravity Gun held entity
    float    grav_target_y;
    float    grav_punt_flash;          // 0..1 golden-orange punt shockwave flash
    float    ambient_r;                // live GTA VI world lighting on HL2 weapons!
    float    ambient_g;
    float    ambient_b;
    float    muzzle_flash_r;           // live weapon-fire self-illumination color
    float    muzzle_flash_g;
    float    muzzle_flash_b;
    float    muzzle_flash_strength;    // 0..1 decays rapidly after each shot
    float    viewmodel_scale;          // default 1.0f

    // Command ring (Host writes cmd_write_idx, Bridge advances cmd_read_idx)
    volatile uint32_t cmd_write_idx;
    volatile uint32_t cmd_read_idx;
    g6hl2_cmd_entry_t cmd_ring[G6HL2_CMD_RING_CAP];

    // Bridge -> Host status (written by hl2-bridge.exe)
    volatile uint32_t bridge_seq;
    uint32_t bridge_pid;
    uint32_t hl2_pid;
    uint32_t bridge_flags;             // G6HL2_BRIDGE_FLAG_*
    uint32_t hl2_working_set_mb;       // live HL2 RAM usage (MB)
    uint32_t hl2_private_mb;           // live HL2 commit (MB)
    float    overlay_fps;              // live compositing FPS
    volatile int32_t wheel_steps;      // cumulative mouse wheel notches (+up, -down) while vodka focused
    volatile int32_t mouse_dx;         // cumulative 1:1 Raw Mouse X delta (zero-bob HL2 FP camera!)
    volatile int32_t mouse_dy;         // cumulative 1:1 Raw Mouse Y delta
    uint32_t overlay_proj_count;
    g6hl2_overlay_proj_t overlay_projs[G6HL2_MAX_OVERLAY_PROJS];
    float    rpg_rocket_vol;           // live [0..1] distance-attenuated RPG rocket engine volume
    float    leech_bite_vol;           // live [0..1] HL2 leech biting loop volume (deep water >= 5m)
    float    leech_churn_vol;          // live [0..1] HL2 leech water churn loop volume
    uint32_t reserved[1];
} g6hl2_control_shm_t;

#ifdef __cplusplus
}
#endif
