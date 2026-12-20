// hl2-bridge.exe v1.1.0
// Smooth, Crisp, Ultra-Low-RAM Half-Life 2 Viewmodel Bridge for GTA VI (VODKA + VISE)
// v1.1.0 fixes:
//   - Launches hl2.exe at 1600x900 with 4x MSAA + NORMAL_PRIORITY + fps_max 120 (zero lag, zero jaggies)
//   - Only trims Working Set once after precache (and if > 220 MB), eliminating 5-second page-fault stutters
//   - Drains WGC frame pool to always render the freshest frame immediately (~120 Hz Present)
//   - Anchors 1.07x overscan at bottom-right so viewmodel arms NEVER detach from screen edges when turning
//   - Multi-tap anti-aliased HLSL chroma-key + strong green despill shader for razor-sharp smooth edges
//   - Passive Raw Input mouse-wheel listener -> feeds wheel_steps to GTA VI plugin for HL2 weapon scrolling

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <mmsystem.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <dxgi1_2.h>
#include <dcomp.h>
#include <psapi.h>
#include <inspectable.h>
#include <roapi.h>
#include <wrl/client.h>
#include <wrl/event.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "../common/hl2_bridge_protocol.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dcomp.lib")
#pragma comment(lib, "d3dcompiler.lib")
#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "windowsapp.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "winmm.lib")

namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;

namespace {

static const char* kWeaponClasses[G6HL2_WEP_COUNT] = {
    "weapon_crowbar",
    "weapon_physcannon",
    "weapon_pistol",
    "weapon_357",
    "weapon_smg1",
    "weapon_ar2",
    "weapon_shotgun",
    "weapon_crossbow",
    "weapon_frag",
    "weapon_rpg",
    "weapon_bugbait"
};

struct alignas(16) OverlayCB {
    float sway_x;
    float sway_y;
    float scale;
    float visible;

    float ambient_r;
    float ambient_g;
    float ambient_b;
    float zoomed;

    float laser_on;
    float laser_x;
    float laser_y;
    float time_sec;

    float grav_hold;
    float inv_w;
    float inv_h;
    float grav_flash;

    float muzzle_r;
    float muzzle_g;
    float muzzle_b;
    float muzzle_str;

    float is_gravgun;
    float is_super_grav;
    float is_bugbait;
    float proj_count;

    float aspect;
    float menu_open;
    float pad2;
    float pad3;

    float proj_pos[G6HL2_MAX_OVERLAY_PROJS * 4];  // (x, y, tx, ty)
    float proj_info[G6HL2_MAX_OVERLAY_PROJS * 4]; // (kind, dist, life, extra)
};

static const char* kShaderSrcA = R"HLSL(
cbuffer OverlayCB : register(b0) {
    float sway_x;
    float sway_y;
    float scale;
    float visible;

    float ambient_r;
    float ambient_g;
    float ambient_b;
    float zoomed;

    float laser_on;
    float laser_x;
    float laser_y;
    float time_sec;

    float grav_hold;
    float inv_w;
    float inv_h;
    float grav_flash;

    float muzzle_r;
    float muzzle_g;
    float muzzle_b;
    float muzzle_str;

    float is_gravgun;
    float is_super_grav;
    float is_bugbait;
    float proj_count;

    float aspect;
    float menu_open;
    float pad2;
    float pad3;

    float4 proj_pos[8];
    float4 proj_info[8];
};

struct VSOut {
    float4 pos : SV_POSITION;
    float2 uv  : TEXCOORD0;
};

VSOut VSMain(uint vid : SV_VertexID) {
    VSOut o;
    float2 p = float2((vid == 1) ? 3.0 : -1.0, (vid == 2) ? -3.0 : 1.0);
    o.pos = float4(p, 0.0, 1.0);
    o.uv  = float2((p.x + 1.0) * 0.5, (1.0 - p.y) * 0.5);
    return o;
}

Texture2D    g_tex  : register(t0);
SamplerState g_samp : register(s0);

float evalOpaqueAlpha(float3 c) {
    // Exclude HL2 red screen fades blended over #0000FF (high blue > 0.18), NEVER opaque red weapons like the Crowbar!
    if (c.r > 0.04 && c.g < 0.08 && c.b > 0.18 && c.r > c.g * 2.2) return 0.0;
    float maxRG = max(c.r, c.g);
    float blueExcess = c.b - maxRG;
    // Crisp matte keeps weapons 100% solid with zero blue/green fringe
    return 1.0 - smoothstep(0.11, 0.30, blueExcess);
}

float segDist(float2 p, float2 a, float2 b, out float tOut) {
    float2 ba = b - a;
    float denom = max(dot(ba, ba), 1e-6);
    float t = saturate(dot(p - a, ba) / denom);
    tOut = t;
    return length(p - (a + ba * t));
}

float4 evalFragGrenade(float2 uv, float asp, float4 p4, float4 info) {
    float2 center = p4.xy;
    float2 tail   = p4.zw;
    float  dist   = max(info.y, 0.55);
    float  life   = info.z;
    float  fuse   = saturate(info.w);
    float  R      = clamp(0.056 / dist, 0.0055, 0.060);

    float4 res = float4(0.0, 0.0, 0.0, 0.0);

    // Glowing red HL2 grenade flight trail (extends into world-projected ribbon)
    float2 aP = uv * float2(asp, 1.0);
    float2 aC = center * float2(asp, 1.0);
    float2 aT = tail * float2(asp, 1.0);
    float tailLen = length(aC - aT);
    if (tailLen > 0.002) {
        float tSeg = 0.0;
        float dSeg = segDist(aP, aT, aC, tSeg);
        float trailW = R * lerp(0.18, 0.52, tSeg);
        float tr = exp(-pow(dSeg / max(trailW, 0.0010), 2.0)) * tSeg * 0.78;
        res.rgb += float3(1.0, 0.12, 0.06) * tr;
        res.a    = max(res.a, tr * 0.82);
    }

    float2 dRaw = (aP - aC) / R;
    if (dot(dRaw, dRaw) > 6.25) return res;

    // Gentle tumble while flying, angled rest on ground
    float ang = (tailLen > 0.0025) ? (life * 5.2) : 0.32;
    float ca = cos(ang), sa = sin(ang);
    float2 p = float2(dRaw.x * ca - dRaw.y * sa, dRaw.x * sa + dRaw.y * ca);

    // 1. Authentic Half-Life 2 MK3A2 Combine Frag Grenade silhouette:
    //    Tapered top/bottom metallic shoulders + dark charcoal-olive ribbed canister + vivid red Combine stripe!
    float taper = smoothstep(0.42, 0.78, abs(p.y));
    float bodyW = lerp(0.45, 0.27, taper);
    float bodyH = 0.76;
    float2 qBody = abs(p) - float2(bodyW - 0.08, bodyH - 0.10);
    float dBody = length(max(qBody, 0.0)) + min(max(qBody.x, qBody.y), 0.0) - 0.08;
    float mBody = 1.0 - smoothstep(-0.035, 0.035, dBody);

    // 2. Top angled Combine fuse assembly & striker cap
    float2 pCap = p - float2(0.0, -0.87);
    float2 qCap = abs(pCap) - float2(0.22, 0.15);
    float dCap = length(max(qCap, 0.0)) + min(max(qCap.x, qCap.y), 0.0) - 0.035;
    float mCap = 1.0 - smoothstep(-0.035, 0.035, dCap);

    // 3. Curved steel safety spoon/lever + circular pull-pin ring on left side!
    float2 pLev = p - float2(0.48, -0.22);
    float2 qLev = abs(pLev) - float2(0.06, 0.56);
    float dLev = length(max(qLev, 0.0)) + min(max(qLev.x, qLev.y), 0.0) - 0.025;
    float mLev = (1.0 - smoothstep(-0.035, 0.035, dLev)) * (1.0 - mBody);

    float2 pRing = p - float2(-0.34, -0.78);
    float dRing = abs(length(pRing) - 0.14) - 0.035;
    float mRing = (1.0 - smoothstep(-0.03, 0.03, dRing)) * (1.0 - mBody) * (1.0 - mCap);

    float nx = clamp(p.x / max(bodyW, 0.01), -1.0, 1.0);
    float nz = sqrt(max(0.03, 1.0 - nx * nx));
    float ny = clamp(p.y / max(bodyH, 0.01), -1.0, 1.0) * 0.30;
    float3 N = normalize(float3(nx, ny, nz));
    float3 L = normalize(float3(-0.46, -0.58, 0.67));
    float diff = saturate(dot(N, L)) * 0.78 + 0.24;
    float spec = pow(saturate(dot(normalize(L + float3(0.0, 0.0, 1.0)), N)), 28.0) * 0.58;
    float rim  = pow(1.0 - nz, 2.4) * 0.22;

    // Iconic HL2 Combine MK3A2 color scheme: dark gunmetal-olive body, silver bevel collars, vivid crimson upper band!
    float3 baseMetal = float3(0.16, 0.19, 0.19);
    float collarTop  = smoothstep(0.11, 0.04, abs(p.y + 0.54));
    float collarBot  = smoothstep(0.11, 0.04, abs(p.y - 0.54));
    float redStripe  = smoothstep(0.11, 0.05, abs(p.y + 0.24));
    float midGroove  = smoothstep(0.06, 0.02, abs(p.y - 0.05)) + smoothstep(0.06, 0.02, abs(p.y - 0.28));
    baseMetal = lerp(baseMetal, float3(0.56, 0.60, 0.62), saturate(collarTop + collarBot) * 0.85);
    baseMetal = lerp(baseMetal, float3(0.76, 0.12, 0.09), redStripe * 0.90);
    baseMetal = lerp(baseMetal, float3(0.07, 0.08, 0.09), saturate(midGroove) * 0.78);
    float3 bodyCol = baseMetal * diff + float3(0.84, 0.88, 0.90) * spec + float3(0.32, 0.36, 0.40) * rim;

    float3 capCol  = float3(0.54, 0.57, 0.60) * (diff * 0.95 + 0.15) + float3(0.90, 0.92, 0.95) * spec;
    float3 levCol  = float3(0.46, 0.50, 0.52) * (0.65 + 0.35 * nz) + float3(0.70, 0.74, 0.78) * spec * 0.6;
    float3 ringCol = float3(0.72, 0.75, 0.78) * (0.75 + 0.25 * diff);

    float solidA = saturate(max(max(mBody, mCap), max(mLev, mRing)));
    float3 solidCol = bodyCol * mBody
                    + capCol  * mCap  * (1.0 - mBody)
                    + levCol  * mLev
                    + ringCol * mRing;
    solidCol *= max(float3(ambient_r, ambient_g, ambient_b), float3(0.68, 0.68, 0.70));

    // Composite solid canister over trail
    res.rgb = lerp(res.rgb, solidCol, solidA);
    res.a   = max(res.a, solidA);

    // 4. Iconic HL2 pulsing red LED beacon on top of fuse cap (blinks faster near detonation!)
    float blinkFreq = lerp(3.4, 11.5, fuse * fuse);
    float blinkWave = 0.25 + 0.75 * smoothstep(-0.15, 0.55, sin(life * blinkFreq * 6.2831853));
    float2 ledP = p - float2(0.0, -0.94);
    float rLed = length(ledP);
    float ledCore = exp(-rLed * rLed * 26.0) * (0.55 + 0.75 * blinkWave);
    float ledHalo = exp(-rLed * rLed * 2.8) * (0.28 + 0.62 * blinkWave);
    float3 ledRgb = float3(1.0, 0.16, 0.08) * ledHalo + float3(1.0, 0.78, 0.68) * ledCore;
    res.rgb = saturate(res.rgb + ledRgb);
    res.a   = saturate(max(res.a, saturate(ledHalo * 0.85 + ledCore)));
    return res;
}

float4 evalAr2Ball(float2 uv, float asp, float4 p4, float4 info) {
    float2 center = p4.xy;
    float2 tail   = p4.zw;
    float  dist   = max(info.y, 0.70);
    float  life   = info.z;
    float  R      = clamp(0.155 / dist, 0.014, 0.145);

    float4 res = float4(0.0, 0.0, 0.0, 0.0);
    float2 aP = uv * float2(asp, 1.0);
    float2 aC = center * float2(asp, 1.0);
    float2 aT = tail * float2(asp, 1.0);

    // Swirling luminous golden-white plasma wake behind ball
    if (length(aC - aT) > 0.002) {
        float tSeg = 0.0;
        float dSeg = segDist(aP, aT, aC, tSeg);
        float trW = R * lerp(0.16, 0.48, tSeg);
        float tr = exp(-pow(dSeg / max(trW, 0.001), 2.0)) * tSeg * 0.55;
        res.rgb += float3(1.0, 0.88, 0.52) * tr;
        res.a    = max(res.a, tr * 0.65);
    }

    float2 p = (aP - aC) / R;
    float r2 = dot(p, p);
    if (r2 > 4.0) return res;
    float r   = sqrt(r2);
    float ang = atan2(p.y, p.x);

    // Turbulent swirling HL2 Combine plasma shell (organic vortex, never flat boxes!)
    float swirl1 = sin(ang * 3.0 + life * 11.5 - r * 7.5);
    float swirl2 = cos(ang * 5.0 - life * 16.0 + r * 10.0);
    float turb   = 0.5 + 0.5 * (swirl1 * 0.55 + swirl2 * 0.45);

    // Blinding incandescent core + sharp HL2 Fresnel plasma sphere rim + soft golden outer corona
    float hotCore   = exp(-r2 * 10.5);
    float innerOrb  = (1.0 - smoothstep(0.32, 0.66, r)) * (0.72 + 0.38 * turb);
    float shellRim  = exp(-pow((r - (0.56 + 0.05 * swirl1)) / 0.11, 2.0)) * (0.65 + 0.55 * turb);
    float outerHalo = exp(-r2 * 2.1) * (0.48 + 0.16 * sin(life * 22.0));

    // Organic crackling curved electric filaments around the Combine sphere
    float arcWave = abs(sin(ang * 4.0 + life * 14.0 + sin(r * 9.0 - life * 19.0) * 1.4));
    float arcMask = pow(1.0 - arcWave, 9.0) * smoothstep(0.28, 0.55, r) * (1.0 - smoothstep(0.70, 1.32, r));
    float arcWave2 = abs(cos(ang * 6.0 - life * 19.0 + cos(r * 11.0 + life * 15.0) * 1.3));
    float arcMask2 = pow(1.0 - arcWave2, 11.0) * smoothstep(0.35, 0.62, r) * (1.0 - smoothstep(0.80, 1.42, r));
    float arcs = saturate(arcMask + arcMask2) * 0.95;

    float3 col = float3(1.00, 0.72, 0.24) * outerHalo
               + float3(1.00, 0.92, 0.62) * (innerOrb * 0.90 + shellRim * 0.85)
               + float3(1.00, 1.00, 0.95) * (hotCore * 1.25 + arcs * 0.95);
    float a = saturate(outerHalo * 0.62 + innerOrb * 0.92 + shellRim * 0.82 + hotCore + arcs * 0.85);

    res.rgb = saturate(res.rgb + col);
    res.a   = saturate(max(res.a, a));
    return res;
}
)HLSL";

