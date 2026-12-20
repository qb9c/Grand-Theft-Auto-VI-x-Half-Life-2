// gta6-hl2-mashup.asi
// VISE ABI 1.8 Native C++20 Plugin for GTA VI (1.0.2.1 under VODKA)
// v1.1.0:
//   - Hides player ped (Jason/Lucia) & GTA weapon completely in HL2 mode (restored in vehicles/cutscenes/F3)
//   - Rewritten smooth Source SDK 2013 kinematic movement (ABH, Auto-Bhop, Air-Strafe, Step-Up, Wall Slide)
//     with full GTA VI foot-locomotion suppression (zero Shift+A/D turning, zero jump-in-place)
//   - Authentic Half-Life 2 Amber HUD (HEALTH, SUIT, AUX POWER pips, AMMO, ABH speedometer)
//   - Authentic Half-Life 2 6-Bucket Top Weapon Selector (keys 1-6 + Mouse Wheel Up/Down + [ / ])
//   - All 11 Half-Life 2 weapons with full GTA VI physics/combat (Crowbar, Gravity Gun, RPG, AR2, etc.)

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>

#include <vise.hpp>
#include <vise_game.hpp>
#include <vise_natives.hpp>

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../common/hl2_bridge_protocol.h"
#include "../common/source_movement.hpp"

namespace {

struct WeaponSpec {
    g6hl2_weapon_id_t id;
    int         bucket;      // HL2 slot bucket 0..5 (keys 1..6)
    int         slot_in_bkt; // 0 or 1 inside bucket
    const char* display_name;
    const char* short_tag;
    const char* ammo_label;
    float       primary_cooldown;
    float       secondary_cooldown;
    float       reload_time; // Authentic HL2 reload duration (blocks firing during reload!)
    bool        primary_auto;
};

// Exact Half-Life 2 6-bucket weapon layout & reload durations!
static constexpr WeaponSpec kWeapons[G6HL2_WEP_COUNT] = {
    { G6HL2_WEP_CROWBAR,    0, 0, "CROWBAR",      "CROWBAR",   "MELEE",  0.36f, 0.40f, 0.00f, true  },
    { G6HL2_WEP_PHYSCANNON, 0, 1, "GRAVITY GUN",  "GRAV GUN",  "ENERGY", 0.35f, 0.25f, 0.00f, false },
    { G6HL2_WEP_PISTOL,     1, 0, "9MM PISTOL",   "9MM",       "18/150", 0.14f, 0.25f, 1.45f, false },
    { G6HL2_WEP_357,        1, 1, ".357 MAGNUM",  ".357 MAG",  "6/12",   0.65f, 0.40f, 3.45f, false },
    { G6HL2_WEP_SMG1,       2, 0, "SMG",          "SMG1",      "45/225", 0.08f, 1.10f, 1.55f, true  },
    { G6HL2_WEP_AR2,        2, 1, "PULSE RIFLE",  "AR2",       "30/60",  0.10f, 1.60f, 1.45f, true  },
    { G6HL2_WEP_SHOTGUN,    3, 0, "SHOTGUN",      "SHOTGUN",   "6/30",   0.62f, 0.95f, 1.95f, false },
    { G6HL2_WEP_CROSSBOW,   3, 1, "CROSSBOW",     "CROSSBOW",  "1/10",   1.15f, 0.25f, 1.85f, false },
    { G6HL2_WEP_FRAG,       4, 0, "FRAG GRENADE", "GRENADE",   "5",      1.35f, 1.35f, 0.00f, false },
    { G6HL2_WEP_RPG,        4, 1, "RPG LAUNCHER", "RPG",       "3",      1.45f, 0.25f, 0.00f, false },
    { G6HL2_WEP_BUGBAIT,    5, 0, "BUGBAIT",      "BUGBAIT",   "PHEROPOD", 0.85f, 0.60f, 0.00f, false },
};

static constexpr int kBucketCount = 6;

enum class ProjKind {
    SmgGrenade,
    Ar2EnergyBall,
    CrossbowBolt,
    FragGrenade,
    RpgRocket,
    BugbaitPod
};

struct Projectile {
    ProjKind kind{};
    vise::Vec3 pos{};
    vise::Vec3 vel{};
    float life       = 0.0f;
    float max_life   = 4.0f;
    int   bounces    = 0;
    float screen_x   = 0.5f;
    float screen_y   = 0.5f;
    float tail_x     = 0.5f;
    float tail_y     = 0.5f;
    float cam_dist   = 5.0f;
    bool  on_screen  = false;
    bool  held_by_e  = false; // Picked up by player with E (+use) or Gravity Gun!
    bool  on_ground  = false;
    float next_tick  = 0.28f; // Next HL2 grenade LED tick sound time
    float smoke_cd   = 0.0f;  // GTA VI 3D volumetric smoke puff cadence for RPG rocket
    vise::Vec3 trail[8]{};    // Curved 3D world trail for HL2 red grenade ribbon!
    int        trail_len = 0;
    float      trail_cd  = 0.0f;
};

struct BulletDecal {
    vise::Vec3 pos{};
    bool       is_crowbar = false;
    bool       is_metal   = false;
    float      life       = 0.0f;
};

struct DissolvingPed {
    vise::NativeHandle ped{};
    vise::Vec3         pos{};
    float              timer = 0.0f;
    float              max_t = 0.85f;
};

struct PinnedPed {
    vise::NativeHandle ped{};
    vise::Vec3         bolt_dir{};
    vise::Vec3         pin_pos{};
    float              timer  = 0.0f;
    float              max_t  = 16.0f;
    bool               pinned = false;
};

struct HudSnapshot {
    bool  active;
    bool  bridge_connected;
    bool  classic_bhop;
    bool  noclip;
    bool  grav_holding;
    bool  super_gravgun;
    float grav_tx;
    float grav_ty;
    bool  rpg_laser_on;
    float rpg_laser_x;
    float rpg_laser_y;
    int   health;
    float hp_damage_flash;
    float aux_power;
    int   cur_weapon;
    int   pending_weapon;
    bool  menu_open;
    int   clip_ammo;
    int   clip_max;
    int   reserve_ammo;
    int   alt_ammo;
    bool  has_ammo;
    bool  has_alt;
    float ammo_flash;
    float hitmarker_t;
    int   bhop_chain;
    float speed_hu;
    uint32_t hl2_ws_mb;
    float overlay_fps;
    float banner_timer;
    char  banner_text[96];

    struct ProjMarker {
        float x, y;
        float tx, ty;
        float dist;
        ProjKind kind;
        float life;
    };
    int marker_count;
    ProjMarker markers[16];

    struct DecalMarker {
        float x, y;
        float dist;
        bool  is_crowbar;
        bool  is_metal;
        float alpha;
    };
    int decal_count;
    DecalMarker decals[48];

    struct DissolveMarker {
        float x, y;
        float dist;
        float progress;
    };
    int dissolve_count;
    DissolveMarker dissolves[8];

    struct PinnedBoltMarker {
        float x, y;
        float tx, ty;
        float dist;
    };
    int pinned_bolt_count;
    PinnedBoltMarker pinned_bolts[8];

    struct FragTrailMarker {
        int   pts;
        float x[8];
        float y[8];
        float dist;
    };
    int frag_trail_count;
    FragTrailMarker frag_trails[4];

    struct RpgSmokeMarker {
        int   pts;
        float x[8];
        float y[8];
        float dist[8];
    };
    int rpg_smoke_count;
    RpgSmokeMarker rpg_smokes[4];

    // HL2 deep-water leech swarm & HL2 ~ Developer Console HUD state
    float leech_swarm;      // 0..1 intensity
    float leech_bite_flash; // 0..1 crimson bite flash
    float leech_time;

    bool  console_open;
    int   console_cursor;
    char  console_input[104];
    int   console_line_count;
    char  console_lines[16][112];
};

// Plugin global state
vise::Host        g_host(nullptr);
vise_handle_t     g_tick_handle{};
vise_handle_t     g_hud_handle{};

HANDLE                g_shm_handle = nullptr;
g6hl2_control_shm_t*  g_shm        = nullptr;
uint32_t              g_cmd_seq    = 1;
int32_t               g_last_wheel = 0;

g6hl2::SourceMovementSim g_move{};
bool   g_hl2_active         = true;
bool   g_noclip             = false;
bool   g_super_gravgun      = false;
bool   g_ped_hidden_by_us   = false;
int    g_current_weapon     = G6HL2_WEP_PHYSCANNON;
int    g_pending_weapon     = G6HL2_WEP_PHYSCANNON;
bool   g_menu_open          = false;
float  g_menu_timeout       = 0.0f;
int    g_last_synced_hp     = -1;
bool   g_bridge_was_ready   = false;
bool   g_was_unfocused      = false;
float  g_alttab_grace_t     = 0.0f;
float  g_blast_shield_t     = 0.0f;
float  g_fall_shield_t      = 0.0f;
int    g_last_rpg_vol       = -1;
float  g_rpg_vol_cd         = 0.0f;
uint32_t g_blood_wep_hash   = 0u;
bool   g_checked_blood_wep  = false;
vise::NativeHandle g_e_held_obj{};
float              g_e_orig_pitch = 0.0f;
float              g_e_orig_roll  = 0.0f;
float              g_e_rel_yaw    = 0.0f;
float              g_e_cur_yaw    = 0.0f;
bool               g_viewmodel_holstered = false;
bool               g_law_init_done       = false;

// Authentic Half-Life 2 ~ Developer Console state (protected by g_con_mutex across WndProc/tick/HUD)
std::mutex               g_con_mutex;
std::atomic<bool>        g_console_open{false};
bool                     g_console_prev_open = false;
float                    g_con_close_grace_t = 0.0f;
HWND                     g_hooked_hwnd       = nullptr;
WNDPROC                  g_orig_wndproc      = nullptr;
std::string              g_con_input;
int                      g_con_cursor        = 0;
std::vector<std::string> g_con_lines;
std::vector<std::string> g_con_history;
int                      g_con_hist_idx      = -1;
std::vector<std::string> g_con_pending_cmds;
struct KeyBind {
    int         vk = 0;
    std::string key_name;
    std::string command;
    bool        prev_down = false;
};
std::vector<KeyBind>     g_key_binds;
bool                     g_sv_cheats         = false;
bool                     g_sv_infinity_ammo  = false; // Default OFF: when 1, reserve/alt/throwables never deplete (reloads stay!)
bool                     g_console_god       = false;
bool                     g_console_buddha    = false;
float                    g_host_timescale    = 1.0f;
float                    g_custom_gravity    = -1.0f; // < 0 = mode default (600 HL2 / 800 HL1)
float                    g_sv_noclipspeed    = 5.0f;  // Classic HL2 sv_noclipspeed (def. 5.0)

// HL2 deep-water leech swarm easter egg (>= 5m water depth)
float  g_leech_time         = 0.0f;
float  g_leech_swarm_str    = 0.0f;
float  g_leech_churn_vol    = 0.0f;
float  g_leech_bite_vol     = 0.0f;
float  g_leech_bite_cd      = 0.0f;
float  g_leech_bite_flash   = 0.0f;
float  g_cached_water_depth = 0.0f;
int    g_water_depth_tick   = 0;
float  g_hp_damage_flash    = 0.0f;
float  g_suppress_postfx_t  = 0.0f;
float  g_ammo_flash         = 0.0f;
int    g_clip_ammo[G6HL2_WEP_COUNT]    = { 0, 0, 18,  6,  45, 30,  6,  1, 5, 3, 0 };
int    g_clip_max[G6HL2_WEP_COUNT]     = { 0, 0, 18,  6,  45, 30,  6,  1, 5, 3, 0 };
int    g_reserve_ammo[G6HL2_WEP_COUNT] = { 0, 0, 150, 12, 225, 60, 30, 10, 0, 0, 0 };
int    g_alt_ammo[G6HL2_WEP_COUNT]     = { 0, 0, 0,   0,  3,   3,  0,  0, 0, 0, 0 };
float  g_reload_timer       = 0.0f;
int    g_reload_wep         = -1;
float  g_empty_autoswitch_t = 0.0f;
float  g_empty_sfx_cd       = 0.0f;
int    g_ped_kill_streak    = 0;
float  g_ped_kill_streak_t  = 0.0f;
bool   g_rpg_laser_on       = true;
bool   g_crossbow_zoomed    = false;
int32_t g_zoom_cam          = 0;

vise::NativeHandle g_held_entity{};
float              g_held_dist       = 3.4f;
float              g_held_rel_yaw    = 0.0f;
float              g_held_cur_yaw    = 0.0f;
float              g_held_orig_pitch = 0.0f;
float              g_held_orig_roll  = 0.0f;
int                g_held_weight_cls = 0; // 0 = light/ped, 1 = car, 2 = heavy truck/plane/boat
float              g_held_mass_scale = 1.0f;
float              g_held_punt_spd   = 36.0f;
float              g_held_punt_vz    = 1.6f;
float              g_held_kp         = 10.5f;
float              g_held_max_pull   = 22.0f;
vise::Vec3         g_held_smooth_target{};
bool               g_held_have_smooth = false;
bool               g_held_is_vehicle  = false;
bool               g_held_is_ped      = false;
float              g_ragdoll_recheck_cd = 0.0f;
float              g_door_interact_t  = 0.0f;
bool               g_prev_fkey        = false;
bool               g_minimap_hidden   = false;
int                g_stream_tick      = 0;
struct SpinProp {
    vise::NativeHandle handle{};
    vise::Vec3         rot{};
    vise::Vec3         ang_vel{};
    vise::Vec3         prev_vel{};
    float              age        = 0.0f;
    float              ttl        = 0.0f;
    float              low_vel_t  = 0.0f;
    float              flat_z_t   = 0.0f;
    bool               is_veh     = false;
    bool               have_prev  = false;
};
std::vector<BulletDecal>   g_decals;
std::vector<DissolvingPed> g_dissolving;
std::vector<PinnedPed>     g_pinned_peds;
std::vector<SpinProp>      g_spin_props;

static void show_banner(const char* text, float seconds = 2.2f);
static void push_bridge_cmd(g6hl2_cmd_type_t type, int32_t arg0 = 0, int32_t arg1 = 0);

// Moving-platform / car-surfing ground entity tracker (exact Source m_hGroundEntity physics!)
vise::NativeHandle g_ground_ent{};
vise::Vec3         g_ground_ent_prev_pos{};
vise::Vec3         g_ground_ent_vel{};
bool               g_have_ground_ent = false;

// Live world lighting + dynamic weapon fire light
float g_amb_r = 1.0f, g_amb_g = 1.0f, g_amb_b = 1.0f;
float g_target_amb_r = 1.0f, g_target_amb_g = 1.0f, g_target_amb_b = 1.0f;
int   g_light_probe_tick = 0;
float g_muzzle_r = 1.0f, g_muzzle_g = 0.72f, g_muzzle_b = 0.28f;
float g_muzzle_str = 0.0f;

// HL2 sound step / fall / sprint trackers
float g_step_dist_hu    = 0.0f;
int   g_step_idx        = 0;
float g_prev_air_vz     = 0.0f;
bool  g_was_grounded    = true;
bool  g_prev_shift      = false;
float g_sprint_sfx_cd   = 0.0f;
float g_pain_sfx_cd     = 0.0f;
float g_step_sfx_cd     = 0.0f;
float g_impact_sfx_cd    = 0.0f;
float g_gunshot_alert_cd = 0.0f;
bool  g_auto_fire_held   = false;
int   g_hud_hide_tick   = 0;
g6hl2_surface_id_t g_cur_surface = G6HL2_SURF_CONCRETE;
int   g_surf_probe_tick = 0;

float g_pri_cd          = 0.0f;
float g_sec_cd          = 0.0f;
float g_recoil_kick     = 0.0f;
float g_grav_punt_flash = 0.0f;
float g_grav_tx         = 0.5f;
float g_grav_ty         = 0.5f;
float g_abh_flash_t     = 0.0f;
float g_afh_flash_t     = 0.0f;
float g_ramp_flash_t    = 0.0f;
float g_water_skim_t         = 0.0f;
float g_water_sfx_cd         = 0.0f;
float g_water_entry_speed_hu = 0.0f;
bool  g_in_water_skim        = false;
float g_hitmarker_t     = 0.0f;
float g_banner_t        = 0.0f;
float g_hud_time        = 0.0f;
char  g_banner_msg[96]  = "HL2 v1.7 [F7: 1st Person | G: Super GravGun | N: Noclip | E: Grab Grenade]";

LARGE_INTEGER g_qpf{};
LARGE_INTEGER g_last_qpc{};
bool          g_have_qpc = false;

bool g_prev_lmb   = false;
bool g_prev_rmb   = false;
bool g_prev_space = false;
bool g_prev_r     = false;
bool g_prev_e     = false;
bool g_prev_f3    = false;
bool g_prev_f2    = false;
bool g_prev_n     = false;
bool g_prev_g     = false;
bool g_prev_bkt[kBucketCount]{};
bool g_prev_pgup  = false;
bool g_prev_pgdn  = false;
bool g_prev_lbr   = false;
bool g_prev_rbr   = false;

float g_prev_yaw   = 0.0f;
float g_prev_pitch = 0.0f;
bool  g_have_prev_cam = false;
bool  g_sent_initial_weapon = false;

std::vector<Projectile> g_projectiles;

HudSnapshot       g_hud_buf[2]{};
std::atomic<int>  g_hud_idx{0};

static inline float vec_len(vise::Vec3 v) noexcept {
    return std::sqrt(v.x * v.x + v.y * v.y + v.z * v.z);
}
static inline vise::Vec3 vec_norm(vise::Vec3 v) noexcept {
    float l = vec_len(v);
    if (l < 1e-5f) return {0.0f, 1.0f, 0.0f};
    return {v.x / l, v.y / l, v.z / l};
}
static inline vise::Vec3 vec_add(vise::Vec3 a, vise::Vec3 b) noexcept {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
}
static inline vise::Vec3 vec_sub(vise::Vec3 a, vise::Vec3 b) noexcept {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
}
static inline vise::Vec3 vec_scale(vise::Vec3 a, float s) noexcept {
    return {a.x * s, a.y * s, a.z * s};
}
static inline float vec_dot(vise::Vec3 a, vise::Vec3 b) noexcept {
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

static void show_banner(const char* text, float seconds) {
    std::snprintf(g_banner_msg, sizeof(g_banner_msg), "%s", text);
    g_banner_t = seconds;
}

static bool key_down(int vk) {
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

static void open_shared_memory() {
    if (g_shm) return;
    g_shm_handle = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(g6hl2_control_shm_t), G6HL2_CONTROL_SHM_NAME);
    if (!g_shm_handle) return;
    bool created = (GetLastError() != ERROR_ALREADY_EXISTS);
    g_shm = static_cast<g6hl2_control_shm_t*>(
        MapViewOfFile(g_shm_handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(g6hl2_control_shm_t)));
    if (!g_shm) {
        CloseHandle(g_shm_handle);
        g_shm_handle = nullptr;
        return;
    }
    if (created || g_shm->magic != G6HL2_CONTROL_MAGIC) {
        std::memset(g_shm, 0, sizeof(g6hl2_control_shm_t));
        g_shm->magic = G6HL2_CONTROL_MAGIC;
        g_shm->version = G6HL2_PROTOCOL_VERSION;
        g_shm->ambient_r = g_shm->ambient_g = g_shm->ambient_b = 1.0f;
        g_shm->viewmodel_scale = 1.0f;
    }
    g_shm->host_pid = GetCurrentProcessId();
    g_last_wheel = g_shm->wheel_steps;
}

static void push_bridge_cmd(g6hl2_cmd_type_t type, int32_t arg0, int32_t arg1) {
    if (!g_shm) return;
    uint32_t idx = g_shm->cmd_write_idx;
    auto& slot = g_shm->cmd_ring[idx % G6HL2_CMD_RING_CAP];
    slot.seq  = g_cmd_seq++;
    slot.type = static_cast<uint32_t>(type);
    slot.arg0 = arg0;
    slot.arg1 = arg1;
    MemoryBarrier();
    g_shm->cmd_write_idx = idx + 1;
}

static HWND get_own_game_hwnd() {
    static HWND cached = nullptr;
    if (cached && IsWindow(cached) && IsWindowVisible(cached)) return cached;
    struct S { DWORD pid; HWND out; } s{GetCurrentProcessId(), nullptr};
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* p = reinterpret_cast<S*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == p->pid && IsWindowVisible(h)) {
            RECT r{};
            GetClientRect(h, &r);
            if (r.right >= 640 && r.bottom >= 360) {
                p->out = h;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&s));
    cached = s.out;
    return cached;
}

static void trigger_muzzle_light(float r, float g, float b, float strength = 1.0f) {
    g_muzzle_r = r;
    g_muzzle_g = g;
    g_muzzle_b = b;
    g_muzzle_str = std::max(g_muzzle_str, strength);
}

// Binary-verified GTA VI 1.0.2.1 raycast returning exact RAGE phMaterial JOAAT32 hash!
// Verified from game_scarlett_master.exe @ 0x14445F320 + 0x144483120:
//   SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL (0xCB8BC0376085ADD5, 6 cells):
//     shape(i32), &did_hit(i32*), &coords(alignas(16) AlignedVec3*),
//     &normal(alignas(16) AlignedVec3*), &mat_hash(u32*), &entity(alignas(16) NativeHandle*)
struct MatRaycastHit {
    bool               hit = false;
    vise::Vec3         coords{};
    vise::Vec3         normal{};
    uint32_t           material_hash = 0u;
    vise::NativeHandle entity{};
};

static std::optional<MatRaycastHit> raycast_with_material(
    vise::game::NativeInvoker inv,
    vise::Vec3 from,
    vise::Vec3 to,
    int32_t flags = -1,
    vise::NativeHandle ignore_entity = {},
    int32_t options = 4)
{
    const auto shape = inv.try_call<int32_t>(
        vise::natives::SHAPETEST::START_EXPENSIVE_SYNCHRONOUS_SHAPE_TEST_LOS_PROBE,
        from, to, flags, ignore_entity, options);
    if (!shape.has_value() || *shape == 0)
        return std::nullopt;

    int32_t did_hit = 0;
    alignas(16) vise::game::AlignedVec3 hit_coords{};
    alignas(16) vise::game::AlignedVec3 hit_normal{};
    uint32_t mat_hash = 0u;
    alignas(16) vise::NativeHandle hit_entity{};

    const auto status = inv.try_call<int32_t>(
        vise::natives::SHAPETEST::GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL,
        *shape, &did_hit, &hit_coords, &hit_normal, &mat_hash, &hit_entity);
    if (!status.has_value() || *status != 2)
        return std::nullopt;

    return MatRaycastHit{
        did_hit != 0,
        hit_coords.to_vec3(),
        hit_normal.to_vec3(),
        mat_hash,
        hit_entity,
    };
}

// Complete Rockstar RAGE phMaterial JOAAT32 -> HL2 surface mapping (every GTA VI material!)
static std::optional<g6hl2_surface_id_t> classify_gta_material_hash(uint32_t h) {
    if (h == 0u) return std::nullopt;
    using vise::game::joaat32;
    switch (h) {
    // Glass (windows, store glass, car windshields, bottles, screens)
    case joaat32("GLASS"):
    case joaat32("GLASS_SHOOT_THROUGH"):
    case joaat32("GLASS_BULLETPROOF"):
    case joaat32("GLASS_OPAQUE"):
    case joaat32("GLASS_WINDOW"):
    case joaat32("GLASS_STRONG"):
    case joaat32("GLASS_WEAK"):
    case joaat32("GLASS_MEDIUM"):
    case joaat32("GLASS_PANE"):
    case joaat32("GLASS_PANEL"):
    case joaat32("GLASS_DOOR"):
    case joaat32("WINDOW_GLASS"):
    case joaat32("SHOP_GLASS"):
    case joaat32("STORE_GLASS"):
    case joaat32("PERSPEX"):
    case joaat32("EMISSIVE_GLASS"):
    case joaat32("TVSCREEN"):
    case joaat32("CAR_GLASS_WEAK"):
    case joaat32("CAR_GLASS_MEDIUM"):
    case joaat32("CAR_GLASS_STRONG"):
    case joaat32("CAR_GLASS_BULLETPROOF"):
    case joaat32("CAR_GLASS_OPAQUE"):
        return G6HL2_SURF_GLASS;

    // Chainlink / wire fences
    case joaat32("METAL_CHAINLINK"):
    case joaat32("METAL_CHAINLINK_SMALL"):
    case joaat32("METAL_CHAINLINK_LARGE"):
    case joaat32("CHAINLINK_SMALL"):
    case joaat32("CHAINLINK_LARGE"):
    case joaat32("CHAINLINK_FENCE"):
    case joaat32("FENCE_CHAINLINK"):
    case joaat32("FENCE_WIRE"):
    case joaat32("FENCE_METAL"):
    case joaat32("METAL_FENCE"):
    case joaat32("METAL_GRATE"):
    case joaat32("METAL_MESH"):
    case joaat32("WIRE_MESH"):
    case joaat32("WIRE"):
    case joaat32("BARBED_WIRE"):
    case joaat32("RAZOR_WIRE"):
    case joaat32("PHYS_ELECTRIC_FENCE"):
    case joaat32("PHYS_BARBED_WIRE"):
    case joaat32("CHAINLINK"):
    case joaat32("WIRE_FENCE"):
        return G6HL2_SURF_CHAINLINK;

    // Hollow metal signs / ducts / grates / garage doors
    case joaat32("METAL_HOLLOW_SMALL"):
    case joaat32("METAL_HOLLOW_MEDIUM"):
    case joaat32("METAL_HOLLOW_LARGE"):
    case joaat32("METAL_DUCT"):
    case joaat32("METAL_GARAGE_DOOR"):
        return G6HL2_SURF_SIGN;

    // Solid metal / cars / bridges / poles / railings
    case joaat32("METAL"):
    case joaat32("METAL_SOLID_SMALL"):
    case joaat32("METAL_SOLID_MEDIUM"):
    case joaat32("METAL_SOLID_LARGE"):
    case joaat32("METAL_CORRUGATED_IRON"):
    case joaat32("METAL_GRILLE"):
    case joaat32("METAL_RAILING"):
    case joaat32("METAL_MANHOLE"):
    case joaat32("METAL_SOLID_ROAD_SURFACE"):
    case joaat32("CAR_METAL"):
    case joaat32("CAR_ENGINE"):
    case joaat32("VFX_METAL_ELECTRIFIED"):
    case joaat32("VFX_METAL_WATER_TOWER"):
    case joaat32("VFX_METAL_STEAM"):
    case joaat32("VFX_METAL_FLAME"):
    case joaat32("PHYS_ELECTRIC_METAL"):
    case joaat32("PHYS_CASTER"):
    case joaat32("PHYS_CASTER_RUSTY"):
    case joaat32("SHEET_METAL"):
    case joaat32("METAL_SHEET"):
    case joaat32("CORRUGATED_METAL"):
    case joaat32("ALUMINIUM"):
    case joaat32("STEEL"):
    case joaat32("IRON"):
        return G6HL2_SURF_METAL;

    // Wood / houses / siding / docks / crates / trees / bushes
    case joaat32("WOOD"):
    case joaat32("WOOD_PLANK"):
    case joaat32("WOOD_SIDING"):
    case joaat32("WOOD_CLADDING"):
    case joaat32("WOOD_PANEL"):
    case joaat32("WOOD_BOARD"):
    case joaat32("WOOD_SHINGLE"):
    case joaat32("WOOD_TRIM"):
    case joaat32("WOOD_DOOR"):
    case joaat32("WOOD_FENCE"):
    case joaat32("WOOD_POST"):
    case joaat32("WOOD_DECK"):
    case joaat32("WOOD_BEAM"):
    case joaat32("WOOD_PAINTED"):
    case joaat32("WOOD_DRY"):
    case joaat32("WOOD_WEATHERED"):
    case joaat32("WOOD_FRAME"):
    case joaat32("WOOD_ROOF"):
    case joaat32("WOOD_WALL"):
    case joaat32("WOOD_STAIRS"):
    case joaat32("WOOD_PORCH"):
    case joaat32("WOOD_RAIL"):
    case joaat32("WOOD_CRATE"):
    case joaat32("WOOD_BOX"):
    case joaat32("WOOD_BARREL"):
    case joaat32("WOOD_BENCH"):
    case joaat32("WOOD_TABLE"):
    case joaat32("WOOD_CHAIR"):
    case joaat32("WOOD_FLOOR"):
    case joaat32("WOOD_PALLET"):
    case joaat32("WOOD_DOCK"):
    case joaat32("WOOD_PIER"):
    case joaat32("PLYWOOD"):
    case joaat32("TIMBER"):
    case joaat32("LUMBER"):
    case joaat32("CEDAR"):
    case joaat32("PINE"):
    case joaat32("OAK"):
    case joaat32("CLAPBOARD"):
    case joaat32("SIDING"):
    case joaat32("VINYL_SIDING"):
    case joaat32("LOG"):
    case joaat32("LOGS"):
    case joaat32("BAMBOO"):
    case joaat32("WICKER"):
    case joaat32("PALM_BARK"):
    case joaat32("PALM_TRUNK"):
    case joaat32("WOOD_SOLID_SMALL"):
    case joaat32("WOOD_SOLID_MEDIUM"):
    case joaat32("WOOD_SOLID_LARGE"):
    case joaat32("WOOD_SOLID_POLISHED"):
    case joaat32("WOOD_FLOOR_DUSTY"):
    case joaat32("WOOD_HOLLOW_SMALL"):
    case joaat32("WOOD_HOLLOW_MEDIUM"):
    case joaat32("WOOD_HOLLOW_LARGE"):
    case joaat32("WOOD_CHIPBOARD"):
    case joaat32("WOOD_OLD_CREAKY"):
    case joaat32("WOOD_HIGH_DENSITY"):
    case joaat32("WOOD_LATTICE"):
    case joaat32("WOOD_HIGH_FRICTION"):
    case joaat32("TREE_BARK"):
    case joaat32("TREE"):
    case joaat32("TREE_LEAVES"):
    case joaat32("PALM"):
    case joaat32("PALM_LEAVES"):
    case joaat32("PALM_FROND"):
    case joaat32("PALM_FRONDS"):
    case joaat32("TWIGS"):
    case joaat32("BRANCHES"):
    case joaat32("WOODCHIPS"):
    case joaat32("BUSH"):
    case joaat32("BUSH_SOFT"):
    case joaat32("BUSH_HARD"):
    case joaat32("BUSHES"):
    case joaat32("BUSHES_SOFT"):
    case joaat32("BUSHES_NOINST"):
    case joaat32("GRASS_BUSHES"):
    case joaat32("WOOD_BUSH"):
    case joaat32("FOLIAGE"):
    case joaat32("FOLIAGE_SOFT"):
    case joaat32("FOLIAGE_DENSE"):
    case joaat32("HEDGE"):
    case joaat32("SHRUB"):
    case joaat32("PLANT"):
    case joaat32("PLANTS"):
    case joaat32("VEGETATION"):
    case joaat32("VINES"):
    case joaat32("FERN"):
    case joaat32("LEAVES"):
    case joaat32("LEAVES_SOFT"):
    case joaat32("LEAVES_DRY"):
    case joaat32("VFX_WOOD_BEER_BARREL"):
    case joaat32("SLATTED_BLINDS"):
        return G6HL2_SURF_WOOD;

    // Tile / ceramic / marble / plaster / interior walls & floors
    case joaat32("TILE"):
    case joaat32("CERAMIC"):
    case joaat32("CERAMIC_TILE"):
    case joaat32("ROOF_TILE"):
    case joaat32("MARBLE"):
    case joaat32("MARBLE_TILE"):
    case joaat32("PORCELAIN"):
    case joaat32("LINOLEUM"):
    case joaat32("LAMINATE"):
    case joaat32("PLASTER_SOLID"):
    case joaat32("PLASTER_BRITTLE"):
    case joaat32("DRYWALL"):
    case joaat32("STUCCO"):
        return G6HL2_SURF_TILE;

    // Concrete / tarmac / asphalt / runways / sidewalks / plazas / parking lots
    case joaat32("CONCRETE"):
    case joaat32("CONCRETE_PAVEMENT"):
    case joaat32("CONCRETE_POTHOLE"):
    case joaat32("CONCRETE_DUSTY"):
    case joaat32("CONCRETE_WET"):
    case joaat32("CONCRETE_SMOOTH"):
    case joaat32("CONCRETE_ROUGH"):
    case joaat32("CONCRETE_FLOOR"):
    case joaat32("CONCRETE_SLAB"):
    case joaat32("CONCRETE_SIDEWALK"):
    case joaat32("CONCRETE_PARKING"):
    case joaat32("CONCRETE_CLEAN"):
    case joaat32("CONCRETE_DIRTY"):
    case joaat32("CONCRETE_CRACKED"):
    case joaat32("CONCRETE_WALL"):
    case joaat32("CONCRETE_RUNWAY"):
    case joaat32("TARMAC"):
    case joaat32("TARMAC_PAINTED"):
    case joaat32("TARMAC_POTHOLE"):
    case joaat32("TARMAC_WET"):
    case joaat32("TARMAC_DRY"):
    case joaat32("TARMAC_AIRPORT"):
    case joaat32("TARMAC_RUNWAY"):
    case joaat32("TARMAC_ROUGH"):
    case joaat32("TARMAC_SMOOTH"):
    case joaat32("ASPHALT"):
    case joaat32("ASPHALT_SMOOTH"):
    case joaat32("ASPHALT_ROUGH"):
    case joaat32("ASPHALT_CRACKED"):
    case joaat32("ASPHALT_WET"):
    case joaat32("ASPHALT_DRY"):
    case joaat32("ASPHALT_PAINTED"):
    case joaat32("ASPHALT_RUNWAY"):
    case joaat32("ASPHALT_ROAD"):
    case joaat32("ROAD"):
    case joaat32("ROAD_SURFACE"):
    case joaat32("RUNWAY"):
    case joaat32("AIRPORT_RUNWAY"):
    case joaat32("AIRPORT_TARMAC"):
    case joaat32("APRON"):
    case joaat32("SIDEWALK"):
    case joaat32("PAVEMENT"):
    case joaat32("CARPARK"):
    case joaat32("PARKING_LOT"):
    case joaat32("BITUMEN"):
    case joaat32("MACADAM"):
    case joaat32("FLAGSTONE"):
    case joaat32("STONE_SLAB"):
    case joaat32("PLAZA"):
    case joaat32("COURTYARD"):
    case joaat32("RUMBLE_STRIP"):
    case joaat32("PAVING_SLABS"):
    case joaat32("BRICK_PAVEMENT"):
    case joaat32("BREEZE_BLOCK"):
    case joaat32("ROOF_FELT"):
    case joaat32("STUNT_RAMP_SURFACE"):
        return G6HL2_SURF_CONCRETE;

    // Rock / stone / brick / cobblestone
    case joaat32("ROCK"):
    case joaat32("ROCK_MOSSY"):
    case joaat32("ROCK_NOINST"):
    case joaat32("STONE"):
    case joaat32("COBBLESTONE"):
    case joaat32("BRICK"):
    case joaat32("SANDSTONE_SOLID"):
    case joaat32("SANDSTONE_BRITTLE"):
        return G6HL2_SURF_ROCK;

    // Gravel
    case joaat32("GRAVEL"):
    case joaat32("GRAVEL_SMALL"):
    case joaat32("GRAVEL_LARGE"):
    case joaat32("GRAVEL_DEEP"):
    case joaat32("GRAVEL_TRAIN_TRACK"):
        return G6HL2_SURF_GRAVEL;

    // Sand (beaches, dunes)
    case joaat32("SAND"):
    case joaat32("SAND_LOOSE"):
    case joaat32("SAND_COMPACT"):
    case joaat32("SAND_WET"):
    case joaat32("SAND_TRACK"):
    case joaat32("SAND_UNDERWATER"):
    case joaat32("SAND_DRY_DEEP"):
    case joaat32("SAND_WET_DEEP"):
    case joaat32("SAND_DRY_COMPACT"):
    case joaat32("SAND_WET_COMPACT"):
    case joaat32("SAND_DRY"):
        return G6HL2_SURF_SAND;

    // Grass / hay
    case joaat32("GRASS"):
    case joaat32("GRASS_LONG"):
    case joaat32("GRASS_SHORT"):
    case joaat32("HAY"):
        return G6HL2_SURF_GRASS;

    // Dirt / mud / soil / clay / snow
    case joaat32("DIRT"):
    case joaat32("DIRT_TRACK"):
    case joaat32("MUD_HARD"):
    case joaat32("MUD_POTHOLE"):
    case joaat32("MUD_SOFT"):
    case joaat32("MUD_UNDERWATER"):
    case joaat32("MUD_DEEP"):
    case joaat32("MUD_PUDDLE"):
    case joaat32("MARSH"):
    case joaat32("MARSH_DEEP"):
    case joaat32("SOIL"):
    case joaat32("CLAY_HARD"):
    case joaat32("CLAY_SOFT"):
    case joaat32("SNOW_LOOSE"):
    case joaat32("SNOW_COMPACT"):
    case joaat32("SNOW_DEEP"):
    case joaat32("SNOW_TARMAC"):
        return G6HL2_SURF_DIRT;

    // Water / puddles / oil / ice
    case joaat32("WATER"):
    case joaat32("WATER_SHALLOW"):
    case joaat32("WATER_DEEP"):
    case joaat32("PUDDLE"):
    case joaat32("OIL"):
    case joaat32("PETROL"):
    case joaat32("ICE"):
    case joaat32("ICE_TARMAC"):
        return G6HL2_SURF_WATER;

    // Plastic / fibreglass / rubber / car bumpers
    case joaat32("PLASTIC"):
    case joaat32("PLASTIC_HOLLOW"):
    case joaat32("PLASTIC_HIGH_DENSITY"):
    case joaat32("PLASTIC_CLEAR"):
    case joaat32("PLASTIC_HOLLOW_CLEAR"):
    case joaat32("PLASTIC_HIGH_DENSITY_CLEAR"):
    case joaat32("EMISSIVE_PLASTIC"):
    case joaat32("FIBREGLASS"):
    case joaat32("FIBREGLASS_HOLLOW"):
    case joaat32("RUBBER"):
    case joaat32("RUBBER_HOLLOW"):
    case joaat32("CAR_PLASTIC"):
    case joaat32("CAR_SOFTTOP"):
    case joaat32("CAR_SOFTTOP_CLEAR"):
    case joaat32("CAR_TYRE"):
    case joaat32("TARPAULIN"):
    case joaat32("POLYSTYRENE"):
    case joaat32("FOAM"):
        return G6HL2_SURF_PLASTIC;

    // Cardboard / paper / carpet / cloth / upholstery
    case joaat32("CARDBOARD_SHEET"):
    case joaat32("CARDBOARD_BOX"):
    case joaat32("PAPER"):
    case joaat32("CARPET_SOLID"):
    case joaat32("CARPET_SOLID_DUSTY"):
    case joaat32("CARPET_FLOORBOARD"):
    case joaat32("CLOTH"):
    case joaat32("LEATHER"):
    case joaat32("FEATHER_PILLOW"):
    case joaat32("UPHOLSTERY"):
    case joaat32("PHYS_POOLTABLE_SURFACE"):
        return G6HL2_SURF_CARDBOARD;

    // Flesh / ped body parts
    case joaat32("FLESH"):
    case joaat32("BLOODY_FLESH"):
    case joaat32("FRESH_MEAT"):
    case joaat32("DRIED_MEAT"):
    case joaat32("BLOOD"):
    case joaat32("PHYS_PED_CAPSULE"):
    case joaat32("HEAD"):
    case joaat32("NECK"):
    case joaat32("SPINE0"):
    case joaat32("SPINE1"):
    case joaat32("SPINE2"):
    case joaat32("SPINE3"):
    case joaat32("BUTTOCKS"):
    case joaat32("THIGH_LEFT"):
    case joaat32("THIGH_RIGHT"):
    case joaat32("SHIN_LEFT"):
    case joaat32("SHIN_RIGHT"):
    case joaat32("FOOT_LEFT"):
    case joaat32("FOOT_RIGHT"):
    case joaat32("UPPER_ARM_LEFT"):
    case joaat32("UPPER_ARM_RIGHT"):
    case joaat32("LOWER_ARM_LEFT"):
    case joaat32("LOWER_ARM_RIGHT"):
    case joaat32("HAND_LEFT"):
    case joaat32("HAND_RIGHT"):
    case joaat32("CLAVICLE_LEFT"):
    case joaat32("CLAVICLE_RIGHT"):
    case joaat32("ANIMAL_DEFAULT"):
        return G6HL2_SURF_FLESH;

    default:
        return std::nullopt;
    }
}

// Engine-Exact Surface Detection using binary-verified GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL!
static g6hl2_surface_id_t detect_ground_surface(
    vise::game::NativeInvoker inv,
    vise::game::World& /*world*/,
    vise::NativeHandle player_ped,
    vise::Vec3 pos_m)
{
    // 1. Shallow water at feet -> HL2 slosh!
    if (auto wz = vise::game::Water::get_water_height(inv, {pos_m.x, pos_m.y, pos_m.z}); wz.has_value()) {
        float feet_z = pos_m.z - 1.0f;
        if (*wz >= feet_z - 0.15f && *wz <= pos_m.z + 0.5f) {
            return G6HL2_SURF_WATER;
        }
    }

    // 2. Engine-exact material raycast under feet (catches glass, wood, metal, grass, sand, tile, concrete, dirt!)
    auto hit = raycast_with_material(
        inv,
        {pos_m.x, pos_m.y, pos_m.z + 0.15f},
        {pos_m.x, pos_m.y, pos_m.z - 1.65f},
        -1, player_ped, 0);
    if (hit.has_value() && hit->hit) {
        if (auto exact = classify_gta_material_hash(hit->material_hash); exact.has_value()) {
            return *exact;
        }
        if (hit->entity.valid()) {
            if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit->entity)) return G6HL2_SURF_METAL;
            if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, hit->entity)) return G6HL2_SURF_WOOD;
        }
    }

    // 3. Fallback when material hash is unknown/default:
    //    Flat ground (airports, runways, parking lots, sidewalks, plazas, rooftops) defaults to CONCRETE
    //    because actual grass/sand/dirt/mud terrain is explicitly matched above!
    if (vise::game::Interior(inv).from_entity(player_ped) != 0) {
        return G6HL2_SURF_TILE;
    }
    if (hit.has_value() && hit->hit && hit->normal.z > 0.94f) {
        return G6HL2_SURF_CONCRETE;
    }
    vise::game::Pathfind pf(inv);
    if (pf.is_point_on_road(pos_m)) {
        return G6HL2_SURF_CONCRETE;
    }
    if (pos_m.z < 3.2f) {
        return G6HL2_SURF_SAND;
    }
    return G6HL2_SURF_CONCRETE;
}

