// Unit test / oracle for rewritten Source SDK 2013 HL2 kinematic movement + collision
#include <cassert>
#include <cmath>
#include <cstdio>
#include "../common/source_movement.hpp"

using namespace g6hl2;

// Synthetic flat floor at z=0.0m, plus optional vertical wall at y=50.0m
static TraceHit flat_floor_ray(void* ctx, Vec3f from, Vec3f to) {
    bool has_wall = (ctx != nullptr);
    TraceHit out{};
    // Check flat floor z = 0
    if (from.z > 0.0f && to.z <= 0.0f) {
        float t = from.z / (from.z - to.z);
        out.hit = true;
        out.fraction = t;
        out.point = {from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, 0.0f};
        out.normal = {0.0f, 0.0f, 1.0f};
    }
    // Check wall at y = 5.0m (facing -Y)
    if (has_wall && from.y < 5.0f && to.y >= 5.0f) {
        float t = (5.0f - from.y) / (to.y - from.y);
        if (!out.hit || t < out.fraction) {
            out.hit = true;
            out.fraction = t;
            out.point = {from.x + (to.x - from.x) * t, 5.0f, from.z + (to.z - from.z) * t};
            out.normal = {0.0f, -1.0f, 0.0f};
        }
    }
    return out;
}

static bool flat_ground_z(void*, Vec3f, float* out_z, Vec3f* out_n) {
    if (out_z) *out_z = 0.0f;
    if (out_n) *out_n = {0.0f, 0.0f, 1.0f};
    return true;
}