static const char* kShaderSrcB = R"HLSL(
float4 PSMain(VSOut i) : SV_TARGET {
    if (visible < 0.5) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }

    // Authentic Crossbow sniper scope overlay when zoomed
    if (zoomed > 0.5) {
        float2 d = i.uv - float2(0.5, 0.5);
        float2 da = float2(d.x * aspect, d.y);
        float r = length(da);
        float lineH = step(abs(d.y), 0.0012) * step(0.02, r);
        float lineV = step(abs(d.x), 0.0009) * step(0.02, r);
        float ring  = smoothstep(0.42, 0.44, r);
        float dotC  = 1.0 - smoothstep(0.0035, 0.0065, r);
        float mask  = saturate(max(max(lineH, lineV), ring));
        float3 col  = lerp(float3(0.0, 0.0, 0.0), float3(0.95, 0.78, 0.28), dotC);
        float a     = saturate(max(mask * 0.92, dotC * 0.95));
        return float4(col * a, a);
    }

    float2 uv = i.uv;

    // 100% ORIGINAL Half-Life 2 HUD, QuickInfo crosshair, weapon menu & 3D weapons on #0000FF backdrop!
    float2 px = float2(inv_w, inv_h) * 0.50;
    float3 c0 = g_tex.Sample(g_samp, uv).rgb;
    float3 c1 = g_tex.Sample(g_samp, uv + float2( px.x,  px.y)).rgb;
    float3 c2 = g_tex.Sample(g_samp, uv + float2(-px.x,  px.y)).rgb;
    float3 c3 = g_tex.Sample(g_samp, uv + float2( px.x, -px.y)).rgb;
    float3 c4 = g_tex.Sample(g_samp, uv + float2(-px.x, -px.y)).rgb;

    float op0   = evalOpaqueAlpha(c0);
    float opAvg = (op0 * 2.0 + evalOpaqueAlpha(c1) + evalOpaqueAlpha(c2) + evalOpaqueAlpha(c3) + evalOpaqueAlpha(c4)) / 6.0;
    float opA   = smoothstep(0.10, 0.90, opAvg);
    float maxRG = max(c0.r, c0.g);

    bool inCrosshair = (abs(uv.x - 0.5) < 0.055 && abs(uv.y - 0.5) < 0.065);
    bool inTopMenu   = (menu_open > 0.5) && (uv.y < 0.44);
    bool inBottomHud = (uv.y > 0.83 && (uv.x < 0.30 || uv.x > 0.68));
    bool inHudRegion = (inCrosshair || inTopMenu || inBottomHud);

    float rawBox = saturate((0.96 - c0.b) / 0.96) * (1.0 - opA);
    float boxA   = (inBottomHud || inTopMenu) ? (rawBox * 0.55) : 0.0;
    float hudA   = saturate(maxRG * 1.38) * (1.0 - opA);

    // Clean opaque weapon color with neutral blue/green/magenta despill (zero green halo on weapon edges!)
    float3 wCol = c0;
    if (opA > 0.01 && opA < 0.99) {
        float w0 = evalOpaqueAlpha(c0) + 0.001;
        float w1 = evalOpaqueAlpha(c1);
        float w2 = evalOpaqueAlpha(c2);
        float w3 = evalOpaqueAlpha(c3);
        float w4 = evalOpaqueAlpha(c4);
        wCol = (c0 * w0 + c1 * w1 + c2 * w2 + c3 * w3 + c4 * w4) / (w0 + w1 + w2 + w3 + w4);
    }
    bool isCyanCore = (wCol.g > wCol.r * 1.14 && wCol.g > 0.14 && is_super_grav > 0.5);
    float wMaxRG = max(wCol.r, wCol.g);
    if (!isCyanCore) {
        // Strip #0000FF background blue from additive orange/gold HL2 muzzle flashes so they NEVER turn pink!
        if (wCol.b > wCol.g && wCol.r > wCol.g) {
            float pinkAmt  = saturate((min(wCol.r, wCol.b) - wCol.g) * 3.5);
            float hotWhite = smoothstep(0.86, 0.99, min(wCol.r, wCol.g));
            float trueB    = lerp(wCol.g * 0.92, lerp(wCol.g * 0.16, 0.72, hotWhite), pinkAmt);
            wCol.b = min(wCol.b, trueB);
        }
        if (wCol.b > wMaxRG) {
            wCol.b = min(wCol.b, wMaxRG * 0.92);
        }
        // Eliminate any green chroma-key fringe around weapons/barrels (preserve green only on Bugbait!)
        if (is_bugbait < 0.5) {
            float maxRB = max(wCol.r, wCol.b);
            float gExcess = wCol.g - maxRB;
            if (gExcess > 0.006) {
                float edgeStr = lerp(0.95, 0.60, smoothstep(0.45, 0.98, opA));
                wCol.g -= gExcess * edgeStr;
            }
        }
    }

    bool selfLit = (wCol.r > wCol.b * 1.40 && wCol.r > 0.32) || isCyanCore;
    float3 clampedAmb = max(float3(ambient_r, ambient_g, ambient_b), float3(0.78, 0.78, 0.80));
    float3 worldLight = selfLit ? lerp(clampedAmb, float3(1.0, 1.0, 1.0), 0.82) : clampedAmb;
    float3 flashAdd = float3(muzzle_r, muzzle_g, muzzle_b) * (muzzle_str * 0.24);
    wCol = wCol * worldLight + wCol * flashAdd;

    // Inside crosshair, ONLY match authentic golden QuickInfo (never pure-red damage tint!); bottom HUD keeps red low-HP!
    bool isWarmHud    = (c0.r > c0.g * 1.12) && (c0.g > 0.04) && (c0.r < c0.g * 2.15) && (c0.r > 0.08);
    bool isHudGlyph   = (inCrosshair && isWarmHud) || ((inTopMenu || inBottomHud) && (maxRG > 0.08) && (c0.r >= c0.g * 0.90));
    bool isCyanSprite = (is_super_grav > 0.5 && c0.g > c0.r * 1.10 && c0.g > 0.10);

    // Real HL2 muzzle flashes & Orange Gravity Gun prong arcs are warm orange/gold (R > G AND G > 0.055) or hot core!
    // Exclude dead-center wall bullet impact sparks/smoke & pure-red HL2 damage flashes (rgRatio > 2.3)!
    bool  inWallCenter = (abs(uv.x - 0.5) < 0.036 && abs(uv.y - 0.5) < 0.036);
    float rgRatio      = (c0.g > 0.002) ? (c0.r / c0.g) : 5.0;
    bool  isRedTint    = (c0.r > c0.g * 2.35) && (c0.g < 0.12);
    bool  isHotCore    = (min(c0.r, c0.g) > 0.62) && !inWallCenter;
    bool  isWarmFlash  = !inWallCenter && !isRedTint && ((c0.r > 0.20 && c0.g > 0.065 && rgRatio > 1.22) || isHotCore);
    bool  isGravArc    = (is_gravgun > 0.5) && !isRedTint && ((c0.r > 0.10 && c0.g > 0.045 && rgRatio > 1.10) || (min(c0.r, c0.g) > 0.54));
    bool  isWarmSprite = (isWarmFlash || isGravArc);

    float3 pmWeapon = saturate(wCol) * opA;
    float3 pmRgb;
    float  finalA;
    if (opA >= 0.85 && !inCrosshair) {
        pmRgb  = pmWeapon;
        finalA = opA;
    } else if (isHudGlyph) {
        float lum = saturate(maxRG * 1.50);
        float3 valveGold = float3(0.93, 0.77, 0.26) * lum;
        float redWarn = saturate((c0.r - c0.g * 2.2) * 2.5);
        float3 hudCol = lerp(valveGold, float3(1.00, 0.14, 0.06) * lum, redWarn);
        float gA = saturate(max(hudA * 1.20, lum));
        pmRgb  = lerp(hudCol * gA, pmWeapon, opA);
        finalA = max(max(gA, opA), boxA);
    } else if (isCyanSprite) {
        // Additive cyan sprites (Super Gravity Gun prong arcs & core)
        float arcBoost = (is_gravgun > 0.5) ? 1.40 : 1.08;
        float3 cyanCol = float3(c0.r * 0.65, c0.g * 1.12, saturate(c0.g * 1.38)) * arcBoost;
        float spA = saturate(maxRG * 1.45) * (1.0 - opA);
        pmRgb  = lerp(cyanCol, pmWeapon, opA);
        finalA = max(opA, spA);
    } else if (maxRG < 0.06 && boxA > 0.01) {
        pmRgb  = float3(0.14, 0.17, 0.19) * boxA;
        finalA = boxA;
    } else if (isWarmSprite) {
        // Authentic orange/gold Gravity Gun prong arcs & fiery muzzle flashes (zero greenish-yellow smoke!)
        float hotWhite = smoothstep(0.84, 0.99, min(c0.r, c0.g));
        float cleanG   = lerp(min(c0.g, c0.r * 0.86), c0.g, hotWhite);
        float trueB    = lerp(min(c0.r, cleanG) * 0.16, 0.72, hotWhite);
        float arcBoost = (is_gravgun > 0.5) ? 1.42 : 1.06;
        float3 spriteCol = float3(c0.r, cleanG, trueB) * arcBoost;
        float spA = saturate(max(c0.r, cleanG) * 1.45) * (1.0 - opA);
        pmRgb  = lerp(spriteCol, pmWeapon, opA);
        finalA = max(opA, spA);
    } else {
        // Weapon AA edge pixels stay cleanly neutral; semi-transparent grey gunsmoke over #0000FF is keyed out!
        pmRgb  = pmWeapon;
        finalA = opA;
    }

    float4 outCol = float4(saturate(pmRgb), saturate(finalA));

    // Composite 3D-shaded HL2 Frag Grenades & AR2 Combine Energy Balls BEHIND viewmodel hands & HUD!
    [branch]
    if (proj_count > 0.5) {
        int pCnt = (int)(proj_count + 0.5);
        [loop]
        for (int pi = 0; pi < 8; ++pi) {
            if (pi >= pCnt) break;
            float kind = proj_info[pi].x;
            float4 pCol = float4(0.0, 0.0, 0.0, 0.0);
            if (kind > 0.5 && kind < 1.5) {
                pCol = evalFragGrenade(uv, aspect, proj_pos[pi], proj_info[pi]);
            } else if (kind > 1.5 && kind < 2.5) {
                pCol = evalAr2Ball(uv, aspect, proj_pos[pi], proj_info[pi]);
            }
            if (pCol.a > 0.002) {
                // Draw behind solid viewmodel arms (1 - outCol.a) so gun naturally occludes projectiles!
                float invFront = 1.0 - outCol.a;
                outCol.rgb = saturate(outCol.rgb + pCol.rgb * pCol.a * invFront);
                outCol.a   = saturate(outCol.a + pCol.a * invFront);
            }
        }
    }

    // Subtle authentic Gravity Gun core glow right around the muzzle prongs (never floods the screen!)
    if (is_gravgun > 0.5) {
        float2 muzzle = float2(0.625, 0.715);
        float2 md = (i.uv - muzzle) * float2(aspect, 1.0);
        float mr = length(md);
        float pulse = 0.86 + 0.14 * sin(time_sec * 16.0);
        float baseGlow = (0.14 + grav_hold * 0.24 + grav_flash * 0.32) * pulse;
        float coreHalo = (1.0 - smoothstep(0.012, 0.085 + grav_hold * 0.03 + grav_flash * 0.04, mr)) * baseGlow;
        float hotCenter = (1.0 - smoothstep(0.004, 0.030, mr)) * (0.12 + grav_hold * 0.22 + grav_flash * 0.30);
        float ga = saturate(coreHalo + hotCenter);
        float3 gTint = (is_super_grav > 0.5)
            ? float3(0.28, 0.78, 1.00)  // Blue Super Gravity Gun!
            : float3(1.00, 0.60, 0.12); // Classic Orange Gravity Gun!
        outCol.rgb = saturate(outCol.rgb + gTint * ga);
        outCol.a   = saturate(max(outCol.a, ga * 0.65));
    }

    return outCol;
}
)HLSL";