static g6hl2_surface_id_t detect_surface_at_hit(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::Vec3 hit_pos,
    vise::Vec3 hit_normal,
    vise::NativeHandle hit_ent,
    uint32_t mat_hash = 0u)
{
    // 1. Exact GTA VI physics material hash ALWAYS wins (so hitting car windows = GLASS, car doors = METAL, etc.!)
    if (auto exact = classify_gta_material_hash(mat_hash); exact.has_value()) {
        return *exact;
    }

    vise::game::Pathfind pf(inv);
    const bool on_road = pf.is_point_on_road(hit_pos);

    if (hit_ent.valid()) {
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit_ent))     return G6HL2_SURF_FLESH;
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit_ent)) return G6HL2_SURF_METAL;
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, hit_ent)) {
            return on_road ? G6HL2_SURF_SIGN : G6HL2_SURF_WOOD;
        }
    }
    if (auto wz = vise::game::Water::get_water_height(inv, hit_pos); wz.has_value() && std::fabs(*wz - hit_pos.z) < 0.45f) {
        return G6HL2_SURF_WATER;
    }
    if (vise::game::Interior(inv).from_entity(player_ped) != 0) return G6HL2_SURF_TILE;

    if (hit_normal.z < 0.55f) {
        // Suburban wooden houses & fences (non-road vertical walls at low elevation) vs urban concrete
        return on_road ? G6HL2_SURF_CONCRETE : G6HL2_SURF_WOOD;
    }
    if (on_road) return G6HL2_SURF_CONCRETE;
    if (hit_pos.z < 5.5f) return G6HL2_SURF_SAND;
    return G6HL2_SURF_DIRT;
}

// Binary-verified VEHICLE::_GET_VEHICLE_DIMENSIONS (0x9CD285459F2C40F9, 4 cells: veh, &min, &max)
static float get_vehicle_max_extent(vise::game::NativeInvoker inv, vise::NativeHandle veh) {
    if (!veh.valid()) return 5.0f;
    alignas(16) vise::game::AlignedVec3 mn{};
    alignas(16) vise::game::AlignedVec3 mx{};
    if (!inv.invoke_void(vise::natives::VEHICLE::_GET_VEHICLE_DIMENSIONS, veh, &mn, &mx)) {
        return 5.0f;
    }
    float dx = std::fabs(mx.x - mn.x);
    float dy = std::fabs(mx.y - mn.y);
    float ext = std::max(dx, dy);
    return (std::isfinite(ext) && ext > 0.5f && ext < 120.0f) ? ext : 5.0f;
}

// Binary-verified MISC::GET_MODEL_DIMENSIONS (0x2FAB58182347222A, 3 cells: model64, &min, &max)
// Used for HL2 +use (E key) carrying of light boxes/crates/props!
static bool is_light_pickup_object(vise::game::NativeInvoker inv, vise::NativeHandle obj) {
    if (!obj.valid()) return false;
    vise::game::Entity ent(inv, obj);
    if (!ent.exists()) return false;
    uint64_t model = ent.model_hash();
    if (model == 0u) return false;
    alignas(16) vise::game::AlignedVec3 mn{};
    alignas(16) vise::game::AlignedVec3 mx{};
    if (!inv.invoke_void(vise::natives::MISC::GET_MODEL_DIMENSIONS, model, &mn, &mx)) {
        return false;
    }
    float dx = std::fabs(mx.x - mn.x);
    float dy = std::fabs(mx.y - mn.y);
    float dz = std::fabs(mx.z - mn.z);
    if (!std::isfinite(dx) || !std::isfinite(dy) || !std::isfinite(dz)) return false;
    float max_d = std::max(dx, std::max(dy, dz));
    float vol   = dx * dy * dz;
    // Includes boxes, crates, buckets, cones, chairs & small street trash bins!
    return (max_d > 0.05f && max_d <= 2.15f && vol <= 4.0f);
}

static void set_viewmodel_holstered(bool holster) {
    if (g_viewmodel_holstered == holster) return;
    g_viewmodel_holstered = holster;
    push_bridge_cmd(G6HL2_CMD_SET_VIEWMODEL_VIS, holster ? 0 : 1, 0);
}

// Authentic GTA VI blood spray, wound decals & blood pools on shot NPCs!
// Binary-verified: SHOOT_SINGLE_BULLET_BETWEEN_COORDS (0x389F90D37989AB34),
// _ADD_BLOOD_POOLS_FOR_PED (0x0C1416C020317316), _ADD_BLOOD_POOL_AT_COORDS (0x59FEB2B005D13387).
static void ensure_blood_wep_hash(vise::game::NativeInvoker inv) {
    if (g_checked_blood_wep) return;
    g_checked_blood_wep = true;
    static constexpr const char* kCandidates[] = {
        "WEAPON_PISTOL", "WEAPON_COMBATPISTOL", "WEAPON_PISTOL_MK2",
        "WEAPON_MICROSMG", "WEAPON_CARBINERIFLE", "WEAPON_PUMPSHOTGUN"
    };
    vise::game::Weapon wep(inv);
    for (const char* name : kCandidates) {
        uint32_t h = vise::game::joaat32(name);
        if (wep.is_valid(h)) {
            g_blood_wep_hash = h;
            break;
        }
    }
}

static void spawn_ped_blood(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::NativeHandle target_ped,
    vise::Vec3 hit_pos,
    vise::Vec3 dir)
{
    ensure_blood_wep_hash(inv);
    if (g_blood_wep_hash != 0u) {
        vise::Vec3 b_from = vec_sub(hit_pos, vec_scale(dir, 0.35f));
        vise::Vec3 b_to   = vec_add(hit_pos, vec_scale(dir, 0.35f));
        (void)inv.invoke_void(
            vise::natives::MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS,
            b_from, b_to, int32_t{1}, true, g_blood_wep_hash,
            player_ped, false, 1000.0f, true);
    }
    (void)inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOLS_FOR_PED, target_ped);
    (void)inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, hit_pos);
}

static void record_impact_decal(vise::Vec3, bool, g6hl2_surface_id_t) {
    // 2D overlay rectangles removed (replaced with clean 3D spark light in world!)
}

struct EntityWeightInfo {
    int   weight_cls = 0;     // 0=light/ped, 1=car, 2=heavy truck/plane/boat
    float mass_scale = 1.0f;
    float hold_dist  = 3.2f;
    float punt_speed = 36.0f;
    float punt_vz    = 1.6f;
    float kp         = 10.5f;
    float max_pull   = 22.0f;
};

static EntityWeightInfo compute_entity_weight(vise::game::NativeInvoker inv, vise::NativeHandle h, bool is_veh, bool is_ped) {
    EntityWeightInfo w{};
    if (is_ped) {
        w.weight_cls = 0; w.mass_scale = 1.0f; w.hold_dist = 3.2f;
        w.punt_speed = g_super_gravgun ? 26.0f : 14.5f;
        w.punt_vz = 1.1f; w.kp = g_super_gravgun ? 13.5f : 10.5f; w.max_pull = 24.0f;
        return w;
    }
    if (!is_veh) {
        w.weight_cls = 0; w.mass_scale = 1.0f; w.hold_dist = 3.0f;
        w.punt_speed = g_super_gravgun ? 27.0f : 15.0f;
        w.punt_vz = 1.2f; w.kp = g_super_gravgun ? 13.5f : 10.5f; w.max_pull = 24.0f;
        return w;
    }
    int32_t vcls = inv.call<int32_t>(vise::natives::VEHICLE::GET_VEHICLE_CLASS, h);
    float ext = get_vehicle_max_extent(inv, h);
    if (vcls == 14) {
        // Boats: scaled by actual 3D hull size (grounded natural throw!)
        if (ext < 4.8f) {
            w.weight_cls = 0; w.mass_scale = 0.92f; w.hold_dist = 3.8f;
            w.punt_speed = g_super_gravgun ? 22.0f : 12.5f;
            w.punt_vz = 1.3f; w.kp = g_super_gravgun ? 13.0f : 10.0f; w.max_pull = 22.0f;
        } else if (ext < 9.5f) {
            w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 0.90f : 0.68f; w.hold_dist = 5.0f;
            w.punt_speed = g_super_gravgun ? 19.0f : 10.5f;
            w.punt_vz = g_super_gravgun ? 2.0f : 1.2f;
            w.kp = g_super_gravgun ? 11.0f : 8.0f; w.max_pull = g_super_gravgun ? 22.0f : 16.0f;
        } else {
            w.weight_cls = g_super_gravgun ? 1 : 2;
            w.mass_scale = g_super_gravgun ? 0.52f : 0.14f; w.hold_dist = 8.2f;
            w.punt_speed = g_super_gravgun ? 14.0f : 0.0f;
            w.punt_vz = g_super_gravgun ? 1.6f : 0.0f;
            w.kp = g_super_gravgun ? 7.2f : 2.4f; w.max_pull = g_super_gravgun ? 16.0f : 6.0f;
        }
    } else if (vcls == 15 || vcls == 16 || vcls == 21 || ext >= 12.5f) {
        // Planes, helicopters, trains: too heavy in Orange mode, liftable & throwable in Blue Super mode!
        w.weight_cls = g_super_gravgun ? 1 : 2;
        w.mass_scale = g_super_gravgun ? 0.52f : 0.12f;
        w.hold_dist  = 8.5f;
        w.punt_speed = g_super_gravgun ? 14.0f : 0.0f;
        w.punt_vz    = g_super_gravgun ? 1.6f : 0.0f;
        w.kp         = g_super_gravgun ? 7.2f : 2.4f;
        w.max_pull   = g_super_gravgun ? 16.0f : 6.0f;
    } else if (vcls == 10 || vcls == 11 || vcls == 12 || vcls == 17 || vcls == 19 || vcls == 20 || ext >= 7.2f) {
        // Buses, trucks, vans: heavier than cars, grounded throw
        w.weight_cls = 1;
        w.mass_scale = g_super_gravgun ? 0.80f : 0.52f;
        w.hold_dist  = 6.2f;
        w.punt_speed = g_super_gravgun ? 16.5f : 8.5f;
        w.punt_vz    = g_super_gravgun ? 1.7f : 1.0f;
        w.kp         = g_super_gravgun ? 9.8f : 6.4f;
        w.max_pull   = g_super_gravgun ? 21.0f : 14.5f;
    } else if (vcls == 8 || vcls == 13 || ext < 3.1f) {
        // Bikes & bicycles
        w.weight_cls = 0; w.mass_scale = g_super_gravgun ? 1.0f : 0.78f; w.hold_dist = 4.0f;
        w.punt_speed = g_super_gravgun ? 22.5f : 12.5f;
        w.punt_vz = 1.3f; w.kp = g_super_gravgun ? 12.5f : 9.5f; w.max_pull = 24.0f;
    } else {
        // Regular cars / SUVs / police: grounded natural HL2 Gravity Gun arc (never orbital!), lively & fun!
        w.weight_cls = 1;
        w.mass_scale = g_super_gravgun ? 0.90f : 0.62f;
        w.hold_dist  = 5.3f;
        w.punt_speed = g_super_gravgun ? 20.5f : 11.0f;
        w.punt_vz    = g_super_gravgun ? 2.2f : 1.35f;
        w.kp         = g_super_gravgun ? 11.2f : 8.2f;
        w.max_pull   = g_super_gravgun ? 23.0f : 17.5f;
    }
    return w;
}

static void draw_world_point_light(vise::game::NativeInvoker inv, vise::Vec3 pos, int r, int g, int b, float range, float intensity) {
    (void)inv.invoke_void(vise::natives::GRAPHICS::DRAW_LIGHT_WITH_RANGE, pos, r, g, b, range, intensity);
}

static constexpr uint64_t kHashSetHudEnabled = 0xE51744387071BD00ULL; // Binary-verified 1.0.2.1 global HUD toggle ("b->")

static float wrap_angle_rad(float a) {
    constexpr float kPi    = 3.14159265f;
    constexpr float kTwoPi = 6.28318530f;
    while (a >  kPi) a -= kTwoPi;
    while (a < -kPi) a += kTwoPi;
    return a;
}

static void add_thrown_spin(vise::game::NativeInvoker inv, vise::NativeHandle h, bool is_veh) {
    if (!h.valid()) return;
    vise::game::Entity ent(inv, h);
    if (!ent.exists()) return;
    for (auto it = g_spin_props.begin(); it != g_spin_props.end(); ) {
        if (vise::game::handles_equal(it->handle, h)) it = g_spin_props.erase(it);
        else ++it;
    }
    if (g_spin_props.size() >= 16) g_spin_props.erase(g_spin_props.begin());
    static uint32_t s_spin_seq = 0;
    uint32_t seed = (++s_spin_seq) ^ (g_cmd_seq * 2654435761u);
    float s1 = (seed & 1u) ? 1.0f : -1.0f;
    float s2 = (seed & 2u) ? 1.0f : -1.0f;
    float s3 = (seed & 4u) ? 1.0f : -1.0f;
    float v1 = 0.88f + 0.08f * static_cast<float>((seed >> 3) & 3u);
    float v2 = 0.88f + 0.08f * static_cast<float>((seed >> 5) & 3u);
    float v3 = 0.88f + 0.08f * static_cast<float>((seed >> 7) & 3u);
    vise::Vec3 init_v = ent.get_velocity();
    float launch_spd  = vec_len(init_v);
    float spd_scale   = is_veh
        ? std::clamp(launch_spd / 17.5f, 0.75f, 1.45f)
        : std::clamp(launch_spd / 28.0f, 0.80f, 1.45f);
    SpinProp sp{};
    sp.handle     = h;
    sp.rot        = ent.rotation_rad();
    sp.ang_vel    = is_veh
        ? vise::Vec3{1.25f * s1 * v1 * spd_scale, 1.65f * s2 * v2 * spd_scale, 0.90f * s3 * v3 * spd_scale}
        : vise::Vec3{2.40f * s1 * v1 * spd_scale, 3.10f * s2 * v2 * spd_scale, 1.90f * s3 * v3 * spd_scale};
    sp.prev_vel   = init_v;
    sp.age        = 0.0f;
    sp.ttl        = is_veh ? 18.0f : 14.0f;
    sp.low_vel_t  = 0.0f;
    sp.flat_z_t   = 0.0f;
    sp.is_veh     = is_veh;
    sp.have_prev  = false;
    g_spin_props.push_back(sp);
}

static void set_gta_hud_visible(vise::game::NativeInvoker inv, bool visible, bool force = false) {
    if (!force && visible && !g_minimap_hidden) return;
    if (!force && !visible && g_minimap_hidden) return;
    (void)inv.invoke_void(kHashSetHudEnabled, visible);
    vise::game::Map(inv).set_show_minimap_override(visible);
    g_minimap_hidden = !visible;
}

static void restore_player_ped(vise::game::NativeInvoker inv, vise::game::Ped& ped) {
    if (!g_ped_hidden_by_us && !g_noclip) return;
    if (ped.valid() && ped.exists()) {
        ped.freeze_entity_position(false);
        ped.set_visible(true);
        ped.reset_alpha();
        ped.set_has_gravity(true);
        ped.set_entity_collision(true, true);
        ped.set_can_ragdoll(true);
        (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_PROOFS, ped.handle(), uint32_t{0u}, false);
        (void)inv.invoke_void(vise::natives::AUDIO::DISABLE_PED_PAIN_AUDIO, ped.handle(), false);
        (void)inv.invoke_void(vise::natives::WEAPON::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE, ped.handle(), false);
    }
    set_gta_hud_visible(inv, true, true);
    g_noclip = false;
    g_ped_hidden_by_us = false;
    g_move.state.initialized = false;
}

static void force_ped_ragdoll_for_gravgun(
    vise::game::NativeInvoker inv,
    vise::NativeHandle target_ped,
    vise::NativeHandle player_ped,
    int32_t min_ms,
    int32_t max_ms)
{
    if (!target_ped.valid()) return;
    vise::game::Ped tp(inv, target_ped);
    vise::game::Ragdoll rag(inv);
    (void)inv.invoke_void(vise::natives::TASK::CLEAR_PED_TASKS_IMMEDIATELY, target_ped);
    rag.clear_blocking_flags(target_ped, vise::game::Ragdoll::kBlockingFlagsMask);
    rag.set_disabled(target_ped, false);
    tp.set_can_ragdoll(true);
    tp.set_can_ragdoll_from_player_impact(true);
    rag.set_on_collision(target_ped, true);

    vise::game::RagdollParams rp{};
    rp.type_hash     = vise::game::Ragdoll::kTypeExplosion;
    rp.min_time_ms   = min_ms;
    rp.max_time_ms   = max_ms;
    rp.script_mode   = 0;
    rp.source_entity = player_ped;
    if (!rag.request(target_ped, rp)) {
        (void)rag.request_script(target_ped, min_ms, max_ms, 0);
    }
}

static void enable_gravgun_vehicle_deformation(vise::game::NativeInvoker inv, vise::NativeHandle veh) {
    if (!veh.valid()) return;
    // Strong real-time RAGE body crumpling (Orange 6.50x, Blue 4.20x) + bendable/breakable wheels + fire-proof so
    // slamming cars into poles/walls crumples them nicely WITHOUT catching fire or exploding!
    (void)inv.invoke_void(vise::natives::VEHICLE::_SET_VEHICLE_DEFORMATION_DISABLED, veh, false);
    (void)inv.invoke_void(vise::natives::VEHICLE::_SET_VEHICLE_DEFORMATION_SCALE, veh, g_super_gravgun ? 4.20f : 6.50f);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_CAN_DEFORM_WHEELS, veh, true);
    (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_WHEELS_CAN_BREAK, veh, true);
    (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_PROOFS, veh, uint32_t{0x02u}, true);
}

static void apply_gravgun_vehicle_hit_damage(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::NativeHandle veh_h,
    vise::Vec3 hit_pos,
    float impact_spd,
    bool allow_detach_part)
{
    if (!veh_h.valid()) return;
    vise::game::Vehicle veh(inv, veh_h);
    if (!veh.exists()) return;
    enable_gravgun_vehicle_deformation(inv, veh_h);
    const bool orange = !g_super_gravgun;
    vise::game::Entity ent(inv, veh_h);
    vise::Vec3 pre_vel = ent.get_velocity();

    // 1. Smash nearby windows for crisp visual feedback
    vise::Vec3 vc = veh.coords();
    vise::Vec3 vfwd = vise::game::rot_rad_to_forward(veh.rotation_rad());
    vise::Vec3 vright = vec_norm({vfwd.y, -vfwd.x, 0.0f});
    vise::Vec3 rel = vec_sub(hit_pos, vc);
    float lf = vec_dot(rel, vfwd);
    float lr = vec_dot(rel, vright);

    int32_t w0 = (lf > 0.55f) ? 4 : ((lf < -0.65f) ? 5 : ((lr < 0.0f) ? 0 : 1));
    int32_t w1 = (w0 == 4) ? 0 : ((w0 == 5) ? 2 : (w0 + 2));
    int max_smash = orange ? 4 : 3;
    int smashed = 0;
    for (int32_t wi : {w0, w1, 6, 7, 0, 1, 2, 3}) {
        if (smashed >= max_smash) break;
        if (inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_WINDOW_INTACT, veh_h, wi)) {
            (void)inv.invoke_void(vise::natives::VEHICLE::SMASH_VEHICLE_WINDOW, veh_h, wi);
            smashed++;
        }
    }

    // 2. Keep engine & petrol tank safe so Gravity Gun throws NEVER cause cars to explode or catch fire,
    //    while allowing visible cosmetic body wear & deep RAGE collision crumpling!
    if (veh.engine_health() < 0.60f) veh.set_engine_health(0.60f);
    if (veh.petrol_tank_health() < 0.80f) veh.set_petrol_tank_health(0.80f);
    float dmg_norm = orange
        ? std::clamp((impact_spd - 3.0f) * 0.018f, 0.14f, 0.28f)
        : std::clamp((impact_spd - 4.0f) * 0.014f, 0.10f, 0.20f);
    float bod = veh.body_health();
    if (bod > 0.30f) {
        veh.set_body_health(std::max(0.30f, bod - dmg_norm));
    }

    // 3. On hard slams (>= 7.5 m/s), pop a hood/trunk/door + burst a tyre naturally
    if (allow_detach_part && (impact_spd >= (orange ? 6.5f : 8.0f))) {
        static uint32_t s_part_seq = 0;
        uint32_t seq = ++s_part_seq;
        int32_t door_idx = (lf > 0.50f) ? 4 : ((lf < -0.55f) ? 5 : static_cast<int32_t>((lr < 0.0f ? 0 : 1) + ((seq & 1u) ? 2 : 0)));
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_DOOR_BROKEN, veh_h, door_idx, false);
        int32_t tyre_idx = static_cast<int32_t>(seq % 4u);
        (void)inv.invoke_void(vise::natives::VEHICLE::SET_VEHICLE_TYRE_BURST, veh_h, tyre_idx, false, 1000.0f);
    }

    // 4. Non-explosive kinetic shockwave (DirAir ONLY — NEVER Grenade, ZERO car explosions!)
    //    Combined with 6.5x RAGE deformation scale on pole/wall impacts, cars fold cleanly without blowing up!
    float crush = orange
        ? std::clamp(0.55f + (impact_spd * 0.028f), 0.68f, 1.05f)
        : std::clamp(0.38f + (impact_spd * 0.022f), 0.46f, 0.72f);
    vise::game::Fire fire(inv);
    fire.add_owned_explosion(
        player_ped, hit_pos, vise::game::ExplosionTag::DirAir,
        crush, true, true, crush * 0.18f);
    fire.add_owned_explosion(
        player_ped, {hit_pos.x, hit_pos.y, hit_pos.z + 0.24f}, vise::game::ExplosionTag::DirAir,
        crush * 0.68f, false, true, 0.0f);

    // Keep post-hit velocity bounded so impacts stay natural
    vise::Vec3 post_vel = ent.get_velocity();
    float max_v = std::max(vec_len(pre_vel) + 3.5f, 34.0f);
    float pv_len = vec_len(post_vel);
    if (pv_len > max_v && pv_len > 1e-4f) {
        ent.set_velocity(vec_scale(post_vel, max_v / pv_len));
    }
}

static void release_gravgun_entity(vise::game::NativeInvoker inv, vise::NativeHandle player_ped, bool punt, vise::Vec3 punt_dir) {
    if (!g_held_entity.valid()) return;
    int wcls = g_held_weight_cls;
    vise::game::Entity ent(inv, g_held_entity);
    if (ent.exists()) {
        vise::Vec3 cur = ent.coords();
        ent.set_has_gravity(true);
        if (punt) {
            g_grav_punt_flash = 1.0f;
            trigger_muzzle_light(1.0f, 0.58f, 0.14f, 1.0f);
            vise::Vec3 v = vec_scale(punt_dir, g_held_punt_spd);
            v.z += g_held_punt_vz;
            // Clamp vehicle speed <= 50 m/s so RAGE CCD never tunnels through road meshes!
            if (g_held_is_vehicle) {
                float vl = vec_len(v);
                if (vl > 50.0f) v = vec_scale(v, 50.0f / vl);
                // Enhanced real-time RAGE deformation + bendable/breakable wheels on Gravity Gun throw!
                enable_gravgun_vehicle_deformation(inv, g_held_entity);
            }
            if (g_held_is_ped && !vise::game::Ragdoll(inv).is_ragdoll(g_held_entity)) {
                force_ped_ragdoll_for_gravgun(inv, g_held_entity, player_ped, 3500, 7000);
            }
            ent.set_velocity(v);
            // Restore smooth mid-air vehicle spin (pre-released 1.8m before ground/wall -> ZERO clipping through map!)
            // plus SET_VEHICLE_WHEELS_CAN_BREAK + off-center DirAir torque -> wheels & body deform on impact!
            vise::Vec3 side = vec_norm({punt_dir.y, -punt_dir.x, 0.0f});
            if (g_held_is_vehicle) {
                vise::Vec3 torque_pt = vec_add(cur, vec_add(vec_scale(side, 1.55f), {0.0f, 0.0f, -0.55f}));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, torque_pt, vise::game::ExplosionTag::DirAir,
                    g_super_gravgun ? 0.45f : 0.58f, true, true, 0.12f);
                if (wcls < 2) add_thrown_spin(inv, g_held_entity, true);
            } else if (!g_held_is_ped && wcls < 2) {
                vise::Vec3 torque_pt = vec_add(cur, vec_add(vec_scale(side, 0.45f), {0.0f, 0.0f, -0.25f}));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, torque_pt, vise::game::ExplosionTag::DirAir,
                    0.16f, false, true, 0.08f);
                add_thrown_spin(inv, g_held_entity, false);
            } else if (wcls < 2) {
                vise::Vec3 blast_pos = vec_sub(cur, vec_scale(punt_dir, 0.75f));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, blast_pos, vise::game::ExplosionTag::DirAir,
                    0.18f, false, true, 0.10f);
            }
        }
    }
    g_held_entity = {};
    g_held_have_smooth = false;
    g_held_is_vehicle = false;
    g_held_is_ped = false;
    g_held_weight_cls = 0;
    push_bridge_cmd(punt ? G6HL2_CMD_GRAVGUN_PUNT : G6HL2_CMD_GRAVGUN_HOLD, punt ? 2 : 0, wcls);
}