int main() {
    WorldCollision floor_col{flat_floor_ray, flat_ground_z, nullptr};

    // 1. Sprint reaches 320 hu/s AND smoothly moves forward > 7 meters in 1 second!
    {
        SourceMovementSim sim;
        sim.reset({0, 0, 1.0f}, {}, true);
        SourceMoveInput in{};
        in.forward_move = 1.0f;
        in.sprint_held = true;
        in.view_forward = {0.0f, 1.0f, 0.0f};
        in.view_right   = {1.0f, 0.0f, 0.0f};
        for (int i = 0; i < 60; ++i) {
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, floor_col);
        }
        std::printf("[TEST] Sprint: vel=%.1f hu/s, dist_y=%.2f m\n", sim.horiz_speed_hu(), sim.pos_m().y);
        assert(sim.horiz_speed_hu() > 315.0f && sim.horiz_speed_hu() <= 325.0f);
        assert(sim.pos_m().y > 7.0f);
    }

    // 2. Real Auto-Bhop + Air-Strafe moves smoothly across floor (NEVER jumps in place!)
    {
        SourceMovementSim sim;
        sim.reset({0, 0, 1.0f}, {0, 320.0f * kHuToMeters, 0}, true);
        sim.params.classic_bhop = true;
        float yaw = 0.0f;
        int jumps = 0;
        for (int i = 0; i < 180; ++i) {
            yaw += 0.012f * ((i / 30) % 2 == 0 ? 1.0f : -1.0f);
            SourceMoveInput in{};
            in.side_move = ((i / 30) % 2 == 0) ? 1.0f : -1.0f;
            in.jump_held = true;
            in.view_forward = {std::sin(yaw), std::cos(yaw), 0.0f};
            in.view_right   = {std::cos(yaw), -std::sin(yaw), 0.0f};
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, floor_col);
            if (sim.state.jumped_this_tick) jumps++;
        }
        std::printf("[TEST] Bhop+Strafe: jumps=%d, vel=%.1f hu/s, dist_y=%.2f m\n",
                    jumps, sim.horiz_speed_hu(), sim.pos_m().y);
        assert(jumps >= 3);
        assert(sim.horiz_speed_hu() > 360.0f);
        assert(sim.pos_m().y > 22.0f);
    }

    // 3. Real Steam HL2 Orange Box ABH across flat floor!
    {
        SourceMovementSim sim;
        sim.reset({0, 0, 1.0f}, {0, 320.0f * kHuToMeters, 0}, true);
        SourceMoveInput in{};
        in.forward_move = 0.0f;
        in.view_forward = {0.0f, -1.0f, 0.0f}; // facing opposite to +Y velocity!
        in.view_right   = {-1.0f, 0.0f, 0.0f};
        in.duck_held    = true;
        in.jump_held    = true;
        int abh_hits = 0;
        for (int i = 0; i < 240; ++i) {
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, floor_col);
            if (sim.state.abh_triggered) {
                abh_hits++;
                std::printf("[TEST] ABH #%d: vel=%.1f hu/s, y=%.1f m\n",
                            abh_hits, sim.horiz_speed_hu(), sim.pos_m().y);
            }
        }
        assert(abh_hits >= 4);
        assert(sim.horiz_speed_hu() > 1500.0f);
        assert(sim.pos_m().y > 60.0f);
    }

    // 4. Real Steam HL2 AFH (Accelerated Forward Hopping — turn forward + tap S + crouch-jump!)
    {
        SourceMovementSim sim;
        sim.reset({0, 0, 1.0f}, {0, 320.0f * kHuToMeters, 0}, true);
        SourceMoveInput in{};
        in.forward_move = -1.0f; // tap S while moving forward!
        in.view_forward = {0.0f, 1.0f, 0.0f}; // facing FORWARD (+Y, same as velocity!)
        in.view_right   = {1.0f, 0.0f, 0.0f};
        in.duck_held    = true;
        in.jump_held    = true;
        int afh_hits = 0;
        for (int i = 0; i < 180; ++i) {
            // Exact real HL2 AFH technique: tap S right on landing/jump timing, release in air!
            in.forward_move = sim.state.on_ground ? -1.0f : 0.0f;
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, floor_col);
            if (sim.state.afh_triggered) {
                afh_hits++;
                std::printf("[TEST] AFH (S-tap forward) #%d: vel=%.1f hu/s, y=%.1f m\n",
                            afh_hits, sim.horiz_speed_hu(), sim.pos_m().y);
            }
        }
        std::fflush(stdout);
        assert(afh_hits >= 3);
        assert(sim.horiz_speed_hu() > 1500.0f);
    }

    // 5. Wall-slide (ClipVelocity) stops Y at wall (y=5.0m) while sliding smoothly along +X!
    {
        int wall_tag = 1;
        WorldCollision wall_col{flat_floor_ray, flat_ground_z, &wall_tag};
        SourceMovementSim sim;
        sim.reset({0, 3.5f, 1.0f}, {}, true);
        SourceMoveInput in{};
        in.forward_move = 1.0f;
        in.side_move    = 1.0f; // diagonal toward wall + right
        in.sprint_held  = true;
        in.view_forward = {0.0f, 1.0f, 0.0f};
        in.view_right   = {1.0f, 0.0f, 0.0f};
        for (int i = 0; i < 60; ++i) {
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, wall_col);
        }
        std::printf("[TEST] Wall-slide: x=%.2f m (slid right), y=%.2f m (stopped < 5.0)\n",
                    sim.pos_m().x, sim.pos_m().y);
        std::fflush(stdout);
        assert(sim.pos_m().y < 4.80f);
        assert(sim.pos_m().x > 3.5f);
    }

    // 6. High-speed HL2 Ramp Launch (hitting a 30-degree ramp at 600 hu/s launches sky-high!)
    {
        auto ramp_ray = [](void*, Vec3f from, Vec3f to) -> TraceHit {
            // 30-degree ramp starting at y=1.0m going up in +Y: z = max(0, (y - 1.0) * 0.577)
            auto surf_z = [](float y) { return (y > 1.0f && y < 6.0f) ? (y - 1.0f) * 0.57735f : 0.0f; };
            TraceHit out{};
            float z0 = surf_z(from.y), z1 = surf_z(to.y);
            if (from.z >= z0 && to.z <= z1) {
                float denom = (from.z - z0) - (to.z - z1);
                float t = (std::fabs(denom) > 1e-5f) ? std::clamp((from.z - z0) / denom, 0.0f, 1.0f) : 0.0f;
                float hy = from.y + (to.y - from.y) * t;
                out.hit = true;
                out.fraction = t;
                out.point = {from.x + (to.x - from.x) * t, hy, surf_z(hy)};
                out.normal = (hy > 1.0f && hy < 6.0f) ? Vec3f{0.0f, -0.5f, 0.866025f} : Vec3f{0.0f, 0.0f, 1.0f};
            }
            return out;
        };
        WorldCollision ramp_col{ramp_ray, nullptr, nullptr};
        SourceMovementSim sim;
        sim.reset({0, 0.5f, 1.0f}, {0, 650.0f * kHuToMeters, 0}, true);
        SourceMoveInput in{};
        in.view_forward = {0.0f, 1.0f, 0.0f};
        in.view_right   = {1.0f, 0.0f, 0.0f};
        float peak_z = 0.0f;
        bool launched = false;
        for (int i = 0; i < 90; ++i) {
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, ramp_col);
            if (sim.state.ramp_launched) launched = true;
            peak_z = std::max(peak_z, sim.pos_m().z);
        }
        std::printf("[TEST] Ramp-Launch: launched=%d, peak_height=%.2f m\n", (int)launched, peak_z);
        std::fflush(stdout);
        assert(launched);
        assert(peak_z > 6.5f);
    }

    // 7. Half-Life 1 WON Bunnyhop (GoldSrc 320 base speed, 800 gravity, 268.33 jump, uncapped air-strafe!)
    {
        SourceMovementSim sim;
        sim.params.set_mode(MoveMode::HL1Won);
        sim.reset({0, 0, 1.0f}, {0, 320.0f * kHuToMeters, 0}, true);
        int jumps = 0;
        float peak_z = 0.0f;
        for (int i = 0; i < 240; ++i) {
            float dir = ((i / 30) % 2 == 0) ? 1.0f : -1.0f;
            // Classic HL1 WON perpendicular air-strafe (aim right along velocity heading -> dot(vel, wishdir) ~ 0)
            float vel_yaw = std::atan2(sim.state.velocity_hu.x, sim.state.velocity_hu.y);
            float yaw = vel_yaw;
            SourceMoveInput in{};
            in.side_move = dir;
            in.jump_held = true;
            in.view_forward = {std::sin(yaw), std::cos(yaw), 0.0f};
            in.view_right   = {std::cos(yaw), -std::sin(yaw), 0.0f};
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, floor_col);
            if (sim.state.jumped_this_tick) jumps++;
            peak_z = std::max(peak_z, sim.pos_m().z);
        }
        std::printf("[TEST] HL1 WON Bhop: jumps=%d, vel=%.1f hu/s, peak_jump=%.2f m, dist_y=%.2f m\n",
                    jumps, sim.horiz_speed_hu(), peak_z - 1.0f, sim.pos_m().y);
        std::fflush(stdout);
        assert(jumps >= 5);
        assert(peak_z - 1.0f > 1.05f); // GoldSrc 45 hu (~1.14m) jump height!
        assert(sim.horiz_speed_hu() > 600.0f);
    }

    // 8. Source Ramp Surf (45-deg side ramp z = x on right side -> holding D glides & accelerates along +Y!)
    {
        auto surf_ray = [](void*, Vec3f from, Vec3f to) -> TraceHit {
            TraceHit out{};
            // Ramp plane: z = x (normal = (-0.7071, 0, 0.7071)), extends along Y
            float f0 = from.z - from.x;
            float f1 = to.z - to.x;
            if (f0 >= -0.05f && f1 <= 0.0f && (f0 - f1) > 1e-5f) {
                float t = std::clamp(f0 / (f0 - f1), 0.0f, 1.0f);
                out.hit = true;
                out.fraction = t;
                out.point = {from.x + (to.x - from.x) * t, from.y + (to.y - from.y) * t, from.z + (to.z - from.z) * t};
                out.normal = {-0.70710678f, 0.0f, 0.70710678f};
            }
            return out;
        };
        WorldCollision surf_col{surf_ray, nullptr, nullptr};
        SourceMovementSim sim;
        // Start just above the 45-deg ramp moving forward along +Y at 320 hu/s
        sim.reset({2.0f, 0.0f, 3.05f}, {0.0f, 320.0f * kHuToMeters, -1.0f}, false);
        SourceMoveInput in{};
        in.side_move = 1.0f; // Hold D into the ramp on the right!
        in.view_forward = {0.0f, 1.0f, 0.0f};
        in.view_right   = {1.0f, 0.0f, 0.0f};
        int surf_ticks = 0;
        for (int i = 0; i < 120; ++i) {
            sim.step(sim.pos_m(), in, 1.0f / 60.0f, surf_col);
            if (sim.state.surfing) surf_ticks++;
        }
        std::printf("[TEST] Ramp-Surf: surf_ticks=%d, vel=%.1f hu/s, dist_y=%.2f m\n",
                    surf_ticks, sim.horiz_speed_hu(), sim.pos_m().y);
        std::fflush(stdout);
        assert(surf_ticks >= 90);
        assert(sim.horiz_speed_hu() >= 315.0f); // Smooth honest Source surf glide (0 friction loss, no fake 800 UPS spike!)
        assert(sim.pos_m().y > 15.0f);
    }

    std::printf("[PASS] All 8 rewritten Source/GoldSrc kinematic movement, surf & collision tests passed!\n");
    return 0;
}