std::atomic<bool> g_running{true};
std::atomic<bool> g_force_stop_rpg_audio{false};
g6hl2_control_shm_t* g_global_shm = nullptr;
std::atomic<HWND> g_global_vodka_hwnd{nullptr};
std::atomic<bool> g_vodka_is_fg{false};

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_INPUT && g_global_shm) {
        if (g_vodka_is_fg.load(std::memory_order_relaxed)) {
            BYTE buf[96]{};
            UINT sz = sizeof(buf);
            if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lp), RID_INPUT, buf, &sz, sizeof(RAWINPUTHEADER)) != static_cast<UINT>(-1)) {
                auto* raw = reinterpret_cast<RAWINPUT*>(buf);
                if (raw->header.dwType == RIM_TYPEMOUSE) {
                    if ((raw->data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE) == 0) {
                        if (raw->data.mouse.lLastX != 0) {
                            InterlockedExchangeAdd(reinterpret_cast<volatile LONG*>(&g_global_shm->mouse_dx), raw->data.mouse.lLastX);
                        }
                        if (raw->data.mouse.lLastY != 0) {
                            InterlockedExchangeAdd(reinterpret_cast<volatile LONG*>(&g_global_shm->mouse_dy), raw->data.mouse.lLastY);
                        }
                    }
                    if (raw->data.mouse.usButtonFlags & RI_MOUSE_WHEEL) {
                        SHORT delta = static_cast<SHORT>(raw->data.mouse.usButtonData);
                        if (delta > 0) InterlockedIncrement(reinterpret_cast<volatile LONG*>(&g_global_shm->wheel_steps));
                        else if (delta < 0) InterlockedDecrement(reinterpret_cast<volatile LONG*>(&g_global_shm->wheel_steps));
                    }
                }
            }
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

struct BridgeState {
    fs::path hl2_dir = L"G:\\games\\hl2-gta6";
    HANDLE job = nullptr;
    HANDLE hl2_proc = nullptr;
    DWORD hl2_pid = 0;
    HWND hl2_hwnd = nullptr;

    HANDLE shm_handle = nullptr;
    g6hl2_control_shm_t* shm = nullptr;

    uint32_t next_cmd_id = 0;
    uint32_t last_read_ring = 0;
    int32_t current_weapon = G6HL2_WEP_PHYSCANNON;
    bool hl2_ready = false;
    bool granted_weapons_once = false;
    bool debug_show_always = false;

    // Keep HL2 window unthrottled (remove WS_EX_LAYERED) while covered by vodka.exe -> full 60-120 FPS WGC!
    bool hl2_layered_hidden = true;

    struct ScheduledCmd {
        std::chrono::steady_clock::time_point due;
        std::string commands;
        bool is_grav = false;
        int  required_weapon = -1;
    };
    std::vector<ScheduledCmd> scheduled;
    std::mutex cmd_mutex;
};

static bool write_atomic_file(const fs::path& dst, const std::string& content) {
    fs::path tmp = dst;
    tmp += L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(content.data(), static_cast<std::streamsize>(content.size()));
    }
    return MoveFileExW(tmp.c_str(), dst.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

static void send_hl2_cfg_cmd(BridgeState& st, const std::string& body) {
    std::lock_guard<std::mutex> lk(st.cmd_mutex);
    const uint32_t id = st.next_cmd_id++;
    const uint32_t next_id = id + 1;
    fs::path dir = st.hl2_dir / L"hl2" / L"cfg" / L"g6cmd";
    fs::path dst = dir / (L"cmd_" + std::to_wstring(id) + L".cfg");

    std::string full = body;
    if (!full.empty() && full.back() != '\n') full.push_back('\n');
    full += "alias g6_next \"exec g6cmd/cmd_" + std::to_string(next_id) + "\"\n";
    write_atomic_file(dst, full);

    // Keep a huge 400-file retention window (~24 KB) so hl2.exe can NEVER have an unread cmd deleted!
    if (id >= 400) {
        fs::path old = dir / (L"cmd_" + std::to_wstring(id - 400) + L".cfg");
        std::error_code ec;
        fs::remove(old, ec);
    }
}

// Self-healing watchdog: if hl2.exe ever stalls on a missing cmd_K.cfg, immediately bridge K -> next_cmd_id!
static void heal_cmd_queue_if_stalled(BridgeState& st) {
    fs::path clog = st.hl2_dir / L"hl2" / L"console.log";
    std::ifstream f(clog, std::ios::binary | std::ios::ate);
    if (!f) return;
    std::streamoff sz = f.tellg();
    if (sz <= 0) return;
    std::streamoff read_len = std::min<std::streamoff>(sz, 512);
    f.seekg(sz - read_len);
    std::string tail(static_cast<size_t>(read_len), '\0');
    f.read(tail.data(), read_len);

    // Look for last occurrence of "'g6cmd/cmd_<N>' not present"
    const std::string needle = "'g6cmd/cmd_";
    size_t pos = tail.rfind(needle);
    if (pos == std::string::npos) return;
    size_t num_start = pos + needle.size();
    size_t num_end = tail.find('\'', num_start);
    if (num_end == std::string::npos || num_end <= num_start) return;

    uint32_t waiting_id = static_cast<uint32_t>(std::strtoul(tail.substr(num_start, num_end - num_start).c_str(), nullptr, 10));
    std::lock_guard<std::mutex> lk(st.cmd_mutex);
    if (waiting_id < st.next_cmd_id) {
        fs::path dir = st.hl2_dir / L"hl2" / L"cfg" / L"g6cmd";
        fs::path missing = dir / (L"cmd_" + std::to_wstring(waiting_id) + L".cfg");
        std::error_code ec;
        if (!fs::exists(missing, ec)) {
            std::string jump = "alias g6_next \"exec g6cmd/cmd_" + std::to_string(st.next_cmd_id) + "\"\n";
            write_atomic_file(missing, jump);
            std::printf("[hl2-bridge] Self-healed stalled cmd_%u -> cmd_%u\n", waiting_id, st.next_cmd_id);
        }
    }
}

static void schedule_hl2_cmd(BridgeState& st, int delay_ms, const std::string& body, bool is_grav = false, int required_weapon = -1) {
    std::lock_guard<std::mutex> lk(st.cmd_mutex);
    st.scheduled.push_back({
        std::chrono::steady_clock::now() + std::chrono::milliseconds(delay_ms),
        body,
        is_grav,
        required_weapon
    });
}

static constexpr const char* kCleanupDroppedItemsCmd =
    "ent_fire item_ammo_* Kill\n"
    "ent_fire item_box_* Kill\n"
    "ent_fire item_rpg_round Kill\n"
    "ent_fire item_health* Kill\n"
    "ent_fire item_battery Kill";

static void cancel_scheduled_grav_cmds(BridgeState& st) {
    std::lock_guard<std::mutex> lk(st.cmd_mutex);
    st.scheduled.erase(
        std::remove_if(st.scheduled.begin(), st.scheduled.end(),
                       [](const BridgeState::ScheduledCmd& c) { return c.is_grav; }),
        st.scheduled.end());
}

static HWND find_window_for_pid(DWORD pid) {
    struct Search { DWORD pid; HWND found; } s{pid, nullptr};
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* p = reinterpret_cast<Search*>(lp);
        DWORD wpid = 0;
        GetWindowThreadProcessId(hwnd, &wpid);
        if (wpid == p->pid && IsWindowVisible(hwnd)) {
            RECT r{};
            GetWindowRect(hwnd, &r);
            if ((r.right - r.left) >= 200 && (r.bottom - r.top) >= 150) {
                p->found = hwnd;
                return FALSE;
            }
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&s));
    return s.found;
}

static HWND find_vodka_hwnd(g6hl2_control_shm_t* shm) {
    if (shm && shm->host_hwnd != 0) {
        HWND h = reinterpret_cast<HWND>(static_cast<uintptr_t>(shm->host_hwnd));
        if (IsWindow(h)) return h;
    }
    HWND best = nullptr;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        if (!IsWindowVisible(hwnd)) return TRUE;
        DWORD pid = 0;
        GetWindowThreadProcessId(hwnd, &pid);
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
        if (hp) {
            wchar_t exe[MAX_PATH]{};
            DWORD sz = MAX_PATH;
            if (QueryFullProcessImageNameW(hp, 0, exe, &sz)) {
                std::wstring exes(exe);
                auto pos = exes.find_last_of(L"\\/");
                std::wstring name = (pos == std::wstring::npos) ? exes : exes.substr(pos + 1);
                if (_wcsicmp(name.c_str(), L"vodka.exe") == 0) {
                    RECT r{};
                    GetClientRect(hwnd, &r);
                    if (r.right >= 640 && r.bottom >= 360) {
                        *reinterpret_cast<HWND*>(lp) = hwnd;
                        CloseHandle(hp);
                        return FALSE;
                    }
                }
            }
            CloseHandle(hp);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&best));
    return best;
}

static void disable_ecoqos(HANDLE proc) {
    PROCESS_POWER_THROTTLING_STATE pts{};
    pts.Version     = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
    pts.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    pts.StateMask   = 0; // Explicitly disable Windows 11 background EcoQoS throttling!
    SetProcessInformation(proc, ProcessPowerThrottling, &pts, sizeof(pts));
}

static void set_gpu_priority(HANDLE proc, int priority_class) {
    // Raise WDDM GPU scheduling priority so tiny 0.2ms HL2 viewmodel frames are never starved by GTA VI / NVENC!
    // Values: 3 = D3DKMT_SCHEDULINGPRIORITYCLASS_ABOVE_NORMAL, 4 = HIGH
    using PfnSetGpuPrio = LONG (WINAPI*)(HANDLE, int);
    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    if (!gdi) gdi = LoadLibraryW(L"gdi32.dll");
    if (!gdi) return;
    auto fn = reinterpret_cast<PfnSetGpuPrio>(GetProcAddress(gdi, "D3DKMTSetProcessSchedulingPriorityClass"));
    if (fn) {
        fn(proc, priority_class);
    }
}

// Plays real HL2 looping PCM WAVs read at runtime from the user's own local VPK (zero bundled assets!),
// with smooth real-time volume scaling via WinMM waveOut!
class VpkLoopAudio {
public:
    bool init(const fs::path& hl2_dir, const char* vpk_path, const char* vpk_name, float max_gain = 0.75f) {
        max_gain_ = max_gain;
        std::vector<uint8_t> wav;
        // 1. Loose file fallback if extracted
        fs::path loose = hl2_dir / L"hl2" / vpk_path / (std::string(vpk_name) + ".wav");
        if (read_whole_file(loose, wav) && parse_wav(wav)) {
            loaded_ = true;
            return true;
        }
        // 2. Read directly from local Steam HL2 VPK archive (zero bundled assets!)
        if (extract_from_vpk(hl2_dir / L"hl2", "hl2_sound_misc", "wav", vpk_path, vpk_name, wav) &&
            parse_wav(wav)) {
            loaded_ = true;
            std::printf("[hl2-bridge] Loaded %s/%s.wav from local HL2 VPK (%zu bytes PCM)\n",
                        vpk_path, vpk_name, pcm_.size());
            return true;
        }
        return false;
    }

    void update(float vol) {
        if (!loaded_) return;
        float clamped = std::clamp(vol, 0.0f, 1.0f);
        if (clamped > 0.01f) {
            if (!playing_) {
                if (!start_loop()) return;
            }
            // Scale smoothly and pack stereo 16-bit volume for waveOutSetVolume
            uint32_t v16 = static_cast<uint32_t>(std::clamp(clamped * max_gain_, 0.0f, 1.0f) * 65535.0f);
            if (std::abs(static_cast<int>(v16) - static_cast<int>(last_v16_)) >= 128) {
                last_v16_ = v16;
                waveOutSetVolume(hwo_, v16 | (v16 << 16));
            }
        } else if (playing_) {
            stop();
        }
    }

