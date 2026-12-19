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

struct HudSnapshot {
    bool  active;
    bool  bridge_connected;
    bool  classic_bhop;
    bool  noclip;
    bool  rpg_laser_on;
    float rpg_laser_x;
    float rpg_laser_y;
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

    // Real HL2 Developer Console (~) + cl_showpos overlay state
    bool  console_open;
    bool  showpos;
    float pos_x, pos_y, pos_z;
    float ang_pitch, ang_yaw;
    int   con_line_count;
    char  con_lines[16][96];
    char  con_input[96];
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
bool   g_rpg_laser_on       = true;
bool   g_crossbow_zoomed    = false;
int32_t g_fp_cam            = 0;
float  g_hl2_fov            = 90.0f;
float  g_fp_yaw             = 0.0f;
float  g_fp_pitch           = 0.0f;
bool   g_fp_rot_init        = false;
float  g_mouse_sens         = 2.2f; // Standard Source m_yaw 0.022 * sensitivity 2.2 (change via console 'sensitivity')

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
std::vector<BulletDecal>   g_decals;
std::vector<DissolvingPed> g_dissolving;

// Authentic Half-Life 2 Developer Console (~) state
bool                     g_console_open   = false;
bool                     g_sv_cheats      = false;
bool                     g_god_mode       = false;
bool                     g_notarget_mode  = false;
bool                     g_cl_showpos     = false;
float                    g_host_timescale = 1.0f;
std::string              g_con_input;
std::vector<std::string> g_con_log;
std::vector<std::string> g_con_history;
int                      g_con_hist_idx   = -1;
bool                     g_prev_tilde     = false;
bool                     g_prev_vk[256]{};

static void show_banner(const char* text, float seconds = 2.2f);
static void push_bridge_cmd(g6hl2_cmd_type_t type, int32_t arg0 = 0, int32_t arg1 = 0);
static HWND get_own_game_hwnd();

static void con_print(const std::string& line) {
    if (g_con_log.size() >= 64) g_con_log.erase(g_con_log.begin());
    g_con_log.push_back(line);
}

static void con_init_once() {
    static bool done = false;
    if (done) return;
    done = true;
    con_print("Half-Life 2 Developer Console (type 'help' for commands)");
    con_print("sv_cheats is 0. Type 'sv_cheats 1' to enable cheat commands.");
}

static void execute_console_command(
    const std::string& raw,
    vise::game::NativeInvoker inv,
    vise::game::Player& player,
    vise::game::Ped& ped,
    vise::game::World& world)
{
    std::string s = raw;
    while (!s.empty() && s.front() == ' ') s.erase(s.begin());
    while (!s.empty() && s.back() == ' ')  s.pop_back();
    if (s.empty()) return;

    con_print("] " + s);
    g_con_history.push_back(s);
    g_con_hist_idx = -1;

    // Split command and optional argument
    std::string cmd, arg;
    size_t sp = s.find(' ');
    if (sp == std::string::npos) {
        cmd = s;
    } else {
        cmd = s.substr(0, sp);
        arg = s.substr(sp + 1);
        while (!arg.empty() && arg.front() == ' ') arg.erase(arg.begin());
    }
    for (char& c : cmd) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }

    auto require_cheats = [&](const char* name) -> bool {
        if (!g_sv_cheats) {
            con_print(std::string("Can't use cheat command ") + name + " unless sv_cheats is set to 1.");
            return false;
        }
        return true;
    };

    char buf[128];
    if (cmd == "help") {
        con_print("Commands: sv_cheats, sv_gravity, host_timescale, noclip, god, notarget,");
        con_print("  impulse 101, cl_showpos, fov, sensitivity, viewmodel_fov,");
        con_print("  sv_airaccelerate, sv_accelerate, sv_friction, sv_maxvelocity, kill, clear");
    } else if (cmd == "clear") {
        g_con_log.clear();
    } else if (cmd == "sv_cheats") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_cheats\" = \"%d\"", g_sv_cheats ? 1 : 0);
            con_print(buf);
        } else {
            g_sv_cheats = (std::atoi(arg.c_str()) != 0);
            std::snprintf(buf, sizeof(buf), "sv_cheats changed to %d", g_sv_cheats ? 1 : 0);
            con_print(buf);
        }
    } else if (cmd == "sv_gravity") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_gravity\" = \"%.1f\"", g_move.params.gravity);
            con_print(buf);
        } else {
            float v = std::clamp(static_cast<float>(std::atof(arg.c_str())), 10.0f, 4000.0f);
            g_move.params.gravity = v;
            std::snprintf(buf, sizeof(buf), "sv_gravity = %.1f", v);
            con_print(buf);
        }
    } else if (cmd == "host_timescale") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"host_timescale\" = \"%.2f\"", g_host_timescale);
            con_print(buf);
        } else if (require_cheats("host_timescale")) {
            float v = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.1f, 3.0f);
            g_host_timescale = v;
            if (std::fabs(v - 1.0f) < 0.01f) {
                world.reset_time_scale();
                g_host_timescale = 1.0f;
            } else {
                world.set_time_scale(v, true);
            }
            std::snprintf(buf, sizeof(buf), "host_timescale = %.2f", g_host_timescale);
            con_print(buf);
        }
    } else if (cmd == "noclip") {
        if (require_cheats("noclip") && ped.valid() && ped.exists()) {
            g_noclip = !g_noclip;
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_NOCLIP, 0);
            if (g_noclip) {
                ped.set_entity_collision(false, true);
                ped.set_has_gravity(false);
                con_print("noclip ON");
                show_banner("NOCLIP ON", 1.5f);
            } else {
                ped.set_entity_collision(true, true);
                g6hl2::Vec3f exit_vel_m = {
                    g_move.state.velocity_hu.x * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.y * g6hl2::kHuToMeters,
                    g_move.state.velocity_hu.z * g6hl2::kHuToMeters
                };
                auto p = ped.coords();
                g_move.reset({p.x, p.y, p.z}, exit_vel_m, false);
                con_print("noclip OFF");
                show_banner("NOCLIP OFF", 1.2f);
            }
        }
    } else if (cmd == "god") {
        if (require_cheats("god")) {
            g_god_mode = !g_god_mode;
            player.set_invincible(g_god_mode);
            con_print(g_god_mode ? "godmode ON" : "godmode OFF");
        }
    } else if (cmd == "notarget") {
        if (require_cheats("notarget")) {
            g_notarget_mode = !g_notarget_mode;
            player.set_police_ignore(g_notarget_mode);
            player.set_everyone_ignore(g_notarget_mode);
            if (g_notarget_mode) player.clear_wanted_level();
            con_print(g_notarget_mode ? "notarget ON" : "notarget OFF");
        }
    } else if (cmd == "impulse") {
        if (arg == "101" && require_cheats("impulse 101")) {
            player.heal();
            push_bridge_cmd(G6HL2_CMD_IMPULSE_101, 0, 0);
            con_print("HEV Suit & all weapons granted.");
        } else {
            con_print("Usage: impulse 101");
        }
    } else if (cmd == "cl_showpos") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"cl_showpos\" = \"%d\"", g_cl_showpos ? 1 : 0);
            con_print(buf);
        } else {
            g_cl_showpos = (std::atoi(arg.c_str()) != 0);
            std::snprintf(buf, sizeof(buf), "cl_showpos = %d", g_cl_showpos ? 1 : 0);
            con_print(buf);
        }
    } else if (cmd == "sv_airaccelerate") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_airaccelerate\" = \"%.1f\"", g_move.params.air_accelerate);
            con_print(buf);
        } else {
            g_move.params.air_accelerate = std::clamp(static_cast<float>(std::atof(arg.c_str())), 1.0f, 1000.0f);
            std::snprintf(buf, sizeof(buf), "sv_airaccelerate = %.1f", g_move.params.air_accelerate);
            con_print(buf);
        }
    } else if (cmd == "sv_accelerate") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_accelerate\" = \"%.1f\"", g_move.params.accelerate);
            con_print(buf);
        } else {
            g_move.params.accelerate = std::clamp(static_cast<float>(std::atof(arg.c_str())), 1.0f, 100.0f);
            std::snprintf(buf, sizeof(buf), "sv_accelerate = %.1f", g_move.params.accelerate);
            con_print(buf);
        }
    } else if (cmd == "sv_friction") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_friction\" = \"%.1f\"", g_move.params.friction);
            con_print(buf);
        } else {
            g_move.params.friction = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.0f, 20.0f);
            std::snprintf(buf, sizeof(buf), "sv_friction = %.1f", g_move.params.friction);
            con_print(buf);
        }
    } else if (cmd == "sv_maxvelocity") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sv_maxvelocity\" = \"%.0f\"", g_move.params.max_velocity);
            con_print(buf);
        } else {
            g_move.params.max_velocity = std::clamp(static_cast<float>(std::atof(arg.c_str())), 200.0f, 6000.0f);
            std::snprintf(buf, sizeof(buf), "sv_maxvelocity = %.0f", g_move.params.max_velocity);
            con_print(buf);
        }
    } else if (cmd == "hl2_normspeed") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"hl2_normspeed\" = \"%.1f\"", g_move.params.norm_speed);
            con_print(buf);
        } else {
            g_move.params.norm_speed = std::clamp(static_cast<float>(std::atof(arg.c_str())), 50.0f, 1000.0f);
            std::snprintf(buf, sizeof(buf), "hl2_normspeed = %.1f", g_move.params.norm_speed);
            con_print(buf);
        }
    } else if (cmd == "hl2_sprintspeed") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"hl2_sprintspeed\" = \"%.1f\"", g_move.params.sprint_speed);
            con_print(buf);
        } else {
            g_move.params.sprint_speed = std::clamp(static_cast<float>(std::atof(arg.c_str())), 100.0f, 1500.0f);
            std::snprintf(buf, sizeof(buf), "hl2_sprintspeed = %.1f", g_move.params.sprint_speed);
            con_print(buf);
        }
    } else if (cmd == "viewmodel_fov") {
        if (arg.empty()) {
            con_print("Usage: viewmodel_fov <40..100>");
        } else {
            int fov = std::clamp(std::atoi(arg.c_str()), 40, 100);
            push_bridge_cmd(G6HL2_CMD_VIEWMODEL_FOV, fov, 0);
            std::snprintf(buf, sizeof(buf), "viewmodel_fov = %d", fov);
            con_print(buf);
        }
    } else if (cmd == "fov") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"fov\" = \"%.0f\"", g_hl2_fov);
            con_print(buf);
        } else {
            g_hl2_fov = std::clamp(static_cast<float>(std::atof(arg.c_str())), 60.0f, 120.0f);
            std::snprintf(buf, sizeof(buf), "fov = %.0f", g_hl2_fov);
            con_print(buf);
        }
    } else if (cmd == "sensitivity") {
        if (arg.empty()) {
            std::snprintf(buf, sizeof(buf), "\"sensitivity\" = \"%.2f\"", g_mouse_sens);
            con_print(buf);
        } else {
            g_mouse_sens = std::clamp(static_cast<float>(std::atof(arg.c_str())), 0.1f, 12.0f);
            std::snprintf(buf, sizeof(buf), "sensitivity = %.2f", g_mouse_sens);
            con_print(buf);
        }
    } else if (cmd == "kill") {
        if (ped.valid() && ped.exists()) {
            ped.set_health(0, ped.handle(), true, false);
            con_print("Player suicided.");
        }
    } else {
        con_print("Unknown command \"" + cmd + "\" (type 'help')");
    }
    (void)inv;
}