static void disable_crossbow_zoom(vise::game::Camera& cam) {
    if (!g_crossbow_zoomed) return;
    g_crossbow_zoomed = false;
    if (g_zoom_cam != 0) {
        cam.render_script_cams(false, false, 0);
        cam.destroy_cam(g_zoom_cam, false);
        g_zoom_cam = 0;
    }
}

static void confirm_pending_weapon(vise::game::NativeInvoker inv, vise::NativeHandle player_ped, vise::game::Camera& cam, int confirm_flags = 0) {
    g_menu_open = false;
    g_menu_timeout = 0.0f;
    int idx = (g_pending_weapon % G6HL2_WEP_COUNT + G6HL2_WEP_COUNT) % G6HL2_WEP_COUNT;
    if (g_auto_fire_held) {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
        g_auto_fire_held = false;
    }
    if (g_held_entity.valid() && idx != g_current_weapon) {
        release_gravgun_entity(inv, player_ped, false, {});
    }
    if (idx != g_current_weapon) {
        disable_crossbow_zoom(cam);
        g_reload_timer = 0.0f;
        g_reload_wep   = -1;
        g_empty_autoswitch_t = 0.0f;
    }
    g_current_weapon = idx;
    g_sent_initial_weapon = true;
    push_bridge_cmd(G6HL2_CMD_HL2_CONFIRM_WEAPON, idx, confirm_flags);
}

static void open_hl2_bucket_menu(int bucket) {
    int matches[4]{};
    int count = 0;
    for (int i = 0; i < G6HL2_WEP_COUNT; ++i) {
        if (kWeapons[i].bucket == bucket && count < 4) matches[count++] = i;
    }
    if (count == 0) return;

    int target = matches[0];
    if (g_menu_open) {
        for (int j = 0; j < count; ++j) {
            if (matches[j] == g_pending_weapon) {
                target = matches[(j + 1) % count];
                break;
            }
        }
    }
    g_pending_weapon = target;
    g_menu_open = true;
    g_menu_timeout = 4.5f;
    push_bridge_cmd(G6HL2_CMD_HL2_SLOT, bucket + 1, 0);
}

static void scroll_hl2_weapon_menu(int delta) {
    int base = g_menu_open ? g_pending_weapon : g_current_weapon;
    g_pending_weapon = ((base - delta) % G6HL2_WEP_COUNT + G6HL2_WEP_COUNT) % G6HL2_WEP_COUNT;
    g_menu_open = true;
    g_menu_timeout = 4.5f;
    push_bridge_cmd(G6HL2_CMD_HL2_WHEEL, (delta > 0) ? 1 : -1, 0);
}

// GTA VI WorldCollision adapter for SourceMovementSim
struct GtaCollisionCtx {
    vise::game::World* world;
    vise::NativeHandle ignore_ped;
    vise::NativeHandle last_ground_entity{};
};

static g6hl2::TraceHit gta_move_raycast(void* raw_ctx, g6hl2::Vec3f from, g6hl2::Vec3f to) {
    auto* c = static_cast<GtaCollisionCtx*>(raw_ctx);
    auto h = c->world->raycast({from.x, from.y, from.z}, {to.x, to.y, to.z}, -1, c->ignore_ped, 4);
    const bool is_down_ray = (std::fabs(to.x - from.x) < 1e-4f && std::fabs(to.y - from.y) < 1e-4f && to.z < from.z);
    g6hl2::TraceHit out{};
    if (h.has_value() && h->hit) {
        out.hit = true;
        out.is_dynamic_entity = h->entity.valid() &&
            (c->world && (
                vise::game::NativeInvoker(g_host).call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, h->entity) ||
                vise::game::NativeInvoker(g_host).call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, h->entity) ||
                vise::game::NativeInvoker(g_host).call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, h->entity)
            ));
        out.point = {h->coords.x, h->coords.y, h->coords.z};
        out.normal = {h->normal.x, h->normal.y, h->normal.z};
        if (is_down_ray) c->last_ground_entity = h->entity;
        float dx = to.x - from.x, dy = to.y - from.y, dz = to.z - from.z;
        float total = std::sqrt(dx * dx + dy * dy + dz * dz);
        float hx = h->coords.x - from.x, hy = h->coords.y - from.y, hz = h->coords.z - from.z;
        float hdist = std::sqrt(hx * hx + hy * hy + hz * hz);
        out.fraction = (total > 1e-5f) ? std::clamp(hdist / total, 0.0f, 1.0f) : 0.0f;
    } else if (is_down_ray) {
        c->last_ground_entity = {};
    }
    return out;
}

static bool gta_move_ground_z(void* raw_ctx, g6hl2::Vec3f probe, float* out_z, g6hl2::Vec3f* out_normal) {
    auto* c = static_cast<GtaCollisionCtx*>(raw_ctx);
    auto g = c->world->get_ground_z_and_normal({probe.x, probe.y, probe.z});
    if (!g.has_value()) return false;
    if (out_z) *out_z = g->z;
    if (out_normal) *out_normal = {g->normal.x, g->normal.y, g->normal.z};
    return true;
}

static void damage_and_knock_entity(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::NativeHandle target,
    vise::Vec3 origin,
    vise::Vec3 hit_pos,
    vise::Vec3 dir,
    int damage,
    float impulse_mps,
    bool force_ragdoll)
{
    if (!target.valid() || vise::game::handles_equal(target, player_ped)) return;
    vise::game::Entity ent(inv, target);
    if (!ent.exists()) return;

    const bool is_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, target);
    const bool is_veh = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, target);

    if (is_ped) {
        g_hitmarker_t = 0.13f;
        int hp = ent.health();
        int max_hp = ent.max_health();
        float scale = (max_hp > 110) ? (static_cast<float>(max_hp) / 100.0f) : 1.0f;
        // True 1-shot headshot detection! Ped origin is at waist; head/neck sits at coords.z + 0.36m+
        const bool headshot = (hit_pos.z >= ent.coords().z + 0.36f);
        int scaled_dmg = headshot
            ? (hp + 100)
            : std::max(1, static_cast<int>(std::round(damage * scale * 1.85f)));
        int new_hp = std::max(0, hp - scaled_dmg);
        ent.set_health(new_hp, player_ped, true, false);
        // Real GTA VI blood spray, wound decals & ground blood pool on shot NPCs!
        spawn_ped_blood(inv, player_ped, target, hit_pos, dir);
        draw_world_point_light(inv, hit_pos, 210, 12, 12, 1.8f, 3.8f);
        if (g_impact_sfx_cd <= 0.0f) {
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(G6HL2_SURF_FLESH));
            g_impact_sfx_cd = 0.14f;
        }
        // Alert nearby cops & bump wanted level cleanly on ped kills so police immediately notice & engage you!
        if (new_hp <= 0 && hp > 0) {
            vise::game::Fire(inv).add_owned_explosion(player_ped, hit_pos, vise::game::ExplosionTag::DirAir, 0.0f, true, true, 0.0f);
            g_ped_kill_streak++;
            g_ped_kill_streak_t = 18.0f;
            vise::game::Player plr = vise::game::Player::local(inv);
            int cur_w = plr.wanted_level();
            int target_w = (g_ped_kill_streak >= 4) ? 3 : ((g_ped_kill_streak >= 2) ? 2 : 1);
            if (cur_w < target_w) {
                plr.set_wanted_level(target_w);
            }
        }

        const bool already_rag = vise::game::Ragdoll(inv).is_ragdoll(target);
        const bool should_rag  = headshot || force_ragdoll || (new_hp <= 0) || (damage >= 40);
        // NEVER reset tasks / re-trigger ragdoll on an already-ragdolled ped (eliminates 1-frame T-pose!)
        if (should_rag && !already_rag) {
            force_ped_ragdoll_for_gravgun(inv, target, player_ped, 1600, 3200);
        }
        if (impulse_mps > 0.05f && (should_rag || already_rag)) {
            vise::Vec3 cur = ent.get_velocity();
            vise::Vec3 add = vec_scale(dir, impulse_mps);
            add.z += impulse_mps * 0.12f;
            vise::Vec3 nv = vec_add(cur, add);
            float nl = vec_len(nv);
            if (nl > 24.0f) nv = vec_scale(nv, 24.0f / nl);
            ent.set_velocity(nv);
        }
    } else if (is_veh) {
        vise::game::Vehicle veh(inv, target);
        vise::Vec3 vc = veh.coords();
        vise::Vec3 vrot = veh.rotation_rad();
        vise::Vec3 vfwd = vise::game::rot_rad_to_forward(vrot);
        vise::Vec3 vright = vec_norm({vfwd.y, -vfwd.x, 0.0f});
        vise::Vec3 rel = vec_sub(hit_pos, vc);
        float local_fwd   = vec_dot(rel, vfwd);
        float local_right = vec_dot(rel, vright);
        float local_z     = rel.z;

        // 1. Smash matching car glass window on gunshot / crowbar hit to upper cabin or glass!
        if (local_z > 0.05f || damage >= 12) {
            int32_t win_primary = 4; // windscreen
            int32_t win_alt     = 6;
            if (local_fwd > 0.65f) {
                win_primary = 4; win_alt = 6; // Front windscreen
            } else if (local_fwd < -0.75f) {
                win_primary = 5; win_alt = 7; // Rear window
            } else if (local_right < 0.0f) {
                win_primary = (local_fwd >= -0.15f) ? 0 : 2; // FL / RL
                win_alt     = (local_fwd >= -0.15f) ? 2 : 0;
            } else {
                win_primary = (local_fwd >= -0.15f) ? 1 : 3; // FR / RR
                win_alt     = (local_fwd >= -0.15f) ? 3 : 1;
            }
            bool broke_any = false;
            for (int32_t wi : {win_primary, win_alt}) {
                if (inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_WINDOW_INTACT, target, wi)) {
                    (void)inv.invoke_void(vise::natives::VEHICLE::SMASH_VEHICLE_WINDOW, target, wi);
                    broke_any = true;
                }
            }
            if (!broke_any && local_z > 0.18f) {
                for (int32_t wi = 0; wi < 8; ++wi) {
                    if (inv.call<bool>(vise::natives::VEHICLE::IS_VEHICLE_WINDOW_INTACT, target, wi)) {
                        (void)inv.invoke_void(vise::natives::VEHICLE::SMASH_VEHICLE_WINDOW, target, wi);
                        broke_any = true;
                        break;
                    }
                }
            }
            if (broke_any) {
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(G6HL2_SURF_GLASS));
            }
            // Fire real invisible native bullet across glass so GTA VI spawns real glass shatter particles!
            ensure_blood_wep_hash(inv);
            if (g_blood_wep_hash != 0u && damage >= 12) {
                vise::Vec3 bf = vec_sub(hit_pos, vec_scale(dir, 0.35f));
                vise::Vec3 bt = vec_add(hit_pos, vec_scale(dir, 1.85f));
                (void)inv.invoke_void(
                    vise::natives::MISC::SHOOT_SINGLE_BULLET_BETWEEN_COORDS,
                    bf, bt, int32_t{1}, true, g_blood_wep_hash,
                    player_ped, false, 1000.0f, true);
            }
        }

        // 2. Shoot-through-glass occupant kill! Check ALL seats (-1..5) against both torso & head along ray!
        bool hit_occupant = false;
        for (int32_t seat = -1; seat <= 5; ++seat) {
            vise::NativeHandle occ = inv.call<vise::NativeHandle>(vise::natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT, target, seat);
            if (!occ.valid() || vise::game::handles_equal(occ, player_ped)) continue;
            vise::game::Entity oe(inv, occ);
            if (!oe.exists() || oe.is_entity_dead()) continue;
            vise::Vec3 base_p = oe.coords();
            vise::Vec3 head_p = {base_p.x, base_p.y, base_p.z + 0.55f};
            vise::Vec3 chest_p = {base_p.x, base_p.y, base_p.z + 0.25f};
            float best_perp = 999.0f;
            bool is_head = false;
            vise::Vec3 hit_pt = chest_p;
            for (int k = 0; k < 2; ++k) {
                vise::Vec3 pt = (k == 0) ? head_p : chest_p;
                float proj = vec_dot(vec_sub(pt, origin), dir);
                if (proj > 0.25f && proj < 120.0f) {
                    vise::Vec3 closest = vec_add(origin, vec_scale(dir, proj));
                    float perp = vec_len(vec_sub(pt, closest));
                    if (perp < best_perp) {
                        best_perp = perp;
                        is_head = (k == 0 && perp < 0.36f);
                        hit_pt = pt;
                    }
                }
            }
            if (best_perp < 0.82f) {
                g_hitmarker_t = 0.13f;
                int hp = oe.health();
                int mhp = oe.max_health();
                float sc = (mhp > 110) ? (static_cast<float>(mhp) / 100.0f) : 1.0f;
                int sd = is_head ? (hp + 100) : std::max(1, static_cast<int>(std::round(damage * sc * 1.85f)));
                oe.set_health(std::max(0, hp - sd), player_ped, true, false);
                spawn_ped_blood(inv, player_ped, occ, hit_pt, dir);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(G6HL2_SURF_FLESH));
                hit_occupant = true;
                break;
            }
        }
        if (hit_occupant) return;

        // 3. Realistic ZONAL vehicle damage!
        //    Doors/sides NEVER blow up the hood/engine! Only sustained shots directly into the front hood damage the engine!
        g_hitmarker_t = 0.11f;

        if (local_fwd > 0.95f) {
            // Front hood / engine bay: light realistic bullet wear (~80-120 SMG rounds to destroy engine, NOT 3 shots!)
            float prev_eng = veh.engine_health();
            float eng_dmg = static_cast<float>(damage) * 0.00008f;
            if (prev_eng > 0.01f) {
                float eng = std::max(0.0f, prev_eng - eng_dmg);
                veh.set_engine_health(eng);
                if (prev_eng > 0.05f && eng <= 0.02f) {
                    vise::game::Fire(inv).add_owned_explosion(
                        player_ped, vec_add(vc, vec_scale(vfwd, 1.5f)),
                        vise::game::ExplosionTag::Car, 1.25f, true, false, 0.50f);
                }
            }
        } else if (local_fwd < -1.15f) {
            // Rear fuel tank area: only explodes after sustained rear hits if tank was originally intact
            float prev_pet = veh.petrol_tank_health();
            float pet_dmg = static_cast<float>(damage) * 0.00010f;
            if (prev_pet > 0.12f) {
                float pet = std::max(0.0f, prev_pet - pet_dmg);
                veh.set_petrol_tank_health(pet);
                if (pet <= 0.02f) {
                    vise::game::Fire(inv).add_owned_explosion(
                        player_ped, vec_sub(vc, vec_scale(vfwd, 1.5f)),
                        vise::game::ExplosionTag::Car, 1.25f, true, false, 0.50f);
                }
            }
        } else {
            // Doors / cabin / roof: zero engine damage, zero hood breaking, never explodes!
            float bod = veh.body_health();
            if (bod > 0.50f) {
                veh.set_body_health(std::max(0.50f, bod - static_cast<float>(damage) * 0.00004f));
            }
        }

        if (impulse_mps >= 12.0f) {
            auto wi = compute_entity_weight(inv, target, true, false);
            vise::Vec3 cur = ent.get_velocity();
            vise::Vec3 add = vec_scale(dir, std::min(impulse_mps * 0.12f * wi.mass_scale, 4.5f));
            ent.set_velocity(vec_add(cur, add));
        }
    } else {
        vise::Vec3 cur = ent.get_velocity();
        vise::Vec3 add = vec_scale(dir, impulse_mps * 0.9f);
        add.z += impulse_mps * 0.15f;
        ent.set_velocity(vec_add(cur, add));
    }
}

static std::optional<vise::game::World::RaycastHit> cast_cone_entity_ray(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::Vec3 origin,
    vise::Vec3 fwd,
    vise::Vec3 right,
    vise::Vec3 up,
    float max_dist,
    vise::NativeHandle ignore_ped)
{
    static constexpr float kOffsets[9][2] = {
        {0.0f, 0.0f}, {0.03f, 0.0f}, {-0.03f, 0.0f}, {0.0f, 0.03f}, {0.0f, -0.03f},
        {0.055f, 0.035f}, {-0.055f, 0.035f}, {0.055f, -0.045f}, {-0.055f, -0.045f}
    };
    for (int i = 0; i < 9; ++i) {
        vise::Vec3 d = vec_norm(vec_add(fwd, vec_add(vec_scale(right, kOffsets[i][0]), vec_scale(up, kOffsets[i][1]))));
        auto hit = world.raycast(origin, vec_add(origin, vec_scale(d, max_dist)), -1, ignore_ped, 4);
        if (hit.has_value() && hit->hit && hit->entity.valid() &&
            !vise::game::handles_equal(hit->entity, ignore_ped)) {
            // Only grab/hit real movable entities (vehicles, peds, objects — NEVER static world ground/walls!)
            const bool valid_type =
                inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit->entity) ||
                inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity) ||
                inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, hit->entity);
            if (valid_type) return hit;
        }
    }
    return std::nullopt;
}

static void fire_hitscan_pellet(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::NativeHandle player_ped,
    vise::Vec3 origin,
    vise::Vec3 dir,
    vise::Vec3 right,
    vise::Vec3 up,
    float range,
    int damage,
    float impulse,
    bool force_ragdoll,
    bool micro_assist = false,
    bool play_impact_fx = true)
{
    auto hit = raycast_with_material(inv, origin, vec_add(origin, vec_scale(dir, range)), -1, player_ped, 0);
    if (!hit.has_value() || !hit->hit) {
        hit = raycast_with_material(inv, origin, vec_add(origin, vec_scale(dir, range)), -1, player_ped, 4);
    }
    if (hit.has_value() && hit->hit) {
        if (hit->entity.valid() && !vise::game::handles_equal(hit->entity, player_ped)) {
            bool is_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
            damage_and_knock_entity(inv, player_ped, hit->entity, origin, hit->coords, dir, damage, impulse, force_ragdoll);
            if (play_impact_fx && !is_ped && g_impact_sfx_cd <= 0.0f) {
                auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, hit->entity, hit->material_hash);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(surf));
                g_impact_sfx_cd = 0.16f;
                if (surf == G6HL2_SURF_METAL) draw_world_point_light(inv, hit->coords, 255, 210, 120, 2.5f, 5.0f);
            }
            return;
        }
        if (play_impact_fx && g_impact_sfx_cd <= 0.0f) {
            auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, {}, hit->material_hash);
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(surf));
            g_impact_sfx_cd = 0.16f;
            if (surf == G6HL2_SURF_METAL || surf == G6HL2_SURF_CONCRETE) {
                draw_world_point_light(inv, hit->coords, 255, 200, 110, 2.0f, 3.5f);
            }
        }
    }
    if (micro_assist) {
        static constexpr float kMicro[4][2] = {
            {0.008f, 0.0f}, {-0.008f, 0.0f}, {0.0f, 0.008f}, {0.0f, -0.008f}
        };
        for (auto& m : kMicro) {
            vise::Vec3 d2 = vec_norm(vec_add(dir, vec_add(vec_scale(right, m[0]), vec_scale(up, m[1]))));
            auto h2 = world.raycast(origin, vec_add(origin, vec_scale(d2, range)), -1, player_ped, 4);
            if (h2.has_value() && h2->hit && h2->entity.valid() &&
                !vise::game::handles_equal(h2->entity, player_ped)) {
                damage_and_knock_entity(inv, player_ped, h2->entity, origin, h2->coords, d2, damage, impulse, force_ragdoll);
                return;
            }
        }
    }
}

static void start_weapon_reload(int wep, bool send_hl2_reload) {
    if (wep < 0 || wep >= G6HL2_WEP_COUNT) return;
    if (g_clip_max[wep] <= 0 || kWeapons[wep].reload_time <= 0.0f) return;
    if (g_clip_ammo[wep] >= g_clip_max[wep] || (!g_sv_infinity_ammo && g_reserve_ammo[wep] <= 0)) return;
    if (g_reload_timer > 0.0f) return;
    if (g_auto_fire_held) {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
        g_auto_fire_held = false;
    }
    g_reload_timer = kWeapons[wep].reload_time;
    g_reload_wep   = wep;
    if (send_hl2_reload) {
        push_bridge_cmd(G6HL2_CMD_RELOAD, 0, 0);
    }
}

static bool try_consume_primary_ammo(int wep, int count = 1) {
    if (wep < 0 || wep >= G6HL2_WEP_COUNT || g_clip_max[wep] <= 0) return true;
    if (g_reload_timer > 0.0f) return false;

    // sv_infinity_ammo 1: throwables/single-pool weapons (Frag, RPG) never deplete; magazine guns still empty & reload!
    if (g_sv_infinity_ammo && kWeapons[wep].reload_time <= 0.0f) {
        g_clip_ammo[wep] = g_clip_max[wep];
        g_ammo_flash = 1.0f;
        push_bridge_cmd(G6HL2_CMD_REFILL_WEP_AMMO, wep, 0);
        return true;
    }

    if (g_clip_ammo[wep] <= 0) {
        if (g_auto_fire_held) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
            g_auto_fire_held = false;
        }
        if ((g_reserve_ammo[wep] > 0 || g_sv_infinity_ammo) && kWeapons[wep].reload_time > 0.0f) {
            start_weapon_reload(wep, true);
        } else {
            // Out of ammo completely: play dryfire click, NEVER send +attack to hl2.exe (prevents HL2 auto-switching to .357!)
            if (g_empty_sfx_cd <= 0.0f) {
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_WEP_EMPTY, 0);
                g_empty_sfx_cd = 0.35f;
            }
            // Keep RPG in hand even at 0 rockets (authentic HL2); only auto-switch empty Frag/guns!
            if (wep != G6HL2_WEP_RPG && g_empty_autoswitch_t <= 0.0f) {
                g_empty_autoswitch_t = 0.25f;
            }
        }
        return false;
    }

    g_clip_ammo[wep] = std::max(0, g_clip_ammo[wep] - count);
    g_ammo_flash = 1.0f;

    if (g_clip_ammo[wep] == 0) {
        if ((g_reserve_ammo[wep] > 0 || g_sv_infinity_ammo) && kWeapons[wep].reload_time > 0.0f) {
            // Enter authentic HL2 reload lockout immediately after this final round in the magazine!
            g_reload_timer = kWeapons[wep].reload_time;
            g_reload_wep   = wep;
            // Release +attack after shot completes so HL2 enters reload cleanly without firing through reload
            if (g_auto_fire_held) {
                push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
                g_auto_fire_held = false;
            }
        } else if (g_reserve_ammo[wep] == 0 && wep != G6HL2_WEP_RPG) {
            // Final grenade / bullet spent: lock firing & sync-switch BOTH plugin & hl2.exe cleanly to Gravity Gun!
            // (RPG stays in hand so you can laser-guide your last rocket and keep the launcher equipped!)
            if (g_auto_fire_held) {
                push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
                g_auto_fire_held = false;
            }
            g_pri_cd = std::max(g_pri_cd, 0.90f);
            g_sec_cd = std::max(g_sec_cd, 0.90f);
            g_empty_autoswitch_t = (wep == G6HL2_WEP_FRAG) ? 0.58f : 0.40f;
        }
    }
    return true;
}

static void alert_nearby_npcs_to_gunshot(vise::game::NativeInvoker inv, vise::NativeHandle player_ped, vise::Vec3 pos) {
    if (g_gunshot_alert_cd > 0.0f) return;
    g_gunshot_alert_cd = 0.65f;
    // Zero-damage, invisible, audible-only air event -> makes nearby GTA VI pedestrians & drivers react/flee!
    vise::game::Fire(inv).add_owned_explosion(player_ped, pos, vise::game::ExplosionTag::DirAir, 0.0f, true, true, 0.0f);
}

static void handle_primary_fire(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::game::Camera& cam,
    vise::NativeHandle player_ped,
    vise::Vec3 cam_pos,
    vise::Vec3 cam_fwd,
    vise::Vec3 cam_right,
    vise::Vec3 cam_up)
{
    if (g_reload_timer > 0.0f) return;
    // Authentic HL2 RPG rule: ONLY 1 guided rocket can be in flight at a time!
    if (g_current_weapon == G6HL2_WEP_RPG) {
        for (const auto& p : g_projectiles) {
            if (p.kind == ProjKind::RpgRocket) {
                g_pri_cd = 0.15f;
                return;
            }
        }
    }
    if (g_clip_max[g_current_weapon] > 0 && !try_consume_primary_ammo(g_current_weapon, 1)) {
        g_pri_cd = 0.18f;
        return;
    }
    g_pri_cd = kWeapons[g_current_weapon].primary_cooldown;

    switch (g_current_weapon) {
    case G6HL2_WEP_CROWBAR: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 80);
        g_recoil_kick = 0.45f;
        // Center material raycast first so hitting car windows, glass doors & store displays plays exact GLASS sound!
        auto mat_hit = raycast_with_material(inv, cam_pos, vec_add(cam_pos, vec_scale(cam_fwd, 3.2f)), -1, player_ped, 0);
        auto ent_hit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, 3.2f, player_ped);
        if (ent_hit.has_value()) {
            bool is_veh = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, ent_hit->entity);
            uint32_t mh = (mat_hit.has_value() && mat_hit->hit) ? mat_hit->material_hash : 0u;
            auto surf = detect_surface_at_hit(inv, player_ped, ent_hit->coords, ent_hit->normal, ent_hit->entity, mh);
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_CROWBAR_HIT, static_cast<int32_t>(surf));
            // Crowbar is strong vs NPCs (45 dmg) but very light cosmetic wear vs cars (6 dmg, never wrecks cars fast!)
            damage_and_knock_entity(inv, player_ped, ent_hit->entity, cam_pos, ent_hit->coords, cam_fwd,
                is_veh ? 6 : 45, is_veh ? 1.5f : 9.5f, !is_veh);
        } else {
            // 3-ray sweep with material query (options=0 catches store shelves, glass cases, windows & counters!)
            static constexpr float kCbOff[3] = {0.0f, 0.045f, -0.045f};
            for (float ox : kCbOff) {
                vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_scale(cam_right, ox)));
                auto surf_hit = (ox == 0.0f && mat_hit.has_value() && mat_hit->hit)
                    ? mat_hit
                    : raycast_with_material(inv, cam_pos, vec_add(cam_pos, vec_scale(d, 3.2f)), -1, player_ped, 0);
                if (surf_hit.has_value() && surf_hit->hit) {
                    auto surf = detect_surface_at_hit(inv, player_ped, surf_hit->coords, surf_hit->normal, surf_hit->entity, surf_hit->material_hash);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_CROWBAR_HIT, static_cast<int32_t>(surf));
                    break;
                }
            }
        }
        break;
    }
    case G6HL2_WEP_PHYSCANNON: {
        for (auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade && p.held_by_e) {
                p.held_by_e = false;
                p.on_ground = false;
                p.vel = vec_scale(cam_fwd, 28.0f);
                p.vel.z += 2.0f;
                g_recoil_kick = 0.65f;
                g_grav_punt_flash = 1.0f;
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 2, 0);
                trigger_muzzle_light(1.0f, 0.58f, 0.14f, 0.90f);
                cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.35f);
                return;
            }
        }
        if (g_held_entity.valid()) {
            g_recoil_kick = 0.68f;
            release_gravgun_entity(inv, player_ped, true, cam_fwd);
            cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.42f);
        } else {
            for (auto& p : g_projectiles) {
                if (p.kind == ProjKind::FragGrenade) {
                    vise::Vec3 to_g = vec_sub(p.pos, cam_pos);
                    float d = vec_len(to_g);
                    if (d < 14.0f && vec_dot(vec_norm(to_g), cam_fwd) > 0.88f) {
                        p.on_ground = false;
                        p.vel = vec_scale(cam_fwd, 28.0f);
                        p.vel.z += 2.2f;
                        g_recoil_kick = 0.60f;
                        g_grav_punt_flash = 1.0f;
                        push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 1, 0);
                        trigger_muzzle_light(1.0f, 0.58f, 0.14f, 0.90f);
                        return;
                    }
                }
            }
            auto hit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, g_super_gravgun ? 24.0f : 13.0f, player_ped);
            if (hit.has_value()) {
                bool is_veh = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit->entity);
                bool is_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
                auto wi = compute_entity_weight(inv, hit->entity, is_veh, is_ped);
                if (wi.weight_cls >= 2 || wi.punt_speed <= 0.1f) {
                    // Too heavy to punt with Orange Gravity Gun: block LMB & play authentic HL2 tooheavy/dryfire!
                    push_bridge_cmd(G6HL2_CMD_GRAVGUN_DRYFIRE, 1, 2);
                    break;
                }
                g_recoil_kick = 0.62f;
                trigger_muzzle_light(g_super_gravgun ? 0.25f : 1.0f, g_super_gravgun ? 0.78f : 0.58f, g_super_gravgun ? 1.0f : 0.14f, 0.80f);
                g_grav_punt_flash = 0.90f;
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 1, wi.weight_cls);
                if (is_veh) {
                    vise::game::Entity ent(inv, hit->entity);
                    float launch_spd = wi.punt_speed * 0.80f;
                    if (ent.exists()) {
                        enable_gravgun_vehicle_deformation(inv, hit->entity);
                        vise::Vec3 v = vec_add(ent.get_velocity(), vec_scale(cam_fwd, launch_spd));
                        v.z += wi.punt_vz * 0.85f;
                        float vl = vec_len(v);
                        if (vl > 32.0f) v = vec_scale(v, 32.0f / vl);
                        ent.set_velocity(v);
                        if (wi.weight_cls < 2) add_thrown_spin(inv, hit->entity, true);
                    }
                    // Immediate strong Gravity Gun blast crumple, shattered glass & panel/tyre damage at hit point!
                    apply_gravgun_vehicle_hit_damage(inv, player_ped, hit->entity, hit->coords, launch_spd, true);
                } else {
                    damage_and_knock_entity(inv, player_ped, hit->entity, cam_pos, hit->coords, cam_fwd, 24, wi.punt_speed * 0.85f, true);
                }
                vise::Vec3 blast_pos = vec_sub(hit->coords, vec_scale(cam_fwd, 0.65f));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, blast_pos, vise::game::ExplosionTag::DirAir,
                    0.12f, false, true, 0.12f);
                if (!is_ped) add_thrown_spin(inv, hit->entity, is_veh);
                cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.22f);
            } else {
                // Authentic HL2 Gravity Gun: aiming at nothing/wall empty-handed cannot blast — dry-fire sound only!
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_DRYFIRE, 1, 0);
            }
        }
        break;
    }
    case G6HL2_WEP_PISTOL:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 70);
        trigger_muzzle_light(1.0f, 0.75f, 0.32f, 0.85f);
        alert_nearby_npcs_to_gunshot(inv, player_ped, vec_add(cam_pos, vec_scale(cam_fwd, 2.5f)));
        g_recoil_kick = 0.30f;
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, cam_fwd, cam_right, cam_up, 140.0f, 22, 1.5f, false, true);
        break;
    case G6HL2_WEP_357:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 90);
        trigger_muzzle_light(1.0f, 0.70f, 0.25f, 1.0f);
        alert_nearby_npcs_to_gunshot(inv, player_ped, vec_add(cam_pos, vec_scale(cam_fwd, 2.5f)));
        g_recoil_kick = 0.85f;
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, cam_fwd, cam_right, cam_up, 200.0f, 85, 8.0f, true, true);
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.40f);
        break;
    case G6HL2_WEP_SMG1: {
        // Hold +attack while clip > 0; on final round of magazine pulse briefly so HL2 enters reload without looping!
        if (g_clip_ammo[G6HL2_WEP_SMG1] == 0) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 65);
            g_auto_fire_held = false;
        } else if (!g_auto_fire_held) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 0);
            g_auto_fire_held = true;
        }
        trigger_muzzle_light(1.0f, 0.76f, 0.30f, 0.80f);
        alert_nearby_npcs_to_gunshot(inv, player_ped, vec_add(cam_pos, vec_scale(cam_fwd, 2.5f)));
        g_recoil_kick = 0.20f;
        float s1 = std::sin(static_cast<float>(g_cmd_seq) * 1.7f) * 0.008f;
        float s2 = std::cos(static_cast<float>(g_cmd_seq) * 2.3f) * 0.008f;
        vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_add(vec_scale(cam_right, s1), vec_scale(cam_up, s2))));
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, d, cam_right, cam_up, 120.0f, 18, 0.8f, false, true);
        break;
    }
    case G6HL2_WEP_AR2: {
        if (g_clip_ammo[G6HL2_WEP_AR2] == 0) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 70);
            g_auto_fire_held = false;
        } else if (!g_auto_fire_held) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 0);
            g_auto_fire_held = true;
        }
        trigger_muzzle_light(0.25f, 0.78f, 1.0f, 0.95f);
        alert_nearby_npcs_to_gunshot(inv, player_ped, vec_add(cam_pos, vec_scale(cam_fwd, 2.5f)));
        g_recoil_kick = 0.28f;
        float s1 = std::sin(static_cast<float>(g_cmd_seq) * 1.9f) * 0.006f;
        float s2 = std::cos(static_cast<float>(g_cmd_seq) * 2.7f) * 0.006f;
        vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_add(vec_scale(cam_right, s1), vec_scale(cam_up, s2))));
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, d, cam_right, cam_up, 160.0f, 28, 1.5f, false, true);
        break;
    }
    case G6HL2_WEP_SHOTGUN: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 85);
        trigger_muzzle_light(1.0f, 0.68f, 0.22f, 1.0f);
        alert_nearby_npcs_to_gunshot(inv, player_ped, vec_add(cam_pos, vec_scale(cam_fwd, 2.5f)));
        g_recoil_kick = 0.72f;
        static constexpr float kPellets[7][2] = {
            {0.0f,0.0f}, {0.030f,0.010f}, {-0.030f,-0.010f}, {0.014f,-0.026f},
            {-0.014f,0.026f}, {0.038f,-0.018f}, {-0.038f,0.018f}
        };
        for (int pi = 0; pi < 7; ++pi) {
            vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_add(vec_scale(cam_right, kPellets[pi][0]), vec_scale(cam_up, kPellets[pi][1]))));
            fire_hitscan_pellet(inv, world, player_ped, cam_pos, d, cam_right, cam_up, 55.0f, 18, 0.85f, false, false, (pi == 0 || pi == 3));
        }
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.30f);
        break;
    }
    case G6HL2_WEP_CROSSBOW:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 90);
        trigger_muzzle_light(1.0f, 0.55f, 0.10f, 0.65f);
        g_recoil_kick = 0.55f;
        g_projectiles.push_back({
            ProjKind::CrossbowBolt,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.0f)),
            vec_scale(cam_fwd, 115.0f),
            0.0f, 4.0f, 0
        });
        break;
    case G6HL2_WEP_FRAG: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 100);
        g_recoil_kick = 0.35f;
        vise::Vec3 v = vec_scale(cam_fwd, 17.5f);
        v.z += 3.8f;
        g_projectiles.push_back({
            ProjKind::FragGrenade,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.0f)),
            v, 0.0f, 3.6f, 0
        });
        break;
    }
    case G6HL2_WEP_RPG:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 110);
        push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_RPG_LAUNCH, 0);
        g_last_rpg_vol = 10;
        g_rpg_vol_cd   = 0.08f;
        trigger_muzzle_light(1.0f, 0.52f, 0.12f, 1.0f);
        g_recoil_kick = 0.95f;
        g_projectiles.push_back({
            ProjKind::RpgRocket,
            vec_add(cam_pos, vec_scale(cam_fwd, 0.85f)),
            vec_scale(cam_fwd, 32.0f),
            0.0f, 5.2f, 0
        });
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.65f);
        break;
    case G6HL2_WEP_BUGBAIT: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 90);
        g_recoil_kick = 0.25f;
        vise::Vec3 v = vec_scale(cam_fwd, 19.0f);
        v.z += 4.0f;
        g_projectiles.push_back({
            ProjKind::BugbaitPod,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.0f)),
            v, 0.0f, 4.0f, 0
        });
        break;
    }
    default: break;
    }
}