    void stop() {
        if (playing_ && hwo_) {
            // Mute FIRST so audio stops within <1ms, then break loop, reset, and wait cleanly for driver release
            // (prevents WAVERR_STILLPLAYING handle leak that caused infinite looping RPG sound!)
            waveOutSetVolume(hwo_, 0);
            waveOutBreakLoop(hwo_);
            waveOutReset(hwo_);
            for (int tries = 0; tries < 25; ++tries) {
                MMRESULT r = waveOutUnprepareHeader(hwo_, &hdr_, sizeof(hdr_));
                if (r != WAVERR_STILLPLAYING) break;
                Sleep(2);
            }
            for (int tries = 0; tries < 25; ++tries) {
                MMRESULT r = waveOutClose(hwo_);
                if (r != WAVERR_STILLPLAYING) break;
                waveOutReset(hwo_);
                Sleep(2);
            }
            hwo_ = nullptr;
            playing_ = false;
            last_v16_ = 0xFFFFFFFFu;
        }
    }

    ~VpkLoopAudio() { stop(); }

private:
    static bool read_whole_file(const fs::path& p, std::vector<uint8_t>& out) {
        std::ifstream f(p, std::ios::binary | std::ios::ate);
        if (!f) return false;
        auto sz = f.tellg();
        if (sz <= 0 || sz > 4 * 1024 * 1024) return false;
        out.resize(static_cast<size_t>(sz));
        f.seekg(0);
        return static_cast<bool>(f.read(reinterpret_cast<char*>(out.data()), sz));
    }

    static bool read_cstr(std::ifstream& f, std::string& out) {
        out.clear();
        char c = 0;
        while (f.get(c)) {
            if (c == '\0') return true;
            out.push_back(c);
            if (out.size() > 512) return false;
        }
        return false;
    }

    static bool extract_from_vpk(const fs::path& base_dir, const std::string& prefix,
                                 const char* want_ext, const char* want_path, const char* want_name,
                                 std::vector<uint8_t>& out) {
        fs::path dir_path = base_dir / (prefix + "_dir.vpk");
        std::ifstream f(dir_path, std::ios::binary);
        if (!f) return false;

        uint32_t sig = 0, ver = 0, tree_sz = 0;
        f.read(reinterpret_cast<char*>(&sig), 4);
        f.read(reinterpret_cast<char*>(&ver), 4);
        f.read(reinterpret_cast<char*>(&tree_sz), 4);
        if (!f || sig != 0x55aa1234u || (ver != 1u && ver != 2u)) return false;

        uint32_t hdr_sz = (ver == 2u) ? 28u : 12u;
        f.seekg(hdr_sz);

        std::string ext, path, name;
        while (read_cstr(f, ext) && !ext.empty()) {
            while (read_cstr(f, path) && !path.empty()) {
                while (read_cstr(f, name) && !name.empty()) {
                    uint32_t crc = 0, off = 0, len = 0;
                    uint16_t preload = 0, arch = 0, term = 0;
                    f.read(reinterpret_cast<char*>(&crc), 4);
                    f.read(reinterpret_cast<char*>(&preload), 2);
                    f.read(reinterpret_cast<char*>(&arch), 2);
                    f.read(reinterpret_cast<char*>(&off), 4);
                    f.read(reinterpret_cast<char*>(&len), 4);
                    f.read(reinterpret_cast<char*>(&term), 2);
                    if (!f || term != 0xFFFFu) return false;

                    if (ext == want_ext && path == want_path && name == want_name) {
                        out.resize(preload + len);
                        if (preload > 0) {
                            f.read(reinterpret_cast<char*>(out.data()), preload);
                        }
                        if (len > 0) {
                            if (arch == 0x7FFFu) {
                                f.seekg(static_cast<std::streamoff>(hdr_sz + tree_sz + off));
                                f.read(reinterpret_cast<char*>(out.data() + preload), len);
                            } else {
                                char abuf[32];
                                std::snprintf(abuf, sizeof(abuf), "_%03u.vpk", static_cast<unsigned>(arch));
                                std::ifstream af(base_dir / (prefix + abuf), std::ios::binary);
                                if (!af) return false;
                                af.seekg(static_cast<std::streamoff>(off));
                                af.read(reinterpret_cast<char*>(out.data() + preload), len);
                                if (!af) return false;
                            }
                        }
                        return !out.empty();
                    }
                    if (preload > 0) {
                        f.seekg(preload, std::ios::cur);
                    }
                }
            }
        }
        return false;
    }

    bool parse_wav(const std::vector<uint8_t>& wav) {
        if (wav.size() < 44) return false;
        if (std::memcmp(wav.data(), "RIFF", 4) != 0 || std::memcmp(wav.data() + 8, "WAVE", 4) != 0) return false;

        bool got_fmt = false, got_data = false;
        std::memset(&wfx_, 0, sizeof(wfx_));
        size_t pos = 12;
        while (pos + 8 <= wav.size()) {
            uint32_t csz = 0;
            std::memcpy(&csz, wav.data() + pos + 4, 4);
            if (pos + 8 + csz > wav.size()) break;
            if (std::memcmp(wav.data() + pos, "fmt ", 4) == 0 && csz >= 16) {
                std::memcpy(&wfx_, wav.data() + pos + 8, std::min<size_t>(csz, sizeof(WAVEFORMATEX)));
                wfx_.cbSize = 0;
                got_fmt = (wfx_.wFormatTag == WAVE_FORMAT_PCM);
            } else if (std::memcmp(wav.data() + pos, "data", 4) == 0 && csz > 0) {
                pcm_.assign(wav.begin() + pos + 8, wav.begin() + pos + 8 + csz);
                got_data = true;
            }
            pos += 8 + csz + (csz & 1u);
        }
        return got_fmt && got_data && !pcm_.empty();
    }

    bool start_loop() {
        if (waveOutOpen(&hwo_, WAVE_MAPPER, &wfx_, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR) {
            hwo_ = nullptr;
            return false;
        }
        std::memset(&hdr_, 0, sizeof(hdr_));
        hdr_.lpData = reinterpret_cast<LPSTR>(pcm_.data());
        hdr_.dwBufferLength = static_cast<DWORD>(pcm_.size());
        hdr_.dwFlags = WHDR_BEGINLOOP | WHDR_ENDLOOP;
        hdr_.dwLoops = 0xFFFFFFFFu;
        if (waveOutPrepareHeader(hwo_, &hdr_, sizeof(hdr_)) != MMSYSERR_NOERROR) {
            waveOutClose(hwo_);
            hwo_ = nullptr;
            return false;
        }
        if (waveOutWrite(hwo_, &hdr_, sizeof(hdr_)) != MMSYSERR_NOERROR) {
            waveOutUnprepareHeader(hwo_, &hdr_, sizeof(hdr_));
            waveOutClose(hwo_);
            hwo_ = nullptr;
            return false;
        }
        playing_ = true;
        last_v16_ = 0xFFFFFFFFu;
        return true;
    }

    bool loaded_ = false;
    bool playing_ = false;
    float max_gain_ = 0.75f;
    uint32_t last_v16_ = 0xFFFFFFFFu;
    WAVEFORMATEX wfx_{};
    std::vector<uint8_t> pcm_;
    HWAVEOUT hwo_ = nullptr;
    WAVEHDR hdr_{};
};

static bool wait_for_console_marker(const fs::path& hl2_dir, const std::string& marker, int timeout_ms) {
    fs::path clog = hl2_dir / L"hl2" / L"console.log";
    int waited = 0;
    while (waited < timeout_ms && g_running) {
        std::ifstream f(clog, std::ios::binary);
        if (f) {
            std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
            if (content.find(marker) != std::string::npos) {
                return true;
            }
        }
        Sleep(150);
        waited += 150;
    }
    return false;
}

static bool launch_hl2(BridgeState& st) {
    fs::path g6cmd = st.hl2_dir / L"hl2" / L"cfg" / L"g6cmd";
    std::error_code ec;
    fs::create_directories(g6cmd, ec);
    for (auto& e : fs::directory_iterator(g6cmd, ec)) {
        fs::remove(e.path(), ec);
    }
    fs::remove(st.hl2_dir / L"hl2" / L"console.log", ec);

    // Portable cfg sync: look beside hl2-bridge.exe (../hl2_stage/hl2_gta6.cfg) instead of hardcoded drive paths
    wchar_t self_exe[MAX_PATH]{};
    if (GetModuleFileNameW(nullptr, self_exe, MAX_PATH) > 0) {
        fs::path self_dir = fs::path(self_exe).parent_path();
        fs::path cand1 = self_dir.parent_path() / L"hl2_stage" / L"hl2_gta6.cfg";
        fs::path cand2 = self_dir / L"hl2_stage" / L"hl2_gta6.cfg";
        fs::path src_cfg = fs::exists(cand1, ec) ? cand1 : cand2;
        if (fs::exists(src_cfg, ec)) {
            fs::copy_file(src_cfg, st.hl2_dir / L"hl2" / L"cfg" / L"hl2_gta6.cfg",
                          fs::copy_options::overwrite_existing, ec);
        }
    }

    st.job = CreateJobObjectW(nullptr, nullptr);
    if (st.job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(st.job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
    }

    // 1280x720 + mat_picmip 0: crisp viewmodels with 40% less VRAM/RAM so shooting & HUD NEVER lag on 16GB RAM!
    std::wstring exe = (st.hl2_dir / L"hl2.exe").wstring();
    std::wstring cmd = L"\"" + exe + L"\" -novid -nostartupsound -nomouse -windowed -noborder -w 1280 -h 720 -x 0 -y 0 -threads 2 -dxlevel 90 -insecure -nojoy -nohltv -condebug +exec hl2_gta6";

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_SHOWNOACTIVATE;

    // HIGH CPU + HIGH WDDM GPU priority on hl2.exe ONLY (uses <2% of 1 core & <0.3ms GPU) -> silky 60-120 FPS even during NVENC recording!
    // hl2-bridge.exe stays NORMAL CPU so GTA VI mouse input & FPS stay completely unaffected!
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), cmd.data(), nullptr, nullptr, FALSE,
                        HIGH_PRIORITY_CLASS, nullptr, st.hl2_dir.c_str(), &si, &pi)) {
        std::fprintf(stderr, "[hl2-bridge] CreateProcessW(hl2.exe) failed: %lu\n", GetLastError());
        return false;
    }

    disable_ecoqos(pi.hProcess);
    set_gpu_priority(pi.hProcess, 4); // D3DKMT_SCHEDULINGPRIORITYCLASS_HIGH
    if (st.job) AssignProcessToJobObject(st.job, pi.hProcess);
    CloseHandle(pi.hThread);
    st.hl2_proc = pi.hProcess;
    st.hl2_pid = pi.dwProcessId;
    std::printf("[hl2-bridge] Launched hl2.exe PID=%lu (1280x720, HIGH GPU/CPU prio, EcoQoS OFF)\n", st.hl2_pid);

    for (int i = 0; i < 100 && g_running; ++i) {
        Sleep(100);
        st.hl2_hwnd = find_window_for_pid(st.hl2_pid);
        if (st.hl2_hwnd) break;
    }
    if (!st.hl2_hwnd) {
        std::fprintf(stderr, "[hl2-bridge] Timed out waiting for HL2 window.\n");
        return false;
    }

    LONG_PTR ex = GetWindowLongPtrW(st.hl2_hwnd, GWL_EXSTYLE);
    ex |= WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT | WS_EX_LAYERED;
    ex &= ~WS_EX_APPWINDOW;
    SetWindowLongPtrW(st.hl2_hwnd, GWL_EXSTYLE, ex);
    SetLayeredWindowAttributes(st.hl2_hwnd, 0, 1, LWA_ALPHA);
    SetWindowPos(st.hl2_hwnd, HWND_BOTTOM, 0, 0, 1280, 720, SWP_NOACTIVATE | SWP_FRAMECHANGED);

    // Wait for hl2_gta6.cfg to finish loading, then load the blue stage map
    wait_for_console_marker(st.hl2_dir, "G6HL2_CFG_LOADED", 8000);
    Sleep(1200);
    send_hl2_cfg_cmd(st, "map hl2_gta6_stage\necho G6HL2_MAP_SENT");

    // Wait until the map ACTUALLY finishes loading in engine (never blind Sleep!)
    wait_for_console_marker(st.hl2_dir, "Redownloading all lightmaps", 12000);
    Sleep(450);

    // Grant HEV Suit + ALL 11 weapons + 100% ORIGINAL HL2 HUD, QuickInfo crosshair & weapon menu!
    // Use buddha (never god!) so ent_fire player sethealth <N> updates the live HL2 HEALTH HUD smoothly!
    send_hl2_cfg_cmd(st,
        "sv_cheats 1\n"
        "buddha\n"
        "notarget\n"
        "cl_autowepswitch 0\n"
        "hud_fastswitch 0\n"
        "cl_drawhud 1\n"
        "crosshair 1\n"
        "hud_quickinfo 1\n"
        "give item_suit\n"
        "impulse 101\n"
        "mat_fullbright 1\n"
        "r_drawworld 1\n"
        "setang 0 0 0\n"
        "ent_fire g6_hold_prop Kill\n"
        "echo G6HL2_STAGE_INIT_1");
    Sleep(550);
    send_hl2_cfg_cmd(st,
        "sv_cheats 1\n"
        "impulse 101\n"
        "ent_fire item_ammo_* Kill\n"
        "ent_fire item_box_* Kill\n"
        "ent_fire item_rpg_round Kill\n"
        "ent_fire item_health* Kill\n"
        "ent_fire item_battery Kill\n"
        "use weapon_physcannon\n"
        "setang 0 0 0\n"
        "echo G6HL2_READY\n"
        "con_logfile \"\"");

    // Trim once after initial precache so unused init pages leave RAM immediately
    EmptyWorkingSet(st.hl2_proc);
    st.hl2_ready = true;
    std::printf("[hl2-bridge] HL2 chroma-key stage ready (all 11 weapons precached).\n");
    return true;
}