static void poll_console_typing(
    vise::game::NativeInvoker inv,
    vise::game::Player& player,
    vise::game::Ped& ped,
    vise::game::World& world)
{
    auto just_pressed = [](int vk) -> bool {
        bool down = (GetAsyncKeyState(vk) & 0x8000) != 0;
        bool jp = down && !g_prev_vk[vk];
        g_prev_vk[vk] = down;
        return jp;
    };

    const bool shift = ((GetAsyncKeyState(VK_SHIFT) | GetAsyncKeyState(VK_LSHIFT) | GetAsyncKeyState(VK_RSHIFT)) & 0x8000) != 0;

    if (just_pressed(VK_ESCAPE)) {
        g_console_open = false;
        return;
    }
    if (just_pressed(VK_RETURN)) {
        std::string line = g_con_input;
        g_con_input.clear();
        execute_console_command(line, inv, player, ped, world);
        return;
    }
    // Support BOTH Backspace AND Delete so users whose MFGUnlocker binds Backspace can delete cleanly!
    if (just_pressed(VK_BACK) || just_pressed(VK_DELETE)) {
        if (!g_con_input.empty()) g_con_input.pop_back();
        return;
    }
    // History via PageUp/PageDown (and Up/Down) without triggering GTA phone!
    if ((just_pressed(VK_PRIOR) || just_pressed(VK_UP)) && !g_con_history.empty()) {
        if (g_con_hist_idx < 0) g_con_hist_idx = static_cast<int>(g_con_history.size()) - 1;
        else if (g_con_hist_idx > 0) g_con_hist_idx--;
        g_con_input = g_con_history[g_con_hist_idx];
        return;
    }
    if ((just_pressed(VK_NEXT) || just_pressed(VK_DOWN)) && !g_con_history.empty()) {
        if (g_con_hist_idx >= 0 && g_con_hist_idx + 1 < static_cast<int>(g_con_history.size())) {
            g_con_hist_idx++;
            g_con_input = g_con_history[g_con_hist_idx];
        } else {
            g_con_hist_idx = -1;
            g_con_input.clear();
        }
        return;
    }
    if (just_pressed(VK_TAB) && !g_con_input.empty()) {
        static const char* kCmds[] = {
            "sv_cheats ", "sv_gravity ", "host_timescale ", "noclip", "god", "notarget",
            "impulse 101", "cl_showpos ", "fov ", "sensitivity ", "viewmodel_fov ",
            "sv_airaccelerate ", "sv_accelerate ", "sv_friction ", "sv_maxvelocity ",
            "hl2_normspeed ", "hl2_sprintspeed ", "kill", "clear", "help"
        };
        for (const char* c : kCmds) {
            if (std::strncmp(c, g_con_input.c_str(), g_con_input.size()) == 0) {
                g_con_input = c;
                break;
            }
        }
        return;
    }

    // Mouse click support on [X] close button and [Submit] button inside Console window!
    if (just_pressed(VK_LBUTTON)) {
        HWND hwnd = get_own_game_hwnd();
        if (hwnd) {
            POINT pt{};
            RECT cr{};
            if (GetCursorPos(&pt) && ScreenToClient(hwnd, &pt) && GetClientRect(hwnd, &cr) && cr.right > 320 && cr.bottom > 200) {
                float W = static_cast<float>(cr.right);
                float cw = std::min(720.0f, W * 0.56f);
                float ch = 390.0f;
                float cx0 = (W - cw) * 0.5f;
                float cy0 = 42.0f;
                float mx = static_cast<float>(pt.x);
                float my = static_cast<float>(pt.y);
                // Top-right [X] close button
                if (mx >= cx0 + cw - 30.0f && mx <= cx0 + cw - 2.0f && my >= cy0 + 2.0f && my <= cy0 + 26.0f) {
                    g_console_open = false;
                    return;
                }
                // Bottom-right [Submit] button
                float lx = cx0 + 10.0f, lw = cw - 20.0f, iy = cy0 + ch - 38.0f, iw = lw - 86.0f;
                if (mx >= lx + iw + 6.0f && mx <= lx + lw && my >= iy && my <= iy + 28.0f) {
                    std::string line = g_con_input;
                    g_con_input.clear();
                    execute_console_command(line, inv, player, ped, world);
                    return;
                }
            }
        }
    }

    if (g_con_input.size() >= 84) return;

    for (int vk = 'A'; vk <= 'Z'; ++vk) {
        if (just_pressed(vk)) g_con_input.push_back(static_cast<char>(vk - 'A' + 'a'));
    }
    for (int vk = '0'; vk <= '9'; ++vk) {
        if (just_pressed(vk)) g_con_input.push_back(static_cast<char>(vk));
    }
    for (int vk = VK_NUMPAD0; vk <= VK_NUMPAD9; ++vk) {
        if (just_pressed(vk)) g_con_input.push_back(static_cast<char>('0' + (vk - VK_NUMPAD0)));
    }
    if (just_pressed(VK_SPACE)) g_con_input.push_back(' ');
    if (just_pressed(VK_OEM_PERIOD) || just_pressed(VK_DECIMAL)) g_con_input.push_back('.');
    if (just_pressed(VK_OEM_MINUS)) {
        // Smart underscore: Shift+- always types '_'; also typing '-' right after a letter inside a cvar types '_'!
        bool after_letter = !g_con_input.empty() && g_con_input.back() >= 'a' && g_con_input.back() <= 'z';
        g_con_input.push_back((shift || after_letter) ? '_' : '-');
    }
}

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

