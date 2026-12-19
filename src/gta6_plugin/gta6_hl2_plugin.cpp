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
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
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
    bool        primary_auto;
};

// Exact Half-Life 2 6-bucket weapon layout!
static constexpr WeaponSpec kWeapons[G6HL2_WEP_COUNT] = {
    { G6HL2_WEP_CROWBAR,    0, 0, "CROWBAR",      "CROWBAR",   "MELEE",  0.36f, 0.40f, true  },
    { G6HL2_WEP_PHYSCANNON, 0, 1, "GRAVITY GUN",  "GRAV GUN",  "ENERGY", 0.35f, 0.25f, false },
    { G6HL2_WEP_PISTOL,     1, 0, "9MM PISTOL",   "9MM",       "18 / INF", 0.14f, 0.25f, false },
    { G6HL2_WEP_357,        1, 1, ".357 MAGNUM",  ".357 MAG",  "6 / INF",  0.65f, 0.40f, false },
    { G6HL2_WEP_SMG1,       2, 0, "SMG",          "SMG1",      "45 / INF", 0.08f, 0.90f, true  },
    { G6HL2_WEP_AR2,        2, 1, "PULSE RIFLE",  "AR2",       "30 / INF", 0.10f, 1.40f, true  },
    { G6HL2_WEP_SHOTGUN,    3, 0, "SHOTGUN",      "SHOTGUN",   "6 / INF",  0.62f, 0.95f, false },
    { G6HL2_WEP_CROSSBOW,   3, 1, "CROSSBOW",     "CROSSBOW",  "1 / INF",  1.15f, 0.25f, false },
    { G6HL2_WEP_FRAG,       4, 0, "FRAG GRENADE", "GRENADE",   "5 / INF",  1.10f, 1.10f, false },
    { G6HL2_WEP_RPG,        4, 1, "RPG LAUNCHER", "RPG",       "1 / INF",  1.40f, 0.25f, false },
    { G6HL2_WEP_BUGBAIT,    5, 0, "BUGBAIT",      "BUGBAIT",   "PHEROPOD", 0.85f, 0.60f, false },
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
bool   g_prev_i             = false;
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
float  g_hp_damage_flash    = 0.0f;
float  g_ammo_flash         = 0.0f;
int    g_clip_ammo[G6HL2_WEP_COUNT]    = { 0, 0, 18,  6,  45, 30,  6,  1, 5, 3, 0 };
int    g_clip_max[G6HL2_WEP_COUNT]     = { 0, 0, 18,  6,  45, 30,  6,  1, 5, 3, 0 };
int    g_reserve_ammo[G6HL2_WEP_COUNT] = { 0, 0, 150, 12, 225, 60, 30, 10, 0, 0, 0 };
int    g_alt_ammo[G6HL2_WEP_COUNT]     = { 0, 0, 0,   0,  3,   3,  0,  0, 0, 0, 0 };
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
    case joaat32("METAL_CHAINLINK_SMALL"):
    case joaat32("METAL_CHAINLINK_LARGE"):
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
    case joaat32("TWIGS"):
    case joaat32("WOODCHIPS"):
    case joaat32("BUSHES"):
    case joaat32("BUSHES_NOINST"):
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

    // Concrete / tarmac / asphalt / sidewalks
    case joaat32("CONCRETE"):
    case joaat32("CONCRETE_PAVEMENT"):
    case joaat32("CONCRETE_POTHOLE"):
    case joaat32("CONCRETE_DUSTY"):
    case joaat32("CONCRETE_WET"):
    case joaat32("TARMAC"):
    case joaat32("TARMAC_PAINTED"):
    case joaat32("TARMAC_POTHOLE"):
    case joaat32("TARMAC_WET"):
    case joaat32("ASPHALT"):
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

    // Grass / foliage / hay
    case joaat32("GRASS"):
    case joaat32("GRASS_LONG"):
    case joaat32("GRASS_SHORT"):
    case joaat32("HAY"):
    case joaat32("LEAVES"):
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

    // 3. Fallback when material hash is unknown/default
    if (vise::game::Interior(inv).from_entity(player_ped) != 0) {
        return G6HL2_SURF_TILE;
    }
    vise::game::Pathfind pf(inv);
    if (pf.is_point_on_road(pos_m)) {
        return G6HL2_SURF_CONCRETE;
    }
    if (pos_m.z < 5.5f) {
        return G6HL2_SURF_SAND;
    }
    return G6HL2_SURF_GRASS;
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
static void spawn_ped_blood(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::NativeHandle target_ped,
    vise::Vec3 hit_pos,
    vise::Vec3 dir)
{
    if (!g_checked_blood_wep) {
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
        w.punt_speed = g_super_gravgun ? 26.0f : 13.0f;
        w.punt_vz = 1.0f; w.kp = g_super_gravgun ? 13.5f : 10.5f; w.max_pull = 24.0f;
        return w;
    }
    if (!is_veh) {
        w.weight_cls = 0; w.mass_scale = 1.0f; w.hold_dist = 3.0f;
        w.punt_speed = g_super_gravgun ? 27.0f : 13.5f;
        w.punt_vz = 1.1f; w.kp = g_super_gravgun ? 13.5f : 10.5f; w.max_pull = 24.0f;
        return w;
    }
    int32_t vcls = inv.call<int32_t>(vise::natives::VEHICLE::GET_VEHICLE_CLASS, h);
    if (vcls == 14) {
        // Boats: scale accurately by actual 3D hull size (jetskis & small boats are light and effortless!)
        float ext = get_vehicle_max_extent(inv, h);
        if (ext < 4.8f) {
            w.weight_cls = 0; w.mass_scale = 0.92f; w.hold_dist = 3.8f;
            w.punt_speed = g_super_gravgun ? 21.0f : 10.5f;
            w.punt_vz = 1.3f; w.kp = g_super_gravgun ? 13.0f : 10.0f; w.max_pull = 22.0f;
        } else if (ext < 9.5f) {
            w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 0.90f : 0.65f; w.hold_dist = 5.0f;
            w.punt_speed = g_super_gravgun ? 18.0f : 8.2f;
            w.punt_vz = g_super_gravgun ? 2.1f : 1.1f;
            w.kp = g_super_gravgun ? 11.0f : 7.5f; w.max_pull = g_super_gravgun ? 22.0f : 15.0f;
        } else {
            w.weight_cls = g_super_gravgun ? 1 : 2;
            w.mass_scale = g_super_gravgun ? 0.55f : 0.14f; w.hold_dist = 8.2f;
            w.punt_speed = g_super_gravgun ? 13.5f : 0.0f;
            w.punt_vz = g_super_gravgun ? 1.8f : 0.0f;
            w.kp = g_super_gravgun ? 7.5f : 2.4f; w.max_pull = g_super_gravgun ? 16.0f : 6.0f;
        }
    } else if (vcls == 15 || vcls == 16 || vcls == 21) {
        // Planes, helicopters, trains: too heavy in Orange mode, liftable & throwable in Blue Super mode!
        w.weight_cls = g_super_gravgun ? 1 : 2;
        w.mass_scale = g_super_gravgun ? 0.55f : 0.12f;
        w.hold_dist  = 8.5f;
        w.punt_speed = g_super_gravgun ? 13.5f : 0.0f;
        w.punt_vz    = g_super_gravgun ? 1.8f : 0.0f;
        w.kp         = g_super_gravgun ? 7.5f : 2.4f;
        w.max_pull   = g_super_gravgun ? 16.0f : 6.0f;
    } else if (vcls == 10 || vcls == 11 || vcls == 12 || vcls == 17 || vcls == 19 || vcls == 20) {
        // Buses, trucks, vans: lighter and liftable cleanly (weight_cls = 1!)
        w.weight_cls = 1;
        w.mass_scale = g_super_gravgun ? 0.82f : 0.50f;
        w.hold_dist  = 6.2f;
        w.punt_speed = g_super_gravgun ? 15.0f : 6.8f;
        w.punt_vz    = g_super_gravgun ? 1.8f : 1.0f;
        w.kp         = g_super_gravgun ? 10.0f : 6.2f;
        w.max_pull   = g_super_gravgun ? 22.0f : 14.0f;
    } else if (vcls == 8 || vcls == 13) {
        w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 1.0f : 0.75f; w.hold_dist = 4.0f;
        w.punt_speed = g_super_gravgun ? 21.0f : 10.5f;
        w.punt_vz = 1.3f; w.kp = g_super_gravgun ? 12.0f : 9.0f; w.max_pull = 24.0f;
    } else {
        // Cars / SUVs / police: grounded, natural HL2 Gravity Gun launch (not orbital!)
        w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 0.90f : 0.55f; w.hold_dist = 5.4f;
        w.punt_speed = g_super_gravgun ? 18.0f : 7.8f;
        w.punt_vz = g_super_gravgun ? 2.1f : 1.1f;
        w.kp = g_super_gravgun ? 11.0f : 7.0f; w.max_pull = g_super_gravgun ? 24.0f : 15.0f;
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
            v.z += g_held_punt_vz; // Aim-accurate throw (peds fly straight to crosshair, cars/planes obey weight!)
            if (g_held_is_ped && !vise::game::Ragdoll(inv).is_ragdoll(g_held_entity)) {
                force_ped_ragdoll_for_gravgun(inv, g_held_entity, player_ped, 3500, 7000);
            }
            ent.set_velocity(v);
            // Offset invisible kinetic torque impulse + smooth mid-air spin for thrown cars & objects/props!
            vise::Vec3 side = vec_norm({punt_dir.y, -punt_dir.x, 0.0f});
            if (g_held_is_vehicle) {
                vise::Vec3 torque_pt = vec_add(cur, vec_add(vec_scale(side, 1.35f), {0.0f, 0.0f, -0.55f}));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, torque_pt, vise::game::ExplosionTag::DirAir,
                    g_super_gravgun ? 0.22f : 0.14f, false, true, 0.10f);
                if (wcls < 2) add_thrown_spin(inv, g_held_entity, true);
            } else if (!g_held_is_ped && wcls < 2) {
                vise::Vec3 torque_pt = vec_add(cur, vec_add(vec_scale(side, 0.45f), {0.0f, 0.0f, -0.25f}));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, torque_pt, vise::game::ExplosionTag::DirAir,
                    0.14f, false, true, 0.08f);
                add_thrown_spin(inv, g_held_entity, false);
            } else if (wcls < 2) {
                vise::Vec3 blast_pos = vec_sub(cur, vec_scale(punt_dir, 0.75f));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, blast_pos, vise::game::ExplosionTag::DirAir,
                    0.16f, false, true, 0.10f);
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

static void confirm_pending_weapon(vise::game::NativeInvoker inv, vise::NativeHandle player_ped, vise::game::Camera& cam) {
    g_menu_open = false;
    g_menu_timeout = 0.0f;
    int idx = (g_pending_weapon % G6HL2_WEP_COUNT + G6HL2_WEP_COUNT) % G6HL2_WEP_COUNT;
    if (g_held_entity.valid() && idx != g_current_weapon) {
        release_gravgun_entity(inv, player_ped, false, {});
    }
    if (idx != g_current_weapon) {
        disable_crossbow_zoom(cam);
    }
    g_current_weapon = idx;
    g_sent_initial_weapon = true;
    push_bridge_cmd(G6HL2_CMD_HL2_CONFIRM_WEAPON, idx, 0);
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
        // 1. Shoot-through-glass check! Check if the bullet ray passes through cabin occupants (driver + passengers)
        bool hit_occupant = false;
        for (int32_t seat = -1; seat <= 3; ++seat) {
            vise::NativeHandle occ = inv.call<vise::NativeHandle>(vise::natives::VEHICLE::GET_PED_IN_VEHICLE_SEAT, target, seat);
            if (!occ.valid() || vise::game::handles_equal(occ, player_ped)) continue;
            vise::game::Entity oe(inv, occ);
            if (!oe.exists() || oe.is_entity_dead()) continue;
            vise::Vec3 opos = oe.coords();
            opos.z += 0.38f; // Head / upper torso inside cabin window
            vise::Vec3 to_occ = vec_sub(opos, origin);
            float proj = vec_dot(to_occ, dir);
            if (proj > 0.3f && proj < 90.0f) {
                vise::Vec3 closest = vec_add(origin, vec_scale(dir, proj));
                float perp = vec_len(vec_sub(opos, closest));
                if (perp < 0.52f) {
                    g_hitmarker_t = 0.13f;
                    int hp = oe.health();
                    int mhp = oe.max_health();
                    float sc = (mhp > 110) ? (static_cast<float>(mhp) / 100.0f) : 1.0f;
                    int sd = std::max(1, static_cast<int>(std::round(damage * sc * 1.15f)));
                    oe.set_health(std::max(0, hp - sd), player_ped, true, false);
                    hit_occupant = true;
                    break;
                }
            }
        }
        if (hit_occupant) return;

        // 2. Realistic ZONAL vehicle damage!
        //    Doors/sides NEVER blow up the hood/engine! Only sustained shots directly into the front hood damage the engine!
        g_hitmarker_t = 0.11f;
        vise::Vec3 vc = veh.coords();
        vise::Vec3 vrot = veh.rotation_rad();
        vise::Vec3 vfwd = vise::game::rot_rad_to_forward(vrot);
        vise::Vec3 rel = vec_sub(hit_pos, vc);
        float local_fwd = vec_dot(rel, vfwd);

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

static void consume_clip_ammo(int wep, int count = 1) {
    if (wep < 0 || wep >= G6HL2_WEP_COUNT || g_clip_max[wep] <= 0) return;
    g_clip_ammo[wep] = std::max(0, g_clip_ammo[wep] - count);
    g_ammo_flash = 1.0f;
    if (g_clip_ammo[wep] == 0) {
        g_clip_ammo[wep] = g_clip_max[wep];
    }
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
    g_pri_cd = kWeapons[g_current_weapon].primary_cooldown;
    if (g_clip_max[g_current_weapon] > 0) consume_clip_ammo(g_current_weapon, 1);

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
                    if (ent.exists()) {
                        vise::Vec3 v = vec_add(ent.get_velocity(), vec_scale(cam_fwd, wi.punt_speed * 0.55f));
                        v.z += wi.punt_vz * 0.70f;
                        ent.set_velocity(v);
                    }
                } else {
                    damage_and_knock_entity(inv, player_ped, hit->entity, cam_pos, hit->coords, cam_fwd, 22, wi.punt_speed * 0.55f, true);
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
        // Auto weapons hold +attack in hl2.exe cleanly (zero cfg spam -> zero shooting lag!)
        if (!g_auto_fire_held) {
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
        if (!g_auto_fire_held) {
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
            vec_scale(cam_fwd, 30.0f),
            0.0f, 8.0f, 0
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

        int self_dmg = std::max(5, static_cast<int>(std::round((20.0f * static_cast<float>(max_hp) / 100.0f) * boost_falloff)));
        int new_hp = std::max(0, pre_hp - self_dmg);
        p_ent.set_health(new_hp, player_ped, false, false);
        int hud_hp = std::clamp(static_cast<int>(std::round(static_cast<float>(new_hp) * 100.0f / static_cast<float>(max_hp))), 1, 100);
        g_last_synced_hp = hud_hp;
        g_hp_damage_flash = 1.0f;
        push_bridge_cmd(G6HL2_CMD_SYNC_HEALTH, hud_hp, 0);
        push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_PAIN, 0);
        g_pain_sfx_cd = 0.50f;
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
        } else if (p.kind == ProjKind::RpgRocket && g_rpg_laser_on && has_laser_target) {
            vise::Vec3 to_target = vec_sub(laser_target, p.pos);
            if (vec_len(to_target) > 0.6f) {
                vise::Vec3 desired = vec_scale(vec_norm(to_target), 32.0f);
                float steer = std::clamp(dt * 7.5f, 0.0f, 1.0f);
                p.vel = vec_scale(vec_norm(vec_add(vec_scale(p.vel, 1.0f - steer), vec_scale(desired, steer))), 32.0f);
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
                        // Authentic HL2 Crossbow rebar knockback + wall pinning!
                        vise::game::Entity pe(inv, hit->entity);
                        if (pe.exists()) {
                            pe.set_health(0, player_ped, true, false);
                            if (!vise::game::Ragdoll(inv).is_ragdoll(hit->entity)) {
                                force_ped_ragdoll_for_gravgun(inv, hit->entity, player_ped, 8000, 16000);
                            }
                            vise::Vec3 launch = vec_scale(bdir, 22.0f);
                            launch.z += 2.2f;
                            pe.set_velocity(launch);
                            vise::Vec3 kick_pt = vec_sub(hit->coords, vec_scale(bdir, 0.55f));
                            fire.add_owned_explosion(player_ped, kick_pt, vise::game::ExplosionTag::DirAir, 0.45f, false, true, 0.08f);
                            if (g_pinned_peds.size() >= 8) g_pinned_peds.erase(g_pinned_peds.begin());
                            g_pinned_peds.push_back({hit->entity, bdir, hit->coords, 0.0f, 16.0f, false});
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
            if (p.kind == ProjKind::FragGrenade) {
                // Record 8-point curved 3D history for authentic long HL2 crimson grenade trail!
                p.trail_cd -= dt;
                if (p.trail_len == 0 || p.trail_cd <= 0.0f) {
                    p.trail_cd = 0.032f;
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

            // Perspective distance & real world wall-occlusion check (hides cleanly behind GTA VI buildings!)
            float dist = vec_len(vec_sub(p.pos, cam_pos));
            p.cam_dist = std::max(dist, 0.5f);
            auto sp = hud.screen_position_from_world(p.pos);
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
                // Project longer glowing red trail tail for Frag Grenade (2.2m) & exhaust for RPG/Crossbow
                float tail_len = (p.kind == ProjKind::FragGrenade) ? 2.2f
                    : ((p.kind == ProjKind::RpgRocket || p.kind == ProjKind::CrossbowBolt) ? 1.4f : 0.45f);
                vise::Vec3 tail_w = vec_sub(p.pos, vec_scale(vec_norm(p.vel), tail_len));
                auto tp = hud.screen_position_from_world(tail_w);
                if (tp.has_value()) {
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
    const bool fg = (game_hwnd != nullptr && GetForegroundWindow() == game_hwnd);

    // Hotkey toggles
    bool f3 = fg && key_down(VK_F3);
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

    bool f2 = fg && key_down(VK_F2);
    if (f2 && !g_prev_f2 && g_hl2_active) {
        int next_mode = (static_cast<int>(g_move.params.mode) + 1) % static_cast<int>(g6hl2::MoveMode::Count);
        g_move.params.set_mode(static_cast<g6hl2::MoveMode>(next_mode));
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
    bool nkey = fg && key_down('N');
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
    bool gkey = fg && key_down('G');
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

    // I key: Classic Half-Life 2 `impulse 101` (full health + all weapons & ammo!)
    bool ikey = fg && key_down('I');
    if (ikey && !g_prev_i && g_hl2_active && ped.valid() && ped.exists()) {
        int max_hp = std::max(100, ped.max_health());
        ped.set_health(max_hp, {}, false, false);
        g_last_synced_hp = 100;
        for (int wi = 0; wi < G6HL2_WEP_COUNT; ++wi) {
            g_clip_ammo[wi] = g_clip_max[wi];
        }
        g_reserve_ammo[G6HL2_WEP_PISTOL]   = 150;
        g_reserve_ammo[G6HL2_WEP_357]      = 12;
        g_reserve_ammo[G6HL2_WEP_SMG1]     = 225;
        g_reserve_ammo[G6HL2_WEP_AR2]      = 60;
        g_reserve_ammo[G6HL2_WEP_SHOTGUN]  = 30;
        g_reserve_ammo[G6HL2_WEP_CROSSBOW] = 10;
        g_alt_ammo[G6HL2_WEP_SMG1]         = 3;
        g_alt_ammo[G6HL2_WEP_AR2]          = 3;
        push_bridge_cmd(G6HL2_CMD_IMPULSE_101, 0, 0);
        show_banner("IMPULSE 101", 1.6f);
    }
    g_prev_i = ikey;

    // F key: ONLY yield to GTA VI vehicle-entry when a vehicle is ACTUALLY within 4.5m (zero camera/stop glitch on open road!)
    bool fkey = fg && key_down('F');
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
    if (g_ammo_flash > 0.0f)         g_ammo_flash         = std::max(0.0f, g_ammo_flash - dt * 3.0f);
    if (g_ragdoll_recheck_cd > 0.0f) g_ragdoll_recheck_cd = std::max(0.0f, g_ragdoll_recheck_cd - dt);
    if (g_menu_open) {
        g_menu_timeout -= dt;
        if (g_menu_timeout <= 0.0f) {
            g_menu_open = false;
            push_bridge_cmd(G6HL2_CMD_HL2_CANCEL_MENU, 0, 0);
        }
    }
    if (g_pri_cd > 0.0f)      g_pri_cd      = std::max(0.0f, g_pri_cd - dt);
    if (g_sec_cd > 0.0f)      g_sec_cd      = std::max(0.0f, g_sec_cd - dt);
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
        const bool shield_on = (g_alttab_grace_t > 0.0f || g_blast_shield_t > 0.0f);
        ped.freeze_entity_position(false);
        player.set_invincible(shield_on);
        ped.set_invincible(shield_on);
        ped.set_visible(false);
        if (!g_law_init_done) {
            g_law_init_done = true;
            vise::game::Law law(inv);
            law.set_all_law_ignore_ped(ped.handle(), false);
            law.set_all_police_ignore_ped(ped.handle(), false);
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
            if (g_last_synced_hp > 0 && gta_hp < g_last_synced_hp && g_pain_sfx_cd <= 0.0f) {
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_PAIN, 0);
                g_pain_sfx_cd = 0.55f;
            }
            g_last_synced_hp = gta_hp;
            push_bridge_cmd(G6HL2_CMD_SYNC_HEALTH, gta_hp, 0);
        }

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
            bool kd = key_down('1' + b);
            if (kd && !g_prev_bkt[b]) {
                open_hl2_bucket_menu(b);
            }
            g_prev_bkt[b] = kd;
        }
        if (g_shm) {
            int32_t wnow = g_shm->wheel_steps;
            int32_t wdiff = wnow - g_last_wheel;
            g_last_wheel = wnow;
            if (wdiff != 0) {
                scroll_hl2_weapon_menu(wdiff);
            }
        }
        bool pgup = key_down(VK_PRIOR), pgdn = key_down(VK_NEXT);
        bool lbr  = key_down(VK_OEM_4), rbr  = key_down(VK_OEM_6);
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
        if (g_noclip) {
            float fm = (key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f);
            float sm = (key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f);
            float um = (key_down(VK_SPACE) ? 1.0f : 0.0f) - (key_down(VK_CONTROL) ? 1.0f : 0.0f);
            float fly_spd = key_down(VK_LSHIFT) ? 45.0f : (key_down(VK_MENU) ? 6.0f : 16.0f);

            vise::Vec3 wish = vec_add(vec_add(vec_scale(cam_fwd, fm), vec_scale(cam_right, sm)), {0.0f, 0.0f, um});
            if (vec_len(wish) > 1e-4f) wish = vec_scale(vec_norm(wish), fly_spd);

            if (!g_move.state.initialized) {
                auto cp = ped.coords();
                g_move.reset({cp.x, cp.y, cp.z}, {}, false);
            }
            float accel = std::clamp(dt * 10.0f, 0.0f, 1.0f);
            float cur_vx = g_move.state.velocity_hu.x * g6hl2::kHuToMeters;
            float cur_vy = g_move.state.velocity_hu.y * g6hl2::kHuToMeters;
            float cur_vz = g_move.state.velocity_hu.z * g6hl2::kHuToMeters;
            cur_vx += (wish.x - cur_vx) * accel;
            cur_vy += (wish.y - cur_vy) * accel;
            cur_vz += (wish.z - cur_vz) * accel;

            g_move.state.velocity_hu = {cur_vx * g6hl2::kMetersToHu, cur_vy * g6hl2::kMetersToHu, cur_vz * g6hl2::kMetersToHu};
            g_move.state.pos_m.x += cur_vx * dt;
            g_move.state.pos_m.y += cur_vy * dt;
            g_move.state.pos_m.z += cur_vz * dt;

            ped.freeze_entity_position(false);
            ped.set_entity_collision(false, true);
            ped.set_has_gravity(false);
            ped.set_coords({g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}, false, false, false, 0.0f);
            ped.set_velocity({cur_vx, cur_vy, cur_vz});
            ped.set_heading_rad(cam_rot.z);
        } else if ((!swimming || water_skimming) && !climbing && !door_busy) {
            vise::Vec3 cur_pos = ped.coords();
            bool space = key_down(VK_SPACE);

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
            mi.forward_move = (key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f);
            mi.side_move    = (key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f);
            mi.jump_held    = space;
            mi.jump_pressed = space && !g_prev_space;
            mi.sprint_held  = (g_move.params.mode != g6hl2::MoveMode::HL1Won) && key_down(VK_LSHIFT);
            mi.duck_held    = key_down(VK_CONTROL);
            mi.walk_held    = key_down(VK_MENU);
            mi.view_forward = {cam_fwd.x, cam_fwd.y, 0.0f};
            mi.view_right   = {cam_right.x, cam_right.y, 0.0f};
            g_prev_space    = space;

            if (mi.duck_held) host_flags |= G6HL2_HOST_FLAG_CROUCHING;

            GtaCollisionCtx col_ctx{&world, ped.handle()};
            g6hl2::WorldCollision col{gta_move_raycast, gta_move_ground_z, &col_ctx};

            auto new_vel = g_move.step({cur_pos.x, cur_pos.y, cur_pos.z}, mi, dt, col);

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
                if (g_prev_air_vz < -460.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_FALL_PAIN, 0);
                } else if (g_prev_air_vz < -90.0f) {
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_LAND, static_cast<int32_t>(g_cur_surface));
                }
                g_step_dist_hu = 0.0f;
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
            ped.set_velocity(world_vel);
            ped.set_heading_rad(cam_rot.z);

            // Lightweight proactive collision prefetch ahead of player at very high speeds
            if (g_move.horiz_speed_hu() > 550.0f && ((g_stream_tick++ % 10) == 0)) {
                vise::game::Streaming strm(inv);
                vise::Vec3 vdir = vec_norm({world_vel.x, world_vel.y, 0.0f});
                strm.request_collision_at_coord(vec_add({new_pos.x, new_pos.y, new_pos.z}, vec_scale(vdir, 45.0f)));
            }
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

        // 6b. HL2 +use (E key) Light Object Carrying + Controlled HL2 Prop-Climb (zero spinning, weapon holstered!)
        if (g_e_held_obj.valid()) {
            vise::game::Entity oe(inv, g_e_held_obj);
            if (!oe.exists() || vise::game::handles_equal(g_e_held_obj, g_held_entity)) {
                g_e_held_obj = {};
            } else {
                vise::Vec3 cur = oe.coords();
                const bool standing_on_it = g_have_ground_ent && vise::game::handles_equal(g_ground_ent, g_e_held_obj);
                if (standing_on_it) {
                    // Authentic HL2 Prop-Climb: smoothly lift prop + player upward instead of launching to orbit!
                    oe.set_has_gravity(false);
                    float climb_vz = key_down(VK_SPACE) ? 4.6f : (cam_fwd.z > 0.15f ? 3.2f : 1.4f);
                    oe.set_velocity({cam_fwd.x * 1.5f, cam_fwd.y * 1.5f, climb_vz});
                    g_move.state.pos_m.z += climb_vz * dt * 0.85f;
                    g_move.state.velocity_hu.z = std::max(g_move.state.velocity_hu.z, climb_vz * g6hl2::kMetersToHu * 0.5f);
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

        // 8. E-Key (+use) Thrown Grenade Pickup / Drop / Throw + Weapon Firing Inputs
        bool lmb  = key_down(VK_LBUTTON);
        bool rmb  = key_down(VK_RBUTTON);
        bool rkey = key_down('R');
        bool ekey = key_down('E');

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
                    add_thrown_spin(inv, g_e_held_obj, false);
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
                if (g_clip_max[g_current_weapon] > 0) {
                    g_clip_ammo[g_current_weapon] = g_clip_max[g_current_weapon];
                    g_ammo_flash = 1.0f;
                }
                push_bridge_cmd(G6HL2_CMD_RELOAD, 0, 0);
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
                    // Attribute thrown-vehicle crash noise to player_ped so nearby cops immediately notice you!
                    fire.add_owned_explosion(ped.handle(), se.coords(), vise::game::ExplosionTag::DirAir, 0.0f, true, true, 0.0f);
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

        // Authentic HL2 Crossbow wall-pinning for shot NPCs!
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
                if (it->timer > 1.4f) {
                    it = g_pinned_peds.erase(it);
                    continue;
                }
                vise::Vec3 cur = pe.coords();
                auto wh = world.raycast(cur, vec_add(cur, vec_scale(it->bolt_dir, 1.45f)), -1, it->ped, 4);
                if (wh.has_value() && wh->hit && std::fabs(wh->normal.z) < 0.65f &&
                    (!wh->entity.valid() || !vise::game::handles_equal(wh->entity, ped.handle()))) {
                    it->pinned  = true;
                    it->pin_pos = vec_add(wh->coords, vec_scale(wh->normal, 0.22f));
                    pe.set_has_gravity(false);
                    pe.set_velocity({0.0f, 0.0f, 0.0f});
                    pe.set_coords(it->pin_pos, false, false, false, 0.0f);
                    (void)inv.invoke_void(vise::natives::GRAPHICS::_ADD_BLOOD_POOL_AT_COORDS, wh->coords);
                    push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(G6HL2_SURF_METAL));
                }
            } else {
                pe.set_has_gravity(false);
                pe.set_velocity({0.0f, 0.0f, 0.0f});
                pe.set_coords(it->pin_pos, false, false, false, 0.0f);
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

        // Publish continuous live [0..1] distance-attenuated volume for flying HL2 RPG rocket engine!
        float rpg_vol = 0.0f;
        if (!is_paused) {
            vise::Vec3 lpos = cam.coords();
            for (const auto& p : g_projectiles) {
                if (p.kind == ProjKind::RpgRocket) {
                    float d = vec_len(vec_sub(p.pos, lpos));
                    float v = std::clamp(1.0f / (1.0f + d * 0.055f), 0.06f, 1.0f);
                    rpg_vol = std::max(rpg_vol, v);
                }
            }
        }
        g_shm->rpg_rocket_vol = rpg_vol;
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
    if (can_control) {
        vise::Vec3 cp = cam.coords();
        for (const auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade && !p.held_by_e && !p.on_ground && p.trail_len >= 2 && hs.frag_trail_count < 4) {
                auto& ft = hs.frag_trails[hs.frag_trail_count];
                ft.pts = 0;
                ft.dist = p.cam_dist;
                for (int ti = 0; ti < p.trail_len; ++ti) {
                    auto sp = hud.screen_position_from_world(p.trail[ti]);
                    if (sp.has_value() && sp->x >= -0.2f && sp->x <= 1.2f && sp->y >= -0.2f && sp->y <= 1.2f) {
                        ft.x[ft.pts] = sp->x;
                        ft.y[ft.pts] = sp->y;
                        ft.pts++;
                    }
                }
                if (ft.pts >= 2) hs.frag_trail_count++;
            }
        }
        for (const auto& pp : g_pinned_peds) {
            if (!pp.pinned || hs.pinned_bolt_count >= 8) continue;
            float dist = vec_len(vec_sub(pp.pin_pos, cp));
            if (dist < 0.4f || dist > 60.0f) continue;
            auto sp0 = hud.screen_position_from_world(vec_add(pp.pin_pos, vec_scale(pp.bolt_dir, 0.25f)));
            auto sp1 = hud.screen_position_from_world(vec_sub(pp.pin_pos, vec_scale(pp.bolt_dir, 0.65f)));
            if (sp0.has_value() && sp1.has_value() && sp0->x >= 0.0f && sp0->x <= 1.0f && sp0->y >= 0.0f && sp0->y <= 1.0f) {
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
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (g_host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto st = vise::fill_info(info, "GTA6-HL2-Mashup", "2.6.0", "qb9c");
        st != VISE_OK)
        return st;

    g_host = api;
    open_shared_memory();

    if (const auto st = api.register_tick(on_tick, nullptr, &g_tick_handle); st != VISE_OK) {
        g_host = vise::Host(nullptr);
        return st;
    }
    if (host->register_hud && api.has_capability("overlay_draw")) {
        (void)host->register_hud(host->ctx, on_hud, nullptr, &g_hud_handle);
    }

    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.6.0 initialized");
    return VISE_OK;
}

VISE_PLUGIN_SHUTDOWN(const vise_host_api_v1* host) {
    if (g_host.get() != host)
        return;

    if (g_minimap_hidden) {
        vise::game::NativeInvoker inv(g_host);
        set_gta_hud_visible(inv, true);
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
    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.6.0 shutdown cleanly");
    g_host = vise::Host(nullptr);
}