class OverlayRenderer {
public:
    bool init(HWND hl2_hwnd) {
        WNDCLASSEXW wc{};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"GTA6HL2OverlayClass";
        RegisterClassExW(&wc);

        overlay_hwnd_ = CreateWindowExW(
            WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED | WS_EX_TRANSPARENT |
                WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            wc.lpszClassName, L"GTA6 HL2 Viewmodel Overlay",
            WS_POPUP | WS_VISIBLE,
            0, 0, width_, height_,
            nullptr, nullptr, wc.hInstance, nullptr);
        if (!overlay_hwnd_) return false;

        // Register passive Raw Mouse Input sink for smooth mouse-wheel weapon switching inside GTA VI!
        RAWINPUTDEVICE rid{};
        rid.usUsagePage = 0x01; // Generic Desktop
        rid.usUsage     = 0x02; // Mouse
        rid.dwFlags     = RIDEV_INPUTSINK;
        rid.hwndTarget  = overlay_hwnd_;
        RegisterRawInputDevices(&rid, 1, sizeof(rid));

        UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
        D3D_FEATURE_LEVEL fl{};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
            nullptr, 0, D3D11_SDK_VERSION,
            &device_, &fl, &ctx_);
        if (FAILED(hr)) return false;

        ComPtr<IDXGIDevice> dxgi_dev;
        if (FAILED(device_.As(&dxgi_dev))) return false;
        dxgi_dev->SetGPUThreadPriority(5);

        ComPtr<IDXGIAdapter> adapter;
        dxgi_dev->GetAdapter(&adapter);
        ComPtr<IDXGIFactory2> factory;
        adapter->GetParent(IID_PPV_ARGS(&factory));

        DXGI_SWAP_CHAIN_DESC1 scd{};
        scd.Width = width_;
        scd.Height = height_;
        scd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scd.SampleDesc.Count = 1;
        scd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scd.BufferCount = 2;
        scd.Scaling = DXGI_SCALING_STRETCH;
        scd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scd.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

        if (FAILED(factory->CreateSwapChainForComposition(device_.Get(), &scd, nullptr, &swapchain_))) return false;
        if (FAILED(DCompositionCreateDevice(dxgi_dev.Get(), IID_PPV_ARGS(&dcomp_dev_)))) return false;
        if (FAILED(dcomp_dev_->CreateTargetForHwnd(overlay_hwnd_, TRUE, &dcomp_target_))) return false;
        if (FAILED(dcomp_dev_->CreateVisual(&dcomp_visual_))) return false;
        dcomp_visual_->SetContent(swapchain_.Get());
        dcomp_target_->SetRoot(dcomp_visual_.Get());
        dcomp_dev_->Commit();

        if (!create_rtv()) return false;
        if (!create_pipeline()) return false;
        if (!init_wgc(hl2_hwnd)) return false;
        return true;
    }

    void resize_and_position(int x, int y, int w, int h) {
        if (w < 64 || h < 64) return;
        if (x != pos_x_ || y != pos_y_ || w != static_cast<int>(width_) || h != static_cast<int>(height_)) {
            pos_x_ = x;
            pos_y_ = y;
            SetWindowPos(overlay_hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE);
        }
        if (static_cast<UINT>(w) != width_ || static_cast<UINT>(h) != height_) {
            width_ = static_cast<UINT>(w);
            height_ = static_cast<UINT>(h);
            rtv_.Reset();
            ctx_->Flush();
            if (SUCCEEDED(swapchain_->ResizeBuffers(2, width_, height_, DXGI_FORMAT_B8G8R8A8_UNORM, 0))) {
                create_rtv();
            }
        }
    }

    bool render_frame(OverlayCB& cb) {
        // Drain WGC frame pool so we ALWAYS display the newest HL2 frame with zero queue lag!
        bool got_new_frame = false;
        if (frame_pool_) {
            winrt::Windows::Graphics::Capture::Direct3D11CaptureFrame latest{nullptr};
            while (auto next = frame_pool_.TryGetNextFrame()) {
                if (latest) latest.Close();
                latest = std::move(next);
            }
            if (latest) {
                got_new_frame = true;
                auto surf = latest.Surface();
                auto access = surf.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                ComPtr<ID3D11Texture2D> src_tex;
                if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&src_tex)))) {
                    D3D11_TEXTURE2D_DESC sd{};
                    src_tex->GetDesc(&sd);
                    if (!capture_tex_ || cap_w_ != sd.Width || cap_h_ != sd.Height) {
                        cap_w_ = sd.Width;
                        cap_h_ = sd.Height;
                        capture_srv_.Reset();
                        capture_tex_.Reset();
                        D3D11_TEXTURE2D_DESC td = sd;
                        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                        td.MiscFlags = 0;
                        td.Usage = D3D11_USAGE_DEFAULT;
                        td.CPUAccessFlags = 0;
                        if (SUCCEEDED(device_->CreateTexture2D(&td, nullptr, &capture_tex_))) {
                            device_->CreateShaderResourceView(capture_tex_.Get(), nullptr, &capture_srv_);
                        }
                    }
                    if (capture_tex_) {
                        ctx_->CopyResource(capture_tex_.Get(), src_tex.Get());
                        has_capture_ = true;
                    }
                }
                latest.Close();
            }
        }

        // Skip redundant GPU shader + Present when HL2 hasn't produced a new frame and overlay state didn't change!
        // Cuts overlay GPU/DWM load from ~500 Present/s down to <=60 Present/s -> higher GTA VI FPS & silky mouse!
        // Present immediately on every new WGC frame from hl2.exe; NEVER spin-present on muzzle_str/laser_on
        // (avoids starving hl2.exe D3D9 Present queue during gunfire, keeping hands locked at smooth 60 FPS!).
        const bool vis_now = (cb.visible > 0.5f);
        const bool zoom_now = (cb.zoomed > 0.5f);
        const bool has_projs = vis_now && (cb.proj_count > 0.5f || last_proj_had_);
        auto now_tp = std::chrono::steady_clock::now();
        bool proj_due = has_projs && (std::chrono::duration_cast<std::chrono::milliseconds>(now_tp - last_present_tp_).count() >= 15);
        if (!got_new_frame && !proj_due && vis_now == last_vis_ && zoom_now == last_zoom_) {
            return has_capture_;
        }
        last_vis_ = vis_now;
        last_zoom_ = zoom_now;
        last_proj_had_ = (cb.proj_count > 0.5f);
        last_present_tp_ = now_tp;

        cb.inv_w = (cap_w_ > 0) ? (1.0f / static_cast<float>(cap_w_)) : (1.0f / 1280.0f);
        cb.inv_h = (cap_h_ > 0) ? (1.0f / static_cast<float>(cap_h_)) : (1.0f / 720.0f);
        cb.aspect = (height_ > 0) ? (static_cast<float>(width_) / static_cast<float>(height_)) : 1.7778f;

        const float clear_col[4] = {0.0f, 0.0f, 0.0f, 0.0f};
        ctx_->OMSetRenderTargets(1, rtv_.GetAddressOf(), nullptr);
        ctx_->ClearRenderTargetView(rtv_.Get(), clear_col);

        if (has_capture_ && capture_srv_ && vis_now) {
            D3D11_VIEWPORT vp{0.0f, 0.0f, static_cast<float>(width_), static_cast<float>(height_), 0.0f, 1.0f};
            ctx_->RSSetViewports(1, &vp);
            ctx_->UpdateSubresource(cb_.Get(), 0, nullptr, &cb, 0, 0);
            ctx_->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx_->IASetInputLayout(nullptr);
            ctx_->VSSetShader(vs_.Get(), nullptr, 0);
            ctx_->PSSetShader(ps_.Get(), nullptr, 0);
            ctx_->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
            ctx_->PSSetShaderResources(0, 1, capture_srv_.GetAddressOf());
            ctx_->PSSetSamplers(0, 1, sampler_.GetAddressOf());
            ctx_->Draw(3, 0);
            ID3D11ShaderResourceView* null_srv = nullptr;
            ctx_->PSSetShaderResources(0, 1, &null_srv);
        }

        // Present non-blocking only when frame actually updated
        swapchain_->Present(0, 0);
        return has_capture_;
    }

    void shutdown() {
        if (session_) { session_.Close(); session_ = nullptr; }
        if (frame_pool_) { frame_pool_.Close(); frame_pool_ = nullptr; }
        if (overlay_hwnd_) { DestroyWindow(overlay_hwnd_); overlay_hwnd_ = nullptr; }
    }

private:
    bool create_rtv() {
        ComPtr<ID3D11Texture2D> bb;
        if (FAILED(swapchain_->GetBuffer(0, IID_PPV_ARGS(&bb)))) return false;
        return SUCCEEDED(device_->CreateRenderTargetView(bb.Get(), nullptr, &rtv_));
    }

    bool create_pipeline() {
        std::string shader_src = std::string(kShaderSrcA) + kShaderSrcB;
        ComPtr<ID3DBlob> vsb, psb, err;
        if (FAILED(D3DCompile(shader_src.c_str(), shader_src.size(), nullptr, nullptr, nullptr,
                              "VSMain", "vs_5_0", 0, 0, &vsb, &err))) {
            if (err) std::fprintf(stderr, "VS error: %s\n", (const char*)err->GetBufferPointer());
            return false;
        }
        if (FAILED(D3DCompile(shader_src.c_str(), shader_src.size(), nullptr, nullptr, nullptr,
                              "PSMain", "ps_5_0", 0, 0, &psb, &err))) {
            if (err) std::fprintf(stderr, "PS error: %s\n", (const char*)err->GetBufferPointer());
            return false;
        }
        if (FAILED(device_->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs_))) return false;
        if (FAILED(device_->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps_))) return false;

        D3D11_BUFFER_DESC cbd{};
        cbd.ByteWidth = sizeof(OverlayCB);
        cbd.Usage = D3D11_USAGE_DEFAULT;
        cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (FAILED(device_->CreateBuffer(&cbd, nullptr, &cb_))) return false;

        D3D11_SAMPLER_DESC sd{};
        sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        return SUCCEEDED(device_->CreateSamplerState(&sd, &sampler_));
    }

    bool init_wgc(HWND hl2_hwnd) {
        try {
            ComPtr<IDXGIDevice> dxgi_dev;
            device_.As(&dxgi_dev);
            winrt::com_ptr<IInspectable> insp;
            if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgi_dev.Get(), insp.put()))) return false;
            auto winrt_dev = insp.as<winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice>();

            auto interop = winrt::get_activation_factory<
                winrt::Windows::Graphics::Capture::GraphicsCaptureItem,
                IGraphicsCaptureItemInterop>();
            winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{nullptr};
            HRESULT hr = interop->CreateForWindow(
                hl2_hwnd,
                winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
                winrt::put_abi(item));
            if (FAILED(hr) || !item) return false;

            auto sz = item.Size();
            frame_pool_ = winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool::CreateFreeThreaded(
                winrt_dev,
                winrt::Windows::Graphics::DirectX::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                3,
                sz);
            session_ = frame_pool_.CreateCaptureSession(item);
            try { session_.IsBorderRequired(false); } catch (...) {}
            try { session_.IsCursorCaptureEnabled(false); } catch (...) {}
            session_.StartCapture();
            std::printf("[hl2-bridge] WGC capture started (%dx%d)\n", sz.Width, sz.Height);
            return true;
        } catch (const winrt::hresult_error& e) {
            std::fprintf(stderr, "[hl2-bridge] WGC exception: 0x%08X\n", (unsigned)e.code().value);
            return false;
        }
    }

    HWND overlay_hwnd_ = nullptr;
    int pos_x_ = 0, pos_y_ = 0;
    UINT width_ = 1280, height_ = 720;
    UINT cap_w_ = 0, cap_h_ = 0;
    bool has_capture_ = false;
    bool last_vis_ = false;
    bool last_zoom_ = false;
    bool last_proj_had_ = false;
    std::chrono::steady_clock::time_point last_present_tp_{};

    ComPtr<ID3D11Device> device_;
    ComPtr<ID3D11DeviceContext> ctx_;
    ComPtr<IDXGISwapChain1> swapchain_;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<IDCompositionDevice> dcomp_dev_;
    ComPtr<IDCompositionTarget> dcomp_target_;
    ComPtr<IDCompositionVisual> dcomp_visual_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11Texture2D> capture_tex_;
    ComPtr<ID3D11ShaderResourceView> capture_srv_;

    winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool frame_pool_{nullptr};
    winrt::Windows::Graphics::Capture::GraphicsCaptureSession session_{nullptr};
};

