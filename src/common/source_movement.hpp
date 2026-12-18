#pragma once

// Rewritten Source SDK 2013 (Half-Life 2 Orange Box / Steam 20th Anniversary) Player Physics Engine
// Authoritative Kinematic Position + Velocity Solver with Quake/Source TryPlayerMove, ClipVelocity,
// 18-unit Step-Up (curbs/stairs), Slope/Surf sliding, Air-Strafing, Auto-Bhop, and true Steam HL2 ABH!
//
// Units:
//   - Internal velocity in Source units/sec (hu/s), 1 hu = 0.0254 m (39.3700787 hu/m)
//   - World positions & collision callbacks in GTA VI metres (Z-up, right-handed)

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace g6hl2 {

inline constexpr float kHuToMeters = 0.0254f;
inline constexpr float kMetersToHu = 1.0f / kHuToMeters; // 39.3700787f

struct Vec3f {
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct TraceHit {
    bool  hit = false;
    float fraction = 1.0f;
    Vec3f point{};
    Vec3f normal{0.0f, 0.0f, 1.0f};
};

// Host supplies lightweight raycast / ground-Z queries so movement works cleanly in both
// real GTA VI (World::raycast + get_ground_z) and offline unit tests!
struct WorldCollision {
    // Raycast from `from` to `to` (metres)
    TraceHit (*raycast)(void* ctx, Vec3f from, Vec3f to) = nullptr;
    // Optional fallback ground-Z probe at (x, y, probe_z)
    bool (*ground_z)(void* ctx, Vec3f probe, float* out_z, Vec3f* out_normal) = nullptr;
    void* ctx = nullptr;
};

enum class MoveMode : int {
    HL2OrangeBox = 0, // Steam HL2 Orange Box (ABH / AFH S-tap / Auto-Bhop)
    HL2Classic   = 1, // HL2 Old Engine (Uncapped forward bhop + Air-Strafe)
    HL1Won       = 2, // Half-Life 1 WON (GoldSrc 1.1.0.8: 320 base speed, 800 gravity, 268.33 jump, uncapped bhop!)
    Count        = 3
};

struct SourceMoveParams {
    MoveMode mode        = MoveMode::HL2OrangeBox;
    float gravity        = 600.0f;      // HL2 sv_gravity (800 in HL1 WON)
    float accelerate     = 10.0f;       // sv_accelerate
    float air_accelerate = 10.0f;       // sv_airaccelerate
    float air_speed_cap  = 30.0f;       // Source/GoldSrc air-strafe wishspeed cap (30 hu/s)
    float friction       = 4.0f;        // sv_friction
    float stop_speed     = 100.0f;      // sv_stopspeed
    float walk_speed     = 150.0f;      // hl2_walkspeed
    float norm_speed     = 190.0f;      // hl2_normspeed (320 in HL1 WON)
    float sprint_speed   = 320.0f;      // hl2_sprintspeed
    float duck_scale     = 0.33333334f; // crouch speed multiplier
    float jump_impulse   = 183.30303f;  // HL2: sqrt(2*800*21)=183.3; HL1 WON: sqrt(2*800*45)=268.33
    float max_velocity   = 3000.0f;     // ~76 m/s cap for GTA VI world streaming stability
    float step_height_m  = 0.50f;       // ~19.7 hu (Source/GoldSrc 18 hu step-up for curbs & stairs)
    float player_radius  = 0.40f;       // ~15.7 hu
    float stand_foot_off = 1.00f;       // GTA ped center-to-feet height when standing
    float duck_foot_off  = 0.62f;       // smooth crouch eye drop
    bool  enable_abh     = true;
    bool  auto_bhop      = true;
    bool  classic_bhop   = false;

    void set_mode(MoveMode m) noexcept {
        mode = m;
        if (m == MoveMode::HL1Won) {
            // Half-Life 1 WON (GoldSrc 1.1.0.8) tuned for crisp 100Hz-feel air-strafing at 45-60 FPS!
            gravity        = 800.0f;
            accelerate     = 10.0f;
            air_accelerate = 26.0f;
            air_speed_cap  = 32.0f;
            friction       = 4.0f;
            stop_speed     = 100.0f;
            walk_speed     = 150.0f;
            norm_speed     = 320.0f;     // Gordon always runs at 320 u/s in HL1!
            sprint_speed   = 320.0f;
            jump_impulse   = 268.32816f; // sqrt(2 * 800 * 45) exact GoldSrc PM_Jump!
            enable_abh     = false;
            classic_bhop   = true;       // Zero WON bunnyhop speed cap!
        } else if (m == MoveMode::HL2Classic) {
            gravity        = 600.0f;
            accelerate     = 10.0f;
            air_accelerate = 10.0f;
            air_speed_cap  = 30.0f;
            friction       = 4.0f;
            stop_speed     = 100.0f;
            walk_speed     = 150.0f;
            norm_speed     = 190.0f;
            sprint_speed   = 320.0f;
            jump_impulse   = 183.30303f;
            enable_abh     = false;
            classic_bhop   = true;
        } else {
            // Steam HL2 Orange Box (ABH + AFH)
            gravity        = 600.0f;
            accelerate     = 10.0f;
            air_accelerate = 10.0f;
            air_speed_cap  = 30.0f;
            friction       = 4.0f;
            stop_speed     = 100.0f;
            walk_speed     = 150.0f;
            norm_speed     = 190.0f;
            sprint_speed   = 320.0f;
            jump_impulse   = 183.30303f;
            enable_abh     = true;
            classic_bhop   = false;
        }
    }
};

struct SourceMoveInput {
    float forward_move = 0.0f; // -1..+1 (W=+1, S=-1)
    float side_move    = 0.0f; // -1..+1 (D=+1, A=-1)
    Vec3f view_forward = {0.0f, 1.0f, 0.0f}; // horizontal unit forward (Z=0)
    Vec3f view_right   = {1.0f, 0.0f, 0.0f}; // horizontal unit right (Z=0)
    bool  jump_held    = false;
    bool  jump_pressed = false;
    bool  sprint_held  = false;
    bool  duck_held    = false;
    bool  walk_held    = false;
};

struct SourceMoveState {
    Vec3f pos_m            = {};    // authoritative player center position (metres)
    Vec3f velocity_hu      = {};    // authoritative velocity (Source units/s)
    float cur_foot_off     = 1.00f; // smoothly interpolated standing/crouched foot offset
    float aux_power        = 100.0f;// HL2 Aux Power (0..100) for HUD bar
    bool  initialized      = false;
    bool  on_ground        = true;
    bool  was_on_ground    = true;
    bool  jumped_this_tick = false;
    bool  abh_triggered    = false;
    bool  afh_triggered    = false;
    bool  ramp_launched    = false;
    bool  surfing          = false;
    Vec3f surf_normal      = {0.0f, 0.0f, 1.0f};
    int   bhop_chain       = 0;
    float ground_grace_sec = 0.0f;
    float peak_speed_hu    = 0.0f;
};

class SourceMovementSim {
public:
    SourceMoveParams params{};
    SourceMoveState  state{};

    void reset(Vec3f pos_m = {}, Vec3f vel_m = {}, bool on_ground = true) noexcept
    {
        state = {};
        state.pos_m = pos_m;
        state.velocity_hu = {
            vel_m.x * kMetersToHu,
            vel_m.y * kMetersToHu,
            vel_m.z * kMetersToHu
        };
        state.cur_foot_off = params.stand_foot_off;
        state.aux_power = 100.0f;
        state.initialized = true;
        state.on_ground = on_ground;
        state.was_on_ground = on_ground;
    }

    // Runs smooth sub-stepped Source SDK 2013 physics + GTA VI world collision.
    // Returns authoritative new player position (state.pos_m) and velocity in m/s.
    Vec3f step(Vec3f host_pos_m, const SourceMoveInput& in, float dt, const WorldCollision& col) noexcept
    {
        dt = std::clamp(dt, 0.001f, 0.05f);

        // Initialize or resync if game teleported player externally (e.g. respawn/mission/trainer)
        if (!state.initialized) {
            reset(host_pos_m, {}, true);
        } else {
            float dx = host_pos_m.x - state.pos_m.x;
            float dy = host_pos_m.y - state.pos_m.y;
            float dz = host_pos_m.z - state.pos_m.z;
            if ((dx * dx + dy * dy + dz * dz) > 25.0f) { // > 5 m external teleport
                reset(host_pos_m, {}, true);
            }
        }

        state.jumped_this_tick = false;
        state.abh_triggered = false;
        state.afh_triggered = false;
        state.ramp_launched = false;

        // Sub-step at <= 1/60s for rock-solid Source/GoldSrc physics even at 30-40 FPS!
        const int steps = (dt > 0.017f) ? 2 : 1;
        const float sub_dt = dt / static_cast<float>(steps);
        for (int s = 0; s < steps; ++s) {
            SourceMoveInput sub_in = in;
            if (s > 0) sub_in.jump_pressed = false;
            step_once(sub_in, sub_dt, col);
        }

        // Smooth Aux Power bar (recharges quickly so sprinting stays fun)
        const bool sprinting_now = in.sprint_held && !in.duck_held &&
            (std::fabs(in.forward_move) > 0.1f || std::fabs(in.side_move) > 0.1f);
        if (sprinting_now && state.on_ground) {
            state.aux_power = std::max(10.0f, state.aux_power - 9.0f * dt);
        } else {
            state.aux_power = std::min(100.0f, state.aux_power + 28.0f * dt);
        }

        return {
            state.velocity_hu.x * kHuToMeters,
            state.velocity_hu.y * kHuToMeters,
            state.velocity_hu.z * kHuToMeters
        };
    }

    [[nodiscard]] float horiz_speed_hu() const noexcept { return len_2d(state.velocity_hu); }
    [[nodiscard]] Vec3f pos_m() const noexcept { return state.pos_m; }

private:
    static float len_2d(Vec3f v) noexcept { return std::sqrt(v.x * v.x + v.y * v.y); }

    static Vec3f normalize_2d(Vec3f v) noexcept
    {
        const float l = std::sqrt(v.x * v.x + v.y * v.y);
        if (l < 1e-5f) return {0.0f, 1.0f, 0.0f};
        return {v.x / l, v.y / l, 0.0f};
    }

    static Vec3f clip_velocity(Vec3f vel, Vec3f normal, float overbounce = 1.01f) noexcept
    {
        float backoff = vel.x * normal.x + vel.y * normal.y + vel.z * normal.z;
        if (backoff < 0.0f) backoff *= overbounce;
        else backoff /= overbounce;
        return {
            vel.x - normal.x * backoff,
            vel.y - normal.y * backoff,
            vel.z - normal.z * backoff
        };
    }

    void step_once(const SourceMoveInput& in, float dt, const WorldCollision& col) noexcept
    {
        state.was_on_ground = state.on_ground;

        // Smoothly interpolate crouch eye height (instant crouch-jump foot tuck in air!)
        const float target_foot = in.duck_held ? params.duck_foot_off : params.stand_foot_off;
        const float prev_foot = state.cur_foot_off;
        const float interp = std::clamp(dt * 16.0f, 0.0f, 1.0f);
        state.cur_foot_off += (target_foot - state.cur_foot_off) * interp;
        if (state.on_ground) {
            // Keep feet planted while lowering/raising camera smoothly
            state.pos_m.z += (state.cur_foot_off - prev_foot);
        }

        Vec3f fwd = normalize_2d(in.view_forward);
        Vec3f right = normalize_2d(in.view_right);

        float maxspeed = params.norm_speed;
        if (in.sprint_held && !in.duck_held) maxspeed = params.sprint_speed;
        else if (in.walk_held && !in.duck_held) maxspeed = params.walk_speed;
        const float effective_maxspeed = in.duck_held ? (maxspeed * params.duck_scale) : maxspeed;

        // Bhop chain grace timer
        if (state.on_ground) {
            if (!state.was_on_ground) {
                state.ground_grace_sec = 0.09f;
            } else {
                state.ground_grace_sec = std::max(0.0f, state.ground_grace_sec - dt);
                if (state.ground_grace_sec <= 0.0f) {
                    state.bhop_chain = 0;
                }
            }
        }

        // Check jump BEFORE ground friction (exact Source engine order -> 0 speed loss on frame-1 bhop!)
        const bool want_jump = params.auto_bhop ? (in.jump_held || in.jump_pressed) : in.jump_pressed;
        if (state.on_ground && want_jump) {
            // Exact Valve HL2 Orange Box: when ducked, m_flMaxSpeed is ALREADY duck-scaled (63.33 hu/s)!
            // This gives authentic explosive crouch-ABH backwards AND crouch-AFH (S-tap + jump) forwards!
            do_hl2_jump(in, fwd, effective_maxspeed);
        }

        if (state.on_ground) {
            apply_friction(dt);
            walk_move(in, fwd, right, effective_maxspeed, dt);
            state.velocity_hu.z = 0.0f;
        } else {
            air_move(in, fwd, right, effective_maxspeed, dt);
            // Half-step gravity (exact Source StartGravity + FinishGravity midpoint integration!)
            state.velocity_hu.z -= params.gravity * 0.5f * dt;
        }

        // Clamp speed for world streaming safety
        const float horiz = len_2d(state.velocity_hu);
        if (horiz > params.max_velocity) {
            const float s = params.max_velocity / horiz;
            state.velocity_hu.x *= s;
            state.velocity_hu.y *= s;
        }
        state.velocity_hu.z = std::clamp(state.velocity_hu.z, -2200.0f, 1500.0f);

        // Move & resolve world collision (walls, step-up curbs/stairs, surf ramps, ceiling, ground/slopes)
        move_and_collide(in, fwd, right, dt, col);

        // Second half of midpoint gravity if still airborne
        if (!state.on_ground) {
            state.velocity_hu.z -= params.gravity * 0.5f * dt;
        }

        state.peak_speed_hu = std::max(state.peak_speed_hu, len_2d(state.velocity_hu));
    }

    void apply_surf_slide(Vec3f n, Vec3f wishdir, float dt) noexcept
    {
        state.on_ground = false;
        state.surfing = true;
        state.surf_normal = n;

        // Full 3D Source ClipVelocity onto the ramp plane (converts gravity & strafe into smooth ramp glide!)
        state.velocity_hu = clip_velocity(state.velocity_hu, n, 1.005f);

        // Classic Source surf momentum gain when strafing into the ramp (A/D into slope)
        const float into_ramp = -(wishdir.x * n.x + wishdir.y * n.y);
        const float hspd = len_2d(state.velocity_hu);
        if (into_ramp > 0.12f && hspd > 40.0f) {
            // Project current horizontal heading onto the ramp plane tangent
            Vec3f tang = {state.velocity_hu.x / hspd, state.velocity_hu.y / hspd, 0.0f};
            // Subtract normal component so boost strictly follows the ramp face
            float tn = tang.x * n.x + tang.y * n.y + tang.z * n.z;
            tang.x -= n.x * tn;
            tang.y -= n.y * tn;
            tang.z -= n.z * tn;
            float tl = std::sqrt(tang.x * tang.x + tang.y * tang.y + tang.z * tang.z);
            if (tl > 1e-4f) {
                tang.x /= tl; tang.y /= tl; tang.z /= tl;
                // Stronger boost on steeper ramps (typical 45 deg surf ramp: 1 - 0.707 = 0.293)
                float slope_factor = std::clamp((1.0f - n.z) * 2.4f, 0.35f, 1.35f);
                float surf_accel = 290.0f * slope_factor * into_ramp * dt;
                state.velocity_hu.x += tang.x * surf_accel;
                state.velocity_hu.y += tang.y * surf_accel;
                state.velocity_hu.z += tang.z * surf_accel;
            }
        }
    }

    void move_and_collide(const SourceMoveInput& in, Vec3f fwd, Vec3f right, float dt, const WorldCollision& col) noexcept
    {
        const bool was_surfing = state.surfing;
        const Vec3f prev_surf_n = state.surf_normal;
        state.surfing = false;

        Vec3f wishdir{};
        {
            Vec3f wv{
                fwd.x * in.forward_move + right.x * in.side_move,
                fwd.y * in.forward_move + right.y * in.side_move,
                0.0f
            };
            float wl = len_2d(wv);
            if (wl > 1e-4f) wishdir = {wv.x / wl, wv.y / wl, 0.0f};
        }

        float vx_m = state.velocity_hu.x * kHuToMeters;
        float vy_m = state.velocity_hu.y * kHuToMeters;
        float vz_m = state.velocity_hu.z * kHuToMeters;

        // 1. Horizontal movement with up to 2 slide iterations + Source Step-Up + Ramp Surf
        float rem_dt = dt;
        for (int iter = 0; iter < 2 && rem_dt > 1e-5f; ++iter) {
            float dx = vx_m * rem_dt;
            float dy = vy_m * rem_dt;
            float move_len = std::sqrt(dx * dx + dy * dy);
            if (move_len < 1e-5f) break;

            if (!col.raycast) {
                state.pos_m.x += dx;
                state.pos_m.y += dy;
                break;
            }

            float dir_x = dx / move_len;
            float dir_y = dy / move_len;
            float probe_dist = move_len + params.player_radius * 1.55f;

            const float feet_z = state.pos_m.z - state.cur_foot_off;
            // Probe at shin (+0.28m) and chest (+1.15m) above feet
            Vec3f lo_from{state.pos_m.x, state.pos_m.y, feet_z + 0.28f};
            Vec3f lo_to  {state.pos_m.x + dir_x * probe_dist, state.pos_m.y + dir_y * probe_dist, feet_z + 0.28f};
            Vec3f hi_from{state.pos_m.x, state.pos_m.y, feet_z + 1.15f};
            Vec3f hi_to  {state.pos_m.x + dir_x * probe_dist, state.pos_m.y + dir_y * probe_dist, feet_z + 1.15f};

            TraceHit hit_lo = col.raycast(col.ctx, lo_from, lo_to);
            TraceHit hit_hi = col.raycast(col.ctx, hi_from, hi_to);

            // Check automatic Source Step-Up if only shin hit and step height is clear!
            if (hit_lo.hit && !hit_hi.hit && hit_lo.normal.z < 0.7f) {
                Vec3f step_from{state.pos_m.x, state.pos_m.y, feet_z + params.step_height_m + 0.15f};
                Vec3f step_to  {state.pos_m.x + dir_x * probe_dist, state.pos_m.y + dir_y * probe_dist, feet_z + params.step_height_m + 0.15f};
                TraceHit hit_step = col.raycast(col.ctx, step_from, step_to);
                if (!hit_step.hit) {
                    // Curb / stair clear! Step forward and let ground snap lift feet smoothly
                    state.pos_m.x += dx;
                    state.pos_m.y += dy;
                    state.pos_m.z += 0.18f;
                    break;
                }
            }

            // Pick closest horizontal wall hit
            TraceHit wall{};
            if (hit_lo.hit && hit_hi.hit) {
                wall = (hit_lo.fraction <= hit_hi.fraction) ? hit_lo : hit_hi;
            } else if (hit_lo.hit) {
                wall = hit_lo;
            } else if (hit_hi.hit) {
                wall = hit_hi;
            }

            if (!wall.hit || wall.normal.z >= 0.72f) {
                // If hitting a sloped ramp face head-on at high speed, launch SKY-HIGH!
                if (wall.hit && wall.normal.z >= 0.25f && wall.normal.z < 0.96f) {
                    float hspd = len_2d(state.velocity_hu);
                    float nxy = len_2d(wall.normal);
                    float uphill = -(state.velocity_hu.x * wall.normal.x + state.velocity_hu.y * wall.normal.y);
                    float align = (hspd > 1e-4f && nxy > 1e-4f) ? (uphill / (hspd * nxy)) : 0.0f;
                    if (uphill > 45.0f && align > 0.55f && hspd > 240.0f) {
                        float vz = std::clamp((uphill / std::max(wall.normal.z, 0.35f)) * 1.55f, 260.0f, 1380.0f);
                        state.velocity_hu.z = std::max(state.velocity_hu.z, vz);
                        state.on_ground = false;
                        state.pos_m.z += 0.22f;
                        state.ramp_launched = true;
                    }
                }
                // Clear path (or walkable slope handled by ground snap)
                state.pos_m.x += dx;
                state.pos_m.y += dy;
                break;
            }

            // Sloped ramp / roof / cliff face (0.18 <= normal.z < 0.72): head-on -> Ramp Launch, angled/side -> SOURCE SURF!
            if (wall.normal.z >= 0.18f) {
                float hspd = len_2d(state.velocity_hu);
                float nxy = len_2d(wall.normal);
                float uphill = -(state.velocity_hu.x * wall.normal.x + state.velocity_hu.y * wall.normal.y);
                float align = (hspd > 1e-4f && nxy > 1e-4f) ? (uphill / (hspd * nxy)) : 0.0f;
                const bool head_on_launch = (uphill > 55.0f && align > 0.65f && hspd > 240.0f && std::fabs(in.side_move) < 0.5f);
                if (head_on_launch) {
                    float vz = std::clamp((uphill / std::max(wall.normal.z, 0.35f)) * 1.45f, 280.0f, 1380.0f);
                    state.velocity_hu.z = std::max(state.velocity_hu.z, vz);
                    state.on_ground = false;
                    state.pos_m.x += dx * 0.65f;
                    state.pos_m.y += dy * 0.65f;
                    state.pos_m.z += 0.28f;
                    state.ramp_launched = true;
                    break;
                } else {
                    // Authentic Source Ramp Surfing! Slide smoothly in 3D along the ramp plane!
                    Vec3f wn = normalize_2d(wall.normal);
                    float perp_dist = (state.pos_m.x - wall.point.x) * wn.x + (state.pos_m.y - wall.point.y) * wn.y;
                    if (perp_dist < params.player_radius) {
                        float push = params.player_radius - perp_dist;
                        state.pos_m.x += wn.x * push;
                        state.pos_m.y += wn.y * push;
                    }
                    apply_surf_slide(wall.normal, wishdir, rem_dt);
                    vx_m = state.velocity_hu.x * kHuToMeters;
                    vy_m = state.velocity_hu.y * kHuToMeters;
                    vz_m = state.velocity_hu.z * kHuToMeters;
                    state.pos_m.x += vx_m * rem_dt;
                    state.pos_m.y += vy_m * rem_dt;
                    break;
                }
            }

            // Advance up to wall minus perpendicular player radius along ray
            Vec3f wn = normalize_2d(wall.normal);
            float cos_inc = std::max(0.25f, -(dir_x * wn.x + dir_y * wn.y));
            float hit_dist = wall.fraction * probe_dist;
            float standoff_along_ray = (params.player_radius + 0.02f) / cos_inc;
            float safe_move = std::max(0.0f, hit_dist - standoff_along_ray);
            state.pos_m.x += dir_x * safe_move;
            state.pos_m.y += dir_y * safe_move;

            // Keep first-person camera cleanly player_radius away from wall plane
            float perp_dist = (state.pos_m.x - wall.point.x) * wn.x + (state.pos_m.y - wall.point.y) * wn.y;
            if (perp_dist < params.player_radius) {
                float push = params.player_radius - perp_dist;
                state.pos_m.x += wn.x * push;
                state.pos_m.y += wn.y * push;
            }

            // Slide smoothly along wall (ClipVelocity in XY plane)
            Vec3f clipped = clip_velocity({vx_m, vy_m, 0.0f}, wn, 1.01f);
            vx_m = clipped.x;
            vy_m = clipped.y;
            state.velocity_hu.x = vx_m * kMetersToHu;
            state.velocity_hu.y = vy_m * kMetersToHu;

            float used_frac = (move_len > 1e-5f) ? std::clamp(safe_move / move_len, 0.0f, 1.0f) : 1.0f;
            rem_dt *= (1.0f - used_frac);
        }

        // Side surf-ramp probe when airborne and strafing (A/D) or continuing a surf!
        if (!state.surfing && !state.on_ground && col.raycast &&
            (was_surfing || std::fabs(in.side_move) > 0.1f)) {
            Vec3f sdir = (std::fabs(in.side_move) > 0.1f)
                ? Vec3f{right.x * in.side_move, right.y * in.side_move, 0.0f}
                : Vec3f{-prev_surf_n.x, -prev_surf_n.y, 0.0f};
            float sl = len_2d(sdir);
            if (sl > 1e-4f) {
                sdir.x /= sl; sdir.y /= sl;
                const float fz = state.pos_m.z - state.cur_foot_off;
                Vec3f s_from{state.pos_m.x, state.pos_m.y, fz + 0.38f};
                Vec3f s_to  {state.pos_m.x + sdir.x * (params.player_radius + 0.35f),
                             state.pos_m.y + sdir.y * (params.player_radius + 0.35f),
                             fz + 0.12f};
                TraceHit sh = col.raycast(col.ctx, s_from, s_to);
                if (sh.hit && sh.normal.z >= 0.18f && sh.normal.z < 0.78f) {
                    apply_surf_slide(sh.normal, wishdir, dt);
                    vz_m = state.velocity_hu.z * kHuToMeters;
                }
            }
        }

        // 2. Vertical movement + ceiling + ground/slope resolution
        float next_z = state.pos_m.z + vz_m * dt;

        // Ceiling check when moving upward
        if (vz_m > 0.0f && col.raycast) {
            Vec3f head_from{state.pos_m.x, state.pos_m.y, state.pos_m.z + 0.15f};
            Vec3f head_to  {state.pos_m.x, state.pos_m.y, next_z + 0.85f};
            TraceHit ceil = col.raycast(col.ctx, head_from, head_to);
            if (ceil.hit && ceil.normal.z < -0.5f) {
                next_z = std::min(next_z, ceil.point.z - 0.85f);
                state.velocity_hu.z = 0.0f;
                vz_m = 0.0f;
            }
        }

        state.pos_m.z = next_z;

        // Ground detection (raycast first so roofs/bridges/interiors work, ground_z fallback)
        bool found_ground = false;
        float g_z = 0.0f;
        Vec3f g_norm{0.0f, 0.0f, 1.0f};

        const float probe_top = state.pos_m.z + 0.40f;
        const float probe_bot = state.pos_m.z - state.cur_foot_off - (state.on_ground ? 0.55f : 0.25f);

        if (col.raycast) {
            TraceHit gh = col.raycast(col.ctx,
                {state.pos_m.x, state.pos_m.y, probe_top},
                {state.pos_m.x, state.pos_m.y, probe_bot});
            if (gh.hit) {
                found_ground = true;
                g_z = gh.point.z;
                g_norm = gh.normal;
            }
        }
        if (!found_ground && col.ground_z) {
            float fz = 0.0f;
            Vec3f fn{0.0f, 0.0f, 1.0f};
            if (col.ground_z(col.ctx, {state.pos_m.x, state.pos_m.y, probe_top}, &fz, &fn)) {
                if (fz >= probe_bot - 0.5f && fz <= probe_top) {
                    found_ground = true;
                    g_z = fz;
                    g_norm = fn;
                }
            }
        }

        const float feet_z = state.pos_m.z - state.cur_foot_off;
        if (found_ground && vz_m <= 0.15f) {
            const float dist_to_ground = feet_z - g_z;
            const bool snap_down = state.on_ground && (dist_to_ground <= params.step_height_m) && (dist_to_ground >= -params.step_height_m - 0.25f);
            const bool land_now  = !state.on_ground && (dist_to_ground <= 0.08f) && (dist_to_ground >= -1.2f);

            if (snap_down || land_now) {
                const float hspd = len_2d(state.velocity_hu);
                const float nxy = len_2d(g_norm);
                const float uphill = -(state.velocity_hu.x * g_norm.x + state.velocity_hu.y * g_norm.y);
                const float align = (hspd > 1e-4f && nxy > 1e-4f) ? (uphill / (hspd * nxy)) : 0.0f;
                const float into_slope = -(wishdir.x * g_norm.x + wishdir.y * g_norm.y);

                // Source Surf on steep slopes (<44 deg normal.z < 0.72) OR angled/side surfing on medium slopes (0.72..0.88)!
                const bool steep_surf = (g_norm.z >= 0.18f && g_norm.z < 0.72f);
                const bool medium_surf = (g_norm.z >= 0.72f && g_norm.z < 0.88f && hspd > 200.0f &&
                                          (into_slope > 0.25f || was_surfing) && std::fabs(in.side_move) > 0.1f &&
                                          std::fabs(in.forward_move) < 0.5f);

                // HL2 Ramp-Launch: hitting ramp head-on uphill at high speed launches you sky-high!
                if (g_norm.z >= 0.30f && g_norm.z < 0.97f && !medium_surf &&
                    uphill > 45.0f && align > 0.55f && hspd > 250.0f) {
                    float mult = (hspd > 500.0f || state.jumped_this_tick) ? 1.75f : 1.40f;
                    float launch_vz = std::clamp((uphill / std::max(g_norm.z, 0.35f)) * mult, 240.0f, 1380.0f);
                    state.pos_m.z = std::max(state.pos_m.z, g_z + state.cur_foot_off + 0.16f);
                    state.velocity_hu.z = std::max(state.velocity_hu.z, launch_vz);
                    state.on_ground = false;
                    state.ramp_launched = true;
                    return;
                }
                if (steep_surf || medium_surf) {
                    // Authentic Source SURF slide along slope (0 ground friction, smooth glide + acceleration!)
                    state.pos_m.z = std::max(state.pos_m.z, g_z + state.cur_foot_off);
                    apply_surf_slide(g_norm, wishdir, dt);
                } else if (g_norm.z >= 0.68f) {
                    // Walkable ground / ramp / stairs
                    state.pos_m.z = g_z + state.cur_foot_off;
                    state.on_ground = true;
                    state.velocity_hu.z = 0.0f;
                } else {
                    // Near-vertical cliff -> slide off without sticking
                    state.pos_m.z = std::max(state.pos_m.z, g_z + state.cur_foot_off);
                    state.on_ground = false;
                    state.velocity_hu = clip_velocity(state.velocity_hu, g_norm, 1.01f);
                }
            } else if (dist_to_ground > params.step_height_m) {
                // Walked off a ledge -> smoothly enter airborne state
                state.on_ground = false;
            }
        } else {
            state.on_ground = false;
        }
    }

    void do_hl2_jump(const SourceMoveInput& in, Vec3f fwd, float maxspeed) noexcept
    {
        state.on_ground = false;
        state.jumped_this_tick = true;
        state.bhop_chain++;

        // Exact Source HL2 / GoldSrc HL1 jump impulse
        state.velocity_hu.z = params.jump_impulse;

        // HL1 WON snappy prestrafe / opening hop boost (up to 460 u/s, then pure uncapped air-strafe!)
        if (params.mode == MoveMode::HL1Won) {
            float hspd = len_2d(state.velocity_hu);
            if (hspd > 150.0f && hspd < 460.0f && (std::fabs(in.forward_move) > 0.1f || std::fabs(in.side_move) > 0.1f)) {
                float target = std::min(460.0f, hspd * 1.12f);
                float sc = target / hspd;
                state.velocity_hu.x *= sc;
                state.velocity_hu.y *= sc;
            }
        }

        // Exact Valve Orange Box HL2 CheckJumpButton speed-boost + ABH bug!
        if (!params.classic_bhop) {
            const float flSpeedBoostPerc = (!in.sprint_held && !in.duck_held) ? 0.5f : 0.1f;
            float flSpeedAddition = std::fabs(in.forward_move * maxspeed * flSpeedBoostPerc);
            const float flMaxSpeed = maxspeed + (maxspeed * flSpeedBoostPerc);
            const float flNewSpeed = flSpeedAddition + len_2d(state.velocity_hu);

            if (flNewSpeed > flMaxSpeed) {
                flSpeedAddition -= (flNewSpeed - flMaxSpeed);
            }
            if (in.forward_move < 0.0f) {
                flSpeedAddition *= -1.0f;
            }

            const float dot_fwd = state.velocity_hu.x * fwd.x + state.velocity_hu.y * fwd.y;
            if (params.enable_abh) {
                // ABH: moving opposite to view forward while speed clamp fires negatively -> accelerates BACKWARDS!
                if (dot_fwd < -50.0f && flSpeedAddition < -10.0f) {
                    state.abh_triggered = true;
                }
                // AFH (Accelerated Forward Hopping): moving FORWARD while tapping S (forward_move < 0)
                // flips the negative speed clamp to POSITIVE -> accelerates EVEN FASTER FORWARDS!
                if (dot_fwd > 50.0f && in.forward_move < -0.1f && flSpeedAddition > 30.0f) {
                    state.afh_triggered = true;
                }
                state.velocity_hu.x += fwd.x * flSpeedAddition;
                state.velocity_hu.y += fwd.y * flSpeedAddition;
            } else if (flNewSpeed > flMaxSpeed && len_2d(state.velocity_hu) > 1e-3f) {
                const float s = flMaxSpeed / len_2d(state.velocity_hu);
                state.velocity_hu.x *= s;
                state.velocity_hu.y *= s;
            }
        }
    }

    void apply_friction(float dt) noexcept
    {
        const float speed = len_2d(state.velocity_hu);
        if (speed < 0.1f) {
            state.velocity_hu.x = 0.0f;
            state.velocity_hu.y = 0.0f;
            return;
        }
        const float control = (speed < params.stop_speed) ? params.stop_speed : speed;
        const float drop = control * params.friction * dt;
        float newspeed = std::max(0.0f, speed - drop);
        const float scale = newspeed / speed;
        state.velocity_hu.x *= scale;
        state.velocity_hu.y *= scale;
    }

    void accelerate(Vec3f wishdir, float wishspeed, float accel, float dt) noexcept
    {
        const float currentspeed = state.velocity_hu.x * wishdir.x + state.velocity_hu.y * wishdir.y;
        const float addspeed = wishspeed - currentspeed;
        if (addspeed <= 0.0f) return;
        float accelspeed = std::min(accel * dt * wishspeed, addspeed);
        state.velocity_hu.x += accelspeed * wishdir.x;
        state.velocity_hu.y += accelspeed * wishdir.y;
    }

    void walk_move(const SourceMoveInput& in, Vec3f fwd, Vec3f right, float maxspeed, float dt) noexcept
    {
        Vec3f wishvel = {
            fwd.x * (in.forward_move * maxspeed) + right.x * (in.side_move * maxspeed),
            fwd.y * (in.forward_move * maxspeed) + right.y * (in.side_move * maxspeed),
            0.0f
        };
        float wishspeed = len_2d(wishvel);
        Vec3f wishdir = (wishspeed > 1e-4f) ? Vec3f{wishvel.x / wishspeed, wishvel.y / wishspeed, 0.0f} : Vec3f{};
        if (wishspeed > maxspeed) wishspeed = maxspeed;
        accelerate(wishdir, wishspeed, params.accelerate, dt);
    }

    void air_move(const SourceMoveInput& in, Vec3f fwd, Vec3f right, float maxspeed, float dt) noexcept
    {
        Vec3f wishvel = {
            fwd.x * (in.forward_move * maxspeed) + right.x * (in.side_move * maxspeed),
            fwd.y * (in.forward_move * maxspeed) + right.y * (in.side_move * maxspeed),
            0.0f
        };
        float wishspeed = len_2d(wishvel);
        Vec3f wishdir = (wishspeed > 1e-4f) ? Vec3f{wishvel.x / wishspeed, wishvel.y / wishspeed, 0.0f} : Vec3f{};
        if (wishspeed > maxspeed) wishspeed = maxspeed;

        // Exact GoldSrc/Source AirAccelerate: wishspd capped at 30 hu/s, accel uses uncapped wishspeed!
        // During active Source SURF, raise air_accelerate for ultra-smooth CS:S / HL2 surf control!
        const float air_ref_spd = (params.mode == MoveMode::HL1Won || state.surfing) ? params.sprint_speed : wishspeed;
        const float eff_air_accel = state.surfing ? std::max(params.air_accelerate, 120.0f) : params.air_accelerate;
        const float eff_air_cap = (params.mode == MoveMode::HL1Won)
            ? (params.air_speed_cap * std::sqrt(std::clamp(100.0f * dt, 1.0f, 2.25f)))
            : (state.surfing ? 40.0f : params.air_speed_cap);
        const float wishspd_capped = std::min(wishspeed, eff_air_cap);
        const float currentspeed = state.velocity_hu.x * wishdir.x + state.velocity_hu.y * wishdir.y;
        const float addspeed = wishspd_capped - currentspeed;
        if (addspeed <= 0.0f) return;
        float accelspeed = std::min(eff_air_accel * air_ref_spd * dt, addspeed);
        const float prev_hspd = len_2d(state.velocity_hu);
        state.velocity_hu.x += accelspeed * wishdir.x;
        state.velocity_hu.y += accelspeed * wishdir.y;
        if (params.mode == MoveMode::HL1Won && prev_hspd > 300.0f &&
            std::fabs(in.side_move) > 0.1f && std::fabs(in.forward_move) < 0.1f) {
            // Smooth GoldSrc air-strafe feel: prevent accidental over-turn mouse sweep from braking speed
            const float new_hspd = len_2d(state.velocity_hu);
            if (new_hspd < prev_hspd && new_hspd > 1e-3f) {
                const float keep = prev_hspd / new_hspd;
                state.velocity_hu.x *= keep;
                state.velocity_hu.y *= keep;
            }
        }
    }
};

} // namespace g6hl2