static void handle_secondary_fire(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::game::Camera& cam,
    vise::NativeHandle player_ped,
    vise::Vec3 cam_pos,
    vise::Vec3 cam_fwd,
    vise::Vec3 cam_right,
    vise::Vec3 cam_up)
{
    g_sec_cd = kWeapons[g_current_weapon].secondary_cooldown;

    switch (g_current_weapon) {
    case G6HL2_WEP_PHYSCANNON: {
        for (auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade && p.held_by_e) {
                p.held_by_e = false;
                p.vel = vec_scale(cam_fwd, 3.0f);
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_HOLD, 0, 0);
                return;
            }
        }
        if (g_held_entity.valid()) {
            release_gravgun_entity(inv, player_ped, false, {});
        } else {
            for (auto& p : g_projectiles) {
                if (p.kind == ProjKind::FragGrenade) {
                    vise::Vec3 to_g = vec_sub(p.pos, cam_pos);
                    float d = vec_len(to_g);
                    if (d < 16.0f && vec_dot(vec_norm(to_g), cam_fwd) > 0.85f) {
                        p.held_by_e = true;
                        p.on_ground = false;
                        push_bridge_cmd(G6HL2_CMD_GRAVGUN_HOLD, 1, 0);
                        return;
                    }
                }
            }
            auto hit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, g_super_gravgun ? 28.0f : 20.0f, player_ped);
            if (hit.has_value() && hit->entity.valid()) {
                g_held_entity = hit->entity;
                g_held_is_vehicle = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, g_held_entity);
                g_held_is_ped     = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, g_held_entity);
                auto wi = compute_entity_weight(inv, g_held_entity, g_held_is_vehicle, g_held_is_ped);
                g_held_weight_cls = wi.weight_cls;
                g_held_mass_scale = wi.mass_scale;
                g_held_dist       = wi.hold_dist;
                g_held_punt_spd   = wi.punt_speed;
                g_held_punt_vz    = wi.punt_vz;
                g_held_kp         = wi.kp;
                g_held_max_pull   = wi.max_pull;
                g_ragdoll_recheck_cd = 0.65f;
                vise::game::Entity ent(inv, g_held_entity);
                vise::Vec3 orig_rot = ent.rotation_rad();
                g_held_orig_pitch    = orig_rot.x;
                g_held_orig_roll     = orig_rot.y;
                g_held_cur_yaw       = orig_rot.z;
                g_held_rel_yaw       = orig_rot.z - cam.cam_rot_rad().z;
                g_held_smooth_target = ent.coords();
                g_held_have_smooth   = true;
                ent.set_has_gravity(false);
                if (g_held_is_ped && !vise::game::Ragdoll(inv).is_ragdoll(g_held_entity)) {
                    force_ped_ragdoll_for_gravgun(inv, g_held_entity, player_ped, 7000, 14000);
                }
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_HOLD, 1, wi.weight_cls);
                if (g_super_gravgun) push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_SUPER_ZAP, 0);
            } else {
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_DRYFIRE, 1, 0);
            }
        }
        break;
    }
    case G6HL2_WEP_SMG1: {
        if (g_reload_timer > 0.0f) return;
        if (!g_sv_infinity_ammo && g_alt_ammo[G6HL2_WEP_SMG1] <= 0) {
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_WEP_EMPTY, 0);
            return;
        }
        if (!g_sv_infinity_ammo) g_alt_ammo[G6HL2_WEP_SMG1]--;
        else push_bridge_cmd(G6HL2_CMD_REFILL_WEP_AMMO, G6HL2_WEP_SMG1, 1);
        g_ammo_flash = 1.0f;
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 90);
        trigger_muzzle_light(1.0f, 0.65f, 0.20f, 0.90f);
        g_recoil_kick = 0.65f;
        vise::Vec3 v = vec_scale(cam_fwd, 30.0f);
        v.z += 2.6f;
        // Spawn close (0.55m) so aiming straight at feet for SMG1 nade-boost never spawns below ground!
        g_projectiles.push_back({
            ProjKind::SmgGrenade,
            vec_add(cam_pos, vec_scale(cam_fwd, 0.55f)),
            v, 0.0f, 5.0f, 0
        });
        break;
    }
    case G6HL2_WEP_AR2:
        if (g_reload_timer > 0.0f) return;
        if (!g_sv_infinity_ammo && g_alt_ammo[G6HL2_WEP_AR2] <= 0) {
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_WEP_EMPTY, 0);
            return;
        }
        if (!g_sv_infinity_ammo) g_alt_ammo[G6HL2_WEP_AR2]--;
        else push_bridge_cmd(G6HL2_CMD_REFILL_WEP_AMMO, G6HL2_WEP_AR2, 1);
        g_ammo_flash = 1.0f;
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 100);
        trigger_muzzle_light(1.0f, 0.92f, 0.65f, 1.0f);
        g_recoil_kick = 0.80f;
        g_projectiles.push_back({
            ProjKind::Ar2EnergyBall,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.3f)),
            vec_scale(cam_fwd, 26.0f),
            0.0f, 4.2f, 5
        });
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.45f);
        break;
    case G6HL2_WEP_SHOTGUN: {
        if (g_reload_timer > 0.0f) return;
        int take = std::min(2, g_clip_ammo[G6HL2_WEP_SHOTGUN]);
        if (take <= 0 || !try_consume_primary_ammo(G6HL2_WEP_SHOTGUN, take)) return;
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 100);
        trigger_muzzle_light(1.0f, 0.65f, 0.20f, 1.0f);
        g_recoil_kick = 0.90f;
        for (int i = 0; i < 12; ++i) {
            float a = static_cast<float>(i) * (6.2831853f / 12.0f);
            float r = (i % 2 == 0) ? 0.044f : 0.024f;
            vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_add(vec_scale(cam_right, std::cos(a) * r),
                                                             vec_scale(cam_up, std::sin(a) * r))));
            fire_hitscan_pellet(inv, world, player_ped, cam_pos, d, cam_right, cam_up, 50.0f, 20, 1.25f, false, false, (i % 4 == 0));
        }
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.45f);
        break;
    }
    case G6HL2_WEP_CROSSBOW: {
        if (g_crossbow_zoomed) {
            disable_crossbow_zoom(cam);
        } else {
            auto rot = cam.cam_rot_rad();
            g_zoom_cam = cam.create_camera_with_params(
                vise::game::Camera::kCamDefaultAnimated, cam_pos, rot, 20.0f, true, 2);
            if (g_zoom_cam != 0) {
                cam.render_script_cams(true, false, 0);
                g_crossbow_zoomed = true;
            }
        }
        break;
    }
    case G6HL2_WEP_FRAG: {
        if (!try_consume_primary_ammo(G6HL2_WEP_FRAG, 1)) return;
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 100);
        vise::Vec3 v = vec_scale(cam_fwd, 8.5f);
        v.z += 1.2f;
        g_projectiles.push_back({
            ProjKind::FragGrenade,
            vec_add(cam_pos, vec_scale(cam_fwd, 0.9f)),
            v, 0.0f, 3.6f, 0
        });
        break;
    }
    case G6HL2_WEP_RPG:
        g_rpg_laser_on = !g_rpg_laser_on;
        break;
    case G6HL2_WEP_BUGBAIT:
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 90);
        break;
    default:
        push_bridge_cmd(G6HL2_CMD_SECONDARY_FIRE, 1, 80);
        break;
    }
}

static void detonate_car_killer_explosion(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::game::Fire& fire,
    vise::NativeHandle player_ped,
    vise::Vec3 pos,
    vise::NativeHandle direct_entity,
    vise::game::ExplosionTag main_tag,
    float radius,
    float damage_scale,
    float car_dmg_norm,
    float cam_shake,
    bool is_rpg = false,
    float self_boost_hu = 600.0f)
{
    bool apply_self_boost = false;
    float boost_falloff = 0.0f;
    float player_dist   = 100.0f;
    vise::Vec3 boost_dir{0.0f, 0.0f, 1.0f};
    vise::game::Player player = vise::game::Player::local(inv);
    vise::game::Entity p_ent(inv, player_ped);
    if (p_ent.exists()) {
        vise::Vec3 p_pos = g_move.state.initialized
            ? vise::Vec3{g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}
            : p_ent.coords();
        vise::Vec3 to_p = vec_sub(p_pos, pos);
        player_dist = vec_len(to_p);
        float boost_rad = std::max(radius + 1.2f, 6.8f);
        if (g_hl2_active && !g_noclip && self_boost_hu > 1.0f && player_dist < boost_rad) {
            apply_self_boost = true;
            boost_falloff = std::clamp(1.0f - (player_dist / boost_rad) * 0.65f, 0.35f, 1.0f);
            // Authentic Half-Life 2 horizontal nade/SMG/RPG boost (mostly horizontal push, very low hop!)
            float hlen = std::hypot(to_p.x, to_p.y);
            if (hlen > 0.18f) {
                boost_dir = {to_p.x / hlen, to_p.y / hlen, 0.0f};
            } else {
                // Explosion dead under feet: push horizontally along player's facing direction!
                vise::Vec3 cf = vise::game::rot_rad_to_forward(vise::game::Camera(inv).cam_rot_rad());
                float cfl = std::hypot(cf.x, cf.y);
                boost_dir = (cfl > 0.01f) ? vise::Vec3{cf.x / cfl, cf.y / cfl, 0.0f} : vise::Vec3{0.0f, 1.0f, 0.0f};
            }
        }
    }

    int dist_vol = std::clamp(static_cast<int>(std::round(100.0f / (1.0f + player_dist * 0.045f))), 10, 100);
    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, is_rpg ? G6HL2_SFX_RPG_EXPLODE : G6HL2_SFX_EXPLODE, dist_vol);
    if (is_rpg) g_last_rpg_vol = -1;

    int pre_hp = apply_self_boost ? p_ent.health() : 0;
    int max_hp = apply_self_boost ? std::max(100, p_ent.max_health()) : 100;
    if (apply_self_boost) {
        // 600ms dual shield (player + entity) guarantees neither Frag, SMG1 nor RPG native blasts insta-kill you!
        g_blast_shield_t = std::max(g_blast_shield_t, 0.60f);
        player.set_invincible(true);
        p_ent.set_invincible(true);
    }

    fire.add_owned_explosion(player_ped, pos, main_tag, damage_scale, true, false, cam_shake);

    if (apply_self_boost) {
        // Authentic HL2 nade/SMG/RPG boost: huge horizontal speed (x1.45 when crouched with Ctrl), LOW vertical hop!
        const bool crouched = key_down(VK_CONTROL);
        const float crouch_mult = crouched ? 1.45f : 1.0f;
        if (!g_move.state.initialized) {
            auto cp = p_ent.coords();
            g_move.reset({cp.x, cp.y, cp.z}, {}, false);
        }
        float horiz_boost = self_boost_hu * boost_falloff * crouch_mult;
        float hop_vz      = (crouched ? 210.0f : 165.0f) * std::clamp(boost_falloff + 0.15f, 0.65f, 1.0f);
        g_move.state.velocity_hu.x += boost_dir.x * horiz_boost;
        g_move.state.velocity_hu.y += boost_dir.y * horiz_boost;
        g_move.state.velocity_hu.z  = std::max(g_move.state.velocity_hu.z, 0.0f) + hop_vz;
        g_move.state.on_ground = false;
        g_move.state.pos_m.z  += 0.26f;
        p_ent.set_has_gravity(false);
        p_ent.set_coords({g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}, false, false, false, 0.0f);
        p_ent.set_velocity({
            g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
            g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
            g_move.state.velocity_hu.z * g6hl2::kHuToMeters
        });

        if (!g_console_god) {
            int self_dmg = std::max(5, static_cast<int>(std::round((20.0f * static_cast<float>(max_hp) / 100.0f) * boost_falloff)));
            int min_hp = g_console_buddha ? 1 : 0;
            int new_hp = std::max(min_hp, pre_hp - self_dmg);
            p_ent.set_health(new_hp, {}, false, false);
            vise::game::Graphics(inv).animpostfx_stop_all();
            g_suppress_postfx_t = 0.75f;
            int hud_hp = std::clamp(static_cast<int>(std::round(static_cast<float>(new_hp) * 100.0f / static_cast<float>(max_hp))), 1, 100);
            g_last_synced_hp = hud_hp;
            push_bridge_cmd(G6HL2_CMD_SYNC_HEALTH, hud_hp, 0);
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_PAIN, 0);
            g_pain_sfx_cd = 0.50f;
        } else {
            p_ent.set_health(max_hp, {}, false, false);
        }
    }

    auto damage_vehicle = [&](vise::NativeHandle h, bool direct) {
        if (!h.valid() || vise::game::handles_equal(h, player_ped)) return;
        if (!inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, h)) return;
        vise::game::Vehicle veh(inv, h);
        if (!veh.exists()) return;
        vise::Vec3 vc = veh.coords();
        float dmg = direct ? (car_dmg_norm * 1.45f) : car_dmg_norm;
        float eng = std::max(0.0f, veh.engine_health() - dmg);
        float bod = std::max(0.0f, veh.body_health() - dmg);
        float pet = std::max(0.0f, veh.petrol_tank_health() - dmg);
        veh.set_engine_health(eng);
        veh.set_body_health(bod);
        veh.set_petrol_tank_health(pet);
        vise::Vec3 away = vec_norm(vec_sub(vc, pos));
        vise::Vec3 launch = vec_scale(away, direct ? 7.0f : 4.5f);
        launch.z = direct ? 4.5f : 2.8f;
        veh.set_velocity(vec_add(veh.get_velocity(), launch));
        if (eng <= 0.08f || pet <= 0.08f) {
            fire.add_owned_explosion(player_ped, vc, vise::game::ExplosionTag::Car, 1.35f, true, false, 0.50f);
        }
    };

    if (direct_entity.valid()) {
        damage_vehicle(direct_entity, true);
    }

    static constexpr float kDirs[8][2] = {
        {1,0}, {-1,0}, {0,1}, {0,-1}, {0.707f,0.707f}, {-0.707f,0.707f}, {0.707f,-0.707f}, {-0.707f,-0.707f}
    };
    vise::Vec3 origin{pos.x, pos.y, pos.z + 0.55f};
    for (auto& d : kDirs) {
        vise::Vec3 to{origin.x + d[0] * radius, origin.y + d[1] * radius, origin.z};
        auto h = world.raycast(origin, to, -1, player_ped, 4);
        if (h.has_value() && h->hit && h->entity.valid()) {
            damage_vehicle(h->entity, false);
        }
    }
}

static void step_projectiles(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::game::Fire& fire,
    vise::game::Hud& hud,
    vise::NativeHandle player_ped,
    vise::Vec3 cam_pos,
    vise::Vec3 cam_fwd,
    vise::Vec3 cam_right,
    vise::Vec3 cam_up,
    vise::Vec3 laser_target,
    bool has_laser_target,
    float dt)
{
    for (auto it = g_projectiles.begin(); it != g_projectiles.end(); ) {
        auto& p = *it;
        p.life += dt;

        if (p.held_by_e) {
            // Smooth, zero-jitter rigid camera lock when holding a grenade (no laggy spring bounce!)
            float hold_d = (g_current_weapon == G6HL2_WEP_PHYSCANNON) ? 2.1f : 1.05f;
            vise::Vec3 target = vec_add(cam_pos, vec_scale(cam_fwd, hold_d));
            if (g_current_weapon != G6HL2_WEP_PHYSCANNON) {
                target = vec_add(target, vec_scale(cam_right, 0.14f));
                target = vec_sub(target, vec_scale(cam_up, 0.12f));
            }
            p.pos = target;
            p.vel = {};
            if (p.life >= p.max_life) {
                detonate_car_killer_explosion(inv, world, fire, player_ped, p.pos, {},
                    vise::game::ExplosionTag::Grenade, 5.8f, 1.55f, 0.72f, 0.55f, false, 620.0f);
                it = g_projectiles.erase(it);
                continue;
            }
            if (p.life >= p.next_tick) {
                float fuse = std::clamp(p.life / std::max(p.max_life, 0.1f), 0.0f, 1.0f);
                p.next_tick = p.life + (fuse > 0.70f ? 0.14f : 0.34f);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_GREN_TICK, 0);
            }
            if (std::fmod(p.life, 0.28f) < 0.12f) {
                draw_world_point_light(inv, p.pos, 255, 30, 20, 3.5f, 3.5f);
            }
            auto sp = hud.screen_position_from_world(p.pos);
            p.cam_dist = hold_d;
            p.on_screen = sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f;
            if (p.on_screen) { p.screen_x = p.tail_x = sp->x; p.screen_y = p.tail_y = sp->y; }
            ++it;
            continue;
        }

        if (p.kind == ProjKind::SmgGrenade || p.kind == ProjKind::BugbaitPod) {
            p.vel.z -= 15.24f * dt;
        } else if (p.kind == ProjKind::FragGrenade) {
            if (!p.on_ground) {
                p.vel.z -= 15.24f * dt;
            } else {
                float damp = std::exp(-4.5f * dt);
                p.vel.x *= damp;
                p.vel.y *= damp;
                p.vel.z = 0.0f;
            }
        } else if (p.kind == ProjKind::CrossbowBolt) {
            p.vel.z -= 3.5f * dt;
        } else if (p.kind == ProjKind::RpgRocket) {
            if (g_rpg_laser_on && has_laser_target) {
                vise::Vec3 to_target = vec_sub(laser_target, p.pos);
                if (vec_len(to_target) > 0.6f) {
                    vise::Vec3 desired = vec_scale(vec_norm(to_target), 32.0f);
                    float steer = std::clamp(dt * 7.5f, 0.0f, 1.0f);
                    p.vel = vec_scale(vec_norm(vec_add(vec_scale(p.vel, 1.0f - steer), vec_scale(desired, steer))), 32.0f);
                }
            }
            // Authentic 3D volumetric GTA VI exhaust smoke trail behind RPG rocket (zero damage, silent, volumetric!)
            if (p.life > 0.06f) {
                p.smoke_cd -= dt;
                if (p.smoke_cd <= 0.0f) {
                    p.smoke_cd = 0.055f;
                    vise::Vec3 noz = vec_sub(p.pos, vec_scale(vec_norm(p.vel), 0.70f));
                    fire.add_owned_explosion(player_ped, noz, vise::game::ExplosionTag::DirSteam, 0.0f, false, false, 0.0f);
                    if ((++p.bounces % 3) == 0) {
                        fire.add_owned_explosion(player_ped, noz, vise::game::ExplosionTag::SmokeGrenade, 0.0f, false, false, 0.0f);
                    }
                }
            }
        }

        vise::Vec3 ray_from = (p.life <= dt * 1.5f && (p.kind == ProjKind::SmgGrenade || p.kind == ProjKind::RpgRocket)) ? cam_pos : p.pos;
        vise::Vec3 next_pos = vec_add(p.pos, vec_scale(p.vel, dt));
        auto hit = raycast_with_material(inv, ray_from, next_pos, -1, player_ped, 4);
        bool remove = (p.life >= p.max_life);

        if (hit.has_value() && hit->hit) {
            switch (p.kind) {
            case ProjKind::SmgGrenade:
                detonate_car_killer_explosion(inv, world, fire, player_ped, hit->coords, hit->entity,
                    vise::game::ExplosionTag::Grenade, 5.5f, 1.35f, 0.65f, 0.45f, false, 540.0f);
                remove = true;
                break;
            case ProjKind::RpgRocket:
                detonate_car_killer_explosion(inv, world, fire, player_ped, hit->coords, hit->entity,
                    vise::game::ExplosionTag::Rocket, 6.5f, 2.0f, 1.0f, 0.85f, true, 660.0f);
                remove = true;
                break;
            case ProjKind::CrossbowBolt:
                if (hit->entity.valid()) {
                    vise::Vec3 bdir = vec_norm(p.vel);
                    const bool hit_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
                    damage_and_knock_entity(inv, player_ped, hit->entity, p.pos, hit->coords, bdir, 140, 22.0f, true);
                    if (hit_ped && !vise::game::handles_equal(hit->entity, player_ped)) {
                        // Authentic HL2 Crossbow rebar knockback + wall/ground pinning!
                        vise::game::Entity pe(inv, hit->entity);
                        if (pe.exists()) {
                            pe.set_health(0, player_ped, true, false);
                            if (!vise::game::Ragdoll(inv).is_ragdoll(hit->entity)) {
                                force_ped_ragdoll_for_gravgun(inv, hit->entity, player_ped, 10000, 18000);
                            }
                            vise::Vec3 launch = vec_scale(bdir, 26.0f);
                            if (bdir.z > -0.25f) launch.z += 1.6f; // Don't lift upward when shooting down into ground!
                            pe.set_velocity(launch);
                            vise::Vec3 kick_pt = vec_sub(hit->coords, vec_scale(bdir, 0.55f));
                            fire.add_owned_explosion(player_ped, kick_pt, vise::game::ExplosionTag::DirAir, 0.45f, false, true, 0.08f);
                            if (g_pinned_peds.size() >= 8) {
                                vise::game::Entity old_pe(inv, g_pinned_peds.front().ped);
                                if (old_pe.exists()) { old_pe.freeze_entity_position(false); old_pe.set_has_gravity(true); }
                                g_pinned_peds.erase(g_pinned_peds.begin());
                            }
                            g_pinned_peds.push_back({hit->entity, bdir, hit->coords, 0.0f, 18.0f, false});
                        }
                    }
                } else {
                    auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, {}, hit->material_hash);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(surf));
                }
                remove = true;
                break;
            case ProjKind::Ar2EnergyBall: {
                if (hit->entity.valid() && !vise::game::handles_equal(hit->entity, player_ped)) {
                    const bool hit_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
                    if (hit_ped) {
                        // Authentic HL2 AR2 Combine Ball disintegration! Float, spark, fade out & vanish!
                        vise::game::Entity pe(inv, hit->entity);
                        if (pe.exists()) {
                            pe.set_health(0, player_ped, true, false);
                            if (!vise::game::Ragdoll(inv).is_ragdoll(hit->entity)) {
                                force_ped_ragdoll_for_gravgun(inv, hit->entity, player_ped, 2000, 3000);
                            }
                            pe.set_has_gravity(false);
                            pe.set_velocity({0.0f, 0.0f, 1.35f});
                            bool already = false;
                            for (const auto& d : g_dissolving) {
                                if (vise::game::handles_equal(d.ped, hit->entity)) { already = true; break; }
                            }
                            if (!already && g_dissolving.size() < 8) {
                                g_dissolving.push_back({hit->entity, pe.coords(), 0.0f, 0.85f});
                            }
                            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_AR2_DISSOLVE, 0);
                            g_hitmarker_t = 0.16f;
                        }
                    } else {
                        damage_and_knock_entity(inv, player_ped, hit->entity, p.pos, hit->coords, vec_norm(p.vel), 160, 18.0f, true);
                    }
                }
                if (p.bounces > 0) {
                    p.bounces--;
                    vise::Vec3 n = vec_norm(hit->normal);
                    p.vel = vec_sub(p.vel, vec_scale(n, 2.0f * vec_dot(p.vel, n)));
                    next_pos = vec_add(hit->coords, vec_scale(n, 0.25f));
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_AR2_BOUNCE, 0);
                } else {
                    fire.add_owned_explosion(player_ped, hit->coords, vise::game::ExplosionTag::Flashbang, 0.70f, true, false, 0.30f);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_AR2_EXPLODE, 0);
                    remove = true;
                }
                break;
            }
            case ProjKind::FragGrenade: {
                float pre_spd = vec_len(p.vel);
                vise::Vec3 n = vec_norm(hit->normal);
                float dn = vec_dot(p.vel, n);
                p.vel = vec_scale(vec_sub(p.vel, vec_scale(n, 2.0f * dn)), 0.42f);
                next_pos = vec_add(hit->coords, vec_scale(n, 0.11f));
                if (pre_spd > 2.2f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_GREN_BOUNCE, 0);
                }
                if (n.z > 0.65f && std::fabs(p.vel.z) < 2.2f) {
                    p.vel.z = 0.0f;
                    p.on_ground = true;
                }
                break;
            }
            case ProjKind::BugbaitPod:
                if (hit->entity.valid()) {
                    damage_and_knock_entity(inv, player_ped, hit->entity, p.pos, hit->coords, vec_norm(p.vel), 10, 4.5f, true);
                }
                fire.add_owned_explosion(player_ped, hit->coords, vise::game::ExplosionTag::SmokeGrenade, 0.15f, true, false, 0.08f);
                remove = true;
                break;
            }
        }

        if (remove && (p.kind == ProjKind::FragGrenade || p.kind == ProjKind::Ar2EnergyBall || p.kind == ProjKind::RpgRocket)) {
            if (p.kind == ProjKind::FragGrenade) {
                detonate_car_killer_explosion(inv, world, fire, player_ped, p.pos, {},
                    vise::game::ExplosionTag::Grenade, 5.8f, 1.55f, 0.72f, 0.55f, false, 620.0f);
            } else if (p.kind == ProjKind::Ar2EnergyBall) {
                fire.add_owned_explosion(player_ped, p.pos, vise::game::ExplosionTag::Flashbang, 0.75f, true, false, 0.30f);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_AR2_EXPLODE, 0);
            } else if (p.kind == ProjKind::RpgRocket && p.life >= p.max_life) {
                float d_exp = vec_len(vec_sub(p.pos, cam_pos));
                int dvol = std::clamp(static_cast<int>(std::round(100.0f / (1.0f + d_exp * 0.045f))), 10, 100);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_RPG_EXPLODE, dvol);
                g_last_rpg_vol = -1;
            }
        }

        p.pos = next_pos;
        if (remove) {
            it = g_projectiles.erase(it);
        } else {
            if (p.kind == ProjKind::FragGrenade || p.kind == ProjKind::RpgRocket) {
                // Record 8-point curved 3D history for Frag red ribbon & smooth volumetric RPG smoke exhaust!
                p.trail_cd -= dt;
                const float cadence = (p.kind == ProjKind::RpgRocket) ? 0.026f : 0.032f;
                if (p.trail_len == 0 || p.trail_cd <= 0.0f) {
                    p.trail_cd = cadence;
                    if (p.trail_len < 8) {
                        p.trail[p.trail_len++] = p.pos;
                    } else {
                        for (int ti = 0; ti < 7; ++ti) p.trail[ti] = p.trail[ti + 1];
                        p.trail[7] = p.pos;
                    }
                }
            }
            if (p.kind == ProjKind::FragGrenade && p.life >= p.next_tick) {
                float fuse = std::clamp(p.life / std::max(p.max_life, 0.1f), 0.0f, 1.0f);
                p.next_tick = p.life + (fuse > 0.70f ? 0.14f : 0.34f);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_GREN_TICK, 0);
            }
            // Real 3D Dynamic World Light travelling WITH every projectile in GTA VI!
            if (p.kind == ProjKind::Ar2EnergyBall) {
                // Authentic HL2 AR2 Combine Energy Ball: blinding warm white-gold glow!
                draw_world_point_light(inv, p.pos, 255, 240, 185, 14.0f, 16.0f);
            } else if (p.kind == ProjKind::RpgRocket) {
                draw_world_point_light(inv, p.pos, 255, 130, 25, 11.0f, 13.0f);
                // Hard distance cap so lost RPG rockets NEVER fly forever or loop sound infinitely!
                if (vec_len(vec_sub(p.pos, cam_pos)) > 135.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_RPG_EXPLODE, 10);
                    it = g_projectiles.erase(it);
                    continue;
                }
            } else if (p.kind == ProjKind::SmgGrenade) {
                draw_world_point_light(inv, p.pos, 255, 165, 45, 5.0f, 4.0f);
            } else if (p.kind == ProjKind::FragGrenade) {
                if (std::fmod(p.life, 0.28f) < 0.12f) {
                    draw_world_point_light(inv, p.pos, 255, 30, 20, 3.5f, 3.5f);
                }
            } else if (p.kind == ProjKind::CrossbowBolt) {
                draw_world_point_light(inv, p.pos, 255, 135, 20, 5.0f, 6.0f);
            } else if (p.kind == ProjKind::BugbaitPod) {
                draw_world_point_light(inv, p.pos, 60, 240, 80, 4.0f, 3.0f);
            }

            // Perspective distance, front-of-camera, underwater-hide & real world wall-occlusion check!
            float dist = vec_len(vec_sub(p.pos, cam_pos));
            p.cam_dist = std::max(dist, 0.5f);
            const bool in_front = (vec_dot(vec_sub(p.pos, cam_pos), cam_fwd) > 0.22f);
            bool underwater_hidden = false;
            if (p.kind == ProjKind::FragGrenade) {
                if (auto wz = vise::game::Water::get_water_height_no_waves(inv, p.pos); wz.has_value()) {
                    if (p.pos.z < *wz - 0.08f && cam_pos.z > *wz - 0.05f) {
                        underwater_hidden = true;
                        p.trail_len = 0; // Hide submerged grenade & trail when player is above water!
                    }
                }
            }
            auto sp = (in_front && !underwater_hidden) ? hud.screen_position_from_world(p.pos) : std::nullopt;
            bool visible_3d = sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f;
            if (visible_3d && dist > 1.2f) {
                auto occ = world.raycast(cam_pos, p.pos, -1, player_ped, 4);
                if (occ.has_value() && occ->hit && vec_len(vec_sub(occ->coords, cam_pos)) < dist - 0.6f) {
                    visible_3d = false;
                }
            }
            if (visible_3d) {
                p.on_screen = true;
                p.screen_x = sp->x;
                p.screen_y = sp->y;
                // Project longer glowing red trail tail for Frag Grenade (2.0m), tight bolt (0.80m) for Crossbow
                float tail_len = (p.kind == ProjKind::FragGrenade) ? 2.0f
                    : ((p.kind == ProjKind::RpgRocket) ? 1.35f
                    : ((p.kind == ProjKind::CrossbowBolt) ? 0.80f : 0.45f));
                vise::Vec3 tail_w = vec_sub(p.pos, vec_scale(vec_norm(p.vel), tail_len));
                const bool tail_in_front = (vec_dot(vec_sub(tail_w, cam_pos), cam_fwd) > 0.20f);
                auto tp = tail_in_front ? hud.screen_position_from_world(tail_w) : std::nullopt;
                if (tp.has_value() && tp->x >= -0.05f && tp->x <= 1.05f && tp->y >= -0.05f && tp->y <= 1.05f) {
                    p.tail_x = tp->x;
                    p.tail_y = tp->y;
                } else {
                    p.tail_x = sp->x;
                    p.tail_y = sp->y;
                }
            } else {
                p.on_screen = false;
            }
            ++it;
        }
    }
}

// =========================================================================
// Authentic Half-Life 2 Developer Console (~) + WndProc Input Isolation
// =========================================================================
static void con_log_locked(const std::string& line) {
    g_con_lines.push_back(line);
    if (g_con_lines.size() > 64) {
        g_con_lines.erase(g_con_lines.begin(), g_con_lines.begin() + static_cast<ptrdiff_t>(g_con_lines.size() - 64));
    }
}

static void con_log(const std::string& line) {
    std::lock_guard<std::mutex> lk(g_con_mutex);
    con_log_locked(line);
}