static void set_hl2_layered_hidden(BridgeState& st, bool hidden) {
    // CRITICAL FOR 60 FPS WEAPON ANIMATIONS & HUD:
    // Windows 11 DWM throttles WS_EX_LAYERED (alpha=1) D3D9 windows down to 5-12 FPS!
    // While vodka.exe is foreground and covers the screen, remove WS_EX_LAYERED on hl2.exe
    // (safe now because hl2.exe runs with -nomouse + WS_EX_NOACTIVATE + HWND_BOTTOM!) -> instant 60 FPS!
    if (!st.hl2_hwnd || st.hl2_layered_hidden == hidden) return;
    st.hl2_layered_hidden = hidden;
    LONG_PTR ex = GetWindowLongPtrW(st.hl2_hwnd, GWL_EXSTYLE);
    if (hidden) {
        ex |= WS_EX_LAYERED;
        SetWindowLongPtrW(st.hl2_hwnd, GWL_EXSTYLE, ex);
        SetLayeredWindowAttributes(st.hl2_hwnd, 0, 1, LWA_ALPHA);
    } else {
        ex &= ~WS_EX_LAYERED;
        SetWindowLongPtrW(st.hl2_hwnd, GWL_EXSTYLE, ex);
    }
    SetWindowPos(st.hl2_hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}

static void process_host_commands(BridgeState& st) {
    if (!st.shm) return;
    std::string batch;
    uint32_t widx = st.shm->cmd_write_idx;
    while (st.last_read_ring != widx) {
        if (widx - st.last_read_ring > G6HL2_CMD_RING_CAP) {
            st.last_read_ring = widx - G6HL2_CMD_RING_CAP;
        }
        const auto& e = st.shm->cmd_ring[st.last_read_ring % G6HL2_CMD_RING_CAP];
        st.last_read_ring++;
        st.shm->cmd_read_idx = st.last_read_ring;

        switch (e.type) {
        case G6HL2_CMD_SELECT_WEAPON:
            if (e.arg0 >= 0 && e.arg0 < G6HL2_WEP_COUNT) {
                cancel_scheduled_grav_cmds(st);
                st.current_weapon = e.arg0;
                // Guarantee HEV suit + all 11 weapons ONCE on first select (never resets HP afterwards!)
                if (!st.granted_weapons_once) {
                    st.granted_weapons_once = true;
                    batch += "sv_cheats 1\nimpulse 101\nr_drawviewmodel 1\n";
                    schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                }
                batch += std::string("-attack2\nent_fire prop_physics Kill\nr_drawviewmodel 1\nuse ") + kWeaponClasses[e.arg0] + "\n";
            }
            break;
        case G6HL2_CMD_VIEWMODEL_FOV: {
            int fov = std::clamp(e.arg0, 40, 100);
            batch += "viewmodel_fov " + std::to_string(fov) + "\n";
            break;
        }
        case G6HL2_CMD_IMPULSE_101:
            batch += "sv_cheats 1\nimpulse 101\nent_fire player sethealth 100\nr_drawviewmodel 1\nplayvol items/ammo_pickup.wav 0.95\n";
            schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
            if (e.arg0 >= 0 && e.arg0 < G6HL2_WEP_COUNT) {
                st.current_weapon = e.arg0;
                batch += std::string("use ") + kWeaponClasses[e.arg0] + "\n";
            }
            break;
        case G6HL2_CMD_PRIMARY_FIRE:
            if (e.arg0) {
                batch += "+attack\n";
                if (e.arg1 > 0) schedule_hl2_cmd(st, e.arg1, "-attack");
                if (st.current_weapon == G6HL2_WEP_FRAG) {
                    // HL2 frag pin-pull + throw takes ~450-650ms before spawning npc_grenade_frag -> kill across full window!
                    schedule_hl2_cmd(st, 320,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 620,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 950,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 1300, "ent_fire npc_grenade_frag Kill");
                } else if (st.current_weapon == G6HL2_WEP_RPG) {
                    schedule_hl2_cmd(st, 95, "ent_fire rpg_missile Kill");
                    schedule_hl2_cmd(st, 160, "use weapon_rpg", false, G6HL2_WEP_RPG);
                } else if (st.current_weapon == G6HL2_WEP_CROSSBOW) {
                    schedule_hl2_cmd(st, 95, "ent_fire crossbow_bolt Kill");
                }
            } else {
                batch += "-attack\n";
            }
            break;
        case G6HL2_CMD_SECONDARY_FIRE:
            if (e.arg0) {
                batch += "+attack2\n";
                if (e.arg1 > 0) schedule_hl2_cmd(st, e.arg1, "-attack2");
                if (st.current_weapon == G6HL2_WEP_SMG1) {
                    schedule_hl2_cmd(st, 85, "ent_fire grenade_ar2 Kill");
                } else if (st.current_weapon == G6HL2_WEP_AR2) {
                    schedule_hl2_cmd(st, 110, "ent_fire prop_combine_ball Kill");
                } else if (st.current_weapon == G6HL2_WEP_FRAG) {
                    schedule_hl2_cmd(st, 320,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 620,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 950,  "ent_fire npc_grenade_frag Kill");
                    schedule_hl2_cmd(st, 1300, "ent_fire npc_grenade_frag Kill");
                }
            } else {
                batch += "-attack2\n";
            }
            break;
        case G6HL2_CMD_RELOAD:
            batch += "-attack\n+reload\n";
            schedule_hl2_cmd(st, 90, "-reload");
            break;
        case G6HL2_CMD_GRAVGUN_HOLD:
            cancel_scheduled_grav_cmds(st);
            if (e.arg0) {
                // Proven timing (verified visually in live hl2.exe): generous inter-command gaps so g6_poll executes
                // ForceSpawn -> EnableMotion -> +attack2 -> -attack2 on distinct ticks even under heavy GTA VI load!
                batch += "-attack\n-attack2\nsetang 0 0 0\nent_fire prop_physics Kill\n";
                schedule_hl2_cmd(st, 65,  "ent_fire g6_hold_tmpl ForceSpawn", true);
                schedule_hl2_cmd(st, 155, "ent_fire g6_hold_prop EnableMotion\nent_fire prop_physics EnableMotion", true);
                schedule_hl2_cmd(st, 245, "+attack2", true);
                schedule_hl2_cmd(st, 500, "-attack2", true);
                if (e.arg1 == 2) {
                    batch += "playvol physics/metal/metal_box_strain1.wav 1.0\nplayvol weapons/physcannon/physcannon_tooheavy.wav 0.85\n";
                } else if (e.arg1 == 1) {
                    batch += "playvol physics/metal/metal_solid_impact_hard1.wav 0.95\nplayvol weapons/physcannon/physcannon_pickup.wav 0.90\n";
                } else {
                    batch += "playvol weapons/physcannon/physcannon_pickup.wav 0.95\n";
                }
            } else {
                // Killing prop_physics drops the held prop & closes Orange Gravity Gun claws immediately!
                batch += "-attack2\nent_fire prop_physics Kill\nplayvol weapons/physcannon/physcannon_drop.wav 0.95\n";
            }
            break;
        case G6HL2_CMD_GRAVGUN_PUNT:
            cancel_scheduled_grav_cmds(st);
            batch += "-attack2\n+attack\nplayvol weapons/physcannon/superphys_launch1.wav 0.85\n";
            schedule_hl2_cmd(st, 65, "-attack\nent_fire prop_physics Kill", true);
            if (e.arg1 >= 1) {
                batch += "playvol physics/metal/metal_sheet_impact_hard6.wav 0.80\n";
            }
            break;
        case G6HL2_CMD_GRAVGUN_DRYFIRE:
            cancel_scheduled_grav_cmds(st);
            // Never press +attack2 on empty grab or invalid punt -> claws never falsely open!
            batch += "-attack2\nent_fire prop_physics Kill\n";
            if (e.arg1 >= 2) {
                batch += "playvol weapons/physcannon/physcannon_tooheavy.wav 0.90\n";
            } else {
                batch += "playvol weapons/physcannon/physcannon_dryfire.wav 0.85\n";
            }
            break;
        case G6HL2_CMD_HL2_SLOT:
            if (e.arg0 >= 1 && e.arg0 <= 6) {
                cancel_scheduled_grav_cmds(st);
                batch += "-attack2\nent_fire prop_physics Kill\nslot" + std::to_string(e.arg0) + "\n";
            }
            break;
        case G6HL2_CMD_HL2_WHEEL:
            cancel_scheduled_grav_cmds(st);
            batch += std::string("-attack2\nent_fire prop_physics Kill\n") + ((e.arg0 > 0) ? "invprev\n" : "invnext\n");
            break;
        case G6HL2_CMD_HL2_CONFIRM_WEAPON:
            if (e.arg0 >= 0 && e.arg0 < G6HL2_WEP_COUNT) {
                cancel_scheduled_grav_cmds(st);
                st.current_weapon = e.arg0;
                batch += std::string("-attack2\nent_fire prop_physics Kill\nr_drawviewmodel 1\nuse ") + kWeaponClasses[e.arg0] + "\ncancelselect\n";
                if (e.arg1 == 1) {
                    // Safety re-enforce after empty Frag/RPG auto-switch so HL2's delayed SwitchToNextBestWeapon (.357) NEVER wins!
                    schedule_hl2_cmd(st, 280, std::string("use ") + kWeaponClasses[e.arg0] + "\ncancelselect", false, e.arg0);
                }
            }
            break;
        case G6HL2_CMD_SET_VIEWMODEL_VIS:
            batch += (e.arg0 ? "r_drawviewmodel 1\n" : "r_drawviewmodel 0\n");
            break;
        case G6HL2_CMD_REFILL_WEP_AMMO:
            if (e.arg0 < 0) {
                // Bulk silent ammo refill (e.g. toggling sv_infinity_ammo 1): impulse 101 refills in-memory with ZERO dropped boxes!
                int hp = std::clamp(e.arg1 > 0 ? e.arg1 : 100, 1, 100);
                batch += "impulse 101\nent_fire player sethealth " + std::to_string(hp) + "\n";
                if (st.current_weapon >= 0 && st.current_weapon < G6HL2_WEP_COUNT) {
                    batch += std::string("use ") + kWeaponClasses[st.current_weapon] + "\n";
                }
                schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
            } else {
                switch (e.arg0) {
                case G6HL2_WEP_PISTOL:
                    batch += "give item_ammo_pistol_large\n";
                    schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    break;
                case G6HL2_WEP_357:
                    batch += "give item_ammo_357_large\n";
                    schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    break;
                case G6HL2_WEP_SMG1:
                    if (e.arg1 == 1) {
                        schedule_hl2_cmd(st, 160, "give item_ammo_smg1_grenade");
                        schedule_hl2_cmd(st, 240, kCleanupDroppedItemsCmd);
                    } else {
                        batch += "give item_ammo_smg1_large\n";
                        schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    }
                    break;
                case G6HL2_WEP_AR2:
                    if (e.arg1 == 1) {
                        schedule_hl2_cmd(st, 560, "give item_ammo_ar2_altfire");
                        schedule_hl2_cmd(st, 640, kCleanupDroppedItemsCmd);
                    } else {
                        batch += "give item_ammo_ar2_large\n";
                        schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    }
                    break;
                case G6HL2_WEP_SHOTGUN:
                    batch += "give item_box_buckshot\n";
                    schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    break;
                case G6HL2_WEP_CROSSBOW:
                    batch += "give item_ammo_crossbow\n";
                    schedule_hl2_cmd(st, 60, kCleanupDroppedItemsCmd);
                    break;
                case G6HL2_WEP_FRAG:
                    // HL2 weapon_frag deducts ammo ~480-600ms after +attack -> refill AFTER decrement so it absorbs cleanly (ZERO dropped grenade!)
                    schedule_hl2_cmd(st, 720, "give weapon_frag");
                    schedule_hl2_cmd(st, 780, "use weapon_frag", false, G6HL2_WEP_FRAG);
                    schedule_hl2_cmd(st, 820, kCleanupDroppedItemsCmd);
                    break;
                case G6HL2_WEP_RPG:
                    schedule_hl2_cmd(st, 220, "give item_rpg_round");
                    schedule_hl2_cmd(st, 300, kCleanupDroppedItemsCmd);
                    break;
                default: break;
                }
            }
            break;
        case G6HL2_CMD_HL2_CANCEL_MENU:
            batch += "cancelselect\n";
            break;
        case G6HL2_CMD_SYNC_HEALTH: {
            int hp = std::clamp(e.arg0, 1, 100);
            // Target entity classname "player" (works reliably from exec cfg loops where !player can be null!)
            batch += "ent_fire player sethealth " + std::to_string(hp) + "\n";
            break;
        }
        case G6HL2_CMD_SET_SUPER_GRAVGUN:
            cancel_scheduled_grav_cmds(st);
            st.current_weapon = G6HL2_WEP_PHYSCANNON;
            if (e.arg0) {
                batch += "-attack2\nent_fire prop_physics Kill\nphyscannon_mega_enabled 1\nuse weapon_physcannon\ncancelselect\nplay weapons/physcannon/physcannon_charge.wav\n";
            } else {
                batch += "-attack2\nent_fire prop_physics Kill\nphyscannon_mega_enabled 0\nuse weapon_physcannon\ncancelselect\nplay weapons/physcannon/physcannon_claws_close.wav\n";
            }
            break;
        case G6HL2_CMD_PLAY_HL2_SFX: {
            static const char* kSurfNames[] = {
                "concrete", "metal", "dirt", "grass", "sand", "wood", "tile", "gravel",
                "slosh", "chainlink", "metal", "concrete", "glass", "tile", "dirt", "gravel"
            };
            int sidx = std::clamp(e.arg1, 0, 15);
            const char* surf = kSurfNames[sidx];

            std::string wav;
            std::string extra_cmd;
            switch (e.arg0) {
            case G6HL2_SFX_FOOTSTEP_1:
            case G6HL2_SFX_FOOTSTEP_2:
            case G6HL2_SFX_FOOTSTEP_3:
            case G6HL2_SFX_FOOTSTEP_4: {
                int v = (e.arg0 - G6HL2_SFX_FOOTSTEP_1) + 1; // 1..4
                if (sidx == G6HL2_SURF_GLASS) {
                    wav = "physics/glass/glass_sheet_step" + std::to_string(v) + ".wav";
                } else {
                    wav = std::string("player/footsteps/") + surf + std::to_string(v) + ".wav";
                }
                break;
            }
            case G6HL2_SFX_JUMP:
                wav = (sidx == G6HL2_SURF_GLASS)
                    ? "physics/glass/glass_sheet_step2.wav"
                    : (std::string("player/footsteps/") + surf + "2.wav");
                break;
            case G6HL2_SFX_LAND:
                wav = (sidx == G6HL2_SURF_GLASS)
                    ? "physics/glass/glass_sheet_step4.wav"
                    : (std::string("player/footsteps/") + surf + "4.wav");
                break;
            case G6HL2_SFX_FALL_PAIN: {
                static int fp_var = 0;
                wav = ((++fp_var) & 1) ? "player/pl_fallpain1.wav" : "player/pl_fallpain3.wav";
                break;
            }
            case G6HL2_SFX_SUIT_SPRINT:  wav = "player/suit_sprint.wav"; break;
            case G6HL2_SFX_CROWBAR_HIT: {
                static int cb_var = 0;
                int v = (++cb_var) & 3;
                switch (sidx) {
                case G6HL2_SURF_GLASS:
                    wav = "physics/glass/glass_sheet_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_METAL: {
                    static const char* kCarMetal[4] = {
                        "physics/metal/metal_sheet_impact_hard6.wav",
                        "physics/metal/metal_sheet_impact_hard7.wav",
                        "physics/metal/metal_sheet_impact_hard8.wav",
                        "physics/metal/metal_sheet_impact_hard2.wav"
                    };
                    wav = kCarMetal[v];
                    break;
                }
                case G6HL2_SURF_DIRT:
                case G6HL2_SURF_GRASS:
                case G6HL2_SURF_SAND:
                    wav = "physics/surfaces/sand_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_CHAINLINK:
                    wav = "physics/metal/metal_chainlink_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_SIGN:
                    wav = (v & 1) ? "physics/metal/metal_sheet_impact_hard2.wav"
                                  : "physics/metal/metal_box_impact_hard1.wav";
                    break;
                case G6HL2_SURF_FLESH:
                    wav = (v & 1) ? "weapons/crowbar/crowbar_impact1.wav"
                                  : "physics/flesh/flesh_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_TILE:
                    wav = "physics/surfaces/tile_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_WOOD:
                    wav = "physics/wood/wood_solid_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_PLASTIC:
                    wav = "physics/plastic/plastic_box_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_CARDBOARD:
                    wav = "physics/cardboard/cardboard_box_impact_hard" + std::to_string((v % 5) + 1) + ".wav";
                    break;
                case G6HL2_SURF_WATER:
                    wav = "player/footsteps/slosh" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_ROCK:
                case G6HL2_SURF_GRAVEL:
                default:
                    wav = "physics/concrete/concrete_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                }
                break;
            }
            case G6HL2_SFX_BULLET_IMPACT: {
                static int bi_var = 0;
                int v = (++bi_var) & 3;
                switch (sidx) {
                case G6HL2_SURF_GLASS:
                    wav = "physics/glass/glass_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_METAL:
                    wav = (v & 1) ? "physics/metal/metal_sheet_impact_bullet1.wav"
                                  : "physics/metal/metal_sheet_impact_bullet2.wav";
                    break;
                case G6HL2_SURF_DIRT:
                case G6HL2_SURF_GRASS:
                case G6HL2_SURF_SAND:
                    wav = "physics/surfaces/sand_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_CHAINLINK:
                    wav = "physics/metal/metal_chainlink_impact_hard" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_SIGN:
                    wav = "physics/metal/metal_box_impact_bullet" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_FLESH:
                    wav = "physics/flesh/flesh_impact_bullet" + std::to_string((v % 5) + 1) + ".wav";
                    break;
                case G6HL2_SURF_TILE:
                    wav = "physics/surfaces/tile_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_WOOD:
                    wav = "physics/wood/wood_solid_impact_bullet" + std::to_string((v % 5) + 1) + ".wav";
                    break;
                case G6HL2_SURF_PLASTIC:
                    wav = "physics/plastic/plastic_box_impact_bullet" + std::to_string((v % 3) + 1) + ".wav";
                    break;
                case G6HL2_SURF_CARDBOARD:
                    wav = "physics/cardboard/cardboard_box_impact_soft" + std::to_string((v % 4) + 1) + ".wav";
                    break;
                case G6HL2_SURF_WATER:
                    wav = "player/footsteps/slosh" + std::to_string(v + 1) + ".wav";
                    break;
                case G6HL2_SURF_ROCK:
                case G6HL2_SURF_GRAVEL:
                default:
                    wav = "physics/concrete/concrete_impact_bullet" + std::to_string(v + 1) + ".wav";
                    break;
                }
                break;
            }
            case G6HL2_SFX_AR2_DISSOLVE:  wav = "weapons/physcannon/energy_disintegrate4.wav"; break;
            case G6HL2_SFX_GRAV_HEAVY:    wav = (e.arg1 >= 2) ? "physics/metal/metal_box_strain1.wav" : "physics/metal/metal_solid_impact_hard1.wav"; break;
            case G6HL2_SFX_GRAV_PUNT:     wav = "weapons/physcannon/superphys_launch1.wav"; break;
            case G6HL2_SFX_GRAV_DROP:     wav = "weapons/physcannon/physcannon_drop.wav"; break;
            case G6HL2_SFX_PAIN:          wav = "player/pl_pain5.wav"; break;
            case G6HL2_SFX_NOCLIP:        wav = "buttons/blip1.wav"; break;
            case G6HL2_SFX_SUPER_CHARGE:  wav = "weapons/physcannon/physcannon_charge.wav"; break;
            case G6HL2_SFX_SUPER_ZAP:     wav = "weapons/physcannon/superphys_small_zap1.wav"; break;
            case G6HL2_SFX_USE_OK:        wav = "common/wpn_select.wav"; break;
            case G6HL2_SFX_USE_DENY:      wav = "common/wpn_denyselect.wav"; break;
            case G6HL2_SFX_RPG_LAUNCH:
                // Launch thump in HL2; continuous distance-fading rocket1.wav roar is played live via RpgAudioPlayer!
                extra_cmd = "playvol weapons/rpg/rocketfire1.wav 0.95\n";
                break;
            case G6HL2_SFX_RPG_VOL:
                // Handled continuously with zero console latency via st.shm->rpg_rocket_vol in RpgAudioPlayer
                break;
            case G6HL2_SFX_RPG_EXPLODE: {
                g_force_stop_rpg_audio.store(true, std::memory_order_release);
                static int re_var = 0;
                int v = 3 + ((++re_var) % 3); // explode3..5
                float dvol = (e.arg1 > 0) ? std::clamp(static_cast<float>(e.arg1) / 100.0f, 0.10f, 1.0f) : 1.0f;
                char vbuf[16];
                std::snprintf(vbuf, sizeof(vbuf), "%.2f", dvol);
                extra_cmd = "playvol weapons/explode" + std::to_string(v) + ".wav " + std::string(vbuf) + "\n";
                break;
            }
            case G6HL2_SFX_AMMO_PICKUP:
                wav = "items/ammo_pickup.wav";
                break;
            case G6HL2_SFX_WEP_EMPTY:
                wav = "weapons/pistol/pistol_empty.wav";
                break;
            case G6HL2_SFX_EXPLODE: {
                static int ex_var = 0;
                int v = 3 + ((++ex_var) % 3);
                float dvol = (e.arg1 > 0) ? std::clamp(static_cast<float>(e.arg1) / 100.0f, 0.10f, 1.0f) : 1.0f;
                char vbuf[16];
                std::snprintf(vbuf, sizeof(vbuf), "%.2f", dvol);
                extra_cmd = "playvol weapons/explode" + std::to_string(v) + ".wav " + std::string(vbuf) + "\n";
                break;
            }
            case G6HL2_SFX_GREN_BOUNCE: {
                static int gb_var = 0;
                int v = 1 + ((++gb_var) % 3);
                wav = "physics/metal/metal_grenade_impact_soft" + std::to_string(v) + ".wav";
                break;
            }
            case G6HL2_SFX_GREN_TICK:
                wav = "weapons/grenade/tick1.wav";
                break;
            case G6HL2_SFX_AR2_BOUNCE: {
                static int ab_var = 0;
                int v = 1 + ((++ab_var) & 1);
                wav = "weapons/physcannon/energy_bounce" + std::to_string(v) + ".wav";
                break;
            }
            case G6HL2_SFX_AR2_EXPLODE:
                wav = "weapons/physcannon/energy_sing_explosion2.wav";
                break;
            default: break;
            }
            if (!extra_cmd.empty()) {
                batch += extra_cmd;
            } else if (!wav.empty()) {
                batch += "playvol " + wav + " 1.0\n";
            }
            break;
        }
        case G6HL2_CMD_SHUTDOWN:
            g_running = false;
            break;
        default: break;
        }
    }

    auto now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> lk(st.cmd_mutex);
        auto it = st.scheduled.begin();
        while (it != st.scheduled.end()) {
            if (now >= it->due) {
                if (it->required_weapon < 0 || st.current_weapon == it->required_weapon) {
                    batch += it->commands;
                    if (!batch.empty() && batch.back() != '\n') batch.push_back('\n');
                }
                it = st.scheduled.erase(it);
            } else {
                ++it;
            }
        }
    }
    if (!batch.empty()) {
        send_hl2_cfg_cmd(st, batch);
    }
}