// 100% Binary-Verified Surface Detection using ONLY safe vise_game.hpp wrappers!
// (Never calls unverified GET_SHAPE_TEST_RESULT_INCLUDING_MATERIAL!)
static g6hl2_surface_id_t detect_ground_surface(
    vise::game::NativeInvoker inv,
    vise::game::World& world,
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

    // 2. Binary-verified World::raycast directly under feet (vehicles = metal, props = wood/metal)
    auto hit = world.raycast(
        {pos_m.x, pos_m.y, pos_m.z + 0.15f},
        {pos_m.x, pos_m.y, pos_m.z - 1.65f},
        -1, player_ped, 4);
    if (hit.has_value() && hit->hit && hit->entity.valid()) {
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit->entity)) {
            return G6HL2_SURF_METAL;
        }
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, hit->entity)) {
            return G6HL2_SURF_WOOD;
        }
    }

    // 3. Indoors -> tile
    if (vise::game::Interior(inv).from_entity(player_ped) != 0) {
        return G6HL2_SURF_TILE;
    }

    // 4. Exact GTA VI road check via binary-verified Pathfind::is_point_on_road / is_point_near_road!
    vise::game::Pathfind pf(inv);
    if (pf.is_point_on_road(pos_m) || pf.is_point_near_road(pos_m, false)) {
        return G6HL2_SURF_CONCRETE; // Exact asphalt / sidewalk!
    }
    if (pos_m.z < 3.8f) {
        return G6HL2_SURF_SAND;     // Low coastal beach sand
    }
    return G6HL2_SURF_GRASS;
}

static g6hl2_surface_id_t detect_surface_at_hit(
    vise::game::NativeInvoker inv,
    vise::NativeHandle player_ped,
    vise::Vec3 hit_pos,
    vise::Vec3 hit_normal,
    vise::NativeHandle hit_ent)
{
    vise::game::Pathfind pf(inv);
    const bool on_or_near_road = pf.is_point_on_road(hit_pos) || pf.is_point_near_road(hit_pos, false);

    if (hit_ent.valid()) {
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit_ent)) return G6HL2_SURF_METAL;
        if (inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_AN_OBJECT, hit_ent)) {
            // Street signs / hollow poles along roads -> SIGN; fences/gates -> CHAINLINK!
            return on_or_near_road ? G6HL2_SURF_SIGN : G6HL2_SURF_CHAINLINK;
        }
    }
    if (auto wz = vise::game::Water::get_water_height(inv, hit_pos); wz.has_value() && std::fabs(*wz - hit_pos.z) < 0.45f) {
        return G6HL2_SURF_WATER;
    }
    if (vise::game::Interior(inv).from_entity(player_ped) != 0) return G6HL2_SURF_CONCRETE;

    // Vertical geometry: fences/gates along roads -> chainlink; wooden poles/trees off-road -> wood!
    if (hit_normal.z < 0.55f) {
        return on_or_near_road ? G6HL2_SURF_CHAINLINK : G6HL2_SURF_WOOD;
    }
    if (on_or_near_road) return G6HL2_SURF_CONCRETE;
    if (hit_pos.z < 3.8f) return G6HL2_SURF_SAND;
    return G6HL2_SURF_DIRT;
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
        w.punt_speed = g_super_gravgun ? 55.0f : 32.0f;
        w.punt_vz = 1.5f; w.kp = g_super_gravgun ? 14.0f : 11.0f; w.max_pull = 26.0f;
        return w;
    }
    if (!is_veh) {
        w.weight_cls = 0; w.mass_scale = 1.0f; w.hold_dist = 3.0f;
        w.punt_speed = g_super_gravgun ? 58.0f : 36.0f;
        w.punt_vz = 1.8f; w.kp = g_super_gravgun ? 14.0f : 10.5f; w.max_pull = 26.0f;
        return w;
    }
    int32_t vcls = inv.call<int32_t>(vise::natives::VEHICLE::GET_VEHICLE_CLASS, h);
    if (vcls == 15 || vcls == 16 || vcls == 21 || vcls == 14) {
        // Planes, helicopters, trains, boats: super heavy in Orange mode, liftable & throwable in Blue Super mode!
        w.weight_cls = g_super_gravgun ? 1 : 2;
        w.mass_scale = g_super_gravgun ? 0.55f : 0.12f;
        w.hold_dist  = 8.5f;
        w.punt_speed = g_super_gravgun ? 22.0f : 5.5f;
        w.punt_vz    = g_super_gravgun ? 3.5f : 0.8f;
        w.kp         = g_super_gravgun ? 7.5f : 2.4f;
        w.max_pull   = g_super_gravgun ? 16.0f : 6.0f;
    } else if (vcls == 10 || vcls == 11 || vcls == 12 || vcls == 17 || vcls == 19 || vcls == 20) {
        // Trucks, buses, vans: heavy in Orange, effortless in Blue Super mode!
        w.weight_cls = g_super_gravgun ? 1 : 2;
        w.mass_scale = g_super_gravgun ? 0.78f : 0.28f;
        w.hold_dist  = 6.4f;
        w.punt_speed = g_super_gravgun ? 32.0f : 10.5f;
        w.punt_vz    = g_super_gravgun ? 4.0f : 1.6f;
        w.kp         = g_super_gravgun ? 9.5f : 4.2f;
        w.max_pull   = g_super_gravgun ? 20.0f : 10.0f;
    } else if (vcls == 8 || vcls == 13) {
        w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 1.0f : 0.72f; w.hold_dist = 4.0f;
        w.punt_speed = g_super_gravgun ? 45.0f : 24.0f;
        w.punt_vz = 2.4f; w.kp = g_super_gravgun ? 12.0f : 9.0f; w.max_pull = 24.0f;
    } else {
        // Cars / SUVs / police: solid realistic weight in Orange, high-capacity lift/throw in Blue Super mode!
        w.weight_cls = 1; w.mass_scale = g_super_gravgun ? 0.90f : 0.50f; w.hold_dist = 5.4f;
        w.punt_speed = g_super_gravgun ? 38.0f : 17.5f;
        w.punt_vz = g_super_gravgun ? 4.2f : 2.6f;
        w.kp = g_super_gravgun ? 11.0f : 6.8f; w.max_pull = g_super_gravgun ? 24.0f : 15.0f;
    }
    return w;
}

static void draw_world_point_light(vise::game::NativeInvoker inv, vise::Vec3 pos, int r, int g, int b, float range, float intensity) {
    (void)inv.invoke_void(vise::natives::GRAPHICS::DRAW_LIGHT_WITH_RANGE, pos, r, g, b, range, intensity);
}

static constexpr uint64_t kHashSetHudEnabled = 0xE51744387071BD00ULL; // Binary-verified 1.0.2.1 global HUD toggle ("b->")

static void set_gta_hud_visible(vise::game::NativeInvoker inv, bool visible) {
    if (visible && !g_minimap_hidden) return;
    if (!visible && g_minimap_hidden) return;
    (void)inv.invoke_void(kHashSetHudEnabled, visible);
    vise::game::Map(inv).set_show_minimap_override(visible);
    g_minimap_hidden = !visible;
}