static char map_russian_char_to_qwerty(wchar_t ch) {
    // Allow typing sv_cheats 1 / impulse 101 even if Windows keyboard layout is Russian!
    switch (ch) {
    case 0x0439: case 0x0419: return 'q'; case 0x0446: case 0x0426: return 'w';
    case 0x0443: case 0x0423: return 'e'; case 0x043A: case 0x041A: return 'r';
    case 0x0435: case 0x0415: return 't'; case 0x043D: case 0x041D: return 'y';
    case 0x0433: case 0x0413: return 'u'; case 0x0448: case 0x0428: return 'i';
    case 0x0449: case 0x0429: return 'o'; case 0x0437: case 0x0417: return 'p';
    case 0x0444: case 0x0424: return 'a'; case 0x044B: case 0x042B: return 's';
    case 0x0432: case 0x0412: return 'd'; case 0x0430: case 0x0410: return 'f';
    case 0x043F: case 0x041F: return 'g'; case 0x0440: case 0x0420: return 'h';
    case 0x043E: case 0x041E: return 'j'; case 0x043B: case 0x041B: return 'k';
    case 0x0434: case 0x0414: return 'l'; case 0x044F: case 0x042F: return 'z';
    case 0x0447: case 0x0427: return 'x'; case 0x0441: case 0x0421: return 'c';
    case 0x043C: case 0x041C: return 'v'; case 0x0438: case 0x0418: return 'b';
    case 0x0442: case 0x0422: return 'n'; case 0x044C: case 0x042C: return 'm';
    case 0x044E: case 0x042E: return '.'; case 0x0431: case 0x0411: return ',';
    default: return 0;
    }
}

static LRESULT CALLBACK ConsoleWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        if (wp == VK_OEM_3) {
            if (!((lp >> 30) & 1)) {
                bool now_open = !g_console_open.load(std::memory_order_relaxed);
                g_console_open.store(now_open, std::memory_order_release);
                std::lock_guard<std::mutex> lk(g_con_mutex);
                if (!now_open) g_con_close_grace_t = 0.40f;
                if (now_open && g_con_lines.empty()) {
                    con_log_locked("Half-Life 2 Source Engine Console (v2.8.1)");
                    con_log_locked("Commands: sv_cheats, sv_infinity_ammo, impulse 101, bind, host_timescale, sv_gravity, sv_noclipspeed, noclip, god, buddha, clear, help");
                }
            }
            return 0;
        }
        if (g_console_open.load(std::memory_order_acquire)) {
            if (wp == VK_ESCAPE) {
                g_console_open.store(false, std::memory_order_release);
                std::lock_guard<std::mutex> lk(g_con_mutex);
                g_con_close_grace_t = 0.45f;
                return 0;
            }
            std::lock_guard<std::mutex> lk(g_con_mutex);
            g_con_cursor = std::clamp(g_con_cursor, 0, static_cast<int>(g_con_input.size()));
            if (wp == VK_LEFT) {
                if (g_con_cursor > 0) g_con_cursor--;
            } else if (wp == VK_RIGHT) {
                if (g_con_cursor < static_cast<int>(g_con_input.size())) g_con_cursor++;
            } else if (wp == VK_HOME) {
                g_con_cursor = 0;
            } else if (wp == VK_END) {
                g_con_cursor = static_cast<int>(g_con_input.size());
            } else if (wp == VK_BACK) {
                if (g_con_cursor > 0 && !g_con_input.empty()) {
                    g_con_input.erase(static_cast<size_t>(g_con_cursor - 1), 1);
                    g_con_cursor--;
                }
            } else if (wp == VK_DELETE) {
                if (g_con_cursor < static_cast<int>(g_con_input.size())) {
                    g_con_input.erase(static_cast<size_t>(g_con_cursor), 1);
                }
            } else if (wp == VK_RETURN) {
                if (!g_con_input.empty()) {
                    con_log_locked("] " + g_con_input);
                    g_con_pending_cmds.push_back(g_con_input);
                    if (g_con_history.empty() || g_con_history.back() != g_con_input) {
                        g_con_history.push_back(g_con_input);
                        if (g_con_history.size() > 32) g_con_history.erase(g_con_history.begin());
                    }
                    g_con_hist_idx = -1;
                    g_con_input.clear();
                    g_con_cursor = 0;
                }
            } else if (wp == VK_UP) {
                if (!g_con_history.empty()) {
                    if (g_con_hist_idx < 0) g_con_hist_idx = static_cast<int>(g_con_history.size()) - 1;
                    else if (g_con_hist_idx > 0) g_con_hist_idx--;
                    g_con_input = g_con_history[static_cast<size_t>(g_con_hist_idx)];
                    g_con_cursor = static_cast<int>(g_con_input.size());
                }
            } else if (wp == VK_DOWN) {
                if (g_con_hist_idx >= 0) {
                    if (g_con_hist_idx + 1 < static_cast<int>(g_con_history.size())) {
                        g_con_hist_idx++;
                        g_con_input = g_con_history[static_cast<size_t>(g_con_hist_idx)];
                        g_con_cursor = static_cast<int>(g_con_input.size());
                    } else {
                        g_con_hist_idx = -1;
                        g_con_input.clear();
                        g_con_cursor = 0;
                    }
                }
            } else if (wp == VK_TAB) {
                static constexpr const char* kDict[] = {
                    "sv_cheats 1", "sv_infinity_ammo 1", "impulse 101", "bind ", "unbind ", "unbindall",
                    "host_timescale ", "sv_gravity ", "sv_noclipspeed ", "sv_maxvelocity ",
                    "noclip", "god", "buddha", "kill", "clear", "help"
                };
                for (const char* cand : kDict) {
                    std::string s(cand);
                    if (!g_con_input.empty() && s.rfind(g_con_input, 0) == 0) {
                        g_con_input = s;
                        g_con_cursor = static_cast<int>(g_con_input.size());
                        break;
                    }
                }
            }
            return 0; // Swallow EVERY key so GTA VI never walks, opens phone, map, or pauses!
        }
    } else if (msg == WM_KEYUP || msg == WM_SYSKEYUP) {
        if (wp == VK_OEM_3 || g_console_open.load(std::memory_order_acquire)) {
            return 0;
        }
    } else if (msg == WM_CHAR) {
        if (wp == '`' || wp == '~' || wp == 0x0451 || wp == 0x0401) {
            return 0;
        }
        if (g_console_open.load(std::memory_order_acquire)) {
            char c = 0;
            if (wp >= 32 && wp < 127) c = static_cast<char>(wp);
            else c = map_russian_char_to_qwerty(static_cast<wchar_t>(wp));
            if (c != 0) {
                std::lock_guard<std::mutex> lk(g_con_mutex);
                if (g_con_input.size() < 95) {
                    g_con_cursor = std::clamp(g_con_cursor, 0, static_cast<int>(g_con_input.size()));
                    g_con_input.insert(static_cast<size_t>(g_con_cursor), 1, c);
                    g_con_cursor++;
                }
            }
            return 0;
        }
    } else if (g_console_open.load(std::memory_order_acquire) &&
               (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
                msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_MOUSEWHEEL)) {
        return 0;
    }

    return g_orig_wndproc ? CallWindowProcW(g_orig_wndproc, hwnd, msg, wp, lp)
                          : DefWindowProcW(hwnd, msg, wp, lp);
}

static void install_console_wndproc(HWND hwnd) {
    if (!hwnd || g_hooked_hwnd == hwnd) return;
    if (g_hooked_hwnd && g_orig_wndproc) {
        SetWindowLongPtrW(g_hooked_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
    }
    g_orig_wndproc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ConsoleWndProc)));
    g_hooked_hwnd = hwnd;
}

static void uninstall_console_wndproc() {
    g_console_open.store(false, std::memory_order_release);
    if (g_hooked_hwnd && g_orig_wndproc) {
        SetWindowLongPtrW(g_hooked_hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_orig_wndproc));
    }
    g_hooked_hwnd = nullptr;
    g_orig_wndproc = nullptr;
}

static std::string strip_outer_quotes(std::string s) {
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.size() >= 2 && ((s.front() == '"' && s.back() == '"') || (s.front() == '\'' && s.back() == '\''))) {
        s = s.substr(1, s.size() - 2);
    }
    return s;
}

static bool parse_bind_key(const std::string& raw, int* out_vk, std::string* out_name) {
    std::string k = strip_outer_quotes(raw);
    for (char& ch : k) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
    if (k.empty()) return false;
    if (k.size() == 1) {
        char c = k[0];
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) {
            *out_vk = static_cast<int>(c); *out_name = k; return true;
        }
        if (c == '-')  { *out_vk = VK_OEM_MINUS;  *out_name = "-";  return true; }
        if (c == '=')  { *out_vk = VK_OEM_PLUS;   *out_name = "=";  return true; }
        if (c == '[')  { *out_vk = VK_OEM_4;      *out_name = "[";  return true; }
        if (c == ']')  { *out_vk = VK_OEM_6;      *out_name = "]";  return true; }
        if (c == ';')  { *out_vk = VK_OEM_1;      *out_name = ";";  return true; }
        if (c == '\'') { *out_vk = VK_OEM_7;      *out_name = "'";  return true; }
        if (c == ',')  { *out_vk = VK_OEM_COMMA;  *out_name = ",";  return true; }
        if (c == '.')  { *out_vk = VK_OEM_PERIOD; *out_name = ".";  return true; }
        if (c == '/')  { *out_vk = VK_OEM_2;      *out_name = "/";  return true; }
        if (c == '\\') { *out_vk = VK_OEM_5;      *out_name = "\\"; return true; }
    }
    if (k.size() >= 2 && k[0] == 'F') {
        int fn = std::atoi(k.c_str() + 1);
        if (fn >= 1 && fn <= 12) { *out_vk = VK_F1 + (fn - 1); *out_name = "F" + std::to_string(fn); return true; }
    }
    if (k.rfind("KP_", 0) == 0 && k.size() == 4 && k[3] >= '0' && k[3] <= '9') {
        *out_vk = VK_NUMPAD0 + (k[3] - '0'); *out_name = k; return true;
    }
    struct NamedVk { const char* name; int vk; };
    static constexpr NamedVk kNamed[] = {
        {"SPACE", VK_SPACE}, {"TAB", VK_TAB}, {"SHIFT", VK_SHIFT}, {"LSHIFT", VK_LSHIFT},
        {"RSHIFT", VK_RSHIFT}, {"CTRL", VK_CONTROL}, {"LCTRL", VK_LCONTROL}, {"ALT", VK_MENU},
        {"INS", VK_INSERT}, {"INSERT", VK_INSERT}, {"DEL", VK_DELETE}, {"DELETE", VK_DELETE},
        {"HOME", VK_HOME}, {"END", VK_END}, {"PGUP", VK_PRIOR}, {"PGDN", VK_NEXT},
        {"UP", VK_UP}, {"DOWN", VK_DOWN}, {"LEFT", VK_LEFT}, {"RIGHT", VK_RIGHT},
        {"MINUS", VK_OEM_MINUS}, {"EQUALS", VK_OEM_PLUS}, {"CAPSLOCK", VK_CAPITAL},
        {"MOUSE3", VK_MBUTTON}, {"MOUSE4", VK_XBUTTON1}, {"MOUSE5", VK_XBUTTON2}
    };
    for (const auto& nv : kNamed) {
        if (k == nv.name) { *out_vk = nv.vk; *out_name = nv.name; return true; }
    }
    return false;
}

static void execute_console_command(
    const std::string& raw,
    vise::game::NativeInvoker inv,
    vise::game::World& world,
    vise::game::Ped& ped)
{
    std::string s = raw;
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.erase(s.begin());
    while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.pop_back();
    if (s.empty()) return;

    std::string cmd, arg_orig;
    auto sp = s.find(' ');
    if (sp == std::string::npos) {
        cmd = s;
    } else {
        cmd = s.substr(0, sp);
        arg_orig = s.substr(sp + 1);
        while (!arg_orig.empty() && std::isspace(static_cast<unsigned char>(arg_orig.front()))) arg_orig.erase(arg_orig.begin());
    }
    for (char& ch : cmd) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    std::string arg = arg_orig;
    for (char& ch : arg) ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));

    char buf[160];
    if (cmd == "clear") {
        std::lock_guard<std::mutex> lk(g_con_mutex);
        g_con_lines.clear();
    } else if (cmd == "help") {
        con_log("  sv_cheats <0|1>       - Enable/disable cheat commands (def. 0)");
        con_log("  sv_infinity_ammo <0|1>- Infinite reserve ammo with normal reloads (def. 0)");
        con_log("  impulse 101           - Full health, all HL2 weapons & ammo (sv_cheats 1)");
        con_log("  bind <key> <command>  - Bind key to command (quotes optional, e.g. bind I impulse 101)");
        con_log("  unbind <key> / unbindall");
        con_log("  host_timescale <val>  - Slow-mo 0.05..1.0 / fast HL2 1.0..3.0 (def. 1.00)");
        con_log("  sv_gravity <val>      - HL2 gravity 0..10000 (def. 600)");
        con_log("  sv_noclipspeed <val>  - Noclip speed 0.5..100 (def. 5.0)");
        con_log("  sv_maxvelocity <val>  - Max speed cap in UPS (def. 4000)");
        con_log("  noclip / god / buddha / kill / clear");
    } else if (cmd == "bind") {
        if (arg_orig.empty()) {
            if (g_key_binds.empty()) {
                con_log("No keys bound. Example: bind I impulse 101");
            } else {
                for (const auto& b : g_key_binds) {
                    std::snprintf(buf, sizeof(buf), "  \"%s\" = \"%s\"", b.key_name.c_str(), b.command.c_str());
                    con_log(buf);
                }
            }
            return;
        }
        // Parse first token (supports "I" or I) and remaining command string (supports "impulse 101" or impulse 101)
        std::string key_tok, cmd_tok;
        if (arg_orig.front() == '"' || arg_orig.front() == '\'') {
            char q = arg_orig.front();
            size_t endq = arg_orig.find(q, 1);
            if (endq == std::string::npos) {
                key_tok = arg_orig.substr(1);
            } else {
                key_tok = arg_orig.substr(1, endq - 1);
                cmd_tok = arg_orig.substr(endq + 1);
            }
        } else {
            size_t ksp = arg_orig.find(' ');
            if (ksp == std::string::npos) {
                key_tok = arg_orig;
            } else {
                key_tok = arg_orig.substr(0, ksp);
                cmd_tok = arg_orig.substr(ksp + 1);
            }
        }
        cmd_tok = strip_outer_quotes(cmd_tok);
        int vk = 0;
        std::string kname;
        if (!parse_bind_key(key_tok, &vk, &kname)) {
            con_log("bind: invalid key \"" + key_tok + "\"");
            return;
        }
        if (cmd_tok.empty()) {
            for (const auto& b : g_key_binds) {
                if (b.vk == vk) {
                    std::snprintf(buf, sizeof(buf), "\"%s\" = \"%s\"", b.key_name.c_str(), b.command.c_str());
                    con_log(buf);
                    return;
                }
            }
            std::snprintf(buf, sizeof(buf), "\"%s\" is not bound", kname.c_str());
            con_log(buf);
            return;
        }
        for (auto& b : g_key_binds) {
            if (b.vk == vk) {
                b.command = cmd_tok;
                b.key_name = kname;
                std::snprintf(buf, sizeof(buf), "Bound \"%s\" = \"%s\"", kname.c_str(), cmd_tok.c_str());
                con_log(buf);
                return;
            }
        }
        g_key_binds.push_back({vk, kname, cmd_tok, false});
        std::snprintf(buf, sizeof(buf), "Bound \"%s\" = \"%s\"", kname.c_str(), cmd_tok.c_str());
        con_log(buf);
    } else if (cmd == "unbind") {
        int vk = 0;
        std::string kname;
        if (!parse_bind_key(arg_orig, &vk, &kname)) {
            con_log("unbind: specify a key, e.g. unbind I");
            return;
        }
        size_t before = g_key_binds.size();
        g_key_binds.erase(
            std::remove_if(g_key_binds.begin(), g_key_binds.end(),
                           [vk](const KeyBind& b) { return b.vk == vk; }),
            g_key_binds.end());
        con_log((g_key_binds.size() < before) ? ("Unbound \"" + kname + "\"") : ("\"" + kname + "\" was not bound"));
    } else if (cmd == "unbindall") {
        g_key_binds.clear();
        con_log("All key binds cleared.");
    } else if (cmd == "sv_cheats") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_cheats\" = \"%d\" ( def. \"0\" )", g_sv_cheats ? 1 : 0);
            con_log(buf);
        } else {
            g_sv_cheats = (std::atoi(arg.c_str()) != 0);
            std::snprintf(buf, sizeof(buf), "\"sv_cheats\" = \"%d\" ( def. \"0\" )", g_sv_cheats ? 1 : 0);
            con_log(buf);
        }
    } else if (cmd == "sv_infinity_ammo" || cmd == "sv_infinite_ammo") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_infinity_ammo\" = \"%d\" ( def. \"0\" )", g_sv_infinity_ammo ? 1 : 0);
            con_log(buf);
        } else {
            g_sv_infinity_ammo = (std::atoi(arg.c_str()) != 0);
            if (g_sv_infinity_ammo) {
                g_reserve_ammo[G6HL2_WEP_PISTOL]   = std::max(g_reserve_ammo[G6HL2_WEP_PISTOL], 150);
                g_reserve_ammo[G6HL2_WEP_357]      = std::max(g_reserve_ammo[G6HL2_WEP_357], 12);
                g_reserve_ammo[G6HL2_WEP_SMG1]     = std::max(g_reserve_ammo[G6HL2_WEP_SMG1], 225);
                g_reserve_ammo[G6HL2_WEP_AR2]      = std::max(g_reserve_ammo[G6HL2_WEP_AR2], 60);
                g_reserve_ammo[G6HL2_WEP_SHOTGUN]  = std::max(g_reserve_ammo[G6HL2_WEP_SHOTGUN], 30);
                g_reserve_ammo[G6HL2_WEP_CROSSBOW] = std::max(g_reserve_ammo[G6HL2_WEP_CROSSBOW], 10);
                g_clip_ammo[G6HL2_WEP_FRAG]        = std::max(g_clip_ammo[G6HL2_WEP_FRAG], 5);
                g_clip_ammo[G6HL2_WEP_RPG]         = std::max(g_clip_ammo[G6HL2_WEP_RPG], 3);
                g_alt_ammo[G6HL2_WEP_SMG1]         = std::max(g_alt_ammo[G6HL2_WEP_SMG1], 3);
                g_alt_ammo[G6HL2_WEP_AR2]          = std::max(g_alt_ammo[G6HL2_WEP_AR2], 3);
                g_empty_autoswitch_t = 0.0f;
                int keep_hp = (g_last_synced_hp > 0) ? g_last_synced_hp : 100;
                push_bridge_cmd(G6HL2_CMD_REFILL_WEP_AMMO, -1, keep_hp);
            }
            std::snprintf(buf, sizeof(buf), "\"sv_infinity_ammo\" = \"%d\" ( def. \"0\" )", g_sv_infinity_ammo ? 1 : 0);
            con_log(buf);
        }
    } else if (cmd == "impulse") {
        int code = arg.empty() ? 0 : std::atoi(arg.c_str());
        if (code == 101) {
            if (!g_sv_cheats) {
                con_log("Can't use cheat impulse 101, unless sv_cheats is set to 1.");
            } else if (ped.valid() && ped.exists()) {
                int max_hp = std::max(100, ped.max_health());
                ped.set_health(max_hp, {}, false, false);
                g_last_synced_hp = 100;
                for (int wi = 0; wi < G6HL2_WEP_COUNT; ++wi) g_clip_ammo[wi] = g_clip_max[wi];
                g_reserve_ammo[G6HL2_WEP_PISTOL]   = 150;
                g_reserve_ammo[G6HL2_WEP_357]      = 12;
                g_reserve_ammo[G6HL2_WEP_SMG1]     = 225;
                g_reserve_ammo[G6HL2_WEP_AR2]      = 60;
                g_reserve_ammo[G6HL2_WEP_SHOTGUN]  = 30;
                g_reserve_ammo[G6HL2_WEP_CROSSBOW] = 10;
                g_alt_ammo[G6HL2_WEP_SMG1]         = 3;
                g_alt_ammo[G6HL2_WEP_AR2]          = 3;
                g_reload_timer       = 0.0f;
                g_reload_wep         = -1;
                g_empty_autoswitch_t = 0.0f;
                push_bridge_cmd(G6HL2_CMD_IMPULSE_101, g_current_weapon, 0);
                con_log("impulse 101: health and all weapons refilled.");
            }
        } else {
            con_log("Unknown impulse code. Try: impulse 101");
        }
    } else if (cmd == "host_timescale") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"host_timescale\" = \"%.2f\" ( def. \"1.00\" )", g_host_timescale);
            con_log(buf);
        } else if (!g_sv_cheats) {
            con_log("Can't change host_timescale, unless sv_cheats is set to 1.");
        } else {
            float ts = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.05f, 3.0f);
            g_host_timescale = ts;
            if (std::fabs(ts - 1.0f) < 0.01f) {
                world.reset_time_scale();
                g_host_timescale = 1.0f;
            } else {
                world.set_time_scale(std::clamp(ts, 0.05f, 1.0f), false);
            }
            std::snprintf(buf, sizeof(buf), "\"host_timescale\" = \"%.2f\" ( def. \"1.00\" )", g_host_timescale);
            con_log(buf);
        }
    } else if (cmd == "sv_gravity") {
        const float def_g = (g_move.params.mode == g6hl2::MoveMode::HL1Won) ? 800.0f : 600.0f;
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_gravity\" = \"%.0f\" ( def. \"%.0f\" )", g_move.params.gravity, def_g);
            con_log(buf);
        } else {
            float gv = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.0f, 10000.0f);
            g_custom_gravity = gv;
            g_move.params.gravity = gv;
            std::snprintf(buf, sizeof(buf), "\"sv_gravity\" = \"%.0f\" ( def. \"%.0f\" )", gv, def_g);
            con_log(buf);
        }
    } else if (cmd == "sv_noclipspeed") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_noclipspeed\" = \"%.1f\" ( def. \"5.0\" )", g_sv_noclipspeed);
            con_log(buf);
        } else {
            float ns = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.5f, 100.0f);
            g_sv_noclipspeed = ns;
            std::snprintf(buf, sizeof(buf), "\"sv_noclipspeed\" = \"%.1f\" ( def. \"5.0\" )", g_sv_noclipspeed);
            con_log(buf);
        }
    } else if (cmd == "sv_maxvelocity") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_maxvelocity\" = \"%.0f\" ( def. \"4000\" )", g_move.params.max_velocity);
            con_log(buf);
        } else {
            float mv = std::clamp(static_cast<float>(std::atof(arg.c_str())), 500.0f, 10000.0f);
            g_move.params.max_velocity = mv;
            std::snprintf(buf, sizeof(buf), "\"sv_maxvelocity\" = \"%.0f\" ( def. \"4000\" )", mv);
            con_log(buf);
        }
    } else if (cmd == "noclip") {
        if (!g_sv_cheats) {
            con_log("Can't use cheat noclip, unless sv_cheats is set to 1.");
        } else if (ped.valid() && ped.exists()) {
            g_noclip = !g_noclip;
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_NOCLIP, 0);
            if (g_noclip) {
                ped.set_entity_collision(false, true);
                ped.set_has_gravity(false);
                g_have_ground_ent = false;
                g_ground_ent = {};
                con_log("noclip ON");
            } else {
                ped.set_entity_collision(true, true);
                auto p = ped.coords();
                g6hl2::Vec3f exit_vel_m = {
                    g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.z * g6hl2::kHuToMeters
                };
                g_move.reset({p.x, p.y, p.z}, exit_vel_m, false);
                con_log("noclip OFF");
            }
        }
    } else if (cmd == "god") {
        if (!g_sv_cheats) con_log("Can't use cheat god, unless sv_cheats is set to 1.");
        else { g_console_god = !g_console_god; con_log(g_console_god ? "godmode ON" : "godmode OFF"); }
    } else if (cmd == "buddha") {
        if (!g_sv_cheats) con_log("Can't use cheat buddha, unless sv_cheats is set to 1.");
        else { g_console_buddha = !g_console_buddha; con_log(g_console_buddha ? "buddha ON" : "buddha OFF"); }
    } else if (cmd == "kill") {
        if (ped.valid() && ped.exists()) {
            g_console_god = false;
            g_console_buddha = false;
            ped.set_invincible(false);
            ped.set_health(0, {}, false, false);
            con_log("Player suicided.");
        }
    } else {
        con_log("Unknown command \"" + cmd + "\"");
    }
}