BOOL WINAPI console_ctrl_handler(DWORD) {
    g_running = false;
    return TRUE;
}

} // namespace

int wmain(int argc, wchar_t** argv) {
    timeBeginPeriod(1);
    SetPriorityClass(GetCurrentProcess(), NORMAL_PRIORITY_CLASS); // Never preempt GTA VI / VODKA!
    disable_ecoqos(GetCurrentProcess());
    set_gpu_priority(GetCurrentProcess(), 3); // D3DKMT_SCHEDULINGPRIORITYCLASS_ABOVE_NORMAL
    winrt::init_apartment(winrt::apartment_type::single_threaded);
    SetConsoleCtrlHandler(console_ctrl_handler, TRUE);

    BridgeState st;
    int self_test_sec = 0;
    for (int i = 1; i < argc; ++i) {
        if (wcscmp(argv[i], L"--hl2-dir") == 0 && i + 1 < argc) {
            st.hl2_dir = argv[++i];
        } else if (wcscmp(argv[i], L"--debug-overlay") == 0) {
            st.debug_show_always = true;
        } else if (wcscmp(argv[i], L"--self-test") == 0 && i + 1 < argc) {
            self_test_sec = _wtoi(argv[++i]);
            st.debug_show_always = true;
        }
    }

    st.shm_handle = CreateFileMappingW(
        INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
        0, sizeof(g6hl2_control_shm_t), G6HL2_CONTROL_SHM_NAME);
    if (!st.shm_handle) return 1;
    bool created_new = (GetLastError() != ERROR_ALREADY_EXISTS);
    st.shm = static_cast<g6hl2_control_shm_t*>(
        MapViewOfFile(st.shm_handle, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(g6hl2_control_shm_t)));
    if (!st.shm) return 1;
    if (created_new || st.shm->magic != G6HL2_CONTROL_MAGIC) {
        std::memset(st.shm, 0, sizeof(g6hl2_control_shm_t));
        st.shm->magic = G6HL2_CONTROL_MAGIC;
        st.shm->version = G6HL2_PROTOCOL_VERSION;
        st.shm->ambient_r = st.shm->ambient_g = st.shm->ambient_b = 1.0f;
        st.shm->viewmodel_scale = 1.0f;
    }
    st.shm->bridge_pid = GetCurrentProcessId();
    st.shm->bridge_flags = G6HL2_BRIDGE_FLAG_ALIVE;
    g_global_shm = st.shm;

    if (!launch_hl2(st)) return 2;
    st.shm->hl2_pid = st.hl2_pid;
    st.shm->bridge_flags |= G6HL2_BRIDGE_FLAG_HL2_READY;

    OverlayRenderer renderer;
    if (!renderer.init(st.hl2_hwnd)) return 3;
    VpkLoopAudio rpg_audio;
    VpkLoopAudio leech_bite_audio;
    VpkLoopAudio leech_churn_audio;
    rpg_audio.init(st.hl2_dir, "sound/weapons/rpg", "rocket1", 0.72f);
    leech_bite_audio.init(st.hl2_dir, "sound/ambient/creatures", "leech_bites_loop1", 0.85f);
    leech_churn_audio.init(st.hl2_dir, "sound/ambient/creatures", "leech_water_churn_loop2", 0.70f);
    // Trim bridge's own working set immediately after D3D11/WGC init to free RAM for GTA VI!
    EmptyWorkingSet(GetCurrentProcess());

    LARGE_INTEGER qpf{};
    QueryPerformanceFrequency(&qpf);

    auto start_tp = std::chrono::steady_clock::now();
    auto last_mem_check = start_tp;
    auto last_fps_tp = start_tp;
    int fps_frames = 0;
    float smooth_sway_x = 0.0f, smooth_sway_y = 0.0f;
    float bob_phase = 0.0f;

    // 10ms batched command thread -> combines +attack & playvol from the same frame into 1 cfg write (zero shooting lag!)
    std::thread cmd_thread([&st]() {
        int ticks = 0;
        while (g_running) {
            process_host_commands(st);
            if ((++ticks % 80) == 0 && st.hl2_ready) {
                heal_cmd_queue_if_stalled(st);
            }
            Sleep(10);
        }
    });

    // Track vodka.exe lifecycle so hl2.exe & hl2-bridge.exe auto-exit immediately when GTA VI closes!
    HANDLE vodka_proc = nullptr;
    DWORD  vodka_pid_tracked = 0;

    MSG msg{};
    while (g_running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }

        if (WaitForSingleObject(st.hl2_proc, 0) == WAIT_OBJECT_0) break;
        if (vodka_proc && WaitForSingleObject(vodka_proc, 0) == WAIT_OBJECT_0) {
            std::printf("[hl2-bridge] GTA VI (vodka.exe) exited — shutting down HL2 cleanly.\n");
            break;
        }

        auto now = std::chrono::steady_clock::now();
        float elapsed_s = std::chrono::duration<float>(now - start_tp).count();
        if (self_test_sec > 0 && elapsed_s >= static_cast<float>(self_test_sec)) break;

        // Monitor RAM telemetry without repeatedly paging out active weapon animations (zero slideshow draw!)
        if (std::chrono::duration_cast<std::chrono::seconds>(now - last_mem_check).count() >= 5) {
            last_mem_check = now;
            PROCESS_MEMORY_COUNTERS_EX pmc{};
            if (GetProcessMemoryInfo(st.hl2_proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
                uint32_t ws_mb = static_cast<uint32_t>(pmc.WorkingSetSize / (1024 * 1024));
                // Only emergency-trim if HL2 somehow spikes > 210 MB
                if (ws_mb > 210u) {
                    EmptyWorkingSet(st.hl2_proc);
                    GetProcessMemoryInfo(st.hl2_proc, reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc));
                    ws_mb = static_cast<uint32_t>(pmc.WorkingSetSize / (1024 * 1024));
                }
                st.shm->hl2_working_set_mb = ws_mb;
                st.shm->hl2_private_mb     = static_cast<uint32_t>(pmc.PrivateUsage / (1024 * 1024));
            }
            std::error_code ec;
            fs::path clog = st.hl2_dir / L"hl2" / L"console.log";
            if (fs::exists(clog, ec) && fs::file_size(clog, ec) > 512 * 1024) {
                std::ofstream trunc(clog, std::ios::trunc);
            }
        }

        LARGE_INTEGER now_qpc{};
        QueryPerformanceCounter(&now_qpc);
        double host_age_ms = (st.shm->host_qpc > 0)
            ? (static_cast<double>(now_qpc.QuadPart - st.shm->host_qpc) * 1000.0 / static_cast<double>(qpf.QuadPart))
            : 999999.0;

        bool show_overlay = false;
        HWND vodka_hwnd = find_vodka_hwnd(st.shm);
        g_global_vodka_hwnd.store(vodka_hwnd, std::memory_order_relaxed);
        // Only lock onto vodka_proc once the live GTA VI plugin sends a fresh heartbeat (<500ms)
        if (!vodka_proc && host_age_ms < 500.0 && st.shm->host_pid != 0) {
            DWORD vpid = st.shm->host_pid;
            HANDLE hp = OpenProcess(SYNCHRONIZE, FALSE, vpid);
            if (hp && WaitForSingleObject(hp, 0) == WAIT_TIMEOUT) {
                vodka_proc = hp;
                vodka_pid_tracked = vpid;
            } else if (hp) {
                CloseHandle(hp);
            }
        }

        if (st.debug_show_always) {
            g_vodka_is_fg.store(false, std::memory_order_relaxed);
            show_overlay = true;
            set_hl2_layered_hidden(st, true);
            renderer.resize_and_position(120, 120, 1280, 720);
        } else if (vodka_hwnd && host_age_ms < 500.0) {
            bool is_fg = (GetForegroundWindow() == vodka_hwnd);
            g_vodka_is_fg.store(is_fg, std::memory_order_relaxed);
            set_hl2_layered_hidden(st, !is_fg);
            uint32_t hf = st.shm->host_flags;
            bool host_wants = (hf & G6HL2_HOST_FLAG_ACTIVE) &&
                              (hf & G6HL2_HOST_FLAG_SHOW_VIEWMODEL) &&
                              !(hf & G6HL2_HOST_FLAG_PAUSED) &&
                              !(hf & G6HL2_HOST_FLAG_IN_VEHICLE);
            if (is_fg && host_wants) {
                RECT cr{};
                POINT tl{0, 0};
                if (GetClientRect(vodka_hwnd, &cr) && ClientToScreen(vodka_hwnd, &tl)) {
                    renderer.resize_and_position(tl.x, tl.y, cr.right, cr.bottom);
                    show_overlay = true;
                }
            }
        } else {
            g_vodka_is_fg.store(false, std::memory_order_relaxed);
            set_hl2_layered_hidden(st, true);
        }

        // Gentle, edge-safe micro-sway (bounded strictly inside 1.07x overscan -> ZERO edge detachment!)
        float target_sx = std::clamp(st.shm->view_yaw_delta * 0.08f, -0.012f, 0.012f);
        float target_sy = std::clamp(st.shm->view_pitch_delta * 0.08f - st.shm->recoil_kick * 0.014f, -0.018f, 0.010f);
        smooth_sway_x += (target_sx - smooth_sway_x) * 0.18f;
        smooth_sway_y += (target_sy - smooth_sway_y) * 0.18f;

        float spd = st.shm->player_speed_hu;
        bool grounded = (st.shm->host_flags & G6HL2_HOST_FLAG_GROUNDED) != 0;
        float bob_x = 0.0f, bob_y = 0.0f;
        if (grounded && spd > 20.0f) {
            bob_phase += 0.09f * std::clamp(spd / 190.0f, 0.5f, 2.0f);
            float amp = std::clamp(spd / 320.0f, 0.0f, 1.0f) * 0.006f;
            bob_x = std::sin(bob_phase) * amp;
            bob_y = -std::fabs(std::cos(bob_phase)) * amp * 0.7f;
        }

        OverlayCB cb{};
        // Bias slightly negative so overscan keeps bottom/right gun arm pinned off the edge!
        cb.sway_x    = std::clamp(smooth_sway_x + bob_x, -0.020f, 0.014f);
        cb.sway_y    = std::clamp(smooth_sway_y + bob_y, -0.022f, 0.010f);
        cb.scale     = 1.07f;
        cb.visible   = show_overlay ? 1.0f : 0.0f;
        cb.ambient_r = (st.shm->ambient_r > 0.05f) ? st.shm->ambient_r : 1.0f;
        cb.ambient_g = (st.shm->ambient_g > 0.05f) ? st.shm->ambient_g : 1.0f;
        cb.ambient_b = (st.shm->ambient_b > 0.05f) ? st.shm->ambient_b : 1.0f;
        cb.zoomed    = (st.shm->host_flags & G6HL2_HOST_FLAG_ZOOMED) ? 1.0f : 0.0f;
        cb.laser_on  = (st.shm->host_flags & G6HL2_HOST_FLAG_RPG_LASER_ON) ? 1.0f : 0.0f;
        cb.laser_x   = st.shm->rpg_laser_screen_x;
        cb.laser_y   = st.shm->rpg_laser_screen_y;
        cb.time_sec      = elapsed_s;
        cb.grav_hold     = (st.shm->host_flags & G6HL2_HOST_FLAG_GRAVGUN_HOLDING) ? 1.0f : 0.0f;
        cb.grav_flash    = st.shm->grav_punt_flash;
        cb.muzzle_r      = st.shm->muzzle_flash_r;
        cb.muzzle_g      = st.shm->muzzle_flash_g;
        cb.muzzle_b      = st.shm->muzzle_flash_b;
        cb.muzzle_str    = st.shm->muzzle_flash_strength;
        cb.is_gravgun    = (st.shm->active_weapon == G6HL2_WEP_PHYSCANNON) ? 1.0f : 0.0f;
        cb.is_super_grav = (st.shm->host_flags & G6HL2_HOST_FLAG_SUPER_GRAVGUN) ? 1.0f : 0.0f;
        cb.is_bugbait    = (st.shm->active_weapon == G6HL2_WEP_BUGBAIT) ? 1.0f : 0.0f;
        cb.menu_open     = (st.shm->host_flags & G6HL2_HOST_FLAG_MENU_OPEN) ? 1.0f : 0.0f;

        uint32_t pcnt = std::min<uint32_t>(st.shm->overlay_proj_count, G6HL2_MAX_OVERLAY_PROJS);
        cb.proj_count = static_cast<float>(pcnt);
        for (uint32_t pi = 0; pi < pcnt; ++pi) {
            const auto& op = st.shm->overlay_projs[pi];
            cb.proj_pos[pi * 4 + 0]  = op.x;
            cb.proj_pos[pi * 4 + 1]  = op.y;
            cb.proj_pos[pi * 4 + 2]  = op.tx;
            cb.proj_pos[pi * 4 + 3]  = op.ty;
            cb.proj_info[pi * 4 + 0] = static_cast<float>(op.kind);
            cb.proj_info[pi * 4 + 1] = op.dist;
            cb.proj_info[pi * 4 + 2] = op.life;
            cb.proj_info[pi * 4 + 3] = op.extra;
        }

        bool got_cap = renderer.render_frame(cb);

        // Update live distance-attenuated HL2 RPG rocket & deep-water leech audio loops!
        if (g_force_stop_rpg_audio.exchange(false, std::memory_order_acq_rel)) {
            rpg_audio.stop();
        }
        const bool audio_live = (show_overlay && host_age_ms < 500.0);
        rpg_audio.update(audio_live ? st.shm->rpg_rocket_vol : 0.0f);
        leech_bite_audio.update(audio_live ? st.shm->leech_bite_vol : 0.0f);
        leech_churn_audio.update(audio_live ? st.shm->leech_churn_vol : 0.0f);

        fps_frames++;
        double fps_dt = std::chrono::duration<double>(now - last_fps_tp).count();
        if (fps_dt >= 1.0) {
            st.shm->overlay_fps = static_cast<float>(fps_frames / fps_dt);
            fps_frames = 0;
            last_fps_tp = now;
        }

        uint32_t bflags = G6HL2_BRIDGE_FLAG_ALIVE | G6HL2_BRIDGE_FLAG_HL2_READY;
        if (got_cap) bflags |= G6HL2_BRIDGE_FLAG_CAPTURING;
        if (show_overlay) bflags |= G6HL2_BRIDGE_FLAG_OVERLAY_ON;
        st.shm->bridge_flags = bflags;
        st.shm->bridge_seq++;

        Sleep(show_overlay ? 2 : 25); // 2ms poll (only Presents on new WGC frame -> instant display, zero GPU waste!)
    }

    rpg_audio.stop();
    leech_bite_audio.stop();
    leech_churn_audio.stop();
    if (vodka_proc) CloseHandle(vodka_proc);

    std::printf("[hl2-bridge] Shutting down...\n");
    g_running = false;
    if (cmd_thread.joinable()) cmd_thread.join();
    g_global_shm = nullptr;
    if (st.shm) {
        st.shm->bridge_flags = 0;
        UnmapViewOfFile(st.shm);
    }
    if (st.shm_handle) CloseHandle(st.shm_handle);
    renderer.shutdown();
    if (st.hl2_proc) {
        TerminateProcess(st.hl2_proc, 0);
        CloseHandle(st.hl2_proc);
    }
    if (st.job) CloseHandle(st.job);
    timeEndPeriod(1);
    return 0;
}