static void restore_player_ped(vise::game::NativeInvoker inv, vise::game::Ped& ped) {
    if (!g_ped_hidden_by_us && !g_noclip) return;
    if (ped.valid() && ped.exists()) {
        ped.set_visible(true);
        ped.reset_alpha();
        ped.set_has_gravity(true);
        ped.set_entity_collision(true, true);
        ped.set_can_ragdoll(true);
        (void)inv.invoke_void(vise::natives::AUDIO::DISABLE_PED_PAIN_AUDIO, ped.handle(), false);
        (void)inv.invoke_void(vise::natives::WEAPON::HIDE_PED_WEAPON_FOR_SCRIPTED_CUTSCENE, ped.handle(), false);
    }
    set_gta_hud_visible(inv, true);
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
            // Subtle invisible air impulse scaled by weight (never launches cars/planes into orbit!)
            if (wcls < 2) {
                vise::Vec3 blast_pos = vec_sub(cur, vec_scale(punt_dir, 0.75f));
                vise::game::Fire(inv).add_owned_explosion(
                    player_ped, blast_pos, vise::game::ExplosionTag::DirAir,
                    g_held_is_vehicle ? 0.55f : 0.75f, false, true, 0.25f);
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

static void destroy_fp_cam(vise::game::Camera& cam) {
    g_crossbow_zoomed = false;
    g_fp_rot_init = false;
    if (g_fp_cam != 0) {
        cam.render_script_cams(false, false, 0);
        cam.destroy_cam(g_fp_cam, false);
        g_fp_cam = 0;
    }
}

static void disable_crossbow_zoom(vise::game::Camera&) {
    g_crossbow_zoomed = false;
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
        int scaled_dmg = std::max(1, static_cast<int>(std::round(damage * scale)));
        int new_hp = std::max(0, hp - scaled_dmg);
        ent.set_health(new_hp, player_ped, true, false);

        const bool already_rag = vise::game::Ragdoll(inv).is_ragdoll(target);
        const bool should_rag  = force_ragdoll || (new_hp <= 0) || (damage >= 55);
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
    auto hit = world.raycast(origin, vec_add(origin, vec_scale(dir, range)), -1, player_ped, 4);
    if (hit.has_value() && hit->hit) {
        if (hit->entity.valid() && !vise::game::handles_equal(hit->entity, player_ped)) {
            bool is_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
            damage_and_knock_entity(inv, player_ped, hit->entity, origin, hit->coords, dir, damage, impulse, force_ragdoll);
            if (play_impact_fx && !is_ped) {
                auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, hit->entity);
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(surf));
                if (surf == G6HL2_SURF_METAL) draw_world_point_light(inv, hit->coords, 255, 210, 120, 2.5f, 5.0f);
            }
            return;
        }
        if (play_impact_fx) {
            auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, {});
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_BULLET_IMPACT, static_cast<int32_t>(surf));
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

    switch (g_current_weapon) {
    case G6HL2_WEP_CROWBAR: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 80);
        g_recoil_kick = 0.45f;
        auto ent_hit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, 2.9f, player_ped);
        if (ent_hit.has_value()) {
            bool is_veh = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, ent_hit->entity);
            auto surf = detect_surface_at_hit(inv, player_ped, ent_hit->coords, ent_hit->normal, ent_hit->entity);
            push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_CROWBAR_HIT, static_cast<int32_t>(surf));
            // Crowbar is strong vs NPCs (45 dmg) but very light cosmetic wear vs cars (6 dmg, never wrecks cars fast!)
            damage_and_knock_entity(inv, player_ped, ent_hit->entity, cam_pos, ent_hit->coords, cam_fwd,
                is_veh ? 6 : 45, is_veh ? 1.5f : 9.5f, !is_veh);
        } else {
            auto surf_hit = world.raycast(cam_pos, vec_add(cam_pos, vec_scale(cam_fwd, 2.8f)), -1, player_ped, 4);
            if (surf_hit.has_value() && surf_hit->hit) {
                auto surf = detect_surface_at_hit(inv, player_ped, surf_hit->coords, surf_hit->normal, {});
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_CROWBAR_HIT, static_cast<int32_t>(surf));
            }
        }
        break;
    }
    case G6HL2_WEP_PHYSCANNON: {
        g_recoil_kick = 0.78f;
        for (auto& p : g_projectiles) {
            if (p.kind == ProjKind::FragGrenade && p.held_by_e) {
                p.held_by_e = false;
                p.on_ground = false;
                p.vel = vec_scale(cam_fwd, 40.0f);
                p.vel.z += 2.2f;
                g_grav_punt_flash = 1.0f;
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 2, 0);
                trigger_muzzle_light(1.0f, 0.58f, 0.14f, 1.0f);
                cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.40f);
                return;
            }
        }
        if (g_held_entity.valid()) {
            release_gravgun_entity(inv, player_ped, true, cam_fwd);
            cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.52f);
        } else {
            for (auto& p : g_projectiles) {
                if (p.kind == ProjKind::FragGrenade) {
                    vise::Vec3 to_g = vec_sub(p.pos, cam_pos);
                    float d = vec_len(to_g);
                    if (d < 14.0f && vec_dot(vec_norm(to_g), cam_fwd) > 0.88f) {
                        p.on_ground = false;
                        p.vel = vec_scale(cam_fwd, 40.0f);
                        p.vel.z += 2.5f;
                        g_grav_punt_flash = 1.0f;
                        push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 1, 0);
                        trigger_muzzle_light(1.0f, 0.58f, 0.14f, 1.0f);
                        return;
                    }
                }
            }
            auto hit = cast_cone_entity_ray(inv, world, cam_pos, cam_fwd, cam_right, cam_up, g_super_gravgun ? 28.0f : 15.0f, player_ped);
            trigger_muzzle_light(g_super_gravgun ? 0.25f : 1.0f, g_super_gravgun ? 0.78f : 0.58f, g_super_gravgun ? 1.0f : 0.14f, 0.90f);
            if (hit.has_value()) {
                bool is_veh = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_VEHICLE, hit->entity);
                bool is_ped = inv.call<bool>(vise::natives::ENTITY::IS_ENTITY_A_PED, hit->entity);
                auto wi = compute_entity_weight(inv, hit->entity, is_veh, is_ped);
                g_grav_punt_flash = 1.0f;
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 1, wi.weight_cls);
                if (is_veh) {
                    vise::game::Entity ent(inv, hit->entity);
                    if (ent.exists()) {
                        vise::Vec3 v = vec_add(ent.get_velocity(), vec_scale(cam_fwd, wi.punt_speed * 0.72f));
                        v.z += wi.punt_vz;
                        ent.set_velocity(v);
                    }
                } else {
                    damage_and_knock_entity(inv, player_ped, hit->entity, cam_pos, hit->coords, cam_fwd, 38, wi.punt_speed * 0.75f, true);
                }
                if (wi.weight_cls < 2) {
                    vise::Vec3 blast_pos = vec_sub(hit->coords, vec_scale(cam_fwd, 0.65f));
                    vise::game::Fire(inv).add_owned_explosion(
                        player_ped, blast_pos, vise::game::ExplosionTag::DirAir,
                        is_veh ? 0.55f : 0.75f, false, true, 0.25f);
                }
                cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.36f);
            } else {
                g_grav_punt_flash = 0.70f;
                push_bridge_cmd(G6HL2_CMD_GRAVGUN_PUNT, 1, 0);
                cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.20f);
            }
        }
        break;
    }
    case G6HL2_WEP_PISTOL:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 70);
        trigger_muzzle_light(1.0f, 0.75f, 0.32f, 0.85f);
        g_recoil_kick = 0.30f;
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, cam_fwd, cam_right, cam_up, 140.0f, 22, 1.5f, false, true);
        break;
    case G6HL2_WEP_357:
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 90);
        trigger_muzzle_light(1.0f, 0.70f, 0.25f, 1.0f);
        g_recoil_kick = 0.85f;
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, cam_fwd, cam_right, cam_up, 200.0f, 85, 8.0f, true, true);
        cam.shake_gameplay(vise::game::Camera::kShakeHand, 0.40f);
        break;
    case G6HL2_WEP_SMG1: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 65);
        trigger_muzzle_light(1.0f, 0.76f, 0.30f, 0.80f);
        g_recoil_kick = 0.20f;
        float s1 = std::sin(static_cast<float>(g_cmd_seq) * 1.7f) * 0.008f;
        float s2 = std::cos(static_cast<float>(g_cmd_seq) * 2.3f) * 0.008f;
        vise::Vec3 d = vec_norm(vec_add(cam_fwd, vec_add(vec_scale(cam_right, s1), vec_scale(cam_up, s2))));
        fire_hitscan_pellet(inv, world, player_ped, cam_pos, d, cam_right, cam_up, 120.0f, 18, 0.8f, false, true);
        break;
    }
    case G6HL2_WEP_AR2: {
        push_bridge_cmd(G6HL2_CMD_PRIMARY_FIRE, 1, 70);
        trigger_muzzle_light(0.25f, 0.78f, 1.0f, 0.95f);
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
        trigger_muzzle_light(1.0f, 0.52f, 0.12f, 1.0f);
        g_recoil_kick = 0.95f;
        g_projectiles.push_back({
            ProjKind::RpgRocket,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.5f)),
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
                g_held_rel_yaw       = orig_rot.z - g_fp_yaw;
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
        vise::Vec3 v = vec_scale(cam_fwd, 32.0f);
        v.z += 3.0f;
        g_projectiles.push_back({
            ProjKind::SmgGrenade,
            vec_add(cam_pos, vec_scale(cam_fwd, 1.2f)),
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
        g_crossbow_zoomed = !g_crossbow_zoomed;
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
    float cam_shake)
{
    fire.add_owned_explosion(player_ped, pos, main_tag, damage_scale, true, false, cam_shake);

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
                    vise::game::ExplosionTag::Grenade, 5.5f, 1.55f, 0.72f, 0.55f);
                it = g_projectiles.erase(it);
                continue;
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

        vise::Vec3 next_pos = vec_add(p.pos, vec_scale(p.vel, dt));
        auto hit = world.raycast(p.pos, next_pos, -1, player_ped, 4);
        bool remove = (p.life >= p.max_life);

        if (hit.has_value() && hit->hit) {
            switch (p.kind) {
            case ProjKind::SmgGrenade:
                detonate_car_killer_explosion(inv, world, fire, player_ped, hit->coords, hit->entity,
                    vise::game::ExplosionTag::Grenade, 5.0f, 1.35f, 0.65f, 0.45f);
                remove = true;
                break;
            case ProjKind::RpgRocket:
                detonate_car_killer_explosion(inv, world, fire, player_ped, hit->coords, hit->entity,
                    vise::game::ExplosionTag::Rocket, 6.5f, 2.0f, 1.0f, 0.85f);
                remove = true;
                break;
            case ProjKind::CrossbowBolt:
                if (hit->entity.valid()) {
                    damage_and_knock_entity(inv, player_ped, hit->entity, p.pos, hit->coords, vec_norm(p.vel), 130, 12.0f, true);
                } else {
                    auto surf = detect_surface_at_hit(inv, player_ped, hit->coords, hit->normal, {});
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
                } else {
                    fire.add_owned_explosion(player_ped, hit->coords, vise::game::ExplosionTag::Flashbang, 0.70f, true, false, 0.30f);
                    remove = true;
                }
                break;
            }
            case ProjKind::FragGrenade: {
                vise::Vec3 n = vec_norm(hit->normal);
                float dn = vec_dot(p.vel, n);
                p.vel = vec_scale(vec_sub(p.vel, vec_scale(n, 2.0f * dn)), 0.42f);
                next_pos = vec_add(hit->coords, vec_scale(n, 0.11f));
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

        if (remove && (p.kind == ProjKind::FragGrenade || p.kind == ProjKind::Ar2EnergyBall)) {
            if (p.kind == ProjKind::FragGrenade) {
                detonate_car_killer_explosion(inv, world, fire, player_ped, p.pos, {},
                    vise::game::ExplosionTag::Grenade, 5.5f, 1.55f, 0.72f, 0.55f);
            } else {
                fire.add_owned_explosion(player_ped, p.pos, vise::game::ExplosionTag::Flashbang, 0.75f, true, false, 0.30f);
            }
        }

        p.pos = next_pos;
        if (remove) {
            it = g_projectiles.erase(it);
        } else {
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
                // Project short motion tail behind projectile for realistic 3D streak/exhaust
                vise::Vec3 tail_w = vec_sub(p.pos, vec_scale(vec_norm(p.vel), (p.kind == ProjKind::RpgRocket || p.kind == ProjKind::CrossbowBolt) ? 1.4f : 0.45f));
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

    // Tilde (~) key: Authentic Half-Life 2 Developer Console!
    bool tilde = fg && key_down(VK_OEM_3);
    if (tilde && !g_prev_tilde && g_hl2_active) {
        con_init_once();
        g_console_open = !g_console_open;
        std::memset(g_prev_vk, 0, sizeof(g_prev_vk));
    }
    g_prev_tilde = tilde;

    if (g_console_open && fg && g_hl2_active) {
        poll_console_typing(inv, player, ped, world);
    }

    // Hotkey toggles (paused while typing in HL2 console)
    bool f3 = fg && !g_console_open && key_down(VK_F3);
    if (f3 && !g_prev_f3) {
        g_hl2_active = !g_hl2_active;
        if (!g_hl2_active) {
            release_gravgun_entity(inv, ped.handle(), false, {});
            destroy_fp_cam(cam);
            restore_player_ped(inv, ped);
            show_banner("HALF-LIFE 2 MODE: OFF", 1.8f);
        } else {
            g_move.state.initialized = false;
            show_banner("HALF-LIFE 2 MODE: ON", 1.8f);
        }
    }
    g_prev_f3 = f3;

    bool f2 = fg && !g_console_open && key_down(VK_F2);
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
    bool nkey = fg && !g_console_open && key_down('N');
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
    bool gkey = fg && !g_console_open && key_down('G');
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

    // F key: allow GTA VI door opening / vehicle entry smoothly without teleporting ped back!
    bool fkey = fg && !g_console_open && key_down('F');
    if (fkey && !g_prev_fkey && g_hl2_active && !g_noclip) {
        g_door_interact_t = 0.70f;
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
    // Auto-close HL2 console if pause menu / cutscene opens (so it NEVER gets stuck over the menu!)
    if (is_paused || !fg) {
        g_console_open = false;
    }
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
        if (!door_busy || g_console_open) {
            for (uint32_t h : kBlockedControls) {
                (void)inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, int32_t{0}, h, false);
            }
            if (g_console_open) {
                // Also block GTA VI phone, D-pad UI, and pause/cancel keys while typing in HL2 console!
                static constexpr uint32_t kConsoleExtraBlock[] = {
                    0x670B9F46u, // INPUT_PHONE
                    0x6319DB71u, // INPUT_FRONTEND_UP / DpadUp (Jason's phone!)
                    0x05CA7C52u, // INPUT_FRONTEND_DOWN
                    0xA65EBAB4u, // INPUT_FRONTEND_LEFT
                    0xDEB34313u, // INPUT_FRONTEND_RIGHT
                    0x156F7119u, // INPUT_FRONTEND_CANCEL (Backspace / B)
                    0xC7B5340Au, // INPUT_FRONTEND_ACCEPT
                    0xD82E0BD2u, // INPUT_FRONTEND_PAUSE
                    0x4A903C11u, // INPUT_FRONTEND_PAUSE_ALTERNATE
                    0xCEFD9220u, // INPUT_ENTER (F)
                    0x760A9C6Fu, // INPUT_INTERACT_OPTION1
                    0xE3BF959Bu  // INPUT_INTERACT_OPTION2
                };
                for (uint32_t h : kConsoleExtraBlock) {
                    (void)inv.invoke_void(vise::natives::PAD::DISABLE_CONTROL_ACTION, int32_t{0}, h, false);
                }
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

        // Hide GTA VI HUD, radar/minimap, gun icon & crosshair cleanly while in HL2 mode!
        // Automatically restored on F3 OFF, vehicle entry, pause menu, death, or shutdown!
        set_gta_hud_visible(inv, false);

        // 2. Hide Jason/Lucia AND their weapon + mute vanilla pain speech!
        ped.set_visible(false);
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

        // 3. 100% Rock-Solid 1:1 Raw-Mouse HL2 First-Person Camera (ZERO Jason idle bob, ZERO sway, roll=0!)
        //    Consumes raw WM_INPUT mouse_dx/mouse_dy from hl2-bridge.exe so Jason's head animation NEVER touches the camera!
        int32_t raw_dx = 0, raw_dy = 0;
        if (g_shm) {
            raw_dx = InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_shm->mouse_dx), 0);
            raw_dy = InterlockedExchange(reinterpret_cast<volatile LONG*>(&g_shm->mouse_dy), 0);
        }
        const bool bridge_alive = (g_shm != nullptr) && ((g_shm->bridge_flags & G6HL2_BRIDGE_FLAG_ALIVE) != 0);
        if (!g_fp_rot_init) {
            vise::Vec3 init_rot = cam.cam_rot_rad();
            g_fp_pitch = std::clamp(init_rot.x, -1.48f, 1.48f);
            g_fp_yaw   = init_rot.z;
            g_fp_rot_init = true;
        }
        if (bridge_alive) {
            if (!g_console_open && !door_busy) {
                const float zoom_scale = g_crossbow_zoomed ? 0.30f : 1.0f;
                const float rad_per_count = 0.000383972f * g_mouse_sens * zoom_scale; // Source m_yaw 0.022 deg/count!
                g_fp_yaw   -= static_cast<float>(raw_dx) * rad_per_count;
                g_fp_pitch  = std::clamp(g_fp_pitch - static_cast<float>(raw_dy) * rad_per_count, -1.48f, 1.48f);
                while (g_fp_yaw >  3.14159265f) g_fp_yaw -= 6.2831853f;
                while (g_fp_yaw < -3.14159265f) g_fp_yaw += 6.2831853f;
            }
        } else {
            vise::Vec3 fallback_rot = cam.cam_rot_rad();
            g_fp_pitch = std::clamp(fallback_rot.x, -1.48f, 1.48f);
            g_fp_yaw   = fallback_rot.z;
        }

        vise::Vec3 cam_rot{g_fp_pitch, 0.0f, g_fp_yaw};
        vise::Vec3 cam_fwd = vise::game::rot_rad_to_forward(cam_rot);
        vise::Vec3 world_up{0.0f, 0.0f, 1.0f};
        vise::Vec3 cam_right = vec_norm({cam_fwd.y * world_up.z - cam_fwd.z * world_up.y,
                                         cam_fwd.z * world_up.x - cam_fwd.x * world_up.z,
                                         0.0f});
        vise::Vec3 cam_up = vec_norm({cam_right.y * cam_fwd.z - cam_right.z * cam_fwd.y,
                                      cam_right.z * cam_fwd.x - cam_right.x * cam_fwd.z,
                                      cam_right.x * cam_fwd.y - cam_right.y * cam_fwd.x});

        auto ped_base = g_move.state.initialized
            ? vise::Vec3{g_move.pos_m().x, g_move.pos_m().y, g_move.pos_m().z}
            : ped.coords();
        float eye_off = 0.28f + 0.36f * std::clamp((g_move.state.cur_foot_off - 0.62f) / 0.38f, 0.0f, 1.0f);
        vise::Vec3 cam_pos = {ped_base.x, ped_base.y, ped_base.z + eye_off};

        if (!door_busy) {
            if (g_fp_cam == 0) {
                g_fp_cam = cam.create_camera_with_params(
                    vise::game::Camera::kCamDefaultAnimated, cam_pos, cam_rot,
                    g_crossbow_zoomed ? 20.0f : g_hl2_fov, true, 2);
                if (g_fp_cam != 0) {
                    cam.set_active(g_fp_cam, true);
                    cam.render_script_cams(true, false, 0);
                }
            }
            if (g_fp_cam != 0) {
                cam.set_coord(g_fp_cam, cam_pos, true);
                cam.set_rot(g_fp_cam, cam_rot, 2, true);
                cam.set_fov(g_fp_cam, g_crossbow_zoomed ? 20.0f : g_hl2_fov);
            }
            (void)inv.invoke_void(vise::natives::CAMERA::STOP_GAMEPLAY_CAM_SHAKING, true);
        } else {
            destroy_fp_cam(cam);
            cam_pos = cam.coords();
        }

        if (g_have_prev_cam) {
            yaw_delta = cam_rot.z - g_prev_yaw;
            while (yaw_delta > 3.14159265f)  yaw_delta -= 6.2831853f;
            while (yaw_delta < -3.14159265f) yaw_delta += 6.2831853f;
            pitch_delta = cam_rot.x - g_prev_pitch;
        }
        g_prev_yaw = cam_rot.z;
        g_prev_pitch = cam_rot.x;
        g_have_prev_cam = true;

        // 4. Real Half-Life 2 Weapon Selector (1-6 buckets + Mouse Wheel; LMB confirms & closes IMMEDIATELY!)
        if (!g_sent_initial_weapon) {
            g_sent_initial_weapon = true;
            push_bridge_cmd(G6HL2_CMD_SELECT_WEAPON, g_current_weapon, 0);
        }
        // Sync GTA VI player health (normalized from GTA VI's actual max_health, e.g. 200!) into HL2 HEALTH HUD!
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
        if (!g_console_open) {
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
        } else if (g_shm) {
            g_last_wheel = g_shm->wheel_steps;
        }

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

        // 5. Authentic Half-Life 2 NOCLIP OR Source SDK 2013 Kinematic Movement (frozen cleanly while console is open!)
        if (g_noclip) {
            float fm = g_console_open ? 0.0f : ((key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f));
            float sm = g_console_open ? 0.0f : ((key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f));
            float um = g_console_open ? 0.0f : ((key_down(VK_SPACE) ? 1.0f : 0.0f) - (key_down(VK_CONTROL) ? 1.0f : 0.0f));
            float fly_spd = (!g_console_open && key_down(VK_LSHIFT)) ? 45.0f : ((!g_console_open && key_down(VK_MENU)) ? 6.0f : 16.0f);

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

            ped.set_entity_collision(false, true);
            ped.set_has_gravity(false);
            ped.set_coords({g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z}, false, false, false, 0.0f);
            ped.set_velocity({cur_vx, cur_vy, cur_vz});
            if (g_fp_cam != 0) {
                cam_pos = {g_move.state.pos_m.x, g_move.state.pos_m.y, g_move.state.pos_m.z + 0.64f};
                cam.set_coord(g_fp_cam, cam_pos, true);
                cam.set_rot(g_fp_cam, cam_rot, 2, true);
            }
        } else if ((!swimming || water_skimming) && !climbing && !door_busy) {
            vise::Vec3 cur_pos = ped.coords();
            bool space = !g_console_open && key_down(VK_SPACE);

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
            if (!g_console_open) {
                mi.forward_move = (key_down('W') ? 1.0f : 0.0f) - (key_down('S') ? 1.0f : 0.0f);
                mi.side_move    = (key_down('D') ? 1.0f : 0.0f) - (key_down('A') ? 1.0f : 0.0f);
                mi.jump_held    = space;
                mi.jump_pressed = space && !g_prev_space;
                // Disable sprint completely in HL1 WON (constant 320 u/s, no sprint button!); use LShift strictly in HL2!
                mi.sprint_held  = (g_move.params.mode != g6hl2::MoveMode::HL1Won) && key_down(VK_LSHIFT);
                mi.duck_held    = key_down(VK_CONTROL);
                mi.walk_held    = key_down(VK_MENU);
            }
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
            if (g_have_ground_ent && (!g_move.state.on_ground || g_move.state.jumped_this_tick)) {
                g_move.state.velocity_hu.x += g_ground_ent_vel.x * g6hl2::kMetersToHu;
                g_move.state.velocity_hu.y += g_ground_ent_vel.y * g6hl2::kMetersToHu;
                g_move.state.velocity_hu.z += std::max(0.0f, g_ground_ent_vel.z * g6hl2::kMetersToHu);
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

            ped.set_entity_collision(true, true);
            ped.set_has_gravity(false);
            ped.set_coords({new_pos.x, new_pos.y, new_pos.z}, false, false, false, 0.0f);
            ped.set_velocity(world_vel);

            // Sync rock-steady HL2 script camera immediately AFTER movement step (zero 1-frame position lag!)
            if (g_fp_cam != 0) {
                float post_eye = 0.28f + 0.36f * std::clamp((g_move.state.cur_foot_off - 0.62f) / 0.38f, 0.0f, 1.0f);
                cam_pos = {new_pos.x, new_pos.y, new_pos.z + post_eye};
                cam.set_coord(g_fp_cam, cam_pos, true);
                cam.set_rot(g_fp_cam, cam_rot, 2, true);
            }
            // Do NOT force ped.set_heading_rad every tick -> eliminates jagged camera turn in VODKA F7 (especially HL1 WON)!

            // Lightweight proactive collision prefetch ahead of player at very high speeds
            if (g_move.horiz_speed_hu() > 550.0f && ((g_stream_tick++ % 10) == 0)) {
                vise::game::Streaming strm(inv);
                vise::Vec3 vdir = vec_norm({world_vel.x, world_vel.y, 0.0f});
                strm.request_collision_at_coord(vec_add({new_pos.x, new_pos.y, new_pos.z}, vec_scale(vdir, 45.0f)));
            }
        } else {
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

        // 8. E-Key (+use) Thrown Grenade Pickup / Drop / Throw + Weapon Firing Inputs (paused while console open!)
        bool lmb  = !g_console_open && key_down(VK_LBUTTON);
        bool rmb  = !g_console_open && key_down(VK_RBUTTON);
        bool rkey = !g_console_open && key_down('R');
        bool ekey = !g_console_open && key_down('E');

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
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_NOCLIP, 0);
            } else if (near_gren) {
                near_gren->held_by_e = true;
                near_gren->on_ground = false;
                held_gren = near_gren;
                push_bridge_cmd(G6HL2_CMD_PLAY_HL2_SFX, G6HL2_SFX_NOCLIP, 0);
            }
        }
        g_prev_e = ekey;

        if (g_menu_open) {
            if (lmb && !g_prev_lmb) {
                confirm_pending_weapon(inv, ped.handle(), cam);
                g_pri_cd = 0.22f;
            } else if (rmb && !g_prev_rmb) {
                g_menu_open = false;
                g_menu_timeout = 0.0f;
                push_bridge_cmd(G6HL2_CMD_HL2_CANCEL_MENU, 0, 0);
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
            if (rmb && !g_prev_rmb && g_sec_cd <= 0.0f) {
                handle_secondary_fire(inv, world, cam, ped.handle(), cam_pos, cam_fwd, cam_right, cam_up);
            }
            if (rkey && !g_prev_r) {
                push_bridge_cmd(G6HL2_CMD_RELOAD, 0, 0);
            }
        }

        g_prev_lmb = lmb;
        g_prev_rmb = rmb;
        g_prev_r   = rkey;

        // 9. Active Projectiles, AR2 Disintegrating NPCs & Bullet Hole Decals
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
        // On Alt-Tab or pause: restore gravity & reset movement state so player never freezes or snaps back!
        if (ped_valid) {
            ped.set_has_gravity(true);
        }
        g_move.state.initialized = false;
        g_have_ground_ent = false;
        g_ground_ent = {};
        if (g_minimap_hidden && (in_vehicle || dead || !g_hl2_active || is_paused)) {
            set_gta_hud_visible(inv, true);
        }
        if (g_held_entity.valid() && (in_vehicle || dead)) {
            release_gravgun_entity(inv, ped.handle(), false, {});
        }
        if (g_fp_cam != 0 && (in_vehicle || dead || is_paused || !g_hl2_active)) {
            destroy_fp_cam(cam);
        }
        if (in_vehicle || dead || !g_hl2_active) {
            restore_player_ped(inv, ped);
        }
        if (g_shm) g_last_wheel = g_shm->wheel_steps;
        g_prev_lmb = g_prev_rmb = g_prev_space = false;
    }

    if (g_crossbow_zoomed) host_flags |= G6HL2_HOST_FLAG_ZOOMED;
    if (g_super_gravgun)   host_flags |= G6HL2_HOST_FLAG_SUPER_GRAVGUN;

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
        g_shm->host_seq++;
    }

    // Publish lock-free HUD snapshot
    int next_idx = 1 - g_hud_idx.load(std::memory_order_relaxed);
    auto& hs = g_hud_buf[next_idx];
    hs.active           = g_hl2_active && !is_paused && !in_vehicle;
    hs.bridge_connected = (g_shm != nullptr) && ((g_shm->bridge_flags & G6HL2_BRIDGE_FLAG_HL2_READY) != 0);
    hs.classic_bhop     = g_move.params.classic_bhop;
    hs.noclip           = g_noclip;
    hs.rpg_laser_on     = (can_control && g_current_weapon == G6HL2_WEP_RPG && g_rpg_laser_on && has_laser);
    hs.rpg_laser_x      = laser_sx;
    hs.rpg_laser_y      = laser_sy;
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
    if (can_control) {
        vise::Vec3 cp = cam.coords();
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
    hs.console_open = g_console_open && g_hl2_active && fg;
    hs.showpos      = g_cl_showpos;
    if (ped_valid) {
        auto pp = ped.coords();
        auto cr = cam.cam_rot_rad();
        hs.pos_x = pp.x; hs.pos_y = pp.y; hs.pos_z = pp.z;
        hs.ang_pitch = cr.x * 57.29578f;
        hs.ang_yaw   = cr.z * 57.29578f;
    }
    hs.con_line_count = 0;
    if (hs.console_open) {
        int start = std::max(0, static_cast<int>(g_con_log.size()) - 16);
        for (int i = start; i < static_cast<int>(g_con_log.size()) && hs.con_line_count < 16; ++i) {
            std::snprintf(hs.con_lines[hs.con_line_count++], 96, "%s", g_con_log[i].c_str());
        }
        std::snprintf(hs.con_input, sizeof(hs.con_input), "%s", g_con_input.c_str());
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

    // Classic soft HL2 amber-gold matching reference screenshot (#F2C747)
    const float goldR = 0.95f, goldG = 0.78f, goldB = 0.28f;

    // Brief mode toast (only when toggling Noclip / F2 / F3)
    if (hs.banner_timer > 0.0f) {
        float a = std::min(1.0f, hs.banner_timer * 1.5f);
        draw_hl2_text(draw, W * 0.5f + 1.0f, H - 124.0f, hs.banner_text, 16.0f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      0.0f, 0.0f, 0.0f, 0.55f * a, VISE_TEXT_ALIGN_CENTER);
        draw_hl2_text(draw, W * 0.5f, H - 125.0f, hs.banner_text, 16.0f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      goldR, goldG, goldB, a, VISE_TEXT_ALIGN_CENTER);
    }

    if (!hs.active) return;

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
            // Authentic HL2 AR2 Combine Energy Ball: blinding white core + warm gold corona + crackling arcs!
            if (draw->draw_line) {
                draw->draw_line(draw->ctx, tx, ty, px, py, 1.0f, 0.90f, 0.55f, 0.55f, 8.0f * sc);
                for (int k = 0; k < 5; ++k) {
                    float a = m.life * 14.0f + static_cast<float>(k) * 1.2566f;
                    float len = (11.0f + 5.0f * std::sin(m.life * 23.0f + k)) * sc;
                    draw->draw_line(draw->ctx, px, py, px + std::cos(a) * len, py + std::sin(a) * len,
                                    1.0f, 0.96f, 0.80f, 0.85f, 1.8f * sc);
                }
            }
            float r1 = 15.0f * sc, r2 = 8.5f * sc, r3 = 4.5f * sc;
            draw->draw_rect(draw->ctx, px - r1, py - r1, r1 * 2.0f, r1 * 2.0f, 1.0f, 0.82f, 0.32f, 0.34f, r1);
            draw->draw_rect(draw->ctx, px - r2, py - r2, r2 * 2.0f, r2 * 2.0f, 1.0f, 0.95f, 0.72f, 0.85f, r2);
            draw->draw_rect(draw->ctx, px - r3, py - r3, r3 * 2.0f, r3 * 2.0f, 1.0f, 1.0f,  1.0f,  0.98f, r3);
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
            float gw = 6.5f * sc, gh = 9.0f * sc;
            draw->draw_rect(draw->ctx, px - gw * 0.5f, py - gh * 0.5f, gw, gh, 0.22f, 0.26f, 0.22f, 0.96f, 2.5f * sc);
            if (draw->draw_rect_outline) {
                draw->draw_rect_outline(draw->ctx, px - gw * 0.5f, py - gh * 0.5f, gw, gh, 0.55f, 0.60f, 0.55f, 0.75f, 2.5f * sc, 1.0f);
            }
            if (std::fmod(m.life, 0.28f) < 0.11f) {
                float lr = 2.4f * sc;
                draw->draw_rect(draw->ctx, px - lr, py - gh * 0.5f - lr * 0.5f, lr * 2.0f, lr * 2.0f, 1.0f, 0.25f, 0.15f, 0.92f, lr);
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

    // 3. Subtle hit-confirmation ticks around crosshair (NO [E] grenade prompt!)
    if (hs.hitmarker_t > 0.01f && draw->draw_line) {
        float cx = W * 0.5f, cy = H * 0.5f;
        float a = std::min(1.0f, hs.hitmarker_t * 8.0f);
        draw->draw_line(draw->ctx, cx - 9.0f, cy - 9.0f, cx - 4.0f, cy - 4.0f, 1.0f, 0.92f, 0.62f, a, 2.0f);
        draw->draw_line(draw->ctx, cx + 9.0f, cy - 9.0f, cx + 4.0f, cy - 4.0f, 1.0f, 0.92f, 0.62f, a, 2.0f);
        draw->draw_line(draw->ctx, cx - 9.0f, cy + 9.0f, cx - 4.0f, cy + 4.0f, 1.0f, 0.92f, 0.62f, a, 2.0f);
        draw->draw_line(draw->ctx, cx + 9.0f, cy + 9.0f, cx + 4.0f, cy + 4.0f, 1.0f, 0.92f, 0.62f, a, 2.0f);
    }

    // 4. Clean Bottom-Center UPS Speed Counter matching reference HL2 HUD (no dark box, soft amber-gold!)
    const float num_px = std::max(30.0f, H * 0.048f);
    const float lbl_px = std::max(12.0f, H * 0.014f);
    const float base_y = H - (H * 0.072f);
    const float cx = W * 0.50f;

    char vel_num[16];
    std::snprintf(vel_num, sizeof(vel_num), "%.0f", hs.speed_hu);

    // Subtle drop-shadow + clean warm HL2 gold text (exact layout: "UPS  319" bottom-center!)
    draw_hl2_text(draw, cx - num_px * 1.15f + 1.0f, base_y + num_px * 0.54f + 1.0f, "UPS", lbl_px,
                  VISE_TEXT_WEIGHT_SEMIBOLD, 0.0f, 0.0f, 0.0f, 0.45f, VISE_TEXT_ALIGN_RIGHT);
    draw_hl2_text(draw, cx - num_px * 1.15f, base_y + num_px * 0.54f, "UPS", lbl_px,
                  VISE_TEXT_WEIGHT_SEMIBOLD, goldR, goldG, goldB, 0.88f, VISE_TEXT_ALIGN_RIGHT);

    draw_hl2_text(draw, cx + num_px * 0.15f + 1.5f, base_y + 1.5f, vel_num, num_px,
                  VISE_TEXT_WEIGHT_REGULAR, 0.0f, 0.0f, 0.0f, 0.48f, VISE_TEXT_ALIGN_CENTER);
    draw_hl2_text(draw, cx + num_px * 0.15f, base_y, vel_num, num_px,
                  VISE_TEXT_WEIGHT_REGULAR, goldR, goldG, goldB, 0.94f, VISE_TEXT_ALIGN_CENTER);

    // 5. Classic HL2 cl_showpos 1 readout (top-right corner)
    if (hs.showpos) {
        char p1[64], p2[64], p3[64];
        std::snprintf(p1, sizeof(p1), "pos: %.2f %.2f %.2f", hs.pos_x, hs.pos_y, hs.pos_z);
        std::snprintf(p2, sizeof(p2), "ang: %.2f %.2f 0.00", hs.ang_pitch, hs.ang_yaw);
        std::snprintf(p3, sizeof(p3), "vel: %.2f", hs.speed_hu);
        draw_hl2_text(draw, W - 18.0f, 18.0f, "name: Gordon", 14.0f, VISE_TEXT_WEIGHT_SEMIBOLD, 1.0f, 1.0f, 1.0f, 0.92f, VISE_TEXT_ALIGN_RIGHT);
        draw_hl2_text(draw, W - 18.0f, 36.0f, p1, 14.0f, VISE_TEXT_WEIGHT_REGULAR, 1.0f, 1.0f, 1.0f, 0.92f, VISE_TEXT_ALIGN_RIGHT);
        draw_hl2_text(draw, W - 18.0f, 54.0f, p2, 14.0f, VISE_TEXT_WEIGHT_REGULAR, 1.0f, 1.0f, 1.0f, 0.92f, VISE_TEXT_ALIGN_RIGHT);
        draw_hl2_text(draw, W - 18.0f, 72.0f, p3, 14.0f, VISE_TEXT_WEIGHT_REGULAR, 1.0f, 1.0f, 1.0f, 0.92f, VISE_TEXT_ALIGN_RIGHT);
    }

    // 6. Authentic Valve Source VGUI Half-Life 2 Developer Console (~ key; clickable [X] & [Submit]!)
    if (hs.console_open) {
        const float cw = std::min(720.0f, W * 0.56f);
        const float ch = 390.0f;
        const float cx0 = (W - cw) * 0.5f;
        const float cy0 = 42.0f;

        // Authentic Valve Source olive-slate VGUI body (#4C5844 outer, #3E4637 panel, #282E22 recessed log)
        draw->draw_rect(draw->ctx, cx0, cy0, cw, ch, 0.29f, 0.33f, 0.26f, 0.94f, 2.0f);
        if (draw->draw_rect_outline) {
            draw->draw_rect_outline(draw->ctx, cx0, cy0, cw, ch, 0.58f, 0.62f, 0.55f, 0.90f, 2.0f, 1.5f);
        }
        // Title bar + clickable [X] close button
        draw->draw_rect(draw->ctx, cx0 + 2.0f, cy0 + 2.0f, cw - 4.0f, 24.0f, 0.23f, 0.27f, 0.21f, 0.96f, 1.0f);
        draw_hl2_text(draw, cx0 + 10.0f, cy0 + 5.0f, "Console", 13.5f, VISE_TEXT_WEIGHT_BOLD, 0.92f, 0.94f, 0.88f, 0.98f, VISE_TEXT_ALIGN_LEFT);

        // Clickable [X] button (top right)
        draw->draw_rect(draw->ctx, cx0 + cw - 26.0f, cy0 + 4.0f, 20.0f, 18.0f, 0.34f, 0.38f, 0.31f, 0.96f, 1.0f);
        if (draw->draw_rect_outline) {
            draw->draw_rect_outline(draw->ctx, cx0 + cw - 26.0f, cy0 + 4.0f, 20.0f, 18.0f, 0.62f, 0.66f, 0.58f, 0.85f, 1.0f, 1.0f);
        }
        draw_hl2_text(draw, cx0 + cw - 16.0f, cy0 + 5.0f, "X", 12.5f, VISE_TEXT_WEIGHT_BOLD, 0.94f, 0.94f, 0.90f, 0.98f, VISE_TEXT_ALIGN_CENTER);

        // Recessed log box + VGUI scrollbar track on right
        const float lx = cx0 + 10.0f, ly = cy0 + 34.0f, lw = cw - 20.0f, lh = ch - 82.0f;
        draw->draw_rect(draw->ctx, lx, ly, lw - 16.0f, lh, 0.14f, 0.16f, 0.13f, 0.96f, 1.0f);
        if (draw->draw_rect_outline) {
            draw->draw_rect_outline(draw->ctx, lx, ly, lw - 16.0f, lh, 0.10f, 0.11f, 0.09f, 0.95f, 1.0f, 1.0f);
        }
        // VGUI scrollbar track & thumb
        draw->draw_rect(draw->ctx, lx + lw - 14.0f, ly, 14.0f, lh, 0.22f, 0.25f, 0.20f, 0.95f, 1.0f);
        draw->draw_rect(draw->ctx, lx + lw - 13.0f, ly + lh - 46.0f, 12.0f, 44.0f, 0.38f, 0.42f, 0.35f, 0.96f, 1.0f);

        for (int i = 0; i < hs.con_line_count; ++i) {
            const char* ln = hs.con_lines[i];
            float r = 0.85f, g = 0.87f, b = 0.82f;
            if (ln[0] == ']') { r = 0.95f; g = 0.82f; b = 0.38f; }
            else if (std::strncmp(ln, "Can't", 5) == 0 || std::strncmp(ln, "Unknown", 7) == 0) { r = 0.96f; g = 0.45f; b = 0.38f; }
            draw_hl2_text(draw, lx + 8.0f, ly + 6.0f + static_cast<float>(i) * 18.5f, ln, 13.5f,
                          VISE_TEXT_WEIGHT_REGULAR, r, g, b, 0.96f, VISE_TEXT_ALIGN_LEFT);
        }

        // Recessed input field + classic bevelled [Submit] button
        const float iy = cy0 + ch - 38.0f;
        const float iw = lw - 86.0f;
        draw->draw_rect(draw->ctx, lx, iy, iw, 28.0f, 0.14f, 0.16f, 0.13f, 0.98f, 1.0f);
        if (draw->draw_rect_outline) {
            draw->draw_rect_outline(draw->ctx, lx, iy, iw, 28.0f, 0.46f, 0.50f, 0.43f, 0.90f, 1.0f, 1.0f);
        }
        bool blink = (std::fmod(g_hud_time, 0.8f) < 0.45f);
        char inp_disp[112];
        std::snprintf(inp_disp, sizeof(inp_disp), "] %s%s", hs.con_input, blink ? "_" : "");
        draw_hl2_text(draw, lx + 8.0f, iy + 6.0f, inp_disp, 14.0f, VISE_TEXT_WEIGHT_REGULAR,
                      0.96f, 0.96f, 0.92f, 0.98f, VISE_TEXT_ALIGN_LEFT);

        draw->draw_rect(draw->ctx, lx + iw + 8.0f, iy, 78.0f, 28.0f, 0.34f, 0.38f, 0.31f, 0.96f, 1.0f);
        if (draw->draw_rect_outline) {
            draw->draw_rect_outline(draw->ctx, lx + iw + 8.0f, iy, 78.0f, 28.0f, 0.60f, 0.64f, 0.56f, 0.88f, 1.0f, 1.0f);
        }
        draw_hl2_text(draw, lx + iw + 47.0f, iy + 6.0f, "Submit", 13.5f, VISE_TEXT_WEIGHT_SEMIBOLD,
                      0.92f, 0.94f, 0.88f, 0.98f, VISE_TEXT_ALIGN_CENTER);
    }
}

} // namespace

VISE_PLUGIN_ENTRY(const vise_host_api_v1* host, vise_plugin_info_v1* info) {
    const vise::Host api(host);
    if (const auto st = api.check(); st != VISE_OK)
        return st;
    if (g_host)
        return VISE_ERR_ALREADY_REGISTERED;
    if (const auto st = vise::fill_info(info, "GTA6-HL2-Mashup", "2.2.1", "qb9c");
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

    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.2.1 initialized");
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
    g_host.log(VISE_LOG_INFO, "GTA6-HL2-Mashup v2.2.1 shutdown cleanly");
    g_host = vise::Host(nullptr);
}