void VISE_CALL on_tick(void*, double dt_seconds) {
    open_shared_memory();

    // True high-resolution QPC delta time for silky-smooth HL2 physics
    if (g_qpf.QuadPart == 0) QueryPerformanceFrequency(&g_qpf);
    LARGE_INTEGER now_qpc{};
    QueryPerformanceCounter(&now_qpc);
    float dt = static_cast<float>(dt_seconds);
    if (g_have_qpc && g_qpf.QuadPart > 0) {
        dt = static_cast<float>(static_cast<double>(now_qpc.QuadPart - g_last_qpc.QuadPart) /
                                static_cast<double>(g_qpf.QuadPart));
    }
    g_last_qpc = now_qpc;
    g_have_qpc = true;
    dt = std::clamp(dt, 0.001f, 0.05f);
    g_hud_time += dt;

    vise::game::NativeInvoker inv(g_host);
    vise::game::Player player = vise::game::Player::local(inv);
    vise::game::Ped ped = player.ped();
    vise::game::Camera cam(inv);
    vise::game::World world(inv);
    vise::game::Fire fire(inv);
    vise::game::Hud hud(inv);
    vise::game::Clock clock(inv);
    vise::game::AnimScene anim(inv);

    HWND game_hwnd = get_own_game_hwnd();
    if (game_hwnd) install_console_wndproc(game_hwnd);
    const bool fg = (game_hwnd != nullptr && GetForegroundWindow() == game_hwnd);
    if (!fg && g_console_open.load(std::memory_order_relaxed)) {
        g_console_open.store(false, std::memory_order_release);
    }
    const bool con_open = g_console_open.load(std::memory_order_acquire);

    // Execute any queued ~ console commands (supports ';' chained commands!) on the VISE game tick thread!
    auto run_console_chain = [&](const std::string& line) {
        size_t pos = 0;
        while (pos < line.size()) {
            size_t sep = line.find(';', pos);
            std::string part = (sep == std::string::npos) ? line.substr(pos) : line.substr(pos, sep - pos);
            execute_console_command(part, inv, world, ped);
            if (sep == std::string::npos) break;
            pos = sep + 1;
        }
    };
    {
        std::vector<std::string> todo;
        {
            std::lock_guard<std::mutex> lk(g_con_mutex);
            todo.swap(g_con_pending_cmds);
        }
        for (const auto& c : todo) {
            run_console_chain(c);
        }
    }
    // Execute user-defined console key binds (e.g. `bind I impulse 101`) while playing!
    if (fg && !con_open && g_hl2_active) {
        for (auto& b : g_key_binds) {
            bool down = key_down(b.vk);
            if (down && !b.prev_down) {
                run_console_chain(b.command);
            }
            b.prev_down = down;
        }
    } else {
        for (auto& b : g_key_binds) b.prev_down = false;
    }

    // Lock / unlock GTA VI player control cleanly when ~ console opens or closes!
    // Keep a 0.45s grace window after Esc/~ closes console so Esc NEVER pops GTA VI's Main Menu & V NEVER opens Map!
    {
        std::lock_guard<std::mutex> lk(g_con_mutex);
        if (g_con_close_grace_t > 0.0f) g_con_close_grace_t = std::max(0.0f, g_con_close_grace_t - dt);
    }
    const bool con_guard = con_open || (g_con_close_grace_t > 0.0f);
    if (con_open != g_console_prev_open) {
        g_console_prev_open = con_open;
        (void)inv.invoke_void(vise::natives::PLAYER::SET_PLAYER_CONTROL, int32_t{0}, int32_t{con_open ? 0 : 1}, int32_t{0});
    }
    if (con_guard) {
        if (con_open) {
            (void)inv.invoke_void(vise::natives::PLAYER::SET_PLAYER_CONTROL, int32_t{0}, int32_t{0}, int32_t{0});
        }
        static constexpr uint32_t kConBlock[] = {
            0x4CF871D0u, 0x0F39B3D4u, 0x972F8D1Eu, 0xE8342FF2u, 0x580C4473u,
            0xF1301666u, 0xAC4BD4F1u, 0xD9D0E1C0u, 0x8FFC75D6u, 0xCEFD9220u,
            0x07CE1E61u, 0xF84FA74Fu, 0xB2F377E8u, 0xE30CD707u, 0xDE794E3Eu,
            0xDB096B85u, 0x06052D11u, 0x7DCA9C75u, 0xB73BCA77u, 0xF19BE385u,
            0x9469BE68u, 0xCEE12B50u, 0xD0842EDFu, 0xF78D7337u, 0x7F8D09B8u,
            0x9959A6F0u, 0xF8982F00u, 0xF6BB7378u, 0x424BD2D2u, 0xFEFAB9B4u,
            0x63A0D258u, 0x65D24C98u, 0x22E0F7E7u, 0x9785CE13u, 0x889A626Fu,
            0x4D8FB4C1u, 0xFDA83190u, 0x8FD015D8u, 0xD27782E3u, 0x7065027Du, 0xB4E465B4u,
            // Frontend Pause / Map / Cancel / View buttons (prevents Esc opening Main Menu & V opening Map!)
            vise::game::joaat32("INPUT_FRONTEND_PAUSE"),
            vise::game::joaat32("INPUT_FRONTEND_PAUSE_ALTERNATE"),
            vise::game::joaat32("INPUT_FRONTEND_CANCEL"),
            vise::game::joaat32("INPUT_FRONTEND_SELECT"),
            vise::game::joaat32("INPUT_GAME_MENU_PAUSE"),
            vise::game::joaat32("INPUT_GAME_MENU_MAP"),
            vise::game::joaat32("INPUT_OPEN_MAP"),
            vise::game::joaat32("INPUT_MAP"),
            vise::game::joaat32("INPUT_FRONTEND_MAP"),
            vise::game::joaat32("INPUT_SELECT_CAMERA"),
            vise::game::joaat32("INPUT_NEXT_CAMERA"),
            0x308588E6u, 0x22A3B800u, 0x156F7119u
        };
        for (uint32_t h : kConBlock) {
            (void)inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, int32_t{0}, h, false);
        }
        // Immediately dismiss GTA VI Pause Menu or Map UIApp if VODKA's SDL/XInput V or Esc leaked through!
        if (clock.is_paused() || key_down('V') || key_down(VK_ESCAPE)) {
            (void)inv.call<bool>(vise::natives::UIAPPS::_CLOSE_ALL_UIAPPS);
        }
    }

    // Re-apply host_timescale EVERY tick while slow-motion is active (GTA VI resets SET_TIME_SCALE otherwise!)
    if (g_host_timescale < 0.99f) {
        world.set_time_scale(std::clamp(g_host_timescale, 0.05f, 1.0f), false);
    }

    // Hotkey toggles (disabled while typing in ~ console!)
    bool f3 = fg && !con_open && key_down(VK_F3);
    if (f3 && !g_prev_f3) {
        g_hl2_active = !g_hl2_active;
        if (!g_hl2_active) {
            release_gravgun_entity(inv, ped.handle(), false, {});
            disable_crossbow_zoom(cam);
            restore_player_ped(inv, ped);
            show_banner("HALF-LIFE 2 MODE: OFF", 1.8f);
        } else {
            g_move.state.initialized = false;
            show_banner("HALF-LIFE 2 MODE: ON", 1.8f);
        }
    }
    g_prev_f3 = f3;

    bool f2 = fg && !con_open && key_down(VK_F2);
    if (f2 && !g_prev_f2 && g_hl2_active) {
        int next_mode = (static_cast<int>(g_move.params.mode) + 1) % static_cast<int>(g6hl2::MoveMode::Count);
        g_move.params.set_mode(static_cast<g6hl2::MoveMode>(next_mode));
        if (g_custom_gravity >= 0.0f) g_move.params.gravity = g_custom_gravity;
        g_prev_shift = false;
        const char* mode_msg =
            (g_move.params.mode == g6hl2::MoveMode::HL2OrangeBox)
                ? "MOVEMENT [1/3]: HL2 ORANGE BOX"
            : (g_move.params.mode == g6hl2::MoveMode::HL2Classic)
                ? "MOVEMENT [2/3]: HL2 CLASSIC BHOP"
                : "MOVEMENT [3/3]: HL1 WON BHOP";
        show_banner(mode_msg, 2.0f);
    }
    g_prev_f2 = f2;

    // N key: Authentic Half-Life 2 NOCLIP toggle (preserves full 3D momentum on exit!)
    bool nkey = fg && !con_open && key_down('N');
    if (nkey && !g_prev_n && g_hl2_active && ped.valid() && ped.exists()) {
        g_noclip = !g_noclip;
        push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_NOCLIP, 0);
        if (g_noclip) {
            ped.set_entity_collision(false, true);
            ped.set_has_gravity(false);
            g_have_ground_ent = false;
            g_ground_ent = {};
            show_banner("NOCLIP ON", 1.6f);
        } else {
            ped.set_entity_collision(true, true);
            g6hl2::Vec3f exit_vel_m = {
                g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
                g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
                g_move.state.velocity_hu.z * g6hl2::kHuToMeters
            };
            auto p = ped.coords();
            g_move.reset({p.x, p.y, p.z}, exit_vel_m, false);
            g_have_ground_ent = false;
            g_ground_ent = {};
            show_banner("NOCLIP OFF", 1.2f);
        }
    }
    g_prev_n = nkey;

    // G key: Toggle Blue Super Gravity Gun (higher lifting capacity & throw strength!)
    bool gkey = fg && !con_open && key_down('G');
    if (gkey && !g_prev_g && g_hl2_active) {
        g_super_gravgun = !g_super_gravgun;
        if (g_held_entity.valid()) release_gravgun_entity(inv, ped.handle(), false, {});
        g_current_weapon = G6HL2_WEP_PHYSCANNON;
        g_pending_weapon = G6HL2_WEP_PHYSCANNON;
        g_menu_open = false;
        push_bridge_cmd(G6HL2_CMD_SET_SUPER_GRAVGUN, g_super_gravgun ? 1 : 0, 0);
        show_banner(g_super_gravgun ? "SUPER GRAVITY GUN: ON" : "SUPER GRAVITY GUN: OFF", 1.8f);
    }
    g_prev_g = gkey;

    // F key: ONLY yield to GTA VI vehicle-entry when a vehicle is ACTUALLY within 4.5m (zero camera/stop glitch on open road!)
    bool fkey = fg && !con_open && key_down('F');
    if (fkey && !g_prev_fkey && g_hl2_active && !g_noclip && ped.valid() && ped.exists()) {
        vise::Vec3 cp = cam.coords();
        vise::Vec3 cr = cam.cam_rot_rad();
        vise::Vec3 cf = vise::game::rot_rad_to_forward(cr);
        vise::Vec3 cright = vec_norm({cf.y, -cf.x, 0.0f});
        vise::Vec3 cup = {0.0f, 0.0f, 1.0f};
        auto vhit = cast_cone_entity_ray(inv, world, cp, cf, cright, cup, 4.5f, ped.handle());
        bool near_veh = (vhit.has_value() && inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, vhit->entity));
        if (!near_veh) {
            // Also check immediately beside/around player feet for parked cars
            vise::Vec3 pp = ped.coords();
            static constexpr float kDirs[4][2] = {{1,0},{-1,0},{0,1},{0,-1}};
            for (auto& d : kDirs) {
                auto h = world.raycast(pp, {pp.x + d[0] * 3.5f, pp.y + d[1] * 3.5f, pp.z}, -1, ped.handle(), 4);
                if (h.has_value() && h->hit && h->entity.valid() &&
                    inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, h->entity)) {
                    near_veh = true;
                    break;
                }
            }
        }
        if (near_veh) {
            g_door_interact_t = 0.70f;
        }
    }
    g_prev_fkey = fkey;
    if (g_door_interact_t > 0.0f) g_door_interact_t = std::max(0.0f, g_door_interact_t - dt);

    if (g_banner_t > 0.0f)           g_banner_t           = std::max(0.0f, g_banner_t - dt);
    if (g_abh_flash_t > 0.0f)        g_abh_flash_t        = std::max(0.0f, g_abh_flash_t - dt);
    if (g_afh_flash_t > 0.0f)        g_afh_flash_t        = std::max(0.0f, g_afh_flash_t - dt);
    if (g_ramp_flash_t > 0.0f)       g_ramp_flash_t       = std::max(0.0f, g_ramp_flash_t - dt);
    if (g_water_skim_t > 0.0f)       g_water_skim_t       = std::max(0.0f, g_water_skim_t - dt);
    if (g_water_sfx_cd > 0.0f)       g_water_sfx_cd       = std::max(0.0f, g_water_sfx_cd - dt);
    if (g_hitmarker_t > 0.0f)        g_hitmarker_t        = std::max(0.0f, g_hitmarker_t - dt);
    if (g_sprint_sfx_cd > 0.0f)      g_sprint_sfx_cd      = std::max(0.0f, g_sprint_sfx_cd - dt);
    if (g_pain_sfx_cd > 0.0f)        g_pain_sfx_cd        = std::max(0.0f, g_pain_sfx_cd - dt);
    if (g_step_sfx_cd > 0.0f)        g_step_sfx_cd        = std::max(0.0f, g_step_sfx_cd - dt);
    if (g_impact_sfx_cd > 0.0f)      g_impact_sfx_cd      = std::max(0.0f, g_impact_sfx_cd - dt);
    if (g_gunshot_alert_cd > 0.0f)   g_gunshot_alert_cd   = std::max(0.0f, g_gunshot_alert_cd - dt);
    if (g_hp_damage_flash > 0.0f)    g_hp_damage_flash    = std::max(0.0f, g_hp_damage_flash - dt * 1.8f);
    if (g_suppress_postfx_t > 0.0f)  g_suppress_postfx_t  = std::max(0.0f, g_suppress_postfx_t - dt);
    if (g_ammo_flash > 0.0f)         g_ammo_flash         = std::max(0.0f, g_ammo_flash - dt * 3.0f);
    if (g_ragdoll_recheck_cd > 0.0f) g_ragdoll_recheck_cd = std::max(0.0f, g_ragdoll_recheck_cd - dt);
    if (g_menu_open) {
        g_menu_timeout -= dt;
        if (g_menu_timeout <= 0.0f) {
            g_menu_open = false;
            push_bridge_cmd(G6HL2_CMD_HL2_CANCEL_MENU, 0, 0);
        }
    }
    if (g_pri_cd > 0.0f)         g_pri_cd         = std::max(0.0f, g_pri_cd - dt);
    if (g_sec_cd > 0.0f)         g_sec_cd         = std::max(0.0f, g_sec_cd - dt);
    if (g_empty_sfx_cd > 0.0f)   g_empty_sfx_cd   = std::max(0.0f, g_empty_sfx_cd - dt);
    if (g_ped_kill_streak_t > 0.0f) {
        g_ped_kill_streak_t = std::max(0.0f, g_ped_kill_streak_t - dt);
        if (g_ped_kill_streak_t <= 0.0f) g_ped_kill_streak = 0;
    }
    if (g_reload_timer > 0.0f) {
        g_reload_timer = std::max(0.0f, g_reload_timer - dt);
        if (g_reload_timer <= 0.0f && g_reload_wep == g_current_weapon && g_reload_wep >= 0 && g_reload_wep < G6HL2_WEP_COUNT) {
            if (g_sv_infinity_ammo) {
                // Infinite reserve ammo: magazine refills completely while reserve stays untouched!
                g_clip_ammo[g_reload_wep] = g_clip_max[g_reload_wep];
                g_ammo_flash = 1.0f;
                push_bridge_cmd(G6HL2_CMD_REFILL_WEP_AMMO, g_reload_wep, 0);
            } else {
                int need = g_clip_max[g_reload_wep] - g_clip_ammo[g_reload_wep];
                int take = std::min(need, g_reserve_ammo[g_reload_wep]);
                if (take > 0) {
                    g_clip_ammo[g_reload_wep]    += take;
                    g_reserve_ammo[g_reload_wep] -= take;
                    g_ammo_flash = 1.0f;
                }
            }
            g_reload_wep = -1;
        }
    }
    if (g_empty_autoswitch_t > 0.0f) {
        g_empty_autoswitch_t = std::max(0.0f, g_empty_autoswitch_t - dt);
        if (g_empty_autoswitch_t <= 0.0f && g_clip_max[g_current_weapon] > 0 &&
            g_clip_ammo[g_current_weapon] <= 0 && g_reserve_ammo[g_current_weapon] <= 0) {
            // Sync-switch BOTH plugin & hl2.exe cleanly to Gravity Gun so HL2 NEVER desyncs to .357 Revolver!
            g_pending_weapon = G6HL2_WEP_PHYSCANNON;
            confirm_pending_weapon(inv, ped.handle(), cam, 1);
        }
    }
    g_recoil_kick     = std::max(0.0f, g_recoil_kick - dt * 6.0f);
    g_grav_punt_flash = std::max(0.0f, g_grav_punt_flash - dt * 3.6f);
    g_muzzle_str      = std::max(0.0f, g_muzzle_str - dt * 9.0f);

    int32_t menu_open = 0;
    (void)g_host.get()->is_menu_open(g_host.get()->ctx, &menu_open);

    const bool ped_valid  = ped.valid() && ped.exists();
    const bool is_paused  = clock.is_paused() || menu_open != 0 || anim.is_cutscene_playing();
    const bool in_vehicle   = ped_valid && inv.call<bool>(vise::natives::PED::IS_PED_IN_ANY_VEHICLE, ped.handle(), false);
    const bool entering_veh = ped_valid && inv.call<bool>(vise::natives::PED::IS_PED_GETTING_INTO_A_VEHICLE, ped.handle());
    const bool door_busy    = entering_veh || (g_door_interact_t > 0.0f);
    const bool swimming     = ped_valid && inv.call<bool>(vise::natives::PED::IS_PED_SWIMMING, ped.handle());
    const bool climbing   = ped_valid && inv.call<bool>(vise::natives::PED::IS_PED_CLIMBING, ped.handle());
    const bool dead       = ped_valid && ped.is_entity_dead();

    const bool can_control = g_hl2_active && fg && ped_valid && !is_paused && !in_vehicle && !dead;

    uint32_t host_flags = 0;
    if (g_hl2_active) host_flags |= G6HL2_HOST_FLAG_ACTIVE;
    if (is_paused)    host_flags |= G6HL2_HOST_FLAG_PAUSED;
    if (in_vehicle)   host_flags |= G6HL2_HOST_FLAG_IN_VEHICLE;

    float yaw_delta = 0.0f, pitch_delta = 0.0f;
    float laser_sx = 0.5f, laser_sy = 0.5f;
    bool  has_laser = false;
    vise::Vec3 laser_world{};

    if (can_control) {
        host_flags |= G6HL2_HOST_FLAG_SHOW_VIEWMODEL | G6HL2_HOST_FLAG_FIRST_PERSON;

        // 1. Suppress ALL vanilla GTA VI foot locomotion & combat controls!
        //    (Zero Jason Shift+A/D turning, zero GTA walk animation fighting Bhop/ABH,
        //     zero vanilla punches/aiming! Enter-vehicle & mouse-look remain 100% intact!)
        static constexpr uint32_t kBlockedControls[] = {
            0x4D8FB4C1u, // INPUT_MOVE_LR
            0xFDA83190u, // INPUT_MOVE_UD
            0x8FD015D8u, // INPUT_MOVE_UP_ONLY
            0xD27782E3u, // INPUT_MOVE_DOWN_ONLY
            0x7065027Du, // INPUT_MOVE_LEFT_ONLY
            0xB4E465B4u, // INPUT_MOVE_RIGHT_ONLY
            0x8FFC75D6u, // INPUT_SPRINT
            0xDB096B85u, // INPUT_DUCK
            0xD9D0E1C0u, // INPUT_JUMP
            0xDE794E3Eu, // INPUT_COVER
            0x06052D11u, // INPUT_DIVE
            0x07CE1E61u, // INPUT_ATTACK
            0xF84FA74Fu, // INPUT_AIM
            0xB2F377E8u, // INPUT_MELEE_ATTACK
            0xE30CD707u, // INPUT_RELOAD
            0x9469BE68u, // INPUT_DRAW_WEAPON
            0xAC4BD4F1u, // INPUT_WHEEL_MENU
            0xF8982F00u, // INPUT_LOCK_ON
            0xD0842EDFu, // next weapon
            0xF78D7337u  // prev weapon
        };
        if (!door_busy) {
            for (uint32_t h : kBlockedControls) {
                (void)inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, int32_t{0}, h, false);
            }
        } else {
            // While opening a door / entering vehicle on F, still block GTA weapon wheel/draw so GTA gun HUD never pops up!
            static constexpr uint32_t kCombatOnly[] = {
                0x07CE1E61u, 0xF84FA74Fu, 0xB2F377E8u, 0xE30CD707u,
                0x9469BE68u, 0xAC4BD4F1u, 0xF8982F00u, 0xD0842EDFu, 0xF78D7337u
            };
            for (uint32_t h : kCombatOnly) {
                (void)inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, int32_t{0}, h, false);
            }
        }

        // Enforce GTA VI HUD & minimap hide EVERY tick in HL2 mode so radar never pops back up!
        set_gta_hud_visible(inv, false, true);

        // 2. Hide Jason/Lucia AND their weapon + safe Alt-Tab / self-boost blast shield!
        if (g_was_unfocused) {
            g_was_unfocused = false;
            g_alttab_grace_t = 0.85f;
            ped.set_velocity({0.0f, 0.0f, 0.0f});
            g_move.state.initialized = false;
        }
        if (g_alttab_grace_t > 0.0f) g_alttab_grace_t = std::max(0.0f, g_alttab_grace_t - dt);
        if (g_blast_shield_t > 0.0f) g_blast_shield_t = std::max(0.0f, g_blast_shield_t - dt);
        if (g_fall_shield_t > 0.0f)  g_fall_shield_t  = std::max(0.0f, g_fall_shield_t - dt);
        if (g_console_god) {
            int mhp = std::max(100, ped.max_health());
            if (ped.health() < mhp) ped.set_health(mhp, {}, false, false);
        } else if (g_console_buddha && ped.health() <= 1) {
            ped.set_health(1, {}, false, false);
        }
        const bool shield_on = (g_alttab_grace_t > 0.0f || g_blast_shield_t > 0.0f || g_fall_shield_t > 0.0f || g_console_god);
        ped.freeze_entity_position(false);
        player.set_invincible(shield_on);
        ped.set_invincible(shield_on);
        // Bit 0 (0x01) = bulletProof (no HP damage from cop gunfire while cops still see & chase you!);
        // 0xFF = full proofs during godmode / blast shield / fall shield / alt-tab grace!
        (void)inv.invoke_void(vise::natives::ENTITY::SET_ENTITY_PROOFS,
                              ped.handle(), shield_on ? 0xFFu : 0x01u, true);
        // Keep ped.set_visible(true) + alpha=0 so GTA VI police AI vision cones ACTUALLY SEE the player point-blank
        // (ENTITY::SET_ENTITY_VISIBLE(false) makes cops blind to you even at 1m!), while body remains 100% invisible!
        ped.set_visible(true);
        if (!g_law_init_done) {
            g_law_init_done = true;
            vise::game::Law law(inv);
            law.set_all_law_ignore_ped(ped.handle(), false);
            law.set_all_police_ignore_ped(ped.handle(), false);
            law.set_ambient_law_ignore_ped(ped.handle(), false);
            law.set_law_ignore_ped(ped.handle(), false);
            law.set_force_law_ignore_ped(ped.handle(), false);
            law.set_all_peds_ignore_ped_crimes(ped.handle(), false);
            law.suppress_witnesses_for_ped(ped.handle(), false);
            law.suppress_law_detection_for_ped(ped.handle(), false);
            law.suppress_law_reactions_to_ped(ped.handle(), false);
        }
        ped.set_alpha(0, false);
        (void)inv.invoke_void(vise::natives::AUDIO::DISABLE_PED_PAIN_AUDIO, ped.handle(), true);
        (void)inv.invoke_void(vise::natives::WEAPON::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE, ped.handle(), true);
        const uint32_t unarmed = inv.call<uint32_t>(vise::natives::WEAPON::_GET_DEFAULT_UNARMED_WEAPON_HASH);
        if (unarmed != 0u) {
            auto cur_wep = vise::game::Weapon(inv).current_weapon(ped.handle());
            if (!cur_wep.has_value() || *cur_wep != unarmed) {
                vise::game::Weapon(inv).equip(ped.handle(), unarmed, true);
            }
        }
        player.restore_stamina(1.0f);
        ped.set_can_ragdoll(false);
        g_ped_hidden_by_us = true;

        // 3. Clean 1:1 native GTA VI / VODKA camera (full 360 degrees, zero camera fighting, zero broken WASD!)
        vise::Vec3 cam_pos = cam.coords();
        vise::Vec3 cam_rot = cam.cam_rot_rad();
        vise::Vec3 cam_fwd = vise::game::rot_rad_to_forward(cam_rot);
        vise::Vec3 world_up{0.0f, 0.0f, 1.0f};
        vise::Vec3 cam_right = vec_norm({cam_fwd.y * world_up.z - cam_fwd.z * world_up.y,
                                         cam_fwd.z * world_up.x - cam_fwd.x * world_up.z,
                                         0.0f});
        vise::Vec3 cam_up = vec_norm({cam_right.y * cam_fwd.z - cam_right.z * cam_fwd.y,
                                      cam_right.z * cam_fwd.x - cam_right.x * cam_fwd.z,
                                      cam_right.x * cam_fwd.y - cam_right.y * cam_fwd.x});
        (void)inv.invoke_void(vise::natives::CAMERA::STOP_GAMEPLAY_CAM_SHAKING, true);
        cam.set_shake_amplitude(0.0f);

        if (g_have_prev_cam) {
            yaw_delta = cam_rot.z - g_prev_yaw;
            while (yaw_delta > 3.14159265f)  yaw_delta -= 6.2831853f;
            while (yaw_delta < -3.14159265f) yaw_delta += 6.2831853f;
            pitch_delta = cam_rot.x - g_prev_pitch;
        }
        g_prev_yaw = cam_rot.z;
        g_prev_pitch = cam_rot.x;
        g_have_prev_cam = true;

        if (g_crossbow_zoomed && g_zoom_cam != 0) {
            cam.set_coord(g_zoom_cam, cam_pos, true);
            cam.set_rot(g_zoom_cam, cam_rot, 2, true);
        }

        // 4. Real Half-Life 2 Weapon Selector (1-6 buckets + Mouse Wheel; LMB confirms & closes IMMEDIATELY!)
        if (!g_sent_initial_weapon) {
            g_sent_initial_weapon = true;
            push_bridge_cmd(G6HL2_CMD_SELECT_WEAPON, g_current_weapon, 0);
        }
        // Sync GTA VI player health into real original HL2 HEALTH HUD (re-syncs on bridge connect & every change!)
        bool bridge_ready_now = (g_shm != nullptr) && ((g_shm->bridge_flags & G6HL2_BRIDGE_FLAG_HL2_READY) != 0);
        if (bridge_ready_now && !g_bridge_was_ready) {
            g_last_synced_hp = -1;
        }
        g_bridge_was_ready = bridge_ready_now;

        int cur_hp = ped.health();
        int max_hp = std::max(100, ped.max_health());
        int gta_hp = std::clamp(static_cast<int>(std::round(static_cast<float>(cur_hp) * 100.0f / static_cast<float>(max_hp))), 1, 100);
        if (gta_hp != g_last_synced_hp) {
            if (g_last_synced_hp > 0 && gta_hp < g_last_synced_hp) {
                g_suppress_postfx_t = 0.75f;
                vise::game::Graphics(inv).animpostfx_stop_all();
                if (g_pain_sfx_cd <= 0.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_PAIN, 0);
                    g_pain_sfx_cd = 0.55f;
                }
            }
            g_last_synced_hp = gta_hp;
            push_bridge_cmd(G6HL2_CMD_SYNC_HEALTH, gta_hp, 0);
        }
        // Continuously suppress ALL GTA VI vanilla red damage / car-explosion / low-HP PostFX screens in HL2 mode!
        vise::game::Graphics(inv).animpostfx_stop_all();

        // Sample GTA VI World Lighting (Clock time-of-day + Interior/Roof shade) every 20 ticks for low CPU overhead
        if ((g_light_probe_tick++ % 20) == 0) {
            int hr  = inv.call<int32_t>(vise::natives::CLOCK::GET_CLOCK_HOURS);
            int min = inv.call<int32_t>(vise::natives::CLOCK::GET_CLOCK_MINUTES);
            float h = static_cast<float>(hr) + static_cast<float>(min) / 60.0f;
            float tr = 1.0f, tg = 1.0f, tb = 1.0f;
            if (h >= 9.0f && h <= 16.5f) {
                tr = 1.04f; tg = 1.02f; tb = 0.98f; // Bright Miami daylight
            } else if ((h >= 5.5f && h < 9.0f) || (h > 16.5f && h <= 20.0f)) {
                tr = 1.10f; tg = 0.84f; tb = 0.66f; // Warm Vice City golden-hour sunset/sunrise
            } else {
                tr = 0.52f; tg = 0.60f; tb = 0.78f; // Cool neon night
            }
            // Check indoor / under roof shade!
            int32_t interior_id = vise::game::Interior(inv).from_entity(ped.handle());
            auto sky_hit = world.raycast(cam_pos, {cam_pos.x, cam_pos.y, cam_pos.z + 22.0f}, -1, ped.handle(), 4);
            if (interior_id != 0 || (sky_hit.has_value() && sky_hit->hit)) {
                tr = tr * 0.62f + 0.16f;
                tg = tg * 0.60f + 0.14f;
                tb = tb * 0.58f + 0.12f;
            }
            g_target_amb_r = tr;
            g_target_amb_g = tg;
            g_target_amb_b = tb;
        }
        float amb_lerp = std::clamp(dt * 4.5f, 0.0f, 1.0f);
        g_amb_r += (g_target_amb_r - g_amb_r) * amb_lerp;
        g_amb_g += (g_target_amb_g - g_amb_g) * amb_lerp;
        g_amb_b += (g_target_amb_b - g_amb_b) * amb_lerp;

        // Real 3D Dynamic World Lights in GTA VI from gunfire AND Gravity Gun barrel!
        vise::Vec3 muzzle_world = vec_add(cam_pos, vec_scale(cam_fwd, 1.15f));
        if (g_muzzle_str > 0.05f) {
            draw_world_point_light(inv, muzzle_world,
                static_cast<int>(g_muzzle_r * 255.0f),
                static_cast<int>(g_muzzle_g * 255.0f),
                static_cast<int>(g_muzzle_b * 255.0f),
                12.0f + g_muzzle_str * 10.0f,
                g_muzzle_str * 14.0f);
        } else if (g_current_weapon == G6HL2_WEP_PHYSCANNON) {
            float glow = g_held_entity.valid() ? 5.2f : 2.0f;
            float rng  = g_held_entity.valid() ? 8.5f : 4.8f;
            if (g_super_gravgun) {
                draw_world_point_light(inv, muzzle_world, 55, 195, 255, rng + 1.5f, glow * 1.2f);
            } else {
                draw_world_point_light(inv, muzzle_world, 255, 148, 30, rng, glow);
            }
        }
        for (int b = 0; b < kBucketCount; ++b) {
            bool kd = !con_open && key_down('1' + b);
            if (kd && !g_prev_bkt[b]) {
                open_hl2_bucket_menu(b);
            }
            g_prev_bkt[b] = kd;
        }
        if (g_shm) {
            int32_t wnow = g_shm->wheel_steps;
            int32_t wdiff = wnow - g_last_wheel;
            g_last_wheel = wnow;
            if (wdiff != 0 && !con_open) {
                scroll_hl2_weapon_menu(wdiff);
            }
        }
        bool pgup = !con_open && key_down(VK_PRIOR), pgdn = !con_open && key_down(VK_NEXT);
        bool lbr  = !con_open && key_down(VK_OEM_4), rbr  = !con_open && key_down(VK_OEM_6);
        if ((pgup && !g_prev_pgup) || (lbr && !g_prev_lbr)) scroll_hl2_weapon_menu(1);
        if ((pgdn && !g_prev_pgdn) || (rbr && !g_prev_rbr)) scroll_hl2_weapon_menu(-1);
        g_prev_pgup = pgup; g_prev_pgdn = pgdn;
        g_prev_lbr  = lbr;  g_prev_rbr  = rbr;

        // Check if player is skimming across water at high speed while holding Space (100% entry-speed preservation!)
        bool water_skimming = false;
        float skim_water_z = 0.0f;
        if (!g_noclip && !climbing && key_down(VK_SPACE) &&
            (g_in_water_skim || g_move.horiz_speed_hu() >= 180.0f)) {
            vise::Vec3 pchk = g_move.state.initialized
                ? vise::Vec3{g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}
                : ped.coords();
            if (auto wz = vise::game::Water::get_water_height(inv, {pchk.x, pchk.y, pchk.z + 1.5f}); wz.has_value()) {
                float feet_z = pchk.z - g_move.state.cur_foot_off;
                if (feet_z <= *wz + 1.35f && feet_z >= *wz - 2.0f) {
                    water_skimming = true;
                    skim_water_z = *wz;
                }
            }
        }
        if (water_skimming) {
            float cur_spd = g_move.horiz_speed_hu();
            if (!g_in_water_skim) {
                g_water_entry_speed_hu = cur_spd;
                g_in_water_skim = true;
            } else if (cur_spd > g_water_entry_speed_hu) {
                g_water_entry_speed_hu = cur_spd;
            }
        } else {
            g_in_water_skim = false;
            g_water_entry_speed_hu = 0.0f;
        }

        // 5. Authentic Half-Life 2 NOCLIP OR Source SDK 2013 Kinematic Movement
        const float sim_dt = std::clamp(dt * g_host_timescale, 0.0005f, 0.06f);
        if (g_noclip) {
            float fm = con_open ? 0.0f : ((key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f));
            float sm = con_open ? 0.0f : ((key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f));
            float um = con_open ? 0.0f : ((key_down(VK_SPACE) ? 1.0f : 0.0f) - (key_down(VK_CONTROL) ? 1.0f : 0.0f));
            float base_spd = g_sv_noclipspeed * 3.2f; // sv_noclipspeed 5.0 -> 16 m/s (classic HL2!)
            float fly_spd = key_down(VK_LSHIFT) ? (base_spd * 2.5f) : (key_down(VK_MENU) ? (base_spd * 0.35f) : base_spd);

            vise::Vec3 wish = vec_add(vec_add(vec_scale(cam_fwd, fm), vec_scale(cam_right, sm)), {0.0f, 0.0f, um});
            if (vec_len(wish) > 1e-4f) wish = vec_scale(vec_norm(wish), fly_spd);

            if (!g_move.state.initialized) {
                auto cp = ped.coords();
                g_move.reset({cp.x, cp.y, cp.z}, {}, false);
            }
            float accel = std::clamp(sim_dt * 10.0f, 0.0f, 1.0f);
            float cur_vx = g_move.state.velocity_hu.x * g6hl2::kHuToMeters;
            float cur_vy = g_move.state.velocity_hu.y * g6hl2::kHuToMeters;
            float cur_vz = g_move.state.velocity_hu.z * g6hl2::kHuToMeters;
            cur_vx += (wish.x - cur_vx) * accel;
            cur_vy += (wish.y - cur_vy) * accel;
            cur_vz += (wish.z - cur_vz) * accel;

            g_move.state.velocity_hu = {cur_vx * g6hl2::kMetersToHu, cur_vy * g6hl2::kMetersToHu, cur_vz * g6hl2::kMetersToHu};
            g_move.state.pos_m.x += cur_vx * sim_dt;
            g_move.state.pos_m.y += cur_vy * sim_dt;
            g_move.state.pos_m.z += cur_vz * sim_dt;

            ped.freeze_entity_position(false);
            ped.set_entity_collision(false, true);
            ped.set_has_gravity(false);
            ped.set_coords({g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}, false, false, false, 0.0f);
            ped.set_velocity({cur_vx, cur_vy, cur_vz});
            ped.set_heading_rad(cam_rot.z);
        } else if ((!swimming || water_skimming) && !climbing && !door_busy) {
            vise::Vec3 cur_pos = ped.coords();
            bool space = !con_open && key_down(VK_SPACE);

            // Moving-platform / Car-Surfing carry BEFORE stepping Source movement:
            // If standing on a moving vehicle or dynamic prop, carry player by its exact frame displacement!
            if (g_move.state.initialized && g_move.state.on_ground && g_have_ground_ent && g_ground_ent.valid()) {
                vise::game::Entity gent(inv, g_ground_ent);
                if (gent.exists()) {
                    vise::Vec3 gpos = gent.coords();
                    vise::Vec3 delta = vec_sub(gpos, g_ground_ent_prev_pos);
                    if (vec_len(delta) < 3.5f) {
                        g_move.state.pos_m.x += delta.x;
                        g_move.state.pos_m.y += delta.y;
                        g_move.state.pos_m.z += delta.z;
                    }
                    g_ground_ent_prev_pos = gpos;
                    g_ground_ent_vel = gent.get_velocity();
                } else {
                    g_have_ground_ent = false;
                    g_ground_ent = {};
                    g_ground_ent_vel = {};
                }
            }

            g6hl2::SourceMoveInput mi{};
            mi.forward_move = con_open ? 0.0f : ((key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f));
            mi.side_move    = con_open ? 0.0f : ((key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f));
            mi.jump_held    = space;
            mi.jump_pressed = space && !g_prev_space;
            mi.sprint_held  = !con_open && (g_move.params.mode != g6hl2::MoveMode::HL1Won) && key_down(VK_LSHIFT);
            mi.duck_held    = !con_open && key_down(VK_CONTROL);
            mi.walk_held    = !con_open && key_down(VK_MENU);
            mi.view_forward = {cam_fwd.x, cam_fwd.y, 0.0f};
            mi.view_right   = {cam_right.x, cam_right.y, 0.0f};
            g_prev_space    = space;

            if (mi.duck_held) host_flags |= G6HL2_HOST_FLAG_CROUCHING;

            GtaCollisionCtx col_ctx{&world, ped.handle()};
            g6hl2::WorldCollision col{gta_move_raycast, gta_move_ground_z, &col_ctx};

            auto new_vel = g_move.step({cur_pos.x, cur_pos.y, cur_pos.z}, mi, sim_dt, col);

            // Authentic HL2 High-Speed Water Skimming (preserves 100% of entry horizontal speed + air-strafe steering!)
            if (water_skimming) {
                float min_z = skim_water_z + g_move.state.cur_foot_off + 0.05f;
                if (g_move.state.pos_m.z <= min_z + 0.14f) {
                    g_move.state.pos_m.z = min_z;
                    // Keep airborne (NEVER on_ground=true!) so ground friction & HL2 jump speed-clamp NEVER cut speed!
                    g_move.state.on_ground = false;
                    if (g_move.state.velocity_hu.z <= 25.0f) {
                        g_move.state.velocity_hu.z = 152.0f; // crisp hydroplane skip across water!
                        g_water_skim_t = 0.55f;
                        if (g_water_sfx_cd <= 0.0f) {
                            g_step_idx = (g_step_idx + 1) & 3;
                            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_FOOTSTEP_1 + g_step_idx,
                                            static_cast<int32_t>(G6HL2_SURF_WATER));
                            g_water_sfx_cd = 0.20f;
                        }
                    }
                }
                // Strictly preserve entry speed (or keep higher speed if player gained more via air-strafing!)
                float post_spd = g_move.horiz_speed_hu();
                if (post_spd > g_water_entry_speed_hu) {
                    g_water_entry_speed_hu = post_spd;
                } else if (post_spd > 1.0f && g_water_entry_speed_hu > 1.0f) {
                    float keep = g_water_entry_speed_hu / post_spd;
                    g_move.state.velocity_hu.x *= keep;
                    g_move.state.velocity_hu.y *= keep;
                }
                new_vel = {
                    g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.z * g6hl2::kHuToMeters
                };
            }

            // Real physics momentum when jumping off (or walking off) a speeding car roof!
            // Cap carry-off velocity on E-held props so standing on a prop gives controlled HL2 Prop-Climb (never orbit!)
            if (g_have_ground_ent && (!g_move.state.on_ground || g_move.state.jumped_this_tick)) {
                vise::Vec3 carry_v = g_ground_ent_vel;
                if (g_e_held_obj.valid() && vise::game::handles_equal(g_ground_ent, g_e_held_obj)) {
                    float cl = vec_len(carry_v);
                    if (cl > 5.2f) carry_v = vec_scale(carry_v, 5.2f / cl);
                    carry_v.z = std::clamp(carry_v.z, 0.0f, 4.5f);
                }
                g_move.state.velocity_hu.x += carry_v.x * g6hl2::kMetersToHu;
                g_move.state.velocity_hu.y += carry_v.y * g6hl2::kMetersToHu;
                g_move.state.velocity_hu.z += std::max(0.0f, carry_v.z * g6hl2::kMetersToHu);
                new_vel = {
                    g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.z * g6hl2::kHuToMeters
                };
                g_have_ground_ent = false;
                g_ground_ent = {};
                g_ground_ent_vel = {};
            }

            auto new_pos = g_move.pos_m();

            // Reuse ground entity hit from move_and_collide's own down-ray (ZERO extra world.raycast per frame!)
            if (g_move.state.on_ground && col_ctx.last_ground_entity.valid() &&
                (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, col_ctx.last_ground_entity) ||
                 inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, col_ctx.last_ground_entity))) {
                vise::game::Entity gent(inv, col_ctx.last_ground_entity);
                if (!g_have_ground_ent || !vise::game::handles_equal(g_ground_ent, col_ctx.last_ground_entity)) {
                    g_ground_ent = col_ctx.last_ground_entity;
                    g_ground_ent_prev_pos = gent.coords();
                    g_ground_ent_vel = gent.get_velocity();
                    g_have_ground_ent = true;
                }
            } else {
                g_have_ground_ent = false;
                g_ground_ent = {};
                g_ground_ent_vel = {};
            }

            // Include moving platform velocity when reporting world velocity to GTA camera/audio
            vise::Vec3 world_vel = {
                new_vel.x + (g_have_ground_ent ? g_ground_ent_vel.x : 0.0f),
                new_vel.y + (g_have_ground_ent ? g_ground_ent_vel.y : 0.0f),
                new_vel.z + (g_have_ground_ent ? g_ground_ent_vel.z : 0.0f)
            };

            if (g_move.state.on_ground) host_flags |= G6HL2_HOST_FLAG_GROUNDED;
            if (g_move.state.abh_triggered) g_abh_flash_t = 0.65f;
            if (g_move.state.afh_triggered) g_afh_flash_t = 0.65f;
            if (g_move.state.ramp_launched) {
                g_ramp_flash_t = 0.85f;
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_JUMP, static_cast<int32_t>(g_cur_surface));
            }

            // Probe actual surface material under player's feet every 20 ticks (or on jump/land!) using 100% verified wrappers
            const bool landed_now = (!g_was_grounded && g_move.state.on_ground);
            if (g_move.state.jumped_this_tick || landed_now || ((g_surf_probe_tick++ % 20) == 0 && g_move.state.on_ground)) {
                g_cur_surface = detect_ground_surface(inv, world, ped.handle(), {new_pos.x, new_pos.y, new_pos.z});
            }

            // Loud, Surface-Aware Real HL2 Movement Audio (concrete, metal, dirt, grass, sand, wood, tile, gravel, water!)
            if (g_move.state.jumped_this_tick) {
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_JUMP, static_cast<int32_t>(g_cur_surface));
            }
            if (landed_now) {
                if (g_prev_air_vz < -380.0f) {
                    // Authentic HL2 fall impact crunch sound WITHOUT fall HP damage!
                    g_fall_shield_t = 0.45f;
                    player.set_invincible(true);
                    ped.set_invincible(true);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_FALL_PAIN, 0);
                } else if (g_prev_air_vz < -90.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_LAND, static_cast<int32_t>(g_cur_surface));
                }
                g_step_dist_hu = 0.0f;
            }
            if (!g_move.state.on_ground && g_move.state.velocity_hu.z < -280.0f) {
                // Pre-arm fall shield while dropping fast so GTA VI never deals fall HP damage on contact!
                g_fall_shield_t = std::max(g_fall_shield_t, 0.35f);
            }
            if (g_move.state.on_ground) {
                float spd_hu = g_move.horiz_speed_hu();
                if (spd_hu > 55.0f) {
                    g_step_dist_hu += spd_hu * dt;
                    float stride = mi.sprint_held ? 88.0f : 72.0f;
                    if (g_step_dist_hu >= stride && g_step_sfx_cd <= 0.0f) {
                        g_step_dist_hu = 0.0f;
                        g_step_sfx_cd  = 0.22f;
                        g_step_idx = (g_step_idx + 1) & 3;
                        push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_FOOTSTEP_1 + g_step_idx, static_cast<int32_t>(g_cur_surface));
                    }
                }
                if (mi.sprint_held && !g_prev_shift && spd_hu > 40.0f && g_sprint_sfx_cd <= 0.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_SUIT_SPRINT, 0);
                    g_sprint_sfx_cd = 0.85f;
                }
            } else {
                g_prev_air_vz = g_move.state.velocity_hu.z;
            }
            g_was_grounded = g_move.state.on_ground;
            g_prev_shift   = mi.sprint_held;

            ped.freeze_entity_position(false);
            ped.set_entity_collision(true, true);
            ped.set_has_gravity(false);
            ped.set_coords({new_pos.x, new_pos.y, new_pos.z}, false, false, false, 0.0f);
            // Zero RAGE ped rigid-body velocity while our SourceMovement drives set_coords -> eliminates Jason's
            // cloth/wind/footstep rustling during Bhop & ABH while keeping 100% authentic HL2 footstep audio!
            ped.set_velocity({0.0f, 0.0f, 0.0f});
            ped.set_heading_rad(cam_rot.z);

            // Proactive two-stage collision prefetch ahead of player at high speeds
            if (g_move.horiz_speed_hu() > 550.0f && ((g_stream_tick++ % 6) == 0)) {
                vise::game::Streaming strm(inv);
                vise::Vec3 vdir = vec_norm({world_vel.x, world_vel.y, 0.0f});
                strm.request_collision_at_coord(vec_add({new_pos.x, new_pos.y, new_pos.z}, vec_scale(vdir, 60.0f)));
                strm.request_collision_at_coord(vec_add({new_pos.x, new_pos.y, new_pos.z}, vec_scale(vdir, 135.0f)));
            }
        } else if (swimming && !climbing && !door_busy) {
            // Authentic Half-Life 2 3D Swimming & Diving: look down + W dives straight underwater!
            g_fall_shield_t = 0.0f;
            g_move.state.initialized = false;
            g_have_ground_ent = false;
            g_ground_ent = {};

            vise::Vec3 cur_pos = ped.coords();
            float fm = con_open ? 0.0f : ((key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f));
            float sm = con_open ? 0.0f : ((key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f));
            float um = con_open ? 0.0f : ((key_down(VK_SPACE) ? 1.0f : 0.0f) - (key_down(VK_CONTROL) ? 1.0f : 0.0f));
            float swim_spd = (!con_open && key_down(VK_LSHIFT)) ? 7.6f : 4.8f;

            vise::Vec3 wish = vec_add(vec_add(vec_scale(cam_fwd, fm), vec_scale(cam_right, sm)), {0.0f, 0.0f, um});
            if (vec_len(wish) > 1e-4f) {
                wish = vec_scale(vec_norm(wish), swim_spd);
            }
            vise::Vec3 next_p = vec_add(cur_pos, vec_scale(wish, sim_dt));
            // Keep player cleanly below water surface unless pressing Space right at surface
            if (auto wz = vise::game::Water::get_water_height_no_waves(inv, next_p); wz.has_value()) {
                float max_z = (um > 0.5f) ? (*wz + 0.10f) : (*wz - 0.12f);
                if (next_p.z > max_z) next_p.z = max_z;
            }
            // Don't clip through seabed or underwater walls
            if (vec_len(wish) > 0.05f) {
                auto wh = world.raycast(cur_pos, vec_add(cur_pos, vec_scale(vec_norm(wish), 0.75f)), -1, ped.handle(), 4);
                if (wh.has_value() && wh->hit) {
                    next_p = cur_pos;
                }
            }
            ped.freeze_entity_position(false);
            ped.set_entity_collision(true, true);
            ped.set_has_gravity(false);
            ped.set_coords(next_p, false, false, false, 0.0f);
            ped.set_velocity(wish);
            ped.set_heading_rad(cam_rot.z);
            g_move.state.velocity_hu = {
                wish.x * g6hl2::kMetersToHu,
                wish.y * g6hl2::kMetersToHu,
                wish.z * g6hl2::kMetersToHu
            };
        } else {
            ped.freeze_entity_position(false);
            ped.set_has_gravity(true);
            g_move.state.initialized = false;
            g_have_ground_ent = false;
            g_ground_ent = {};
        }

        // 6. Smooth Critically-Damped Valve-Style Gravity Gun Hold (zero jitter, zero spinning, zero T-pose!)
        if (g_held_entity.valid()) {
            vise::game::Entity ent(inv, g_held_entity);
            if (!ent.exists()) {
                release_gravgun_entity(inv, ped.handle(), false, {});
            } else {
                host_flags |= G6HL2_HOST_FLAG_GRAVGUN_HOLDING;
                vise::Vec3 raw_target = vec_add(cam_pos, vec_scale(cam_fwd, g_held_dist));
                if (!g_held_have_smooth) {
                    g_held_smooth_target = raw_target;
                    g_held_have_smooth = true;
                } else {
                    // Exponential smoothing of hold point for silky HL2 weight & inertia
                    float t_alpha = 1.0f - std::exp(-16.0f * dt);
                    g_held_smooth_target = vec_add(g_held_smooth_target,
                                                   vec_scale(vec_sub(raw_target, g_held_smooth_target), t_alpha));
                }
                vise::Vec3 cur = ent.coords();
                vise::Vec3 diff = vec_sub(g_held_smooth_target, cur);
                float dist = vec_len(diff);
                if (dist > 32.0f) {
                    release_gravgun_entity(inv, ped.handle(), false, {});
                } else {
                    ent.set_has_gravity(false);
                    vise::Vec3 cur_vel = ent.get_velocity();
                    if (g_held_is_ped) {
                        // Critically-damped PD pull on Euphoria ragdoll (NO set_coords -> zero T-pose!)
                        vise::game::Ragdoll rag(inv);
                        if (g_ragdoll_recheck_cd <= 0.0f && !rag.is_ragdoll(g_held_entity)) {
                            force_ped_ragdoll_for_gravgun(inv, g_held_entity, ped.handle(), 7000, 14000);
                            g_ragdoll_recheck_cd = 0.70f;
                        }
                        vise::Vec3 desired = vec_scale(diff, 11.5f);
                        desired.z += 0.30f;
                        vise::Vec3 damped = vec_add(vec_scale(cur_vel, 0.38f), vec_scale(desired, 0.62f));
                        float vl = vec_len(damped);
                        if (vl > 26.0f) damped = vec_scale(damped, 26.0f / vl);
                        ent.set_velocity(damped);
                    } else {
                        // Preserve exact original pitch & roll (upside-down cars stay upside-down!) + smooth yaw!
                        float target_yaw = cam_rot.z + g_held_rel_yaw;
                        float dyaw = target_yaw - g_held_cur_yaw;
                        while (dyaw >  3.14159265f) dyaw -= 6.2831853f;
                        while (dyaw < -3.14159265f) dyaw += 6.2831853f;
                        g_held_cur_yaw += dyaw * std::clamp(dt * (g_held_weight_cls >= 2 ? 4.0f : 10.0f), 0.0f, 1.0f);
                        ent.set_rotation_rad({g_held_orig_pitch, g_held_orig_roll, g_held_cur_yaw}, 2, true);

                        // Weight-scaled critically-damped PD velocity (heavy planes/trucks pull sluggishly, light props snap!)
                        vise::Vec3 desired = vec_scale(diff, g_held_kp);
                        vise::Vec3 damped = vec_add(vec_scale(cur_vel, 0.42f), vec_scale(desired, 0.58f));
                        float pl = vec_len(damped);
                        if (pl > g_held_max_pull) damped = vec_scale(damped, g_held_max_pull / pl);
                        ent.set_velocity(damped);
                    }

                    auto sp = hud.screen_position_from_world(cur);
                    if (sp.has_value()) {
                        g_grav_tx = std::clamp(sp->x, 0.05f, 0.95f);
                        g_grav_ty = std::clamp(sp->y, 0.05f, 0.95f);
                    } else {
                        g_grav_tx = 0.5f;
                        g_grav_ty = 0.5f;
                    }
                }
            }
        }

        // 6b. HL2 +use (E key) Light Object Carrying + Authentic Jump-Driven HL2 Prop-Climb!
        if (g_e_held_obj.valid()) {
            vise::game::Entity oe(inv, g_e_held_obj);
            if (!oe.exists() || vise::game::handles_equal(g_e_held_obj, g_held_entity)) {
                g_e_held_obj = {};
            } else {
                vise::Vec3 cur = oe.coords();
                const bool standing_on_it = g_have_ground_ent && vise::game::handles_equal(g_ground_ent, g_e_held_obj);
                if (standing_on_it) {
                    // Authentic HL2 Prop-Climb: zero passive floating! Hold steady under feet until player JUMPS (Space)!
                    oe.set_has_gravity(false);
                    if (g_move.state.jumped_this_tick) {
                        // Crisp HL2 jump-kick off the prop beneath your feet; pull prop up right below feet for chained jumps!
                        g_move.state.velocity_hu.z = std::max(g_move.state.velocity_hu.z, 295.0f);
                        oe.set_velocity({cam_fwd.x * 1.2f, cam_fwd.y * 1.2f, 5.2f});
                    } else {
                        oe.set_velocity({0.0f, 0.0f, 0.0f});
                    }
                } else {
                    vise::Vec3 tgt = vec_add(cam_pos, vec_scale(cam_fwd, 1.65f));
                    tgt.z -= 0.12f;
                    vise::Vec3 diff = vec_sub(tgt, cur);
                    if (vec_len(diff) > 5.0f) {
                        oe.set_has_gravity(true);
                        g_e_held_obj = {};
                    } else {
                        oe.set_has_gravity(false);
                        // Stabilize orientation so dropped/spinning buckets NEVER spin forever in hands!
                        float target_yaw = cam_rot.z + g_e_rel_yaw;
                        float dyaw = target_yaw - g_e_cur_yaw;
                        while (dyaw >  3.14159265f) dyaw -= 6.2831853f;
                        while (dyaw < -3.14159265f) dyaw += 6.2831853f;
                        g_e_cur_yaw += dyaw * std::clamp(dt * 10.0f, 0.0f, 1.0f);
                        oe.set_rotation_rad({g_e_orig_pitch, g_e_orig_roll, g_e_cur_yaw}, 2, true);

                        vise::Vec3 dv = vec_scale(diff, 13.0f);
                        float vl = vec_len(dv);
                        if (vl > 14.0f) dv = vec_scale(dv, 14.0f / vl);
                        oe.set_velocity(dv);
                    }
                }
            }
        }

        // 6c. HL2 Deep-Water Leech Swarm Easter Egg (STRICTLY when submerged >= 5.0m below water surface!)
        {
            g_leech_bite_flash = std::max(0.0f, g_leech_bite_flash - dt * 2.8f);
            bool deep_water = false;
            if (!g_noclip && !water_skimming) {
                vise::Vec3 pp = ped.coords();
                if (auto wz = vise::game::Water::get_water_height_no_waves(inv, pp); wz.has_value()) {
                    float sub_depth = *wz - pp.z;
                    if (sub_depth >= 5.0f) {
                        deep_water = true;
                        g_fall_shield_t = 0.0f;
                    }
                }
            }
            if (deep_water) {
                g_leech_time += dt;
                g_leech_churn_vol = std::clamp(g_leech_time / 0.75f, 0.0f, 1.0f);
                g_leech_bite_vol  = std::clamp((g_leech_time - 0.75f) / 0.65f, 0.0f, 1.0f);
                g_leech_swarm_str = g_leech_bite_vol;
                if (g_leech_swarm_str > 0.25f) {
                    g_leech_bite_cd -= dt;
                    if (g_leech_bite_cd <= 0.0f) {
                        g_leech_bite_cd = 0.55f;
                        g_leech_bite_flash = 0.85f;
                        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.35f);
                        if (!g_console_god) {
                            int hp = ped.health();
                            int mhp = std::max(100, ped.max_health());
                            int bite_dmg = std::max(5, static_cast<int>(std::round(6.0f * (static_cast<float>(mhp) / 100.0f))));
                            int min_hp = g_console_buddha ? 1 : 0;
                            int new_hp = std::max(min_hp, hp - bite_dmg);
                            ped.set_invincible(false);
                            player.set_invincible(false);
                            ped.set_health(new_hp, {}, false, false);
                            vise::game::Graphics(inv).animpostfx_stop_all();
                            g_suppress_postfx_t = 0.75f;
                            int hud_hp = std::clamp(static_cast<int>(std::round(static_cast<float>(new_hp) * 100.0f / static_cast<float>(mhp))), 1, 100);
                            g_last_synced_hp = hud_hp;
                            push_bridge_cmd(G6HL2_CMD_SYNC_HEALTH, hud_hp, 0);
                        }
                        push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_PAIN, 0);
                    }
                }
            } else {
                g_leech_time      = std::max(0.0f, g_leech_time - dt * 2.5f);
                g_leech_churn_vol = std::max(0.0f, g_leech_churn_vol - dt * 2.2f);
                g_leech_bite_vol  = std::max(0.0f, g_leech_bite_vol - dt * 2.2f);
                g_leech_swarm_str = std::max(0.0f, g_leech_swarm_str - dt * 2.2f);
                g_leech_bite_cd   = 0.30f;
            }
        }

        // 7. RPG Laser Designator
        if (g_current_weapon == G6HL2_WEP_RPG && g_rpg_laser_on) {
            host_flags |= G6HL2_HOST_FLAG_RPG_LASER_ON;
            vise::Vec3 far_pt = vec_add(cam_pos, vec_scale(cam_fwd, 250.0f));
            auto hit = world.raycast(cam_pos, far_pt, -1, ped.handle(), 4);
            laser_world = (hit.has_value() && hit->hit) ? hit->coords : far_pt;
            has_laser = true;
            auto sp = hud.screen_position_from_world(laser_world);
            if (sp.has_value()) {
                laser_sx = sp->x;
                laser_sy = sp->y;
            }
        }

        // 8. E-Key (+use) Thrown Grenade Pickup / Drop / Throw + Weapon Firing Inputs (gated while ~ console open!)
        bool lmb  = !con_open && key_down(VK_LBUTTON);
        bool rmb  = !con_open && key_down(VK_RBUTTON);
        bool rkey = !con_open && key_down('R');
        bool ekey = !con_open && key_down('E');

        Projectile* held_gren = nullptr;
        Projectile* near_gren = nullptr;
        float best_gd = 3.8f;
        for (auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade) {
                if (p.held_by_e) { held_gren = &p; break; }
                float gd = vec_len(vec_sub(p.pos, cam_pos));
                if (gd < best_gd) { best_gd = gd; near_gren = &p; }
            }
        }

        if (ekey && !g_prev_e) {
            if (held_gren) {
                held_gren->held_by_e = false;
                held_gren->on_ground = false;
                held_gren->vel = vec_scale(cam_fwd, 2.5f);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
            } else if (g_e_held_obj.valid()) {
                vise::game::Entity oe(inv, g_e_held_obj);
                if (oe.exists()) {
                    oe.set_has_gravity(true);
                    oe.set_velocity(vec_scale(cam_fwd, 2.2f));
                }
                g_e_held_obj = {};
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
            } else if (near_gren) {
                near_gren->held_by_e = true;
                near_gren->on_ground = false;
                held_gren = near_gren;
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
            } else {
                // Check for a light physics object (box, crate, bucket, cone, chair, small trash bin) within 3.4m!
                auto ohit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, 3.4f, ped.handle());
                if (!ohit.has_value()) {
                    // Fallback with options=0 to catch small street bins & static-flagged movable props
                    auto rh = world.raycast(cam_pos, vec_add(cam_pos, vec_scale(cam_fwd, 3.4f)), -1, ped.handle(), 0);
                    if (rh.has_value() && rh->hit && rh->entity.valid() &&
                        !vise::game::handles_equal(rh->entity, ped.handle())) {
                        ohit = rh;
                    }
                }
                if (ohit.has_value() && ohit->entity.valid() &&
                    inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, ohit->entity) &&
                    !inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, ohit->entity) &&
                    !inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, ohit->entity) &&
                    is_light_pickup_object(inv, ohit->entity)) {
                    g_e_held_obj = ohit->entity;
                    // Immediately stop any active mid-air spin on picked-up bucket/prop!
                    for (auto sit = g_spin_props.begin(); sit != g_spin_props.end(); ) {
                        if (vise::game::handles_equal(sit->handle, g_e_held_obj)) sit = g_spin_props.erase(sit);
                        else ++sit;
                    }
                    vise::game::Entity oe(inv, g_e_held_obj);
                    if (oe.exists()) {
                        vise::Vec3 orot = oe.rotation_rad();
                        g_e_orig_pitch = orot.x;
                        g_e_orig_roll  = orot.y;
                        g_e_cur_yaw    = orot.z;
                        g_e_rel_yaw    = orot.z - cam_rot.z;
                        oe.set_has_gravity(false);
                    }
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
                } else {
                    // Iconic HL2 +use deny sound (common/wpn_denyselect.wav) when pressing E with nothing usable!
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_DENY, 0);
                }
            }
        }
        g_prev_e = ekey;

        // Holster weapon viewmodel while carrying a prop/grenade with E (authentic Half-Life 2 +use feel!)
        const bool carrying_with_e = g_e_held_obj.valid() || (held_gren != nullptr && g_current_weapon != G6HL2_WEP_PHYSCANNON);
        set_viewmodel_holstered(carrying_with_e);

        if (g_menu_open) {
            if (lmb && !g_prev_lmb) {
                confirm_pending_weapon(inv, ped.handle(), cam);
                g_pri_cd = 0.22f;
            } else if (rmb && !g_prev_rmb) {
                g_menu_open = false;
                g_menu_timeout = 0.0f;
                push_bridge_cmd(G6HL2_CMD_HL2_CANCEL_MENU, 0, 0);
            }
        } else if (g_e_held_obj.valid() && g_current_weapon != G6HL2_WEP_PHYSCANNON) {
            if (lmb && !g_prev_lmb) {
                vise::game::Entity oe(inv, g_e_held_obj);
                if (oe.exists()) {
                    oe.set_has_gravity(true);
                    vise::Vec3 tv = vec_scale(cam_fwd, 10.5f);
                    tv.z += 1.6f;
                    oe.set_velocity(tv);
                    // Pure native physics on E-throw (never breakdances on the ground!)
                }
                g_e_held_obj = {};
                g_pri_cd = 0.25f;
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
            } else if (rmb && !g_prev_rmb) {
                vise::game::Entity oe(inv, g_e_held_obj);
                if (oe.exists()) {
                    oe.set_has_gravity(true);
                    oe.set_velocity(vec_scale(cam_fwd, 2.0f));
                }
                g_e_held_obj = {};
                g_sec_cd = 0.25f;
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_USE_OK, 0);
            }
        } else if (held_gren && g_current_weapon != G6HL2_WEP_PHYSCANNON) {
            if (lmb && !g_prev_lmb) {
                held_gren->held_by_e = false;
                held_gren->on_ground = false;
                held_gren->vel = vec_scale(cam_fwd, 20.0f);
                held_gren->vel.z += 3.8f;
                g_pri_cd = 0.25f;
            } else if (rmb && !g_prev_rmb) {
                held_gren->held_by_e = false;
                held_gren->on_ground = false;
                held_gren->vel = vec_scale(cam_fwd, 9.0f);
                held_gren->vel.z += 1.2f;
                g_sec_cd = 0.25f;
            }
        } else {
            const bool want_pri = kWeapons[g_current_weapon].primary_auto ? lmb : (lmb && !g_prev_lmb);
            if (want_pri && g_pri_cd <= 0.0f) {
                handle_primary_fire(inv, world, cam, ped.handle(), cam_pos, cam_fwd, cam_right, cam_up);
            }
            if (g_auto_fire_held && (!lmb || (g_current_weapon != G6HL2_WEP_SMG1 && g_current_weapon != G6HL2_WEP_AR2))) {
                push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
                g_auto_fire_held = false;
            }
            if (rmb && !g_prev_rmb && g_sec_cd <= 0.0f) {
                handle_secondary_fire(inv, world, cam, ped.handle(), cam_pos, cam_fwd, cam_right, cam_up);
            }
            if (rkey && !g_prev_r) {
                start_weapon_reload(g_current_weapon, true);
            }
        }

        g_prev_lmb = lmb;
        g_prev_rmb = rmb;
        g_prev_r   = rkey;

        // 9. Active Projectiles & AR2 Disintegrating NPCs
        step_projectiles(inv, world, fire, hud, ped.handle(), cam_pos, cam_fwd, cam_right, cam_up, laser_world, has_laser, dt);

        // Step HL2 AR2 Energy Ball NPC disintegration (levitate, glow, fade alpha -> delete!)
        for (auto it = g_dissolving.begin(); it != g_dissolving.end(); ) {
            it->timer += dt;
            vise::game::Entity pe(inv, it->ped);
            if (!pe.exists()) {
                it = g_dissolving.erase(it);
                continue;
            }
            it->pos = pe.coords();
            float t = std::clamp(it->timer / it->max_t, 0.0f, 1.0f);
            pe.set_has_gravity(false);
            pe.set_velocity({0.0f, 0.0f, 1.25f * (1.0f - t * 0.4f)});
            int alpha = std::clamp(static_cast<int>((1.0f - t) * 255.0f), 0, 255);
            pe.set_alpha(alpha, false);
            draw_world_point_light(inv, it->pos, 255, 240, 190, 9.0f, (1.0f - t) * 14.0f);
            if (it->timer >= it->max_t) {
                vise::NativeHandle del_h = it->ped;
                pe.set_visible(false);
                pe.delete_entity_safe(del_h, false);
                it = g_dissolving.erase(it);
            } else {
                ++it;
            }
        }

        // Age out 3D bullet holes / crowbar marks after 18s
        for (auto it = g_decals.begin(); it != g_decals.end(); ) {
            it->life += dt;
            if (it->life >= 18.0f) it = g_decals.erase(it);
            else ++it;
        }
    } else {
        // On Alt-Tab or pause: protect player from fall-height death!
        if (ped_valid) {
            ped.freeze_entity_position(false);
            if (!fg && g_hl2_active && !in_vehicle && !dead) {
                // Alt-Tabbed out while HL2 mode active: hold safely in place with zero fall damage!
                ped.set_has_gravity(false);
                ped.set_velocity({0.0f, 0.0f, 0.0f});
                player.set_invincible(true);
                ped.set_visible(false);
                ped.set_alpha(0, false);
                g_was_unfocused = true;
            } else {
                ped.set_has_gravity(true);
                player.set_invincible(false);
                if (g_hl2_active && !in_vehicle && !dead) {
                    ped.set_visible(false);
                    ped.set_alpha(0, false);
                }
            }
        }
        g_move.state.initialized = false;
        g_have_ground_ent = false;
        g_ground_ent = {};
        if (g_auto_fire_held) {
            push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 0, 0);
            g_auto_fire_held = false;
        }
        if (g_minimap_hidden && (in_vehicle || dead || !g_hl2_active || is_paused)) {
            set_gta_hud_visible(inv, true, true);
        }
        if (g_held_entity.valid() && (in_vehicle || dead)) {
            release_gravgun_entity(inv, ped.handle(), false, {});
        }
        if (g_e_held_obj.valid() && (in_vehicle || dead || !g_hl2_active)) {
            vise::game::Entity oe(inv, g_e_held_obj);
            if (oe.exists()) oe.set_has_gravity(true);
            g_e_held_obj = {};
            set_viewmodel_holstered(false);
        }
        if (g_crossbow_zoomed && (in_vehicle || dead || is_paused || !g_hl2_active)) {
            disable_crossbow_zoom(cam);
        }
        if (in_vehicle || dead || !g_hl2_active) {
            restore_player_ped(inv, ped);
        }
        if (g_shm) g_last_wheel = g_shm->wheel_steps;
        g_prev_lmb = g_prev_rmb = g_prev_space = false;
        // Always expire lingering RPG rockets / projectiles when not controlling (prevents infinite RPG sound bug!)
        if (!is_paused) {
            for (auto it = g_projectiles.begin(); it != g_projectiles.end(); ) {
                it->life += dt;
                if (it->life >= it->max_life || it->kind == ProjKind::RpgRocket) {
                    it = g_projectiles.erase(it);
                } else {
                    ++it;
                }
            }
        }
    }

    // Continuous mid-air tumble for Gravity Gun thrown objects/vehicles (releases cleanly on actual impact/landing!)
    if (!is_paused) {
        for (auto it = g_spin_props.begin(); it != g_spin_props.end(); ) {
            it->age += dt;
            it->ttl -= dt;
            if (it->ttl <= 0.0f || !it->handle.valid() ||
                vise::game::handles_equal(it->handle, g_held_entity) ||
                vise::game::handles_equal(it->handle, g_e_held_obj)) {
                it = g_spin_props.erase(it);
                continue;
            }
            vise::game::Entity se(inv, it->handle);
            if (!se.exists()) {
                it = g_spin_props.erase(it);
                continue;
            }
            vise::Vec3 sv = se.get_velocity();
            float spd = vec_len(sv);

            bool impacted = false;
            if (it->have_prev && it->age > 0.10f) {
                float up_dv       = sv.z - it->prev_vel.z;
                float horiz_dv    = std::hypot(sv.x - it->prev_vel.x, sv.y - it->prev_vel.y);
                float expected_vz = it->prev_vel.z - 9.81f * dt;
                float down_dv     = expected_vz - sv.z;
                if (up_dv > 2.6f || horiz_dv > 5.0f || down_dv > 6.0f) {
                    impacted = true;
                }
            }
            if (!impacted && it->is_veh && it->age > 0.14f) {
                // Predictive ground/wall release 1.85m BEFORE impact -> native RAGE physics handles the crash cleanly!
                // (Eliminates cars falling through textures & sliding while preserving mid-air spin & brutal crashes!)
                vise::Vec3 spos = se.coords();
                auto gh = world.raycast(spos, {spos.x, spos.y, spos.z - 1.85f}, -1, it->handle, 4);
                if (gh.has_value() && gh->hit && sv.z < 1.5f) {
                    impacted = true;
                } else if (spd > 3.0f) {
                    auto fh = world.raycast(spos, vec_add(spos, vec_scale(vec_norm(sv), 2.1f)), -1, it->handle, 4);
                    if (fh.has_value() && fh->hit) impacted = true;
                }
            }
            if (!impacted && it->is_veh && it->age > 0.25f) {
                if (vise::game::Vehicle(inv, it->handle).is_on_all_wheels()) {
                    impacted = true;
                }
            }
            if (spd < 1.6f) it->low_vel_t += dt;
            else            it->low_vel_t  = 0.0f;
            if (std::fabs(sv.z) < 0.55f) it->flat_z_t += dt;
            else                         it->flat_z_t  = 0.0f;

            if (!impacted && it->age > 0.25f && (it->low_vel_t > 0.55f || it->flat_z_t > 0.35f)) {
                impacted = true;
            }

            if (impacted) {
                if (it->is_veh && ped_valid) {
                    // Balanced crash destruction on impact: dents, shattered glass, and detached hood/door + flat tyre on hard slams!
                    if (spd > 4.5f) {
                        vise::Vec3 lead_pt = vec_add(se.coords(), vec_scale(vec_norm(sv), 1.05f));
                        apply_gravgun_vehicle_hit_damage(inv, ped.handle(), it->handle, lead_pt, spd, true);
                    } else {
                        fire.add_owned_explosion(ped.handle(), se.coords(), vise::game::ExplosionTag::DirAir, 0.0f, true, true, 0.0f);
                    }
                }
                it = g_spin_props.erase(it);
                continue;
            }

            float air_damp = std::exp(-0.025f * dt);
            it->ang_vel = vec_scale(it->ang_vel, air_damp);
            it->rot.x = wrap_angle_rad(it->rot.x + it->ang_vel.x * dt);
            it->rot.y = wrap_angle_rad(it->rot.y + it->ang_vel.y * dt);
            it->rot.z = wrap_angle_rad(it->rot.z + it->ang_vel.z * dt);
            se.set_rotation_rad(it->rot);
            se.set_velocity(sv);
            it->prev_vel  = sv;
            it->have_prev = true;
            ++it;
        }

        // Authentic HL2 Crossbow wall & ground pinning WITHOUT freeze_entity_position/set_coords (ZERO T-pose!)
        for (auto it = g_pinned_peds.begin(); it != g_pinned_peds.end(); ) {
            it->timer += dt;
            if (it->timer >= it->max_t || !it->ped.valid()) {
                if (it->ped.valid()) {
                    vise::game::Entity pe(inv, it->ped);
                    if (pe.exists()) pe.set_has_gravity(true);
                }
                it = g_pinned_peds.erase(it);
                continue;
            }
            vise::game::Entity pe(inv, it->ped);
            if (!pe.exists()) {
                it = g_pinned_peds.erase(it);
                continue;
            }
            if (!it->pinned) {
                if (it->timer > 1.2f) {
                    it = g_pinned_peds.erase(it);
                    continue;
                }
                vise::Vec3 cur = pe.coords();
                if (it->timer < 0.35f) {
                    pe.set_velocity(vec_scale(it->bolt_dir, 22.0f));
                }
                vise::Vec3 probe_from = vec_sub(cur, vec_scale(it->bolt_dir, 0.20f));
                vise::Vec3 probe_to   = vec_add(cur, vec_scale(it->bolt_dir, 2.10f));
                auto wh = world.raycast(probe_from, probe_to, -1, it->ped, 4);
                if (wh.has_value() && wh->hit &&
                    (!wh->entity.valid() || !vise::game::handles_equal(wh->entity, ped.handle()))) {
                    it->pinned  = true;
                    it->pin_pos = vec_add(wh->coords, vec_scale(wh->normal, 0.28f));
                    pe.set_has_gravity(false);
                    pe.set_velocity({0.0f, 0.0f, 0.0f});
                    (void)inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, wh->coords);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(G6HL2_SURF_METAL));
                }
            } else {
                // Critically-damped PD velocity pin keeps Euphoria ragdoll limp & pinned (NEVER triggers bind T-pose!)
                pe.set_has_gravity(false);
                vise::Vec3 diff = vec_sub(it->pin_pos, pe.coords());
                vise::Vec3 pv   = vec_scale(diff, 16.0f);
                float pl = vec_len(pv);
                if (pl > 12.0f) pv = vec_scale(pv, 12.0f / pl);
                pe.set_velocity(pv);
            }
            ++it;
        }
    }

    if (g_crossbow_zoomed) host_flags |= G6HL2_HOST_FLAG_ZOOMED;
    if (g_super_gravgun)   host_flags |= G6HL2_HOST_FLAG_SUPER_GRAVGUN;
    if (g_menu_open)       host_flags |= G6HL2_HOST_FLAG_MENU_OPEN;

    // Publish state to hl2-bridge.exe
    if (g_shm) {
        g_shm->host_hwnd             = reinterpret_cast<uint64_t>(game_hwnd);
        g_shm->host_qpc              = static_cast<uint64_t>(now_qpc.QuadPart);
        g_shm->host_flags            = host_flags;
        g_shm->active_weapon         = static_cast<uint32_t>(g_current_weapon);
        g_shm->player_speed_hu       = g_move.horiz_speed_hu();
        g_shm->view_yaw_delta        = yaw_delta;
        g_shm->view_pitch_delta      = pitch_delta;
        g_shm->recoil_kick           = g_recoil_kick;
        g_shm->rpg_laser_screen_x    = laser_sx;
        g_shm->rpg_laser_screen_y    = laser_sy;
        g_shm->grav_target_x         = g_grav_tx;
        g_shm->grav_target_y         = g_grav_ty;
        g_shm->grav_punt_flash       = g_grav_punt_flash;
        g_shm->ambient_r             = g_amb_r;
        g_shm->ambient_g             = g_amb_g;
        g_shm->ambient_b             = g_amb_b;
        g_shm->muzzle_flash_r        = g_muzzle_r;
        g_shm->muzzle_flash_g        = g_muzzle_g;
        g_shm->muzzle_flash_b        = g_muzzle_b;
        g_shm->muzzle_flash_strength = g_muzzle_str;
        g_shm->viewmodel_scale       = 1.0f;
        uint32_t op_cnt = 0;
        for (const auto& p : g_projectiles) {
            if (!p.on_screen || op_cnt >= G6HL2_MAX_OVERLAY_PROJS) continue;
            if (p.kind == ProjKind::FragGrenade || p.kind == ProjKind::Ar2EnergyBall) {
                auto& dst = g_shm->overlay_projs[op_cnt++];
                dst.kind  = (p.kind == ProjKind::FragGrenade) ? 1u : 2u;
                dst.x     = p.screen_x;
                dst.y     = p.screen_y;
                dst.tx    = p.tail_x;
                dst.ty    = p.tail_y;
                dst.dist  = p.cam_dist;
                dst.life  = p.life;
                dst.extra = (p.kind == ProjKind::FragGrenade)
                    ? std::clamp(p.life / std::max(p.max_life, 0.1f), 0.0f, 1.0f)
                    : static_cast<float>(p.bounces);
            }
        }
        g_shm->overlay_proj_count = op_cnt;

        // Publish live distance-attenuated RPG rocket volume (fades smoothly to 0 at ~55 meters; 0 when inactive!)
        float rpg_vol = 0.0f;
        if (!is_paused && can_control) {
            vise::Vec3 lpos = cam.coords();
            for (const auto& p : g_projectiles) {
                if (p.kind == ProjKind::RpgRocket) {
                    float d = vec_len(vec_sub(p.pos, lpos));
                    float t = std::clamp(1.0f - (d / 55.0f), 0.0f, 1.0f);
                    float v = t * t * t;
                    rpg_vol = std::max(rpg_vol, v);
                }
            }
        }
        g_shm->rpg_rocket_vol  = rpg_vol;
        g_shm->leech_bite_vol  = (!is_paused && can_control) ? g_leech_bite_vol  : 0.0f;
        g_shm->leech_churn_vol = (!is_paused && can_control) ? g_leech_churn_vol : 0.0f;
        g_shm->host_seq++;
    }

    // Publish lock-free HUD snapshot
    int next_idx = 1 - g_hud_idx.load(std::memory_order_relaxed);
    auto& hs = g_hud_buf[next_idx];
    hs.active           = g_hl2_active && !is_paused && !in_vehicle;
    hs.bridge_connected = (g_shm != nullptr) && ((g_shm->bridge_flags & G6HL2_BRIDGE_FLAG_HL2_READY) != 0);
    hs.classic_bhop     = g_move.params.classic_bhop;
    hs.noclip           = g_noclip;
    hs.grav_holding     = g_held_entity.valid();
    hs.super_gravgun    = g_super_gravgun;
    hs.grav_tx          = g_grav_tx;
    hs.grav_ty          = g_grav_ty;
    hs.rpg_laser_on     = (can_control && g_current_weapon == G6HL2_WEP_RPG && g_rpg_laser_on && has_laser);
    hs.rpg_laser_x      = laser_sx;
    hs.rpg_laser_y      = laser_sy;
    hs.health           = std::clamp(g_last_synced_hp, 0, 100);
    hs.hp_damage_flash  = g_hp_damage_flash;
    hs.aux_power        = g_move.state.aux_power;
    hs.cur_weapon       = g_current_weapon;
    hs.pending_weapon   = g_pending_weapon;
    hs.menu_open        = g_menu_open;
    hs.clip_ammo        = g_clip_ammo[g_current_weapon];
    hs.clip_max         = g_clip_max[g_current_weapon];
    hs.reserve_ammo     = g_reserve_ammo[g_current_weapon];
    hs.alt_ammo         = g_alt_ammo[g_current_weapon];
    hs.has_ammo         = (g_clip_max[g_current_weapon] > 0);
    hs.has_alt          = (g_current_weapon == G6HL2_WEP_SMG1 || g_current_weapon == G6HL2_WEP_AR2);
    hs.ammo_flash       = g_ammo_flash;
    hs.hitmarker_t      = g_hitmarker_t;
    hs.bhop_chain       = g_move.state.bhop_chain;
    hs.speed_hu         = g_move.horiz_speed_hu();
    hs.hl2_ws_mb        = g_shm ? g_shm->hl2_working_set_mb : 0;
    hs.overlay_fps      = g_shm ? g_shm->overlay_fps : 0.0f;
    hs.banner_timer     = g_banner_t;
    std::snprintf(hs.banner_text, sizeof(hs.banner_text), "%s", g_banner_msg);

    hs.marker_count = 0;
    for (const auto& p : g_projectiles) {
        if (p.on_screen && hs.marker_count < 16) {
            hs.markers[hs.marker_count++] = {p.screen_x, p.screen_y, p.tail_x, p.tail_y, p.cam_dist, p.kind, p.life};
        }
    }

    hs.decal_count = 0;
    hs.dissolve_count = 0;
    hs.pinned_bolt_count = 0;
    hs.frag_trail_count = 0;
    hs.rpg_smoke_count = 0;
    if (can_control) {
        // Re-read post-movement camera coords & forward vector for crisp, zero-lag projection & occlusion!
        vise::Vec3 cp = cam.coords();
        vise::Vec3 cf = vise::game::rot_rad_to_forward(cam.cam_rot_rad());

        // Re-project flying projectiles (especially Crossbow bolts!) using post-movement camera -> silky smooth!
        hs.marker_count = 0;
        for (const auto& p : g_projectiles) {
            if (!p.on_screen || hs.marker_count >= 16) continue;
            if (vec_dot(vec_sub(p.pos, cp), cf) <= 0.22f) continue;
            auto sp = hud.screen_position_from_world(p.pos);
            if (!sp.has_value() || sp->x < 0.0f || sp->x > 1.0f || sp->y < 0.0f || sp->y > 1.0f) continue;
            float tx = p.tail_x, ty = p.tail_y;
            float tlen = (p.kind == ProjKind::FragGrenade) ? 2.0f
                : ((p.kind == ProjKind::RpgRocket) ? 1.35f
                : ((p.kind == ProjKind::CrossbowBolt) ? 0.80f : 0.45f));
            vise::Vec3 tw = vec_sub(p.pos, vec_scale(vec_norm(p.vel), tlen));
            if (vec_dot(vec_sub(tw, cp), cf) > 0.20f) {
                if (auto tp = hud.screen_position_from_world(tw); tp.has_value() &&
                    tp->x >= -0.05f && tp->x <= 1.05f && tp->y >= -0.05f && tp->y <= 1.05f) {
                    tx = tp->x; ty = tp->y;
                } else { tx = sp->x; ty = sp->y; }
            } else { tx = sp->x; ty = sp->y; }
            hs.markers[hs.marker_count++] = {sp->x, sp->y, tx, ty, std::max(vec_len(vec_sub(p.pos, cp)), 0.5f), p.kind, p.life};
        }

        for (const auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade && !p.held_by_e && !p.on_ground && p.on_screen &&
                p.trail_len >= 2 && hs.frag_trail_count < 4) {
                auto& ft = hs.frag_trails[hs.frag_trail_count];
                ft.pts = 0;
                ft.dist = p.cam_dist;
                for (int ti = 0; ti < p.trail_len; ++ti) {
                    // Strictly require trail point IN FRONT of camera -> NEVER bleeds onto screen edges when turned away!
                    if (vec_dot(vec_sub(p.trail[ti], cp), cf) <= 0.25f) continue;
                    auto sp = hud.screen_position_from_world(p.trail[ti]);
                    if (sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f) {
                        ft.x[ft.pts] = sp->x;
                        ft.y[ft.pts] = sp->y;
                        ft.pts++;
                    }
                }
                if (ft.pts >= 2) hs.frag_trail_count++;
            } else if (p.kind == ProjKind::RpgRocket && p.on_screen && p.trail_len >= 2 && hs.rpg_smoke_count < 4) {
                auto& rs = hs.rpg_smokes[hs.rpg_smoke_count];
                rs.pts = 0;
                for (int ti = 0; ti < p.trail_len; ++ti) {
                    if (vec_dot(vec_sub(p.trail[ti], cp), cf) <= 0.25f) continue;
                    auto sp = hud.screen_position_from_world(p.trail[ti]);
                    if (sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f) {
                        rs.x[rs.pts]    = sp->x;
                        rs.y[rs.pts]    = sp->y;
                        rs.dist[rs.pts] = std::max(vec_len(vec_sub(p.trail[ti], cp)), 0.6f);
                        rs.pts++;
                    }
                }
                if (rs.pts >= 2) hs.rpg_smoke_count++;
            }
        }
        for (const auto& pp : g_pinned_peds) {
            if (!pp.pinned || hs.pinned_bolt_count >= 8) continue;
            vise::Vec3 to_pin = vec_sub(pp.pin_pos, cp);
            float dist = vec_len(to_pin);
            if (dist < 0.4f || dist > 60.0f) continue;
            if (vec_dot(to_pin, cf) <= 0.25f) continue;
            // Real wall occlusion raycast: walk behind a wall/building -> pinned Crossbow bolt disappears cleanly!
            auto occ = world.raycast(cp, pp.pin_pos, -1, ped.handle(), 4);
            if (occ.has_value() && occ->hit &&
                (!occ->entity.valid() || !vise::game::handles_equal(occ->entity, pp.ped)) &&
                vec_len(vec_sub(occ->coords, cp)) < dist - 0.65f) {
                continue;
            }
            vise::Vec3 tip = vec_add(pp.pin_pos, vec_scale(pp.bolt_dir, 0.22f));
            vise::Vec3 end = vec_sub(pp.pin_pos, vec_scale(pp.bolt_dir, 0.58f));
            if (vec_dot(vec_sub(end, cp), cf) <= 0.20f) continue;
            auto sp0 = hud.screen_position_from_world(tip);
            auto sp1 = hud.screen_position_from_world(end);
            if (sp0.has_value() && sp1.has_value() &&
                sp0->x >= 0.0f && sp0->x <= 1.0f && sp0->y >= 0.0f && sp0->y <= 1.0f &&
                sp1->x >= 0.0f && sp1->x <= 1.0f && sp1->y >= 0.0f && sp1->y <= 1.0f) {
                hs.pinned_bolts[hs.pinned_bolt_count++] = {sp0->x, sp0->y, sp1->x, sp1->y, dist};
            }
        }
        for (const auto& d : g_decals) {
            if (hs.decal_count >= 48) break;
            float dist = vec_len(vec_sub(d.pos, cp));
            if (dist < 0.35f || dist > 38.0f) continue;
            auto sp = hud.screen_position_from_world(d.pos);
            if (sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f) {
                float a = std::clamp(1.0f - (d.life / 18.0f), 0.0f, 1.0f);
                hs.decals[hs.decal_count++] = {sp->x, sp->y, dist, d.is_crowbar, d.is_metal, a};
            }
        }
        for (const auto& ds : g_dissolving) {
            if (hs.dissolve_count >= 8) break;
            float dist = vec_len(vec_sub(ds.pos, cp));
            auto sp = hud.screen_position_from_world(ds.pos);
            if (sp.has_value() && sp->x >= 0.0f && sp->x <= 1.0f && sp->y >= 0.0f && sp->y <= 1.0f) {
                hs.dissolves[hs.dissolve_count++] = {sp->x, sp->y, std::max(dist, 0.8f), std::clamp(ds.timer / ds.max_t, 0.0f, 1.0f)};
            }
        }
    }
    hs.leech_swarm      = g_leech_swarm_str;
    hs.leech_bite_flash = g_leech_bite_flash;
    hs.leech_time       = g_hud_time;
    hs.console_open     = con_open;
    if (con_open) {
        std::lock_guard<std::mutex> lk(g_con_mutex);
        hs.console_cursor = std::clamp(g_con_cursor, 0, static_cast<int>(g_con_input.size()));
        std::snprintf(hs.console_input, sizeof(hs.console_input), "%s", g_con_input.c_str());
        int total = static_cast<int>(g_con_lines.size());
        int start = std::max(0, total - 16);
        hs.console_line_count = total - start;
        for (int ci = 0; ci < hs.console_line_count; ++ci) {
            std::snprintf(hs.console_lines[ci], sizeof(hs.console_lines[ci]), "%s",
                          g_con_lines[static_cast<size_t>(start + ci)].c_str());
        }
    } else {
        hs.console_cursor = 0;
        hs.console_input[0] = '\0';
        hs.console_line_count = 0;
    }

    g_hud_idx.store(next_idx, std::memory_order_release);
}

static inline vise_str_view_t sv(const char* s) {
    return { s, std::strlen(s) };
}

static inline void draw_hl2_text(
    const vise_draw_api_v1* draw, float x, float y, const char* txt,
    float px, int weight, float r, float g, float b, float a, int align)
{
    const bool has_px = (draw->size >= offsetof(vise_draw_api_v1, measure_text_px) + sizeof(void*)) &&
                        (draw->draw_text_px != nullptr);
    if (has_px) {
        draw->draw_text_px(draw->ctx, x, y, sv(txt), px, weight, r, g, b, a, align);
    } else {
        draw->draw_text(draw->ctx, x, y, sv(txt), px / 16.0f, r, g, b, a, align);
    }
}

void VISE_CALL on_hud(void*, const vise_draw_api_v1* draw) {
    if (!draw || !draw->draw_rect || !draw->draw_text) return;
    const auto& hs = g_hud_buf[g_hud_idx.load(std::memory_order_acquire)];

    const float W = draw->viewport_width;
    const float H = draw->viewport_height;
    if (W < 320.0f || H < 200.0f) return;

    // Warm authentic HL2 amber-gold (matches hl2_bridge HUD without overly neon yellow saturation)
    const float goldR = 0.93f, goldG = 0.77f, goldB = 0.26f;

    // Brief mode toast (only when toggling Noclip / F2 / F3)
    if (hs.banner_timer > 0.0f) {
        float a = std::min(1.0f, hs.banner_timer * 1.5f);
        draw_hl2_text(draw, W * 0.5f + 1.0f, H - 124.0f, hs.banner_text, 16.0f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      0.0f, 0.0f, 0.0f, 0.55f * a, VISE_TEXT_ALIGN_CENTER);
        draw_hl2_text(draw, W * 0.5f, H - 125.0f, hs.banner_text, 16.0f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      goldR, goldG, goldB, a, VISE_TEXT_ALIGN_CENTER);
    }

    if (!hs.active) return;

    // 0a. Glowing heated Crossbow rebar bolts pinning NPCs to walls!
    if (draw->draw_line) {
        for (int i = 0; i < hs.pinned_bolt_count; ++i) {
            const auto& pb = hs.pinned_bolts[i];
            float sc = std::clamp(8.0f / std::max(pb.dist, 1.0f), 0.30f, 2.0f);
            draw->draw_line(draw->ctx, pb.tx * W, pb.ty * H, pb.x * W, pb.y * H, 1.0f, 0.48f, 0.08f, 0.80f, 3.6f * sc);
            draw->draw_line(draw->ctx, pb.tx * W, pb.ty * H, pb.x * W, pb.y * H, 1.0f, 0.90f, 0.55f, 0.96f, 1.4f * sc);
        }
        // Authentic HL2 glowing red ribbon trail behind thrown Frag Grenades!
        for (int i = 0; i < hs.frag_trail_count; ++i) {
            const auto& ft = hs.frag_trails[i];
            float sc = std::clamp(8.5f / std::max(ft.dist, 1.0f), 0.35f, 2.0f);
            for (int k = 0; k < ft.pts - 1; ++k) {
                float frac = static_cast<float>(k + 1) / static_cast<float>(ft.pts);
                draw->draw_line(draw->ctx, ft.x[k] * W, ft.y[k] * H, ft.x[k + 1] * W, ft.y[k + 1] * H,
                                1.0f, 0.10f, 0.06f, 0.58f * frac, (2.0f + 4.5f * frac) * sc);
                draw->draw_line(draw->ctx, ft.x[k] * W, ft.y[k] * H, ft.x[k + 1] * W, ft.y[k + 1] * H,
                                1.0f, 0.48f, 0.32f, 0.72f * frac, (1.0f + 1.8f * frac) * sc);
            }
        }
        // Volumetric RPG smoke is now emitted directly as real 3D GTA VI smoke particles in step_projectiles!
    }

    // 0b. Authentic HL2 AR2 Combine Ball Disintegration Sparks on dissolving NPCs!
    for (int i = 0; i < hs.dissolve_count; ++i) {
        const auto& ds = hs.dissolves[i];
        float cx = ds.x * W;
        float cy = ds.y * H;
        float sc = std::clamp(9.0f / ds.dist, 0.35f, 2.2f);
        float env = std::sin(ds.progress * 3.14159265f);
        float glowR = (22.0f + 18.0f * ds.progress) * sc;
        draw->draw_rect(draw->ctx, cx - glowR, cy - glowR, glowR * 2.0f, glowR * 2.0f, 1.0f, 0.94f, 0.72f, 0.32f * env, glowR);
        if (draw->draw_line) {
            for (int k = 0; k < 6; ++k) {
                float ang = ds.progress * 9.0f + static_cast<float>(k) * 1.0472f;
                float r0 = (6.0f + 10.0f * ds.progress) * sc;
                float r1 = (24.0f + 22.0f * ds.progress) * sc;
                draw->draw_line(draw->ctx,
                    cx + std::cos(ang) * r0, cy + std::sin(ang) * r0,
                    cx + std::cos(ang + 0.35f) * r1, cy + std::sin(ang + 0.35f) * r1,
                    1.0f, 0.96f, 0.82f, 0.85f * env, 2.0f * sc);
            }
        }
    }

    // 1. Perspective-Scaled, Wall-Occluded 3D-Projected Projectiles
    for (int i = 0; i < hs.marker_count; ++i) {
        const auto& m = hs.markers[i];
        float px = m.x * W;
        float py = m.y * H;
        float tx = m.tx * W;
        float ty = m.ty * H;
        float sc = std::clamp(8.5f / std::max(m.dist, 1.0f), 0.28f, 2.0f);

        if (m.kind == ProjKind::Ar2EnergyBall) {
            // Rendered by hl2-bridge D3D11 HLSL shader when connected; fallback only if bridge offline
            if (!hs.bridge_connected) {
                float r1 = 14.0f * sc, r2 = 7.0f * sc;
                draw->draw_rect(draw->ctx, px - r1, py - r1, r1 * 2.0f, r1 * 2.0f, 1.0f, 0.85f, 0.35f, 0.38f, r1);
                draw->draw_rect(draw->ctx, px - r2, py - r2, r2 * 2.0f, r2 * 2.0f, 1.0f, 0.98f, 0.85f, 0.92f, r2);
            }
        } else if (m.kind == ProjKind::RpgRocket) {
            if (draw->draw_line) {
                draw->draw_line(draw->ctx, tx, ty, px, py, 0.82f, 0.82f, 0.80f, 0.45f, 8.0f * sc);
                draw->draw_line(draw->ctx, (tx + px) * 0.5f, (ty + py) * 0.5f, px, py, 1.0f, 0.52f, 0.08f, 0.92f, 5.0f * sc);
            }
            float r1 = 7.5f * sc, r2 = 3.5f * sc;
            draw->draw_rect(draw->ctx, px - r1, py - r1, r1 * 2.0f, r1 * 2.0f, 1.0f, 0.55f, 0.10f, 0.65f, r1);
            draw->draw_rect(draw->ctx, px - r2, py - r2, r2 * 2.0f, r2 * 2.0f, 1.0f, 0.95f, 0.70f, 0.96f, r2);
        } else if (m.kind == ProjKind::SmgGrenade) {
            if (draw->draw_line) {
                draw->draw_line(draw->ctx, tx, ty, px, py, 0.90f, 0.85f, 0.65f, 0.40f, 3.5f * sc);
            }
            float gw = 7.0f * sc, gh = 5.0f * sc;
            draw->draw_rect(draw->ctx, px - gw * 0.5f, py - gh * 0.5f, gw, gh, 0.28f, 0.32f, 0.24f, 0.95f, 2.0f * sc);
            draw->draw_rect(draw->ctx, px - 2.0f * sc, py - 2.0f * sc, 4.0f * sc, 4.0f * sc, 0.85f, 0.72f, 0.25f, 0.90f, 2.0f * sc);
        } else if (m.kind == ProjKind::FragGrenade) {
            // Rendered by hl2-bridge 3D-shaded HLSL MK3A2 grenade shader when connected
            if (!hs.bridge_connected) {
                float gw = 6.5f * sc, gh = 9.0f * sc;
                draw->draw_rect(draw->ctx, px - gw * 0.5f, py - gh * 0.5f, gw, gh, 0.22f, 0.26f, 0.22f, 0.96f, 2.5f * sc);
            }
        } else if (m.kind == ProjKind::CrossbowBolt) {
            if (draw->draw_line) {
                draw->draw_line(draw->ctx, tx, ty, px, py, 1.0f, 0.45f, 0.05f, 0.75f, 4.5f * sc);
                draw->draw_line(draw->ctx, tx, ty, px, py, 1.0f, 0.90f, 0.55f, 0.95f, 1.8f * sc);
            }
        } else if (m.kind == ProjKind::BugbaitPod) {
            float br = 5.5f * sc;
            draw->draw_rect(draw->ctx, px - br, py - br, br * 2.0f, br * 2.0f, 0.20f, 0.65f, 0.22f, 0.92f, br);
        }
    }

    // 2. Zero-latency RPG Red Laser Dot (rendered directly in GTA VI D3D12 frame — ZERO lag!)
    if (hs.rpg_laser_on) {
        float lx = hs.rpg_laser_x * W;
        float ly = hs.rpg_laser_y * H;
        draw->draw_rect(draw->ctx, lx - 6.5f, ly - 6.5f, 13.0f, 13.0f, 1.0f, 0.10f, 0.08f, 0.34f, 6.5f);
        draw->draw_rect(draw->ctx, lx - 2.6f, ly - 2.6f, 5.2f,  5.2f,  1.0f, 0.18f, 0.14f, 0.95f, 2.6f);
        draw->draw_rect(draw->ctx, lx - 1.1f, ly - 1.1f, 2.2f,  2.2f,  1.0f, 0.85f, 0.80f, 0.98f, 1.1f);
    }

    // 3. Clean UPS Speed Box shifted slightly left so viewmodel hands never cover it!
    //    (Original HL2 HEALTH, AMMO, QuickInfo crosshair, weapon menu & Gravity Gun effects render directly from hl2.exe!)
    const float sh = std::max(52.0f, H * 0.068f);
    const float sw = std::max(175.0f, sh * 3.15f);
    const float sx = W * 0.36f - sw * 0.50f;
    const float sy = H - sh - (H * 0.026f);
    draw->draw_rect(draw->ctx, sx, sy, sw, sh, 0.14f, 0.17f, 0.19f, 0.44f, 9.0f);

    const float lbl_px = std::max(12.0f, sh * 0.21f);
    const float num_px = std::max(34.0f, sh * 0.72f);
    draw_hl2_text(draw, sx + sw * 0.08f, sy + sh * 0.58f, "UPS", lbl_px,
                  VISE_TEXT_WEIGHT_BOLD, goldR, goldG, goldB, 0.94f, VISE_TEXT_ALIGN_LEFT);

    char vel_num[16];
    std::snprintf(vel_num, sizeof(vel_num), "%.0f", hs.speed_hu);
    draw_hl2_text(draw, sx + sw - sw * 0.08f, sy + sh * 0.14f, vel_num, num_px,
                  VISE_TEXT_WEIGHT_REGULAR, goldR, goldG, goldB, 0.96f, VISE_TEXT_ALIGN_RIGHT);

    // 4. HL2 Deep-Water Leech Swarm Easter Egg (wriggling dark HL2 leeches, ZERO red screen damage tint!)
    if (hs.leech_swarm > 0.02f && draw->draw_line) {
        int num_leeches = 4 + static_cast<int>(hs.leech_swarm * 12.0f);
        for (int li = 0; li < num_leeches; ++li) {
            float seed = static_cast<float>(li) * 2.17f + 0.5f;
            float spd  = 1.1f + 0.25f * std::fmod(seed * 3.1f, 3.0f);
            float t    = hs.leech_time * spd + seed * 4.3f;
            float cx   = W * (0.5f + 0.44f * std::sin(t * 0.91f + seed));
            float cy   = H * (0.5f + 0.42f * std::cos(t * 1.13f + seed * 1.7f));
            float vx   = 0.44f * 0.91f * std::cos(t * 0.91f + seed);
            float vy   = -0.42f * 1.13f * std::sin(t * 1.13f + seed * 1.7f);
            float dir  = std::atan2(vy, vx);
            float perp = dir + 1.5707963f;
            float seg_len = 13.0f + 5.0f * std::fmod(seed, 1.5f);
            float px0 = cx, py0 = cy;
            float la = std::clamp(hs.leech_swarm * 0.92f, 0.0f, 0.92f);
            // Mouth sucker at head
            draw->draw_rect(draw->ctx, cx - 3.0f, cy - 3.0f, 6.0f, 6.0f, 0.52f, 0.14f, 0.12f, la, 3.0f);
            for (int seg = 1; seg <= 4; ++seg) {
                float wiggle = std::sin(t * 11.0f - static_cast<float>(seg) * 1.35f) * (5.5f + 1.8f * seg);
                float px1 = cx - std::cos(dir) * (seg_len * seg) + std::cos(perp) * wiggle;
                float py1 = cy - std::sin(dir) * (seg_len * seg) + std::sin(perp) * wiggle;
                float thick = std::max(2.2f, 8.2f - static_cast<float>(seg) * 1.35f);
                draw->draw_line(draw->ctx, px0, py0, px1, py1, 0.08f, 0.11f, 0.07f, la, thick);
                draw->draw_line(draw->ctx, px0, py0, px1, py1, 0.24f, 0.28f, 0.18f, la * 0.55f, thick * 0.45f);
                px0 = px1; py0 = py1;
            }
        }
    }

    // 5. Authentic Half-Life 2 Source VGUI Developer Console (~)
    if (hs.console_open) {
        const float cw = std::clamp(W * 0.46f, 520.0f, 820.0f);
        const float ch = std::clamp(H * 0.48f, 340.0f, 540.0f);
        const float cx = W * 0.055f;
        const float cy = H * 0.065f;

        // Classic HL2 Source VGUI dark olive-slate translucent panel + 1px bevels
        draw->draw_rect(draw->ctx, cx - 1.0f, cy - 1.0f, cw + 2.0f, ch + 2.0f, 0.46f, 0.50f, 0.44f, 0.78f, 2.0f);
        draw->draw_rect(draw->ctx, cx, cy, cw, ch, 0.18f, 0.20f, 0.17f, 0.92f, 2.0f);

        // Title bar ("Console" + [X] box)
        const float hdr_h = 28.0f;
        draw->draw_rect(draw->ctx, cx + 1.0f, cy + 1.0f, cw - 2.0f, hdr_h, 0.24f, 0.27f, 0.23f, 0.95f, 1.0f);
        draw_hl2_text(draw, cx + 10.0f, cy + 6.0f, "Console", 14.0f, VISE_TEXT_WEIGHT_BOLD,
                      0.86f, 0.88f, 0.82f, 0.98f, VISE_TEXT_ALIGN_LEFT);
        draw->draw_rect(draw->ctx, cx + cw - 24.0f, cy + 5.0f, 18.0f, 18.0f, 0.30f, 0.33f, 0.29f, 0.95f, 1.0f);
        draw_hl2_text(draw, cx + cw - 15.0f, cy + 6.0f, "X", 12.0f, VISE_TEXT_WEIGHT_BOLD,
                      0.82f, 0.84f, 0.78f, 0.95f, VISE_TEXT_ALIGN_CENTER);

        // Sunken scrollback log area
        const float pad   = 10.0f;
        const float inp_h = 28.0f;
        const float log_x = cx + pad;
        const float log_y = cy + hdr_h + 8.0f;
        const float log_w = cw - pad * 2.0f;
        const float log_h = ch - hdr_h - inp_h - 26.0f;
        draw->draw_rect(draw->ctx, log_x - 1.0f, log_y - 1.0f, log_w + 2.0f, log_h + 2.0f, 0.08f, 0.09f, 0.08f, 0.95f, 1.0f);
        draw->draw_rect(draw->ctx, log_x, log_y, log_w, log_h, 0.12f, 0.13f, 0.11f, 0.96f, 1.0f);

        const float line_h = 19.0f;
        int max_vis = std::min(hs.console_line_count, std::max(1, static_cast<int>((log_h - 10.0f) / line_h)));
        int start_i = std::max(0, hs.console_line_count - max_vis);
        for (int i = start_i; i < hs.console_line_count; ++i) {
            const char* ln = hs.console_lines[i];
            float ly = log_y + 6.0f + static_cast<float>(i - start_i) * line_h;
            bool is_cmd = (ln[0] == ']');
            bool is_err = (std::strncmp(ln, "Unknown", 7) == 0 || std::strncmp(ln, "Can't", 5) == 0);
            float lr = is_err ? 0.96f : (is_cmd ? 0.76f : 0.88f);
            float lg = is_err ? 0.56f : (is_cmd ? 0.82f : 0.90f);
            float lb = is_err ? 0.24f : (is_cmd ? 0.66f : 0.84f);
            draw_hl2_text(draw, log_x + 8.0f, ly, ln, 13.5f, VISE_TEXT_WEIGHT_REGULAR,
                          lr, lg, lb, 0.96f, VISE_TEXT_ALIGN_LEFT);
        }

        // Sunken command input box + classic beveled "Submit" button
        const float inp_y = log_y + log_h + 8.0f;
        const float btn_w = 78.0f;
        const float inp_w = log_w - btn_w - 8.0f;
        draw->draw_rect(draw->ctx, log_x - 1.0f, inp_y - 1.0f, inp_w + 2.0f, inp_h + 2.0f, 0.38f, 0.42f, 0.36f, 0.92f, 1.0f);
        draw->draw_rect(draw->ctx, log_x, inp_y, inp_w, inp_h, 0.10f, 0.11f, 0.09f, 0.98f, 1.0f);

        draw_hl2_text(draw, log_x + 7.0f, inp_y + 6.0f, hs.console_input, 14.0f, VISE_TEXT_WEIGHT_REGULAR,
                      0.94f, 0.96f, 0.90f, 0.98f, VISE_TEXT_ALIGN_LEFT);

        // Draw blinking vertical caret at exact Left/Right cursor position!
        if (std::fmod(hs.leech_time, 0.9f) < 0.48f) {
            int cur_idx = std::clamp(hs.console_cursor, 0, static_cast<int>(std::strlen(hs.console_input)));
            char prefix[104]{};
            std::memcpy(prefix, hs.console_input, static_cast<size_t>(cur_idx));
            prefix[cur_idx] = '\0';
            float caret_dx = static_cast<float>(cur_idx) * 7.6f;
            if (draw->size >= offsetof(vise_draw_api_v1, measure_text_px) + sizeof(void*) && draw->measure_text_px) {
                float mw = 0.0f, mh = 0.0f;
                draw->measure_text_px(draw->ctx, sv(prefix), 14.0f, VISE_TEXT_WEIGHT_REGULAR, &mw, &mh);
                caret_dx = mw;
            }
            float caret_x = std::min(log_x + 7.0f + caret_dx, log_x + inp_w - 4.0f);
            draw->draw_rect(draw->ctx, caret_x, inp_y + 5.0f, 1.5f, inp_h - 10.0f, 0.94f, 0.96f, 0.90f, 0.96f, 0.0f);
        }

        const float btn_x = log_x + inp_w + 8.0f;
        draw->draw_rect(draw->ctx, btn_x - 1.0f, inp_y - 1.0f, btn_w + 2.0f, inp_h + 2.0f, 0.44f, 0.48f, 0.42f, 0.90f, 1.0f);
        draw->draw_rect(draw->ctx, btn_x, inp_y, btn_w, inp_h, 0.25f, 0.28f, 0.24f, 0.95f, 1.0f);
        draw_hl2_text(draw, btn_x + btn_w * 0.5f, inp_y + 6.0f, "Submit", 13.5f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      0.88f, 0.90f, 0.84f, 0.96f, VISE_TEXT_ALIGN_CENTER);
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (g_host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto st = vise::fill_info(info, "GTA6-HL2-Mashup", "2.9.0", "qb9c");
        st != VISE_OK)
        return st;

    g_host = api;
    g_move.params.max_velocity = 4000.0f;
    open_shared_memory();

    if (const auto st = api.register_tick(on_tick, nullptr, &g_tick_handle); st != VISE_OK) {
        g_host = vise::Host(nullptr);
        return st;
    }
    if (host->register_hud && api.has_capability("overlay_draw")) {
        (void)host->register_hud(host->ctx, on_hud, nullptr, &g_hud_handle);
    }

    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.9.0 initialized");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host)
        return;

    uninstall_console_wndproc();
    {
        vise::game::NativeInvoker inv(g_host);
        if (g_console_prev_open) {
            (void)inv.invoke_void(vise::natives::PLAYER::SET_PLAYER_CONTROL, int32_t{0}, int32_t{1}, int32_t{0});
            g_console_prev_open = false;
        }
        if (std::fabs(g_host_timescale - 1.0f) > 0.01f) {
            vise::game::World(inv).reset_time_scale();
            g_host_timescale = 1.0f;
        }
        if (g_minimap_hidden) {
            set_gta_hud_visible(inv, true);
        }
    }
    if (vise_handle_valid(g_hud_handle) && host->unregister_hud) {
        (void)host->unregister_hud(host->ctx, g_hud_handle);
        g_hud_handle = {};
    }
    if (vise_handle_valid(g_tick_handle)) {
        (void)g_host.unregister_tick(g_tick_handle);
        g_tick_handle = {};
    }
    if (g_shm) {
        g_shm->host_flags = 0;
        UnmapViewOfFile(g_shm);
        g_shm = nullptr;
    }
    if (g_shm_handle) {
        CloseHandle(g_shm_handle);
        g_shm_handle = nullptr;
    }
    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.9.0 shutdown cleanly");
    g_host = vise::Host(nullptr);
}
